/**
 * @file AgentModelClient.hpp
 * @brief 模型客户端的抽象接口（Stage 1A 只有 OpenAI-compatible 实现）。
 *
 * 信号约定：
 * - `textDelta` / `reasoningDelta` 只带增量文本；
 * - `finished` 带完整回复与用量；
 * - `failed` 的 `Agent::Error` 负责分类、是否可重试、`Retry-After`；
 * - 取消/切换会话后旧 `requestId` 的回调由上层丢弃。
 */

#pragma once

#include "AgentTypes.hpp"

#include <QObject>
#include <QStringList>

#include <optional>

namespace Agent {

/// `GET /models` 里的一条：服务端给的模型 id，以及它自己声明的能力与上限。
/// 未声明或超出设置页范围的上限留 0，调用方据此使用内置清单或默认值。
struct ModelInfo {
    QString id;
    /// 上下文上限（token，输入与输出合计）；0 = 服务端没给。
    int contextWindow = 0;
    /// 单次输出上限（token，即服务端接受的 `max_tokens` 上限）；0 = 服务端没给。
    int maxOutput = 0;
    /// 服务端给的显示名（`name` / `display_name`）；空 = 没给，界面直接显示 id。
    QString name;
    /// 服务端自己声明的「收不收图片」（`input_modalities`、`architecture` 等字段）；
    /// 没声明就是 `nullopt`，由调用方去实测，不按名字猜（#389）。
    std::optional<bool> supportsImages;
};

}  // namespace Agent

Q_DECLARE_METATYPE(Agent::ModelInfo)

class AgentModelClient : public QObject {
    Q_OBJECT

public:
    explicit AgentModelClient(QObject *parent = nullptr) : QObject(parent) {}

    virtual void start(const Agent::ModelRequest &request) = 0;
    virtual void cancel(const QString &requestId) = 0;

    /// “测试连接”：只报告成功/HTTP 状态/耗时，不显示 key 或响应正文。
    virtual void testConnection(const Agent::ModelRequest &request) = 0;

    /// 列模型（`GET /models`）。设置页选完厂商/填完 key 后调一次，用来填「模型」下拉。
    /// 默认实现什么都不做 —— 不支持这条路的后端（或测试替身）就让它静默失败，
    /// 调用方回落到内置清单（`AgentProviderCatalog`）。
    virtual void listModels(const Agent::ModelRequest &request) { Q_UNUSED(request); }

    /// 图片输入实测（#389）：向 `POST /chat/completions` 发一条只带一张 2×2 像素图片的最小请求，
    /// 看这个模型收不收图片。目录与模型列表都可能是旧的，这一条才是「这个模型现在收不收」。
    /// 默认实现什么都不做（静默失败）；调用方必须自己兜住「没回音」，不能卡住发送。
    virtual void probeImageSupport(const Agent::ModelRequest &request) { Q_UNUSED(request); }

signals:
    void textDelta(const QString &requestId, const QString &text);
    void reasoningDelta(const QString &requestId, const QString &text);
    void finished(const QString &requestId, const Agent::ModelReply &reply);
    void failed(const QString &requestId, const Agent::Error &error);
    /// 每次实际聊天 HTTP 请求结束时发出，含重试、失败和取消。
    void requestUsageRecorded(const QString &sessionId, const Agent::RequestUsage &record);
    /// 端点拒绝 `stream_options.include_usage`（去掉后重试成功）。上层据此写进配置，
    /// 下次启动直接不发这个选项。
    void streamUsageUnsupported(const QString &profileId);
    void connectionTested(const QString &requestId, bool ok, int httpStatus,
                          const QString &summary);
    /// 列模型的结果：`models` 里是服务端给的 id 与它声明的能力与上限（去重、按 id 排序之外不做加工）。
    void modelsListed(const QString &requestId, bool ok, const QList<Agent::ModelInfo> &models,
                      const QString &summary);
    /// 图片输入实测的结果：`ok` 为真时 `supported` 就是答案（模型收 / 不收图片）；
    /// `ok` 为假 = 没测出结论（认证失败、限流、网络错误、端点没明说原因），`summary` 写原因。
    void imageSupportProbed(const QString &requestId, bool ok, bool supported,
                            const QString &summary);
    /// 带图片的对话请求被端点按「不收图片」拒掉：上层据此记住这个模型不收图片。
    void imageInputRejected(const QString &profileId, const QString &model);
};
