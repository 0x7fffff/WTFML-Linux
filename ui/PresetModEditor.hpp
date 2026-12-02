#pragma once
#include <QDialog>
#include <QHash>
#include <QIcon>
#include <QList>
#include <QSet>
#include <functional>
class QTableWidget;
class QLabel;
class QCheckBox;
class QShowEvent;
class QTimer;

class PresetModEditor : public QDialog {
    Q_OBJECT
public:
    struct Entry {
        QString platform, projectId, name, gameVersion, loader;
        bool required = true;
    };
    using ProjectKey = QPair<QString, QString>;
    using InstalledProvider = std::function<bool(QList<Entry> &out)>;
    explicit PresetModEditor(const QList<Entry> &entries, QWidget *parent = nullptr,
                             InstalledProvider installedProvider = {},
                             std::function<QString(const Entry &)> iconProvider = {});
    QList<Entry> entries() const;
    void reject() override;
    void setProjectTitleReader(std::function<QString(const ProjectKey &)> reader);
    void setProjectTitle(const ProjectKey &key, const QString &title);
    void setProjectIcon(const ProjectKey &key, const QIcon &icon);

signals:
    void projectLookupRequested(const QList<ProjectKey> &projects);

protected:
    void showEvent(QShowEvent *event) override;

private:
    void append(const Entry &entry);
    ProjectKey projectAt(int row) const;
    void refreshProjects();
    /// 这一行是不是「两个平台都没认出来」：平台那格还停在「未知来源（请选择）」。
    bool unrecognizedRow(int row) const;
    /// 照「只看没认出来的」那一格把行藏起来（数据一行都不动）。
    void applyUnknownFilter();
    QTableWidget *m_table;
    QLabel *m_problem;
    QCheckBox *m_onlyUnknown = nullptr;
    InstalledProvider m_installedProvider;
    std::function<QString(const Entry &)> m_iconProvider;
    QTimer *m_projectRefresh;
    std::function<QString(const ProjectKey &)> m_projectTitleReader;
    QSet<ProjectKey> m_requestedProjects;
    QHash<ProjectKey, QString> m_projectTitles;
    QHash<ProjectKey, QIcon> m_projectIcons;
};
