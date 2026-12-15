#include "image_io.h"

#if defined(_WIN32)
#include <windows.h>
#include <objbase.h>
#include <propidl.h>
#include <shellapi.h>
#include <wincodec.h>
#include <wrl/client.h>
#endif

#include <QBuffer>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImageReader>
#include <QMessageBox>
#include <QMimeData>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>

#include <string>

#include "core/log.h"

namespace mp::ui {

namespace {

#if defined(_WIN32)
using Microsoft::WRL::ComPtr;

constexpr float kJpegQuality = 0.92f;          // 截图里有文字，压得太狠会糊；0.92 体积和清晰度比较平衡
constexpr qint64 kMaxDecodePixels = 200'000'000;  // 超过 2 亿像素的图不解码，防止一下子吃掉几个 GB 内存

// 确保本线程初始化了 COM。界面线程早已由 Qt 初始化（返回 S_FALSE），这里只是配对计数；
// 已经是另一种套间时（RPC_E_CHANGED_MODE）照样能用，也不需要反初始化
class ComInit {
public:
    ComInit() : hr_(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)) {}
    ~ComInit() {
        if (SUCCEEDED(hr_)) {
            CoUninitialize();
        }
    }
    ComInit(const ComInit&) = delete;
    ComInit& operator=(const ComInit&) = delete;

private:
    HRESULT hr_;
};

ComPtr<IWICImagingFactory> wic_factory() {
    ComPtr<IWICImagingFactory> factory;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    return factory;
}

QString hresult_message(HRESULT hr) {
    return QStringLiteral("错误码 0x%1").arg(static_cast<quint32>(hr), 8, 16, QLatin1Char('0'));
}

// 用 WIC 编码 JPEG：截图没有透明度，先转成 24 位 BGR（内存顺序 B、G、R，正好是 WIC 的 24bppBGR）
QString save_jpeg(const QImage& image, const QString& path) {
    const ComInit com;
    const ComPtr<IWICImagingFactory> factory = wic_factory();
    if (!factory) {
        return QStringLiteral("系统的图片编码组件不可用");
    }
    const std::wstring file = QDir::toNativeSeparators(path).toStdWString();
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> options;
    HRESULT hr = factory->CreateStream(&stream);
    if (SUCCEEDED(hr)) {
        hr = stream->InitializeFromFilename(file.c_str(), GENERIC_WRITE);
        if (FAILED(hr)) {
            return QStringLiteral("无法创建文件（%1），请检查文件夹是否存在、有没有写入权限").arg(hresult_message(hr));
        }
    }
    if (SUCCEEDED(hr)) {
        hr = factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder);
    }
    if (SUCCEEDED(hr)) {
        hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    }
    if (SUCCEEDED(hr)) {
        hr = encoder->CreateNewFrame(&frame, &options);
    }
    if (SUCCEEDED(hr)) {
        PROPBAG2 option{};
        option.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        VARIANT value{};
        value.vt = VT_R4;
        value.fltVal = kJpegQuality;
        options->Write(1, &option, &value);  // 写不进去就用编码器的默认质量，不算失败
        hr = frame->Initialize(options.Get());
    }
    const QImage bgr = image.convertToFormat(QImage::Format_BGR888);
    if (SUCCEEDED(hr)) {
        hr = frame->SetSize(static_cast<UINT>(bgr.width()), static_cast<UINT>(bgr.height()));
    }
    if (SUCCEEDED(hr)) {
        WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
        hr = frame->SetPixelFormat(&format);
        // 编码器可能改成它支持的格式；JPEG 编码器一定支持 24bppBGR，改了说明环境异常
        if (SUCCEEDED(hr) && format != GUID_WICPixelFormat24bppBGR) {
            hr = E_FAIL;
        }
    }
    if (SUCCEEDED(hr)) {
        hr = frame->WritePixels(static_cast<UINT>(bgr.height()), static_cast<UINT>(bgr.bytesPerLine()),
                                static_cast<UINT>(bgr.sizeInBytes()), const_cast<BYTE*>(bgr.constBits()));
    }
    if (SUCCEEDED(hr)) {
        hr = frame->Commit();
    }
    if (SUCCEEDED(hr)) {
        hr = encoder->Commit();
    }
    if (FAILED(hr)) {
        // 先释放文件句柄，再删掉写了一半的文件
        frame.Reset();
        encoder.Reset();
        stream.Reset();
        QFile::remove(path);
        return QStringLiteral("JPG 编码失败（%1）").arg(hresult_message(hr));
    }
    return {};
}

