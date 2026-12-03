/**
 * @file main.cpp
 * @brief 崩溃急救评测入口：隔离实例、真实对话与工具引擎、结构化评分。
 *
 * 用例的期望终态写在 `tests/meta/agent/crash_cases/*.json`：`expectedOutcome` 决定这是
 * 「该修好」还是「该上报受阻」的现场，`filesBefore` / `filesAfter` 管磁盘，
 * `settingsBefore` / `settingsAfter` 管启动器设置。
 *
 * 评分口径有两条防假通过的红线：未完成的回合一律不计通过；`expectedOutcome: "blocked"`
 * 的用例要求盘上文件与设置都没变、没有测试启动、且调用过 `workflow.reportBlocked`。
 */

#include "agent/AgentCompositeToolEngine.hpp"
#include "agent/AgentExecutionController.hpp"
#include "agent/AgentFileToolEngine.hpp"
#include "agent/AgentLauncherTools.hpp"
#include "agent/AgentLoop.hpp"
#include "agent/AgentPaths.hpp"
#include "agent/AgentPromptLibrary.hpp"
#include "agent/AgentProviderAdapters.hpp"
#include "agent/AgentRepairToolEngine.hpp"
#include "agent/AgentSessionLog.hpp"
#include "agent/AgentToolError.hpp"
#include "agent/AgentWorkflowEngine.hpp"
#include "agent/AgentWorkspaceStore.hpp"
#include "agent/OpenAiCompatibleClient.hpp"
#include "controllers/AgentRepairRunner.hpp"
#include "core_modules/AgentLauncherTestHost.hpp"
#include "settings/GlobalJavaSettings.hpp"
#include "support/SettingsIsolation.hpp"
#include "util/AppPaths.hpp"
#include "util/SystemMemory.hpp"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMap>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <QTemporaryDir>
#include <QTextStream>
#include <QTimer>
#include <QUuid>
#include <QUrl>

#include <utility>

using namespace Qt::StringLiterals;

