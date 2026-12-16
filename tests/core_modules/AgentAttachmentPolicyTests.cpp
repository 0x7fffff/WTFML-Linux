/**
 * @file AgentAttachmentPolicyTests.cpp
 * @brief 发送前预检的十条 Block 与两条 Confirm（#389）。
 */

#include "Support.hpp"

#include "agent/AgentAttachmentPolicy.hpp"
#include "agent/AgentPaths.hpp"

#include <QCoreApplication>

namespace {

EncodedAttachment image(const QString &name, qint64 bytes) {
    EncodedAttachment item;
    item.fileName = name;
    item.mimeType = QStringLiteral("image/png");
    item.bytes = QByteArray(int(bytes), 'x');
    item.width = 1200;
    item.height = 800;
    return item;
}

EncodedAttachment text(const QString &name, qint64 bytes) {
    EncodedAttachment item;
    item.fileName = name;
    item.mimeType = QStringLiteral("text/plain");
    item.bytes = QByteArray(int(bytes), 'x');
    return item;
}

bool hasCode(const AgentAttachmentPolicy::Result &result, const QString &code,
             AgentAttachmentPolicy::Severity severity) {
    for (const AgentAttachmentPolicy::Issue &issue : result.issues) {
        if (issue.code == code && issue.severity == severity) return true;
    }
    return false;
}

AgentAttachmentPolicy::Request base() {
    AgentAttachmentPolicy::Request request;
    request.imageInput = QStringLiteral("yes");
    request.cloudDeployment = false;
    request.imageEgressAcknowledged = true;
    return request;
}

}  // namespace