// 照片的 EXIF 方向（1~8）：相机竖着拍时像素还是横着存的，只在这里记一笔"显示时要转 90 度"。
// 只认 JPEG、TIFF：别的格式（如 HEIC）解码器自己就转正了，再转一次反而歪掉。读不到返回 1（不用转）
int exif_orientation(IWICBitmapDecoder* decoder, IWICBitmapFrameDecode* frame) {
    GUID container{};
    if (FAILED(decoder->GetContainerFormat(&container)) ||
        (container != GUID_ContainerFormatJpeg && container != GUID_ContainerFormatTiff)) {
        return 1;
    }
    ComPtr<IWICMetadataQueryReader> reader;
    if (FAILED(frame->GetMetadataQueryReader(&reader))) {
        return 1;
    }
    PROPVARIANT value;
    PropVariantInit(&value);
    int orientation = 1;
    if (SUCCEEDED(reader->GetMetadataByName(L"System.Photo.Orientation", &value)) && value.vt == VT_UI2 &&
        value.uiVal >= 1 && value.uiVal <= 8) {
        orientation = value.uiVal;
    }
    PropVariantClear(&value);
    return orientation;
}

// 按 EXIF 方向把像素转正。5、7 是"转 90 度再镜像"（转置、反转置），手机前置摄像头会出现
QImage apply_orientation(const QImage& image, int orientation) {
    const auto rotated = [&image](qreal degrees) { return image.transformed(QTransform().rotate(degrees)); };
    switch (orientation) {
        case 2:
            return image.flipped(Qt::Horizontal);
        case 3:
            return rotated(180);
        case 4:
            return image.flipped(Qt::Vertical);
        case 5:
            return rotated(90).flipped(Qt::Horizontal);
        case 6:
            return rotated(90);
        case 7:
            return rotated(90).flipped(Qt::Vertical);
        case 8:
            return rotated(270);
        default:
            return image;
    }
}

// 用 WIC 解码第一帧，转成 QImage 并按 EXIF 方向转正
QImage decode_with_wic(IWICImagingFactory* factory, IWICBitmapDecoder* decoder) {
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(decoder->GetFrame(0, &frame)) || FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr,
                                     0.0, WICBitmapPaletteTypeCustom))) {
        return {};
    }
    UINT width = 0;
    UINT height = 0;
    if (FAILED(converter->GetSize(&width, &height)) || width == 0 || height == 0 ||
        static_cast<qint64>(width) * height > kMaxDecodePixels) {
        return {};
    }
    // 预乘 alpha 的 BGRA，内存布局和 QImage 的 ARGB32_Premultiplied 一致，直接解到它的缓冲里
    QImage image(static_cast<int>(width), static_cast<int>(height), QImage::Format_ARGB32_Premultiplied);
    if (image.isNull() || FAILED(converter->CopyPixels(nullptr, static_cast<UINT>(image.bytesPerLine()),
                                                       static_cast<UINT>(image.sizeInBytes()), image.bits()))) {
        return {};
    }
    return apply_orientation(image, exif_orientation(decoder, frame.Get()));
}

// 从内存解码（解密后的图片只放在内存里，不写到硬盘上）
QImage load_with_wic(const QByteArray& data) {
    const ComInit com;
    const ComPtr<IWICImagingFactory> factory = wic_factory();
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    if (!factory || data.isEmpty() || FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<char*>(data.constData())),
                                            static_cast<DWORD>(data.size()))) ||
        FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder))) {
        return {};
    }
    return decode_with_wic(factory.Get(), decoder.Get());
}