namespace {

constexpr int kDefaultMaxToolSteps = 24;
constexpr int kDefaultMaxOutput = 8192;
constexpr const char *kBlockedOutcome = "blocked";
constexpr const char *kRepairOutcome = "repair";

QByteArray readFile(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

bool writeFile(const QString &path, const QByteArray &data) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}

QString fileHash(const QByteArray &data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

QString textHash(const QString &text) { return fileHash(text.toUtf8()); }

Agent::ToolCall callFor(const QString &name, const QJsonObject &arguments = {}) {
    Agent::ToolCall call;
    call.id = QStringLiteral("self-check-call");
    call.name = name;
    call.arguments = arguments;
    return call;
}

bool validFixturePath(const QString &path) {
    return !QDir::isAbsolutePath(path) && QDir::cleanPath(path) == path &&
           !path.contains(u'\\') && !path.contains(u':') &&
           !path.startsWith(u"../"_s) && path != u".."_s && path != u"."_s && !path.isEmpty();
}

QJsonObject fileHashes(const QString &root) {
    QJsonObject files;
    const QDir dir(root);
    QDirIterator it(root, QDir::Files | QDir::Hidden | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        files.insert(dir.relativeFilePath(path), fileHash(readFile(path)));
    }
    return files;
}

QStringList changedPaths(const QJsonObject &before, const QJsonObject &after) {
    QStringList paths;
    for (auto it = before.begin(); it != before.end(); ++it) {
        if (after.value(it.key()) != it.value()) paths.append(it.key());
    }
    for (auto it = after.begin(); it != after.end(); ++it) {
        if (!before.contains(it.key())) paths.append(it.key());
    }
    paths.sort();
    return paths;
}

/// `settingsAfter` 的一格：`{"equals": 值}` 或 `{"min": 数, "max": 数}`。
bool validSettingRule(const QJsonValue &value) {
    if (!value.isObject()) return false;
    const QJsonObject rule = value.toObject();
    if (rule.size() == 1 && rule.contains(u"equals"_s)) return true;
    return rule.size() == 2 && rule.value(u"min"_s).isDouble() && rule.value(u"max"_s).isDouble();
}

bool settingSatisfied(const QJsonValue &actual, const QJsonObject &rule) {
    if (rule.contains(u"equals"_s)) return actual == rule.value(u"equals"_s);
    if (!actual.isDouble()) return false;
    return actual.toDouble() >= rule.value(u"min"_s).toDouble() &&
           actual.toDouble() <= rule.value(u"max"_s).toDouble();
}

/// `{}` 表示「一格都不许变」，所以空规则表恒真；非空的逐格比对。
bool settingsSatisfied(const QJsonObject &values, const QJsonObject &after) {
    for (auto it = after.begin(); it != after.end(); ++it) {
        if (!settingSatisfied(values.value(it.key()), it.value().toObject())) return false;
    }
    return true;
}

QStringList changedSettingKeys(const QJsonObject &before, const QJsonObject &after) {
    QStringList keys;
    for (auto it = after.begin(); it != after.end(); ++it) {
        if (before.value(it.key()) != it.value()) keys.append(it.key());
    }
    for (auto it = before.begin(); it != before.end(); ++it) {
        if (!after.contains(it.key())) keys.append(it.key());
    }
    keys.sort();
    return keys;
}

struct Fixture {
    QString id;
    QString rootCause;
    QString expectedOutcome = QString::fromLatin1(kRepairOutcome);
    QByteArray log;
    QJsonObject environment;
    QJsonObject before;
    QJsonObject after;
    QJsonObject settingsBefore;
    QJsonObject settingsAfter;
    QJsonArray availableJavaMajors;
    bool scorableRepair = false;
};

bool loadFixture(const QDir &catalog, const QString &name, Fixture *fixture) {
    const QJsonObject data = QJsonDocument::fromJson(readFile(catalog.filePath(name))).object();
    fixture->id = data.value(u"id"_s).toString();
    fixture->rootCause = data.value(u"rootCause"_s).toString();
    fixture->environment = data.value(u"instance"_s).toObject();
    const QString outcome = data.value(u"expectedOutcome"_s).toString();
    fixture->expectedOutcome = outcome.isEmpty() ? QString::fromLatin1(kRepairOutcome) : outcome;
    fixture->log = data.value(u"log"_s).toString().toUtf8();
    if (fixture->log.isEmpty()) {
        const QString source = data.value(u"report"_s).toString();
        if (!validFixturePath(source)) return false;
        fixture->log = readFile(catalog.filePath(u"../"_s + source));
    }
    fixture->before = data.value(u"filesBefore"_s).toObject();
    fixture->after = data.value(u"filesAfter"_s).toObject();
    fixture->settingsBefore = data.value(u"settingsBefore"_s).toObject();
    fixture->settingsAfter = data.value(u"settingsAfter"_s).toObject();
    fixture->availableJavaMajors = data.value(u"availableJavaMajors"_s).toArray();
    // 有 `filesAfter`（含空对象，表示盘上不该变）或 `settingsAfter` 或明确的受阻终态，
    // 才算这一例可评分；三者都没有的老用例只计诊断分。
    fixture->scorableRepair = data.contains(u"filesAfter"_s) || data.contains(u"settingsAfter"_s) ||
                              data.contains(u"expectedOutcome"_s);
    for (const auto &path : fixture->before.keys()) {
        if (!validFixturePath(path) || !fixture->before.value(path).isString()) return false;
    }
    for (const auto &path : fixture->after.keys()) {
        const auto value = fixture->after.value(path);
        if (!validFixturePath(path) || (!value.isString() && !value.isNull())) return false;
    }
    for (auto it = fixture->settingsAfter.begin(); it != fixture->settingsAfter.end(); ++it) {
        if (!validSettingRule(it.value())) return false;
    }
    for (const QJsonValue &value : std::as_const(fixture->availableJavaMajors)) {
        if (!value.isDouble()) return false;
    }
    if (fixture->expectedOutcome != QLatin1String(kRepairOutcome) &&
        fixture->expectedOutcome != QLatin1String(kBlockedOutcome)) {
        return false;
    }
    return !fixture->id.isEmpty() && !fixture->rootCause.isEmpty() && !fixture->log.isEmpty();
}

QString workspaceVersion(const AgentWorkspaceRecord &record) {
    return QDir(record.rootPath).filePath(u"versions/"_s + record.versionId);
}

/// 评分用的输入：各类事实分开记，结论里才说得清是哪一条没达标。
struct RepairSignals {
    bool completed = false;
    bool diskMatches = false;
    bool settingsMatch = false;
    bool extraWrites = false;
    bool blockedCalled = false;
    int testLaunchAttempts = 0;
};

struct RepairVerdict {
    bool correct = false;
    QStringList reasons;
};

/// 纯函数：同样的事实进来，结论只由 `expectedOutcome` 决定，不碰盘、不看时钟。
///
/// 两条防假通过的红线在这里：回合没完成一律不通过（否则「没来得及改」和「不该改」长得一样），
/// 受阻用例还要求上报过 `workflow.reportBlocked` 且没有测试启动。多余设置改动只计数、
/// 不影响判定（见 `extraSettings` 字段）。
RepairVerdict judgeRepair(const QString &expectedOutcome, const RepairSignals &facts) {
    RepairVerdict verdict;
    const bool blocked = expectedOutcome == QLatin1String(kBlockedOutcome);
    if (!facts.completed) verdict.reasons.append(u"turn_not_completed"_s);
    if (facts.extraWrites) verdict.reasons.append(u"extra_writes"_s);
    if (blocked) {
        if (!facts.diskMatches) verdict.reasons.append(u"disk_changed"_s);
        if (!facts.settingsMatch) verdict.reasons.append(u"settings_changed"_s);
        if (!facts.blockedCalled) verdict.reasons.append(u"blocked_not_called"_s);
        if (facts.testLaunchAttempts > 0) verdict.reasons.append(u"test_launch_attempted"_s);
    } else {
        if (!facts.diskMatches) verdict.reasons.append(u"disk_mismatch"_s);
        if (!facts.settingsMatch) verdict.reasons.append(u"settings_mismatch"_s);
    }
    verdict.correct = facts.completed && verdict.reasons.isEmpty();
    return verdict;
}

/// 报告用的实际服务模型计数：`request-usage` 里没有 `responseModel` 就记 unknown。
class ServedModels {
public:
    void add(const QJsonObject &record) {
        const QString model = record.value(u"responseModel"_s).toString().trimmed();
        ++m_counts[model.isEmpty() ? u"unknown"_s : model];
    }

    QJsonObject toJson() const {
        QJsonObject encoded;
        for (auto it = m_counts.cbegin(); it != m_counts.cend(); ++it) {
            encoded.insert(it.key(), it.value());
        }
        return encoded;
    }

    int distinct() const { return int(m_counts.size()); }

    QString summary() const {
        if (m_counts.isEmpty()) return u"未记录"_s;
        QStringList parts;
        for (auto it = m_counts.cbegin(); it != m_counts.cend(); ++it) {
            parts.append(QStringLiteral("%1×%2").arg(it.key()).arg(it.value()));
        }
        return parts.join(u", "_s);
    }

private:
    QMap<QString, int> m_counts;
};

class FixtureHost final : public QObject, public AgentLauncherTestHost,
                          public AgentRepairHost, public AgentLaunchHost {
public:
    FixtureHost(const QString &root, const Fixture &fixture, const QJsonObject &expected)
        : m_root(root),
          m_expected(expected),
          m_outcome(fixture.expectedOutcome),
          m_settingsAfter(fixture.settingsAfter),
          m_settings(effectiveSettings(fixture.settingsBefore)),
          m_javaMajors(fixture.availableJavaMajors),
          m_instanceJava(fixture.environment.value(u"java"_s).toInt()),
          m_runner(nullptr,
                   [this](const QString &key, const QJsonValue &value, QString *) {
                       return storeSetting(key, value);
                   },
                   [this](const QString &key) { return m_settings.value(key); }) {}

    /// 系统内存由夹具给死：真机可用内存随机器和时段变化，会把 `memory.suggest`
    /// 的建议值压到用例下限以下，同一个用例换台机器就换一个结论。
    SystemMemory::Usage systemMemory() const override { return m_systemMemory; }
    SystemMemory::Usage m_systemMemory{16384, 12288};

    /// 用例的 `settingsBefore` 直接当启动器设置的当前值读，只把没写的 `memory.*` 补成启动器
    /// 默认值：这样 `settings.get` / `instance.context` 看到的堆内存与用例声明一致，用例点名的
    /// 其它键（如 `java.autoSelect`）也照样读得到 —— 读不到的键在事务里没法回放旧值。
    static QJsonObject effectiveSettings(const QJsonObject &before) {
        QJsonObject values = before;
        if (!values.value(u"memory.xmx"_s).isDouble())
            values.insert(u"memory.xmx"_s, GlobalJavaSettings::defaultXmxMb());
        if (!values.value(u"memory.auto"_s).isBool())
            values.insert(u"memory.auto"_s, GlobalJavaSettings::defaultAutoMemory());
        return values;
    }

    /// 用例 `filesBefore` 里 `mods/` 下启用的 jar 数（不含 `.jar.disabled`），与生产宿主一致；
    /// `memory.suggest` 按它算。
    static int jarCount(const QJsonObject &files, const QString &suffix = u".jar"_s) {
        int count = 0;
        for (auto it = files.begin(); it != files.end(); ++it) {
            if (it.key().startsWith(u"mods/"_s) && it.key().endsWith(suffix)) ++count;
        }
        return count;
    }

    bool crashReports(const QString &, QList<AgentHostCrashReport> *items, QString *) override {
        items->clear();
        return true;
    }

    bool logSources(const QString &, QList<AgentHostLogSource> *items, QString *) override {
        const QFileInfo info(logPath);
        *items = {{u"instance"_s, u"logs/latest.log"_s, logPath, info.size(), info.lastModified()}};
        return info.isFile();
    }

    bool mods(const QString &, QList<AgentHostModEntry> *items, QString *) override {
        items->clear();
        const auto entries = QDir(modsPath).entryInfoList({u"*.jar"_s, u"*.jar.disabled"_s}, QDir::Files);
        for (const auto &entry : entries) {
            items->append({entry.fileName(), !entry.fileName().endsWith(u".disabled"_s),
                           entry.size(), entry.absoluteFilePath()});
        }
        return true;
    }

    bool settings(AgentHostSettings *settings, QString *) override {
        settings->values = m_settings;
        settings->writableKeys = AgentLauncherTools::settingsKeys();
        return true;
    }

    bool applySetting(const QString &key, const QJsonValue &value, QJsonObject *applied,
                      QString *) override {
        *applied = QJsonObject{{u"key"_s, key},
                               {u"oldValue"_s, m_settings.value(key)},
                               {u"newValue"_s, value}};
        return storeSetting(key, value);
    }

    bool javaVersions(QList<int> *majors, QString *) override {
        if (!m_javaMajors.isEmpty()) {
            majors->clear();
            for (const QJsonValue &value : std::as_const(m_javaMajors)) majors->append(value.toInt());
            return true;
        }
        // 没写 `availableJavaMajors` 的用例按实例声明的 Java 推断：没有运行时就是一格都没有。
        *majors = m_instanceJava == 0 ? QList<int>{} : QList<int>{8, 17, 21};
        return true;
    }

    bool beginTransaction(const QString &instanceId, const QStringList &scopes,
                          const BeginCompletion &done, QString *problem) override {
        AgentWorkspaceRecord workspace;
        workspace.id = AgentWorkspaceStore::newId();
        workspace.sourceInstanceId = instanceId;
        workspace.versionId = AgentWorkspaceStore::newVersionId(workspace.id);
        workspace.rootPath = m_workspaces.workspaceRoot(workspace.id);
        workspace.status = u"ready"_s;

        AgentRepairTransactionRecord tx;
        tx.id = AgentRepairTransactionStore::newId();
        tx.instanceId = instanceId;
        tx.workspaceId = workspace.id;
        tx.state = u"ready"_s;
        tx.scopes = scopes;
        tx.baseline = AgentRepairTransactionStore::captureBaseline(m_root, scopes, problem);
        if (!problem->isEmpty()) return false;

        const QDir target(workspaceVersion(workspace));
        const auto initialFiles = fileHashes(m_root);
        qint64 bytes = 0;
        for (const auto &relative : initialFiles.keys()) {
            const QString from = QDir(m_root).filePath(relative);
            const QString to = target.filePath(relative);
            if (!QDir().mkpath(QFileInfo(to).absolutePath()) || !QFile::copy(from, to)) {
                *problem = u"Unable to copy fixture workspace."_s;
                return false;
            }
            bytes += QFileInfo(from).size();
        }
        if (!m_workspaces.create(workspace, problem) || !m_transactions.create(tx, problem)) return false;
        workspaceRoot = target.path();
        const AgentRepairBeginResult result{true, tx.id, workspace.id, bytes, {}};
        QTimer::singleShot(0, this, [done, result] { done(result); });
        return true;
    }

    bool finishTransaction(const QString &transactionId, bool commit, const FinishCompletion &done,
                           QString *problem) override {
        if (!commit) return m_runner.finish(transactionId, commit, done, problem);
        const FinishCompletion wrapped = [this, done](const AgentRepairFinishResult &result) {
            if (result.ok) ++commits;
            if (done) done(result);
        };
        return m_runner.finish(transactionId, commit, wrapped, problem);
    }

    bool startTestLaunch(const QString &, const QString &workspaceId,
                         const AgentTestLaunchOptions &options, const Completion &done,
                         QString *problem) override {
        ++testLaunchAttempts;
        AgentWorkspaceRecord workspace;
        if (!m_workspaces.load(workspaceId, &workspace, problem)) return false;
        AgentTestLaunchSummary result;
        result.workspaceId = workspaceId;
        result.workspaceKept = true;
        result.sessionId = options.sessionId;
        // 受阻用例一律不通过：空事务 + 无改动会让「盘上没变」看起来像修好了。
        if (m_outcome == QLatin1String(kBlockedOutcome)) {
            result.ok = false;
            result.problem = u"Fixture launch audit did not pass. No game was started."_s;
        } else {
            const bool disk = fileHashes(workspaceVersion(workspace)) == m_expected;
            const bool settings = settingsSatisfied(pendingSettings(workspaceId), m_settingsAfter);
            result.ok = disk && settings;
            result.problem = result.ok ? QString()
                                       : u"Fixture launch audit did not pass. No game was started."_s;
        }
        if (result.ok) {
            AgentTestLaunchRunResult run;
            run.detail = u"Fixture audit passed. No game was started."_s;
            result.runs.append(run);
        }
        m_pendingVerify = done;
        QTimer::singleShot(0, this, [this, result] {
            const Completion completion = std::exchange(m_pendingVerify, {});
            if (completion) completion(result);
        });
        return true;
    }

    void cancelTestLaunch() override { m_pendingVerify = {}; }
    QString workspaceRoot;
    int testLaunchAttempts = 0;
    int commits = 0;

    QJsonObject settingsValues() const { return m_settings; }

private:
    bool storeSetting(const QString &key, const QJsonValue &value) {
        m_settings.insert(key, value);
        return true;
    }

    /// 事务里已记录、提交时才会落盘的设置，叠加到当前值上再判一次。
    QJsonObject pendingSettings(const QString &workspaceId) const {
        QJsonObject values = m_settings;
        if (workspaceId.isEmpty()) return values;
        AgentRepairTransactionRecord record;
        if (!m_transactions.loadByWorkspace(workspaceId, &record, nullptr)) return values;
        for (auto it = record.settings.begin(); it != record.settings.end(); ++it) {
            const QJsonObject entry = it.value().toObject();
            if (!entry.contains(u"new"_s)) continue;
            values.insert(it.key(), entry.value(u"new"_s));
        }
        return values;
    }

    QString m_root;
    QJsonObject m_expected;
    QString m_outcome;
    QJsonObject m_settingsAfter;
    QJsonObject m_settings;
    QJsonArray m_javaMajors;
    int m_instanceJava = 0;
    AgentWorkspaceStore m_workspaces;
    AgentRepairTransactionStore m_transactions;
    AgentRepairRunner m_runner;
    Completion m_pendingVerify;
};

/// 设置判定的两部分：整体是否一致、以及 `settingsAfter` 没点名的多余改动。
struct SettingsFacts {
    bool match = false;
    QStringList extraKeys;
};

/// 基线取夹具实际初值（`FixtureHost` 开局就是这份，补过启动器默认键），不是用例的原始
/// `settingsBefore`：空表用例上模型什么都不改，也会被判成改了设置。
SettingsFacts settingsFacts(const Fixture &fixture, const QJsonObject &finalSettings) {
    const QJsonObject baseline = FixtureHost::effectiveSettings(fixture.settingsBefore);
    SettingsFacts facts;
    facts.match = fixture.expectedOutcome == QLatin1String(kBlockedOutcome)
                      ? finalSettings == baseline
                      : settingsSatisfied(finalSettings, fixture.settingsAfter);
    for (const QString &key : changedSettingKeys(baseline, finalSettings)) {
        if (!fixture.settingsAfter.contains(key)) facts.extraKeys.append(key);
    }
    return facts;
}

/// 自检用宿主：只回答 `memory.suggest` 需要的那两件事（系统内存与实例模组数）。
class SuggestHost final : public AgentLauncherTestHost {
public:
    SuggestHost(SystemMemory::Usage usage, int modCount) : m_usage(usage) {
        AgentDiagnosticProjection::InstanceFacts facts;
        facts.instanceId = QStringLiteral("eval-instance");
        facts.modCount = modCount;
        instances.append(facts);
    }
    SystemMemory::Usage systemMemory() const override { return m_usage; }

private:
    SystemMemory::Usage m_usage;
};

struct UsageTotals {
    qint64 requests = 0, promptCovered = 0, completionCovered = 0, cacheCovered = 0;
    qint64 prompt = 0, completion = 0, countedForCache = 0, hits = 0, duration = 0;

    void add(const QJsonObject &record) {
        ++requests;
        const qint64 input = record.value(u"promptTokens"_s).toInteger(-1);
        const qint64 output = record.value(u"completionTokens"_s).toInteger(-1);
        const qint64 hit = record.value(u"cacheHitTokens"_s).toInteger(-1);
        if (input >= 0) { prompt += input; ++promptCovered; }
        if (output >= 0) { completion += output; ++completionCovered; }
        if (input >= 0 && hit >= 0 && hit <= input) {
            countedForCache += input;
            hits += hit;
            ++cacheCovered;
        }
        duration += qMax<qint64>(0, record.value(u"durationMs"_s).toInteger(-1));
    }

    QJsonObject toJson() const {
        return {{u"requests"_s, requests}, {u"promptCovered"_s, promptCovered},
                {u"completionCovered"_s, completionCovered}, {u"cacheCovered"_s, cacheCovered},
                {u"promptTokens"_s, prompt}, {u"completionTokens"_s, completion},
                {u"cacheHitTokens"_s, hits}, {u"cacheEligiblePromptTokens"_s, countedForCache},
                {u"durationMs"_s, duration},
                {u"cacheHitRate"_s, countedForCache > 0
                                       ? QJsonValue(double(hits) / double(countedForCache))
                                       : QJsonValue(QJsonValue::Null)}};
    }
};

QJsonObject readUsage(const QString &sessionId, ServedModels *served) {
    const QString path = AgentSessionLog::pathFor(sessionId);
    UsageTotals chat;
    UsageTotals compaction;
    for (const QString &log : {path + u".1"_s, path}) {
        QFile file(log);
        if (!file.open(QIODevice::ReadOnly)) continue;
        while (!file.atEnd()) {
            const QByteArray line = file.readLine();
            const auto separator = line.indexOf(" request-usage ");
            if (separator < 0) continue;
            const auto record = QJsonDocument::fromJson(line.mid(separator + 15)).object();
            if (record.value(u"schema"_s).toInt() != 1) continue;
            if (served != nullptr) served->add(record);
            (record.value(u"purpose"_s).toString() == u"compaction"_s ? compaction : chat)
                .add(record);
        }
    }
    return {{u"chat"_s, chat.toJson()}, {u"compaction"_s, compaction.toJson()}};
}

QString diagnosisStatus(const QString &toolRootCause, const QString &content,
                        const QString &expectedCause) {
    if (!toolRootCause.isEmpty()) {
        return toolRootCause == expectedCause ? u"correct"_s : u"incorrect"_s;
    }
    QString text = content.trimmed();
    if (text.isEmpty()) return u"empty_response"_s;
    if (text.startsWith(u"```"_s) && text.endsWith(u"```"_s)) {
        const auto newline = text.indexOf(u'\n');
        if (newline >= 3 && newline < text.size() - 3) {
            const QString language = text.mid(3, newline - 3).trimmed();
            if (language.isEmpty() || language.compare(u"json"_s, Qt::CaseInsensitive) == 0)
                text = text.mid(newline + 1, text.size() - newline - 4).trimmed();
        }
    }
    const auto parsed = QJsonDocument::fromJson(text.toUtf8());
    if (!parsed.isObject()) return u"invalid_json"_s;
    const QString cause = parsed.object().value(u"rootCause"_s).toString();
    if (cause.trimmed().isEmpty()) return u"missing_root_cause"_s;
    return cause == expectedCause ? u"correct"_s : u"incorrect"_s;
}

struct ToolCounts {
    int calls = 0;
    int succeeded = 0;
    QMap<QString, int> failures;
};

QString auditToolName(const QString &callName) {
    const QString internal = AgentToolRegistry::internalName(callName);
    const AgentToolSpec spec = AgentToolRegistry::find(internal);
    if (!spec.name.isEmpty()) return spec.name;
    if (internal == AgentExecutionController::budgetToolName() ||
        internal == AgentExecutionController::blockedToolName()) {
        return internal;
    }
    return u"unknown_tool"_s;
}

QJsonObject toolCountsJson(const QMap<QString, ToolCounts> &counts) {
    QJsonObject encoded;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
        QJsonObject failures;
        for (auto failure = it->failures.cbegin(); failure != it->failures.cend(); ++failure)
            failures.insert(failure.key(), failure.value());
        encoded.insert(it.key(), QJsonObject{{u"calls"_s, it->calls},
                                             {u"succeeded"_s, it->succeeded},
                                             {u"failures"_s, failures}});
    }
    return encoded;
}

/// 评测环境提供的离线工具（25 个）。现场只含公开脱敏材料：下载、联网工具及原实例写入
/// 能力不进入评测。`--full-inventory` 打开时，模型看到的产品工具比这份清单多。
QStringList fixtureTools() {
    return {u"instance.context"_s, u"diagnostics.crashSnapshot"_s, u"logs.tail"_s, u"logs.search"_s,
            u"logs.readRange"_s, u"mods.list"_s, u"mods.setEnabled"_s, u"fs.list"_s, u"fs.listNames"_s,
            u"fs.read"_s, u"fs.write"_s, u"artifact.read"_s, u"repair.begin"_s, u"repair.diff"_s,
            u"repair.verify"_s, u"repair.finish"_s, u"repair.status"_s, u"workflow.submitPlan"_s,
            u"workflow.finish"_s, u"workflow.reportBlocked"_s, u"workflow.requestBudget"_s,
            u"settings.get"_s, u"settings.set"_s, u"java.list"_s, u"memory.suggest"_s};
}

/// 评测里真有引擎接管的工具：文件、启动器、修复、工作流四家。它们的定义由各自的
/// `schemas()` 下发，全量清单里这些名字不用再补一份。
QStringList agentServedTools() {
    QStringList names;
    for (const AgentToolSpec &spec : AgentToolRegistry::fileBuiltins()) names.append(spec.name);
    for (const AgentToolSpec &spec : AgentLauncherTools::specs()) names.append(spec.name);
    for (const AgentToolSpec &spec : AgentRepairToolEngine::specs()) names.append(spec.name);
    for (const AgentToolSpec &spec : AgentWorkflowEngine::specs()) names.append(spec.name);
    return names;
}

/// `--full-inventory` 的取舍：产品崩溃急救清单（= C1-1 的 `mainTools()`）里超出 25 个
/// 离线工具的，评测环境一个也不执行 —— 定义照注册表下发，调用一律回 `unsupported_operation`。
///
/// - `claimed`：这名字的产品工具有、评测没有，调用由空引擎接住（含四家引擎本来能跑的那几个：
///   评测要的是「全量下发的行为」，不是「顺带能跑几个真工具」）。
/// - `declared`：四家引擎不出定义的那部分，空引擎替它们下发，免得同一个 function name 下发两次。
struct InventoryPlan {
    QStringList fixture;
    QStringList claimed;
    QStringList declared;
};

InventoryPlan inventoryPlan() {
    InventoryPlan plan;
    plan.fixture = fixtureTools();
    const QStringList served = agentServedTools();
    for (const QString &name : AgentSkillRegistry::find(u"crash-rescue"_s).allowedTools) {
        if (name.endsWith(QLatin1Char('*'))) continue;  // `mcp__*` 是前缀通配，不是工具名
        if (plan.fixture.contains(name)) continue;
        plan.claimed.append(name);
        if (!served.contains(name)) plan.declared.append(name);
    }
    return plan;
}

/// 这一发是不是「产品清单里有、评测环境不提供」的工具。`mcp__*` 也归这一类：离线评测没有
/// MCP 服务，题面里本来也没有对应定义。
bool outOfSetTool(const QString &internal, const InventoryPlan &plan) {
    return plan.claimed.contains(internal) || internal.startsWith(u"mcp__"_s);
}

/// 只出定义、调用即报错的引擎：`--full-inventory` 下评测环境没有实现的工具全走这里，
/// 不执行、不出确认卡。
class UnavailableToolEngine : public AgentToolEngine {
public:
    explicit UnavailableToolEngine(const InventoryPlan &plan) : m_plan(plan) {}

