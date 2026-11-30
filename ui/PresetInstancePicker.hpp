/**
 * @file PresetInstancePicker.hpp
 * @brief 预设编辑器里的「从实例选择」：先选实例，再带搜索挑内容。
 * @note 调用方负责在后台读取实例内容，界面只接收候选项。
 */
#pragma once
#include <QDialog>
#include <QFuture>
#include <QImage>
#include <QList>
#include <QString>
#include <QVariant>
#include <functional>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPushButton;
template <typename T> class QFutureWatcher;

class PresetInstancePicker : public QDialog {
    Q_OBJECT
public:
    struct Instance {
        QString id;
        QString name;
    };
    struct Item {
        QString name;
        QString subtitle;
        QImage icon;
        bool selectable = true;
        QVariant data;
    };
    struct LoadResult {
        QList<Item> items;
        QString problem;
        // 非负值更新已有条目，保留当前的搜索和选择。
        int firstRow = -1;
    };
    using Loader = std::function<QFuture<LoadResult>(const QString &instanceId)>;

    PresetInstancePicker(QList<Instance> instances, Loader loader, const QString &title,
                         const QString &searchPlaceholder, QWidget *parent = nullptr);
    ~PresetInstancePicker() override;
    QList<Item> selectedItems() const;

private:
    void reload();
    void applyFilter();
    void showItems(const LoadResult &result);
    void updateRow(QListWidgetItem *row, const Item &item);

    QComboBox *m_instances = nullptr;
    QLineEdit *m_search = nullptr;
    QListWidget *m_list = nullptr;
    QLabel *m_empty = nullptr;
    QPushButton *m_add = nullptr;
    QFutureWatcher<LoadResult> *m_watcher = nullptr;
    QString m_problem;
    quint64 m_generation = 0;
    bool m_loading = false;
    Loader m_loader;
};
