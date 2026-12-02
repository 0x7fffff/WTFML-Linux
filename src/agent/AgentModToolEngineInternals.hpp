/**
 * @file AgentModToolEngineInternals.hpp
 * @brief `AgentModToolEngine` 的几个 .cpp 之间共用的、只在实现层存在的小工具。
 *
 * 【为什么单独拿一个头文件】
 *
 * `AgentModToolEngine` 按职责拆成了五个 .cpp：工具定义与审批（`AgentModToolEngine.cpp`）、
 * 扫描与兼容分析（`AgentModToolEngineScan.cpp`）、安装修复（`AgentModToolEngineInstall.cpp`）、
 * 二分（`AgentModToolEngineBisect.cpp`）、版本与求解（`AgentModToolEngineVersion.cpp`）。
 * 这些常量和助手原来住在主文件的匿名命名空间里 —— 匿名命名空间是**内部链接**，
 * 另外几个 .cpp 看不见。拆文件的时候它们必须有个共同的家。
 *
 * 【两条写法上的讲究】
 *
 * * 函数一律 `inline`：头文件里有定义，非 inline 的函数被两个 .cpp 各包含一次就是
 *   重定义（链接期 duplicate symbol，不是编译期）。
 * * `constexpr` 自带 inline，不用额外写。
 *
 * NOTE: 这里面的东西**不属于** `AgentModToolEngine` 的接口，也不许类外面用 —— 它只解决
 * "同一个类的实现分散在几个文件里"这一个问题。
 */

#pragma once

#include <QCryptographicHash>
#include <QFile>
#include <QString>

namespace AgentModToolEngineInternals {

/// 一次平台查询最多带多少个哈希（和 `Modrinth` 的分批上限一致）。
constexpr int kMaxPlatformHashes = 2000;
/// `mods.listIssues` 的 limit 上限（schema 与分页两处都用它）。
constexpr int kIssuePageLimitMax = 50;
/// `mods/` 下一层最多认多少个文件（扫描、清单指纹、`fillInstanceMods` 同一口径）。
constexpr int kMaxModFiles = 2000;

/// 单文件的 SHA-1（小写十六进制）。读不动就回空串，由调用方决定怎么说。
inline QString sha1OfFile(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return QString();
    QCryptographicHash hash(QCryptographicHash::Sha1);
    while (!file.atEnd()) {
        const QByteArray chunk = file.read(1024 * 1024);
        if (chunk.isEmpty()) break;
        hash.addData(chunk);
    }
    return QString::fromLatin1(hash.result().toHex());
}

}  // namespace AgentModToolEngineInternals