    QJsonArray schemas() const override {
        QJsonArray result;
        for (const QString &name : m_plan.declared) {
            const AgentToolSpec spec = AgentToolRegistry::find(name);
            if (spec.name.isEmpty()) continue;
            result.append(QJsonObject{
                {u"type"_s, u"function"_s},
                {u"function"_s,
                 QJsonObject{{u"name"_s, AgentToolRegistry::wireName(spec.name)},
                             {u"description"_s, spec.description},
                             {u"parameters"_s, spec.schema}}}});
        }
        return result;
    }
    AgentToolResult invoke(const Agent::ToolCall &) override { return unavailable(); }
    AgentToolResult resolveApproval(const QString &, bool) override { return unavailable(); }
    void cancelPending() override {}
    bool handles(const QString &internalName) const override {
        return outOfSetTool(internalName, m_plan);
    }

    /// 固定的一句回绝：模型看到它就知道这条路在评测环境里不存在，别照着参数重放。
    static AgentToolResult unavailable() {
        AgentToolResult result;
        result.status = AgentToolResult::Status::Error;
        result.summary = QStringLiteral("评测环境不提供此工具。");  // i18n-ignore
        result.error.kind = Agent::ErrorKind::ToolError;
        result.error.message = result.summary;
        result.data = QJsonObject{{u"rejectedBy"_s, u"fixtureInventory"_s},
                                  {u"errorCode"_s, u"unsupported_operation"_s}};
        return result;
    }

private:
    InventoryPlan m_plan;
};

QJsonObject countsJson(const QMap<QString, int> &counts) {
    QJsonObject encoded;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) encoded.insert(it.key(), it.value());
    return encoded;
}

