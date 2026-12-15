#include "recorder/win_util.h"

#include <audioclient.h>
#include <dxgi1_2.h>

#include <format>
#include <stdexcept>

namespace mp::win {

namespace {

// HRESULT_FROM_WIN32(ERROR_NOT_FOUND)：没有默认音频设备时 WASAPI 返回它。
// HRESULT_FROM_WIN32 是内联函数，不能用在 case 标签里，所以写成常量
constexpr HRESULT kErrorNotFound = static_cast<HRESULT>(0x80070490L);

// 系统消息表里没有、或者说得太含糊的错误，自己给出说明
const char* known_error(HRESULT hr) {
    switch (hr) {
        case DXGI_ERROR_UNSUPPORTED:
            return "当前显卡或系统不支持桌面复制（远程桌面、基本显示适配器等环境下可能不可用）";
        case DXGI_ERROR_NOT_CURRENTLY_AVAILABLE:
            return "同时在录屏的程序太多，请先关闭其它录屏软件";
        case DXGI_ERROR_SESSION_DISCONNECTED:
            return "远程会话已断开";
        case E_ACCESSDENIED:
            return "没有权限（可能正处在锁屏、UAC 弹窗等安全桌面）";
        case AUDCLNT_E_DEVICE_INVALIDATED:
            return "音频设备已被移除或停用";
        case AUDCLNT_E_UNSUPPORTED_FORMAT:
            return "音频设备的格式不受支持";
        case AUDCLNT_E_SERVICE_NOT_RUNNING:
            return "Windows 音频服务没有运行";
        case kErrorNotFound:
            return "找不到设备";
        default:
            return nullptr;
    }
}

}  // namespace

std::string hresult_text(HRESULT hr) {
    const auto code = static_cast<unsigned long>(hr);
    if (const char* text = known_error(hr)) {
        return std::format("{}（0x{:08X}）", text, code);
    }
    wchar_t* buffer = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
        static_cast<DWORD>(hr), 0, reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
    std::string message;
    if (length > 0 && buffer != nullptr) {
        message = to_utf8(std::wstring_view(buffer, length));
        while (!message.empty() && (message.back() == '\n' || message.back() == '\r' || message.back() == ' ')) {
            message.pop_back();
        }
    }
    LocalFree(buffer);
    return message.empty() ? std::format("错误码 0x{:08X}", code) : std::format("{}（0x{:08X}）", message, code);
}

void check(HRESULT hr, std::string_view what) {
    if (FAILED(hr)) {
        throw std::runtime_error(std::format("{}失败：{}", what, hresult_text(hr)));
    }
}

std::wstring to_wide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), size);
    return wide;
}

std::string to_utf8(std::wstring_view wide) {
    if (wide.empty()) {
        return {};
    }
    const int size =
        WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    std::string utf8(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), size, nullptr, nullptr);
    return utf8;
}

std::int64_t qpc_now_100ns() {
    static const std::int64_t frequency = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f.QuadPart;
    }();
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);
    // 先除后乘会丢精度，先乘可能溢出：拆成整数部分和余数分别换算
    const std::int64_t seconds = counter.QuadPart / frequency;
    const std::int64_t remainder = counter.QuadPart % frequency;
    constexpr std::int64_t kUnitsPerSecond = 10'000'000;
    return seconds * kUnitsPerSecond + remainder * kUnitsPerSecond / frequency;
}

ComScope::ComScope() {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    initialized_ = SUCCEEDED(hr);  // RPC_E_CHANGED_MODE：已是单线程套间，照样能用
}

ComScope::~ComScope() {
    if (initialized_) {
        CoUninitialize();
    }
}

}  // namespace mp::win
