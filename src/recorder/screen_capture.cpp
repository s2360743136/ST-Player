#include "recorder/screen_capture.h"

#include <d3d11.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <format>
#include <stdexcept>

#include "core/log.h"
#include "recorder/win_util.h"

namespace mp {

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kFirstFrameTimeoutMs = 500;  // 刚建好时等第一帧的最长时间

struct FoundOutput {
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput1> output;
    ScreenInfo info;
};

bool is_primary(HMONITOR monitor) {
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    return GetMonitorInfoW(monitor, &mi) != 0 && (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
}

// 遍历所有显卡的所有输出口，收集接在桌面上的显示器
std::vector<FoundOutput> find_outputs() {
    ComPtr<IDXGIFactory1> factory;
    win::check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "创建 DXGI 工厂");
    std::vector<FoundOutput> result;
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT a = 0; factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
        ComPtr<IDXGIOutput> output;
        for (UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o) {
            DXGI_OUTPUT_DESC desc{};
            if (FAILED(output->GetDesc(&desc)) || !desc.AttachedToDesktop) {
                continue;
            }
            FoundOutput found;
            found.adapter = adapter;
            if (FAILED(output.As(&found.output))) {
                continue;
            }
            const RECT& r = desc.DesktopCoordinates;
            found.info.device_name = win::to_utf8(desc.DeviceName);
            found.info.left = r.left;
            found.info.top = r.top;
            found.info.width = r.right - r.left;
            found.info.height = r.bottom - r.top;
            found.info.primary = is_primary(desc.Monitor);
            result.push_back(std::move(found));
        }
    }
    return result;
}

int even(int value) { return value & ~1; }

}  // namespace

std::vector<ScreenInfo> enumerate_screens() {
    std::vector<ScreenInfo> screens;
    for (FoundOutput& found : find_outputs()) {
        screens.push_back(found.info);
    }
    // 主屏排在最前面，其余按位置从左到右
    std::stable_sort(screens.begin(), screens.end(), [](const ScreenInfo& a, const ScreenInfo& b) {
        if (a.primary != b.primary) {
            return a.primary;
        }
        return a.left < b.left;
    });
    return screens;
}

struct ScreenCapture::Impl {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutput1> output;
    ComPtr<IDXGIOutputDuplication> duplication;
    ComPtr<ID3D11Texture2D> staging;  // 只有录制区域那么大，CPU 可读

    int screen_width = 0;
    int screen_height = 0;
    CaptureRegion region;          // 实际录制的区域（已裁到屏幕内、对齐成偶数）
    std::vector<std::uint8_t> desktop;  // 最近一帧桌面画面（不含鼠标），区域大小
    bool draw_cursor = true;
    bool have_frame = false;

    // 鼠标指针：位置/可见性随帧更新，形状只在变化时给出
    bool pointer_visible = false;
    POINT pointer_pos{};
    std::vector<std::uint8_t> pointer_shape;
    DXGI_OUTDUPL_POINTER_SHAPE_INFO pointer_info{};

    // 建立桌面复制。暂时建不起来（如正处在锁屏、UAC 等安全桌面）时：
    // must_succeed 为 true 就抛异常，否则返回 false，稍后再试
    bool create_duplication(bool must_succeed);
    void acquire(UINT timeout_ms);
    void copy_desktop(ID3D11Texture2D* texture);
    void draw_pointer(std::uint8_t* out) const;
};

