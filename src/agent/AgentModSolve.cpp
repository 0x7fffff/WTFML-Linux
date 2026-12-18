/**
 * @file AgentModSolve.cpp
 * @brief 兼容版本集求解（见 .hpp）：回溯 + 前向检查 + 代价排序。
 */

#include "AgentModSolve.hpp"

#include <QCoreApplication>
#include <QHash>
#include <QSet>
#include <QStringList>

#include <algorithm>
#include <functional>

namespace {

// ---------------------------------------------------------------- 版本区间

/// 版本号拆成"数字段 + 是不是预发布"。预发布（`0.9.4-beta.1`）在同数字段下**低于**正式版，
/// 这是 semver 的约定；Fabric 的声明里 `>=0.9.2-` 那个尾巴正是"连预发布一起算"的写法。
struct Version {
    QList<int> parts;
    bool prerelease = false;
};

Version parseVersion(const QString &version) {
    Version parsed;
    QString current;
    for (int i = 0; i < version.size(); ++i) {
        const QChar ch = version.at(i);
        if (ch.isDigit()) {
            current.append(ch);
            continue;
        }
        if (!current.isEmpty()) {
            parsed.parts.append(current.toInt());
            current.clear();
        }
        if (ch == QLatin1Char('-') || ch == QLatin1Char('+')) {
            // 后面还有东西才算预发布/构建尾巴。
            parsed.prerelease = i + 1 < version.size();
            break;
        }
        if (ch != QLatin1Char('.') && ch != QLatin1Char('v') && ch != QLatin1Char(' ')) break;
    }
    if (!current.isEmpty()) parsed.parts.append(current.toInt());
    return parsed;
}

int compareVersions(const Version &left, const Version &right) {
    const int size = qMax(left.parts.size(), right.parts.size());
    for (int i = 0; i < size; ++i) {
        const int a = i < left.parts.size() ? left.parts.at(i) : 0;
        const int b = i < right.parts.size() ? right.parts.at(i) : 0;
        if (a != b) return a < b ? -1 : 1;
    }
    if (left.prerelease != right.prerelease) return left.prerelease ? -1 : 1;
    return 0;
}

QString stripPrefix(QString text) {
    text = text.trimmed();
    while (text.startsWith(QLatin1Char('=')) || text.startsWith(QLatin1Char('v'))) {
        text.remove(0, 1);
        text = text.trimmed();
    }
    return text;
}

/// 把一条"都要满足"的区间串切成原子。**只在括号层外面**按逗号与空白切：
/// `[0.9.4,0.9.4]` 是一个原子，不是两个。
QStringList splitAtoms(const QString &clause) {
    QStringList atoms;
    QString current;
    int depth = 0;
    for (const QChar ch : clause) {
        if (ch == QLatin1Char('[') || ch == QLatin1Char('(')) ++depth;
        if (ch == QLatin1Char(']') || ch == QLatin1Char(')')) depth = qMax(0, depth - 1);
        if (depth == 0 && (ch == QLatin1Char(',') || ch.isSpace())) {
            if (!current.trimmed().isEmpty()) atoms.append(current.trimmed());
            current.clear();
            continue;
        }
        current.append(ch);
    }
    if (!current.trimmed().isEmpty()) atoms.append(current.trimmed());
    return atoms;
}

/// 单条原子规则：`>=1.2`、`[1.2,1.4)`、`1.2`、`~1.2`、`^1.2`、`<2`、`1.2.x`。
QString matchAtom(const QString &rawAtom, const QString &version) {
    QString atom = rawAtom.trimmed();
    if (atom.isEmpty() || atom == QLatin1String("*")) return QStringLiteral("yes");
    if (version.trimmed().isEmpty()) return QStringLiteral("unknown");
    const Version target = parseVersion(version);
    if (target.parts.isEmpty()) return QStringLiteral("unknown");

    const bool range = (atom.startsWith(QLatin1Char('[')) || atom.startsWith(QLatin1Char('('))) &&
                       (atom.endsWith(QLatin1Char(']')) || atom.endsWith(QLatin1Char(')')));
    if (range) {
        const bool lowInclusive = atom.startsWith(QLatin1Char('['));
        const bool highInclusive = atom.endsWith(QLatin1Char(']'));
        const QString inner = atom.mid(1, atom.size() - 2);
        const QStringList bounds = inner.split(QLatin1Char(','));
        if (bounds.size() != 2) return QStringLiteral("unknown");
        const QString low = bounds.at(0).trimmed();
        const QString high = bounds.at(1).trimmed();
        if (!low.isEmpty()) {
            // 尾部带 `-` 的边界表示"连预发布一起算"。
            const bool allowPrerelease = low.endsWith(QLatin1Char('-'));
            Version boundVersion = parseVersion(stripPrefix(low));
            if (allowPrerelease) boundVersion.prerelease = target.prerelease;
            const int cmp = compareVersions(target, boundVersion);
            if (cmp < 0 || (cmp == 0 && !lowInclusive)) return QStringLiteral("no");
        }
        if (!high.isEmpty()) {
            const bool allowPrerelease = high.endsWith(QLatin1Char('-'));
            Version boundVersion = parseVersion(stripPrefix(high));
            if (allowPrerelease) boundVersion.prerelease = target.prerelease;
            const int cmp = compareVersions(target, boundVersion);
            if (cmp > 0 || (cmp == 0 && !highInclusive)) return QStringLiteral("no");
        }
        return QStringLiteral("yes");
    }

    // 前缀运算符。`>=0.9.2-` 那个尾巴 = "连预发布一起算"。
    const QPair<QString, QString> operators[] = {
        {QStringLiteral(">="), QStringLiteral(">=")}, {QStringLiteral("<="), QStringLiteral("<=")},
        {QStringLiteral(">"), QStringLiteral(">")},   {QStringLiteral("<"), QStringLiteral("<")},
        {QStringLiteral("~"), QStringLiteral("~")},   {QStringLiteral("^"), QStringLiteral("^")},
    };
    for (const auto &entry : operators) {
        if (!atom.startsWith(entry.first)) continue;
        QString text = stripPrefix(atom.mid(entry.first.size()));
        const bool allowPrerelease = text.endsWith(QLatin1Char('-'));
        Version bound = parseVersion(text);
        if (bound.parts.isEmpty()) return QStringLiteral("unknown");
        if (allowPrerelease) bound.prerelease = target.prerelease;
        const int cmp = compareVersions(target, bound);
        if (entry.second == QLatin1String(">=")) return cmp >= 0 ? QStringLiteral("yes") : QStringLiteral("no");
        if (entry.second == QLatin1String("<=")) return cmp <= 0 ? QStringLiteral("yes") : QStringLiteral("no");
        if (entry.second == QLatin1String(">")) return cmp > 0 ? QStringLiteral("yes") : QStringLiteral("no");
        if (entry.second == QLatin1String("<")) return cmp < 0 ? QStringLiteral("yes") : QStringLiteral("no");
        if (entry.second == QLatin1String("~")) {
            // ~1.2.3 = >=1.2.3 <1.3；只给两段时 = >=1.2 <2
            if (cmp < 0) return QStringLiteral("no");
            QList<int> upper = bound.parts;
            if (upper.size() >= 2) {
                upper = {upper.at(0), upper.at(1) + 1};
            } else if (upper.size() == 1) {
                upper = {upper.at(0) + 1};
            }
            Version limit;
            limit.parts = upper;
            return compareVersions(target, limit) < 0 ? QStringLiteral("yes") : QStringLiteral("no");
        }
        // ^1.2.3 = >=1.2.3 <2.0（主版本不变）
        if (cmp < 0) return QStringLiteral("no");
        Version limit;
        limit.parts = {bound.parts.isEmpty() ? 1 : bound.parts.at(0) + 1};
        return compareVersions(target, limit) < 0 ? QStringLiteral("yes") : QStringLiteral("no");
    }

    // 精确值（允许 `1.2.x` 里的 x 当通配）
    const QString exact = stripPrefix(atom);
    const bool wildcard = exact.contains(QLatin1Char('x')) || exact.contains(QLatin1Char('X')) ||
                          exact.contains(QLatin1Char('*'));
    const Version bound = parseVersion(exact);
    if (bound.parts.isEmpty()) return QStringLiteral("unknown");
    if (wildcard) {
        for (int i = 0; i < bound.parts.size(); ++i) {
            const int value = i < target.parts.size() ? target.parts.at(i) : 0;
            if (value != bound.parts.at(i)) return QStringLiteral("no");
        }
        return QStringLiteral("yes");
    }
    return compareVersions(target, bound) == 0 ? QStringLiteral("yes") : QStringLiteral("no");
}

}  // namespace

