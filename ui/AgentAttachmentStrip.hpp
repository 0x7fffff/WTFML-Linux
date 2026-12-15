/**
 * @file AgentAttachmentStrip.hpp
 * @brief 输入框上方那一排待发附件（#389）：56×56 圆角缩略图 + 右上角删除。
 *
 * 纯界面：只认 `AgentView::PendingAttachment` 值，不读盘、不联网。空表时 `hide()`，与没有附件时
 * 的输入岛一模一样。
 */

#pragma once

#include "AgentViewTypes.hpp"

#include <QList>
#include <QWidget>

class QHBoxLayout;
class QScrollArea;

class AgentAttachmentStrip : public QWidget {
    Q_OBJECT

public:
    explicit AgentAttachmentStrip(QWidget *parent = nullptr);

    /// 换成这一份（空表 = 收起）。`setAttachments()` 之后条子自己负责显示/隐藏。
    void setAttachments(const QList<AgentView::PendingAttachment> &attachments);
    int count() const { return m_attachments.size(); }

signals:
    /// 用户点了第 @p index 格的删除。
    void removeRequested(int index);

private:
    void rebuild();

    QScrollArea *m_scroll = nullptr;
    QWidget *m_host = nullptr;
    QHBoxLayout *m_row = nullptr;
    QList<AgentView::PendingAttachment> m_attachments;
};