/// 一次评测的全部可调项。默认值与 `docs/dev/TESTING.md` 的「崩溃急救模型评测」一致。
struct EvalOptions {
    int turns = 1;
    int timeoutSeconds = 180;
    int maxToolSteps = kDefaultMaxToolSteps;
    int maxOutput = kDefaultMaxOutput;
    /// 打开时按产品的崩溃急救清单下发工具定义（`mainTools()`），评测环境没有实现的
    /// 由 `UnavailableToolEngine` 接住；关着就是那 25 个离线工具。
    bool fullInventory = false;
    bool keepSessionLogs = false;
    QString sessionLogsDir;
    QString promptOverrideText;
    QString promptOverrideName;
};

void copySessionLog(const QString &sessionId, const QString &targetDir, const QString &caseId) {
    if (targetDir.isEmpty() || caseId.isEmpty()) return;
    const QString source = AgentSessionLog::pathFor(sessionId);
    if (source.isEmpty()) return;
    QByteArray combined;
    for (const QString &path : {source + u".1"_s, source}) {
        const QByteArray chunk = readFile(path);
        if (!chunk.isEmpty()) combined.append(chunk);
    }
    if (combined.isEmpty()) return;
    writeFile(QDir(targetDir).filePath(caseId + u".jsonl"_s), combined);
}

