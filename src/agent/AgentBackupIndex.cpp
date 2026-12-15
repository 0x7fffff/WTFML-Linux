/**
 * @file AgentBackupIndex.cpp
 * @brief 维护备份落盘（见 .hpp）。
 */

#include "AgentBackupIndex.hpp"

#include "AgentPaths.hpp"
#include "AgentRepairTransaction.hpp"
#include "util/SecretProtector.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSet>
#include <QUuid>

#include <algorithm>

namespace {
const QByteArray &backupMagic() {
    static const QByteArray magic("WTFML-AGENT-BACKUP-1\n");
    return magic;
}
}  // namespace

QJsonObject AgentBackupEntry::toJson() const {
    QJsonArray paths;
    for (const QString &path : originalPaths) paths.append(path);
    return QJsonObject{{QStringLiteral("schema"), 1},
                       {QStringLiteral("backupId"), backupId},
                       {QStringLiteral("owner"), owner},
                       {QStringLiteral("source"), source},
                       {QStringLiteral("storage"), storage},
                       {QStringLiteral("sourceSessionId"), sourceSessionId},
                       {QStringLiteral("instanceId"), instanceId},
                       {QStringLiteral("reason"), reason},
                       {QStringLiteral("originalPaths"), paths},
                       {QStringLiteral("sha256"), sha256},
                       {QStringLiteral("restoreHint"), restoreHint},
                       {QStringLiteral("size"), size},
                       {QStringLiteral("createdAt"),
                        createdAt.isValid() ? createdAt.toUTC().toString(Qt::ISODateWithMs)
                                            : QString()}};
}

AgentBackupEntry AgentBackupEntry::fromJson(const QJsonObject &object) {
    AgentBackupEntry entry;
    entry.backupId = object.value(QStringLiteral("backupId")).toString();
    entry.owner = object.value(QStringLiteral("owner")).toString(QStringLiteral("agent"));
    entry.source = object.value(QStringLiteral("source")).toString(QStringLiteral("agent-session"));
    entry.storage = object.value(QStringLiteral("storage")).toString(QStringLiteral("agent-maintenance"));
    entry.sourceSessionId = object.value(QStringLiteral("sourceSessionId")).toString();
    entry.instanceId = object.value(QStringLiteral("instanceId")).toString();
    entry.reason = object.value(QStringLiteral("reason")).toString();
    for (const QJsonValue &value : object.value(QStringLiteral("originalPaths")).toArray()) {
        entry.originalPaths.append(value.toString());
    }
    entry.sha256 = object.value(QStringLiteral("sha256")).toString();
    entry.restoreHint = object.value(QStringLiteral("restoreHint")).toString();
    entry.size = object.value(QStringLiteral("size")).toInteger(0);
    entry.createdAt = QDateTime::fromString(
        object.value(QStringLiteral("createdAt")).toString(), Qt::ISODateWithMs);
    return entry;
}

AgentBackupIndex::AgentBackupIndex(const QString &root)
    : m_root(root.isEmpty() ? AgentPaths::maintenanceBackupDir() : QDir::cleanPath(root)) {}

void AgentBackupIndex::setRoot(const QString &root) {
    m_root = root.isEmpty() ? AgentPaths::maintenanceBackupDir() : QDir::cleanPath(root);
}

QString AgentBackupIndex::dirFor(const QString &backupId) const {
    return m_root + QStringLiteral("/") + backupId;
}

bool AgentBackupIndex::createFromBytes(const QString &sourceSessionId, const QString &instanceId,
                                       const QString &relativePath, const QByteArray &original,
                                       const QString &reason, QString *backupId,
                                       QString *problem) {
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString dir = dirFor(id);
    if (!QDir().mkpath(dir)) {
        if (problem != nullptr) *problem = QCoreApplication::translate("AgentBackupIndex", "无法创建维护备份目录。");
        return false;
    }
    const QByteArray encrypted = SecretProtector::protect(original, backupMagic());
    if (encrypted.isEmpty()) {
        if (problem != nullptr) *problem = QCoreApplication::translate("AgentBackupIndex", "备份加密失败，未保存。");
        return false;
    }
    {
        QSaveFile file(dir + QStringLiteral("/original.enc"));
        if (!file.open(QIODevice::WriteOnly) || file.write(encrypted) != encrypted.size() ||
            !file.commit()) {
            if (problem != nullptr) *problem = QCoreApplication::translate("AgentBackupIndex", "备份内容写入失败。");
            return false;
        }
    }
    AgentBackupEntry entry;
    entry.backupId = id;
    entry.sourceSessionId = sourceSessionId;
    entry.instanceId = instanceId;
    entry.reason = reason;
    entry.originalPaths = {relativePath};
    entry.sha256 = QString::fromLatin1(
        QCryptographicHash::hash(original, QCryptographicHash::Sha256).toHex());
    entry.restoreHint = QStringLiteral("Restorable by the current Windows user on this device via the agent backup metadata.");  // i18n-ignore: stored metadata, never shown
    entry.size = original.size();
    entry.createdAt = QDateTime::currentDateTimeUtc();
    if (!writeMeta(entry, problem)) {
        QDir(dir).removeRecursively();
        return false;
    }
    if (backupId != nullptr) *backupId = id;
    return true;
}

