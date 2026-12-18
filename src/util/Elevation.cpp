/**
 * @file Elevation.cpp
 * @brief 写权限判据与一次性授权（见 .hpp）。
 */

#include "util/Elevation.hpp"

#ifdef Q_OS_WIN
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <aclapi.h>
#  include <sddl.h>
#  include <shellapi.h>
#endif

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QStorageInfo>
#include <QUuid>

#include <cerrno>
#include <cstring>

namespace {

/// 「可修改」：M（读 + 写 + 执行 + 删除）在 Windows 上是这几个位拼出来的。
#ifdef Q_OS_WIN
constexpr DWORD kModifyMask =
    FILE_GENERIC_READ | FILE_GENERIC_WRITE | FILE_GENERIC_EXECUTE | DELETE;
/// 子树兜底扫描的上限：正常情况根本走不到（根上的继承 ACE 就够了）。
constexpr int kMaxTreeObjects = 200000;
#  endif

}  // namespace

namespace Elevation {

QString nearestExistingDir(const QString &path) {
    QString probe = QFileInfo(path).absoluteFilePath();
    while (!probe.isEmpty() && !QFileInfo::exists(probe)) {
        const QString parent = QFileInfo(probe).absolutePath();
        if (parent.isEmpty() || parent == probe) break;
        probe = parent;
    }
    return QFileInfo::exists(probe) && QFileInfo(probe).isFile() ? QFileInfo(probe).absolutePath()
                                                                 : probe;
}

bool isProcessElevated() {
#ifdef Q_OS_WIN
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation{};
    DWORD size = sizeof(elevation);
    const bool ok = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size);
    CloseHandle(token);
    return ok && elevation.TokenIsElevated != 0;
#else
    return false;
#endif
}

QString currentUserSid() {
#ifdef Q_OS_WIN
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    QByteArray buffer(int(size), Qt::Uninitialized);
    QString sidText;
    if (size > 0 &&
        GetTokenInformation(token, TokenUser, buffer.data(), size, &size)) {
        const auto *user = reinterpret_cast<const TOKEN_USER *>(buffer.constData());
        LPWSTR text = nullptr;
        if (ConvertSidToStringSidW(user->User.Sid, &text)) {
            sidText = QString::fromWCharArray(text);
            LocalFree(text);
        }
    }
    CloseHandle(token);
    return sidText;
#else
    return {};
#endif
}

WriteAccess probeWrite(const QString &path, QString *detail) {
#ifdef Q_OS_WIN
    const QString base = nearestExistingDir(path);
    if (base.isEmpty() || !QFileInfo::exists(base)) {
        if (detail != nullptr) {
            *detail = QCoreApplication::translate("Elevation", "路径与它的所有上级目录都不存在。");
        }
        return WriteAccess::Missing;
    }
    const QString probe = QDir(base).filePath(QStringLiteral(".wtfml-write-probe-") +
                                              QUuid::createUuid().toString(QUuid::WithoutBraces));
    const auto *probePath = reinterpret_cast<LPCWSTR>(probe.utf16());
    if (CreateDirectoryW(probePath, nullptr)) {
        RemoveDirectoryW(probePath);
        return WriteAccess::Writable;
    }
    const DWORD code = GetLastError();
    if (code == ERROR_ALREADY_EXISTS) {
        return WriteAccess::Writable;
    }
    if (detail != nullptr) {
        wchar_t *buffer = nullptr;
        const DWORD length =
            FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                               FORMAT_MESSAGE_IGNORE_INSERTS,
                           nullptr, code, 0, reinterpret_cast<wchar_t *>(&buffer), 0, nullptr);
        QString text = length > 0 && buffer != nullptr
                           ? QString::fromWCharArray(buffer, int(length)).trimmed()
                           : QString();
        if (buffer != nullptr) LocalFree(buffer);
        if (text.isEmpty()) text = QStringLiteral("error %1").arg(code);
        *detail = text;
    }
    switch (code) {
        case ERROR_ACCESS_DENIED:
        case ERROR_PRIVILEGE_NOT_HELD:
        case ERROR_WRITE_PROTECT:
        case ERROR_WRITE_FAULT:
            return WriteAccess::Denied;
        case ERROR_PATH_NOT_FOUND:
        case ERROR_FILE_NOT_FOUND:
        case ERROR_INVALID_DRIVE:
        case ERROR_NOT_READY:
            return WriteAccess::Missing;
        default:
            return WriteAccess::Unknown;
    }
