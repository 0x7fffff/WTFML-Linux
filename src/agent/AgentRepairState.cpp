/**
 * @file AgentRepairState.cpp
 * @brief 处置状态的落盘与证据指纹（见 .hpp）。
 */

#include "AgentRepairState.hpp"

#include "AgentPaths.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QUuid>

namespace {

QString sha256Hex(const QByteArray &bytes) {
    return QString::fromLatin1(
        QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

bool writeAtomic(const QString &path, const QByteArray &bytes, QString *problem) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("AgentRepairState", "写入失败：%1")
                           .arg(file.errorString());
        }
        return false;
    }
    return true;
}

/// 把一段文本按行喂进哈希（避免把整份清单拼成一个大字符串）。
void feed(QCryptographicHash *hash, const QString &line) {
    hash->addData(line.toUtf8());
    hash->addData("\n");
}

}  // namespace

namespace AgentRepairState {

QJsonObject Evidence::toJson() const {
    return QJsonObject{{QStringLiteral("key"), key},
                       {QStringLiteral("tool"), tool},
                       {QStringLiteral("fingerprint"), fingerprint},
                       {QStringLiteral("evidenceIds"), QJsonArray::fromStringList(evidenceIds)},
                       {QStringLiteral("summary"), summary},
                       {QStringLiteral("capturedAt"), capturedAt}};
}

Evidence Evidence::fromJson(const QJsonObject &object) {
    Evidence evidence;
    evidence.key = object.value(QStringLiteral("key")).toString();
    evidence.tool = object.value(QStringLiteral("tool")).toString();
    evidence.fingerprint = object.value(QStringLiteral("fingerprint")).toString();
    for (const QJsonValue &value : object.value(QStringLiteral("evidenceIds")).toArray()) {
        const QString id = value.toString();
        if (!id.isEmpty()) evidence.evidenceIds.append(id);
    }
    evidence.summary = object.value(QStringLiteral("summary")).toString();
    evidence.capturedAt = object.value(QStringLiteral("capturedAt")).toString();
    return evidence;
}

QJsonObject State::toJson() const {
    QJsonArray evidenceArray;
    QStringList keys = evidence.keys();
    keys.sort();  // 稳定输出：同一份状态两次写盘的字节一致，便于比对与测试
    for (const QString &key : std::as_const(keys)) {
        evidenceArray.append(evidence.value(key).toJson());
    }
    return QJsonObject{
        {QStringLiteral("schema"), schema},
        {QStringLiteral("incidentId"), incidentId},
        {QStringLiteral("instanceId"), instanceId},
        {QStringLiteral("skill"), skill},
        {QStringLiteral("stage"), stage},
        {QStringLiteral("diagnosis"), diagnosis},
        {QStringLiteral("completedTasks"), QJsonArray::fromStringList(completedTasks)},
        {QStringLiteral("pendingTasks"), QJsonArray::fromStringList(pendingTasks)},
        {QStringLiteral("transactionId"), transactionId},
        {QStringLiteral("workspaceId"), workspaceId},
        {QStringLiteral("requiredMilestone"), requiredMilestone},
        {QStringLiteral("reachedMilestone"), reachedMilestone},
        {QStringLiteral("evidence"), evidenceArray}};
}

State State::fromJson(const QJsonObject &object) {
    State state;
    state.schema = object.value(QStringLiteral("schema")).toInt(1);
    state.incidentId = object.value(QStringLiteral("incidentId")).toString();
    state.instanceId = object.value(QStringLiteral("instanceId")).toString();
    state.skill = object.value(QStringLiteral("skill")).toString();
    state.stage = object.value(QStringLiteral("stage")).toString();
    state.diagnosis = object.value(QStringLiteral("diagnosis")).toObject();
    for (const QJsonValue &value : object.value(QStringLiteral("completedTasks")).toArray()) {
        const QString text = value.toString();
        if (!text.isEmpty()) state.completedTasks.append(text);
    }
    for (const QJsonValue &value : object.value(QStringLiteral("pendingTasks")).toArray()) {
        const QString text = value.toString();
        if (!text.isEmpty()) state.pendingTasks.append(text);
    }
    state.transactionId = object.value(QStringLiteral("transactionId")).toString();
    state.workspaceId = object.value(QStringLiteral("workspaceId")).toString();
    state.requiredMilestone = object.value(QStringLiteral("requiredMilestone")).toString();
    state.reachedMilestone = object.value(QStringLiteral("reachedMilestone")).toString();
    for (const QJsonValue &value : object.value(QStringLiteral("evidence")).toArray()) {
        const Evidence evidence = Evidence::fromJson(value.toObject());
        if (!evidence.key.isEmpty()) state.evidence.insert(evidence.key, evidence);
    }
    return state;
}

Store::Store(const QString &root)
    : m_root(root.isEmpty() ? AgentPaths::dataDir() : QDir::cleanPath(root)) {}

void Store::setRoot(const QString &root) {
    m_root = root.isEmpty() ? AgentPaths::dataDir() : QDir::cleanPath(root);
}

QString Store::pathFor(const QString &sessionId) const {
    if (sessionId.isEmpty() || sessionId.size() > 64) return QString();
    for (const QChar ch : sessionId) {
        const bool safe = ch.isLetterOrNumber() || ch == QLatin1Char('-') || ch == QLatin1Char('_');
        if (!safe) return QString();
    }
    return m_root + QStringLiteral("/sessions/") + sessionId + QStringLiteral(".state.json");
}

bool Store::load(const QString &sessionId, State *state, QString *problem) {
    const QString path = pathFor(sessionId);
    if (path.isEmpty()) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("AgentRepairState", "会话 id 不合法。");
        }
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        // 没有状态文件不是错误：第一次处置本来就没有。
        if (state != nullptr) *state = State{};
        return false;
    }
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("AgentRepairState", "状态文件损坏：%1").arg(path);
        }
        if (state != nullptr) *state = State{};
        return false;
    }
    if (state != nullptr) *state = State::fromJson(document.object());
    return true;
}

