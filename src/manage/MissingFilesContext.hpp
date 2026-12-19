/**
 * @file MissingFilesContext.hpp
 * @brief 「文件缺失」提示转发给智能体时用的全量正文（纯函数，不读盘、不联网）。
 *
 * 界面上那句提示是给人看的：`LaunchController` 只列前 8 条问题，
 * `VersionManager::onAllDownloadsFinished()` 只列前 10 条失败路径，其余折成「……还有 N 个」。
 * 交给智能体的那一份要**全部**在，所以单独拼一份，不复用那两句截断文案。
 *
 * 限制：不转发下载地址（`DownloadManager::FailedJob::url`）—— 第三方镜像地址可能带凭据；
 * 逐条路径只保留实例内相对路径或文件名，盘符、用户目录和自定义游戏根目录不进模型。
 */

#pragma once

#include "VersionIntegrity.hpp"

#include <QList>
#include <QString>

namespace MissingFilesContext {

/// 一次「文件缺失」提示带在身上的全部事实。
struct Input {
    QString instanceId;    ///< 版本目录名
    QString instanceName;  ///< 玩家起的名字（空 = 用 id）
    /// 最后一次体检的完整结论。`checked == 0` 且没有 error 时正文里不写这一段
    /// （补全失败那条提示手上没有体检报告，不能凭空写一句「0 个文件都完好」）。
    VersionIntegrity::Report report;
    /// 这一批补全失败的全部作业（`VersionManager::lastBatchFailures()`）。
    QList<DownloadManager::FailedJob> failedJobs;
    /// 补全压根没跑起来的原因（占用 / 磁盘不可用 / 被拒）；空 = 跑过了。
    QString blockedReason;
};

/// 拼出要发给智能体的正文：实例、完整性结论与逐条问题、没跑起来的原因、逐条下载失败。
/// **一条都不截断。**
QString build(const Input &input);

}  // namespace MissingFilesContext