#else
    // 没有 Windows ACL 那套「向管理员要一次授权」，但「现在能不能写」照样要答：和 Windows
    // 那一支一样真建一个临时目录再删掉，失败时按 errno 归类。
    const QString base = nearestExistingDir(path);
    if (base.isEmpty() || !QFileInfo::exists(base)) {
        if (detail != nullptr) {
            *detail = QCoreApplication::translate("Elevation", "路径与它的所有上级目录都不存在。");
        }
        return WriteAccess::Missing;
    }
    const QString probe = QDir(base).filePath(QStringLiteral(".wtfml-write-probe-") +
                                              QUuid::createUuid().toString(QUuid::WithoutBraces));
    if (QDir().mkdir(probe)) {
        QDir().rmdir(probe);
        return WriteAccess::Writable;
    }
    const int code = errno;
    if (code == EEXIST) return WriteAccess::Writable;
    if (detail != nullptr) *detail = QString::fromLocal8Bit(std::strerror(code));
    switch (code) {
        case EACCES:
        case EPERM:
        case EROFS:
            return WriteAccess::Denied;
        case ENOENT:
        case ENOTDIR:
        case ENODEV:
            return WriteAccess::Missing;
        default:
            return WriteAccess::Unknown;
    }
#endif
}

bool writable(const QString &path) { return probeWrite(path, nullptr) == WriteAccess::Writable; }

bool supportsAcl(const QString &path) {
    const QString base = nearestExistingDir(path);
    if (base.isEmpty()) return false;
    const QStorageInfo storage(base);
    const QString type = QString::fromLatin1(storage.fileSystemType()).toLower();
    return type == QStringLiteral("ntfs") || type == QStringLiteral("refs");
}

#ifdef Q_OS_WIN

namespace {

QString winErrorText(DWORD code) {
    wchar_t *buffer = nullptr;
    const DWORD length =
        FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                           FORMAT_MESSAGE_IGNORE_INSERTS,
                       nullptr, code, 0, reinterpret_cast<wchar_t *>(&buffer), 0, nullptr);
    QString text = length > 0 && buffer != nullptr
                       ? QString::fromWCharArray(buffer, int(length)).trimmed()
                       : QString();
    if (buffer != nullptr) LocalFree(buffer);
    if (text.isEmpty()) text = QStringLiteral("error %1").arg(code);
    return text;
}

LPCWSTR wide(const QString &text) { return reinterpret_cast<LPCWSTR>(text.utf16()); }

/// 给这一个对象（文件或目录）加一条「@p sid 可修改」的继承 ACE。
/// 已经是这个样子就什么都不做（重复调用不会攒出一串重复 ACE）。
bool addGrantAce(const QString &path, PSID sid) {
    PACL oldAcl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (GetNamedSecurityInfoW(wide(path), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                              nullptr, &oldAcl, nullptr, &descriptor) != ERROR_SUCCESS) {
        return false;
    }
    if (oldAcl != nullptr) {
        for (WORD index = 0; index < oldAcl->AceCount; ++index) {
            LPVOID entry = nullptr;
            if (!GetAce(oldAcl, index, &entry)) continue;
            const auto *header = static_cast<const ACE_HEADER *>(entry);
            if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) continue;
            const auto *allowed = static_cast<const ACCESS_ALLOWED_ACE *>(entry);
            // SidStart 是 DWORD[1]，取首地址当 SID 用（Windows 的 ACE 就是这个布局）。
            const PSID aceSid = const_cast<PSID>(static_cast<const void *>(&allowed->SidStart));
            if (!EqualSid(sid, aceSid)) continue;
            if ((allowed->Mask & kModifyMask) != kModifyMask) continue;
            if ((header->AceFlags & (OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE)) !=
                (OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE)) {
                continue;
            }
            LocalFree(descriptor);
            return true;
        }
    }
    EXPLICIT_ACCESSW access{};
    access.grfAccessPermissions = kModifyMask;
    access.grfAccessMode = GRANT_ACCESS;
    access.grfInheritance = OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE;
    access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    access.Trustee.TrusteeType = TRUSTEE_IS_USER;
    access.Trustee.ptstrName = reinterpret_cast<LPWSTR>(sid);
    PACL newAcl = nullptr;
    if (SetEntriesInAclW(1, &access, oldAcl, &newAcl) != ERROR_SUCCESS) {
        LocalFree(descriptor);
        return false;
    }
    const DWORD setError =
        SetNamedSecurityInfoW(const_cast<LPWSTR>(wide(path)), SE_FILE_OBJECT,
                              DACL_SECURITY_INFORMATION, nullptr, nullptr, newAcl, nullptr);
    LocalFree(newAcl);
    LocalFree(descriptor);
    return setError == ERROR_SUCCESS;
}

}  // namespace

