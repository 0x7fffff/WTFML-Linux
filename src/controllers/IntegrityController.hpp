#pragma once

#include "manage/VersionIntegrity.hpp"
#include "tasks/TaskId.hpp"
#include "tasks/TaskSnapshot.hpp"

#include <QAtomicInt>
#include <QObject>

#include <functional>

class ActivityCenterController;
class IntegrityReportPage;
class OverlayHost;
class QThread;
class VersionManager;
class QWidget;

class IntegrityController final : public QObject {
    Q_OBJECT

public:
    struct BusyFacts {
        bool targetBeingModified = false;
    };
    struct Host {
        std::function<QString(const QString &)> displayName;
        std::function<void(const QString &)> log;
        /// 体检跑完之后开报告页。**后台**完成的那一发 ⇒ 走
        /// `MainWindow::openPageWhenIdle()`：不驱逐用户正看着的那一页，等它收干净再开。
        std::function<void(std::function<void()>)> openWhenOverlayFree;
        std::function<void(const QString &)> repair;
        /// 报告页上的「询问智能体」：拿到全量正文（`MissingFilesContext::build()`）与实例 id。
        std::function<void(const QString &, const QString &)> askAgent;
    };

    IntegrityController(VersionManager *versions, ActivityCenterController *activity,
                        OverlayHost *overlay, QWidget *pageParent, Host host,
                        QObject *parent = nullptr);
    ~IntegrityController() override;

    bool scanning(const QString &versionId) const;
    /// 点击时的预检（会弹框说明原因）：过了才排进共享下载器队列（#355）。
    /// 扫描读的是共享的 libraries / assets，和下载同时跑会把写到一半的文件报成损坏，
    /// 所以它也占那条 lane，严格串行。
    bool precheck(const QString &versionId, const BusyFacts &busy);
    /// 任务中心那一行的标题与步骤（入队时用）。
    QString taskTitle(const QString &versionId) const;
    static QList<Tasks::TaskStep> taskSteps();
    /// 排到它时开始扫（号由队列发好）。不弹框：清单读不出就记失败。
    void start(const QString &versionId, Tasks::TaskId task);
    void openReport(const QString &versionId);
    void shutdown();
    void progress(int checked, int total, int groupIndex);
    void finished(const VersionIntegrity::Report &report);
    void reportAction(int action);
    void copyReport();

    /// 最近这一趟体检给 @p versionId 点名的那些文件（要修的，绝对路径）。**没体检过、
    /// 或者最近一趟体检的不是它 ⇒ 空表**。
    ///
    /// 唯一读者是补全（MainWindow::repairInstanceFiles → VersionManager::repairVersionFiles）：
    /// 体检说谁坏了，这一批就把它当"要下"，两边不再互相打脸（见 setFlaggedPaths 那段）。
    /// 别的实例体检出来的清单**不会**串到这里来 —— 补全一个实例时它是干净的。
    QStringList flaggedPaths(const QString &versionId) const;

    /// 最近这一趟体检给 @p versionId 的**完整结论**（不是别的实例的那一份）。
    /// 「询问智能体」要转发全部缺失文件信息，报告页与补全失败那条提示都读它。
    bool reportFor(const QString &versionId, VersionIntegrity::Report *report) const;

private:
    QString displayName(const QString &id) const;
    void log(const QString &message) const;

    VersionManager *m_versions = nullptr;
    ActivityCenterController *m_activity = nullptr;
    OverlayHost *m_overlay = nullptr;
    QWidget *m_pageParent = nullptr;
    Host m_host;
    Tasks::TaskId m_taskId = Tasks::invalidTaskId();
    QString m_scanVersionId;
    QThread *m_thread = nullptr;
    QAtomicInt m_abort{0};
    VersionIntegrity::Report m_report;
    QString m_reportVersionId;
    IntegrityReportPage *m_page = nullptr;
};
