#include "ocr_service.h"

#include <QBuffer>
#include <QMetaObject>
#include <QPainter>
#include <QPointer>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

#include "cloud_ocr.h"
#include "core/ocr_text.h"
#include "ocr/ocr.h"

namespace mp::ui {

namespace {

constexpr int kWindowsMaxSide = 8000;     // Windows 识别引擎最长边上限 10000 像素（本机实测），留点余量
constexpr int kWindowsUpscaleWidth = 3000;  // 宽不超过 3000 像素的图放大 2 倍再给 Windows 引擎：它认小字很吃力，
                                            // 屏幕截图里常见的 12~14 像素的字放大后准确率明显提高
constexpr int kCloudMaxSide = 8000;       // 腾讯云边长上限 10000、百度 8192 像素
constexpr int kLlmMaxSide = 4000;         // 大模型看图会把大图缩小，一段太长字就糊了，切短一些
constexpr int kCloudUpscaleBelow = 1200;  // 云端引擎认小字没问题，只有很小的选区（最长边不到 1200）放大 2 倍
constexpr int kMinSide = 40;              // 上传的图边长至少 40 像素（腾讯云要求 20、百度 15），不够就补白边
constexpr qint64 kMaxPngBytes = 4'500'000;  // 上传的 PNG 不超过 4.5 MB（Base64 后约 6 MB，几家的上限都在 7 MB 以上）
constexpr int kTileOverlap = 200;         // 长图分段时相邻两段重叠 200 像素：跨在分界线上的那行至少在一段里是完整的

// 长图分段识别的一段：rect 是这段在原图里的范围，[own_top, own_bottom) 是它"负责"的纵向区间——
// 一行的中心落在这里才算这段的结果，重叠部分的行不会被两段各算一次
struct Tile {
    QRect rect;
    int own_top = 0;
    int own_bottom = 0;
};

// 竖着切：每段原图高度不超过 tile_height，相邻两段重叠 overlap 像素
std::vector<Tile> plan_tiles(QSize size, int tile_height, int overlap) {
    if (size.height() <= tile_height) {
        return {{QRect(QPoint(0, 0), size), 0, size.height()}};
    }
    std::vector<Tile> tiles;
    const int step = std::max(1, tile_height - overlap);
    for (int top = 0; top < size.height(); top += step) {
        const int height = std::min(tile_height, size.height() - top);
        const bool first = top == 0;
        const bool last = top + height >= size.height();
        tiles.push_back({QRect(0, top, size.width(), height), first ? top : top + overlap / 2,
                         last ? size.height() : top + height - overlap / 2});
        if (last) {
            break;
        }
    }
    return tiles;
}

// 识别前放大多少倍；特别宽的图（超过引擎上限）只能缩小
qreal choose_scale(QSize size, OcrProvider provider, int max_side) {
    qreal scale = 1.0;
    if (provider == OcrProvider::Windows) {
        scale = size.width() <= kWindowsUpscaleWidth ? 2.0 : 1.0;
    } else if (std::max(size.width(), size.height()) < kCloudUpscaleBelow) {
        scale = 2.0;
    }
    if (size.width() * scale > max_side) {
        scale = static_cast<qreal>(max_side) / size.width();
    }
    return scale;
}

QImage scaled_part(const QImage& image, const QRect& rect, qreal scale) {
    const QImage part = rect == image.rect() ? image : image.copy(rect);
    if (qFuzzyCompare(scale, 1.0)) {
        return part;
    }
    const QSize size(std::max(1, qRound(part.width() * scale)), std::max(1, qRound(part.height() * scale)));
    return part.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
}

// 本地识别一段，坐标换算回原图，只留中心落在这段负责区间里的行
std::expected<std::vector<TextLine>, QString> recognize_tile_windows(const QImage& image, const Tile& tile, qreal scale,
                                                                     const std::string& language) {
    const QImage prepared = scaled_part(image, tile.rect, scale).convertToFormat(QImage::Format_RGB32);
    const OcrImage input{prepared.constBits(), prepared.width(), prepared.height(),
                         static_cast<int>(prepared.bytesPerLine())};
    const std::expected<OcrResult, std::string> recognized = recognize_text(input, language);
    if (!recognized) {
        return std::unexpected(QString::fromStdString(recognized.error()));
    }
    std::vector<TextLine> lines;
    for (const OcrLine& line : recognized->lines) {
        const QRectF box = QRectF(line.left / scale, line.top / scale, line.width / scale, line.height / scale)
                               .translated(tile.rect.topLeft());
        if (box.center().y() >= tile.own_top && box.center().y() < tile.own_bottom) {
            lines.push_back({QString::fromStdString(line.text), box, line.height / scale});
        }
    }
    return lines;
}

QByteArray encode_png(const QImage& image) {
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return bytes;
}

// 云端识字要上传的几段图：切段、放大或缩小、太小的补白边、编码成 PNG（太大的再缩小）
std::vector<OcrUpload> prepare_uploads(const QImage& image, OcrProvider provider) {
    const int max_side = provider == OcrProvider::OpenAi ? kLlmMaxSide : kCloudMaxSide;
    // 大模型的结果没有位置，重叠部分去不了重，所以不重叠
    const int overlap = provider == OcrProvider::OpenAi ? 0 : kTileOverlap;
    const qreal scale = choose_scale(image.size(), provider, max_side);
    std::vector<OcrUpload> uploads;
    for (const Tile& tile : plan_tiles(image.size(), static_cast<int>(max_side / scale), overlap)) {
        QImage part = scaled_part(image, tile.rect, scale).convertToFormat(QImage::Format_RGB32);
        qreal part_scale = scale;
        if (part.width() < kMinSide || part.height() < kMinSide) {
            // 补在右边、下边：原点不动，坐标不用改
            QImage padded(std::max(part.width(), kMinSide), std::max(part.height(), kMinSide), QImage::Format_RGB32);
            padded.fill(Qt::white);
            QPainter painter(&padded);
            painter.drawImage(0, 0, part);
            painter.end();
            part = padded;
        }
        QByteArray png = encode_png(part);
        for (int attempt = 0; attempt < 4 && png.size() > kMaxPngBytes; ++attempt) {
            // 太大（多半是照片、渐变背景）：按面积比例缩小再编码，留一成余量
            const qreal factor = std::sqrt(static_cast<qreal>(kMaxPngBytes) / static_cast<qreal>(png.size())) * 0.9;
            part = part.scaled(std::max(1, qRound(part.width() * factor)), std::max(1, qRound(part.height() * factor)),
                               Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
            part_scale *= factor;
            png = encode_png(part);
        }
        uploads.push_back({png.toBase64(), tile.rect.topLeft(), part_scale, tile.own_top, tile.own_bottom});
    }
    return uploads;
}

}  // namespace

OcrService::OcrService(QObject* parent) : QObject(parent) {}

OcrService::~OcrService() {
    for (Job& job : jobs_) {
        job.thread.join();  // 识别最多几秒；结果投递给本对象，随本对象析构一起丢弃
    }
}

void OcrService::reap() {
    std::erase_if(jobs_, [](Job& job) {
        if (!job.done->load()) {
            return false;
        }
        job.thread.join();
        return true;
    });
}

void OcrService::recognize(const QImage& image, QObject* context, Callback callback) {
    recognize(image, AppSettings::load(), true, context, std::move(callback));
}

void OcrService::recognize(const QImage& image, const AppSettings& settings, bool fallback, QObject* context,
                           Callback callback) {
    reap();
    if (settings.ocr.provider == OcrProvider::Windows) {
        run_windows(image, settings.ocr.windows_language, QString(), context, std::move(callback));
    } else {
        run_cloud(image, settings, fallback, context, std::move(callback));
    }
}

void OcrService::run_windows(const QImage& image, const QString& language, const QString& notice, QObject* context,
                             Callback callback) {
    auto done = std::make_shared<std::atomic<bool>>(false);
    const QPointer<QObject> target(context);
    // QImage 是隐式共享的，交给工作线程只多一个引用；缩放、裁剪都在工作线程里做，不卡界面
    std::thread worker([this, image, language = language.toStdString(), notice, target, callback = std::move(callback),
                        done] {
        const qreal scale = choose_scale(image.size(), OcrProvider::Windows, kWindowsMaxSide);
        Result result = OcrOutcome{{}, ocr_provider_name(OcrProvider::Windows), notice};
        for (const Tile& tile : plan_tiles(image.size(), static_cast<int>(kWindowsMaxSide / scale), kTileOverlap)) {
            std::expected<std::vector<TextLine>, QString> part = recognize_tile_windows(image, tile, scale, language);
            if (!part) {
                result = std::unexpected(notice.isEmpty() ? part.error() : notice + QLatin1Char('\n') + part.error());
                break;
            }
            result->lines.insert(result->lines.end(), part->begin(), part->end());
        }
        // 结果投递回界面线程；接收结果的窗口已经被用户关掉的话就不管了
        QMetaObject::invokeMethod(
            this,
            [target, callback, result] {
                if (target) {
                    callback(result);
                }
            },
            Qt::QueuedConnection);
        done->store(true);
    });
    jobs_.push_back({std::move(worker), done});
}

void OcrService::run_cloud(const QImage& image, const AppSettings& settings, bool fallback, QObject* context,
                           Callback callback) {
    auto done = std::make_shared<std::atomic<bool>>(false);
    const QPointer<QObject> target(context);
    // 大图编码 PNG 要几百毫秒：在工作线程里切段、编码，编好后回到界面线程发请求
    std::thread worker([this, image, settings, fallback, target, callback = std::move(callback), done] {
        auto uploads = std::make_shared<std::vector<OcrUpload>>(prepare_uploads(image, settings.ocr.provider));
        QMetaObject::invokeMethod(
            this,
            [this, image, settings, fallback, target, callback, uploads] {
                if (!target) {
                    return;
                }
                const QString engine = ocr_provider_name(settings.ocr.provider);
                auto* cloud = new CloudOcr(
                    settings, std::move(*uploads),
                    [this, image, settings, fallback, target, callback, engine](const OcrLines& lines) {
                        if (!target) {
                            return;
                        }
                        if (lines) {
                            callback(OcrOutcome{*lines, engine, QString()});
                        } else if (!fallback) {
                            callback(std::unexpected(lines.error()));
                        } else {
                            // 云端没成功（没网、密钥不对、额度用完……）：改用 Windows 自带识别，同时告诉用户原因
                            run_windows(image, settings.ocr.windows_language,
                                        QStringLiteral("%1没成功，已改用 Windows 自带识别。原因：%2").arg(engine, lines.error()),
                                        target, callback);
                        }
                    },
                    this);
                cloud->start();
            },
            Qt::QueuedConnection);
        done->store(true);
    });
    jobs_.push_back({std::move(worker), done});
}

std::vector<TextLine> group_paragraphs(const std::vector<TextLine>& lines) {
    std::vector<OcrLineBox> boxes;
    boxes.reserve(lines.size());
    for (const TextLine& line : lines) {
        boxes.push_back({line.text.toStdString(), line.box.left(), line.box.top(), line.box.width(), line.box.height()});
    }
    std::vector<TextLine> paragraphs;
    for (const std::vector<std::size_t>& group : group_ocr_paragraphs(boxes)) {
        std::vector<std::string> texts;
        QRectF box;
        qreal heights = 0.0;
        for (const std::size_t index : group) {
            texts.push_back(boxes[index].text);
            box = box.isNull() ? lines[index].box : box.united(lines[index].box);
            heights += lines[index].box.height();
        }
        paragraphs.push_back({QString::fromStdString(join_ocr_lines(texts)), box,
                              heights / static_cast<qreal>(group.size())});
    }
    return paragraphs;
}

QString lines_text(const std::vector<TextLine>& lines) {
    QStringList texts;
    for (const TextLine& line : lines) {
        texts << line.text;
    }
    return texts.join(QLatin1Char('\n'));
}

}  // namespace mp::ui
