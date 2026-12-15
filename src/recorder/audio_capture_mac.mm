// macOS 原生音频采集：
// - 系统声音：基于 ScreenCaptureKit (SCStreamOutputTypeAudio)，无需安装虚拟声卡即可直接内录系统声音
// - 麦克风：基于 AVAudioEngine 输入节点，自动重采样转为 48kHz 立体声交错 float

#include "recorder/audio_capture.h"

#import <AVFoundation/AVFoundation.h>
#import <CoreAudio/CoreAudio.h>
#import <CoreMedia/CoreMedia.h>
#import <Foundation/Foundation.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <algorithm>
#include <atomic>
#include <stdexcept>
#include <vector>

#include "recorder/win_util.h"

@interface MpSysAudioDelegate : NSObject <SCStreamOutput, SCStreamDelegate>
@property(nonatomic, assign) mp::AudioCapture::DataCallback* onDataPtr;
@property(nonatomic, assign) std::atomic<bool>* runningPtr;
@end

@implementation MpSysAudioDelegate

- (void)stream:(SCStream*)stream
    didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
                   ofType:(SCStreamOutputType)type {
    (void)stream;
    if (type != SCStreamOutputTypeAudio || sampleBuffer == nullptr || self.runningPtr == nullptr ||
        !self.runningPtr->load(std::memory_order_relaxed) || self.onDataPtr == nullptr) {
        return;
    }

    const CMFormatDescriptionRef fmt = CMSampleBufferGetFormatDescription(sampleBuffer);
    const AudioStreamBasicDescription* asbd =
        fmt != nullptr ? CMAudioFormatDescriptionGetStreamBasicDescription(fmt) : nullptr;
    if (asbd == nullptr) {
        return;
    }
    const CMItemCount num_frames = CMSampleBufferGetNumSamples(sampleBuffer);
    if (num_frames <= 0) {
        return;
    }

    AudioBufferList abl{};
    std::vector<std::uint8_t> abl_storage(sizeof(AudioBufferList) + sizeof(AudioBuffer) * 4);
    auto* abl_ptr = reinterpret_cast<AudioBufferList*>(abl_storage.data());
    CMBlockBufferRef block_buf = nullptr;
    if (CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
            sampleBuffer, nullptr, abl_ptr, abl_storage.size(), nullptr, nullptr, 0, &block_buf) != noErr) {
        return;
    }

    std::vector<float> interleaved(static_cast<std::size_t>(num_frames) * 2, 0.0f);
    if (abl_ptr->mNumberBuffers >= 2) {
        // 非交错双声道 float（ScreenCaptureKit 默认输出）
        const auto* ch0 = static_cast<const float*>(abl_ptr->mBuffers[0].mData);
        const auto* ch1 = static_cast<const float*>(abl_ptr->mBuffers[1].mData);
        if (ch0 != nullptr && ch1 != nullptr) {
            for (CMItemCount i = 0; i < num_frames; ++i) {
                interleaved[static_cast<std::size_t>(i) * 2] = ch0[i];
                interleaved[static_cast<std::size_t>(i) * 2 + 1] = ch1[i];
            }
        }
    } else if (abl_ptr->mNumberBuffers == 1 && abl_ptr->mBuffers[0].mData != nullptr) {
        const auto* src = static_cast<const float*>(abl_ptr->mBuffers[0].mData);
        const int ch = std::max<int>(1, static_cast<int>(asbd->mChannelsPerFrame));
        for (CMItemCount i = 0; i < num_frames; ++i) {
            const float l = src[static_cast<std::size_t>(i) * ch];
            const float r = ch >= 2 ? src[static_cast<std::size_t>(i) * ch + 1] : l;
            interleaved[static_cast<std::size_t>(i) * 2] = l;
            interleaved[static_cast<std::size_t>(i) * 2 + 1] = r;
        }
    }

    if (block_buf != nullptr) {
        CFRelease(block_buf);
    }

    (*self.onDataPtr)(interleaved.data(), static_cast<int>(num_frames), mp::win::qpc_now_100ns());
}