bool AgentBackupIndex::createFromFiles(const QString &sourceSessionId, const QString &instanceId,
                                      const QList<QPair<QString, QByteArray>> &files,
                                      const QString &reason, QString *backupId, QString *problem) {
    if (files.isEmpty()) {
        if (problem != nullptr) *problem = QCoreApplication::translate("AgentBackupIndex", "没有可备份的文件。");
        return false;
    }
    QJsonArray array;
    QStringList paths;
    for (const auto &file : files) {
        // base64：配置与 mods 里都有二进制（servers.dat、jar 里的字节），不能按文本拼。
        array.append(QJsonObject{{QStringLiteral("path"), file.first},
                                 {QStringLiteral("data"),
                                  QString::fromLatin1(file.second.toBase64())}});
        paths.append(file.first);
    }
    const QByteArray payload = QJsonDocument(
        QJsonObject{{QStringLiteral("format"), QStringLiteral("agent-maintenance-files")},
                    {QStringLiteral("files"), array}}).toJson(QJsonDocument::Compact);
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString dir = dirFor(id);
    if (!QDir().mkpath(dir)) {
        if (problem != nullptr) *problem = QCoreApplication::translate("AgentBackupIndex", "无法创建维护备份目录。");
        return false;
    }
    const QByteArray encrypted = SecretProtector::protect(payload, backupMagic());
    if (encrypted.isEmpty()) {
        QDir(dir).removeRecursively();
        if (problem != nullptr) *problem = QCoreApplication::translate("AgentBackupIndex", "备份加密失败，未保存。");
        return false;
    }
    {
        QSaveFile file(dir + QStringLiteral("/original.enc"));
        if (!file.open(QIODevice::WriteOnly) || file.write(encrypted) != encrypted.size() ||
            !file.commit()) {
            QDir(dir).removeRecursively();
            if (problem != nullptr) *problem = QCoreApplication::translate("AgentBackupIndex", "备份内容写入失败。");
            return false;
        }
    }
    AgentBackupEntry entry;
    entry.backupId = id;
    entry.sourceSessionId = sourceSessionId;
    entry.instanceId = instanceId;
    entry.reason = reason;
    entry.originalPaths = paths;
    entry.sha256 = QString::fromLatin1(
        QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex());
    entry.restoreHint = QStringLiteral("Restorable by the current Windows user on this device via the agent backup metadata.");  // i18n-ignore: stored metadata, never shown
    entry.size = payload.size();
    entry.createdAt = QDateTime::currentDateTimeUtc();
    if (!writeMeta(entry, problem)) {
        QDir(dir).removeRecursively();
        return false;
    }
    if (backupId != nullptr) *backupId = id;
    return true;
}

bool AgentBackupIndex::readFiles(const QString &backupId,
                                 QList<QPair<QString, QByteArray>> *files, QString *problem) {
    QByteArray payload;
    if (!readOriginal(backupId, &payload, problem)) return false;
    const QJsonObject root = QJsonDocument::fromJson(payload).object();
    QList<QPair<QString, QByteArray>> result;
    if (root.value(QStringLiteral("format")).toString() ==
        QStringLiteral("agent-maintenance-files")) {
        for (const QJsonValue &value : root.value(QStringLiteral("files")).toArray()) {
            const QJsonObject object = value.toObject();
            const QString path = object.value(QStringLiteral("path")).toString();
            const QByteArray data = QByteArray::fromBase64(
                object.value(QStringLiteral("data")).toString().toLatin1());
            if (path.isEmpty()) continue;
            result.append({path, data});
        }
    } else {
        // 单文件备份（`createFromBytes`）：原样回那一个文件，路径取元数据里那一条。
        QList<AgentBackupEntry> entries;
        list(&entries);
        for (const AgentBackupEntry &entry : entries) {
            if (entry.backupId != backupId) continue;
            if (entry.originalPaths.isEmpty()) break;
            result.append({entry.originalPaths.constFirst(), payload});
            break;
        }
    }
    if (result.isEmpty()) {
        if (problem != nullptr) *problem = QCoreApplication::translate("AgentBackupIndex", "备份内容为空或格式无法识别。");
        return false;
    }
    if (files != nullptr) *files = result;
    return true;
}