#endif  // Q_OS_WIN

int runGrantAclChild(const QString &rootText, const QString &sidText) {
#ifdef Q_OS_WIN
    PSID sid = nullptr;
    if (!ConvertStringSidToSidW(wide(sidText), &sid)) return 10;
    const QString root = QDir::toNativeSeparators(QFileInfo(rootText).absoluteFilePath());
    const bool rootOk = addGrantAce(root, sid);
    bool ok = writable(root);
    if (!ok && rootOk) {
        // 根上的继承 ACE 没能覆盖已有子对象（子目录把继承关掉了，或卷不按预期传播）：
        // 逐个补一遍，让这条授权在这个目录树上真的成立。
        QDirIterator entries(root,
                             QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                             QDirIterator::Subdirectories);
        int visited = 0;
        while (entries.hasNext() && visited < kMaxTreeObjects) {
            const QString entry = entries.next();
            ++visited;
            if (QFileInfo(entry).isSymLink()) continue;
            addGrantAce(entry, sid);
        }
        ok = writable(root);
    }
    LocalFree(sid);
    if (!rootOk) return 11;
    return ok ? 0 : 12;
#else
    Q_UNUSED(rootText);
    Q_UNUSED(sidText);
    return 13;
#endif
}

bool grantWriteAcl(const QString &root, QString *problem) {
#ifdef Q_OS_WIN
    const QString sid = currentUserSid();
    if (sid.isEmpty()) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("Elevation", "取不到当前用户的 SID。");
        }
        return false;
    }
    const QString target = QDir::toNativeSeparators(QFileInfo(root).absoluteFilePath());
    const QString parameters = QStringLiteral("--fs-grant-acl=\"%1\" --fs-grant-sid=%2")
                                   .arg(target, sid);
    const QString executable = QCoreApplication::applicationFilePath();
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    // SEE_MASK_FLAG_NO_UI 只关掉 shell 自己的报错框，不影响 UAC 那一问。
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    info.lpVerb = L"runas";
    info.lpFile = wide(executable);
    info.lpParameters = wide(parameters);
    info.nShow = SW_HIDE;
    if (!ShellExecuteExW(&info)) {
        const DWORD code = GetLastError();
        if (problem != nullptr) {
            *problem = code == ERROR_CANCELLED
                           ? QCoreApplication::translate("Elevation", "已取消管理员确认。")
                           : QCoreApplication::translate("Elevation", "无法请求管理员权限：%1")
                                 .arg(winErrorText(code));
        }
        return false;
    }
    if (info.hProcess == nullptr) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("Elevation", "管理员进程没有启动。");
        }
        return false;
    }
    // 大目录的兜底扫描可能跑一阵：给 3 分钟，超时按失败处理（权限已经部分生效也不谎报成功）。
    const DWORD waited = WaitForSingleObject(info.hProcess, 180000);
    DWORD exitCode = 1;
    if (waited == WAIT_OBJECT_0) GetExitCodeProcess(info.hProcess, &exitCode);
    CloseHandle(info.hProcess);
    if (waited != WAIT_OBJECT_0) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("Elevation", "等待管理员操作超时。");
        }
        return false;
    }
    if (exitCode != 0) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("Elevation", "授予写权限失败（退出码 %1）。")
                           .arg(exitCode);
        }
        return false;
    }
    if (!writable(root)) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("Elevation", "已授予权限，但这个文件夹仍然写不进去。");
        }
        return false;
    }
    return true;
#else
    Q_UNUSED(root);
    if (problem != nullptr) *problem = QStringLiteral("unsupported");
    return false;
#endif
}

}  // namespace Elevation