@end

namespace mp {

std::string default_audio_device_name(AudioSource source) {
    if (source == AudioSource::System) {
        return "macOS 系统音频（ScreenCaptureKit）";
    }
    @autoreleasepool {
        AVCaptureDevice* dev = [AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeAudio];
        if (dev != nil && dev.localizedName != nil && dev.localizedName.UTF8String != nullptr) {
            return std::string(dev.localizedName.UTF8String);
        }
    }
    return "默认麦克风";
}

class AudioCapture::Impl {
public:
    Impl(AudioSource source, DataCallback on_data, ErrorCallback on_error)
        : source_(source), on_data_(std::move(on_data)), on_error_(std::move(on_error)) {
        name_ = default_audio_device_name(source);
        if (source_ == AudioSource::System) {
            setup_system_audio();
        } else {
            setup_microphone();
        }
    }

    ~Impl() { stop(); }

    void start() {
        if (running_.exchange(true)) {
            return;
        }
        @autoreleasepool {
            if (source_ == AudioSource::System && stream_ != nil) {
                dispatch_semaphore_t sem = dispatch_semaphore_create(0);
                __block NSError* err = nil;
                [stream_ startCaptureWithCompletionHandler:^(NSError* e) {
                    err = e;
                    dispatch_semaphore_signal(sem);
                }];
                dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 4LL * NSEC_PER_SEC));
                if (err != nil && on_error_) {
                    on_error_(err.localizedDescription.UTF8String ? err.localizedDescription.UTF8String : "系统声音启动失败");
                }
            } else if (source_ == AudioSource::Microphone && engine_ != nil) {
                NSError* err = nil;
                if (![engine_ startAndReturnError:&err] && on_error_) {
                    on_error_(err != nil && err.localizedDescription.UTF8String ? err.localizedDescription.UTF8String
                                                                               : "麦克风启动失败");
                }
            }
        }
    }

    void stop() {
        if (!running_.exchange(false)) {
            return;
        }
        @autoreleasepool {
            if (stream_ != nil) {
                dispatch_semaphore_t sem = dispatch_semaphore_create(0);
                [stream_ stopCaptureWithCompletionHandler:^(NSError* e) {
                    (void)e;
                    dispatch_semaphore_signal(sem);
                }];
                dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 2LL * NSEC_PER_SEC));
                stream_ = nil;
            }
            if (engine_ != nil) {
                [engine_.inputNode removeTapOnBus:0];
                [engine_ stop];
                engine_ = nil;
            }
        }
    }

    [[nodiscard]] const std::string& device_name() const { return name_; }

