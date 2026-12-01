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
        {QStringLiteral("sessionId"), sessionId},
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
    state.sessionId = object.value(QStringLiteral("sessionId")).toString();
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
    State state;
    state.sessionId = sessionId;
    state.incidentId = QStringLiteral("incident-") +
                       QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    state.instanceId = instanceId;
    state.skill = skill;
    state.stage = QStringLiteral("collecting");
    return state;
}

State stateForSession(const State &loaded, const QString &sessionId, const QString &instanceId,
                      const QString &skill) {
    // 归属对不上（换了实例）就不沿用：那是另一次事故的账。
    const bool sameIncident =
        loaded.isValid() &&
        (loaded.instanceId.isEmpty() || instanceId.isEmpty() || loaded.instanceId == instanceId);
    if (sameIncident) return loaded;
    // 没有状态文件、读坏了、或者换过实例：用 fresh() 覆盖内存状态，别把上个会话的证据带过来。
    return fresh(sessionId, instanceId, skill);
}

bool hasResumeProgress(const State &state) {
    // 只看"有没有采到东西"。阶段（`stage`）只用来写说明文字，不参与判断：写状态的是执行器，
    // 阶段停在 `completed` 也可能是会话结束前最后一刻没落盘，用它当"已收尾"会漏掉真的要接着做的事。
    return state.isValid() && (!state.evidence.isEmpty() || !state.completedTasks.isEmpty());
}

QString resumeBriefing(const State &state, const QString &transactionId,
                       const QString &workspaceId) {
    if (!hasResumeProgress(state)) return QString();
    // 固定英文、不走翻译：这段只发给模型（`user.modelContext`），不进用户气泡。
    QStringList lines;
    lines.append(QStringLiteral("Launcher note, not a user message: the previous incident in this "
                                "session is not closed yet. Known state:"));
    if (!state.stage.isEmpty()) lines.append(QStringLiteral("- stage: %1").arg(state.stage));
    const QString signature = state.diagnosis.value(QStringLiteral("signature")).toString();
    if (!signature.isEmpty()) {
        lines.append(QStringLiteral("- symptom: %1").arg(signature.left(160)));
    }
    QStringList tools;
    for (const Evidence &evidence : state.evidence) {
        if (evidence.tool.isEmpty() || tools.contains(evidence.tool)) continue;
        tools.append(evidence.tool);
    }
    if (!tools.isEmpty()) {
        lines.append(QStringLiteral("- evidence already collected (reuse it, do not collect it "
                                    "again): %1")
                         .arg(tools.join(QStringLiteral(", "))));
    }
    if (!transactionId.isEmpty()) {
        lines.append(QStringLiteral("- open transaction: %1").arg(transactionId));
    }
    if (!workspaceId.isEmpty()) {
        lines.append(QStringLiteral("- transaction workspace: %1").arg(workspaceId));
    }
    if (!state.requiredMilestone.isEmpty()) {
        lines.append(QStringLiteral("- verification target: %1 (reached: %2)")
                         .arg(state.requiredMilestone,
                              state.reachedMilestone.isEmpty()
                                  ? QStringLiteral("not yet")
                                  : state.reachedMilestone));
    }
    lines.append(QStringLiteral("Continue from there."));
    return lines.join(QLatin1Char('\n'));
}

void attachResumeNotice(Agent::Message *message, const State &state, const QString &transactionId,
                        const QString &workspaceId) {
    if (message == nullptr) return;
    const QString briefing = resumeBriefing(state, transactionId, workspaceId);
    if (briefing.isEmpty()) return;
    message->modelContext = message->modelContext.isEmpty()
                                ? briefing
                                : message->modelContext + QStringLiteral("\n\n") + briefing;
}

State withoutEvidenceSummaries(const State &state) {
    State copy = state;
    for (auto it = copy.evidence.begin(); it != copy.evidence.end(); ++it) {
        it->summary.clear();
    }
    return copy;
}

