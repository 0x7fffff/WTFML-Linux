/**
 * @file AgentModGraph.cpp
 * @brief 依赖图的构建与子图查询（见 .hpp）。
 */

#include "AgentModGraph.hpp"

#include "../operations/ModVersionDeclaration.hpp"

#include <QCryptographicHash>
#include <QJsonDocument>
#include <QSet>

namespace {

/// 一条 `depends` 的约束原文（字符串 / 数组 → 第一条）。
QString rangeText(const QJsonValue &value) {
    if (value.isString()) return value.toString().trimmed();
    if (value.isArray() && !value.toArray().isEmpty()) {
        return value.toArray().at(0).toString().trimmed();
    }
    return QString();
}

QString judge(const QJsonValue &rule, const QString &target) {
    if (rule.isUndefined() || rule.isNull()) return QString();
    const ModVersionDeclaration::Match match = ModVersionDeclaration::matches(rule, target);
    switch (match) {
    case ModVersionDeclaration::Match::Yes: return QStringLiteral("yes");
    case ModVersionDeclaration::Match::No: return QStringLiteral("no");
    case ModVersionDeclaration::Match::Unknown: return QStringLiteral("unknown");
    }
    return QStringLiteral("unknown");
}

}  // namespace

namespace AgentModGraph {

QString fingerprint(const QList<AgentModCompat::InstalledFile> &files) {
    QStringList lines;
    lines.reserve(files.size());
    for (const AgentModCompat::InstalledFile &file : files) {
        lines.append(QStringLiteral("%1|%2|%3")
                         .arg(file.fileName, QString::number(file.bytes),
                              file.enabled ? QStringLiteral("1") : QStringLiteral("0")));
    }
    lines.sort();
    return QString::fromLatin1(
        QCryptographicHash::hash(lines.join(QChar(10)).toUtf8(), QCryptographicHash::Sha256)
            .toHex());
}

QString refFor(const QString &hash) {
    return QStringLiteral("graph-") + hash.left(12);
}

QJsonObject Graph::json() const {
    QJsonArray nodeArray;
    for (const Node &node : nodes) {
        nodeArray.append(QJsonObject{{QStringLiteral("id"), node.id},
                                     {QStringLiteral("fileName"), node.fileName},
                                     {QStringLiteral("version"), node.version},
                                     {QStringLiteral("enabled"), node.enabled},
                                     {QStringLiteral("provides"),
                                      QJsonArray::fromStringList(node.provides)},
                                     {QStringLiteral("nested"),
                                      QJsonArray::fromStringList(node.nested)}});
    }
    QJsonArray edgeArray;
    for (const Edge &edge : edges) {
        QJsonObject object{{QStringLiteral("to"), edge.to},
                           {QStringLiteral("relation"), edge.relation}};
        if (!edge.from.isEmpty()) object.insert(QStringLiteral("from"), edge.from);
        if (!edge.versionRange.isEmpty()) {
            object.insert(QStringLiteral("versionRange"), edge.versionRange);
        }
        if (!edge.satisfied.isEmpty()) object.insert(QStringLiteral("satisfied"), edge.satisfied);
        if (!edge.source.isEmpty()) object.insert(QStringLiteral("source"), edge.source);
        edgeArray.append(object);
    }
    return QJsonObject{{QStringLiteral("graphRef"), refFor(hash)},
                       {QStringLiteral("graphHash"), hash},
                       {QStringLiteral("nodeCount"), nodes.size()},
                       {QStringLiteral("edgeCount"), edges.size()},
                       {QStringLiteral("missing"), QJsonArray::fromStringList(missing)},
                       {QStringLiteral("nodes"), nodeArray},
                       {QStringLiteral("edges"), edgeArray}};
}

QJsonObject Graph::subgraph(const QStringList &roots, int depth) const {
    if (roots.isEmpty()) return json();
    QSet<QString> keep;
    QStringList frontier;
    for (const QString &raw : roots) {
        const QString id = raw.trimmed().toLower();
        if (id.isEmpty()) continue;
        keep.insert(id);
        frontier.append(id);
    }
    // 双向各走 depth 层：既看"它要什么"，也看"谁要它"——修一个模组时这两种都相关。
    for (int step = 0; step < qBound(1, depth, 6); ++step) {
        QStringList next;
        for (const Edge &edge : edges) {
            const QString from = edge.from.toLower();
            const QString to = edge.to.toLower();
            if (keep.contains(from) && !keep.contains(to) && !to.isEmpty()) next.append(to);
            if (keep.contains(to) && !from.isEmpty() && !keep.contains(from)) next.append(from);
        }
        if (next.isEmpty()) break;
        for (const QString &id : std::as_const(next)) {
            keep.insert(id);
            frontier.append(id);
        }
    }
    Graph sliced = *this;
    sliced.nodes.clear();
    sliced.edges.clear();
    for (const Node &node : nodes) {
        if (keep.contains(node.id.toLower())) sliced.nodes.append(node);
    }
    for (const Edge &edge : edges) {
        const bool fromIn = edge.from.isEmpty() || keep.contains(edge.from.toLower());
        const bool toIn = keep.contains(edge.to.toLower());
        if (fromIn && toIn) sliced.edges.append(edge);
    }
    QJsonObject object = sliced.json();
    object.insert(QStringLiteral("subgraphRoots"), QJsonArray::fromStringList(roots));
    object.insert(QStringLiteral("subgraphDepth"), depth);
    return object;
}

Graph build(const QList<AgentModCompat::InstalledFile> &files,
            const AgentModCompat::Target &target) {
    Graph graph;
    graph.hash = fingerprint(files);

    // 谁提供什么 id（自己的 + provides + 嵌套）：依赖是否满足按这一张表判。
    QHash<QString, QString> providerFile;   // id → 文件名（第一份）
    QHash<QString, bool> providerEnabled;   // id → 是否启用（任意一份启用即启用）
    for (const AgentModCompat::InstalledFile &file : files) {
        Node node;
        node.id = AgentModCompat::modIdOf(file).toLower();
        node.fileName = file.fileName;
        node.version = file.declaration.version;
        node.enabled = file.enabled;
        for (const ModDeclarations::Declaration &declaration : file.declaration.declarations) {
            for (const QString &id : declaration.providedIds) {
                if (!node.provides.contains(id)) node.provides.append(id);
            }
        }
        for (const QString &id : file.declaration.embeddedIds) {
            if (!node.nested.contains(id)) node.nested.append(id);
        }
        if (!node.id.isEmpty()) graph.nodes.append(node);

        QStringList ids = file.declaration.providedIds;
        if (!node.id.isEmpty() && !ids.contains(node.id)) ids.append(node.id);
        for (const QString &raw : std::as_const(ids)) {
            const QString id = raw.toLower().trimmed();
            if (id.isEmpty()) continue;
            if (!providerFile.contains(id)) providerFile.insert(id, file.fileName);
            providerEnabled[id] = providerEnabled.value(id, false) || file.enabled;
        }
        // provides / nested 各记一条边：它们是"别名"，不是依赖。
        for (const QString &raw : std::as_const(node.provides)) {
            graph.edges.append(Edge{node.id, raw.toLower(), QStringLiteral("provides"),
                                    QString(), QStringLiteral("yes"), QStringLiteral("declaration")});
        }
        for (const QString &raw : std::as_const(node.nested)) {
            graph.edges.append(Edge{node.id, raw.toLower(), QStringLiteral("nested"), QString(),
                                    QStringLiteral("yes"), QStringLiteral("nested-jar")});
        }
    }

    // depends / breaks：只陈述声明，比较结果放 satisfied。
    for (const AgentModCompat::InstalledFile &file : std::as_const(files)) {
        const QString from = AgentModCompat::modIdOf(file).toLower();
        const ModDeclarations::Declaration *chosen = nullptr;
        for (const ModDeclarations::Declaration &declaration : file.declaration.declarations) {
            if (chosen == nullptr && declaration.problem.isEmpty()) chosen = &declaration;
            if (!target.loader.isEmpty() &&
                ModDeclarations::loaderKey(declaration.loader) == target.loader) {
                chosen = &declaration;
                break;
            }
        }
        if (chosen == nullptr) continue;
        const QString source = chosen->basis;
        for (const QString &raw : file.declaration.requiredModIds) {
            const QString id = raw.toLower().trimmed();
            if (id.isEmpty()) continue;
            const bool present = providerFile.contains(id);
            if (!present && !graph.missing.contains(id)) graph.missing.append(id);
            QString satisfied = present
                                    ? (providerEnabled.value(id, false) ? QStringLiteral("yes")
                                                                        : QStringLiteral("no"))
                                    : QStringLiteral("no");
            if (!present) satisfied = QStringLiteral("no");
            graph.edges.append(
                Edge{from, id, QStringLiteral("depends"), QString(), satisfied, source});
        }
        // breaks：声明里写"我破坏谁"。目标在盘上时才算一条真冲突。
        const QJsonValue breaks = chosen->breaks;
        const QString range = rangeText(breaks);
        if (!range.isEmpty() && breaks.isObject()) {
            const QJsonObject object = breaks.toObject();
            for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
                const QString id = it.key().toLower();
                if (id.isEmpty()) continue;
                graph.edges.append(Edge{from, id, QStringLiteral("breaks"),
                                        rangeText(it.value()), QStringLiteral("unknown"), source});
            }
        } else if (breaks.isString() || breaks.isArray()) {
            graph.edges.append(Edge{from, QString(), QStringLiteral("breaks"), range,
                                    QStringLiteral("unknown"), source});
        }
        // 游戏版本 / 加载器本身也进图：它们是最常见的"约束在哪一层"的答案。
        const QString gameRange = rangeText(chosen->game);
        if (!gameRange.isEmpty()) {
            graph.edges.append(Edge{from, QStringLiteral("minecraft"), QStringLiteral("depends"),
                                    gameRange, judge(chosen->game, target.gameVersion), source});
        }
        const QString loaderRange = rangeText(chosen->loaderRange);
        if (!loaderRange.isEmpty() && !target.loader.isEmpty()) {
            graph.edges.append(Edge{from, target.loader, QStringLiteral("depends"), loaderRange,
                                    judge(chosen->loaderRange, target.loaderVersion), source});
        }
    }
    return graph;
}

}  // namespace AgentModGraph
