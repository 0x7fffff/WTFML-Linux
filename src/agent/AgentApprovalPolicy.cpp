/**
 * @file AgentApprovalPolicy.cpp
 * @brief 审批矩阵（见 .hpp）。
 */

#include "AgentApprovalPolicy.hpp"

#include "AgentTool.hpp"

namespace AgentApprovalPolicy {

Tier tierOf(const QString &toolName, AgentRisk risk, const QString &workspaceId) {
    // 五档按"它会动到哪一层盘"分，不是按风险等级分。风险等级只用来兜底。
    //
    // 为什么单独分"真实 versions/ 写入"与"共享 libraries/ 写入"：两者都动盘，
    // 但后者修的是所有实例共用的一份库，一个实例修坏就一起坏，不能让一次会话放行批量生效。
    if (toolName.startsWith(QStringLiteral("loader."))) return Tier::RealVersionWrite;
    if (toolName == QStringLiteral("instance.repairCore")) return Tier::SharedLibraryWrite;
    if (risk == AgentRisk::ReadOnly) return Tier::LocalRead;
    if (risk == AgentRisk::NetworkRead) return Tier::PlatformQuery;
    if (toolName == QStringLiteral("web.search") || toolName == QStringLiteral("web.fetch")) {
        return Tier::PlatformQuery;
    }
    if (toolName == QStringLiteral("command.diagnose")) return Tier::LocalRead;
    if (risk == AgentRisk::ExternalMcp) return Tier::PlatformQuery;
    // 写类：**只有带工作区的**才算工作区修改（改的是副本）。不带 workspaceId 的写
    // 直接落到真实实例上，比工作区那一档重，按真实写入处理 —— 这一条不能放宽，
    // 放宽一次就等于给"跨工作区/原实例写入"开了会话级放行的口子。
    if (risk == AgentRisk::Write || risk == AgentRisk::Destructive || risk == AgentRisk::Command) {
        if (!workspaceId.isEmpty()) return Tier::WorkspaceWrite;
        return Tier::RealVersionWrite;
    }
    return Tier::LocalRead;
}

TierInfo infoFor(Tier tier) {
    TierInfo info;
    info.tier = tier;
    switch (tier) {
    case Tier::LocalRead:
        info.key = QStringLiteral("local_read");
        info.autoApprove = true;
        info.sessionScoped = false;
        info.batchForbidden = false;
        break;
    case Tier::PlatformQuery:
        info.key = QStringLiteral("platform_query");
        info.autoApprove = false;
        info.sessionScoped = true;
        info.batchForbidden = false;
        break;
    case Tier::WorkspaceWrite:
        info.key = QStringLiteral("workspace_write");
        info.autoApprove = false;
        info.sessionScoped = true;
        info.batchForbidden = false;
        break;
    case Tier::RealVersionWrite:
        info.key = QStringLiteral("real_version_write");
        info.autoApprove = false;
        info.sessionScoped = false;
        info.batchForbidden = true;
        break;
    case Tier::SharedLibraryWrite:
        info.key = QStringLiteral("shared_library_write");
        info.autoApprove = false;
        info.sessionScoped = false;
        info.batchForbidden = true;
        break;
    }
    return info;
}

bool allowsSessionApproval(const QString &toolName, const QString &workspaceId) {
    const TierInfo info = infoFor(tierOf(toolName, AgentToolRegistry::find(toolName).risk, workspaceId));
    return info.sessionScoped;
}

bool allowsSessionApproval(const QString &toolName) {
    return allowsSessionApproval(toolName, QString());
}

Decision decide(const QString &toolName, AgentRisk risk, bool egressNeedsConfirmation) {
    // 方案 P9/P10：`play.*` 只出现在 `play` 技能的白名单里，按工具名特判就等于按模式限定。
    // 启动已有实例与启动器自家的平台查询都自动；新建实例是「确认一次」，逐次审批。
    if (toolName.startsWith(QStringLiteral("play."))) {
        return toolName == QStringLiteral("play.install") ? Decision::PerAction : Decision::Auto;
    }
    if (risk == AgentRisk::Write || risk == AgentRisk::Destructive ||
        risk == AgentRisk::Command || risk == AgentRisk::ExternalMcp) {
        return Decision::PerAction;
    }
    if (egressNeedsConfirmation) return Decision::PerAction;
    if (toolName == QStringLiteral("fs.listNames")) return Decision::PerAction;
    return Decision::Auto;
}

QJsonObject request(const QString &toolName, const QString &displayName, const QString &target,
                    const QString &summary, const QString &preview, const QString &diff,
                    const QString &backupHint, const QJsonObject &egress) {
    return requestForTool(toolName, QString(), displayName, target, summary, preview, diff,
                          backupHint, egress);
}

QJsonObject requestForTool(const QString &toolName, const QString &workspaceId,
                          const QString &displayName, const QString &target,
                          const QString &summary, const QString &preview, const QString &diff,
                          const QString &backupHint, const QJsonObject &egress) {
    // 审批卡上把档位摆出来：同一句"允许"在不同档上的后果不一样，用户有权知道。
    const TierInfo tier = infoFor(tierOf(toolName, AgentToolRegistry::find(toolName).risk, workspaceId));
    return QJsonObject{
        {QStringLiteral("schema"), 1},
        {QStringLiteral("tool"), toolName},
        {QStringLiteral("displayName"), displayName},
        {QStringLiteral("target"), target},
        {QStringLiteral("summary"), summary},
        {QStringLiteral("preview"), preview},
        {QStringLiteral("diff"), diff},
        {QStringLiteral("backupHint"), backupHint},
        {QStringLiteral("egress"), egress},
        {QStringLiteral("approvalTier"), tier.key},
        {QStringLiteral("batchForbidden"), tier.batchForbidden},
        {QStringLiteral("sessionAllowAvailable"), tier.sessionScoped},
    };
}

bool approvalRequestLooksPersisted(const QJsonObject &object) {
    return object.value(QStringLiteral("schema")).toInt() > 0 &&
           !object.value(QStringLiteral("tool")).toString().isEmpty() &&
           !object.contains(QStringLiteral("approved"));
}

}  // namespace AgentApprovalPolicy
