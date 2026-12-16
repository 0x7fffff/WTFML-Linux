/**
 * @file AgentAttachmentPolicy.hpp
 * @brief 发送前预检：模型能力、数量与大小、配额、路径形态、外发确认。
 *
 * 纯规则，不读盘不联网，输入是**编码结果**（`EncodedAttachment`）。先编码再预检：弹窗里列的
 * 数字就是真要发出去的数字，限额只有一套。
 *
 * Block（任何档位都拦）之后整轮不发请求；Confirm（点发送后弹一次，取消 = 不发）只由图片触发
 * —— 文本附件与输入框里打的字同一口径，不另弹。
 */

#pragma once

#include "AgentAttachmentStore.hpp"

#include <QList>
#include <QString>

#include <optional>

namespace AgentAttachmentPolicy {

enum class Severity { Block, Confirm };

struct Issue {
    Severity severity = Severity::Block;
    QString code;
    QString attachmentName;
    QString message;
};

/// 当前模型能不能收图片。`src/agent/` 不编译目录表，所以接口那边查好的结论由控制器传进来。
enum class ImageSupport { Supported, Unsupported, Unknown };

/// `imageInput`：auto / yes / no；`liveSupportsImages`：这个模型现在收不收图片的**实测结论**
/// （接口的模型列表自己声明，或向 `chat/completions` 发一张 2×2 像素图试出来的），查不到给 `nullopt`。
/// 用户声明最高优先；auto 查不到时是 Unknown（发送前由控制器先实测一次，不拿一次 400 换答案）。
/// 内置目录里的静态标记不参与判定：它会过期，`deepseek-flash` 就被旧标记坑过一次（#389）。
ImageSupport imageSupport(const QString &imageInput, std::optional<bool> liveSupportsImages);

struct Request {
    QString imageInput;
    /// 接口实测 / 声明的图片输入能力；`nullopt` = 还没结论。
    std::optional<bool> liveSupportsImages;
    /// deployment == "local" 或 baseUrl 是本机/局域网时为 false。
    bool cloudDeployment = false;
    bool imageEgressAcknowledged = false;
    bool strictEgress = false;
    QList<EncodedAttachment> items;
    qint64 sessionBytes = 0;
    qint64 sessionQuota = 0;
};

struct Result {
    QList<Issue> issues;

    bool hasBlock() const;
    bool needsConfirm() const;
};

Result evaluate(const Request &request);

}  // namespace AgentAttachmentPolicy
