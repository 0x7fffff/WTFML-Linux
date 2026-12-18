/**
 * @file MissingFilesContext.cpp
 * @brief 全量正文的拼装（见 .hpp）。
 */

#include "MissingFilesContext.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStringList>

namespace {

/// 把报告/失败作业里的绝对路径压成实例内相对路径；找不到已知目录时只留文件名。
QString safePath(const QString &raw, const QString &instanceId) {
    QString path = QDir::fromNativeSeparators(raw).trimmed();
    if (path.isEmpty()) return {};
    if (path.startsWith(QStringLiteral("//?/UNC/"), Qt::CaseInsensitive)) {
        path = QStringLiteral("//") + path.mid(8);
    } else if (path.startsWith(QStringLiteral("//?/"), Qt::CaseInsensitive)) {
        path = path.mid(4);
    }
    path = QDir::cleanPath(path);
    static const QStringList markers{
        QStringLiteral("/libraries/"), QStringLiteral("/assets/"),
        QStringLiteral("/versions/"),  QStringLiteral("/mods/"),
        QStringLiteral("/config/"),    QStringLiteral("/defaultconfigs/"),
        QStringLiteral("/logs/"),      QStringLiteral("/saves/"),
        QStringLiteral("/crash-reports/"), QStringLiteral("/servers/")};
    for (const QString &marker : markers) {
        const int at = path.indexOf(marker, 0, Qt::CaseInsensitive);
        if (at >= 0) return path.mid(at + 1);
    }
    const QString instanceMarker = QStringLiteral("/versions/%1/").arg(instanceId);
    if (!instanceId.isEmpty()) {
        const int at = path.indexOf(instanceMarker, 0, Qt::CaseInsensitive);
        if (at >= 0) return path.mid(at + instanceMarker.size());
    }
    if (path.startsWith(QLatin1Char('/')) || path.startsWith(QStringLiteral("//")) ||
        QRegularExpression(QStringLiteral(R"(^[A-Za-z]:[\\/])")).match(path).hasMatch() ||
        path.contains(QStringLiteral(".."))) {
        path = QFileInfo(path).fileName();
    }
    return path;
}

/// 原因里若带绝对路径，同样不留盘符或目录结构。
QString redactPaths(const QString &text) {
    static const QRegularExpression pattern(
        QStringLiteral(R"((?:[A-Za-z]:[\\/]|\\\\[^\\\s]+[\\/]|/(?:Users|home)/|file://)[^\[\],;"'\r\n]*)"),
        QRegularExpression::CaseInsensitiveOption);
    QString result = text;
    result.replace(pattern, QStringLiteral("<path>"));
    return result;
}

}  // namespace

namespace MissingFilesContext {

QString build(const Input &input) {
    const QString name = input.instanceName.isEmpty() ? input.instanceId : input.instanceName;
    QStringList lines;
    lines << QCoreApplication::translate("MissingFilesContext", "实例：%1（%2）")
                 .arg(name, input.instanceId);

    const VersionIntegrity::Report &report = input.report;
    const bool hasReport = !report.error.isEmpty() || report.checked > 0 || !report.problems.isEmpty();
    if (hasReport) {
        // plainReport() 自己就按组列全（标题、结论、逐条「名字：那句话」+ 路径），这里只把
        // 路径投影成实例内相对路径；盘符、用户目录和自定义游戏根目录不进模型上下文。
        VersionIntegrity::Report projected = report;
        for (VersionIntegrity::Verdict &verdict : projected.problems) {
            verdict.path = safePath(verdict.path, input.instanceId);
        }
        lines << VersionIntegrity::plainReport(projected, name);
    }
    if (!input.blockedReason.isEmpty()) {
        lines << QCoreApplication::translate("MissingFilesContext", "补全没有执行：%1")
                     .arg(input.blockedReason);
    }
    if (!input.failedJobs.isEmpty()) {
        lines << QCoreApplication::translate("MissingFilesContext",
                                             "下载失败的 %1 个文件（每行：目标路径 — 原因）：")
                     .arg(input.failedJobs.size());
        for (const DownloadManager::FailedJob &job : input.failedJobs) {
            const QString path = safePath(job.destinationPath, input.instanceId);
            const QString reason = redactPaths(job.reason);
            lines << (reason.isEmpty() ? path : QStringLiteral("%1 — %2").arg(path, reason));
        }
    }
    return lines.join(QLatin1Char('\n'));
}

}  // namespace MissingFilesContext
