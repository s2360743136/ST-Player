#include "output/audio_output.h"

#include <SDL3/SDL.h>

#include <format>
#include <stdexcept>
#include <utility>

#include "core/log.h"

namespace mp {

namespace {
constexpr int kChannels = 2;
}  // namespace

AudioOutput::AudioOutput(int sample_rate, PullCallback pull) : pull_(std::move(pull)) {
    const SDL_AudioSpec spec{SDL_AUDIO_F32, kChannels, sample_rate};
    // 这个调用同时打开设备并绑定一个音频流，设备初始是暂停的
    stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, &AudioOutput::on_audio,
                                        this);
    if (stream_ == nullptr) {
        throw std::runtime_error(std::format("打开音频设备失败：{}", SDL_GetError()));
    }
    bytes_per_second_ = sample_rate * kChannels * static_cast<int>(sizeof(float));

    // 设备缓冲区大小决定了"写进去"到"听到"之间的固定延迟，音画同步要扣掉它
    SDL_AudioSpec device_spec{};
    int device_frames = 0;
    if (SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(stream_), &device_spec, &device_frames) &&
        device_spec.freq > 0) {
        device_buffer_seconds_ = static_cast<double>(device_frames) / device_spec.freq;
        log_debug("音频设备：{} Hz，{} 声道，缓冲 {} 帧", device_spec.freq, device_spec.channels,
                  device_frames);
    }
}

AudioOutput::~AudioOutput() {
    // 销毁流会关闭设备，并保证返回后回调不会再被调用
    SDL_DestroyAudioStream(stream_);
}

void AudioOutput::on_audio(void* userdata, SDL_AudioStream* /*stream*/, int additional, int /*total*/) {
    auto* self = static_cast<AudioOutput*>(userdata);
    if (additional > 0) {
        self->pull_(additional);
    }
}

void AudioOutput::write(std::span<const std::byte> data) {
    if (!data.empty() && !SDL_PutAudioStreamData(stream_, data.data(), static_cast<int>(data.size()))) {
        log_warn("写入音频数据失败：{}", SDL_GetError());
    }
}

void AudioOutput::clear() { SDL_ClearAudioStream(stream_); }

void AudioOutput::pause() { SDL_PauseAudioStreamDevice(stream_); }

void AudioOutput::resume() { SDL_ResumeAudioStreamDevice(stream_); }

void AudioOutput::set_gain(float gain) { SDL_SetAudioStreamGain(stream_, gain); }

int AudioOutput::queued_bytes() const { return SDL_GetAudioStreamQueued(stream_); }

double AudioOutput::latency_seconds() const {
    const int queued = queued_bytes();
    const double in_stream = queued > 0 ? static_cast<double>(queued) / bytes_per_second_ : 0.0;
    return in_stream + device_buffer_seconds_;
}

}  // namespace mp