namespace {

/// 参与指纹计算的那几处现场：文件取大小 + 修改时间，目录只取修改时间（增删改名都会动它）。
QString stampOf(const QString &versionDir, const QString &jsonPath) {
    const auto fileStamp = [](const QString &path) {
        const QFileInfo info(path);
        return info.exists() ? QStringLiteral("%1|%2").arg(info.size()).arg(
                                   info.lastModified().toMSecsSinceEpoch())
                             : QStringLiteral("missing");
    };
    const QDir dir(versionDir);
    const auto dirStamp = [](const QString &path) {
        const QFileInfo info(path);
        return info.exists() ? QString::number(info.lastModified().toMSecsSinceEpoch())
                             : QStringLiteral("missing");
    };
    return QStringLiteral("%1/%2/%3/%4/%5/%6")
        .arg(fileStamp(jsonPath), fileStamp(dir.filePath(QStringLiteral("logs/latest.log"))),
             dirStamp(versionDir), dirStamp(dir.filePath(QStringLiteral("mods"))),
             dirStamp(dir.filePath(QStringLiteral("crash-reports"))),
             dirStamp(dir.filePath(QStringLiteral("config"))));
}

/// `versions/<id>` → 上一次的（现场戳, 指纹）。只在 GUI 线程上调用（采集工具都是同步派发的）。
QHash<QString, QPair<QString, QString>> &fingerprintCache() {
    static QHash<QString, QPair<QString, QString>> cache;
    return cache;
}

QString cachedFingerprint(const QString &versionDir, const QString &stamp) {
    const auto it = fingerprintCache().constFind(versionDir);
    if (it == fingerprintCache().constEnd()) return QString();
    return it->first == stamp ? it->second : QString();
}

void rememberFingerprint(const QString &versionDir, const QString &stamp,
                         const QString &fingerprint) {
    if (fingerprint.isEmpty()) return;  // 算不出来不缓存：下一次照样重算
    if (fingerprintCache().size() > 16) fingerprintCache().clear();  // 换过很多实例也别一直涨
    fingerprintCache().insert(versionDir, {stamp, fingerprint});
}

}  // namespace

void clearFingerprintCache() { fingerprintCache().clear(); }

QString fingerprintOfInstance(const QString &versionDir, const QString &jsonPath) {
    if (versionDir.isEmpty()) return QString();
    QDir dir(versionDir);
    if (!dir.exists()) return QString();

    // 场景指纹是老样子，但先看一眼现场戳：目录修改时间没变就直接用上次算出来的结果。
    // 采集工具每轮都会问一次指纹，模组多了这一扫就是几百上千次 stat。
    // 缓存键包含真正参与计算的那几级目录（`mods/`、`crash-reports/`、`config/`）与两份文件
    // （版本 json、`logs/latest.log`）的大小与修改时间：子目录里文件的增删改名不一定会动父目录
    // 的修改时间，所以这里逐级都算进来。限制：原地覆盖同名文件而不动目录、不动文件时间戳时
    // 这一层看不出来（安装模组走的是新建/改名，不会落进这个口子）。
    const QString stamp = stampOf(versionDir, jsonPath);
    if (const QString cached = cachedFingerprint(versionDir, stamp); !cached.isEmpty()) {
        return cached;
    }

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

    const QString fingerprint = QString::fromLatin1(hash.result().toHex());
    rememberFingerprint(versionDir, stamp, fingerprint);
    return fingerprint;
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
    // 目标只取 `instance.testLaunch` 能观测的档位：资源加载完成 / 持续运行 / 渲染就绪都观测不到，
    // 这几类统一降到 `world_loaded` —— 宁可多跑一段进世界，也不拿一个永远达不到的目标卡住验证。
    Q_UNUSED(stage);
    if (faultType == QStringLiteral("world_crash") ||
        faultType == QStringLiteral("resource_pack") ||
        faultType == QStringLiteral("resource_load") ||
        faultType == QStringLiteral("random_crash") ||
        faultType == QStringLiteral("sustained") ||
        faultType == QStringLiteral("graphics") ||
        faultType == QStringLiteral("native_render")) {
        return QStringLiteral("world_loaded");
    }
    // 依赖 / 加载器 / 初始化阶段 / Java / 内存 / 启动阶段的问题，到主菜单就能显形。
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