private:
    void setup_system_audio() {
        @autoreleasepool {
            __block SCShareableContent* content = nil;
            dispatch_semaphore_t sem = dispatch_semaphore_create(0);
            [SCShareableContent getShareableContentExcludingDesktopWindows:NO
                                                       onScreenWindowsOnly:YES
                                                         completionHandler:^(SCShareableContent* c, NSError* e) {
                                                             (void)e;
                                                             content = c;
                                                             dispatch_semaphore_signal(sem);
                                                         }];
            if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 5LL * NSEC_PER_SEC)) != 0 ||
                content == nil || content.displays.count == 0) {
                throw std::runtime_error("无法初始化 macOS 系统音频捕获（请先授予屏幕与系统音频录制权限）");
            }
            SCContentFilter* filter = [[SCContentFilter alloc] initWithDisplay:content.displays.firstObject
                                                              excludingWindows:@[]];
            SCStreamConfiguration* cfg = [[SCStreamConfiguration alloc] init];
            cfg.capturesAudio = YES;
            cfg.excludesCurrentProcessAudio = YES;
            cfg.sampleRate = AudioCapture::kSampleRate;
            cfg.channelCount = AudioCapture::kChannels;
            cfg.width = 16;
            cfg.height = 16;
            cfg.minimumFrameInterval = CMTimeMake(1, 1);

            sys_delegate_ = [[MpSysAudioDelegate alloc] init];
            sys_delegate_.onDataPtr = &on_data_;
            sys_delegate_.runningPtr = &running_;

            stream_ = [[SCStream alloc] initWithFilter:filter configuration:cfg delegate:sys_delegate_];
            queue_ = dispatch_queue_create("local.stplayer.sysaudio", DISPATCH_QUEUE_SERIAL);
            NSError* err = nil;
            if (![stream_ addStreamOutput:sys_delegate_
                                     type:SCStreamOutputTypeAudio
                       sampleHandlerQueue:queue_
                                    error:&err]) {
                throw std::runtime_error("绑定系统音频捕获输出失败");
            }
        }
    }

    void setup_microphone() {
        @autoreleasepool {
            engine_ = [[AVAudioEngine alloc] init];
            AVAudioInputNode* input = engine_.inputNode;
            AVAudioFormat* in_fmt = [input outputFormatForBus:0];
            if (in_fmt == nil || in_fmt.channelCount == 0) {
                throw std::runtime_error("未找到可用的麦克风输入设备");
            }
            AVAudioFormat* target_fmt = [[AVAudioFormat alloc] initWithCommonFormat:AVAudioPCMFormatFloat32
                                                                         sampleRate:AudioCapture::kSampleRate
                                                                           channels:AudioCapture::kChannels
                                                                        interleaved:YES];
            AVAudioConverter* converter = [[AVAudioConverter alloc] initFromFormat:in_fmt toFormat:target_fmt];
            DataCallback* cb_ptr = &on_data_;
            std::atomic<bool>* run_ptr = &running_;

            [input installTapOnBus:0
                        bufferSize:1024
                            format:in_fmt
                             block:^(AVAudioPCMBuffer* buffer, AVAudioTime* when) {
                                 (void)when;
                                 if (!run_ptr->load(std::memory_order_relaxed) || buffer.frameLength == 0) {
                                     return;
                                 }
                                 const AVAudioFrameCount out_cap = static_cast<AVAudioFrameCount>(
                                     buffer.frameLength * (AudioCapture::kSampleRate / in_fmt.sampleRate) + 64);
                                 AVAudioPCMBuffer* out_buf = [[AVAudioPCMBuffer alloc] initWithPCMFormat:target_fmt
                                                                                           frameCapacity:out_cap];
                                 __block BOOL provided = NO;
                                 NSError* conv_err = nil;
                                 [converter convertToBuffer:out_buf
                                                      error:&conv_err
                                         withInputFromBlock:^AVAudioBuffer*(AVAudioPacketCount,
                                                                            AVAudioConverterInputStatus* outStatus) {
                                             if (provided) {
                                                 *outStatus = AVAudioConverterInputStatus_NoDataNow;
                                                 return nil;
                                             }
                                             provided = YES;
                                             *outStatus = AVAudioConverterInputStatus_HaveData;
                                             return buffer;
                                         }];
                                 if (out_buf.frameLength > 0 && out_buf.floatChannelData != nullptr) {
                                     (*cb_ptr)(out_buf.floatChannelData[0], static_cast<int>(out_buf.frameLength),
                                               mp::win::qpc_now_100ns());
                                 }
                             }];
        }
    }

    AudioSource source_;
    DataCallback on_data_;
    ErrorCallback on_error_;
    std::string name_;
    std::atomic<bool> running_{false};
    SCStream* stream_ = nil;
    MpSysAudioDelegate* sys_delegate_ = nil;
    dispatch_queue_t queue_ = nullptr;
    AVAudioEngine* engine_ = nil;
};

AudioCapture::AudioCapture(AudioSource source, DataCallback on_data, ErrorCallback on_error)
    : impl_(std::make_unique<Impl>(source, std::move(on_data), std::move(on_error))) {}

AudioCapture::~AudioCapture() = default;

void AudioCapture::start() { impl_->start(); }

void AudioCapture::stop() { impl_->stop(); }

const std::string& AudioCapture::device_name() const { return impl_->device_name(); }

}  // namespace mp
