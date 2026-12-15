#include "recorder/audio_capture.h"

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <ksmedia.h>
#include <wrl/client.h>

#include <condition_variable>
#include <exception>
#include <format>
#include <future>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include "core/log.h"
#include "ffmpeg/av.h"
#include "recorder/win_util.h"

namespace mp {

using Microsoft::WRL::ComPtr;

namespace {

constexpr REFERENCE_TIME kBufferDuration = 2'000'000;  // 设备缓冲 200ms（单位 100ns），轮询有余量
constexpr auto kPollInterval = std::chrono::milliseconds(10);

// PKEY_Device_FriendlyName。自己定义一份，省得为了一个常量去处理 INITGUID
const PROPERTYKEY kFriendlyNameKey = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

const char* source_label(AudioSource source) { return source == AudioSource::System ? "系统声音" : "麦克风"; }

// 回环录制用默认播放设备，麦克风用默认录音设备
ComPtr<IMMDevice> default_device(AudioSource source) {
    ComPtr<IMMDeviceEnumerator> enumerator;
    win::check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)),
               "创建音频设备枚举器");
    ComPtr<IMMDevice> device;
    const EDataFlow flow = source == AudioSource::System ? eRender : eCapture;
    const HRESULT hr = enumerator->GetDefaultAudioEndpoint(flow, eConsole, &device);
    if (FAILED(hr)) {
        throw std::runtime_error(std::format("找不到可用的{}设备：{}", source == AudioSource::System ? "播放" : "录音",
                                             win::hresult_text(hr)));
    }
    return device;
}

std::string friendly_name(IMMDevice* device) {
    ComPtr<IPropertyStore> store;
    if (FAILED(device->OpenPropertyStore(STGM_READ, &store))) {
        return {};
    }
    PROPVARIANT value;
    PropVariantInit(&value);
    std::string name;
    if (SUCCEEDED(store->GetValue(kFriendlyNameKey, &value)) && value.vt == VT_LPWSTR && value.pwszVal != nullptr) {
        name = win::to_utf8(value.pwszVal);
    }
    PropVariantClear(&value);
    return name;
}

// 设备混音格式 -> FFmpeg 采样格式。共享模式下几乎总是 32 位 float，其次 16/32 位整数
AVSampleFormat sample_format_of(const WAVEFORMATEX& format) {
    GUID sub_format{};
    if (format.wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        sub_format = reinterpret_cast<const WAVEFORMATEXTENSIBLE&>(format).SubFormat;
    }
    const bool is_float = format.wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
                          (format.wFormatTag == WAVE_FORMAT_EXTENSIBLE && sub_format == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
    const bool is_pcm = format.wFormatTag == WAVE_FORMAT_PCM ||
                        (format.wFormatTag == WAVE_FORMAT_EXTENSIBLE && sub_format == KSDATAFORMAT_SUBTYPE_PCM);
    if (is_float && format.wBitsPerSample == 32) {
        return AV_SAMPLE_FMT_FLT;
    }
    if (is_pcm && format.wBitsPerSample == 16) {
        return AV_SAMPLE_FMT_S16;
    }
    if (is_pcm && format.wBitsPerSample == 32) {
        return AV_SAMPLE_FMT_S32;
    }
    throw std::runtime_error(std::format("不支持的音频设备格式（{} 位）", format.wBitsPerSample));
}

AVChannelLayout channel_layout_of(const WAVEFORMATEX& format) {
    AVChannelLayout layout{};
    if (format.wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        const DWORD mask = reinterpret_cast<const WAVEFORMATEXTENSIBLE&>(format).dwChannelMask;
        if (mask != 0 && av_channel_layout_from_mask(&layout, mask) == 0 &&
            layout.nb_channels == format.nChannels) {
            return layout;
        }
        av_channel_layout_uninit(&layout);
    }
    av_channel_layout_default(&layout, format.nChannels);
    return layout;
}

struct CoTaskMemDeleter {
    void operator()(void* p) const noexcept { CoTaskMemFree(p); }
};

}  // namespace

class AudioCapture::Impl {
public:
    Impl(AudioSource source, DataCallback on_data, ErrorCallback on_error)
        : source_(source), on_data_(std::move(on_data)), on_error_(std::move(on_error)) {
        // COM 对象在采集线程里创建和使用（多线程套间），构造函数等它打开设备的结果
        std::promise<void> opened;
        std::future<void> result = opened.get_future();
        thread_ = std::thread([this, opened = std::move(opened)]() mutable { run(opened); });
        try {
            result.get();
        } catch (...) {
            thread_.join();
            throw;
        }
    }

    ~Impl() {
        {
            std::lock_guard lock(mutex_);
            quit_ = true;
        }
        cv_.notify_all();
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    void start() {
        {
            std::lock_guard lock(mutex_);
            started_ = true;
        }
        cv_.notify_all();
    }

    void stop() {
        {
            std::lock_guard lock(mutex_);
            quit_ = true;
        }
        cv_.notify_all();
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    [[nodiscard]] const std::string& device_name() const { return device_name_; }

private:
    void run(std::promise<void>& opened) {
        win::ComScope com;
        // COM 对象是在本线程（多线程套间）里创建的，必须在本线程反初始化 COM 之前释放；
        // 守卫声明在 com 之后，会先于它析构
        struct ReleaseGuard {
            Impl* self;
            ~ReleaseGuard() {
                self->capture_.Reset();
                self->client_.Reset();
            }
        } guard{this};
        try {
            open();
        } catch (...) {
            opened.set_exception(std::current_exception());
            return;
        }
        opened.set_value();

        // 等 start() 或析构
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [this] { return started_ || quit_; });
            if (quit_) {
                return;
            }
        }
        try {
            capture_loop();
        } catch (const std::exception& e) {
            log_error("{}采集出错：{}", source_label(source_), e.what());
            if (on_error_) {
                on_error_(std::format("{}采集出错：{}", source_label(source_), e.what()));
            }
        }
        client_->Stop();
    }