namespace AgentModSolve {

QString changeKindKey(ChangeKind kind) {
    switch (kind) {
    case ChangeKind::Keep: return QStringLiteral("keep");
    case ChangeKind::Enable: return QStringLiteral("enable");
    case ChangeKind::Disable: return QStringLiteral("disable");
    case ChangeKind::Upgrade: return QStringLiteral("upgrade");
    case ChangeKind::Downgrade: return QStringLiteral("downgrade");
    case ChangeKind::Install: return QStringLiteral("install");
    case ChangeKind::Replace: return QStringLiteral("replace");
    }
    return QStringLiteral("keep");
}

QJsonObject Change::toJson() const {
    QJsonObject object{{QStringLiteral("kind"), changeKindKey(kind)},
                       {QStringLiteral("modId"), modId},
                       {QStringLiteral("projectId"), projectId},
                       {QStringLiteral("reason"), reason}};
    if (!fromVersion.isEmpty()) object.insert(QStringLiteral("fromVersion"), fromVersion);
    if (!toVersion.isEmpty()) object.insert(QStringLiteral("toVersion"), toVersion);
    if (!versionId.isEmpty()) object.insert(QStringLiteral("versionId"), versionId);
    if (!source.isEmpty()) object.insert(QStringLiteral("source"), source);
    return object;
}

QJsonObject Violation::toJson() const {
    return QJsonObject{{QStringLiteral("constraint"), constraint},
                       {QStringLiteral("from"), from},
                       {QStringLiteral("to"), to},
                       {QStringLiteral("detail"), detail}};
}

QJsonObject Solution::toJson() const {
    QJsonArray changeArray;
    for (const Change &change : changes) changeArray.append(change.toJson());
    QJsonArray violationArray;
    for (const Violation &violation : unsatisfiedConstraints) violationArray.append(violation.toJson());
    QJsonArray disabled;
    for (const QString &modId : disabledMods) disabled.append(modId);
    return QJsonObject{{QStringLiteral("solved"), solved},
                       {QStringLiteral("exhausted"), exhausted},
                       {QStringLiteral("nodes"), nodes},
                       {QStringLiteral("changes"), changeArray},
                       {QStringLiteral("disabledMods"), disabled},
                       {QStringLiteral("unsatisfiedConstraints"), violationArray},
                       {QStringLiteral("explanation"), explanation},
                       {QStringLiteral("verificationRequired"), verificationRequired},
                       {QStringLiteral("selectedVersions"), selectedVersions}};
}

QString rangeMatches(const QString &range, const QString &version) {
    QString text = range.trimmed();
    if (text.isEmpty() || text == QLatin1String("*")) return QStringLiteral("yes");
    if (version.trimmed().isEmpty()) return QStringLiteral("unknown");

    // `||` 是"任一满足"；逗号与空格是"都要满足"。
    const QStringList alternatives = text.split(QStringLiteral("||"));
    QString overall = QStringLiteral("no");
    for (const QString &alternative : alternatives) {
        const QStringList atoms = splitAtoms(alternative);
        QString result = QStringLiteral("yes");
        for (const QString &atom : atoms) {
            const QString one = matchAtom(atom, version);
            if (one == QLatin1String("unknown")) {
                // 单个原子读不懂：整条按 unknown 记，但别的分支仍可能给出 yes。
                if (result != QLatin1String("no")) result = QStringLiteral("unknown");
                continue;
            }
            if (one == QLatin1String("no")) {
                result = QStringLiteral("no");
                break;
            }
        }
        if (result == QLatin1String("yes")) return QStringLiteral("yes");
        if (result == QLatin1String("unknown")) overall = QStringLiteral("unknown");
    }
    return overall;
}

bool supportsGame(const Candidate &candidate, const QString &gameVersion) {
    if (candidate.gameVersions.isEmpty() || gameVersion.isEmpty()) return true;
    for (const QString &value : candidate.gameVersions) {
        if (value.compare(gameVersion, Qt::CaseInsensitive) == 0) return true;
    }
    return false;
}

bool supportsLoader(const Candidate &candidate, const QString &loader) {
    if (candidate.loaders.isEmpty() || loader.isEmpty()) return true;
    for (const QString &value : candidate.loaders) {
        if (value.compare(loader, Qt::CaseInsensitive) == 0) return true;
    }
    return false;
}

namespace {

/// 搜索过程中的一个"已决定"。
struct World {
    /// id → 最终版本号（空 = 不知道）。含 provides 与嵌套 id。
    QHash<QString, QString> present;
    QSet<QString> presentIds;   ///< 只要存在就算满足（不比较版本）
    QStringList disabled;
};

void addProvider(World *world, const QString &id, const QString &version) {
    if (id.isEmpty()) return;
    world->presentIds.insert(id);
    if (!version.isEmpty()) world->present.insert(id, version);
}

bool idPresent(const World &world, const QString &id) {
    return world.presentIds.contains(id) || world.present.contains(id);
}

/// 一条依赖/冲突是否被满足。返回 no 的说明。
bool dependsSatisfied(const World &world, const QString &id, const QString &range,
                      QString *why) {
    if (!idPresent(world, id)) {
        if (why != nullptr) *why = QCoreApplication::translate("AgentModSolve", "缺少 %1").arg(id);
        return false;
    }
    if (range.trimmed().isEmpty()) return true;
    const QString version = world.present.value(id);
    if (version.isEmpty()) return true;  // 版本不知道：不当成不满足
    const QString verdict = rangeMatches(range, version);
    if (verdict == QLatin1String("no")) {
        if (why != nullptr) {
            *why = QCoreApplication::translate("AgentModSolve", "%1 %2 不满足 %3")
                       .arg(id, version, range);
        }
        return false;
    }
    return true;
}

bool breaksViolated(const World &world, const QString &id, const QString &range, QString *why) {
    if (!idPresent(world, id)) return false;
    if (range.trimmed().isEmpty()) {
        if (why != nullptr) {
            *why = QCoreApplication::translate("AgentModSolve", "与 %1 冲突").arg(id);
        }
        return true;
    }
    const QString version = world.present.value(id);
    if (version.isEmpty()) return false;
    const QString verdict = rangeMatches(range, version);
    if (verdict == QLatin1String("yes")) {
        if (why != nullptr) {
            *why = QCoreApplication::translate("AgentModSolve", "与 %1 %2 冲突（%3）")
                       .arg(id, version, range);
        }
        return true;
    }
    return false;
}

struct Probe {
    AgentModSolve::Solution best;
    int bestCost = -1;
    int nodes = 0;
    int maxNodes = 20000;
    bool exhausted = false;
};

/// 把一个完整赋值翻成方案：谁保持、谁换版本、谁新装、谁被禁用。
void capture(Probe *probe, const AgentModSolve::Request &request, const QStringList &variables,
             const QHash<QString, int> &chosen, const QStringList &disables) {
    AgentModSolve::Solution solution;
    solution.solved = true;
    solution.verificationRequired = true;
    solution.disabledMods = disables;

    QHash<QString, const AgentModSolve::Installed *> installed;
    for (const AgentModSolve::Installed &mod : request.installed) {
        if (!mod.modId.isEmpty()) installed.insert(mod.modId, &mod);
    }

    for (const QString &key : variables) {
        if (disables.contains(key)) {
            AgentModSolve::Change change;
            change.kind = AgentModSolve::ChangeKind::Disable;
            change.modId = key;
            if (installed.contains(key)) change.fromVersion = installed.value(key)->version;
            change.reason = QCoreApplication::translate(
                "AgentModSolve", "与其余已选版本存在无法同时满足的依赖或冲突");
            solution.changes.append(change);
            continue;
        }
        const auto option = chosen.constFind(key);
        if (option == chosen.constEnd()) continue;
        const AgentModSolve::Candidate &candidate = request.candidates.at(option.value());
        AgentModSolve::Change change;
        change.modId = key;
        change.projectId = candidate.projectId;
        change.versionId = candidate.versionId;
        change.toVersion = candidate.versionNumber;
        change.source = candidate.source;
        if (installed.contains(key)) {
            const AgentModSolve::Installed *mod = installed.value(key);
            change.fromVersion = mod->version;
            if (!mod->enabled) {
                change.kind = AgentModSolve::ChangeKind::Enable;
                change.reason = QCoreApplication::translate("AgentModSolve", "重新启用并选定版本");
            } else if (mod->version == candidate.versionNumber) {
                change.kind = AgentModSolve::ChangeKind::Keep;
                change.reason = QCoreApplication::translate("AgentModSolve", "当前版本已满足全部约束");
            } else {
                const Version from = parseVersion(mod->version);
                const Version to = parseVersion(candidate.versionNumber);
                change.kind = compareVersions(to, from) >= 0 ? AgentModSolve::ChangeKind::Upgrade
                                                             : AgentModSolve::ChangeKind::Downgrade;
                change.reason = QCoreApplication::translate(
                    "AgentModSolve", "为满足依赖/冲突约束而换版本");
            }
        } else {
            change.kind = AgentModSolve::ChangeKind::Install;
            change.reason = QCoreApplication::translate("AgentModSolve", "缺少这个模组，需要安装");
        }
        solution.changes.append(change);
        if (!candidate.versionNumber.isEmpty()) {
            solution.selectedVersions.insert(key, candidate.versionNumber);
        }
    }

    // 保持不动的那些也写进 selectedVersions：报告复算要用全量。
    for (const AgentModSolve::Installed &mod : request.installed) {
        if (!mod.enabled || mod.modId.isEmpty()) continue;
        if (solution.selectedVersions.contains(mod.modId)) continue;
        if (!mod.version.isEmpty()) solution.selectedVersions.insert(mod.modId, mod.version);
    }

    solution.explanation = QCoreApplication::translate(
                               "AgentModSolve", "方案：%1 项变更、%2 个模组被禁用；"
                                                "已核对候选与已装模组的声明约束，仍需启动验证。")
                               .arg(solution.changes.size())
                               .arg(solution.disabledMods.size());
    probe->best = solution;
}

}  // namespace

Solution solve(const Request &request) {
    Solution result;
    result.verificationRequired = true;

    Probe probe;
    probe.maxNodes = qMax(1, request.maxNodes);

    // ---------------------------------------------------------------- 候选按优先级排序
    QHash<QString, QList<int>> byComponent;
    QHash<QString, QString> componentProject;
    for (int i = 0; i < request.candidates.size(); ++i) {
        const Candidate &candidate = request.candidates.at(i);
        if (!supportsGame(candidate, request.gameVersion)) continue;
        if (!supportsLoader(candidate, request.loader)) continue;
        const QString key = !candidate.modId.isEmpty() ? candidate.modId : candidate.projectId;
        if (key.isEmpty()) continue;
        byComponent[key].append(i);
        if (!candidate.projectId.isEmpty()) componentProject.insert(key, candidate.projectId);
    }
    // 稳定版优先；同档按版本号从高到低。排序确定：同一输入同一顺序。
    for (auto it = byComponent.begin(); it != byComponent.end(); ++it) {
        std::stable_sort(it.value().begin(), it.value().end(), [&](int a, int b) {
            const Candidate &left = request.candidates.at(a);
            const Candidate &right = request.candidates.at(b);
            if (left.stable != right.stable) return left.stable;
            return compareVersions(parseVersion(left.versionNumber),
                                   parseVersion(right.versionNumber)) > 0;
        });
    }

    // ---------------------------------------------------------------- 固定部分（不参与选择）
    World fixed;
    QHash<QString, AgentModSolve::Change> changes;
    QStringList installedIds;
    for (const Installed &mod : request.installed) {
        if (mod.modId.isEmpty()) continue;
        installedIds.append(mod.modId);
        if (!mod.enabled) {
            fixed.disabled.append(mod.modId);
            continue;
        }
        addProvider(&fixed, mod.modId, mod.version);
        for (const QString &alias : mod.provides) addProvider(&fixed, alias, QString());
    }

    // 已装模组声明的必需依赖：如果盘上已经提供就按版本区间判；没有提供但候选里有
    // 对应组件就拉进变量（会生成 Install）；候选也没有则记一条未满足约束。
    QSet<QString> installedRequiredKeys;
    QList<AgentModSolve::Violation> installedViolations;
    for (const Installed &mod : request.installed) {
        if (!mod.enabled || mod.modId.isEmpty()) continue;
        for (const Constraint &constraint : mod.depends) {
            if (constraint.id.isEmpty()) continue;
            const bool present = idPresent(fixed, constraint.id);
            if (present) {
                QString why;
                if (!dependsSatisfied(fixed, constraint.id, constraint.range, &why)) {
                    // 如果这个 id 有候选，求解阶段仍可能通过换版本把它满足；否则就是死约束。
                    if (!byComponent.contains(constraint.id)) {
                        AgentModSolve::Violation violation;
                        violation.constraint = QStringLiteral("depends");
                        violation.from = mod.modId;
                        violation.to = constraint.id;
                        violation.detail = QCoreApplication::translate(
                            "AgentModSolve", "已装模组 %1 声明的前置 %2 不满足：%3")
                            .arg(mod.modId, constraint.id, why);
                        installedViolations.append(violation);
                    } else {
                        installedRequiredKeys.insert(constraint.id);
                    }
                }
                continue;
            }
            if (byComponent.contains(constraint.id)) {
                installedRequiredKeys.insert(constraint.id);
                continue;
            }
            AgentModSolve::Violation violation;
            violation.constraint = QStringLiteral("depends");
            violation.from = mod.modId;
            violation.to = constraint.id;
            violation.detail = QCoreApplication::translate(
                "AgentModSolve", "已装模组 %1 声明的前置 %2 缺失（%3）")
                .arg(mod.modId, constraint.id,
                     constraint.range.isEmpty() ? QStringLiteral("*") : constraint.range);
            installedViolations.append(violation);
        }
    }
    if (!installedViolations.isEmpty()) {
        // 有没有候选都补不上的已装约束：直接如实报无解，不拿一个违反已装声明的方案充数。
        result.solved = false;
        result.unsatisfiedConstraints = installedViolations;
        result.explanation = installedViolations.first().detail;
        return result;
    }

    // 变量：mustEnable 里没有候选就无解；有候选的按候选数升序（最受限的先定）。
    QStringList variables;
    for (const QString &id : request.mustEnable) {
        if (byComponent.contains(id)) variables.append(id);
        else if (idPresent(fixed, id)) continue;   // 已经有了，不用动
        else {
            AgentModSolve::Violation violation;
            violation.constraint = QStringLiteral("depends");
            violation.from = QStringLiteral("request");
            violation.to = id;
            violation.detail = QCoreApplication::translate(
                "AgentModSolve", "要求的模组 %1 在候选里没有可用版本（%2 / %3）")
                                   .arg(id, request.gameVersion, request.loader);
            result.unsatisfiedConstraints.append(violation);
        }
    }
    // 已装模组里有多个候选、且允许替换的，也进来（那是"要不要换版本"的自由度）。
    for (const Installed &mod : request.installed) {
        if (!mod.enabled || mod.modId.isEmpty()) continue;
        if (!byComponent.contains(mod.modId)) continue;
        if (variables.contains(mod.modId)) continue;
        if (!request.mayReplace.isEmpty() && !request.mayReplace.contains(mod.modId)) continue;
        variables.append(mod.modId);
    }
    // 已装模组缺的前置在候选里能补齐的：也作为变量，选中的候选就是 Install。
    for (const QString &id : installedRequiredKeys) {
        if (!byComponent.contains(id) || variables.contains(id) || idPresent(fixed, id)) continue;
        variables.append(id);
    }
    if (!result.unsatisfiedConstraints.isEmpty() && variables.isEmpty()) {
        result.explanation = QCoreApplication::translate(
            "AgentModSolve", "没有可用方案：要求的模组本身在当前 Minecraft 版本与加载器下没有候选版本。");
        return result;
    }
    std::stable_sort(variables.begin(), variables.end(), [&](const QString &a, const QString &b) {
        return byComponent.value(a).size() < byComponent.value(b).size();
    });

    // ---------------------------------------------------------------- 回溯
    struct Frame {
        World world;
        int cost = 0;
        QHash<QString, int> chosen;      // 变量 → 候选下标
        QStringList disables;
    };
    QList<Frame> stack;
    stack.append(Frame{fixed, 0, {}, {}});

    std::function<void(int)> step = [&](int index) {
        if (probe.nodes >= probe.maxNodes) {
            probe.exhausted = true;
            return;
        }
        ++probe.nodes;
        if (index >= variables.size()) {
            // 得到一个完整赋值：检查所有已选候选的 breaks 与 depends。
            const Frame &frame = stack.last();
            for (auto it = frame.chosen.constBegin(); it != frame.chosen.constEnd(); ++it) {
                const Candidate &candidate = request.candidates.at(it.value());
                QString why;
                for (const QString &target : candidate.breaks) {
                    if (breaksViolated(frame.world, target, QString(), &why)) return;
                }
                for (const QString &dep : candidate.depends) {
                    if (!dependsSatisfied(frame.world, dep, QString(), &why)) return;
                }
            }
            QString constraintWhy;
            for (const Installed &mod : request.installed) {
                if (!mod.enabled || mod.modId.isEmpty()) continue;
                for (const Constraint &constraint : mod.depends) {
                    if (!dependsSatisfied(frame.world, constraint.id, constraint.range,
                                          &constraintWhy)) {
                        return;
                    }
                }
            }
            if (probe.bestCost < 0 || frame.cost < probe.bestCost) {
                probe.bestCost = frame.cost;
                capture(&probe, request, variables, frame.chosen, frame.disables);
            }
            return;
        }

        const QString key = variables.at(index);
        // **拷贝**而不是引用：下面 `stack.append()` 会重分配，引用会悬空
        // （第一次写这段时就是拿引用用到底，ctest 里表现为 core-agent 段错误）。
        const Frame frame = stack.last();
        const QList<int> options = byComponent.value(key);
        for (const int option : options) {
            const Candidate &candidate = request.candidates.at(option);
            // 前向检查：这个候选自己的 depends / breaks 现在能不能成立。
            World next = frame.world;
            bool ok = true;
            for (const QString &dep : candidate.depends) {
                // 依赖也是变量时先不判（它还没定）；已经在世界里的才判。
                if (variables.contains(dep) && !idPresent(next, dep)) continue;
                if (!dependsSatisfied(next, dep, QString(), nullptr)) {
                    ok = false;
                    break;
                }
            }
            if (!ok) continue;
            for (const QString &target : candidate.breaks) {
                if (variables.contains(target) && !idPresent(next, target)) continue;
                if (breaksViolated(next, target, QString(), nullptr)) {
                    ok = false;
                    break;
                }
            }
            if (!ok) continue;

            // 计算代价：新装 / 换版本 / 保持
            int cost = frame.cost;
            const int existing = request.installed.isEmpty() ? -1 : [&] {
                for (int i = 0; i < request.installed.size(); ++i) {
                    if (request.installed.at(i).modId == key) return i;
                }
                return -1;
            }();
            if (existing >= 0) {
                if (request.installed.at(existing).version != candidate.versionNumber &&
                    !candidate.versionNumber.isEmpty()) {
                    cost += 10;
                }
            } else {
                cost += 1;
            }
            addProvider(&next, key, candidate.versionNumber);
            for (const QString &alias : candidate.provides) addProvider(&next, alias, QString());

            Frame child = frame;
            child.world = next;
            child.cost = cost;
            child.chosen.insert(key, option);
            stack.append(child);
            step(index + 1);
            stack.removeLast();
            if (probe.bestCost == 0) return;  // 已经最优（不可能更便宜）
            if (probe.nodes >= probe.maxNodes) return;
        }

        // 允许禁用：代价 100，只对 mayDisable 里的 id 开放，且每个变量最多禁一个。
        if (request.mayDisable.contains(key) &&
            !request.mustEnable.contains(key) &&
            !frame.disables.contains(key)) {
            Frame child = frame;
            child.cost = frame.cost + 100;
            child.disables.append(key);
            // 禁用 = 从世界里拿掉它（它作为变量不再提供任何 id）。
            stack.append(child);
            step(index + 1);
            stack.removeLast();
        }
    };

    step(0);

    if (probe.bestCost < 0) {
        result.exhausted = probe.exhausted;
        result.nodes = probe.nodes;
        // 无解时给"缺什么"：把 mustEnable 里没有候选的、以及已装清单里明显缺的报出来。
        for (const Installed &mod : request.installed) {
            if (!mod.enabled) continue;
            for (const QString &dep : mod.provides) {
                Q_UNUSED(dep);
            }
        }
        if (result.unsatisfiedConstraints.isEmpty()) {
            AgentModSolve::Violation violation;
            violation.constraint = QStringLiteral("breaks");
            violation.from = QStringLiteral("solver");
            violation.to = QString();
            violation.detail = probe.exhausted
                                   ? QCoreApplication::translate(
                                         "AgentModSolve",
                                         "搜索在 %1 个节点处被截断，没有算完；请减小范围（少指定几个目标）后重试。")
                                         .arg(probe.nodes)
                                   : QCoreApplication::translate(
                                         "AgentModSolve",
                                         "在当前候选集合里找不到同时满足全部依赖与冲突的版本组合。");
            result.unsatisfiedConstraints.append(violation);
        }
        result.explanation = result.unsatisfiedConstraints.first().detail;
        return result;
    }

    result.solved = true;
    result.exhausted = probe.exhausted;
    result.nodes = probe.nodes;
    result.changes = probe.best.changes;
    result.disabledMods = probe.best.disabledMods;
    result.selectedVersions = probe.best.selectedVersions;
    result.explanation = probe.best.explanation;
    return result;
}

}  // namespace AgentModSolve