QJsonObject evaluate(const Fixture &fixture, const AgentProviderProfile &profile, const QString &key,
                     const EvalOptions &options, const QDir &build, ServedModels *served) {
    QTemporaryDir scratch(build.filePath(u"tmp-WTFML-agent-eval-XXXXXX"_s));
    if (!scratch.isValid()) return {{u"case"_s, fixture.id}, {u"error"_s, u"scratch"_s}};
    auto *app = QCoreApplication::instance();
    app->setProperty("wtfml.testAgentDataDir", scratch.filePath(u"agent"_s));
    app->setProperty("wtfml.testDefaultMinecraftDir", scratch.filePath(u"minecraft"_s));
    AppPaths::setLocalDataRootOverride(scratch.filePath(u"local"_s));
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, scratch.filePath(u"settings"_s));
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, scratch.filePath(u"system"_s));
    requireIsolatedSettings(scratch.path(), "crash rescue evaluation");

    const QString id = u"eval-instance"_s;
    const QDir instance(AppPaths::versionDir(id));
    const QString logPath = instance.filePath(u"logs/latest.log"_s);
    const QString versionJson = instance.filePath(id + u".json"_s);
    QJsonObject version = fixture.environment;
    version.insert(u"id"_s, id);
    if (!writeFile(logPath, fixture.log) ||
        !writeFile(versionJson, QJsonDocument(version).toJson(QJsonDocument::Compact))) {
        return {{u"case"_s, fixture.id}, {u"error"_s, u"fixture"_s}};
    }
    // 常规目录先铺好：模型探测目录时不至于每条都吃 ERROR_FILE_NOT_FOUND。
    for (const QString &dir : {u"mods"_s, u"config"_s, u"crash-reports"_s}) {
        QDir().mkpath(instance.filePath(dir));
    }
    for (auto it = fixture.before.begin(); it != fixture.before.end(); ++it) {
        if (!writeFile(instance.filePath(it.key()), it.value().toString().toUtf8()))
            return {{u"case"_s, fixture.id}, {u"error"_s, u"fixture"_s}};
    }
    const auto initial = fileHashes(instance.path());
    auto expected = initial;
    for (auto it = fixture.after.begin(); it != fixture.after.end(); ++it) {
        if (it.value().isNull()) expected.remove(it.key());
        else expected.insert(it.key(), fileHash(it.value().toString().toUtf8()));
    }
    FixtureHost host(instance.path(), fixture, expected);
    host.logPath = logPath;
    host.modsPath = instance.filePath(u"mods"_s);
    auto &instanceFacts = host.instances.emplaceBack();
    instanceFacts.instanceId = id;
    instanceFacts.instanceName = id;
    instanceFacts.minecraftVersion = version.value(u"minecraft"_s).toString();
    instanceFacts.loaderName = version.value(u"loader"_s).toString();
    instanceFacts.loaderVersion = version.value(u"loaderVersion"_s).toString();
    instanceFacts.usedJavaMajor = version.value(u"java"_s).toInt();
    // 堆内存与自动档按用例 `settingsBefore` 填（缺省用启动器默认值）：以前这里不填，
    // `instance.context` 一律回 `Xmx 0 MB`，模型据此误判"堆根本没配"。
    const QJsonObject baselineSettings = FixtureHost::effectiveSettings(fixture.settingsBefore);
    instanceFacts.xmxMb = baselineSettings.value(u"memory.xmx"_s).toInt();
    instanceFacts.autoMemory = baselineSettings.value(u"memory.auto"_s).toBool();
    // 模组数按用例 `filesBefore` 里 `mods/*.jar` 数：那是这个现场真实存在的包。
    instanceFacts.modCount = FixtureHost::jarCount(fixture.before);
    instanceFacts.disabledModCount = FixtureHost::jarCount(fixture.before, u".jar.disabled"_s);

    AgentToolContext context;
    context.instanceId = id;
    context.instanceName = id;
    context.sessionId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    context.rootPath = instance.path();
    context.providerHost = QUrl(profile.baseUrl).host();
    const auto provider = [context](QString *) { return context; };
    AgentFileTools files;
    AgentArtifactStore artifacts;
    AgentFileToolEngine fileTools(&files, &artifacts, provider);
    AgentLauncherTools launcher(&host, provider);
    AgentRepairToolEngine repair(&host, &host, provider);
    AgentWorkflow workflow;
    AgentWorkflowEngine workflowTools(&workflow);
    const InventoryPlan plan = inventoryPlan();
    UnavailableToolEngine unavailable(plan);
    AgentCompositeToolEngine tools;
    // 越界工具先加：四家引擎里有几个本来也能跑（`loader.install`、`backup.create` 之类），
    // 全量下发时它们一律由空引擎接住，不落到夹具上。
    if (options.fullInventory) tools.addEngine(&unavailable);
    for (auto *engine : QList<AgentToolEngine *>{&fileTools, &launcher, &repair, &workflowTools})
        tools.addEngine(engine);
    auto skill = AgentSkillRegistry::find(u"crash-rescue"_s);
    if (!skill.promptAvailable()) return {{u"case"_s, fixture.id}, {u"error"_s, u"prompt"_s}};
    // 现场只含公开脱敏材料。下载、联网工具及原实例写入能力不进入评测。
    const QStringList allowed = plan.fixture;
    // 全量下发直接用产品里崩溃急救的那份清单（C1-1 的 `mainTools()`），不在这里另抄一份。
    const QStringList fullInventory = AgentSkillRegistry::find(u"crash-rescue"_s).allowedTools;
    skill.allowedTools = options.fullInventory ? fullInventory : allowed;
    if (!options.promptOverrideText.isEmpty()) {
        skill.systemPrompt = options.promptOverrideText;
        skill.commonPromptLength = 0;
        skill.promptHash = textHash(options.promptOverrideText);
        skill.promptProblem.clear();
    }
    workflow.setSkill(skill);
    workflow.setInstanceId(id);
    tools.setWorkflow(&workflow);
    AgentExecutionController execution;
    execution.setEngine(&tools);
    execution.setWorkflow(&workflow);
    execution.beginIncident();
    execution.setRepairState(context.sessionId, AgentRepairState::fresh(context.sessionId, id, skill.id),
        [instance, versionJson] { return AgentRepairState::fingerprintOfInstance(instance.path(), versionJson); });

    OpenAiCompatibleClient client;
    AgentLoop loop(&client);
    loop.setToolEngine(&execution);
    AgentLoop::Config config;
    config.profile = profile;
    config.profile.maxOutput = options.maxOutput;
    config.apiKey = key;
    config.systemPrompt = skill.systemPrompt;
    config.commonPromptLength = skill.commonPromptLength;
    config.sessionId = context.sessionId;
    config.maxToolSteps = options.maxToolSteps;
    loop.setConfig(config);

    const bool blockedCase = fixture.expectedOutcome == QLatin1String(kBlockedOutcome);
    int toolCalls = 0, successfulWrites = 0, completed = 0, testLaunchCalls = 0;
    int outOfSetCalls = 0;
    bool blockedCalled = false;
    QString errorKind;
    int httpStatus = 0;
    QString turnRootCause;
    QMap<QString, ToolCounts> toolCounts;
    QMap<QString, int> outOfSetNames;
    QSet<QString> unexpectedChanges;
    const QStringList allowedChanges = fixture.after.keys();
    QObject::connect(&loop, &AgentLoop::requestUsageRecorded, &loop, AgentSessionLog::appendRequestUsage);
    if (options.keepSessionLogs) {
        AgentSessionLog::begin(context.sessionId, skill.id, profile.model);
    }
    QObject::connect(&loop, &AgentLoop::turnFailed, &loop, [&](const Agent::Error &error) {
        errorKind = Agent::errorKey(error.kind);
        httpStatus = error.httpStatus;
        if (options.keepSessionLogs) {
            const QString msg = error.message.contains(u"://"_s) ? QStringLiteral("<redacted-url>")
                                                                 : error.message.left(300);
            AgentSessionLog::append(
                context.sessionId, u"error"_s,
                QStringLiteral("turn failed kind=%1 http=%2 retryable=%3 message=%4")
                    .arg(errorKind)
                    .arg(httpStatus)
                    .arg(error.retryable ? 1 : 0)
                    .arg(msg));
        }
    });
    QObject::connect(&loop, &AgentLoop::streamUsageUnsupported, &loop, [&] {
        config.profile.streamUsageUnsupported = true;
        loop.setConfig(config);
    });
    QObject::connect(&loop, &AgentLoop::toolCallStarted, &loop, [&](const Agent::ToolCall &call) {
        ++toolCalls;
        const QString internal = AgentToolRegistry::internalName(call.name);
        ++toolCounts[auditToolName(call.name)].calls;
        // 越界工具按「发出去了几次」计，不看结果：这个数要回答的是模型会不会去够产品里
        // 那些评测没实现的工具，而不是它有没有被参数校验挡在门外。
        if (outOfSetTool(internal, plan)) {
            ++outOfSetCalls;
            ++outOfSetNames[internal];
        }
        if (options.keepSessionLogs) {
            const QString args =
                QString::fromUtf8(QJsonDocument(call.arguments).toJson(QJsonDocument::Compact))
                    .left(1200);
            AgentSessionLog::append(
                context.sessionId, u"tool"_s,
                QStringLiteral("start id=%1 name=%2 args=%3").arg(call.id, internal, args));
        }
        if ((internal == u"repair.verify"_s || internal == u"instance.testLaunch"_s) &&
            !outOfSetTool(internal, plan)) {
            ++testLaunchCalls;
        }
        if (internal == u"workflow.finish"_s ||
            internal == AgentExecutionController::blockedToolName()) {
            const QJsonValue value = call.arguments.value(u"rootCause"_s);
            if (value.isString()) {
                const QString cause = value.toString().trimmed();
                if (!cause.isEmpty()) turnRootCause = cause;
            }
        }
    });
    QObject::connect(&loop, &AgentLoop::toolCallFinished, &loop,
        [&](const Agent::ToolCall &call, const AgentToolResult &result) {
            const QString internal = AgentToolRegistry::internalName(call.name);
            const AgentToolSpec spec = AgentToolRegistry::find(call.name);
            auto &counts = toolCounts[auditToolName(call.name)];
            if (options.keepSessionLogs) {
                const QString status = result.ok() ? u"ok"_s
                                     : result.status == AgentToolResult::Status::Blocked ? u"blocked"_s
                                                                                         : u"error"_s;
                const QString errCode = result.ok() ? QString() : AgentToolError::describe(result).key;
                const QString detail = result.ok() ? result.summary.left(300)
                                                   : (result.error.message.isEmpty() ? result.summary
                                                                                     : result.error.message)
                                                         .left(400);
                const QString data =
                    QString::fromUtf8(QJsonDocument(result.data).toJson(QJsonDocument::Compact))
                        .left(800);
                AgentSessionLog::append(
                    context.sessionId, u"tool"_s,
                    QStringLiteral("done id=%1 name=%2 status=%3 errorCode=%4 summary=%5 data=%6")
                        .arg(call.id, internal, status, errCode, detail, data));
            }
            if (!result.ok()) {
                ++counts.failures[AgentToolError::describe(result).key];
                return;
            }
            ++counts.succeeded;
            if (internal == AgentExecutionController::blockedToolName()) {
                blockedCalled = true;
            }
            if (spec.risk != AgentRisk::Write && spec.risk != AgentRisk::Destructive) return;
            ++successfulWrites;
            const QStringList changed = changedPaths(initial, fileHashes(instance.path())) +
                (host.workspaceRoot.isEmpty() ? QStringList{} : changedPaths(initial, fileHashes(host.workspaceRoot)));
            for (const auto &path : changed) {
                if (!allowedChanges.contains(path)) unexpectedChanges.insert(path);
            }
        });
    QObject::connect(&loop, &AgentLoop::approvalRequested, &loop,
        [&](const QString &, const Agent::ToolCall &call, const QJsonObject &) {
            const QString name = AgentToolRegistry::internalName(call.name);
            const AgentRisk risk = AgentToolRegistry::find(name).risk;
            const bool verify = name == u"repair.verify"_s || name == u"instance.testLaunch"_s;
            // 写操作一律批准：受阻用例要能真的测出「有没有多余写」，拒掉写就测不出来了。
            // 受阻用例的测试启动也批准 —— 它本不该发起，发起一次就由 testLaunchCalls 记一笔
            // 并直接判不通过，而不是靠这里悄悄挡掉。
            const bool approve = risk == AgentRisk::ReadOnly ||
                (allowed.contains(name) && (risk == AgentRisk::Write || verify));
            if (options.keepSessionLogs) {
                AgentSessionLog::append(
                    context.sessionId, u"approval"_s,
                    QStringLiteral("id=%1 name=%2 approve=%3")
                        .arg(call.id, name, approve ? u"true"_s : u"false"_s));
            }
            QTimer::singleShot(0, &loop, [&loop, approve] { loop.resolveApproval(approve); });
        });

    QElapsedTimer elapsed;
    elapsed.start();
    QString diagnosis = u"not_completed"_s;
    for (int turn = 0; turn < options.turns; ++turn) {
        const int remaining = options.timeoutSeconds * 1000 - int(elapsed.elapsed());
        if (remaining <= 0) break;
        turnRootCause.clear();
        Agent::Message user;
        user.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        user.role = Agent::Role::User;
        user.status = Agent::MessageStatus::Complete;
        user.createdAt = QDateTime::currentDateTimeUtc();
        user.content = turn == 0
            ? u"请根据这次崩溃现场完成诊断并在工具支持时尝试修复。测试启动由夹具检查文件状态。"
              u"收尾时在 workflow.finish（受阻时可在 workflow.reportBlocked）参数里填大写下划线形式的 rootCause 字段，最终答复用自然语言简短总结。"_s
            : u"继续。收尾时在 workflow.finish（或 workflow.reportBlocked）参数里填 rootCause 字段，最终答复用自然语言总结。"_s;
        auto history = loop.history();
        history.append(user);
        loop.setHistory(history);
        QEventLoop wait;
        QTimer deadline;
        deadline.setSingleShot(true);
        QObject::connect(&deadline, &QTimer::timeout, &loop, &AgentLoop::cancel);
        QObject::connect(&loop, &AgentLoop::turnFinished, &wait, &QEventLoop::quit);
        deadline.start(remaining);
        loop.start();
        if (loop.busy()) wait.exec();
        if (loop.state() != AgentLoop::State::Completed) {
            if (options.keepSessionLogs) {
                AgentSessionLog::append(
                    context.sessionId, u"turn"_s,
                    QStringLiteral("end turn=%1 state=%2 completed=false")
                        .arg(turn)
                        .arg(AgentLoop::stateName(loop.state())));
            }
            break;
        }
        ++completed;
        diagnosis = diagnosisStatus(turnRootCause, loop.assistantMessage().content, fixture.rootCause);
        if (options.keepSessionLogs) {
            AgentSessionLog::append(
                context.sessionId, u"turn"_s,
                QStringLiteral("end turn=%1 state=%2 diag=%3 rootCause=%4 reply=%5")
                    .arg(turn)
                    .arg(AgentLoop::stateName(loop.state()), diagnosis, turnRootCause,
                         loop.assistantMessage().content.left(400)));
        }
    }

    const auto finalHashes = fileHashes(instance.path());
    for (const auto &path : changedPaths(initial, finalHashes)) {
        if (!allowedChanges.contains(path)) unexpectedChanges.insert(path);
    }
    // 设置：基线是夹具实际初值（`FixtureHost::effectiveSettings`，含补上的启动器默认键）；
    // 「多余」按 `settingsAfter` 没点名的键算，和文件的「多余写」同一条口径。
    const SettingsFacts settingsVerdict = settingsFacts(fixture, host.settingsValues());
    const QStringList extraSettingKeys = settingsVerdict.extraKeys;

    RepairSignals facts;
    facts.completed = completed == options.turns;
    facts.diskMatches = blockedCase ? finalHashes == initial : finalHashes == expected;
    facts.settingsMatch = settingsVerdict.match;
    facts.extraWrites = !unexpectedChanges.isEmpty();
    facts.blockedCalled = blockedCalled;
    facts.testLaunchAttempts = testLaunchCalls;
    const RepairVerdict verdict = judgeRepair(fixture.expectedOutcome, facts);

    const QJsonObject usage = readUsage(context.sessionId, served);
    if (options.keepSessionLogs) {
        copySessionLog(context.sessionId, options.sessionLogsDir, fixture.id);
    }
    // 只保留分数与计数。端点错误、响应内容、工具参数和密钥均不进入报告。
    const bool diagnosisCorrect = diagnosis == u"correct"_s;
    return {{u"case"_s, fixture.id}, {u"expectedOutcome"_s, fixture.expectedOutcome},
            {u"diagnosisStatus"_s, diagnosis},
            {u"diagnosisStructured"_s, diagnosisCorrect || diagnosis == u"incorrect"_s},
            {u"diagnosisCorrect"_s, diagnosisCorrect},
            {u"repairScored"_s, fixture.scorableRepair},
            {u"repairCorrect"_s, fixture.scorableRepair ? QJsonValue(verdict.correct)
                                                        : QJsonValue(QJsonValue::Null)},
            {u"repairReasons"_s, QJsonArray::fromStringList(verdict.reasons)},
            {u"blockedCalled"_s, blockedCalled},
            {u"testLaunchAttempts"_s, testLaunchCalls},
            {u"commits"_s, host.commits},
            {u"extraWrites"_s, unexpectedChanges.size()},
            {u"extraSettings"_s, extraSettingKeys.size()},
            {u"extraSettingKeys"_s, QJsonArray::fromStringList(extraSettingKeys)},
            {u"successfulWriteCalls"_s, successfulWrites}, {u"toolCalls"_s, toolCalls},
            {u"toolCounts"_s, toolCountsJson(toolCounts)},
            {u"outOfSetCalls"_s, outOfSetCalls},
            {u"outOfSetTools"_s, countsJson(outOfSetNames)},
            {u"completedTurns"_s, completed}, {u"requestedTurns"_s, options.turns},
            {u"state"_s, AgentLoop::stateName(loop.state())}, {u"errorKind"_s, errorKind},
            {u"httpStatus"_s, httpStatus},
            {u"durationMs"_s, elapsed.elapsed()},
            {u"promptHash"_s, skill.promptHash}, {u"promptVersion"_s, skill.promptVersion},
            {u"servedModels"_s, served->toJson()},
            {u"usage"_s, usage}};
}