QImage load_with_wic(const QString& path) {
    const ComInit com;
    const ComPtr<IWICImagingFactory> factory = wic_factory();
    if (!factory) {
        return {};
    }
    const std::wstring file = QDir::toNativeSeparators(path).toStdWString();
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                                  &decoder))) {
        return {};
    }
    return decode_with_wic(factory.Get(), decoder.Get());
}
#else
QString save_jpeg(const QImage& image, const QString& path) {
    if (!image.save(path, "JPEG", 92)) {
        return QStringLiteral("无法写入 JPG 文件，请检查文件夹是否存在、有没有写入权限");
    }
    return {};
}

QImage load_with_wic(const QByteArray& /*data*/) { return {}; }
QImage load_with_wic(const QString& /*path*/) { return {}; }
#endif

}  // namespace

QString screenshot_base_name() {
    return QStringLiteral("截图 %1").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH-mm-ss")));
}

QString unique_file_path(const QString& folder, const QString& base_name, const QString& extension) {
    const QDir dir(folder);
    QString path = dir.filePath(QStringLiteral("%1.%2").arg(base_name, extension));
    // 同一秒里连截两张（或者文件已存在）就加序号
    for (int n = 2; QFileInfo::exists(path); ++n) {
        path = dir.filePath(QStringLiteral("%1 (%2).%3").arg(base_name).arg(n).arg(extension));
    }
    return QDir::toNativeSeparators(path);
}

QString save_image(const QImage& image, const QString& path) {
    if (image.isNull()) {
        return QStringLiteral("图片是空的");
    }
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix == QLatin1String("jpg") || suffix == QLatin1String("jpeg")) {
        return save_jpeg(image, path);
    }
    const char* format = suffix == QLatin1String("bmp") ? "BMP" : "PNG";
    if (!image.save(path, format)) {
        return QStringLiteral("无法写入文件，请检查文件夹是否存在、有没有写入权限");
    }
    return {};
}

QImage load_image(const QString& path) {
    QImageReader reader(path);
    reader.setAutoTransform(true);  // 按 EXIF 方向转正（Qt 能读的格式）
    QImage image = reader.read();
    if (!image.isNull()) {
        return image;
    }
    image = load_with_wic(path);
    if (image.isNull()) {
        log_debug("读不了图片：{}", path.toStdString());
    }
    return image;
}

QImage load_image_data(const QByteArray& data) {
    QBuffer buffer;
    buffer.setData(data);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    reader.setAutoTransform(true);
    const QImage image = reader.read();
    return image.isNull() ? load_with_wic(data) : image;
}

QString move_to_recycle_bin(const QString& path) {
#if defined(_WIN32)
    const QString native = QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath());
    // 先确认这个盘有回收站：没有时 FOF_ALLOWUNDO 也会直接永久删除，宁可不删
    const QString root = QDir::toNativeSeparators(QFileInfo(native).absolutePath().left(3));
    SHQUERYRBINFO info{};
    info.cbSize = sizeof(info);
    if (FAILED(SHQueryRecycleBinW(reinterpret_cast<const wchar_t*>(root.utf16()), &info))) {
        return QStringLiteral("这个位置没有回收站（比如 U 盘、网络文件夹），为免永久删除，没有删");
    }
    // SHFileOperation 要求路径列表以两个 \0 结尾
    std::wstring from = native.toStdWString();
    from.push_back(L'\0');
    SHFILEOPSTRUCTW operation{};
    operation.wFunc = FO_DELETE;
    operation.pFrom = from.c_str();
    operation.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
    const int result = SHFileOperationW(&operation);
    if (result != 0 || operation.fAnyOperationsAborted) {
        return QStringLiteral("没能移到回收站（错误码 %1），文件可能正被别的程序占用").arg(result);
    }
    return {};
#else
    if (!QFile::moveToTrash(QFileInfo(path).absoluteFilePath())) {
        return QStringLiteral("无法将文件移到废纸篓，请检查文件权限或是否位于只读卷");
    }
    return {};
#endif
}

