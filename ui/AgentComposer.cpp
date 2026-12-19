/**
 * @file AgentComposer.cpp
 * @brief 输入框的键盘边界与附件采集入口（见 .hpp）。
 */

#include "AgentComposer.hpp"

#include "Theme.hpp"

#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include <QFontMetrics>
#include <QImage>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMimeData>
#include <QPainter>
#include <QPen>
#include <QUrl>

namespace {

constexpr int kPasteAttachmentChars = 2000;

}  // namespace

AgentComposer::AgentComposer(QWidget *parent) : QPlainTextEdit(parent) {
    setObjectName(QStringLiteral("agentComposer"));
    setTabChangesFocus(true);
    setPlaceholderText(tr("描述遇到的问题…"));
    setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setAcceptDrops(true);
}

int AgentComposer::minLines() { return 1; }
int AgentComposer::maxLines() { return 8; }
int AgentComposer::pasteAttachmentChars() { return kPasteAttachmentChars; }

QStringList AgentComposer::localFilePaths(const QMimeData *source) {
    if (source == nullptr || !source->hasUrls()) return {};
    QStringList paths;
    for (const QUrl &url : source->urls()) {
        if (!url.isLocalFile()) return {};
        const QString path = url.toLocalFile();
        if (path.isEmpty()) return {};
        paths.append(path);
    }
    return paths;
}

void AgentComposer::keyPressEvent(QKeyEvent *event) {
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        const bool shift = event->modifiers() & Qt::ShiftModifier;
        if (!shift && !m_composing && !(event->modifiers() & Qt::ControlModifier)) {
            emit sendRequested();
            event->accept();
            return;
        }
    }
    QPlainTextEdit::keyPressEvent(event);
}

void AgentComposer::inputMethodEvent(QInputMethodEvent *event) {
    m_composing = !event->commitString().size() && !event->preeditString().isEmpty();
    QPlainTextEdit::inputMethodEvent(event);
}

void AgentComposer::insertFromMimeData(const QMimeData *source) {
    if (source == nullptr) return;
    // 判定顺序别抢掉正常粘贴：图片 → 本地文件 → 过长文本 → 其余照旧插进输入框。
    if (source->hasImage()) {
        const QImage image = source->imageData().value<QImage>();
        if (!image.isNull()) {
            AgentView::PendingAttachment attachment;
            attachment.name = tr("粘贴的图片");
            attachment.image = image;
            emit attachmentsProvided({attachment});
            return;
        }
    }
    const QStringList paths = localFilePaths(source);
    if (!paths.isEmpty()) {
        emit filesProvided(paths);
        return;
    }
    if (source->hasText()) {
        const QString text = source->text();
        if (text.size() >= kPasteAttachmentChars) {
            AgentView::PendingAttachment attachment;
            attachment.name = QStringLiteral("pasted-text-%1.txt").arg(++m_pastedTextCount);
            attachment.text = text;
            emit attachmentsProvided({attachment});
            return;
        }
    }
    QPlainTextEdit::insertFromMimeData(source);
}

void AgentComposer::dragEnterEvent(QDragEnterEvent *event) {
    if (event == nullptr) return;
    const QMimeData *source = event->mimeData();
    const bool accepted = (source != nullptr && source->hasImage()) || !localFilePaths(source).isEmpty();
    if (accepted) {
        event->acceptProposedAction();
        m_dragActive = true;
        viewport()->update();
        return;
    }
    QPlainTextEdit::dragEnterEvent(event);
}

void AgentComposer::dragLeaveEvent(QDragLeaveEvent *event) {
    m_dragActive = false;
    viewport()->update();
    QPlainTextEdit::dragLeaveEvent(event);
}

void AgentComposer::dropEvent(QDropEvent *event) {
    m_dragActive = false;
    viewport()->update();
    if (event == nullptr) return;
    // 只拦本地文件那一种；文本拖放交给基类（它会走 `insertFromMimeData`）。
    const QStringList paths = localFilePaths(event->mimeData());
    if (!paths.isEmpty()) {
        event->acceptProposedAction();
        emit filesProvided(paths);
        return;
    }
    QPlainTextEdit::dropEvent(event);
}

void AgentComposer::paintEvent(QPaintEvent *event) {
    QPlainTextEdit::paintEvent(event);
    if (!m_dragActive) return;
    QPainter painter(viewport());
    QPen pen(Theme::tokens().primary);
    pen.setWidth(1);
    pen.setStyle(Qt::DashLine);
    painter.setPen(pen);
    const QRect area = viewport()->rect();
    const int y = area.bottom() - 1;
    painter.drawLine(area.left(), y, area.right(), y);
}
