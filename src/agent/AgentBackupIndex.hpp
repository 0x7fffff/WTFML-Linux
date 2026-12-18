/**
 * @file AgentBackupIndex.hpp
 * @brief 文件维护备份的元数据/内容：独立于会话生命周期，保留 owner/source/sourceSessionId。
 *
 * Stage 1B 只做 `fs.write` 的写前备份：内容 DPAPI 加密，元数据明文（不含内容/密钥）。
 * 删除会话**不删除**这些备份；创建备份属于写操作，必须随写审批一起确认。
 *
 * #129 起新备份写进启动器备份目录（`BackupFiles::Kind::Files`，见下方 `AgentBackups`），
 * 这一库**冻结**：只读（列出、读回），不再写入，也不删除。
 */

#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

#include "manage/BackupFiles.hpp"

struct AgentBackupEntry {
    QString backupId;
    QString owner = QStringLiteral("agent");
    QString source = QStringLiteral("agent-session");
    QString storage = QStringLiteral("agent-maintenance");
    QString sourceSessionId;
    QString instanceId;
    QString reason;
    QStringList originalPaths;
    QString sha256;
    QString restoreHint;
    qint64 size = 0;
    QDateTime createdAt;

    QJsonObject toJson() const;
    static AgentBackupEntry fromJson(const QJsonObject &object);
};

class AgentBackupIndex {
public:
    explicit AgentBackupIndex(const QString &root = QString());

    void setRoot(const QString &root);
    QString root() const { return m_root; }
    QString dirFor(const QString &backupId) const;

    bool createFromBytes(const QString &sourceSessionId, const QString &instanceId,
                         const QString &relativePath, const QByteArray &original,
                         const QString &reason, QString *backupId, QString *problem = nullptr);
    /// 一份备份收多个文件（Stage 2 的 `backup.create` 一次备 config/mods/options）。
    /// 内容仍是**一个** DPAPI 密文：容器是一段 JSON（路径 + base64），因此单文件备份
    /// 与多文件备份在盘上是同一种形状，`readFiles()` 两种都读得回来。
    bool createFromFiles(const QString &sourceSessionId, const QString &instanceId,
                         const QList<QPair<QString, QByteArray>> &files, const QString &reason,
                         QString *backupId, QString *problem = nullptr);
    /// 一条桶里的原始文件被改回旧版本前，先把它当前内容备份一份（恢复前的快照）。
    bool list(QList<AgentBackupEntry> *entries, QString *problem = nullptr);
    bool readOriginal(const QString &backupId, QByteArray *bytes, QString *problem = nullptr);
    /// 读回一份备份里的全部文件（单文件备份也走这里）。
    bool readFiles(const QString &backupId, QList<QPair<QString, QByteArray>> *files,
                   QString *problem = nullptr);

    /// 只清 Agent 自有备份；launcher/user/shared 不应出现在这里（这里也不会误删它们）。
    bool removeOwnedBackup(const QString &backupId, QString *problem = nullptr);

private:
    bool writeMeta(const AgentBackupEntry &entry, QString *problem);

    QString m_root;
};

class AgentRepairTransactionStore;

/// 智能体备份的统一视图：新格式是当前游戏目录 `versions/.wtfml/cache/backups/files` 下的 Files 备份，
/// 旧格式是上面冻结的维护备份库（只认 owner=agent 的条目）。
namespace AgentBackups {

inline constexpr QLatin1StringView kTriggerCreate{"backup.create"};
inline constexpr QLatin1StringView kTriggerWrite{"fs.write"};
inline constexpr QLatin1StringView kTriggerBeforeRestore{"before-restore"};
/// 智能体把修复提交到原实例之前做的那一份（见 AgentRepairRunner::finish）。
inline constexpr QLatin1StringView kTriggerRepair{"repair.commit"};
/// 智能体往实例里装模组/资源包/光影之后写的那一份（撤销安装靠它）。
inline constexpr QLatin1StringView kTriggerResourceInstall{"resources.install"};

struct Item {
    QString backupId;
    QString instanceId;
    QString sessionId;
    QString sessionTitle;
    QString trigger;      ///< kTriggerCreate / kTriggerWrite / kTriggerBeforeRestore / kTriggerRepair
    QString scope;        ///< backup.create 的范围（config+mods 这种），其余为空
    QStringList paths;    ///< 相对实例目录（备份里放着原文件的那几个）
    /// 安装或修复新增的文件（还原时删掉）；只有 kTriggerRepair / fs.write / resources.install
    /// 建新文件时非空。
    QStringList added;
    /// `added` 里每个文件**新增时**的 sha1（相对路径 → 小写十六进制）。还原只删内容没变的，
    /// 玩家后来改过的留着；旧备份这一格为空，照 C2-3 的行为全删。
    QHash<QString, QString> addedHashes;
    /// 资源显示名（`resources.install` 写的备份用），其余为空。
    QString title;
    /// 修复改过的启动设置 `[{key, old, new}]`；只有 kTriggerRepair 非空。
    QJsonArray settings;
    QString transactionId; ///< 来自哪个修复事务（kTriggerRepair）
    qint64 bytes = 0;
    QDateTime createdAt;
    QString path;         ///< 新格式 = 备份目录；旧格式 = 空

