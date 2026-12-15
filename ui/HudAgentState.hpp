/**
 * @file HudAgentState.hpp
 * @brief HUD 对话这一段走到哪了（方案 §6.3）。只是视图侧的状态，由 `HudConversation` 自己推进。
 *
 * ```
 * Idle ──提交──▶ Thinking（▷ 换成「停止」）
 * Thinking ──只回文字──▶ Asking            Asking ──提交──▶ Thinking
 * Thinking ──审批──▶ Confirming（确认卡）   Confirming ──取消──▶ Thinking
 * Confirming ──安装并启动──▶ Installing（进度条）──任务成功──▶ Launching ──成功──▶ Done
 * Installing / Launching ──失败──▶ Failed（一行原因 +「打开完整界面」）
 * Installing ──任务中心取消──▶ Cancelled（「已取消安装。」）
 * Thinking ──停止 / 模型出错──▶ Cancelled / Failed
 * Done / Failed / Cancelled（以及 Idle）──下次提交──▶ 新的一段（清空对话），Thinking
 * ```
 */

#pragma once

enum class HudAgentState { Idle, Thinking, Asking, Confirming, Installing, Launching, Done, Failed, Cancelled };

/// 这一段已经走完：下次提交另起一段。
constexpr bool hudAgentSegmentOver(HudAgentState state) {
    return state == HudAgentState::Idle || state == HudAgentState::Done || state == HudAgentState::Failed ||
           state == HudAgentState::Cancelled;
}
