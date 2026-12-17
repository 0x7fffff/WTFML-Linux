#include "controllers/ServerConsoleController.hpp"
#include "TextMarks.hpp"
#include "util/SecretRedactor.hpp"
#include "util/AppPaths.hpp"

#include "InlineMessage.hpp"
#include "MainWindowUI.hpp"
#include "ServerConsolePage.hpp"
#include "controllers/ServerWorkspaceController.hpp"
#include "server/ServerProcess.hpp"
#include "server/ServerRegistry.hpp"
#include "server/ServerRun.hpp"

#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>

#include <utility>

ServerConsoleController::ServerConsoleController(ServerWorkspaceController *workspace,
                                                 MainWindowUI *ui, QWidget *pageParent, Host host,
                                                 QObject *parent)
    : QObject(parent), m_workspace(workspace), m_ui(ui), m_pageParent(pageParent),
      m_host(std::move(host)) {}

void ServerConsoleController::open(const QString &serverId) {
    if (serverId.isEmpty()) return;
    const auto *process = m_workspace->process(serverId);
    if (process && !process->workingDirectory().isEmpty() && QDir(process->workingDirectory()) != QDir(AppPaths::serverDir(serverId))) {
        InlineMessage::information(m_ui->overlay(), ServerConsolePage::consoleTitle(),
                                   tr("控制台属于另一处游戏目录。请切回该目录后打开。"));
        return;
    }
    if (process && process->isRunning() && process->usesNativeConsole()) {
        InlineMessage::information(m_ui->overlay(), ServerConsolePage::consoleTitle(),
                                   tr("此服务端正在使用原生命令行窗口。请在那里查看输出和输入命令。"));
        return;
    }
    auto *page = m_windows.value(serverId).data();
    if (page == nullptr) {
        page = new ServerConsolePage(m_pageParent);
        page->setAttribute(Qt::WA_DeleteOnClose);
        page->setMaxLines(ServerRun::ServerProcess::maxLogLines());
        const auto entry = ServerRegistry::describe(serverId);
        page->setServerName(entry.name.isEmpty() ? serverId : entry.name);
        if (process) page->setLog(process->logLines());
        m_windows.insert(serverId, page);
        connect(page, &QDialog::finished, this, [this, serverId, page] {
            if (m_windows.value(serverId).data() == page) m_windows.remove(serverId);
        });
        connect(page, &ServerConsolePage::commandSubmitted, this,
                [this, serverId](const QString &commands) {
                    auto *current = m_workspace->process(serverId);
                    if ((!current || !current->sendCommand(commands)) && m_host.log) {
                        m_host.log(tr("该命令未发送到服务端（服务端已停止运行）。"));
                    }
                });
        connect(page, &ServerConsolePage::stopRequested, this, [this, serverId] {
            if (m_host.stop) m_host.stop(serverId);
        });
        connect(page, &ServerConsolePage::forceKillRequested, this, [this, serverId] {
            if (m_host.forceKill) m_host.forceKill(serverId);
        });
        connect(page, &ServerConsolePage::exportLogRequested, this,
                [this, page, serverId] { exportLog(page, serverId); });
    }
    refresh();
    if (page->isMinimized()) page->showNormal();
    else page->show();
    page->raise();
    page->activateWindow();
}

void ServerConsoleController::refresh() {
    // 窗口关闭会更新登记表，所以遍历快照。
    const auto windows = m_windows;
    for (auto it = windows.cbegin(); it != windows.cend(); ++it) {
        auto *page = it.value().data();
        if (!page) continue;
        const auto *process = m_workspace->process(it.key());
        const bool running = process && process->isRunning();
        const auto status = process ? process->status() : ServerModel::Status::Stopped;
        if (process && process->usesNativeConsole() && (running || status == ServerModel::Status::Starting)) {
            page->close();
            continue;
        }
        const bool stopping = status == ServerModel::Status::Stopping;
        page->setStatusText(ServerModel::statusName(status));
        page->setStopAvailable(running && !stopping);
        page->setForceKillAvailable(process && process->forceKillAllowed());
        page->setCommandAvailable(running && !stopping);
    }
}

void ServerConsoleController::clearLog(const QString &serverId) {
    if (auto page = m_windows.value(serverId)) page->setLog({});
}

void ServerConsoleController::appendLine(const QString &serverId, const QString &line) {
    if (auto page = m_windows.value(serverId)) page->appendLine(line);
}

void ServerConsoleController::announceForceKill(const QString &serverId, int seconds) {
    if (auto page = m_windows.value(serverId)) {
        page->appendLine(QStringLiteral("[wtfml] ") + ServerRun::forceKillNote(seconds));
        refresh();
    }
}

void ServerConsoleController::forget(const QString &serverId) {
    if (auto page = m_windows.take(serverId)) page->close();
}

void ServerConsoleController::closeAll() {
    const auto ids = m_windows.keys();
    for (const auto &id : ids) forget(id);
}

void ServerConsoleController::exportLog(ServerConsolePage *page, const QString &serverId) {
    page->setExportFeedback({});
    const QString text = SecretRedactor::redact(page->allLogText());
    if (text.isEmpty()) {
        page->setExportFeedback(tr("控制台尚无输出。"));
        return;
    }
    const ServerRegistry::Entry entry = ServerRegistry::describe(serverId);
    // 文件名里不许出现路径分隔符和 Windows 的那几个非法字符 —— 服务端名是用户自己起的。
    QString safeName = entry.name.isEmpty() ? serverId : entry.name;
    safeName.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|]")),
                     QStringLiteral("_"));
    const QString desktop = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    const QString suggested =
        QDir(desktop.isEmpty() ? QDir::homePath() : desktop)
            .filePath(QStringLiteral("server-%1-%2.log")
                          .arg(safeName, QDateTime::currentDateTime().toString(
                                             QStringLiteral("yyyyMMdd-HHmmss"))));
    const QPointer<ServerConsolePage> stillOpen(page);
    const QString path = QFileDialog::getSaveFileName(
        page, tr("导出服务端日志"), suggested,
        tr("文本文件 (*.txt *.log);;所有文件 (*)"));
    if (path.isEmpty()) {
        return;
    }
    const auto bytes = text.toUtf8();
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) ||
        file.write(bytes) != bytes.size() || !file.commit()) {
        const QString error = file.errorString();
        if (m_host.log) {
            m_host.log(tr("导出服务端日志失败：%1").arg(error));
        }
        if (stillOpen) {
            stillOpen->setExportFeedback(tr("无法写入文件（%1）：\n%2")
                                             .arg(QDir::toNativeSeparators(path), error));
        }
        return;
    }
    if (m_host.log) {
        m_host.log(TextMarks::done(tr("服务端日志已导出：%1").arg(QDir::toNativeSeparators(path))));
    }
}