    bool legacy() const { return path.isEmpty(); }
};

/// 一组备份整组还原时算哪些文件放回、哪些删掉：
/// 每个路径按小写比只看最早提到它的那份（`added` 优先）。
struct RestorePlan {
    struct File {
        QString path;
        int item = -1;  ///< 从哪一份取内容（group 下标，0 = 最新）
    };
    QList<File> files;        ///< 要放回的（照旧取最早那份的内容）
    QStringList removePaths;  ///< 要删掉的新增文件
    /// 没被更新的备份改写过的才带 D2-1 记的 sha1。
    QHash<QString, QString> removeHashes;
    /// 最早加入时就没有摘要的路径（旧备份）。还原时保留并报告，不能当作内容没变。
    QSet<QString> removeUnverified;
};
RestorePlan restorePlan(const QList<Item> &group);
/// 只有原事务登记的备份可以沿用这次修复的预算。
qint64 safetyBudget(const Item &item, const AgentRepairTransactionStore &store);
/// 新旧两库里 @p instanceId 的备份（为空 = 全部），从新到旧。@p legacy 为空则不读旧库。
QList<Item> list(const QString &instanceId, AgentBackupIndex *legacy);
/// 读回一份备份的全部文件（新格式逐个核对 sha1，旧格式解密）。
bool readFiles(const Item &item, AgentBackupIndex *legacy,
               QList<BackupFiles::FilePayload> *files, QString *problem = nullptr);
/// 写一份新格式备份，成功后按实例执行保留策略（这一会话的备份不清）。
bool write(const QString &trigger, const QString &instanceId, const QString &sessionId,
           const QString &sessionTitle, const QString &scope,
           const QList<BackupFiles::FilePayload> &files, QString *backupId,
           QString *backupDir = nullptr, QString *problem = nullptr,
           const QStringList &added = {}, const QJsonArray &settings = {},
           const QString &transactionId = QString(),
           const QHash<QString, QString> &addedHashes = {}, const QString &title = QString());

/// 资源安装装完写的那一份撤销备份：`files` 空、`added` + `addedHashes` 非空，带资源显示名。
/// 注意：`added` 与 `addedHashes` 的键是相对实例目录的路径。
bool writeResourceInstall(const QString &instanceId, const QString &sessionId,
                          const QString &sessionTitle, const QString &title,
                          const QStringList &added,
                          const QHash<QString, QString> &addedHashes, QString *backupId,
                          QString *problem = nullptr);

/// 还原一份修复备份里的启动设置：当前值等于修复写入的 `new` 才改回 `old`；
/// 玩家后来自己改过的（现值 != new）记进 @p skipped，不覆盖。
/// 备份页与 `backup.restore` 共用这一个入口（`apply` 指向同一处设置写回）。
/// @return 第一条写回失败的原因（空 = 全部成功）。
QString restoreManifestSettings(const QJsonArray &settings,
                                const std::function<QJsonValue(const QString &)> &read,
                                const std::function<bool(const QString &, const QJsonValue &,
                                                         QString *)> &apply,
                                QStringList *skipped);
/// 智能体工具结果里的标签（「写入文件前的备份」这类）。
QString label(const Item &item);

}  // namespace AgentBackups