bool Store::save(const QString &sessionId, const State &state, QString *problem) {
    const QString path = pathFor(sessionId);
    if (path.isEmpty()) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("AgentRepairState", "会话 id 不合法。");
        }
        return false;
    }
    return writeAtomic(path,
                       QJsonDocument(state.toJson()).toJson(QJsonDocument::Indented), problem);
}

bool Store::reset(const QString &sessionId, State *state, QString *problem) {
    State current;
    QString ignored;
    load(sessionId, &current, &ignored);
    State next = fresh(sessionId, current.instanceId, current.skill);
    if (state != nullptr) *state = next;
    return save(sessionId, next, problem);
}

State fresh(const QString &sessionId, const QString &instanceId, const QString &skill) {
    Q_UNUSED(sessionId);
    State state;
    state.incidentId = QStringLiteral("incident-") +
                       QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    state.instanceId = instanceId;
    state.skill = skill;
    state.stage = QStringLiteral("collecting");
    return state;
}

QString fingerprintOfInstance(const QString &versionDir, const QString &jsonPath) {
    if (versionDir.isEmpty()) return QString();
    QDir dir(versionDir);
    if (!dir.exists()) return QString();
    QCryptographicHash hash(QCryptographicHash::Sha256);

    // 版本 json：内容一改（换加载器、改 java 参数）证据就可能失效。
    QFile json(jsonPath);
    if (json.open(QIODevice::ReadOnly)) {
        feed(&hash, QStringLiteral("json:%1").arg(sha256Hex(json.readAll()).left(16)));
    } else {
        feed(&hash, QStringLiteral("json:missing"));
    }

    // 模组清单：文件名 + 大小 + 修改时间。不算内容哈希（几十个 JAR 太大），
    // 换文件必然改名或改时间，够用。
    const QDir mods(dir.filePath(QStringLiteral("mods")));
    const QFileInfoList modFiles =
        mods.exists() ? mods.entryInfoList({QStringLiteral("*.jar"), QStringLiteral("*.jar.disabled")},
                                           QDir::Files, QDir::Name)
                      : QFileInfoList{};
    feed(&hash, QStringLiteral("mods:%1").arg(modFiles.size()));
    for (const QFileInfo &file : modFiles) {
        feed(&hash, QStringLiteral("%1|%2|%3")
                        .arg(file.fileName())
                        .arg(file.size())
                        .arg(file.lastModified().toMSecsSinceEpoch()));
    }

    // 日志尾：一次新的启动会把它撑大或改时间。
    const QFileInfo log(dir.filePath(QStringLiteral("logs/latest.log")));
    feed(&hash, log.exists() ? QStringLiteral("log:%1|%2")
                                   .arg(log.size())
                                   .arg(log.lastModified().toMSecsSinceEpoch())
                             : QStringLiteral("log:missing"));

    // 崩溃报告：新出一份 = 又崩了一次。
    const QDir crashes(dir.filePath(QStringLiteral("crash-reports")));
    const QFileInfoList reports =
        crashes.exists() ? crashes.entryInfoList(QDir::Files, QDir::Time) : QFileInfoList{};
    feed(&hash, QStringLiteral("crash:%1").arg(qMin(5, int(reports.size()))));
    for (int i = 0; i < reports.size() && i < 5; ++i) {
        feed(&hash, QStringLiteral("%1|%2")
                        .arg(reports.at(i).fileName())
                        .arg(reports.at(i).size()));
    }

    // 配置目录只取顶层文件的修改时间：改完 config 再诊断是常见操作。
    const QDir config(dir.filePath(QStringLiteral("config")));
    const QFileInfoList configs =
        config.exists() ? config.entryInfoList(QDir::Files, QDir::Name) : QFileInfoList{};
    feed(&hash, QStringLiteral("config:%1").arg(configs.size()));
    for (const QFileInfo &file : configs) {
        feed(&hash, QStringLiteral("%1|%2").arg(file.fileName()).arg(file.lastModified().toMSecsSinceEpoch()));
    }

    return QString::fromLatin1(hash.result().toHex());
}

