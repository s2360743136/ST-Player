#pragma once

#include <string>

namespace mp {

// 播放器启动参数：由命令行解析得到，交给 Player 使用
struct Options {
    std::string input;            // 媒体文件路径或 URL（UTF-8 编码）；为空时启动后弹出文件选择框
    int volume = 100;             // 初始音量，0~100
    double start_seconds = 0.0;   // 起播位置（秒）
    bool loop = false;            // 播放结束后从头循环
    bool auto_exit = false;       // 播放结束（或文件打不开）时退出程序，默认停在最后一帧
    bool disable_audio = false;   // 忽略音频流
    bool disable_video = false;   // 忽略视频流（包括 mp3 里的专辑封面）
    bool fullscreen = false;      // 以全屏窗口启动
    bool verbose = false;         // 输出调试日志和 FFmpeg 详细日志
    // 启动后只在托盘里待命，不打开主窗口。开机自启写进注册表的命令行带这个参数，
    // 免得每次开机都弹出播放器窗口；没有托盘（极少见）时照常显示窗口
    bool start_in_tray = false;
};

}  // namespace mp