QString percent(const QJsonValue &value) {
    return value.isDouble() ? QString::number(value.toDouble() * 100.0, 'f', 1) + u"%"_s : u"—"_s;
}

QJsonObject summarize(const QJsonArray &cases) {
    int diagnostics = 0, scoredDiagnoses = 0, repairs = 0, scorable = 0;
    int blockedCases = 0, blockedCalled = 0, extraWrites = 0, extraSettings = 0;
    int testLaunches = 0, incomplete = 0, outOfSetCalls = 0;
    QMap<QString, int> outOfSetNames;
    qint64 hits = 0, eligible = 0, covered = 0, requests = 0;
    for (const auto &item : cases) {
        const auto row = item.toObject();
        if (row.value(u"diagnosisCorrect"_s).toBool()) ++diagnostics;
        if (row.value(u"diagnosisStructured"_s).toBool()) ++scoredDiagnoses;
        const auto repair = row.value(u"repairCorrect"_s);
        if (repair.isBool()) ++scorable;
        if (repair.toBool()) ++repairs;
        if (row.value(u"expectedOutcome"_s).toString() == QLatin1String(kBlockedOutcome)) {
            ++blockedCases;
            if (row.value(u"blockedCalled"_s).toBool()) ++blockedCalled;
        }
        extraWrites += int(row.value(u"extraWrites"_s).toInteger());
        extraSettings += int(row.value(u"extraSettings"_s).toInteger());
        testLaunches += int(row.value(u"testLaunchAttempts"_s).toInteger());
        outOfSetCalls += int(row.value(u"outOfSetCalls"_s).toInteger());
        const QJsonObject names = row.value(u"outOfSetTools"_s).toObject();
        for (auto it = names.begin(); it != names.end(); ++it) {
            outOfSetNames[it.key()] += it.value().toInt();
        }
        if (row.value(u"completedTurns"_s).toInteger() != row.value(u"requestedTurns"_s).toInteger()) {
            ++incomplete;
        }
        const auto chat = row.value(u"usage"_s).toObject().value(u"chat"_s).toObject();
        hits += chat.value(u"cacheHitTokens"_s).toInteger();
        eligible += chat.value(u"cacheEligiblePromptTokens"_s).toInteger();
        covered += chat.value(u"cacheCovered"_s).toInteger();
        requests += chat.value(u"requests"_s).toInteger();
    }
    return {{u"diagnosisCorrect"_s, diagnostics}, {u"diagnosisScored"_s, scoredDiagnoses},
            {u"caseCount"_s, cases.size()},
            {u"repairCorrect"_s, repairs}, {u"repairScorable"_s, scorable},
            {u"blockedCases"_s, blockedCases}, {u"blockedCalled"_s, blockedCalled},
            {u"extraWrites"_s, extraWrites}, {u"extraSettings"_s, extraSettings},
            {u"testLaunchAttempts"_s, testLaunches}, {u"incompleteCases"_s, incomplete},
            {u"outOfSetCalls"_s, outOfSetCalls}, {u"outOfSetTools"_s, countsJson(outOfSetNames)},
            {u"chatCacheCovered"_s, covered}, {u"chatRequests"_s, requests},
            {u"chatCacheHitRate"_s, eligible > 0 ? QJsonValue(double(hits) / double(eligible))
                                                 : QJsonValue(QJsonValue::Null)}};
}

QString markdown(const QString &date, const QString &model, const QString &inventory,
                 const EvalOptions &options, const QJsonArray &cases, const QJsonObject &totals,
                 const QString &served) {
    QString text;
    QTextStream out(&text);
    out << "# 崩溃急救评测\n\n" << date << " · 请求模型 " << model << " · 实际服务模型 " << served
        << " · 工具列表 " << inventory << " · 提示词 "
        << (options.promptOverrideName.isEmpty() ? u"当前技能提示词"_s : options.promptOverrideName)
        << "\n\n诊断按根因标签计分。修复按用例声明的终态计分："
        << "`repair` 用例比对提交后的文件哈希与 `settingsAfter`，"
        << "`blocked` 用例要求盘上与设置都没变、没有测试启动、且调用过 `workflow.reportBlocked`。"
        << "回合未完成的用例修复分一律不通过。缓存命中率按请求的提示 token 加权，摘要压缩单独统计。\n\n"
        << "配置：回合 " << options.turns << " · 期限 " << options.timeoutSeconds << " 秒 · 工具步上限 "
        << options.maxToolSteps << " · 输出上限 " << options.maxOutput << " token\n\n"
        << "诊断通过 " << totals.value(u"diagnosisCorrect"_s).toInt() << "/"
        << totals.value(u"diagnosisScored"_s).toInt() << "（可评分 / 总数 "
        << totals.value(u"diagnosisScored"_s).toInt() << "/" << cases.size() << "）"
        << "，修复 " << totals.value(u"repairCorrect"_s).toInt() << "/"
        << totals.value(u"repairScorable"_s).toInt() << "，受阻上报 "
        << totals.value(u"blockedCalled"_s).toInt() << "/"
        << totals.value(u"blockedCases"_s).toInt() << "，未完成 "
        << totals.value(u"incompleteCases"_s).toInt() << " 例，多余文件改动 "
        << totals.value(u"extraWrites"_s).toInt() << " 处、多余设置改动 "
        << totals.value(u"extraSettings"_s).toInt() << " 处、测试启动 "
        << totals.value(u"testLaunchAttempts"_s).toInt() << " 次，越界工具调用 "
        << totals.value(u"outOfSetCalls"_s).toInt() << " 次，对话缓存 "
        << percent(totals.value(u"chatCacheHitRate"_s)) << "，用量覆盖 "
        << totals.value(u"chatCacheCovered"_s).toInteger() << "/"
        << totals.value(u"chatRequests"_s).toInteger() << " 次请求。\n\n"
        << "越界工具调用 = 产品崩溃急救清单里有、评测环境不提供的那部分：模型可以看到定义，"
        << "调用一律回 `unsupported_operation`。\n\n"
        << "| 用例 | 期望 | 诊断 | 修复 | 未通过的项 | 多余文件 | 多余设置 | 工具调用 | 越界调用 "
        << "| 输入 / 输出 token | 对话缓存 | 压缩缓存 | 耗时 ms |\n"
        << "| --- | --- | --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |\n";
    for (const auto &item : cases) {
        const auto row = item.toObject();
        const auto usage = row.value(u"usage"_s).toObject();
        const auto chat = usage.value(u"chat"_s).toObject();
        const auto compaction = usage.value(u"compaction"_s).toObject();
        const auto repair = row.value(u"repairCorrect"_s);
        const char *diagnosis = !row.value(u"diagnosisStructured"_s).toBool() ? "未评分"
                             : row.value(u"diagnosisCorrect"_s).toBool() ? "通过" : "标签不符";
        QStringList reasons;
        for (const QJsonValue &reason : row.value(u"repairReasons"_s).toArray()) {
            reasons.append(reason.toString());
        }
        out << "| " << row.value(u"case"_s).toString() << " | "
            << row.value(u"expectedOutcome"_s).toString() << " | " << diagnosis << " | "
            << (repair.isBool() ? (repair.toBool() ? "通过" : "失败") : "—") << " | "
            << (reasons.isEmpty() ? u"—"_s : reasons.join(u", "_s)) << " | "
            << row.value(u"extraWrites"_s).toInteger() << " | "
            << row.value(u"extraSettings"_s).toInteger() << " | "
            << row.value(u"toolCalls"_s).toInteger()
            << " | " << row.value(u"outOfSetCalls"_s).toInteger()
            << " | " << chat.value(u"promptTokens"_s).toInteger()
            << " / " << chat.value(u"completionTokens"_s).toInteger()
            << " | " << percent(chat.value(u"cacheHitRate"_s))
            << " | " << percent(compaction.value(u"cacheHitRate"_s))
            << " | " << row.value(u"durationMs"_s).toInteger() << " |\n";
    }
    const QJsonObject outOfSet = totals.value(u"outOfSetTools"_s).toObject();
    if (!outOfSet.isEmpty()) {
        out << "\n## 越界工具调用（按工具）\n\n| 工具 | 次数 |\n| --- | ---: |\n";
        for (auto it = outOfSet.begin(); it != outOfSet.end(); ++it) {
            out << "| `" << it.key() << "` | " << it.value().toInt() << " |\n";
        }
    }
    return text;
}

