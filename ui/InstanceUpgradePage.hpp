/**
 * @file InstanceUpgradePage.hpp
 * @brief 迁移式升级页（规范 U1）：来源 / 目标双栏、九类选择、底部摘要与确认。
 *
 * 【这一版只做"画状态 + 转发动作"】
 *
 * 判断全在 `operations/UpgradePageState`（目标/名字/报告有效期/能否确认）和
 * `operations/UpgradeSelection`（九类、默认值、合计）里，页面不另写一份判据：
 * `setState()` 把状态画上去，用户动作原样发信号出去，由调用方改状态再送回来。
 *
 * 这样页面可以在没有 `MainWindow` / 没有真下载的情况下单独建出来、单独验（`ui_check`
 * 的 UG 段），也避免"控件里藏一套规则、控制器里又有一套"。
 */
#pragma once

#include <QHash>
#include <QList>
#include <QStringList>
#include <QWidget>
#include <functional>

#include "operations/UpgradePageState.hpp"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;

class InstanceUpgradePage final : public QWidget {
    Q_OBJECT

public:
    explicit InstanceUpgradePage(QWidget *parent = nullptr);

    /// 选项来源由调用方给（页面不自己去查版本列表）。只填下拉框，不改状态。
    void setVersionOptions(const QStringList &gameVersions, const QString &placeholder = {});
    bool showsSnapshots() const;
    void setLoaderOptions(const QList<QPair<QString, QString>> &loaders, // (key, 展示名)
                          const QStringList &loaderVersions);

    /// 加载器版本列表取回来之后只更新目标加载器版本框；纯原版时隐藏。
    /// 不发信号，选中项由调用方随后 `setState()` 同步。
    void setLoaderVersions(const QList<QPair<QString, QString>> &versions,
                           const QString &selected = {}, const QString &placeholder = {});
    void showLoaderVersionLoading();
    void showLoaderVersionError(const QString &problem, std::function<void()> retry);

    /// 把状态画上去。不会发信号（避免"画状态"被当成用户动作）。
    void setState(const UpgradePageState::State &state);
    const UpgradePageState::State &state() const { return m_state; }

    /// 底部摘要那一行用：合计文件数与字节数（扫描完才有）。
    void setAmounts(int files, qint64 bytes);

    /// 各类的文件数和字节数用于合计；存档条目单独显示世界数。
    void setCategoryAmounts(const QHash<QString, QPair<int, qint64>> &amounts, int worldCount);

    /// 每一类里有多少"链接"（升级复制不跟随链接；有就在那一行明说）。
    void setCategoryLinks(const QHash<QString, int> &links);

    /// 过渡期开关：九类选择 / 更新记录入口在执行侧（U5/U6）落地之前先不露出来，
    /// 免得"勾了却不生效"。默认显示。
    void setSelectionVisible(bool visible);

    /// 检查还没结束时，报告/确认先不能点（避免看到半份结果或提前开跑）。
    void setCheckPending(bool pending);
    void setHistoryVisible(bool visible);

    /// 目标栏「Fabric API」那一格（#167，目标是 Fabric、来源实例里没有时才露）。@p labels 是版本
    /// （新的在前，如「0.119.3」「0.120.0-beta.1 测试版」），每项前面由页面补上「Fabric API 」，末尾自动补
    /// 「不安装 Fabric API」：这一格没有标签，收着时也得自己说清是什么（别被当成又一个加载器版本）。
    /// @p currentIndex 是 labels 里的下标，`labels.size()` 表示「不安装」。labels 为空时下拉框不可点，只显示 @p status（正在获取… / 列表获取失败 / 无可用版本）。
    /// 选择本身记在评估层（和检查表那一行是同一份），这里只画。不发信号。
    void setFabricApiChoices(bool visible, const QStringList &labels, int currentIndex, const QString &status);

    // --- 给验证工程按名字找控件用（生产代码不靠这些字符串） ---
    static QString sourceNameLabelName();
    static QString sourceFactsLabelName();
    static QString targetVersionName();
    static QString targetLoaderName();
    static QString targetLoaderVersionName();
    static QString fabricApiComboName();
    /// 「Fabric API」那一格最后一项的文字（安装页、服务端页那两行有标签，仍写「不安装」）。
    static QString fabricApiDeclinedItemText();
    static QString instanceNameEditName();
    static QString categoryCheckName(const QString &categoryKey);
    static QString categoryNoteName(const QString &categoryKey);
    static QString summaryLabelName();
    static QString blockerLabelName();
    static QString reportButtonName();
    static QString historyButtonName();
    static QString previewButtonName();

signals:
    void snapshotVisibilityChanged();
    void targetVersionChanged(const QString &gameVersion);
    void targetLoaderChanged(const QString &loaderKey, const QString &loaderVersion);
    void instanceNameEdited(const QString &name);
    void categoryToggled(const QString &categoryKey, bool on);
    void reportRequested();
    void historyRequested();
    void previewRequested();
    /// 用户在「Fabric API」那一格选了一项：版本下标；-1 = 不安装。
    void fabricApiChosen(int index);

private:
    void rebuildSummary();

    UpgradePageState::State m_state;
    int m_amountFiles = 0;
    qint64 m_amountBytes = 0;

    QLabel *m_sourceName = nullptr;
    QLabel *m_sourceFacts = nullptr;
    QComboBox *m_targetVersion = nullptr;
    QCheckBox *m_showSnapshots = nullptr;
    QComboBox *m_targetLoader = nullptr;
    QWidget *m_loaderVersionRow = nullptr;
    QComboBox *m_targetLoaderVersion = nullptr;
    QComboBox *m_fabricApi = nullptr;
    QStringList m_fabricApiLabels;  // 上一次摆的那一份：同一份就不重摆（重摆会收起展开着的列表）
    QString m_fabricApiStatus;
    QLineEdit *m_instanceName = nullptr;
    QLabel *m_summary = nullptr;
    QLabel *m_blocker = nullptr;
    QPushButton *m_report = nullptr;
    QPushButton *m_history = nullptr;
    bool m_checkPending = false;
    QPushButton *m_preview = nullptr;
    QList<QPushButton *> m_checks;
    QHash<QString, QPair<int, qint64>> m_categoryAmounts;
    QHash<QString, int> m_categoryLinks;
};






