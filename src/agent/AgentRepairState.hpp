/**
 * @file AgentRepairState.hpp
 * @brief 一次故障处置的**程序侧状态**：跨回合、跨重启都留得住的那一份。
 *
 * 【为什么需要它】
 *
 * 状态原来只活在会话正文与进程内存里：`AgentWorkflow` 的阶段、`AgentExecutionController`
 * 的预算与去重缓存都是进程内的。重启，或者用户只说一句"继续"，下一步就只能由模型的聊天
 * 记忆决定 —— 于是反复跑 `crashSnapshot`、`instance.context`、`mods.analyzeCompatibility`，
 * 每一轮都是几千 token 的重复采集。
 *
 * 这一层把"这次处置查到哪一步、哪些证据还有效、事务和工作区是哪两个"落成
 * `sessions/<id>.state.json`，让程序和模型看到同一份事实（#221 第 4、8 项）。
 *
 * 【证据什么时候失效】
 *
 * 用**内容指纹**判：实例目录里模组清单（文件名 + 大小 + 修改时间）、版本 json、`logs/latest.log`
 * 的大小与修改时间、`crash-reports/` 里最近几份。指纹没变 = 磁盘上是同一份现场，旧证据仍然成立；
 * 变一次就只重采受影响的那几项（指纹是整实例的一份，宁可多采一次，不拿过期证据下结论）。
 * 指纹按参与计算的目录修改时间缓存一层（#221 第 15 项），见 `fingerprintOfInstance()`。
 *
 * 【不存什么】
 *
 * 不存日志原文、不存绝对路径、不存凭据。只存指纹、证据 id、阶段与 id 类字段。加密会话不落
 * 证据摘要原文，见 `withoutEvidenceSummaries()`。
 */

#pragma once

#include "AgentTypes.hpp"

#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

namespace AgentRepairState {

/// 一条"已经采到的证据"。
struct Evidence {
    QString key;            ///< 工具签名（工具名 + 规范化参数）
    QString tool;           ///< 工具内部名
    QString fingerprint;    ///< 采集当时的内容指纹
    QStringList evidenceIds;///< 那条结果里的证据 id
    QString summary;        ///< 一句话结论（不含原文）
    QString capturedAt;     ///< ISO-8601
    /// 那一步的完整结果 `data`，**只活在内存里**：计划里的 `$from` 引用到复用的步骤时要用它。
    /// 不落盘（`toJson()` 不写、`fromJson()` 读不到就是空），重启后按指纹决定要不要重采。
    QJsonObject data;

    QJsonObject toJson() const;
    static Evidence fromJson(const QJsonObject &object);
};

struct State {
    int schema = 1;
    QString sessionId;      ///< 这份状态属于哪个会话（`fresh()` 记上）；对不上就是别人的账
    QString incidentId;     ///< `incident-<uuid 前 8>`
    QString instanceId;
    QString skill;
    QString stage;          ///< collecting / diagnosing / solution_ready / blocked / verifying / completed / failed
    /// 诊断结论的类型与证据哈希（`fabric_mod_resolution` 这类），决定验证目标。
    QJsonObject diagnosis;
    QStringList completedTasks;   ///< 已经做完的事（工具名 + 一句话）
    QStringList pendingTasks;     ///< 还没做的
    QString transactionId;
    QString workspaceId;
    /// 这条故障要求达到的验证里程碑，与已经达到的那个。
    QString requiredMilestone;
    QString reachedMilestone;
    QHash<QString, Evidence> evidence;  ///< 工具签名 → 证据

    QJsonObject toJson() const;
    static State fromJson(const QJsonObject &object);

    bool isValid() const { return !incidentId.isEmpty(); }
};

/// `sessions/<id>.state.json` 的读写。测试可传临时根目录。
class Store {
public:
    explicit Store(const QString &root = QString());

    void setRoot(const QString &root);
    QString root() const { return m_root; }
    QString pathFor(const QString &sessionId) const;

    bool load(const QString &sessionId, State *state, QString *problem = nullptr);
    bool save(const QString &sessionId, const State &state, QString *problem = nullptr);
    /// 新的一次处置：换 incidentId、清证据与任务，保留实例/会话归属。
    bool reset(const QString &sessionId, State *state, QString *problem = nullptr);

private:
    QString m_root;
};

/// 新的一次处置的初始状态。
State fresh(const QString &sessionId, const QString &instanceId, const QString &skill);

/**
 * 会话新建/切回时要用的那一份状态（#221 第 4 项）：三处入口共用这一条判据。
 *
 * 状态文件缺失、读坏、或者实例归属对不上（换了实例）一律回 `fresh()` —— 会话之间的证据不能
 * 互相沿用，上个会话采到的证据在本会话里是假的。@p loaded 是刚从盘上读到的状态（读不到时为空）。
 */
State stateForSession(const State &loaded, const QString &sessionId, const QString &instanceId,
                      const QString &skill);

/// 上一次处置是否还有进度（#221 第 8 项）：只看证据与已完成任务。阶段只是说明文字，不参与判断。
bool hasResumeProgress(const State &state);

/**
 * 「上一次处置还没收尾」的说明文字（#221 第 4、8 项）。
 *
 * 固定英文、不走翻译：它只发给模型，不进用户气泡，不跟界面语言走。
 * @p transactionId / @p workspaceId 由调用方从 `AgentRepairTransactionStore` **现查**，
 * 不用状态文件里那一份副本；没有在办的事务就传空，对应的行不出现。
 */
QString resumeBriefing(const State &state, const QString &transactionId,
                       const QString &workspaceId);

/// 把上面那段说明并进用户消息的 `modelContext`：`content` 一个字都不动，气泡里看不到它。
void attachResumeNotice(Agent::Message *message, const State &state, const QString &transactionId,
                        const QString &workspaceId);

/// 加密会话落盘前用：去掉证据摘要原文（摘要可能带模组名、路径）。其余字段照旧。
State withoutEvidenceSummaries(const State &state);

/// 实例现场的内容指纹。@p versionDir 是 `versions/<id>`，@p jsonPath 是那份版本 json。
/// 读不动任何一项时返回空串（空 = 没有指纹，调用方按"不确定"处理，不当成"没变"）。
/// 同一份现场重复调用时按参与计算的目录修改时间复用上一次的指纹，不再扫一遍 `mods/`、`config/`。
QString fingerprintOfInstance(const QString &versionDir, const QString &jsonPath);

/// 丢掉指纹缓存（测试用：同一个临时实例目录删了重建，路径不变但内容全换了）。
void clearFingerprintCache();

/// 哪些工具算"采集类"：已经有有效证据时，它们直接回"证据仍有效"而不是重跑。
bool isCollectTool(const QString &internalName);

/// 故障类型 → 要求的验证里程碑。类型认不出时给 `main_menu`（最低的那一档）。
/// 取值只有 `main_menu` / `world_loaded`：`instance.testLaunch` 能观测的里程碑只有
/// `process_started` / `main_menu` / `world_loaded`，其余档位没有观测手段，不拿来当目标。
QString milestoneForFault(const QString &faultType, const QString &stage);

/// 从崩溃快照/诊断的类型字段判故障类别（纯字符串映射，不看原文）。
QString faultTypeOf(const QJsonObject &diagnosis);

}  // namespace AgentRepairState
