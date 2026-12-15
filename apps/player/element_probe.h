#pragma once

#include <QObject>
#include <QPoint>
#include <QRect>

#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

namespace mp::ui {

// 识别鼠标下的控件（网页、新式应用里的按钮、段落、输入框）。
//
// 截图时窗口枚举只能认出"有独立窗口"的东西；浏览器、Electron、UWP 应用里整页只有一个窗口，
// 里面的元素要通过 Windows 的 UI 自动化（无障碍）接口问目标程序才知道。这个查询要跨进程、可能要几十毫秒，
// 所以放在后台线程里做：截图界面发请求，结果回来再更新高亮框。
// 只保留最新的请求：鼠标移动时旧的请求还没开始做就被新的顶掉了。
class ElementProbe : public QObject {
    Q_OBJECT

public:
    explicit ElementProbe(QObject* parent = nullptr);
    ~ElementProbe() override;  // 停掉后台线程

    ElementProbe(const ElementProbe&) = delete;
    ElementProbe& operator=(const ElementProbe&) = delete;

    // 请求识别：window 是鼠标下的顶层窗口句柄，point 是鼠标位置（物理像素），ticket 原样带回结果里
    void request(quint64 window, QPoint point, quint64 ticket);

signals:
    // 识别结果：包含该点的最具体的控件范围（物理像素）。已排队回到界面线程。查不到时不发
    void found(quint64 ticket, const QRect& rect);

private:
    struct Request {
        quint64 window = 0;
        QPoint point;
        quint64 ticket = 0;
    };

    void run();

    std::mutex mutex_;
    std::condition_variable wake_;
    std::optional<Request> pending_;
    bool stopping_ = false;
    std::thread worker_;
};

}  // namespace mp::ui
