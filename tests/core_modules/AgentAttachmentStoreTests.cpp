/**
 * @file AgentAttachmentStoreTests.cpp
 * @brief 附件编码 / 落盘 / 读取往返（#389）。
 */

#include "Support.hpp"

#include "agent/AgentAttachmentStore.hpp"
#include "agent/AgentSessionCrypto.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QTemporaryDir>

namespace {

QImage solidImage(int width, int height, bool alpha) {
    QImage image(width, height, alpha ? QImage::Format_ARGB32 : QImage::Format_RGB32);
    image.fill(alpha ? QColor(10, 20, 30, 128) : QColor(10, 20, 30));
    return image;
}

}  // namespace

void runAgentAttachmentStoreTests() {
    QTemporaryDir fixture;
    AgentAttachmentStore store(fixture.path());
    QString problem;

    // ---------- 原图尺寸闸门 ----------
    check(!AgentAttachmentStore::checkSourceSize(QSize(5000, 100), &problem) &&
              problem.contains(QStringLiteral("长边上限")),
          "附件：原图长边超闸门被拒", problem);
    check(!AgentAttachmentStore::checkSourceSize(QSize(4096, 4096), &problem) &&
              problem.contains(QStringLiteral("百万像素上限")),
          "附件：总像素超闸门被拒", problem);
    check(AgentAttachmentStore::checkSourceSize(QSize(4000, 3000), &problem),
          "附件：闸门内的尺寸放行", problem);

    // ---------- 图片编码：不透明 → JPEG、带 alpha → PNG、长边缩到 1568 ----------
    EncodedAttachment opaque;
    AgentAttachmentStore::encodeImage(solidImage(800, 600, false), QStringLiteral("shot.png"), &opaque);
    check(opaque.problem.isEmpty() && opaque.mimeType == QLatin1String("image/jpeg") &&
              opaque.width == 800 && opaque.height == 600 && !opaque.bytes.isEmpty(),
          "附件：不透明图片重编码成 JPEG", opaque.problem);

    EncodedAttachment alpha;
    AgentAttachmentStore::encodeImage(solidImage(64, 64, true), QStringLiteral("logo.png"), &alpha);
    check(alpha.problem.isEmpty() && alpha.mimeType == QLatin1String("image/png"),
          "附件：带 alpha 的图片重编码成 PNG", alpha.problem);

    EncodedAttachment big;
    AgentAttachmentStore::encodeImage(solidImage(3136, 1568, false), QStringLiteral("map.jpg"), &big);
    check(big.problem.isEmpty() && big.width == 1568 && big.height == 784,
          "附件：长边缩到 1568（等比）",
          QStringLiteral("%1x%2").arg(big.width).arg(big.height));

    // ---------- 去元数据：重编码后没有任何文本块 ----------
    {
        QImage tagged = solidImage(120, 90, false);
        tagged.setText(QStringLiteral("Comment"), QStringLiteral("EXIF-ish payload"));
        EncodedAttachment stripped;
        AgentAttachmentStore::encodeImage(tagged, QStringLiteral("tagged.png"), &stripped);
        const QImage decoded = QImage::fromData(stripped.bytes);
        check(stripped.problem.isEmpty() && !decoded.isNull() && decoded.textKeys().isEmpty(),
              "附件：重编码后文本块全部消失",
              decoded.textKeys().join(QLatin1Char(',')));
    }

    // ---------- 文本编码：脱敏后落盘 ----------
    EncodedAttachment text;
    AgentAttachmentStore::encodeText(QStringLiteral("token=sk-abcdefghijklmnopqrstuvwxyz\n正文一行"),
                                     QStringLiteral("pasted-text-1.txt"), &text);
    check(text.problem.isEmpty() && text.mimeType == QLatin1String("text/plain") &&
              !text.redactedKinds.isEmpty() &&
              !QString::fromUtf8(text.bytes).contains(QStringLiteral("sk-abcdefghijklmnopqrstuvwxyz")),
          "附件：文本脱敏后编码", text.problem);

    // ---------- put / read 往返 ----------
    Agent::Attachment stored;
    check(store.put(QStringLiteral("s1"), false, opaque, &stored, &problem),
          "附件：明文会话落盘", problem);
    check(stored.bytes == opaque.bytes.size() && stored.fileName == QLatin1String("shot.png") &&
              !stored.sha256.isEmpty() && !stored.id.isEmpty(),
          "附件：元数据写对");
    QByteArray bytes;
    check(store.read(QStringLiteral("s1"), stored, &bytes, &problem) && bytes == opaque.bytes,
          "附件：读回与落盘一致", problem);

    // ---------- 加密会话往返 ----------
    Agent::Attachment sealed;
    check(store.put(QStringLiteral("s2"), true, alpha, &sealed, &problem), "附件：加密会话落盘", problem);
    {
        QFile file(store.sessionDir(QStringLiteral("s2")) + QLatin1Char('/') + sealed.id +
                   QStringLiteral(".img"));
        QByteArray onDisk;
        if (file.open(QIODevice::ReadOnly)) onDisk = file.readAll();
        check(AgentSessionCrypto::isEncryptedBody(onDisk), "附件：加密会话落盘字节是密文");
    }
    check(store.read(QStringLiteral("s2"), sealed, &bytes, &problem) && bytes == alpha.bytes,
          "附件：加密会话读回", problem);

    // ---------- dataUrl 缓存命中（删掉文件后仍能取到） ----------
    QString url;
    check(store.dataUrl(QStringLiteral("s1"), stored, &url, &problem) &&
              url.startsWith(QStringLiteral("data:image/jpeg;base64,")),
          "附件：图片 data URL", problem);
    QFile::remove(store.sessionDir(QStringLiteral("s1")) + QLatin1Char('/') + stored.id +
                  QStringLiteral(".img"));
    QString cached;
    check(store.dataUrl(QStringLiteral("s1"), stored, &cached, &problem) && cached == url,
          "附件：data URL 按 sha256 命中缓存", problem);

    // ---------- 文本附件读回正文 ----------
    Agent::Attachment storedText;
    check(store.put(QStringLiteral("s1"), false, text, &storedText, &problem), "附件：文本落盘", problem);
    QString body;
    check(store.text(QStringLiteral("s1"), storedText, &body, &problem) &&
              body.contains(QStringLiteral("正文一行")),
          "附件：文本附件读回正文", problem);

    // ---------- 缩略图 ----------
    const QImage thumb = store.thumbnail(QStringLiteral("s2"), sealed);
    check(!thumb.isNull() && qMax(thumb.width(), thumb.height()) <= 96, "附件：缩略图长边 ≤ 96");

    // ---------- 配额：先算后写，超了拒新增 ----------
    AgentAttachmentStore tight(fixture.path() + QStringLiteral("/tight"));
    tight.setSessionQuotaBytes(alpha.bytes.size() + 256);
    Agent::Attachment first;
    check(tight.put(QStringLiteral("q"), false, alpha, &first, &problem), "附件：配额内第一个写得进去", problem);
    Agent::Attachment second;
    check(!tight.put(QStringLiteral("q"), false, big, &second, &problem) &&
              problem.contains(QStringLiteral("会话附件已占满")),
          "附件：超配额拒绝新增", problem);
    check(tight.read(QStringLiteral("q"), first, &bytes, &problem), "附件：已写好的照旧可读", problem);

    // ---------- removeSession 清目录 ----------
    check(store.removeSession(QStringLiteral("s1")) &&
              !QDir(store.sessionDir(QStringLiteral("s1"))).exists(),
          "附件：删除会话清目录");
    store.clearCaches();
}