ScreenCapture::ScreenCapture(const std::string& device_name, const std::optional<CaptureRegion>& region,
                             bool draw_cursor)
    : impl_(std::make_unique<Impl>()) {
    std::vector<FoundOutput> outputs = find_outputs();
    if (outputs.empty()) {
        throw std::runtime_error("没有找到可以录制的显示器");
    }
    auto it = std::find_if(outputs.begin(), outputs.end(), [&](const FoundOutput& f) {
        return device_name.empty() ? f.info.primary : f.info.device_name == device_name;
    });
    if (it == outputs.end()) {
        if (!device_name.empty()) {
            throw std::runtime_error(std::format("找不到显示器 {}（可能已断开）", device_name));
        }
        it = outputs.begin();
    }

    // 设备必须建在这块显示器所在的显卡上，否则桌面复制会失败（双显卡笔记本常见）
    win::check(D3D11CreateDevice(it->adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                 D3D11_SDK_VERSION, &impl_->device, nullptr, &impl_->context),
               "创建 Direct3D 设备");
    impl_->output = it->output;
    impl_->draw_cursor = draw_cursor;
    impl_->create_duplication(true);

    // 录制区域：裁到屏幕范围内，宽高取偶数
    CaptureRegion r = region.value_or(CaptureRegion{0, 0, impl_->screen_width, impl_->screen_height});
    r.x = std::clamp(r.x, 0, impl_->screen_width - 2);
    r.y = std::clamp(r.y, 0, impl_->screen_height - 2);
    r.width = even(std::clamp(r.width, 2, impl_->screen_width - r.x));
    r.height = even(std::clamp(r.height, 2, impl_->screen_height - r.y));
    impl_->region = r;
    impl_->desktop.assign(static_cast<std::size_t>(r.width) * r.height * 4, 0);

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(r.width);
    desc.Height = static_cast<UINT>(r.height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    win::check(impl_->device->CreateTexture2D(&desc, nullptr, &impl_->staging), "创建抓屏缓冲");

    // 刚建好时桌面复制会马上给出一张完整画面，先拿到它，避免第一帧是黑的
    impl_->acquire(kFirstFrameTimeoutMs);
    log_info("录屏：{} {}x{}，区域 {}x{}+{}+{}", it->info.device_name, impl_->screen_width, impl_->screen_height,
             r.width, r.height, r.x, r.y);
}

ScreenCapture::~ScreenCapture() = default;

int ScreenCapture::width() const { return impl_->region.width; }

int ScreenCapture::height() const { return impl_->region.height; }

bool ScreenCapture::Impl::create_duplication(bool must_succeed) {
    duplication.Reset();
    // 优先用 DuplicateOutput1 指定 8 位 BGRA：开了 HDR 的屏幕也能拿到正常的 SDR 画面
    HRESULT hr = E_NOINTERFACE;
    ComPtr<IDXGIOutput5> output5;
    if (SUCCEEDED(output.As(&output5))) {
        const DXGI_FORMAT formats[] = {DXGI_FORMAT_B8G8R8A8_UNORM};
        hr = output5->DuplicateOutput1(device.Get(), 0, 1, formats, &duplication);
    }
    if (FAILED(hr)) {
        hr = output->DuplicateOutput(device.Get(), &duplication);
    }
    if (FAILED(hr)) {
        if (must_succeed) {
            win::check(hr, "开始桌面复制");
        }
        log_debug("桌面复制暂时不可用：{}", win::hresult_text(hr));
        duplication.Reset();
        return false;
    }

    DXGI_OUTDUPL_DESC desc{};
    duplication->GetDesc(&desc);
    if (desc.Rotation != DXGI_MODE_ROTATION_IDENTITY && desc.Rotation != DXGI_MODE_ROTATION_UNSPECIFIED) {
        throw std::runtime_error("暂不支持录制旋转过的屏幕（竖屏）");
    }
    const int width = static_cast<int>(desc.ModeDesc.Width);
    const int height = static_cast<int>(desc.ModeDesc.Height);
    if (screen_width != 0 && (width != screen_width || height != screen_height)) {
        // 录制中途改了分辨率：区域和缓冲都是按原尺寸建的，没法继续
        throw std::runtime_error("录制过程中屏幕分辨率改变了");
    }
    screen_width = width;
    screen_height = height;
    return true;
}

void ScreenCapture::Impl::acquire(UINT timeout_ms) {
    if (!duplication && !create_duplication(false)) {
        return;  // 还建不起来（如仍在安全桌面），沿用上一帧
    }
    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> resource;
    const HRESULT hr = duplication->AcquireNextFrame(timeout_ms, &info, &resource);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
        return;  // 桌面没变化，沿用上一帧
    }
    if (hr == DXGI_ERROR_ACCESS_LOST) {
        // 切换到安全桌面（UAC、锁屏）、全屏程序切换显示模式等情况会丢失复制，重建即可；
        // 重建失败就先沿用旧画面，下一帧再试。分辨率变了则抛异常结束录制
        create_duplication(false);
        return;
    }
    win::check(hr, "获取屏幕画面");

    // LastPresentTime 为 0 表示只有鼠标动了、桌面画面没变
    if (info.LastPresentTime.QuadPart != 0 || !have_frame) {
        ComPtr<ID3D11Texture2D> texture;
        if (SUCCEEDED(resource.As(&texture))) {
            copy_desktop(texture.Get());
            have_frame = true;
        }
    }
    if (info.LastMouseUpdateTime.QuadPart != 0) {
        pointer_visible = info.PointerPosition.Visible != 0;
        pointer_pos = info.PointerPosition.Position;
    }
    if (info.PointerShapeBufferSize > 0) {
        pointer_shape.resize(info.PointerShapeBufferSize);
        UINT required = 0;
        if (FAILED(duplication->GetFramePointerShape(info.PointerShapeBufferSize, pointer_shape.data(), &required,
                                                     &pointer_info))) {
            pointer_shape.clear();
        }
    }
    duplication->ReleaseFrame();
}

