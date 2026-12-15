#include "media_folder.h"

#if defined(_WIN32)
#include <windows.h>
#include <shlwapi.h>
#else
#include <QCollator>
#endif

#include <QDir>
#include <QFileInfo>

#include <algorithm>

#include "core/media_kind.h"

namespace mp::ui {

namespace {

// 资源管理器/访达按名称排序用的比较：数字按数值比（"2" < "10"），不分大小写
bool explorer_less(const QString& a, const QString& b) {
#if defined(_WIN32)
    return StrCmpLogicalW(reinterpret_cast<const wchar_t*>(a.utf16()), reinterpret_cast<const wchar_t*>(b.utf16())) <
           0;
#else
    static const QCollator collator = [] {
        QCollator c;
        c.setNumericMode(true);
        c.setCaseSensitivity(Qt::CaseInsensitive);
        return c;
    }();
    return collator.compare(a, b) < 0;
#endif
}

QString normalized(const QString& path) { return QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath()); }

}  // namespace

const QStringList& MediaFolder::files(const QString& folder) {
    const QFileInfo info(folder);
    const QDateTime modified = info.lastModified();
    if (folder.compare(folder_, Qt::CaseInsensitive) == 0 && modified == modified_) {
        return files_;
    }
    folder_ = folder;
    modified_ = modified;
    files_.clear();
    QStringList names;
    for (const QFileInfo& entry : QDir(folder).entryInfoList(QDir::Files | QDir::NoDotAndDotDot, QDir::NoSort)) {
        if (media_kind_of(entry.fileName().toStdString()) != MediaKind::Unknown) {
            names << entry.fileName();
        }
    }
    std::ranges::sort(names, explorer_less);
    const QDir dir(folder);
    for (const QString& name : names) {
        files_ << QDir::toNativeSeparators(dir.filePath(name));
    }
    return files_;
}

QString MediaFolder::neighbor(const QString& current, int step) {
    const QFileInfo info(current);
    if (current.isEmpty() || !info.isFile()) {
        return {};
    }
    const QString target = normalized(current);
    const QStringList& list = files(info.absolutePath());
    const auto it = std::ranges::find_if(
        list, [&target](const QString& path) { return path.compare(target, Qt::CaseInsensitive) == 0; });
    if (it == list.end()) {
        // 当前文件不在列表里（扩展名不认识，比如命令行打开的 .dat）：按排序位置找它前后的文件
        const auto after = std::ranges::upper_bound(list, target, explorer_less);
        if (step > 0) {
            return after == list.end() ? QString() : *after;
        }
        return after == list.begin() ? QString() : *(after - 1);
    }
    const auto index = (it - list.begin()) + step;
    return index < 0 || index >= list.size() ? QString() : list[index];
}

MediaFolder::Position MediaFolder::position(const QString& current) {
    const QFileInfo info(current);
    if (current.isEmpty() || !info.isFile()) {
        return {};
    }
    const QString target = normalized(current);
    const QStringList& list = files(info.absolutePath());
    Position result;
    result.count = static_cast<int>(list.size());
    for (qsizetype i = 0; i < list.size(); ++i) {
        if (list[i].compare(target, Qt::CaseInsensitive) == 0) {
            result.index = static_cast<int>(i) + 1;
            break;
        }
    }
    return result;
}

}  // namespace mp::ui
