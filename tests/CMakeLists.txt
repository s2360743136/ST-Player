# 单元测试只链接 mp_core，不依赖 FFmpeg/SDL，也不需要声卡和媒体文件，CI 里可以直接跑
add_executable(
  mp_tests
  audio_timeline_test.cpp
  bilibili_test.cpp
  bounded_queue_test.cpp
  cli_test.cpp
  clock_test.cpp
  cms_api_test.cpp
  gif_encoder_test.cpp
  hls_ads_test.cpp
  live_list_test.cpp
  media_kind_test.cpp
  ocr_text_test.cpp
  scroll_stitcher_test.cpp
  snip_geometry_test.cpp
  time_format_test.cpp
  tvbox_config_test.cpp
  url_test.cpp
  version_compare_test.cpp)
target_link_libraries(mp_tests PRIVATE mp::core GTest::gtest_main)
mp_set_project_options(mp_tests)

# 加解密支持 Windows (CNG) 与 macOS (OpenSSL 3)，双端均纳入单元测试验证
if(WIN32 OR APPLE)
  target_sources(mp_tests PRIVATE crypto_encoding_test.cpp crypto_primitives_test.cpp stpenc_test.cpp
                                  vault_keys_test.cpp)
  target_link_libraries(mp_tests PRIVATE mp::crypto)
endif()

include(GoogleTest)
gtest_discover_tests(mp_tests DISCOVERY_TIMEOUT 30)

# 录制冒烟测试工具：要用真实的显示器和声卡，不注册成 CTest 用例，开发时手动运行
if(WIN32)
  add_executable(mp_record_smoke record_smoke.cpp)
  target_link_libraries(mp_record_smoke PRIVATE mp::recorder)
  mp_set_project_options(mp_record_smoke)
endif()