    void open() {
        ComPtr<IMMDevice> device = default_device(source_);
        device_name_ = friendly_name(device.Get());
        win::check(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client_), "打开音频设备");

        WAVEFORMATEX* raw_format = nullptr;
        win::check(client_->GetMixFormat(&raw_format), "读取音频设备格式");
        const std::unique_ptr<WAVEFORMATEX, CoTaskMemDeleter> format(raw_format);

        // 回环录制：从播放设备上"录"它正在放的声音
        const DWORD flags = source_ == AudioSource::System ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0;
        win::check(client_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, kBufferDuration, 0, format.get(), nullptr),
                   "初始化音频采集");
        win::check(client_->GetService(IID_PPV_ARGS(&capture_)), "获取音频采集接口");

        // 设备格式 -> 48kHz 立体声 float
        in_format_ = sample_format_of(*format);
        in_rate_ = static_cast<int>(format->nSamplesPerSec);
        block_align_ = format->nBlockAlign;
        AVChannelLayout in_layout = channel_layout_of(*format);
        AVChannelLayout out_layout{};
        av_channel_layout_default(&out_layout, kChannels);
        SwrContext* swr = nullptr;
        const int ret = swr_alloc_set_opts2(&swr, &out_layout, AV_SAMPLE_FMT_FLT, kSampleRate, &in_layout, in_format_,
                                            in_rate_, 0, nullptr);
        av_channel_layout_uninit(&in_layout);
        av_channel_layout_uninit(&out_layout);
        swr_.reset(swr);
        av::check(ret, "创建音频转换器");
        av::check(swr_init(swr_.get()), "初始化音频转换器");

        log_info("{}：{}，{} Hz，{} 声道，{} 位", source_label(source_), device_name_, in_rate_, format->nChannels,
                 format->wBitsPerSample);
    }

    void capture_loop() {
        win::check(client_->Start(), "开始音频采集");
        std::vector<std::uint8_t> silence;
        std::vector<float> converted;

        while (true) {
            {
                std::unique_lock lock(mutex_);
                if (cv_.wait_for(lock, kPollInterval, [this] { return quit_; })) {
                    return;
                }
            }
            UINT32 packet_frames = 0;
            win::check(capture_->GetNextPacketSize(&packet_frames), "读取音频数据");
            while (packet_frames > 0) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                UINT64 qpc = 0;
                win::check(capture_->GetBuffer(&data, &frames, &flags, nullptr, &qpc), "读取音频数据");

                const std::uint8_t* input = data;
                if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0) {
                    // 设备标记这段是静音时缓冲区内容无意义，按全 0 处理
                    silence.assign(static_cast<std::size_t>(frames) * block_align_, 0);
                    input = silence.data();
                }
                deliver(input, static_cast<int>(frames), static_cast<std::int64_t>(qpc));
                win::check(capture_->ReleaseBuffer(frames), "释放音频缓冲");
                win::check(capture_->GetNextPacketSize(&packet_frames), "读取音频数据");
            }
        }
    }

    void deliver(const std::uint8_t* input, int frames, std::int64_t qpc) {
        const int capacity = swr_get_out_samples(swr_.get(), frames);
        if (capacity <= 0) {
            return;
        }
        converted_.resize(static_cast<std::size_t>(capacity) * kChannels);
        uint8_t* out[] = {reinterpret_cast<uint8_t*>(converted_.data())};
        const uint8_t* in[] = {input};
        const int produced = swr_convert(swr_.get(), out, capacity, in, frames);
        if (produced > 0 && on_data_) {
            on_data_(converted_.data(), produced, qpc);
        }
    }

    AudioSource source_;
    DataCallback on_data_;
    ErrorCallback on_error_;
    std::string device_name_;

    ComPtr<IAudioClient> client_;
    ComPtr<IAudioCaptureClient> capture_;
    av::SwrContextPtr swr_;
    AVSampleFormat in_format_ = AV_SAMPLE_FMT_NONE;
    int in_rate_ = 0;
    int block_align_ = 0;
    std::vector<float> converted_;

    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable cv_;
    bool started_ = false;
    bool quit_ = false;
};

AudioCapture::AudioCapture(AudioSource source, DataCallback on_data, ErrorCallback on_error)
    : impl_(std::make_unique<Impl>(source, std::move(on_data), std::move(on_error))) {}

AudioCapture::~AudioCapture() = default;

void AudioCapture::start() { impl_->start(); }

void AudioCapture::stop() { impl_->stop(); }

const std::string& AudioCapture::device_name() const { return impl_->device_name(); }

std::string default_audio_device_name(AudioSource source) {
    win::ComScope com;
    try {
        ComPtr<IMMDevice> device = default_device(source);
        return friendly_name(device.Get());
    } catch (const std::exception&) {
        return {};
    }
}

}  // namespace mp
