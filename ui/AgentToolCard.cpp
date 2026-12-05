/**
 * @file AgentToolCard.cpp
 * @brief 工具卡片的渲染。
 */

#include "AgentToolCard.hpp"
#include "AgentPanelPaint.hpp"

#include "Theme.hpp"

#include <QFont>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QTextOption>
#include <QToolButton>
#include <QVBoxLayout>

namespace {
constexpr int kRawDetailMaxHeight = 220;
constexpr int kRawDetailFramePadding = 18;
}  // namespace

AgentToolCard::AgentToolCard(const AgentView::ToolCard &card, QWidget *parent)
    : QWidget(parent), m_card(card) {
    setObjectName(QStringLiteral("agentToolCard"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 8, 12, 8);
    layout->setSpacing(4);
    auto *header = new QHBoxLayout;
    header->setContentsMargins(0, 0, 0, 0);
    m_title = new QLabel(this);
    m_title->setObjectName(QStringLiteral("agentToolTitle"));
    QFont titleFont = m_title->font();
    titleFont.setBold(true);
    m_title->setFont(Theme::textFont(titleFont, Theme::TextRole::Caption));
    header->addWidget(m_title);
    m_summary = new QLabel(this);
    m_summary->setObjectName(QStringLiteral("agentToolSummary"));
    m_summary->setWordWrap(true);
    m_summary->setForegroundRole(QPalette::PlaceholderText);
    header->addWidget(m_summary, 1);
    m_toggle = new QToolButton(this);
    m_toggle->setObjectName(QStringLiteral("agentToolToggle"));
    m_toggle->setText(tr("详情"));
    m_toggle->setCheckable(true);
    m_toggle->setAutoRaise(true);
    header->addWidget(m_toggle);
    layout->addLayout(header);
    m_detail = new QLabel(this);
    m_detail->setObjectName(QStringLiteral("agentToolDetail"));
    m_detail->setWordWrap(true);
    m_detail->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_detail->hide();
    layout->addWidget(m_detail);
    m_rawToggle = new QToolButton(this);
    m_rawToggle->setObjectName(QStringLiteral("agentToolRawToggle"));
    m_rawToggle->setText(tr("原始数据"));
    m_rawToggle->setCheckable(true);
    m_rawToggle->setAutoRaise(true);
    m_rawToggle->hide();
    layout->addWidget(m_rawToggle, 0, Qt::AlignLeft);
    m_rawDetail = new QPlainTextEdit(this);
    m_rawDetail->setObjectName(QStringLiteral("agentToolRawDetail"));
    m_rawDetail->setReadOnly(true);
    QFont rawFont =
        Theme::textFont(QFontDatabase::systemFont(QFontDatabase::FixedFont), Theme::TextRole::Caption);
    rawFont.setStyleHint(QFont::Monospace);
    rawFont.setFixedPitch(true);
    m_rawDetail->setFont(rawFont);
    m_rawDetail->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    m_rawDetail->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    m_rawDetail->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_rawDetail->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_rawDetail->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_rawDetail->hide();
    layout->addWidget(m_rawDetail);
    connect(m_toggle, &QToolButton::toggled, this, [this](bool on) {
        if (!on) m_rawToggle->setChecked(false);
        syncExpandedVisibility();
    });
    connect(m_rawToggle, &QToolButton::toggled, this, [this](bool) { syncExpandedVisibility(); });
    refresh();
}

void AgentToolCard::setCard(const AgentView::ToolCard &card) {
    m_card = card;
    refresh();
}

void AgentToolCard::syncExpandedVisibility() {
    const bool expanded = m_toggle->isChecked();
    const bool hasDetail = !m_card.detail.isEmpty();
    const bool hasRaw = !m_card.rawDetail.isEmpty();
    m_detail->setVisible(expanded && hasDetail);
    m_rawToggle->setVisible(expanded && hasRaw);
    m_rawDetail->setVisible(expanded && hasRaw && m_rawToggle->isChecked());
}

void AgentToolCard::refresh() {
    m_title->setText(m_card.title);
    m_summary->setText(m_card.summary);
    QString status;
    switch (m_card.status) {
    case AgentView::ToolCardStatus::Pending: status = tr("待执行"); break;
    case AgentView::ToolCardStatus::Running: status = tr("执行中…"); break;
    case AgentView::ToolCardStatus::Done: status = tr("已完成"); break;
    case AgentView::ToolCardStatus::Error: status = tr("失败"); break;
    case AgentView::ToolCardStatus::Cancelled: status = tr("已取消"); break;
    }
    const QString suffix = status.isEmpty() ? QString() : QStringLiteral(" · ") + status;
    if (!suffix.isEmpty() && !m_summary->text().endsWith(suffix)) {
        m_summary->setText(m_card.summary + suffix);
    }
    m_detail->setText(m_card.detail);
    m_rawDetail->setPlainText(m_card.rawDetail);
    const int lineHeight = QFontMetrics(m_rawDetail->font()).lineSpacing();
    const int lines = qMax(2, m_rawDetail->document()->blockCount());
    m_rawDetail->setFixedHeight(qBound(lineHeight * 2 + kRawDetailFramePadding,
                                       lineHeight * lines + kRawDetailFramePadding, kRawDetailMaxHeight));
    const bool hasAnyDetail = !m_card.detail.isEmpty() || !m_card.rawDetail.isEmpty();
    m_toggle->setVisible(hasAnyDetail);
    if (!hasAnyDetail) m_toggle->setChecked(false);
    if (m_card.rawDetail.isEmpty()) m_rawToggle->setChecked(false);
    syncExpandedVisibility();
}

void AgentToolCard::paintEvent(QPaintEvent *) {
    paintAgentSoftPanel(this, 10);
}
