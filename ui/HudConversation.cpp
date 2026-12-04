#include "HudConversation.hpp"

#include "AgentApprovalCard.hpp"
#include "AgentMarkdown.hpp"
#include "TaskProgressBar.hpp"
#include "Theme.hpp"

#include <QCoreApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QStyle>
#include <QVBoxLayout>

#include <algorithm>

namespace {
constexpr int kSpacing = 8;
constexpr int kBarHeight = 6;

QFont pixelFont(QFont font, int px) {
    font.setPixelSize(px);
    return font;
}

/// 对话里的一段字。用户那句垫一层淡主题色的圆角底、靠右；助手的不垫底、占满宽。
class Bubble final : public QLabel {
public:
    Bubble(bool user, QWidget *parent) : QLabel(parent), m_user(user) {
        setWordWrap(true);
        setFont(pixelFont(font(), Theme::textSize(Theme::TextRole::Body)));
        if (user) {
            setTextFormat(Qt::PlainText);
            setContentsMargins(10, 6, 10, 6);
            setTextInteractionFlags(Qt::TextSelectableByMouse);
        } else {
            setTextFormat(Qt::RichText);
            setContentsMargins(2, 0, 2, 0);
            setOpenExternalLinks(true);
            setTextInteractionFlags(Qt::TextBrowserInteraction);
            setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        }
    }
    bool isUser() const { return m_user; }
    QString plain;  ///< 用户那句的原文（量宽用）

protected:
    void paintEvent(QPaintEvent *event) override {
        if (m_user) {
            QPainter p(this);
            p.setRenderHint(QPainter::Antialiasing, true);
            p.setPen(Qt::NoPen);
            p.setBrush(Theme::tokens().selected);
            p.drawRoundedRect(QRectF(rect()), 10, 10);
        }
        QLabel::paintEvent(event);
    }

private:
    bool m_user = false;
};

/// 淡字挂应用样式表的 `wtfmlTextRole=secondary`，绘制时按当前主题取色。只写调色板留不住：真窗口样张里
/// 工具行画成了正文色。最可能的来路是换主题时 Theme::repolishWidgets 对每个控件 polish，QStyleSheetStyle
/// 先把第一次 polish 时存下的调色板还原回去，而这几行第一次 polish 早于 restyle() 着色。
void markSecondary(QLabel *label, bool on) {
    const QByteArray role = Theme::textRolePropertyName().toUtf8();
    if (label->property(role.constData()).isValid() == on) return;
    label->setProperty(role.constData(), on ? QVariant(Theme::secondaryTextRoleValue()) : QVariant());
    label->style()->unpolish(label);  // 属性变了要重算样式表
    label->style()->polish(label);
}

/// 收尾行：Failed 垫一层淡危险色，Cancelled 不垫。
class EndRow final : public QWidget {
public:
    using QWidget::QWidget;
    bool failure = false;

protected:
    void paintEvent(QPaintEvent *) override {
        if (!failure) return;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(Theme::tokens().dangerSoft);
        p.drawRoundedRect(QRectF(rect()), 8, 8);
    }
};
}  // namespace

