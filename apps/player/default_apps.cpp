#include "default_apps.h"

#include <QDesktopServices>
#include <QOperatingSystemVersion>
#include <QSettings>
#include <QString>
#include <QUrl>

namespace mp::ui {

bool registered_as_default_app_candidate() {
#if defined(_WIN32)
    const QSettings registered(QStringLiteral("HKEY_CURRENT_USER\\Software\\RegisteredApplications"),
                               QSettings::NativeFormat);
    return registered.contains(QString::fromLatin1(kRegisteredAppName));
#else
    return false;
#endif
}

bool open_default_apps_settings() {
#if defined(_WIN32)
    // Windows 11（2023 年 4 月的更新以后）支持 registeredAppUser 参数，直接打开本程序那一页，
    // 页面里列出它能打开的所有类型；更早的系统不认这个参数，只能打开总页面让用户自己找
    QString uri = QStringLiteral("ms-settings:defaultapps");
    if (QOperatingSystemVersion::current() >= QOperatingSystemVersion::Windows11) {
        uri += QStringLiteral("?registeredAppUser=%1").arg(QString::fromLatin1(kRegisteredAppName));
    }
    return QDesktopServices::openUrl(QUrl(uri));
#else
    return false;
#endif
}

}  // namespace mp::ui