void runAgentAttachmentPolicyTests() {
    using AgentAttachmentPolicy::ImageSupport;
    using AgentAttachmentPolicy::Severity;

    // ---------- §7.2 判定口径 ----------
    check(AgentAttachmentPolicy::imageSupport(QStringLiteral("yes"), false) == ImageSupport::Supported,
          "预检：用户声明支持时接口说不支持也放行");
    check(AgentAttachmentPolicy::imageSupport(QStringLiteral("no"), true) == ImageSupport::Unsupported,
          "预检：用户声明不支持时接口说支持也拦");
    check(AgentAttachmentPolicy::imageSupport(QStringLiteral("auto"), std::optional<bool>(true)) ==
              ImageSupport::Supported,
          "预检：auto 拿到接口结论且支持");
    check(AgentAttachmentPolicy::imageSupport(QStringLiteral("auto"), std::optional<bool>(false)) ==
              ImageSupport::Unsupported,
          "预检：auto 拿到接口结论且不支持");
    check(AgentAttachmentPolicy::imageSupport(QStringLiteral("auto"), std::nullopt) ==
              ImageSupport::Unknown,
          "预检：auto 还没结论按无法确认");

    // ---------- Block 十条 ----------
    {
        AgentAttachmentPolicy::Request request = base();
        request.imageInput = QStringLiteral("no");
        request.items = {image(QStringLiteral("a.png"), 1024)};
        const auto result = AgentAttachmentPolicy::evaluate(request);
        check(result.hasBlock() && hasCode(result, QStringLiteral("model_unsupported"), Severity::Block),
              "预检：模型不支持图片");
    }
    {
        AgentAttachmentPolicy::Request request = base();
        request.imageInput = QStringLiteral("auto");
        request.liveSupportsImages = std::nullopt;
        request.items = {image(QStringLiteral("a.png"), 1024)};
        const auto result = AgentAttachmentPolicy::evaluate(request);
        check(result.hasBlock() && hasCode(result, QStringLiteral("model_unknown"), Severity::Block),
              "预检：模型能力无法确认");
    }
    {
        // 内置目录里标了不支持、但接口实测支持：放行（deepseek-flash 就是这样被旧标记拦错的）。
        AgentAttachmentPolicy::Request request = base();
        request.imageInput = QStringLiteral("auto");
        request.liveSupportsImages = true;
        request.items = {image(QStringLiteral("a.png"), 1024)};
        const auto result = AgentAttachmentPolicy::evaluate(request);
        check(!result.hasBlock(), "预检：接口实测支持时不再按内置标记拦");
    }
    {
        AgentAttachmentPolicy::Request request = base();
        for (int i = 0; i < 9; ++i) request.items.append(image(QStringLiteral("a%1.png").arg(i), 1024));
        const auto result = AgentAttachmentPolicy::evaluate(request);
        check(hasCode(result, QStringLiteral("count_exceeded"), Severity::Block), "预检：超过 8 个附件");
    }
    {
        AgentAttachmentPolicy::Request request = base();
        request.items = {image(QStringLiteral("a.png"), 5 * 1024 * 1024)};
        const auto result = AgentAttachmentPolicy::evaluate(request);
        check(hasCode(result, QStringLiteral("too_large"), Severity::Block), "预检：单图超过 4 MB");
    }
    {
        AgentAttachmentPolicy::Request request = base();
        request.items = {text(QStringLiteral("a.txt"), 300 * 1024)};
        const auto result = AgentAttachmentPolicy::evaluate(request);
        check(hasCode(result, QStringLiteral("text_too_large"), Severity::Block),
              "预检：单个文本超过 256 KB");
    }
    {
        AgentAttachmentPolicy::Request request = base();
        for (int i = 0; i < 6; ++i) request.items.append(image(QStringLiteral("a%1.png").arg(i), 4 * 1024 * 1024));
        const auto result = AgentAttachmentPolicy::evaluate(request);
        check(hasCode(result, QStringLiteral("total_too_large"), Severity::Block),
              "预检：本轮合计超过 20 MB");
    }
    {
        AgentAttachmentPolicy::Request request = base();
        request.items = {image(QStringLiteral("a.png"), 1024)};
        request.sessionBytes = 64 * 1024 * 1024 - 512;
        request.sessionQuota = 64 * 1024 * 1024;
        const auto result = AgentAttachmentPolicy::evaluate(request);
        check(hasCode(result, QStringLiteral("quota_exceeded"), Severity::Block), "预检：会话配额已满");
    }
    {
        AgentAttachmentPolicy::Request request = base();
        EncodedAttachment broken = image(QStringLiteral("a.png"), 0);
        broken.problem = QCoreApplication::translate("AgentAttachmentStore", "无法读取这张图片");
        request.items = {broken};
        const auto result = AgentAttachmentPolicy::evaluate(request);
        check(hasCode(result, QStringLiteral("not_readable"), Severity::Block), "预检：解码失败");
    }
    {
        AgentAttachmentPolicy::Request request = base();
        EncodedAttachment item = image(QStringLiteral("id_rsa.png"), 1024);
        item.sourcePath = QStringLiteral("C:/somewhere/my_token_backup.png");
        request.items = {item};
        const auto result = AgentAttachmentPolicy::evaluate(request);
        check(hasCode(result, QStringLiteral("credential_path"), Severity::Block), "预检：凭据形态的文件名");
    }
    {
        AgentAttachmentPolicy::Request request = base();
        EncodedAttachment item = image(QStringLiteral("shot.png"), 1024);
        item.sourcePath = AgentPaths::dataDir() + QStringLiteral("/sessions/x.json");
        request.items = {item};
        const auto result = AgentAttachmentPolicy::evaluate(request);
        check(hasCode(result, QStringLiteral("inside_data_dir"), Severity::Block),
              "预检：数据目录内的路径");
    }

    // ---------- Confirm 两条 ----------
    {
        AgentAttachmentPolicy::Request request = base();
        request.cloudDeployment = true;
        request.imageEgressAcknowledged = false;
        request.items = {image(QStringLiteral("a.png"), 1024)};
        const auto result = AgentAttachmentPolicy::evaluate(request);
        check(!result.hasBlock() && result.needsConfirm() &&
                  hasCode(result, QStringLiteral("cloud_first_time"), Severity::Confirm),
              "预检：云端首次发图片要确认");
    }
    {
        AgentAttachmentPolicy::Request request = base();
        request.cloudDeployment = false;
        request.imageEgressAcknowledged = true;
        request.strictEgress = true;
        request.items = {image(QStringLiteral("a.png"), 1024)};
        const auto result = AgentAttachmentPolicy::evaluate(request);
        check(!result.hasBlock() && hasCode(result, QStringLiteral("strict_egress"), Severity::Confirm),
              "预检：严格模式每次都确认");
    }
    {
        AgentAttachmentPolicy::Request request = base();
        request.cloudDeployment = false;
        request.items = {image(QStringLiteral("a.png"), 1024)};
        const auto result = AgentAttachmentPolicy::evaluate(request);
        check(!result.hasBlock() && !result.needsConfirm(), "预检：本地部署不确认");
    }
    {
        AgentAttachmentPolicy::Request request = base();
        request.cloudDeployment = true;
        request.imageEgressAcknowledged = false;
        request.items = {text(QStringLiteral("a.txt"), 1024)};
        const auto result = AgentAttachmentPolicy::evaluate(request);
        check(!result.hasBlock() && !result.needsConfirm(), "预检：只有文本附件不确认");
    }
}
