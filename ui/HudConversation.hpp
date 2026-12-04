/**
 * @file HudConversation.hpp
 * @brief HUD 下方浮层里的对话（#447，方案 §4.2、§6.2、§6.3，布局以 §12.2 为准）。
 *
 * 从上到下：进度条（安装 / 启动，紧挨输入条）→ 对话（用户那句 + 助手 Markdown 的纯文本渲染）
 * → 工具状态行（工具 `displayName` 加「…」，不画工具卡）→ 确认卡（`AgentApprovalCard`）
 * → 收尾行（Failed 的原因 +「打开完整界面」、Cancelled 的「已取消安装。」）。
 * 进度条以下是一块滚动区：内容超出可用高度就滚，新内容到了滚到底。
 *
 * 状态（`HudAgentState`）由这里按收到的东西推进；HudWindow 只负责摆放、▷ / 停止、Esc 收起。
 * 只是视图：不 include `src/`，数据和事件都由 HudWindow 的槽转进来。
 */

#pragma once

#include "AgentViewTypes.hpp"
#include "HudAgentState.hpp"

#include <QHash>
#include <QJsonObject>
#include <QWidget>

class AgentApprovalCard;
class QLabel;
class QPushButton;
class QScrollArea;
class QVBoxLayout;
class TaskProgressBar;

class HudConversation : public QWidget {
    Q_OBJECT

public:
    explicit HudConversation(QWidget *parent = nullptr);

    HudAgentState state() const { return m_state; }
    /// 有没有东西可显示（没有就不占浮层）。
    bool hasContent() const;

    /// 用户提交了一句：这一段已走完（Idle / Done / Failed / Cancelled）就清空另起一段；进入 Thinking。
    void beginTurn();
    void upsertMessage(const AgentView::Message &message);
    /// 工具状态行：@p displayName 加「…」；空串收起这一行。
    void setToolStatus(const QString &displayName);
    void showApproval(const QJsonObject &request);
    void hideApproval();
    void setStreaming(bool streaming);
    /// 安装进度：@p waiting 时第一行写「排队中」、进度条不确定态。
    void setInstallProgress(const QString &instanceName, const QString &step, int percent, bool waiting);
    void setLaunchProgress(const QString &instanceName, const QString &step, int percent);
    /// 启动有结果了：成功 → Done；失败 → Failed（一行原因）。
    void setLaunchResult(bool started, const QString &reason);
    /// 安装失败、模型出错等：Failed，一行原因 +「打开完整界面」。
    void setFailed(const QString &reason);
    /// 任务中心里取消了安装：Cancelled，「已取消安装。」。
    void setInstallCancelled();
    /// 装好了但没登录、不会自动启动：收起进度，滚动区里加一行「{name} 已装好，登录后自动启动」和「登录」按钮。
    /// 这一行跨段保留（用户再说话也不清），登录成功后由 clearLaunchNeedsLogin() 清掉。
    void setLaunchNeedsLogin(const QString &name);
    void clearLaunchNeedsLogin();
    /// 控制器给的一行提示（停止后「已停止生成，已保留收到的部分。」）：和「已取消安装。」同款淡字，不改状态。
    void showNotice(const QString &text);
    /// 回答确认卡（卡上的按钮、Confirming 时的 Esc / 停止都走这里）。@p session 为真时是「本会话允许」。
    void answerApproval(bool approved, bool session = false);
    /// ▷ 位的「停止」被点了：模型这一轮停下后算 Cancelled。
    void markStopRequested();

    /// 按 @p width 排版，整块（进度条 + 滚动区）不超过 @p maxHeight；返回整块的高。
    int fitHeight(int width, int maxHeight);

    QScrollArea *scrollArea() const { return m_scroll; }
    AgentApprovalCard *approvalCard() const { return m_card; }
    QWidget *progressBlock() const { return m_progress; }
    TaskProgressBar *progressBar() const { return m_bar; }
    QLabel *toolLine() const { return m_toolLine; }
    QLabel *endLine() const { return m_endText; }
    QWidget *loginRow() const { return m_loginRow; }
    QLabel *loginText() const { return m_loginText; }
    QPushButton *loginButton() const { return m_loginButton; }

signals:
    void approvalAnswered(bool approved);
    /// 卡上点了「本会话允许」（联网工具才有这颗按钮）。
    void approvalSessionAllowed();
    void stateChanged(HudAgentState state);
    /// 有新内容了（HUD 据此重摆浮层、收起过的再展开）。
    void contentChanged();
    /// 收尾行的「打开完整界面」。
    void expandRequested();
    /// 「登录后自动启动」那一行的「登录」。
    void loginRequested();

private:
    enum class Progress { None, Install, Launch };
    void setState(HudAgentState state);
    void clearSegment();
    void showEnd(const QString &text, bool failure);
    void touched();
    void restyle();

    QWidget *m_progress = nullptr;
    QLabel *m_progressTitle = nullptr;
    QLabel *m_progressPercent = nullptr;
    QLabel *m_progressStep = nullptr;
    TaskProgressBar *m_bar = nullptr;
    QScrollArea *m_scroll = nullptr;
    QWidget *m_flow = nullptr;
    QVBoxLayout *m_flowLayout = nullptr;
    QWidget *m_messages = nullptr;
    QVBoxLayout *m_messagesLayout = nullptr;
    QHash<QString, QLabel *> m_bubbles;
    QLabel *m_toolLine = nullptr;
    AgentApprovalCard *m_card = nullptr;
    QWidget *m_endRow = nullptr;
    QLabel *m_endText = nullptr;
    QPushButton *m_endExpand = nullptr;
    QWidget *m_loginRow = nullptr;
    QLabel *m_loginText = nullptr;
    QPushButton *m_loginButton = nullptr;

    HudAgentState m_state = HudAgentState::Idle;
    Progress m_progressKind = Progress::None;
    QString m_progressName;
    bool m_streaming = false;
    bool m_stopRequested = false;
    bool m_stickToBottom = true;  ///< 停在底部（差 8 px 以内）才跟着新内容滚
    QString m_modelError;
};
