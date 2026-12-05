/**
 * @file MemoryBudget.hpp
 * @brief 启动前的物理内存预算和整合包内存声明。
 *
 * 为什么放在这里而不是 LaunchController 里：这条判断是纯算术，验证工程要在
 * 不启动进程、不问系统的情况下把边界钉住。取物理内存那一半有平台分支，失败返回 -1
 * （"问不到"→ 不提醒，绝不拿猜出来的数去拦用户）。
 */
#pragma once

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <QtGlobal>

#include <iterator>
#include <limits>

// Linux 移植：此分支只在 Windows 目标或指定的 Windows 工具链启用。
#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
// Linux 移植：此头文件来自 Windows SDK，Linux 目标应使用独立平台实现。
#  include <windows.h>
#endif

namespace MemoryBudget {

inline constexpr int minimumPackLaunchMb = 2048;

/// 保留当前可用物理内存的 20% 给堆外内存和系统。
inline qint64 heapLimitMb(qint64 availableMb) {
    return availableMb - availableMb / 5 - (availableMb % 5 != 0);
}

/// 当前可用物理内存（MB）；问不到返回 -1。
inline qint64 availablePhysicalMb() {
    // 测试缝：验证工程要在"这台机器刚好内存紧张"时也能稳定跑，不能因为宿主机负载
    // 突然多弹一个确认框就红。产品运行时不设这个变量。
    const int overridden = qEnvironmentVariableIntValue("WTFML_AVAILABLE_MB");
    if (overridden > 0) {
        return overridden;
    }
// Linux 移植：此分支只在 Windows 目标或指定的 Windows 工具链启用。
#ifdef Q_OS_WIN
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (GlobalMemoryStatusEx(&status)) {
        return static_cast<qint64>(status.ullAvailPhys / (1024 * 1024));
    }
#endif
    return -1;
}

/// 这次要的堆内存是否已经超过"当前可用物理内存"的 80%。
///
/// 留 20% 是给 JVM 元空间、显存映射、系统缓存和启动器自己的：Xmx 只是 Java 堆，
/// 进程实际占用会更大，把 100% 都算给堆一定会先卡死系统再失败。
inline bool lowMemory(qint64 xmxMb, qint64 availableMb) {
    return xmxMb > 0 && availableMb > 0 && xmxMb > heapLimitMb(availableMb);
}

/// 把"已经开着的那些实例各自要的堆"也算进来。
inline bool lowMemoryFor(int currentXmxMb, int alreadyRunningXmxMb, qint64 availableMb) {
    return lowMemory(qint64(currentXmxMb) + qMax(0, alreadyRunningXmxMb), availableMb);
}

/// 给其余实例预留堆预算，低内存选项按 256 MiB 刻度向下取整，最低为 2 GiB。
inline int lowPackLaunchMb(int balancedMb, int alreadyRunningMb, qint64 availableMb) {
    constexpr int stepMb = 256;
    const qint64 freeHeapMb = qMax(qint64(0), heapLimitMb(availableMb) - qMax(0, alreadyRunningMb));
    return static_cast<int>(qMax(qint64(minimumPackLaunchMb),
                                qMin(qint64(balancedMb), freeHeapMb) / stepMb * stepMb));
}

struct ModpackHints {
    int minimumMb = 0;
    int recommendedMb = 0;
};

/// Memory Settings 的客户端阈值与建议。禁用模组、关闭警告或缺配置时返回空值。
inline ModpackHints modpackHints(const QString &gameDir, qint64 totalMb = 0) {
    const QDir game(gameDir);
    QFile config(game.filePath(QStringLiteral("config/memorysettings.json")));
    constexpr qint64 maxConfigBytes = 64 * 1024;
    if (!config.open(QIODevice::ReadOnly) || config.size() > maxConfigBytes ||
        QDir(game.filePath(QStringLiteral("mods")))
            .entryList({QStringLiteral("memorysettings*.jar")}, QDir::Files).isEmpty()) {
        return {};
    }
    const QByteArray bytes = config.read(maxConfigBytes + 1);
    if (bytes.size() > maxConfigBytes || config.error() != QFileDevice::NoError) return {};

    // Cupboard 会在 JSON 中写入注释。保留字符串里的斜杠、引号和 URL。
    static const QRegularExpression comments(
        QStringLiteral(R"rx(("(?:[^"\\]|\\.)*")|//[^\r\n]*|/\*[\s\S]*?\*/)rx"));
    const QString json = QString::fromUtf8(bytes).replace(comments, QStringLiteral("\\1"));
    const QJsonObject settings = QJsonDocument::fromJson(json.toUtf8()).object();
    const QLatin1String warnings("disableWarnings");
    const QLatin1String minimum("minimumClient");
    if (settings.value(warnings).toObject().value(warnings).toBool()) return {};
    const int minimumMb = settings.value(minimum).toObject().value(minimum).toInt();
    ModpackHints hints;
    if (minimumMb >= 2500 && minimumMb <= 25000) hints.minimumMb = minimumMb;
    if (totalMb <= 0) return hints;

    QMap<int, int> recommendations;
    const auto values = settings.value(QStringLiteral("recommendedMemory")).toObject()
                            .value(QStringLiteral("memory values")).toArray();
    for (const QJsonValue &value : values) {
        const QString entry = value.toString();
        const qsizetype separator = entry.indexOf(QLatin1Char(':'));
        if (separator < 0) continue;
        const int systemMb = entry.left(separator).toInt();
        const int heapMb = entry.mid(separator + 1).toInt();
        if (systemMb > 0 && heapMb >= minimumPackLaunchMb && heapMb <= 65536) {
            recommendations.insert(systemMb, heapMb);
        }
    }
    if (recommendations.isEmpty()) return hints;

    // 与 Memory Settings 一致，在相邻物理内存档之间做线性插值。
    const int systemMb = static_cast<int>(qMin(totalMb, qint64(std::numeric_limits<int>::max())));
    const auto &ordered = recommendations;
    const auto upper = ordered.lowerBound(systemMb);
    if (upper == recommendations.cend()) {
        hints.recommendedMb = recommendations.last();
    } else if (upper == recommendations.cbegin()) {
        hints.recommendedMb = upper.value();
    } else {
        const auto lower = std::prev(upper);
        hints.recommendedMb = static_cast<int>(lower.value() +
            qint64(systemMb - lower.key()) * (upper.value() - lower.value()) /
                (upper.key() - lower.key()));
    }
    const QLatin1String maximum("maximumClient");
    const int maximumMb = settings.value(maximum).toObject().value(maximum).toInt();
    if (maximumMb >= qMax(hints.minimumMb, minimumPackLaunchMb)) {
        hints.recommendedMb = qMin(hints.recommendedMb, maximumMb);
    }
    return hints;
}

inline int modpackMinimumMb(const QString &gameDir) {
    return modpackHints(gameDir).minimumMb;
}

}  // namespace MemoryBudget


