/**
 * @file AgentToolDetailText.hpp
 * @brief 工具卡「详情」的可读摘要：把工具结果里的 JSON 折成几行给人看的字。
 *
 * 只产出文本，不决定怎么显示。原始 JSON 另走 `AgentView::ToolCard::rawDetail`，界面那一层
 * 需要时还能展开看全（单 I）。认得的工具按各自的形状写摘要，其余走通用兜底：只展开顶层字段。
 */

#pragma once

#include <QJsonObject>
#include <QString>

namespace AgentToolDetailText {

/// @p toolName 是内部名（`play.instances` 这类，带命名空间的 wire 名也认）；
/// @p data 是工具结果（或参数）。认不出形状时退回通用兜底。
QString format(const QString &toolName, const QJsonObject &data);

}  // namespace AgentToolDetailText