HudConversation::HudConversation(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("hudConversation"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(kSpacing);
    layout->setSizeConstraint(QLayout::SetNoConstraint);

    // ---- 进度条：紧挨输入条，标题 + 右边百分比，副行是任务步骤原文 ----
    m_progress = new QWidget(this);
    m_progress->setObjectName(QStringLiteral("hudProgress"));
    auto *progress = new QVBoxLayout(m_progress);
    progress->setContentsMargins(4, 2, 4, 2);
    progress->setSpacing(4);
    auto *head = new QHBoxLayout;
    head->setContentsMargins(0, 0, 0, 0);
    head->setSpacing(8);
    m_progressTitle = new QLabel(m_progress);
    m_progressTitle->setObjectName(QStringLiteral("hudProgressTitle"));
    m_progressTitle->setFont(pixelFont(m_progressTitle->font(), Theme::textSize(Theme::TextRole::Body)));
    m_progressTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    head->addWidget(m_progressTitle, 1);
    m_progressPercent = new QLabel(m_progress);
    m_progressPercent->setObjectName(QStringLiteral("hudProgressPercent"));
    m_progressPercent->setFont(pixelFont(m_progressPercent->font(), Theme::textSize(Theme::TextRole::Caption)));
    head->addWidget(m_progressPercent);
    progress->addLayout(head);
    m_progressStep = new QLabel(m_progress);
    m_progressStep->setObjectName(QStringLiteral("hudProgressStep"));
    m_progressStep->setFont(pixelFont(m_progressStep->font(), Theme::textSize(Theme::TextRole::Caption)));
    m_progressStep->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    progress->addWidget(m_progressStep);
    m_bar = new TaskProgressBar(m_progress);
    m_bar->setObjectName(QStringLiteral("hudProgressBar"));
    m_bar->setFixedHeight(kBarHeight);
    m_bar->setTextVisible(false);
    progress->addWidget(m_bar);
    m_progress->hide();
    layout->addWidget(m_progress);

    // ---- 滚动区：对话、工具状态行、确认卡、收尾行 ----
    m_scroll = new QScrollArea(this);
    m_scroll->setObjectName(QStringLiteral("hudConversationScroll"));
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setWidgetResizable(true);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scroll->setAutoFillBackground(false);
    m_scroll->viewport()->setAutoFillBackground(false);
    m_flow = new QWidget;
    m_flow->setObjectName(QStringLiteral("hudConversationFlow"));
    m_flow->setAutoFillBackground(false);
    m_flowLayout = new QVBoxLayout(m_flow);
    m_flowLayout->setContentsMargins(0, 0, 0, 0);
    m_flowLayout->setSpacing(kSpacing);
    m_messages = new QWidget(m_flow);
    m_messages->setObjectName(QStringLiteral("hudMessages"));
    m_messagesLayout = new QVBoxLayout(m_messages);
    m_messagesLayout->setContentsMargins(0, 0, 0, 0);
    m_messagesLayout->setSpacing(kSpacing);
    m_messages->hide();
    m_flowLayout->addWidget(m_messages);
    m_toolLine = new QLabel(m_flow);
    m_toolLine->setObjectName(QStringLiteral("hudToolStatus"));
    m_toolLine->setFont(pixelFont(m_toolLine->font(), Theme::textSize(Theme::TextRole::Caption)));
    m_toolLine->setContentsMargins(2, 0, 2, 0);
    m_toolLine->hide();
    m_flowLayout->addWidget(m_toolLine);
    m_card = new AgentApprovalCard(m_flow);
    m_card->hide();
    connect(m_card, &AgentApprovalCard::allowed, this, [this]() { answerApproval(true); });
    connect(m_card, &AgentApprovalCard::denied, this, [this]() { answerApproval(false); });
    connect(m_card, &AgentApprovalCard::sessionAllowed, this, [this]() { answerApproval(true, true); });
    m_flowLayout->addWidget(m_card);
    auto *end = new EndRow(m_flow);
    end->setObjectName(QStringLiteral("hudEndRow"));
    m_endRow = end;
    auto *endLayout = new QHBoxLayout(m_endRow);
    endLayout->setContentsMargins(12, 4, 4, 4);
    endLayout->setSpacing(8);
    m_endText = new QLabel(m_endRow);
    m_endText->setObjectName(QStringLiteral("hudEndText"));
    m_endText->setWordWrap(true);
    m_endText->setFont(pixelFont(m_endText->font(), Theme::textSize(Theme::TextRole::Caption)));
    endLayout->addWidget(m_endText, 1);
    // 和启动失败那一行同一句（同一条译文）。
    m_endExpand = new QPushButton(QCoreApplication::translate("HudWindow", "打开完整界面"), m_endRow);
    m_endExpand->setObjectName(QStringLiteral("hudEndExpand"));
    m_endExpand->setCursor(Qt::PointingHandCursor);
    Theme::markButton(m_endExpand, Theme::ButtonKind::Ghost);
    connect(m_endExpand, &QPushButton::clicked, this, &HudConversation::expandRequested);
    endLayout->addWidget(m_endExpand, 0, Qt::AlignVCenter);
    m_endRow->hide();
    m_flowLayout->addWidget(m_endRow);
    // 装好但没登录：一句话 +「登录」，和收尾行同一套版式；不垫底色。
    m_loginRow = new QWidget(m_flow);
    m_loginRow->setObjectName(QStringLiteral("hudLoginRow"));
    auto *loginLayout = new QHBoxLayout(m_loginRow);
    loginLayout->setContentsMargins(12, 4, 4, 4);
    loginLayout->setSpacing(8);
    m_loginText = new QLabel(m_loginRow);
    m_loginText->setObjectName(QStringLiteral("hudLoginText"));
    m_loginText->setWordWrap(true);
    m_loginText->setFont(pixelFont(m_loginText->font(), Theme::textSize(Theme::TextRole::Caption)));
    loginLayout->addWidget(m_loginText, 1);
    m_loginButton = new QPushButton(tr("登录"), m_loginRow);
    m_loginButton->setObjectName(QStringLiteral("hudLoginButton"));
    m_loginButton->setCursor(Qt::PointingHandCursor);
    Theme::markButton(m_loginButton, Theme::ButtonKind::Ghost);
    connect(m_loginButton, &QPushButton::clicked, this, &HudConversation::loginRequested);
    loginLayout->addWidget(m_loginButton, 0, Qt::AlignVCenter);
    m_loginRow->hide();
    m_flowLayout->addWidget(m_loginRow);
    m_scroll->setWidget(m_flow);
    m_scroll->hide();
    layout->addWidget(m_scroll);

    // 和智能体页一个规矩（AgentPage::atBottom）：原本停在底部（差 8 px 以内）才跟着新内容走，往上翻过就不拽回去。
    QScrollBar *bar = m_scroll->verticalScrollBar();
    connect(bar, &QScrollBar::rangeChanged, bar, [this, bar](int, int max) {
        if (m_stickToBottom) bar->setValue(max);
    });
    connect(bar, &QScrollBar::valueChanged, this, [this, bar](int value) {
        m_stickToBottom = bar->maximum() <= 0 || value >= bar->maximum() - 8;
    });

    for (QLabel *label : {m_progressPercent, m_progressStep, m_toolLine, m_endText, m_loginText}) markSecondary(label, true);
    Theme::follow(this, [this]() { restyle(); });
    restyle();
}

void HudConversation::restyle() {
    const Theme::Tokens t = Theme::tokens();
    const auto tone = [](QLabel *label, const QColor &color) {
        QPalette pal = label->palette();
        pal.setColor(QPalette::WindowText, color);
        label->setPalette(pal);
    };
    tone(m_progressTitle, t.text);
    tone(m_progressPercent, t.secondary);
    tone(m_progressStep, t.secondary);
    tone(m_toolLine, t.secondary);
    tone(m_loginText, t.secondary);
    tone(m_endText, static_cast<EndRow *>(m_endRow)->failure ? Theme::textTone(t.dangerInk, t.danger) : t.secondary);
    for (QLabel *bubble : std::as_const(m_bubbles)) tone(bubble, t.text);
    update();
}

bool HudConversation::hasContent() const {
    return !m_messages->isHidden() || !m_toolLine->isHidden() || !m_card->isHidden() || !m_endRow->isHidden() ||
           !m_loginRow->isHidden() || !m_progress->isHidden();
}

void HudConversation::setState(HudAgentState state) {
    if (m_state == state) return;
    m_state = state;
    emit stateChanged(state);
}

void HudConversation::touched() { emit contentChanged(); }

void HudConversation::clearSegment() {
    for (QLabel *bubble : std::as_const(m_bubbles)) {
        QWidget *row = bubble->parentWidget();  // 用户那句外面套着一层靠右的行
        (row != m_messages ? row : bubble)->deleteLater();
        (row != m_messages ? row : bubble)->hide();
    }
    m_bubbles.clear();
    m_messages->hide();
    m_toolLine->hide();
    m_card->hide();
    m_endRow->hide();
    m_progress->hide();
    m_progressKind = Progress::None;
    m_modelError.clear();
}

void HudConversation::beginTurn() {
    if (hudAgentSegmentOver(m_state)) clearSegment();
    m_stopRequested = false;
    m_modelError.clear();
    m_stickToBottom = true;  // 用户刚说了一句：回到底部看回话
    m_scroll->verticalScrollBar()->setValue(m_scroll->verticalScrollBar()->maximum());
    if (m_state != HudAgentState::Confirming) setState(HudAgentState::Thinking);
}

void HudConversation::upsertMessage(const AgentView::Message &message) {
    const QString key = message.id.isEmpty() ? QStringLiteral("#%1").arg(m_bubbles.size()) : message.id;
    QLabel *label = m_bubbles.value(key);
    auto *bubble = static_cast<Bubble *>(label);
    if (bubble == nullptr) {
        bubble = new Bubble(message.user, m_messages);
        bubble->setObjectName(message.user ? QStringLiteral("hudUserLine") : QStringLiteral("hudAssistantLine"));
        if (message.user) {
            auto *row = new QWidget(m_messages);
            auto *rowLayout = new QHBoxLayout(row);
            rowLayout->setContentsMargins(0, 0, 0, 0);
            rowLayout->addStretch(1);
            bubble->setParent(row);
            rowLayout->addWidget(bubble);
            m_messagesLayout->addWidget(row);
            row->show();  // addWidget 只排了个异步 show：赶在它之前量高度会把这一行漏掉
        } else {
            m_messagesLayout->addWidget(bubble);
        }
        m_bubbles.insert(key, bubble);
        QPalette pal = bubble->palette();
        pal.setColor(QPalette::WindowText, Theme::tokens().text);
        bubble->setPalette(pal);
    }
    const QString content = message.content.trimmed();
    if (message.user) {
        bubble->plain = content;
        bubble->setText(content);
    } else {
        bubble->setText(AgentMarkdown::toHtml(message.content));
        if (!content.isEmpty()) m_toolLine->hide();  // 工具跑完、开始回话了
    }
    bubble->setVisible(!content.isEmpty());
    m_messages->setVisible(std::any_of(m_bubbles.cbegin(), m_bubbles.cend(),
                                       [](const QLabel *b) { return !b->isHidden(); }));
    if (!message.user && message.status == AgentView::MessageStatus::Error) {
        m_modelError = message.errorText.isEmpty() ? content : message.errorText;
        if (!m_streaming) {
            setFailed(m_modelError);
            return;
        }
    }
    touched();
}

void HudConversation::setToolStatus(const QString &displayName) {
    const QString name = displayName.trimmed();
    if (name.isEmpty()) {
        if (m_toolLine->isHidden()) return;
        m_toolLine->hide();
    } else {
        m_toolLine->setText(name.endsWith(QChar(0x2026)) ? name : name + QChar(0x2026));
        m_toolLine->show();
    }
    touched();
}

void HudConversation::showApproval(const QJsonObject &request) {
    m_card->setRequest(request);
    m_card->show();
    m_toolLine->hide();
    m_progressName = request.value(QStringLiteral("play")).toObject().value(QStringLiteral("instanceName")).toString();
    setState(HudAgentState::Confirming);
    touched();
}

void HudConversation::hideApproval() {
    if (m_card->isHidden()) return;
    m_card->hide();
    if (m_state == HudAgentState::Confirming) setState(m_streaming ? HudAgentState::Thinking : HudAgentState::Asking);
    touched();
}

void HudConversation::answerApproval(bool approved, bool session) {
    if (m_card->isHidden()) return;
    const bool play = m_card->isPlayMode();
    m_card->hide();
    if (session) {
        emit approvalSessionAllowed();
    } else {
        emit approvalAnswered(approved);
    }
    if (approved && play) {
        // 批准即「安装 + 启动」：进度先摆「排队中」，真进度由 setInstallProgress 接着更新。
        setInstallProgress(m_progressName, QString(), 0, true);
        return;
    }
    setState(HudAgentState::Thinking);  // 取消：模型收到 denied，接着问改哪项
    touched();
}

void HudConversation::markStopRequested() { m_stopRequested = true; }

void HudConversation::setStreaming(bool streaming) {
    m_streaming = streaming;
    if (streaming) {
        if (m_progressKind == Progress::None && m_state != HudAgentState::Confirming) setState(HudAgentState::Thinking);
        emit stateChanged(m_state);
        return;
    }
    m_toolLine->hide();
    if (m_state == HudAgentState::Thinking) {
        if (m_stopRequested) {
            setState(HudAgentState::Cancelled);
        } else if (!m_modelError.isEmpty()) {
            setFailed(m_modelError);
            return;
        } else {
            setState(HudAgentState::Asking);
        }
    }
    emit stateChanged(m_state);  // ▷ / 停止跟着换
}

void HudConversation::setInstallProgress(const QString &instanceName, const QString &step, int percent, bool waiting) {
    m_progressKind = Progress::Install;
    m_progressName = instanceName;
    m_progressTitle->setText(waiting ? tr("排队中") : tr("安装 %1").arg(instanceName));
    m_progressStep->setText(step);
    m_progressStep->setVisible(!step.isEmpty());
    m_progressPercent->setVisible(!waiting && percent >= 0);
    m_progressPercent->setText(QStringLiteral("%1%").arg(qBound(0, percent, 100)));
    if (waiting || percent < 0) {
        m_bar->setRange(0, 0);
    } else {
        m_bar->setRange(0, 100);
        m_bar->setValue(qBound(0, percent, 100));
    }
    m_progress->show();
    m_endRow->hide();
    setState(HudAgentState::Installing);
    touched();
}

void HudConversation::setLaunchProgress(const QString &instanceName, const QString &step, int percent) {
    m_progressKind = Progress::Launch;
    m_progressName = instanceName;
    m_progressTitle->setText(tr("启动 %1").arg(instanceName));
    m_progressStep->setText(step);
    m_progressStep->setVisible(!step.isEmpty());
    m_progressPercent->setVisible(percent >= 0);
    m_progressPercent->setText(QStringLiteral("%1%").arg(qBound(0, percent, 100)));
    if (percent < 0) {
        m_bar->setRange(0, 0);
    } else {
        m_bar->setRange(0, 100);
        m_bar->setValue(qBound(0, percent, 100));
    }
    m_progress->show();
    m_endRow->hide();
    setState(HudAgentState::Launching);
    touched();
}

void HudConversation::setLaunchResult(bool started, const QString &reason) {
    if (!started) {
        setFailed(reason);
        return;
    }
    m_progress->hide();
    m_progressKind = Progress::None;
    setState(HudAgentState::Done);
    touched();
}

void HudConversation::showEnd(const QString &text, bool failure) {
    static_cast<EndRow *>(m_endRow)->failure = failure;
    m_endText->setText(text);
    markSecondary(m_endText, !failure);  // 失败那行用危险色（restyle 里写调色板）
    m_endExpand->setVisible(failure);
    m_endRow->show();
    restyle();
}

void HudConversation::setFailed(const QString &reason) {
    m_progress->hide();
    m_progressKind = Progress::None;
    m_card->hide();
    m_toolLine->hide();
    showEnd(reason, true);
    setState(HudAgentState::Failed);
    touched();
}

void HudConversation::setInstallCancelled() {
    m_progress->hide();
    m_progressKind = Progress::None;
    showEnd(tr("已取消安装。"), false);
    setState(HudAgentState::Cancelled);
    touched();
}

void HudConversation::setLaunchNeedsLogin(const QString &name) {
    Q_UNUSED(name);
    m_progress->hide();
    m_progressKind = Progress::None;
    m_loginText->setText(tr("尚未登录账号"));
    m_loginRow->show();
    setState(HudAgentState::Done);
    touched();
}

void HudConversation::clearLaunchNeedsLogin() {
    if (m_loginRow->isHidden()) return;
    m_loginRow->hide();
    touched();
}

void HudConversation::showNotice(const QString &text) {
    showEnd(text, false);
    touched();
}

int HudConversation::fitHeight(int width, int maxHeight) {
    const auto flowHeight = [this](int w) {
        // 用户那句：按原文量宽，太长才折行（QLabel 自己估的宽会折得太早）。
        for (QLabel *label : std::as_const(m_bubbles)) {
            auto *bubble = static_cast<Bubble *>(label);
            if (!bubble->isUser()) continue;
            const QMargins m = bubble->contentsMargins();
            const int natural = bubble->fontMetrics().horizontalAdvance(bubble->plain) + m.left() + m.right() + 2;
            bubble->setFixedWidth(qMin(natural, w * 4 / 5));
        }
        m_flowLayout->invalidate();
        return m_flowLayout->hasHeightForWidth() ? m_flowLayout->totalHeightForWidth(w)
                                                 : m_flowLayout->totalSizeHint().height();
    };
    const bool flowContent = !m_messages->isHidden() || !m_toolLine->isHidden() || !m_card->isHidden() ||
                             !m_endRow->isHidden() || !m_loginRow->isHidden();
    int progressH = 0;
    if (!m_progress->isHidden()) {
        m_progress->layout()->activate();
        progressH = m_progress->sizeHint().height();
    }
    const int gap = progressH > 0 && flowContent ? kSpacing : 0;
    const int avail = qMax(0, maxHeight - progressH - gap);
    int flowH = flowContent ? flowHeight(width) : 0;
    const bool over = flowH > avail;
    if (over) flowH = flowHeight(width - m_scroll->verticalScrollBar()->sizeHint().width());
    // 滚动条按这里量的结果定死：交给 AsNeeded 的话，内容由矮变高时旧高度先逼出滚动条、正文变窄折行变多，
    // 放得下也收不回去。
    m_scroll->setVerticalScrollBarPolicy(over ? Qt::ScrollBarAlwaysOn : Qt::ScrollBarAlwaysOff);
    const int scrollH = qMin(flowH, avail);
    m_scroll->setVisible(flowContent);
    m_scroll->setFixedHeight(scrollH);
    const int total = progressH + gap + scrollH;
    setFixedSize(width, total);
    return total;
}