void ScreenCapture::Impl::copy_desktop(ID3D11Texture2D* texture) {
    // 只把录制区域从显存拷到内存，录小区域时省不少带宽
    D3D11_BOX box{};
    box.left = static_cast<UINT>(region.x);
    box.top = static_cast<UINT>(region.y);
    box.right = static_cast<UINT>(region.x + region.width);
    box.bottom = static_cast<UINT>(region.y + region.height);
    box.front = 0;
    box.back = 1;
    context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, texture, 0, &box);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
        return;
    }
    const auto row_bytes = static_cast<std::size_t>(region.width) * 4;
    const auto* src = static_cast<const std::uint8_t*>(mapped.pData);
    for (int y = 0; y < region.height; ++y) {
        std::memcpy(desktop.data() + y * row_bytes, src + static_cast<std::size_t>(y) * mapped.RowPitch, row_bytes);
    }
    context->Unmap(staging.Get(), 0);
}

void ScreenCapture::Impl::draw_pointer(std::uint8_t* out) const {
    if (pointer_shape.empty()) {
        return;
    }
    const bool monochrome = pointer_info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
    const int shape_width = static_cast<int>(pointer_info.Width);
    // 单色指针的数据是上下两半：上半是 AND 掩码，下半是 XOR 掩码
    const int shape_height = static_cast<int>(monochrome ? pointer_info.Height / 2 : pointer_info.Height);
    const int pitch = static_cast<int>(pointer_info.Pitch);
    // 指针位置是相对整块屏幕的，换算到录制区域里
    const int origin_x = pointer_pos.x - region.x;
    const int origin_y = pointer_pos.y - region.y;

    for (int sy = 0; sy < shape_height; ++sy) {
        const int dy = origin_y + sy;
        if (dy < 0 || dy >= region.height) {
            continue;
        }
        for (int sx = 0; sx < shape_width; ++sx) {
            const int dx = origin_x + sx;
            if (dx < 0 || dx >= region.width) {
                continue;
            }
            std::uint8_t* dst = out + (static_cast<std::size_t>(dy) * region.width + dx) * 4;
            std::uint32_t pixel = 0;
            std::memcpy(&pixel, dst, 4);

            if (monochrome) {
                const std::uint8_t bit = static_cast<std::uint8_t>(0x80 >> (sx % 8));
                const bool and_bit = (pointer_shape[static_cast<std::size_t>(sy * pitch + sx / 8)] & bit) != 0;
                const bool xor_bit =
                    (pointer_shape[static_cast<std::size_t>((sy + shape_height) * pitch + sx / 8)] & bit) != 0;
                pixel = (pixel & (and_bit ? 0xFFFFFFFFu : 0xFF000000u)) ^ (xor_bit ? 0x00FFFFFFu : 0u);
            } else {
                std::uint32_t src = 0;
                std::memcpy(&src, pointer_shape.data() + static_cast<std::size_t>(sy) * pitch + sx * 4, 4);
                const std::uint32_t alpha = src >> 24;
                if (pointer_info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR) {
                    // 带掩码的彩色指针：掩码为 0 直接替换，为 0xFF 和背景异或（如文本输入光标）
                    pixel = alpha == 0 ? (src | 0xFF000000u) : ((pixel ^ src) | 0xFF000000u);
                } else {
                    // 普通彩色指针：按透明度混合
                    std::uint32_t mixed = 0xFF000000u;
                    for (int shift = 0; shift < 24; shift += 8) {
                        const std::uint32_t s = (src >> shift) & 0xFF;
                        const std::uint32_t d = (pixel >> shift) & 0xFF;
                        mixed |= ((s * alpha + d * (255 - alpha)) / 255) << shift;
                    }
                    pixel = mixed;
                }
            }
            std::memcpy(dst, &pixel, 4);
        }
    }
}

void ScreenCapture::grab(std::uint8_t* out) {
    impl_->acquire(0);  // 不等待：有新画面就更新，没有就用上一帧
    std::memcpy(out, impl_->desktop.data(), impl_->desktop.size());
    if (impl_->draw_cursor && impl_->pointer_visible) {
        impl_->draw_pointer(out);
    }
}

}  // namespace mp
