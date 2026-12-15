#pragma once
/**
 * @file SettingsIsolation.hpp
 * @brief 测试进程的设置沙盒判据：QSettings 没落进本进程的沙盒就当场失败。
 *
 * 为什么要这一层：Windows 上产品的 `QSettings` 就是 `HKCU\Software\WTFML\WTFML`。测试里
 * 只写 `QSettings::setPath()` 是**不够**的 —— 它只改 IniFormat 的全局路径，而默认格式在
 * Windows 上是 NativeFormat；默认格式没切成 IniFormat 的话，`QSettings()` 照样打到真注册表，
 * 而且一声不响。同理，沙盒根目录传错一个相对路径，写下去的也是别处。
 *
 * 判据三条，任何一条不成立就打印原因并以 97 退出：
 *   1. `QSettings::defaultFormat()` 是 `IniFormat`；
 *   2. `QSettings().fileName()` 解析出来的文件在调用方给的沙盒根目录**里面**；
 *   3. 那条路径不是真实用户设置那一份（`NativeFormat/UserScope` 解析出来的那条）。
 *
 * 用法（`tests/` 下每个带 `main()` 的入口都写一行，`tools/check-test-modules.ps1` 会扫）：
 * @code
 *     requireIsolatedSettings(processSandbox.path(), "verify");
 *     const StillIsolatedOnExit stillIsolated("verify");  // 退出前复查（只查格式与身份）
 * @endcode
 *
 * 注意：`mw_check` 的 `auth-live` 探针要读真注册表里那份令牌（只读、不进默认那一跑），
 * 它在沙盒重定向**之前**就 return 了，走不到这里。
 */

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QString>

#include <cstdio>
#include <cstdlib>