bool isCollectTool(const QString &internalName) {
    static const QStringList tools{
        QStringLiteral("diagnostics.crashSnapshot"),
        QStringLiteral("diagnostics.startup"),
        QStringLiteral("diagnostics.crash"),
        QStringLiteral("instance.context"),
        QStringLiteral("instance.integrity"),
        QStringLiteral("mods.list"),
        QStringLiteral("mods.analyzeCompatibility"),
        QStringLiteral("loader.inspect"),
        QStringLiteral("java.list"),
    };
    return tools.contains(internalName);
}

QString milestoneForFault(const QString &faultType, const QString &stage) {
    // 判据是"这次失败在哪个阶段显形"，不是模组叫什么名字。
    if (faultType == QStringLiteral("fabric_mod_resolution") ||
        faultType == QStringLiteral("missing_dependency") ||
        faultType == QStringLiteral("loader_version") ||
        stage == QStringLiteral("mod_initialization")) {
        return QStringLiteral("main_menu");
    }
    if (faultType == QStringLiteral("world_crash")) return QStringLiteral("world_loaded");
    if (faultType == QStringLiteral("resource_pack") ||
        faultType == QStringLiteral("resource_load")) {
        return QStringLiteral("resources_loaded");
    }
    if (faultType == QStringLiteral("random_crash") ||
        faultType == QStringLiteral("sustained")) {
        return QStringLiteral("sustained_run");
    }
    if (faultType == QStringLiteral("graphics") || faultType == QStringLiteral("native_render")) {
        return QStringLiteral("render_ready");
    }
    if (faultType == QStringLiteral("java_version") || faultType == QStringLiteral("memory") ||
        faultType == QStringLiteral("startup") || stage == QStringLiteral("startup")) {
        return QStringLiteral("main_menu");
    }
    return QStringLiteral("main_menu");
}

QString faultTypeOf(const QJsonObject &diagnosis) {
    const QString explicitType = diagnosis.value(QStringLiteral("type")).toString();
    if (!explicitType.isEmpty()) return explicitType;
    const QString stage = diagnosis.value(QStringLiteral("stage")).toString();
    const QJsonArray rules = diagnosis.value(QStringLiteral("matchedRules")).toArray();
    for (const QJsonValue &value : rules) {
        const QString rule = value.toString().toUpper();
        if (rule.contains(QStringLiteral("FABRIC_MOD_RESOLUTION"))) {
            return QStringLiteral("fabric_mod_resolution");
        }
        if (rule.contains(QStringLiteral("MISSING_DEPENDENCY"))) {
            return QStringLiteral("missing_dependency");
        }
        if (rule.contains(QStringLiteral("MEMORY")) || rule.contains(QStringLiteral("OOM"))) {
            return QStringLiteral("memory");
        }
        if (rule.contains(QStringLiteral("JAVA"))) return QStringLiteral("java_version");
        if (rule.contains(QStringLiteral("GRAPHICS")) || rule.contains(QStringLiteral("NATIVE"))) {
            return QStringLiteral("graphics");
        }
    }
    if (stage.isEmpty()) return QString();
    return stage;
}

}  // namespace AgentRepairState
