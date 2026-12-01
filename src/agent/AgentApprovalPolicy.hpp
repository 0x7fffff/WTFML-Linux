/**
 * @file AgentApprovalPolicy.hpp
 * @brief 审批闸：只读自动；写/删/升级/命令/外部 MCP 逐次确认。
 *
 * Stage 1B 没有 web.search/fetch，因此**不存在任何会话级放行**。审批状态只存“请求”，
 * 不存“已批准”布尔；重启后必须重新确认。
 */

#pragma once

#include "AgentTool.hpp"

#include <QJsonObject>
#include <QString>

namespace AgentApprovalPolicy {

enum class Decision { Auto, PerAction, Blocked };

/**
 * 审批档：按"会动到哪一层盘"分五档，而不是按风险等级一刀切。
 *
 * 分档的理由：本地只读诊断失败一次没什么代价；外部平台查询只是发 hash 出去；工作区修改
 * 改的是副本；而真实 `versions/` 与共享 `libraries/` 的写入会改变下一个实例的启动条件。
 * 前三档可以在会话内放行（用户点了“本会话允许”，仍是一次明确授权），后两档不行。
 */
enum class Tier {
    LocalRead,          ///< 本地只读诊断（含内置诊断命令）
    PlatformQuery,      ///< 外部平台查询 / 联网读 / 外部 MCP
    WorkspaceWrite,     ///< 事务工作区里的修改（改的是副本）
    RealVersionWrite,   ///< 真实 `versions/` 写入（`loader.*`）
    SharedLibraryWrite, ///< 共享 `libraries/` 写入（`instance.repairCore`）
};

struct TierInfo {
    Tier tier = Tier::LocalRead;
    QString key;             ///< `local_read` / `platform_query` / `workspace_write` /
                             ///< `real_version_write` / `shared_library_write`
    bool autoApprove = false;///< 不需要审批卡
    bool sessionScoped = false; ///< 可以“本会话允许”（会话内不再逐次确认）
    bool batchForbidden = false;///< 不可批量放行：每次都是独立一张卡
};

/// 这个工具在这个调用上下文里属于哪一档。@p workspaceId 非空 = 落到事务工作区。
Tier tierOf(const QString &toolName, AgentRisk risk, const QString &workspaceId = QString());
TierInfo infoFor(Tier tier);

/// 只有前面三档允许“本会话放行”；`loader.*`、`instance.repairCore`、跨工作区写入一律 false。
bool allowsSessionApproval(const QString &toolName, const QString &workspaceId);
bool allowsSessionApproval(const QString &toolName);

Decision decide(const QString &toolName, AgentRisk risk, bool egressNeedsConfirmation);

/// 组装持久化/展示用的审批请求（不含“已批准”字段）。
QJsonObject request(const QString &toolName, const QString &displayName, const QString &target,
                    const QString &summary, const QString &preview, const QString &diff,
                    const QString &backupHint, const QJsonObject &egress);

/// 同上，但把调用上下文（工作区块）带进来，审批卡上就能写明档位与“不可批量”。
QJsonObject requestForTool(const QString &toolName, const QString &workspaceId,
                          const QString &displayName, const QString &target,
                          const QString &summary, const QString &preview, const QString &diff,
                          const QString &backupHint, const QJsonObject &egress);

bool approvalRequestLooksPersisted(const QJsonObject &object);

}  // namespace AgentApprovalPolicy