namespace wtfml_test {

/// 产品那一份设置的组织名与程序名。**写死，不跟 `QCoreApplication::organizationName()` 走**：
/// 测试入口自称 `WTFML-check`，跟着走的话第 3 条判据比对的就不是用户那一支了。
inline constexpr char kProductOrganization[] = "WTFML";
inline constexpr char kProductApplication[] = "WTFML";

/// 真实用户设置会落到哪个文件（Windows 上是 `HKCU\Software\WTFML\WTFML` 这一支）。
/// `QSettings::setPath(IniFormat, …)` 改不到它 —— 这正是它能当"真家伙"用的原因。
inline QString realUserSettingsFile() {
    // 判据 3 要比对的就是这一行解析出来的文件名，只取 fileName()，不读也不写。
    const QSettings native(QSettings::NativeFormat,  // settings-isolation: native-format（只取 fileName()）
                           QSettings::UserScope,
                           QString::fromLatin1(kProductOrganization),
                           QString::fromLatin1(kProductApplication));
    return QDir::cleanPath(native.fileName());
}

/// 沙盒里那份 INI 的相对路径 `<org>/<app>.ini`。
///
/// 用例要在某个目录上"摆一个同名目录把写入挡住"时用它，别手抄组织名 —— 入口的 org 一改，
/// 手抄的那一份就挡不住真的要写的那条路上，断言跟着一起假绿。
inline QString sandboxIniRelativePath() {
    return QCoreApplication::organizationName() + QLatin1Char('/') +
           QCoreApplication::applicationName() + QStringLiteral(".ini");
}

/// 当前 IniFormat/UserScope 的路径根。Qt 没有 getter，只能从解析出来的文件名倒推：
/// `<path>/<org>/<app>.ini` 去掉两级。
inline QString currentIniUserPath() {
    const QString org = QCoreApplication::organizationName();
    const QString file = QDir::cleanPath(
        QSettings(QSettings::IniFormat, QSettings::UserScope, org,
                  QCoreApplication::applicationName()).fileName());
    QString dir = QFileInfo(file).absolutePath();      // 去掉 <app>.ini
    if (!org.isEmpty()) dir = QFileInfo(dir).absolutePath();  // 去掉 <org>
    return QDir::cleanPath(dir);
}

/// 沙盒判据。不成立时 `why` 写清是哪一条、路径是什么。
inline bool settingsAreIsolated(const QString &sandboxRoot, QString *why) {
    const QFileInfo root(sandboxRoot);
    if (sandboxRoot.isEmpty() || !root.isDir()) {
        *why = QStringLiteral("沙盒根目录不是一个已存在的目录: %1").arg(sandboxRoot);
        return false;
    }
    if (QSettings::defaultFormat() != QSettings::IniFormat) {
        *why = QStringLiteral("默认格式不是 IniFormat（setPath 只改 IniFormat 的路径，"
                              "默认格式还是 NativeFormat 就会直奔注册表）");
        return false;
    }
    const QString file = QDir::cleanPath(QSettings().fileName());
    if (file.contains(QStringLiteral("HKEY_"), Qt::CaseInsensitive)) {
        *why = QStringLiteral("设置文件解析成了注册表路径: %1").arg(file);
        return false;
    }
    const QString base = QDir::cleanPath(root.absoluteFilePath());
    const bool inside = file.compare(base, Qt::CaseInsensitive) == 0 ||
                        file.startsWith(base + QLatin1Char('/'), Qt::CaseInsensitive);
    if (!inside) {
        *why = QStringLiteral("设置文件不在沙盒里: %1（沙盒 %2）").arg(file, base);
        return false;
    }
    const QString real = realUserSettingsFile();
    if (!real.isEmpty() && file.compare(real, Qt::CaseInsensitive) == 0) {
        *why = QStringLiteral("设置文件就是真实用户那一条: %1").arg(file);
        return false;
    }
    return true;
}

/// 判据不成立时的统一出口：写清 `who` / `stage` / 原因，然后以 97 退出。
[[noreturn]] inline void failSettingsIsolation(const QString &why, const char *who,
                                               const char *stage) {
    std::fprintf(stderr,
                 "\n[settings-isolation] %s 的 QSettings 没有隔离（%s），这一趟不算数：\n  %s\n"
                 "  （真实用户设置 = %s；测试一律 QSettings::setDefaultFormat(IniFormat) + "
                 "setPath 到本进程的临时目录）\n",
                 who, stage, qPrintable(why), qPrintable(realUserSettingsFile()));
    std::fflush(stderr);
    std::exit(97);
}

/// 测试的界面语言一律钉 `zh_CN`。
///
/// 为什么必须钉：CI 的 Windows 是英文区域，产品默认 `system` —— 跟随系统的话这一份
/// 沙盒在 CI 上会解析成 en，几千条中文断言会一起变红（那不是在测产品，是在测机器）。
/// 由 `requireIsolatedSettings()` 统一调用，所以每个入口只要用了那道守卫就自动钉住；
/// 想验英文界面的用例自己装 `QTranslator`（见 tests/ui_check/modules/UiLanguageChecks.cpp）。
inline void pinTestUiLanguage() {
    QSettings settings;
    settings.setValue(QStringLiteral("General/Language"), QStringLiteral("zh_CN"));
    settings.sync();
}

/// 每个测试入口的守卫：不隔离就退出（97），不打折、不静默。
inline void requireIsolatedSettings(const QString &sandboxRoot, const char *who) {
    QString why;
    if (!settingsAreIsolated(sandboxRoot, &why)) failSettingsIsolation(why, who, "入口");
    pinTestUiLanguage();
}

/// 退出前的判据：只查「默认格式还是 IniFormat」「解析出来的不是注册表路径」「不是真实用户
/// 那一份」这三样里的格式与身份，**不比"在不在入口那个沙盒里"**。
///
/// 为什么放宽这一条：模块可执行文件（`ui_check_theme`、`mw_check_workspace` 这类）会把
/// QSettings 搬进自己的临时目录，那也是隔离的，只是不是入口那个目录。#552 要挡的是"被切回
/// NativeFormat"，那一条在这里查得出来。
inline bool settingsStayOutOfUserStore(QString *why) {
    if (QSettings::defaultFormat() != QSettings::IniFormat) {
        *why = QStringLiteral("默认格式不是 IniFormat（被切回原生格式了）");
        return false;
    }
    const QString file = QDir::cleanPath(QSettings().fileName());
    if (file.contains(QStringLiteral("HKEY_"), Qt::CaseInsensitive)) {
        *why = QStringLiteral("设置文件解析成了注册表路径: %1").arg(file);
        return false;
    }
    const QString real = realUserSettingsFile();
    if (!real.isEmpty() && file.compare(real, Qt::CaseInsensitive) == 0) {
        *why = QStringLiteral("设置文件就是真实用户那一条: %1").arg(file);
        return false;
    }
    return true;
}

/// 退出前再查一遍（#552）：`main()` 返回时这个对象的析构函数跑一次上面的判据。
/// 哪一节把 defaultFormat 切回 NativeFormat，进程就以 97 退出，不会静悄悄写到用户的
/// 真注册表上（core-accounts 就是这样把用户的微软登录删掉的）。
inline void requireSettingsStillIsolated(const char *who) {
    QString why;
    if (!settingsStayOutOfUserStore(&why)) failSettingsIsolation(why, who, "退出复查");
}

class StillIsolatedOnExit {
public:
    explicit StillIsolatedOnExit(const char *who) : who_(who) {}
    StillIsolatedOnExit(const StillIsolatedOnExit &) = delete;
    StillIsolatedOnExit &operator=(const StillIsolatedOnExit &) = delete;
    ~StillIsolatedOnExit() { requireSettingsStillIsolated(who_); }

private:
    const char *who_;
};

/// 一节的设置形态守卫：构造时记下默认格式和 IniFormat/UserScope 路径，析构时原样还原。
///
/// 为什么要有它：这些节为了验"真落盘"要把 `QSettings` 搬进自己的子目录，收尾想"变回原样"。
/// 可整个进程的沙盒是入口设的，所谓原样是**进来之前的样子**（IniFormat + 入口的临时目录），
/// 不是「原生格式」。以前这里写 `setDefaultFormat(NativeFormat)`，等于把同一进程后面所有
/// 测试送回真注册表 —— #552 的根因。
///
/// 用法：在这一节开头声明一个，后面本节自己的 `setDefaultFormat(IniFormat)` / `setPath()`
/// 照旧写；出作用域自动还原，后面的测试节仍留在沙盒里。
class SettingsScopeGuard {
public:
    SettingsScopeGuard() : format_(QSettings::defaultFormat()), userPath_(currentIniUserPath()) {}
    SettingsScopeGuard(const SettingsScopeGuard &) = delete;
    SettingsScopeGuard &operator=(const SettingsScopeGuard &) = delete;
    ~SettingsScopeGuard() {
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, userPath_);
        QSettings::setDefaultFormat(format_);
    }

private:
    QSettings::Format format_;
    QString userPath_;
};

}  // namespace wtfml_test

using wtfml_test::requireIsolatedSettings;
using wtfml_test::requireSettingsStillIsolated;
using wtfml_test::sandboxIniRelativePath;
using wtfml_test::SettingsScopeGuard;
using wtfml_test::StillIsolatedOnExit;
