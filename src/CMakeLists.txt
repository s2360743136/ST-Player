# 版本号从 project() 生成到头文件，避免手工同步
configure_file(version.h.in "${PROJECT_BINARY_DIR}/generated/mediaplayer/version.h" @ONLY)

# ---------------------------------------------------------------------------
# mp_core：不依赖任何第三方库的基础设施（队列、时钟、命令行、日志）
# 单元测试只链接这一层，所以测试不需要真实的音视频文件和声卡
# ---------------------------------------------------------------------------
add_library(
  mp_core STATIC
  core/audio_timeline.cpp
  core/bilibili.cpp
  core/cli.cpp
  core/cms_api.cpp
  core/clock.cpp
  core/gif_encoder.cpp
  core/hls_ads.cpp
  core/live_list.cpp
  core/log.cpp
  core/media_kind.cpp
  core/ocr_text.cpp
  core/scroll_stitcher.cpp
  core/snip_geometry.cpp
  core/time_format.cpp
  core/tvbox_config.cpp
  core/url.cpp
  core/version_compare.cpp)
add_library(mp::core ALIAS mp_core)
target_include_directories(
  mp_core
  PUBLIC "${PROJECT_SOURCE_DIR}/include"
         "${PROJECT_BINARY_DIR}/generated"
         "${CMAKE_CURRENT_SOURCE_DIR}")
mp_set_project_options(mp_core)

# ---------------------------------------------------------------------------
# mp_engine：解封装、解码、音频输出、播放会话（音画同步）。不依赖任何界面库，
# 画面通过 output/video_output.h 的接口交给界面层显示
# ---------------------------------------------------------------------------
add_library(
  mp_engine STATIC
  ffmpeg/av.cpp
  media/audio_resampler.cpp
  media/decoder.cpp
  media/demuxer.cpp
  media/hls_ad_filter.cpp
  media/segment_prefetcher.cpp
  media/packet_queue.cpp
  media/video_converter.cpp
  output/audio_output.cpp
  output/audio_system.cpp
  player/engine.cpp
  player/playback_session.cpp
  player/session_engine.cpp)
add_library(mp::engine ALIAS mp_engine)
target_link_libraries(
  mp_engine
  PUBLIC mp::core
  PRIVATE mp::ffmpeg SDL3::SDL3)
mp_set_project_options(mp_engine)

# ---------------------------------------------------------------------------
# mp_recorder / mp_crypto / mp_ocr：Windows 与 macOS 均完整支持，各自使用系统原生底层
# ---------------------------------------------------------------------------
if(WIN32)
  add_library(
    mp_recorder STATIC
    recorder/audio_capture.cpp
    recorder/gif_recorder.cpp
    recorder/media_writer.cpp
    recorder/recorder.cpp
    recorder/screen_capture.cpp
    recorder/win_util.cpp)
  add_library(mp::recorder ALIAS mp_recorder)
  target_link_libraries(
    mp_recorder
    PUBLIC mp::core
    PRIVATE mp::engine mp::ffmpeg d3d11 dxgi ole32)
  mp_set_project_options(mp_recorder)

  add_library(
    mp_crypto STATIC
    crypto/encoding.cpp
    crypto/primitives.cpp
    crypto/stpenc.cpp
    crypto/vault_keys.cpp)
  add_library(mp::crypto ALIAS mp_crypto)
  target_link_libraries(
    mp_crypto
    PUBLIC mp::core
    PRIVATE bcrypt)
  mp_set_project_options(mp_crypto)

  add_library(mp_ocr STATIC ocr/ocr.cpp)
  add_library(mp::ocr ALIAS mp_ocr)
  target_link_libraries(
    mp_ocr
    PUBLIC mp::core
    PRIVATE windowsapp ole32)
  mp_set_project_options(mp_ocr)
elseif(APPLE)
  add_library(
    mp_recorder STATIC
    recorder/audio_capture_mac.mm
    recorder/gif_recorder.cpp
    recorder/media_writer.cpp
    recorder/recorder.cpp
    recorder/screen_capture_mac.mm)
  add_library(mp::recorder ALIAS mp_recorder)
  set_source_files_properties(
    recorder/screen_capture_mac.mm
    recorder/audio_capture_mac.mm
    PROPERTIES COMPILE_FLAGS "-fobjc-arc -Wno-deprecated-declarations")
  target_link_libraries(
    mp_recorder
    PUBLIC mp::core
    PRIVATE mp::engine
            mp::ffmpeg
            "-framework ScreenCaptureKit"
            "-framework CoreMedia"
            "-framework CoreVideo"
            "-framework CoreGraphics"
            "-framework CoreAudio"
            "-framework AudioToolbox"
            "-framework AVFoundation"
            "-framework Foundation")
  mp_set_project_options(mp_recorder)

  add_library(
    mp_crypto STATIC
    crypto/encoding.cpp
    crypto/primitives_mac.cpp
    crypto/stpenc.cpp
    crypto/vault_keys.cpp)
  add_library(mp::crypto ALIAS mp_crypto)
  target_link_libraries(
    mp_crypto
    PUBLIC mp::core
    PRIVATE OpenSSL::Crypto)
  mp_set_project_options(mp_crypto)

  add_library(mp_ocr STATIC ocr/ocr_mac.mm)
  add_library(mp::ocr ALIAS mp_ocr)
  set_source_files_properties(ocr/ocr_mac.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")
  target_link_libraries(
    mp_ocr
    PUBLIC mp::core
    PRIVATE "-framework Vision" "-framework CoreGraphics" "-framework Foundation")
  mp_set_project_options(mp_ocr)
endif()
