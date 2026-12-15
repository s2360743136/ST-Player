#pragma once

namespace mp {

// 播放引擎的全局初始化（目前只有 FFmpeg 日志接管），程序启动时调用一次。
// 单独成一个头文件，界面层调用它不需要引入 FFmpeg 头文件。
void initialize_engine(bool verbose);

}  // namespace mp