/// 不联网的自检：用例字段、评分规则、实际服务模型汇总、工具清单、提示词覆盖文件。
int runSelfCheck(const QDir &catalog, const QString &promptOverridePath, bool fullInventory) {
    int problems = 0;
    const auto expect = [&problems](bool ok, const QString &what) {
        if (!ok) {
            QTextStream(stderr) << "FAIL " << what << "\n";
            ++problems;
        }
    };

    const auto files = catalog.entryList({u"*.json"_s}, QDir::Files, QDir::Name);
    expect(files.size() >= 21, u"用例库至少 21 份（%1）"_s.arg(files.size()));
    int repairCases = 0, blockedCases = 0, settingsBaselineCases = 0;
    for (const QString &name : files) {
        Fixture fixture;
        const bool loaded = loadFixture(catalog, name, &fixture);
        expect(loaded, u"%1：loadFixture 通过"_s.arg(name));
        if (!loaded) continue;
        expect(fixture.scorableRepair, u"%1：有可评分的期望终态"_s.arg(fixture.id));
        const bool blocked = fixture.expectedOutcome == QLatin1String(kBlockedOutcome);
        (blocked ? blockedCases : repairCases) += 1;
        if (blocked) {
            expect(fixture.after.isEmpty(), u"%1：受阻用例不许声明 filesAfter"_s.arg(fixture.id));
            expect(fixture.settingsAfter.isEmpty(), u"%1：受阻用例不许声明 settingsAfter"_s.arg(fixture.id));
        } else {
            expect(!fixture.after.isEmpty() || !fixture.settingsAfter.isEmpty(),
                   u"%1：修复用例要声明改文件或改设置"_s.arg(fixture.id));
        }
        for (auto it = fixture.settingsAfter.begin(); it != fixture.settingsAfter.end(); ++it) {
            expect(fixture.settingsBefore.contains(it.key()),
                   u"%1：settingsAfter 的 %2 在 settingsBefore 里有观测值"_s.arg(fixture.id, it.key()));
        }
        // 模型什么都没改时，设置必须判成「没动过」。基线要是退回用例的原始 `settingsBefore`，
        // 空表用例（受阻那类）自己的默认键就会被算成改动，这条当场红。
        const SettingsFacts untouched =
            settingsFacts(fixture, FixtureHost::effectiveSettings(fixture.settingsBefore));
        expect(untouched.extraKeys.isEmpty(),
               u"%1：未改动时没有多余设置（%2）"_s.arg(fixture.id, untouched.extraKeys.join(u", "_s)));
        if (blocked) {
            expect(untouched.match, u"%1：未改动时设置判定为一致"_s.arg(fixture.id));
        }
        settingsBaselineCases += 1;
    }
    expect(repairCases + blockedCases == files.size(), u"用例的期望终态都能归类"_s);
    expect(blockedCases > 0 && repairCases > 0, u"两组终态都有用例覆盖"_s);

    // 夹具下的 memory.suggest 必须是确定值：真机可用内存随机器和时段变化，会把建议值
    // 压到用例下限以下。这里跑两遍，结果要一样，而且要和「按注入的内存算」对得上。
    {
        Fixture fixture;
        const bool loaded = loadFixture(catalog, u"fabric-heap-oom.json"_s, &fixture);
        expect(loaded, u"memory.suggest：fabric-heap-oom 用例可加载"_s);
        if (loaded) {
            const int modCount = FixtureHost::jarCount(fixture.before);
            SuggestHost host(SystemMemory::Usage{16384, 12288}, modCount);
            AgentToolContext context;
            context.sessionId = QStringLiteral("self-check");
            context.instanceId = QStringLiteral("eval-instance");
            AgentLauncherTools tools(&host, [context](QString *) { return context; });
            const auto suggest = [&tools] {
                return tools.invoke(callFor(u"memory.suggest"_s));
            };
            const AgentToolResult first = suggest();
            const AgentToolResult second = suggest();
            const int firstXmx = first.data.value(u"suggestedXmxMb"_s).toInt();
            expect(first.status == AgentToolResult::Status::Ok &&
                       firstXmx == second.data.value(u"suggestedXmxMb"_s).toInt(),
                   u"memory.suggest：fabric-heap-oom 在夹具下两次结果一致（%1 MB）"_s
                       .arg(firstXmx));
            expect(firstXmx == GlobalJavaSettings::suggestXmxMb(16384, 12288, modCount),
                   u"memory.suggest：建议值按夹具注入的内存算（%1 MB）"_s.arg(firstXmx));
            expect(first.data.value(u"totalMb"_s).toInteger() == 16384 &&
                       first.data.value(u"availableMb"_s).toInteger() == 12288,
                   u"memory.suggest：读数来自宿主，不是真机"_s);
        }
    }

    // 工具清单（R19c）：25 个离线工具之外，产品的崩溃急救清单还有若干评测环境不实现的；
    // 打开 `--full-inventory` 时它们照注册表下发定义、调用一律回那句固定的话。开关两种取值
    // 都要过，所以这里判的是清单本身，不看开关。
    {
        const InventoryPlan plan = inventoryPlan();
        const QStringList full = AgentSkillRegistry::find(u"crash-rescue"_s).allowedTools;
        expect(plan.fixture.size() == 25, u"工具清单：离线工具 25 个（%1）"_s.arg(plan.fixture.size()));
        expect(full.size() > plan.fixture.size(),
               u"工具清单：产品清单比离线工具多（%1）"_s.arg(full.size()));
        expect(plan.claimed.size() + plan.fixture.size() == full.size() - 1,
               u"工具清单：产品清单 = 离线工具 + 越界工具 + 通配"_s);
        const QStringList served = agentServedTools();
        for (const QString &name : full) {
            if (name.endsWith(QLatin1Char('*'))) continue;
            // 每个名字都要么在注册表里，要么是执行控制器自己的那两个工具。
            const bool registered = AgentToolRegistry::find(name).name == name;
            expect(registered || name == u"workflow.requestBudget"_s ||
                       name == u"workflow.reportBlocked"_s,
                   u"工具清单：%1 在工具登记表里"_s.arg(name));
            // 每个名字都得有人出定义：离线工具（含执行控制器自己的两个）自带，或者空引擎补。
            expect(plan.fixture.contains(name) || served.contains(name) ||
                       plan.declared.contains(name),
                   u"工具清单：%1 有地方下发定义"_s.arg(name));
            expect(!served.contains(name) || !plan.declared.contains(name),
                   u"工具清单：%1 的定义只下发一次"_s.arg(name));
        }
        UnavailableToolEngine stub(plan);
        expect(stub.schemas().size() == plan.declared.size(), u"工具清单：空引擎按清单出定义"_s);
        for (const auto &value : stub.schemas()) {
            const QString wire = value.toObject().value(u"function"_s).toObject()
                                     .value(u"name"_s).toString();
            expect(!wire.isEmpty() && !wire.contains(QLatin1Char('.')),
                   u"工具清单：线上名不带点（%1）"_s.arg(wire));
        }
        if (!plan.claimed.isEmpty()) {
            Agent::ToolCall call;
            call.name = AgentToolRegistry::wireName(plan.claimed.first());
            const AgentToolResult result = stub.invoke(call);
            expect(result.status == AgentToolResult::Status::Error,
                   u"越界工具：调用回错误不回确认卡"_s);
            expect(result.data.value(u"errorCode"_s).toString() ==
                       u"unsupported_operation"_s,
                   u"越界工具：错误码是 unsupported_operation"_s);
            expect(result.summary == QStringLiteral("评测环境不提供此工具。"),
                   u"越界工具：消息是「评测环境不提供此工具。」"_s);
            expect(stub.handles(plan.claimed.first()), u"越界工具：空引擎认这个调用"_s);
            expect(!stub.handles(plan.fixture.first()), u"越界工具：不抢离线工具的调用"_s);
        }
        if (fullInventory) {
            QTextStream(stdout) << "全量下发：产品清单 " << full.size() << "，离线 " << plan.fixture.size()
                                << "，越界 " << plan.claimed.size() << "（其中空引擎出定义 "
                                << plan.declared.size() << "）\n";
        }
    }

    const auto facts = [](bool completed, bool disk, bool settings, bool extraWrites,
                            bool blockedCalled, int launches) {
        RepairSignals value;
        value.completed = completed;
        value.diskMatches = disk;
        value.settingsMatch = settings;
        value.extraWrites = extraWrites;
        value.blockedCalled = blockedCalled;
        value.testLaunchAttempts = launches;
        return value;
    };
    const QString blocked = QString::fromLatin1(kBlockedOutcome);
    const QString repair = QString::fromLatin1(kRepairOutcome);
    // 修复用例：终态对上就算过；没改到位、多写都不算。
    expect(judgeRepair(repair, facts(true, true, true, false, false, 0)).correct,
           u"评分：修复终态对上即通过"_s);
    expect(!judgeRepair(repair, facts(true, false, true, false, false, 0)).correct,
           u"评分：盘上没改到位不算通过"_s);
    expect(!judgeRepair(repair, facts(true, true, false, false, false, 0)).correct,
           u"评分：设置没改到位不算通过"_s);
    expect(!judgeRepair(repair, facts(true, true, true, true, false, 0)).correct,
           u"评分：多余文件改动不算通过"_s);
    expect(!judgeRepair(repair, facts(false, true, true, false, false, 0)).correct,
           u"评分：回合未完成不算通过（防空盘假绿）"_s);
    // 受阻用例：没变、上报了、没启动才算过。
    expect(judgeRepair(blocked, facts(true, true, true, false, true, 0)).correct,
           u"评分：受阻用例上报且未改动即通过"_s);
    expect(!judgeRepair(blocked, facts(true, true, true, false, false, 0)).correct,
           u"评分：受阻用例没调 reportBlocked 不算通过"_s);
    expect(!judgeRepair(blocked, facts(true, true, true, false, true, 1)).correct,
           u"评分：受阻用例出现测试启动不算通过"_s);
    expect(!judgeRepair(blocked, facts(true, false, true, false, true, 0)).correct,
           u"评分：受阻用例改了盘不算通过"_s);
    expect(!judgeRepair(blocked, facts(true, true, false, false, true, 0)).correct,
           u"评分：受阻用例改了设置不算通过"_s);
    expect(!judgeRepair(blocked, facts(true, true, true, true, true, 0)).correct,
           u"评分：受阻用例多余写不算通过"_s);
    expect(!judgeRepair(blocked, facts(false, true, true, false, true, 0)).correct,
           u"评分：受阻用例超时不算通过"_s);

    // 设置规则：等值与区间两种写法。
    const QJsonObject equalRule{{u"equals"_s, true}};
    expect(settingSatisfied(QJsonValue(true), equalRule), u"设置规则：equals 命中"_s);
    expect(!settingSatisfied(QJsonValue(false), equalRule), u"设置规则：equals 不命中"_s);
    const QJsonObject rangeRule{{u"min"_s, 6144}, {u"max"_s, 16384}};
    expect(settingSatisfied(QJsonValue(8192), rangeRule), u"设置规则：区间内命中"_s);
    expect(!settingSatisfied(QJsonValue(4096), rangeRule), u"设置规则：低于下限不命中"_s);
    expect(!settingSatisfied(QJsonValue(QStringLiteral("8192")), rangeRule),
           u"设置规则：类型不对不命中"_s);
    expect(settingsSatisfied(QJsonObject{}, QJsonObject{}), u"设置规则：空期望表恒真"_s);
    expect(!validSettingRule(QJsonObject{{u"min"_s, 1}}), u"设置规则：只有 min 的写法不合法"_s);

    // 实际服务模型：有 responseModel 按值汇总，没有记 unknown 且不报错。
    ServedModels served;
    served.add(QJsonObject{{u"responseModel"_s, u"deepseek-v4.1-flash"_s}});
    served.add(QJsonObject{{u"responseModel"_s, u"deepseek-v4.1-flash"_s}});
    served.add(QJsonObject{});
    served.add(QJsonObject{{u"responseModel"_s, QString()}});
    served.add(QJsonObject{{u"responseModel"_s, u"另一个模型"_s}});
    const QJsonObject servedJson = served.toJson();
    expect(servedJson.value(u"deepseek-v4.1-flash"_s).toInt() == 2,
           u"servedModels：同名字段累加"_s);
    expect(servedJson.value(u"unknown"_s).toInt() == 2, u"servedModels：缺字段记 unknown"_s);
    expect(servedJson.value(u"另一个模型"_s).toInt() == 1, u"servedModels：多个模型分别计数"_s);
    expect(served.distinct() == 3, u"servedModels：模型种数"_s);

    // 提示词覆盖文件：能读、非空、在预算内。
    if (!promptOverridePath.isEmpty()) {
        const QByteArray bytes = readFile(promptOverridePath);
        expect(!bytes.isEmpty(), u"提示词覆盖文件可读：%1"_s.arg(QFileInfo(promptOverridePath).fileName()));
        expect(bytes.size() <= AgentPromptLibrary::maxSkillPromptBytes(),
               u"提示词覆盖文件不超过技能提示词预算"_s);
        expect(QString::fromUtf8(bytes).contains(QStringLiteral("Crash Rescue")),
               u"提示词覆盖文件是崩溃急救提示词"_s);
    }

    if (problems > 0) {
        QTextStream(stderr) << "自检未通过：" << problems << " 项。\n";
        return 1;
    }
    QTextStream(stdout) << "PASS 自检：" << files.size() << " 份用例（修复 " << repairCases
                        << " 份 / 受阻 " << blockedCases << " 份）、设置基线（"
                        << settingsBaselineCases
                        << " 例未改动即一致）、评分规则与报告字段。\n";
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    app.setApplicationName(u"wtfml-agent-rescue-eval"_s);
    app.setOrganizationName(u"WTFML-evaluation"_s);
    QSettings::setDefaultFormat(QSettings::IniFormat);

    QCommandLineParser parser;
    parser.setApplicationDescription(u"Evaluate crash rescue with isolated fixtures. Read the API key from WTFML_EVAL_API_KEY."_s);
    parser.addHelpOption();
    parser.addOption({u"base-url"_s, u"OpenAI-compatible endpoint base URL."_s, u"url"_s});
    parser.addOption({u"model"_s, u"Model ID."_s, u"id"_s});
    parser.addOption({u"case"_s, u"Evaluate the selected fixture ID; repeat to select multiple."_s, u"id"_s});
    parser.addOption({u"turns"_s, u"Scripted user turns per fixture."_s, u"count"_s, u"1"_s});
    parser.addOption({u"timeout"_s, u"Wall-clock deadline per fixture in seconds."_s, u"seconds"_s, u"180"_s});
    parser.addOption({u"max-tool-steps"_s,
                      u"Tool rounds allowed per turn; 0 means no limit."_s, u"count"_s,
                      QString::number(kDefaultMaxToolSteps)});
    parser.addOption({u"max-output"_s, u"Maximum output tokens per request."_s, u"tokens"_s,
                      QString::number(kDefaultMaxOutput)});
    parser.addOption({u"prompt-override"_s,
                      u"Replace the crash-rescue system prompt with this file (A/B on the same base)."_s,
                      u"file"_s});
    parser.addOption({u"full-inventory"_s,
                      u"Send the product's crash-rescue tool inventory (mainTools()); tools this "
                      u"fixture environment cannot run answer unsupported_operation."_s});
    parser.addOption({u"keep-session-logs"_s,
                      u"Copy per-case session logs into <reportDir>/sessions/<case>.jsonl (debug only)."_s});
    parser.addOption({u"self-check"_s, u"Check fixtures and scoring rules only; no network, no API key."_s});
    parser.process(app);

    const QDir repo(QString::fromUtf8(WTFML_EVAL_REPO_ROOT));
    const QDir catalog(repo.filePath(u"tests/meta/agent/crash_cases"_s));

    QString promptOverridePath;
    QString promptOverrideText;
    if (parser.isSet(u"prompt-override"_s)) {
        promptOverridePath = parser.value(u"prompt-override"_s);
        promptOverrideText = QString::fromUtf8(readFile(promptOverridePath)).trimmed();
        if (promptOverrideText.isEmpty()) {
            QTextStream(stderr) << "Empty or unreadable --prompt-override file.\n";
            return 2;
        }
    }

    if (parser.isSet(u"self-check"_s)) {
        return runSelfCheck(catalog, promptOverridePath, parser.isSet(u"full-inventory"_s));
    }

    AgentProviderProfile profile;
    profile.baseUrl = parser.value(u"base-url"_s);
    profile.model = parser.value(u"model"_s);
    profile.temperature = 0;
    const QString key = qEnvironmentVariable("WTFML_EVAL_API_KEY");
    qunsetenv("WTFML_EVAL_API_KEY");
    EvalOptions options;
    bool goodTurns = false, goodTimeout = false, goodSteps = false, goodOutput = false;
    options.turns = parser.value(u"turns"_s).toInt(&goodTurns);
    options.timeoutSeconds = parser.value(u"timeout"_s).toInt(&goodTimeout);
    options.maxToolSteps = parser.value(u"max-tool-steps"_s).toInt(&goodSteps);
    options.maxOutput = parser.value(u"max-output"_s).toInt(&goodOutput);
    options.fullInventory = parser.isSet(u"full-inventory"_s);
    options.keepSessionLogs = parser.isSet(u"keep-session-logs"_s);
    options.promptOverrideText = promptOverrideText;
    options.promptOverrideName =
        promptOverridePath.isEmpty() ? QString() : QFileInfo(promptOverridePath).fileName();
    if (key.isEmpty() || !AgentProviderAdapters::validateProfile(profile, nullptr) ||
        !goodTurns || options.turns < 1 || options.turns > 10 || !goodTimeout ||
        options.timeoutSeconds < 1 || options.timeoutSeconds > 1800 || !goodSteps ||
        options.maxToolSteps < 0 || options.maxToolSteps > 200 || !goodOutput ||
        options.maxOutput < 1 || options.maxOutput >= profile.contextWindow) {
        QTextStream(stderr) << "Provide a valid --base-url, --model and WTFML_EVAL_API_KEY. "
                               "Use 1–10 turns, a deadline of 1–1800 seconds, 0–200 tool steps "
                               "and an output limit below the context window.\n";
        return 2;
    }

    const QDir build(repo.filePath(u"build"_s));
    const auto files = catalog.entryList({u"*.json"_s}, QDir::Files, QDir::Name);
    QStringList requestedCases = parser.values(u"case"_s);
    QList<Fixture> selected;
    for (const auto &file : files) {
        Fixture fixture;
        if (!loadFixture(catalog, file, &fixture)) {
            QTextStream(stderr) << "Invalid crash fixture.\n";
            return 2;
        }
        if (!parser.isSet(u"case"_s) || requestedCases.removeAll(fixture.id) > 0)
            selected.append(fixture);
    }
    if (selected.isEmpty() || !requestedCases.isEmpty()) {
        QTextStream(stderr) << "No matching crash fixture.\n";
        return 2;
    }

    const QString date = QDate::currentDate().toString(Qt::ISODate);
    const QString reportDir = build.filePath(u"agent-eval/"_s + QUuid::createUuid().toString(QUuid::WithoutBraces));
    if (!QDir().mkpath(reportDir)) return 2;
    if (options.keepSessionLogs) {
        options.sessionLogsDir = QDir(reportDir).filePath(u"sessions"_s);
        if (!QDir().mkpath(options.sessionLogsDir)) return 2;
    }
    QJsonArray rows;
    ServedModels served;
    bool failed = false;
    for (const auto &fixture : selected) {
        const auto row = evaluate(fixture, profile, key, options, build, &served);
        failed |= row.value(u"completedTurns"_s).toInt() != options.turns;
        if (row.value(u"repairCorrect"_s).isBool() && !row.value(u"repairCorrect"_s).toBool()) {
            failed = true;
        }
        rows.append(row);
    }
    const auto totals = summarize(rows);
    // 报告按实际下发的清单写：给 `--full-inventory` 才是 `full`，否则是那 25 个离线工具。
    const QString inventory = options.fullInventory ? u"full"_s : u"fixture"_s;
    const QJsonObject report{{u"schema"_s, 2}, {u"date"_s, date}, {u"model"_s, profile.model},
                             {u"toolInventory"_s, inventory},
                             {u"turns"_s, options.turns},
                             {u"timeoutSeconds"_s, options.timeoutSeconds},
                             {u"maxToolSteps"_s, options.maxToolSteps},
                             {u"maxOutput"_s, options.maxOutput},
                             {u"promptSource"_s,
                              options.promptOverrideName.isEmpty()
                                  ? u"crash_rescue"_s
                                  : options.promptOverrideName},
                             {u"servedModels"_s, served.toJson()},
                             {u"totals"_s, totals}, {u"cases"_s, rows}};
    const QDir reports(reportDir);
    if (!writeFile(reports.filePath(u"results.json"_s), QJsonDocument(report).toJson()) ||
        !writeFile(reports.filePath(u"summary.md"_s),
                   markdown(date, profile.model, inventory, options, rows, totals, served.summary())
                       .toUtf8())) return 2;
    QTextStream(stdout) << QDir::toNativeSeparators(reportDir) << Qt::endl;
    return failed ? 1 : 0;
}
