#pragma once

#include <QList>
#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>

/**
 * Runs Java discovery and runtime installation away from the GUI thread.
 *
 * The controller deliberately owns the operation state instead of MainWindow:
 * the window only presents results, while this class serialises downloads and
 * honours a request to stop a batch after the current file has finished.
 */
class JavaRuntimeController final : public QObject {
    Q_OBJECT

public:
    explicit JavaRuntimeController(QObject *parent = nullptr);

    bool isBusy() const { return m_busy; }

    struct Inventory {
        QMap<int, QStringList> paths;
        QMap<QString, QString> details;
        QStringList added;
    };
    void detectInstalled(const QString &pinned, bool refresh = false);
    void downloadRuntime(int major, const QString &source = QString());
    void downloadMissing(const QList<int> &majors, const QString &source = QString());
    void cancelAfterCurrent();

signals:
    void busyChanged(bool busy);
    void statusChanged(const QString &message);
    void detectionFinished(const Inventory &inventory);
    void runtimeFinished(int major, bool ok, const QString &javaPath, bool partOfBatch);
    void downloadSequenceFinished(bool batch, int okCount, int failCount, bool cancelled);

private:
    void setBusy(bool busy);
    void startNextDownload();

    bool m_busy = false;
    bool m_batch = false;
    bool m_cancelRequested = false;
    QList<int> m_pendingMajors;
    QString m_downloadSource;
    int m_okCount = 0;
    int m_failCount = 0;
};
