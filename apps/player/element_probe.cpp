#include "element_probe.h"

#include <windows.h>
#include <objbase.h>
#include <UIAutomation.h>
#include <wrl/client.h>

#include <QMetaObject>

#include <climits>

#include "core/log.h"

namespace mp::ui {

namespace {

using Microsoft::WRL::ComPtr;

constexpr int kMaxDepth = 40;      // 控件树最多往下钻多少层（普通网页 20 层上下）
constexpr DWORD kTimeoutMs = 800;  // 目标程序卡住时最多等这么久，别把识别线程一起拖住

// 从顶层窗口一层层往下，每层挑"包含鼠标、面积最小、不在屏幕外"的子元素，直到再没有更具体的。
// 每层用 FindAllBuildCache 一次取回所有子元素和它们的位置：比逐个问省掉大量跨进程调用
std::optional<QRect> find_element(IUIAutomation* automation, IUIAutomationCacheRequest* cache,
                                  IUIAutomationCondition* all, quint64 window, QPoint point) {
    ComPtr<IUIAutomationElement> element;
    if (FAILED(automation->ElementFromHandleBuildCache(reinterpret_cast<UIA_HWND>(window), cache, &element)) ||
        !element) {
        return std::nullopt;
    }
    const POINT target{point.x(), point.y()};
    RECT best{};
    bool found = false;
    for (int depth = 0; depth < kMaxDepth; ++depth) {
        ComPtr<IUIAutomationElementArray> children;
        if (FAILED(element->FindAllBuildCache(TreeScope_Children, all, cache, &children)) || !children) {
            break;
        }
        int count = 0;
        children->get_Length(&count);
        ComPtr<IUIAutomationElement> next;
        RECT next_rect{};
        long long next_area = LLONG_MAX;
        for (int i = 0; i < count; ++i) {
            ComPtr<IUIAutomationElement> child;
            RECT rect{};
            BOOL offscreen = FALSE;
            if (FAILED(children->GetElement(i, &child)) || !child ||
                FAILED(child->get_CachedBoundingRectangle(&rect))) {
                continue;
            }
            child->get_CachedIsOffscreen(&offscreen);
            const long long area = static_cast<long long>(rect.right - rect.left) * (rect.bottom - rect.top);
            if (offscreen != FALSE || area <= 0 || PtInRect(&rect, target) == 0) {
                continue;
            }
            // 兄弟元素互相重叠时（如浮层盖在正文上），取更小、更具体的那个
            if (area < next_area) {
                next = child;
                next_rect = rect;
                next_area = area;
            }
        }
        if (!next) {
            break;
        }
        element = next;
        best = next_rect;
        found = true;
    }
    if (!found) {
        return std::nullopt;
    }
    return QRect(best.left, best.top, best.right - best.left, best.bottom - best.top);
}

}  // namespace

ElementProbe::ElementProbe(QObject* parent) : QObject(parent) {
    worker_ = std::thread([this] { run(); });
}

ElementProbe::~ElementProbe() {
    {
        const std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    worker_.join();
}

void ElementProbe::request(quint64 window, QPoint point, quint64 ticket) {
    {
        const std::lock_guard lock(mutex_);
        pending_ = Request{window, point, ticket};  // 顶掉还没开始做的旧请求
    }
    wake_.notify_one();
}

void ElementProbe::run() {
    // UI 自动化的对象都在这个线程里创建和使用（多线程套间），和界面线程互不干扰
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<IUIAutomation> automation;
    ComPtr<IUIAutomationCacheRequest> cache;
    ComPtr<IUIAutomationCondition> all;
    if (SUCCEEDED(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&automation)))) {
        ComPtr<IUIAutomation2> automation2;
        if (SUCCEEDED(automation.As(&automation2))) {
            automation2->put_ConnectionTimeout(kTimeoutMs);
            automation2->put_TransactionTimeout(kTimeoutMs);
        }
        if (SUCCEEDED(automation->CreateCacheRequest(&cache))) {
            cache->AddProperty(UIA_BoundingRectanglePropertyId);
            cache->AddProperty(UIA_IsOffscreenPropertyId);
        }
        automation->CreateTrueCondition(&all);
    } else {
        log_warn("UI 自动化不可用，截图时只能识别窗口，认不出网页里的控件");
    }

    while (true) {
        Request request;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || pending_.has_value(); });
            if (stopping_) {
                break;
            }
            request = *pending_;
            pending_.reset();
        }
        if (!automation || !cache || !all) {
            continue;
        }
        if (const std::optional<QRect> rect =
                find_element(automation.Get(), cache.Get(), all.Get(), request.window, request.point)) {
            // 排队回到界面线程再发信号；本对象析构前会先等这个线程结束，所以 this 一直有效
            QMetaObject::invokeMethod(
                this, [this, ticket = request.ticket, element = *rect] { emit found(ticket, element); },
                Qt::QueuedConnection);
        }
    }
    all.Reset();
    cache.Reset();
    automation.Reset();
    if (SUCCEEDED(init)) {
        CoUninitialize();
    }
}

}  // namespace mp::ui