bool AgentBackupIndex::writeMeta(const AgentBackupEntry &entry, QString *problem) {
    const QString path = dirFor(entry.backupId) + QStringLiteral("/meta.json");
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) ||
        file.write(QJsonDocument(entry.toJson()).toJson(QJsonDocument::Indented)) < 0 ||
        !file.commit()) {
        if (problem != nullptr) *problem = QCoreApplication::translate("AgentBackupIndex", "备份元数据写入失败。");
        return false;
    }
    return true;
}

bool AgentBackupIndex::list(QList<AgentBackupEntry> *entries, QString *problem) {
    Q_UNUSED(problem);
    if (entries == nullptr) return false;
    entries->clear();
    QDir root(m_root);
    if (!root.exists()) return true;
    const QFileInfoList dirs = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo &dir : dirs) {
        QFile meta(dir.absoluteFilePath() + QStringLiteral("/meta.json"));
        if (!meta.open(QIODevice::ReadOnly)) continue;
        const AgentBackupEntry entry =
            AgentBackupEntry::fromJson(QJsonDocument::fromJson(meta.readAll()).object());
        if (!entry.backupId.isEmpty()) entries->append(entry);
    }
    std::sort(entries->begin(), entries->end(), [](const auto &a, const auto &b) {
        return a.createdAt > b.createdAt;
    });
    return true;
}

bool AgentBackupIndex::readOriginal(const QString &backupId, QByteArray *bytes,
                                    QString *problem) {
    QFile file(dirFor(backupId) + QStringLiteral("/original.enc"));
    if (!file.open(QIODevice::ReadOnly)) {
        if (problem != nullptr) *problem = QCoreApplication::translate("AgentBackupIndex", "备份不存在。");
        return false;
    }
    const QByteArray plain = SecretProtector::unprotect(file.readAll(), backupMagic());
    if (plain.isEmpty()) {
        if (problem != nullptr) *problem = QCoreApplication::translate("AgentBackupIndex", "备份无法解密。");
        return false;
    }
    if (bytes != nullptr) *bytes = plain;
    return true;
}

bool AgentBackupIndex::removeOwnedBackup(const QString &backupId, QString *problem) {
    QFile meta(dirFor(backupId) + QStringLiteral("/meta.json"));
    if (!meta.open(QIODevice::ReadOnly)) return true;
    const AgentBackupEntry entry =
        AgentBackupEntry::fromJson(QJsonDocument::fromJson(meta.readAll()).object());
    meta.close();
    if (entry.owner != QStringLiteral("agent")) {
        if (problem != nullptr) *problem = QCoreApplication::translate("AgentBackupIndex", "只能清理智能体创建的备份（owner=agent）。");
        return false;
    }
    QDir dir(dirFor(backupId));
    if (!dir.exists()) return true;
    bool ok = true;
    const QFileInfoList files = dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
    for (const QFileInfo &file : files) ok = QFile::remove(file.absoluteFilePath()) && ok;
    const QFileInfoList dirs = dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QFileInfo &child : dirs) ok = QDir(child.absoluteFilePath()).removeRecursively() && ok;
    ok = QDir().rmdir(dir.absolutePath()) && ok;
    if (!ok && problem != nullptr) *problem = QCoreApplication::translate("AgentBackupIndex", "备份目录未能完全删除。");
    return ok;
}

