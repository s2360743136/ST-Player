#include "history_store.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>
#include <utility>

#include "core/log.h"

namespace mp::ui {

namespace {

constexpr int kThumbWidth = 360;   // 缩略图最大 360×240 像素：历史窗口里 180×120 的格子，200% 缩放下也清楚
constexpr int kThumbHeight = 240;
constexpr int kMetaVersion = 1;    // 说明文件的格式版本，以后改格式时用来区分

HistoryEntry entry_from(const QDir& dir, const QString& id, const QJsonObject& meta) {
    HistoryEntry entry;
    entry.id = id;
    entry.created = QDateTime::fromString(meta.value(QStringLiteral("created")).toString(), Qt::ISODateWithMs);
    entry.size = QSize(meta.value(QStringLiteral("width")).toInt(), meta.value(QStringLiteral("height")).toInt());
    entry.kind = meta.value(QStringLiteral("kind")).toString(QStringLiteral("截图"));
    entry.image_path = dir.filePath(id + QStringLiteral(".png"));
    entry.thumb_path = dir.filePath(id + QStringLiteral(".thumb.png"));
    entry.base_path = dir.filePath(id + QStringLiteral(".base.png"));
    entry.meta_path = dir.filePath(id + QStringLiteral(".json"));
    entry.editable = meta.value(QStringLiteral("annotations")).isArray() && QFileInfo::exists(entry.base_path);
    return entry;
}

// 一条记录的所有文件
QStringList files_of(const HistoryEntry& entry) {
    return {entry.meta_path, entry.image_path, entry.thumb_path, entry.base_path};
}

}  // namespace

HistoryStore::HistoryStore(QObject* parent) : QObject(parent) {
    pool_.setMaxThreadCount(1);  // 一条条依次写：同时写几张大图只会互相抢硬盘
}

HistoryStore::~HistoryStore() { pool_.waitForDone(); }

QString HistoryStore::folder() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath(QStringLiteral("history"));
}

void HistoryStore::add(const QImage& image, const AnnotatedImage& document, const QString& kind, int limit) {
    if (image.isNull()) {
        return;
    }
    const QString dir_path = folder();
    const QDateTime now = QDateTime::currentDateTime();
    // QImage 是隐式共享的，交给后台线程只是多一个引用，不会拷贝像素
    pool_.start([this, dir_path, now, image, document, kind, limit] {
        QDir dir(dir_path);
        if (!dir.mkpath(QStringLiteral("."))) {
            log_warn("截图历史：建不了文件夹 {}", dir_path.toStdString());
            return;
        }
        // 文件名按时间（精确到毫秒），同一毫秒里又来一张就加序号
        QString id = now.toString(QStringLiteral("yyyyMMdd-HHmmss-zzz"));
        for (int n = 2; QFileInfo::exists(dir.filePath(id + QStringLiteral(".json"))); ++n) {
            id = now.toString(QStringLiteral("yyyyMMdd-HHmmss-zzz")) + QStringLiteral("-%1").arg(n);
        }
        if (!image.save(dir.filePath(id + QStringLiteral(".png")), "PNG")) {
            log_warn("截图历史：保存图片失败");
            return;
        }
        image.scaled(kThumbWidth, kThumbHeight, Qt::KeepAspectRatio, Qt::SmoothTransformation)
            .save(dir.filePath(id + QStringLiteral(".thumb.png")), "PNG");
        QJsonObject meta{
            {QStringLiteral("version"), kMetaVersion},
            {QStringLiteral("created"), now.toString(Qt::ISODateWithMs)},
            {QStringLiteral("width"), image.width()},
            {QStringLiteral("height"), image.height()},
            {QStringLiteral("kind"), kind},
        };
        // 有标注才存底图：没有标注时成品图就是底图，不用存两份
        if (!document.annotations.empty() && !document.base.isNull() &&
            document.base.save(dir.filePath(id + QStringLiteral(".base.png")), "PNG")) {
            meta.insert(QStringLiteral("annotations"), annotations_to_json(document.annotations));
            meta.insert(QStringLiteral("mosaicBlock"), document.mosaic_block);
        }
        // 说明文件最后写，写完这一条才算存好（QSaveFile 先写临时文件再改名，不会留下写了一半的文件）
        QSaveFile file(dir.filePath(id + QStringLiteral(".json")));
        if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(meta).toJson()) < 0 || !file.commit()) {
            log_warn("截图历史：保存说明文件失败");
            return;
        }

        // 超出上限：删掉最旧的（这是自动维护的缓存，直接删，不进回收站）
        const QStringList metas = dir.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name | QDir::Reversed);
        for (qsizetype i = limit; i < metas.size(); ++i) {
            const QString old = QFileInfo(metas.at(i)).completeBaseName();
            for (const QString& suffix : {QStringLiteral(".json"), QStringLiteral(".png"), QStringLiteral(".thumb.png"),
                                          QStringLiteral(".base.png")}) {
                QFile::remove(dir.filePath(old + suffix));
            }
        }
        QMetaObject::invokeMethod(this, &HistoryStore::changed, Qt::QueuedConnection);
    });
}

std::vector<HistoryEntry> HistoryStore::entries() const {
    std::vector<HistoryEntry> result;
    const QDir dir(folder());
    // 文件名就是时间，按名字倒序 = 最新的在前
    for (const QString& name : dir.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name | QDir::Reversed)) {
        QFile file(dir.filePath(name));
        if (!file.open(QIODevice::ReadOnly)) {
            continue;
        }
        const QJsonObject meta = QJsonDocument::fromJson(file.readAll()).object();
        HistoryEntry entry = entry_from(dir, QFileInfo(name).completeBaseName(), meta);
        if (QFileInfo::exists(entry.image_path)) {
            result.push_back(std::move(entry));
        }
    }
    return result;
}

QImage HistoryStore::load_image(const HistoryEntry& entry) const { return QImage(entry.image_path); }

AnnotatedImage HistoryStore::load_document(const HistoryEntry& entry) const {
    AnnotatedImage document;
    if (entry.editable) {
        QFile file(entry.meta_path);
        if (file.open(QIODevice::ReadOnly)) {
            const QJsonObject meta = QJsonDocument::fromJson(file.readAll()).object();
            document.base = QImage(entry.base_path);
            document.annotations = annotations_from_json(meta.value(QStringLiteral("annotations")).toArray());
            document.mosaic_block = meta.value(QStringLiteral("mosaicBlock")).toInt();
        }
    }
    if (document.base.isNull()) {
        // 没存标注（或者底图丢了）：成品图当底图，照样能在上面接着画
        document = AnnotatedImage{load_image(entry), {}, 0};
    }
    return document;
}

bool HistoryStore::remove(const HistoryEntry& entry) {
    bool ok = true;
    for (const QString& path : files_of(entry)) {
        if (QFileInfo::exists(path) && !QFile::moveToTrash(path)) {
            ok = false;
        }
    }
    emit changed();
    return ok;
}

}  // namespace mp::ui
