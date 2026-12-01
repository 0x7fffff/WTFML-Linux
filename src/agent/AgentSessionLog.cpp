/**
 * @file AgentSessionLog.cpp
 * @brief 按会话落盘的智能体日志（见 .hpp）。
 */

#include "AgentSessionLog.hpp"

#include "AgentPaths.hpp"
#include "AgentRedaction.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <mutex>
#include <QVersionNumber>

namespace {

constexpr qint64 kRotateBytes = 8 * 1024 * 1024;

/// 会话 id 只接受安全字符（它同时是文件名）。
bool safeId(const QString &id) {
    if (id.isEmpty() || id.size() > 64) return false;
    for (const QChar ch : id) {
        const bool ok = ch.isLetterOrNumber() || ch == QLatin1Char('-') || ch == QLatin1Char('_');
        if (!ok) return false;
    }
    return true;
}

QString flatten(const QString &text) {
    QString out = text;
    out.replace(QStringLiteral("\r\n"), QStringLiteral(" ⏎ "));
    out.replace(QLatin1Char('\n'), QStringLiteral(" ⏎ "));
    out.replace(QLatin1Char('\r'), QStringLiteral(" ⏎ "));
    return out;
}

std::mutex &lock() {
    static std::mutex mutex;
    return mutex;
}

}  // namespace

namespace AgentSessionLog {

qint64 rotateBytes() { return kRotateBytes; }

QString protectSensitiveText(const QString &text, bool encrypted) {
    if (!encrypted) {
        return text;
    }
    const QByteArray digest =
        QCryptographicHash::hash(text.toUtf8(), QCryptographicHash::Sha256).toHex();
    return QStringLiteral("sha256:") + QString::fromLatin1(digest.left(32));
}

QString pathFor(const QString &sessionId) {
    if (!safeId(sessionId)) return {};
    return AgentPaths::logsDir() + QLatin1Char('/') + sessionId + QStringLiteral(".log");
}

void append(const QString &sessionId, const QString &category, const QString &text) {
    const QString path = pathFor(sessionId);
    if (path.isEmpty()) return;
    // 凭据绝不进日志（和会话正文同一套遮挡）。
    const QString body = flatten(AgentRedaction::redact(text).text);
    if (body.isEmpty()) return;
    const QString line = QStringLiteral("%1 %2 %3\n")
                             .arg(QDateTime::currentDateTime().toString(
                                      QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")),
                                  category, body);

    std::lock_guard<std::mutex> guard(lock());
    QDir().mkpath(AgentPaths::logsDir());
    // 超阈值先轮转：只留一份旧档（`<id>.1.log`），再超就覆盖它。
    QFile file(path);
    if (file.size() > kRotateBytes) {
        file.close();
        const QString rotated = path + QStringLiteral(".1");
        QFile::remove(rotated);
        QFile::rename(path, rotated);
    }
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append)) return;
    file.write(line.toUtf8());
    file.close();
}

void begin(const QString &sessionId, const QString &skillId, const QString &model) {
    const QString path = pathFor(sessionId);
    if (path.isEmpty()) return;
    {
        std::lock_guard<std::mutex> guard(lock());
        if (QFile::exists(path) && QFile(path).size() > 0) return;
    }
    append(sessionId, QStringLiteral("session"),
           // 别用 `session=` 当键：`AgentRedaction` 会把 session 这类词根的值当凭据遮掉
           // （它防的是 session token）。这里只是记 id，用 `id=`。
           QStringLiteral("start id=%1 skill=%2 model=%3 launcher=%4 qt=%5")
               .arg(sessionId, skillId, model,
                    QCoreApplication::applicationVersion(),
                    QString::fromLatin1(qVersion())));
}

}  // namespace AgentSessionLog
