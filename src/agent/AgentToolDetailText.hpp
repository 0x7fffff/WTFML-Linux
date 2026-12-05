/**
 * @file AgentToolDetailText.hpp
 * @brief 工具卡「详情」的可读摘要：把工具结果里的 JSON 折成几行给人看的字。
 *
 * 只产出文本，不决定怎么显示。原始 JSON 另走 `AgentView::ToolCard::rawDetail`，界面那一层
 * 需要时还能展开看全（单 I）。认得的工具按各自的形状写摘要，其余走通用兜底：只展开顶层字段。
 */

#pragma once

#include "AgentTypes.hpp"

#include <QJsonObject>
#include <QString>

namespace AgentToolDetailText {

/// @p toolName 是内部名（`play.instances` 这类，带命名空间的 wire 名也认）；
/// @p data 是工具结果（或参数）。认不出形状时退回通用兜底。
QString format(const QString &toolName, const QJsonObject &data);

/// 工具卡上一次结果怎么落：Cancelled = 用户在确认卡上点了「取消」（`ErrorKind::ApprovalDenied`），
/// 没执行、不算失败；其余没成功的是 Failed（含规则拒绝、权限不够）。
enum class Outcome { Done, Cancelled, Failed };

struct CardText {
    Outcome outcome = Outcome::Done;
    QString summary;
    QString detail;
};

/// 一次工具结果落到卡上的摘要与详情。
/// - Cancelled：摘要固定「未做任何改动。」（状态标签已经写了「已取消」），详情留空；各工具自己的
///   「用户拒绝了…」句子只给模型看。
/// - 规则拒绝的失败：结果里带 `cardReason`（给玩家看的那句，`AgentApprovalPolicy` 出），摘要用它；
///   给模型的原句留在原始数据里。没带 `cardReason` 的失败沿用工具给的那句。
/// @p errorKind 是 `AgentToolResult::error.kind`；@p ok 是 status 为 Ok。
CardText cardText(const QString &toolName, bool ok, Agent::ErrorKind errorKind,
                  const QString &summary, const QJsonObject &data);

}  // namespace AgentToolDetailText