namespace AgentBackups {

namespace {

/// 旧库没有 trigger 字段，只能按当时写进去的 reason 认（中文原文或当时的译文）。
QString legacyTrigger(const QString &reason) {
    if (reason == QStringLiteral("写入文件前的备份") ||  // i18n-ignore
        reason == QCoreApplication::translate("AgentFileTools", "写入文件前的备份")) {
        return QString(kTriggerWrite);
    }
    if (reason == QStringLiteral("恢复备份前的快照") ||  // i18n-ignore
        reason == QCoreApplication::translate("AgentLauncherHostImpl", "恢复备份前的快照")) {
        return QString(kTriggerBeforeRestore);
    }
    return QString(kTriggerCreate);
}

}  // namespace

QList<Item> list(const QString &instanceId, AgentBackupIndex *legacy) {
    QList<Item> items;
    for (const BackupFiles::FilesBackup &backup : BackupFiles::listFilesBackups(instanceId)) {
        const BackupFiles::Manifest &manifest = backup.manifest;
        Item item;
        item.backupId = QFileInfo(backup.path).fileName();
        item.instanceId = manifest.sourceInstanceId;
        item.sessionId = manifest.sessionId;
        item.sessionTitle = manifest.sessionTitle;
        item.trigger = manifest.trigger.isEmpty() ? QString(kTriggerCreate) : manifest.trigger;
        item.scope = manifest.scope.join(QLatin1Char('+'));
        for (const BackupFiles::FileRecord &record : manifest.files) item.paths.append(record.path);
        item.added = manifest.added;
        item.addedHashes = manifest.addedHashes;
        item.title = manifest.title;
        item.settings = manifest.settings;
        item.transactionId = manifest.transactionId;
        item.bytes = manifest.totalBytes;
        item.createdAt = manifest.createdAt;
        item.path = backup.path;
        items.append(item);
    }
    QList<AgentBackupEntry> entries;
    if (legacy != nullptr) legacy->list(&entries);
    for (const AgentBackupEntry &entry : std::as_const(entries)) {
        if (entry.owner != QStringLiteral("agent")) continue;
        if (!instanceId.isEmpty() && entry.instanceId != instanceId) continue;
        Item item;
        item.backupId = entry.backupId;
        item.instanceId = entry.instanceId;
        item.sessionId = entry.sourceSessionId;
        item.trigger = legacyTrigger(entry.reason);
        if (item.trigger == kTriggerCreate) item.scope = entry.reason.section(QChar(0xFF1A), 1);
        item.paths = entry.originalPaths;
        item.bytes = entry.size;
        item.createdAt = entry.createdAt;
        items.append(item);
    }
    std::stable_sort(items.begin(), items.end(),
                     [](const Item &a, const Item &b) { return a.createdAt > b.createdAt; });
    return items;
}

qint64 safetyBudget(const Item &item, const AgentRepairTransactionStore &store) {
    AgentRepairTransactionRecord record;
    if (item.trigger != kTriggerRepair || item.path.isEmpty() || item.transactionId.isEmpty() ||
        !store.load(item.transactionId, &record) || record.instanceId != item.instanceId ||
        record.backupPath.isEmpty() || QFileInfo(record.backupPath) != QFileInfo(item.path)) {
        return BackupFiles::kMaxFilesBackupBytes;
    }
    return qBound(BackupFiles::kMaxFilesBackupBytes, record.budgetBytes,
                  AgentRepairBudget::kHardCeilingBytes);
}

RestorePlan restorePlan(const QList<Item> &group) {
    RestorePlan plan;
    // 0 是最新一份。先记下每条路径最后一次出现在哪一份，新增文件就不用
    // 逐个回扫所有后续备份。最旧的一份不会改写更早的文件，单份备份也不建索引。
    QHash<QString, int> latestMention;
    for (int i = int(group.size()) - 2; i >= 0; --i) {
        for (const QString &path : group.at(i).added) latestMention.insert(path.toCaseFolded(), i);
        for (const QString &path : group.at(i).paths) latestMention.insert(path.toCaseFolded(), i);
    }
    QSet<QString> seen;
    const auto take = [&seen](const QString &key) {
        const auto before = seen.size();
        seen.insert(key);
        return seen.size() != before;
    };
    // 从旧到新走一遍：同一个路径只认最早提到它的那一份，
    // `added` 优先于同一份的 `paths`。
    for (int i = group.size() - 1; i >= 0; --i) {
        for (const QString &path : group.at(i).added) {
            const QString key = path.toLower();
            if (!take(key)) continue;
            plan.removePaths.append(path);
            // 判重沿用小写；判断改写沿用对小写键的 Qt::CaseInsensitive 比较
            // （如希腊字母 ς 和 σ）。只有更晚的记录才会让新增时的摘要失效。
            const QString hash = group.at(i).addedHashes.value(path);
            if (hash.isEmpty()) {
                plan.removeUnverified.insert(key);
            } else if (latestMention.value(key.toCaseFolded(), i) >= i) {
                plan.removeHashes.insert(path, hash);
            }
        }
        for (const QString &path : group.at(i).paths) {
            if (take(path.toLower())) plan.files.append({path, i});
        }
    }
    return plan;
}

bool readFiles(const Item &item, AgentBackupIndex *legacy,
               QList<BackupFiles::FilePayload> *files, QString *problem) {
    if (files == nullptr) return false;
    files->clear();
    if (!item.legacy()) return BackupFiles::readFilesPayload(item.path, files, problem);
    QList<QPair<QString, QByteArray>> pairs;
    if (legacy == nullptr || !legacy->readFiles(item.backupId, &pairs, problem)) {
        if (problem != nullptr && problem->isEmpty()) {
            *problem = QCoreApplication::translate("AgentBackupIndex", "备份不存在。");
        }
        return false;
    }
    for (const auto &pair : std::as_const(pairs)) files->append({pair.first, pair.second});
    return true;
}

bool write(const QString &trigger, const QString &instanceId, const QString &sessionId,
           const QString &sessionTitle, const QString &scope,
           const QList<BackupFiles::FilePayload> &files, QString *backupId, QString *backupDir,
           QString *problem, const QStringList &added, const QJsonArray &settings,
           const QString &transactionId, const QHash<QString, QString> &addedHashes,
           const QString &title) {
    BackupFiles::Manifest manifest;
    manifest.kind = BackupFiles::Kind::Files;
    manifest.root = QStringLiteral("files");
    manifest.label = instanceId;
    manifest.sourceInstanceId = instanceId;
    manifest.createdAt = QDateTime::currentDateTime();
    manifest.trigger = trigger;
    manifest.sessionId = sessionId;
    manifest.sessionTitle = sessionTitle;
    manifest.transactionId = transactionId;
    manifest.added = added;
    manifest.addedHashes = addedHashes;
    manifest.title = title;
    manifest.settings = settings;
    if (!scope.isEmpty()) manifest.scope = QStringList{scope};
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString root = BackupFiles::backupDir(BackupFiles::Kind::Files);
    const QString dir = QDir(root).filePath(id);
    QDir().mkpath(root);
    const BackupFiles::WriteResult written = BackupFiles::writeFilesBackup(manifest, files, dir);
    if (!written.ok) {
        if (problem != nullptr) *problem = written.problem;
        return false;
    }
    BackupFiles::pruneFilesBackups(instanceId, sessionId);
    if (backupId != nullptr) *backupId = id;
    if (backupDir != nullptr) *backupDir = dir;
    return true;
}

bool writeResourceInstall(const QString &instanceId, const QString &sessionId,
                          const QString &sessionTitle, const QString &title,
                          const QStringList &added,
                          const QHash<QString, QString> &addedHashes, QString *backupId,
                          QString *problem) {
    return write(QString(kTriggerResourceInstall), instanceId, sessionId, sessionTitle, {}, {},
                 backupId, nullptr, problem, added, {}, {}, addedHashes, title);
}

QString restoreManifestSettings(const QJsonArray &settings,
                                const std::function<QJsonValue(const QString &)> &read,
                                const std::function<bool(const QString &, const QJsonValue &,
                                                         QString *)> &apply,
                                QStringList *skipped) {
    for (const QJsonValue &value : settings) {
        const QJsonObject entry = value.toObject();
        const QString key = entry.value(QStringLiteral("key")).toString();
        const bool complete = !key.isEmpty() && entry.contains(QStringLiteral("old")) &&
                              entry.contains(QStringLiteral("new"));
        // 记录不完整、或者现值已经被玩家改过：都不动，列进「未还原」。
        if (!complete || !read || read(key) != entry.value(QStringLiteral("new"))) {
            if (skipped != nullptr) skipped->append(key);
            continue;
        }
        QString problem;
        if (!apply || !apply(key, entry.value(QStringLiteral("old")), &problem)) {
            return problem.isEmpty()
                       ? QCoreApplication::translate("AgentBackupIndex", "设置 %1 未能写回。").arg(key)
                       : problem;
        }
    }
    return QString();
}

QString label(const Item &item) {
    if (item.trigger == kTriggerWrite) {
        return QCoreApplication::translate("AgentFileTools", "写入文件前的备份");
    }
    if (item.trigger == kTriggerBeforeRestore) {
        return QCoreApplication::translate("AgentLauncherHostImpl", "恢复备份前的快照");
    }
    if (item.trigger == kTriggerRepair) {
        return QCoreApplication::translate("AgentLauncherHostImpl", "智能体修复前备份：%1")
            .arg(item.paths.isEmpty() ? item.added.value(0) : item.paths.constFirst());
    }
    return QCoreApplication::translate("AgentLauncherHostImpl", "智能体备份：%1").arg(item.scope);
}

}  // namespace AgentBackups
