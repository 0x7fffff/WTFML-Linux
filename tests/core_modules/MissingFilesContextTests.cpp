/**
 * @file MissingFilesContextTests.cpp
 * @brief 「文件缺失」提示转发给智能体的全量正文：一条都不截断、不带下载地址。
 */

#include "Support.hpp"

#include "manage/MissingFilesContext.hpp"

void runMissingFilesContextTests() {
    section("ZMC. 文件缺失提示转发给智能体的全量正文");

    MissingFilesContext::Input input;
    input.instanceId = QStringLiteral("海波篮子");
    input.instanceName = QStringLiteral("海波篮子");

    // 96 条问题 + 96 条下载失败：界面上那句提示只列前 8 条 / 前 10 条，这里要全部在。
    VersionIntegrity::Report report;
    report.checked = 97;
    for (int i = 0; i < 96; ++i) {
        VersionIntegrity::Verdict verdict;
        verdict.status = VersionIntegrity::Status::Missing;
        verdict.label = QStringLiteral("lib%1").arg(i);
        verdict.path = QStringLiteral("D:/game/libraries/lib%1.jar").arg(i);
        verdict.group = VersionIntegrity::Group::Libraries;
        report.problems.append(verdict);

        DownloadManager::FailedJob job;
        job.url = QStringLiteral("https://example.invalid/lib%1.jar?token=secret").arg(i);
        job.destinationPath = verdict.path;
        job.reason = QStringLiteral("HTTP 403");
        input.failedJobs.append(job);
    }
    input.report = report;

    const QString text = MissingFilesContext::build(input);
    check(text.contains(QStringLiteral("97 个文件里 96 个要修：缺 96 个、坏 0 个")),
          "★ ZMC1 结论那一句在", text.left(200));
    bool allProblems = true;
    bool allFailures = true;
    for (int i = 0; i < 96; ++i) {
        if (!text.contains(QStringLiteral("libraries/lib%1.jar").arg(i))) allProblems = false;
        if (!text.contains(QStringLiteral("libraries/lib%1.jar — HTTP 403").arg(i))) allFailures = false;
    }
    check(allProblems, "★ ZMC1 96 条问题一条不少（界面上只列前 8 条）");
    check(allFailures, "★ ZMC1 96 条下载失败一条不少，每条带原因（界面上只列前 10 条）");
    check(!text.contains(QStringLiteral("还有")),
          "★ ZMC1 没有「……还有 N 个」那种截断尾巴");
    check(!text.contains(QStringLiteral("D:/game")) && !text.contains(QStringLiteral("D:\\game")),
          "★ ZMC1 绝对游戏目录不进模型上下文");
    check(!text.contains(QStringLiteral("example.invalid")) && !text.contains(QStringLiteral("token=secret")),
          "★ ZMC1 下载地址不转发");

    // 手上没有体检报告的那条提示（用户点补全失败）：不能凭空写一句「0 个文件都完好」。
    MissingFilesContext::Input onlyFailures;
    onlyFailures.instanceId = QStringLiteral("1.20.1");
    onlyFailures.failedJobs = input.failedJobs;
    const QString failuresText = MissingFilesContext::build(onlyFailures);
    check(!failuresText.contains(QStringLiteral("个文件都完好"))
              && !failuresText.contains(QStringLiteral("完整性检查")),
          "★ ZMC2 没有体检报告时不写完整性那一段", failuresText.left(120));
    check(failuresText.contains(QStringLiteral("下载失败的 96 个文件")),
          "★ ZMC2 失败清单照样全量在");

    // 补全压根没跑起来（占用 / 磁盘不可用）：原因要带上。
    MissingFilesContext::Input blocked;
    blocked.instanceId = QStringLiteral("1.20.1");
    blocked.report = report;
    blocked.blockedReason = QStringLiteral("已有下载或安装任务正在进行");
    const QString blockedText = MissingFilesContext::build(blocked);
    check(blockedText.contains(QStringLiteral("补全没有执行：已有下载或安装任务正在进行")),
          "★ ZMC3 补全没跑起来的原因带上了");
}
