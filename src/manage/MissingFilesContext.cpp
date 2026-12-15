/**
 * @file MissingFilesContext.cpp
 * @brief 全量正文的拼装（见 .hpp）。
 */

#include "MissingFilesContext.hpp"

#include <QCoreApplication>
#include <QStringList>

namespace MissingFilesContext {

QString build(const Input &input) {
    const QString name = input.instanceName.isEmpty() ? input.instanceId : input.instanceName;
    QStringList lines;
    lines << QCoreApplication::translate("MissingFilesContext", "实例：%1（%2）")
                 .arg(name, input.instanceId);

    const VersionIntegrity::Report &report = input.report;
    const bool hasReport = !report.error.isEmpty() || report.checked > 0 || !report.problems.isEmpty();
    if (hasReport) {
        // plainReport() 自己就按组列全（标题、结论、逐条「名字：那句话」+ 路径），这里不另写一套。
        lines << VersionIntegrity::plainReport(report, name);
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
            lines << (job.reason.isEmpty()
                          ? job.destinationPath
                          : QStringLiteral("%1 — %2").arg(job.destinationPath, job.reason));
        }
    }
    return lines.join(QLatin1Char('\n'));
}

}  // namespace MissingFilesContext
