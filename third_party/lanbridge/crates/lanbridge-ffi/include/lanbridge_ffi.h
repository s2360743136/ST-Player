#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// 启动/停止内嵌 LanBridge 局域网互通引擎（0=成功）
int lb_start(void);
void lb_stop(void);
int lb_is_running(void);

// 获取实时运行状态、磁盘配置或本机网卡列表 JSON（返回值需用 lb_free_string 释放）
char* lb_get_status_json(void);
char* lb_load_config_json(void);
char* lb_list_interfaces_json(void);
void lb_free_string(char* ptr);

// 配置更新与连接操控（0=成功）
int lb_update_config_json(const char* cfg_json);
int lb_rescan_discovery(void);
int lb_connect(const char* addr, int save_auto_connect);
int lb_disconnect(void);
int lb_toggle_remote(void);
int lb_force_local(void);
int lb_send_test_clipboard(const char* text);

// 局域网共享屏幕 + 远程控屏窗口通道
int lb_request_screen_start(int fps, int max_width, int bitrate_kbps);
int lb_request_screen_stop(void);
int lb_request_screen_keyframe(void);
int lb_send_screen_frame(int width, int height, const char* codec, int is_keyframe,
                         uint64_t timestamp_ms, const uint8_t* data, uint32_t len);
char* lb_poll_screen_cmd_json(void);
int lb_poll_screen_frame(int* out_w, int* out_h, char* out_codec, int codec_cap,
                         int* out_keyframe, uint64_t* out_ts, uint8_t** out_data, uint32_t* out_len);
void lb_free_bytes(uint8_t* ptr, uint32_t len);

// 远程控屏窗口键鼠注入（绝对鼠标定位 + 按键 + 滚轮 + 逻辑键枚举值）
int lb_viewer_mouse_move_abs(float x_ratio, float y_ratio);
int lb_viewer_mouse_button(int button, int down);
int lb_viewer_mouse_wheel(int dx, int dy);
int lb_viewer_key(uint16_t logical_key_u16, int down);
int lb_viewer_release_all(void);

#ifdef __cplusplus
}
#endif