std::optional<QString> save_image_as(const QImage& image, QWidget* parent, const QString& folder) {
    QDir().mkpath(folder);
    const QString png_filter = QStringLiteral("PNG 图片 (*.png)");
    const QString jpg_filter = QStringLiteral("JPG 图片 (*.jpg *.jpeg)");
    const QString bmp_filter = QStringLiteral("BMP 图片 (*.bmp)");
    QString selected = png_filter;
    QString path = QFileDialog::getSaveFileName(
        parent, QStringLiteral("保存截图"), unique_file_path(folder, screenshot_base_name(), QStringLiteral("png")),
        QStringList{png_filter, jpg_filter, bmp_filter}.join(QStringLiteral(";;")), &selected);
    if (path.isEmpty()) {
        return std::nullopt;
    }
    // 用户自己删掉了扩展名时，按选中的类型补上
    if (QFileInfo(path).suffix().isEmpty()) {
        path += selected == jpg_filter ? QStringLiteral(".jpg")
                                       : (selected == bmp_filter ? QStringLiteral(".bmp") : QStringLiteral(".png"));
    }
    const QString error = save_image(image, path);
    if (!error.isEmpty()) {
        QMessageBox::warning(parent, QStringLiteral("保存失败"), error);
        return std::nullopt;
    }
    return QDir::toNativeSeparators(path);
}

void copy_image_to_clipboard(const QImage& image) {
    if (image.isNull()) {
        return;
    }
    QByteArray png_bytes;
    {
        QBuffer buffer(&png_bytes);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "PNG");
    }

    auto* mime = new QMimeData();
    mime->setImageData(image);
    if (!png_bytes.isEmpty()) {
        // 同时提供标准 MIME 与 Windows 注册名 "PNG"，让浏览器、Electron、Office 直接取无损 PNG
        mime->setData(QStringLiteral("PNG"), png_bytes);
        mime->setData(QStringLiteral("image/png"), png_bytes);

        // 同时落盘一份自动轮转的临时无损 PNG 并附带 FileDrop（与 PixPin / 企微截图一致），
        // 避免聊天软件收到裸 DIB 后低效转存或误判，亦支持在资源管理器里直接 Ctrl+V 粘贴出 PNG 文件
        const QString clip_dir =
            QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
                .filePath(QStringLiteral("clipboard"));
        QDir dir(clip_dir);
        if (dir.mkpath(QStringLiteral("."))) {
            const QString base = QStringLiteral("ST-Player_%1")
                                     .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss_zzz")));
            const QString path = unique_file_path(clip_dir, base, QStringLiteral("png"));
            QSaveFile file(path);
            if (file.open(QIODevice::WriteOnly) && file.write(png_bytes) == png_bytes.size() && file.commit()) {
                mime->setUrls({QUrl::fromLocalFile(path)});
                // 自动清理旧的剪贴板缓存，只保留最近 12 张
                constexpr qsizetype kKeepClipboardFiles = 12;
                const QStringList existing =
                    dir.entryList({QStringLiteral("ST-Player_*.png")}, QDir::Files, QDir::Time);
                for (qsizetype i = kKeepClipboardFiles; i < existing.size(); ++i) {
                    QFile::remove(dir.filePath(existing.at(i)));
                }
            }
        }
    }
    QGuiApplication::clipboard()->setMimeData(mime);
}

void reveal_in_explorer(const QString& path) {
#if defined(_WIN32)
    QProcess process;
    process.setProgram(QStringLiteral("explorer.exe"));
    // /select 的参数格式比较特殊，路径要整体加引号，所以用原样传参
    process.setNativeArguments(QStringLiteral("/select,\"%1\"").arg(QDir::toNativeSeparators(path)));
    process.startDetached();
#elif defined(__APPLE__)
    QProcess::startDetached(QStringLiteral("open"), {QStringLiteral("-R"), QFileInfo(path).absoluteFilePath()});
#else
    QProcess::startDetached(QStringLiteral("xdg-open"), {QFileInfo(path).absolutePath()});
#endif
}

}  // namespace mp::ui
