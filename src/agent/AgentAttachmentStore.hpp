/**
 * @file AgentAttachmentStore.hpp
 * @brief 用户显式附加的图片与文本附件：编码（重编码 / 脱敏）、落盘、读取、data URL 与缩略图。
 *
 * 【为什么走「用户显式附加」而不是工具通道】
 *
 * 工具通道要动 `AgentToolResult`、`Kind::Binary` 硬阻断和审批矩阵，还会把「模型自己想读什么」
 * 和「用户想让它看什么」混成一条路。这里只有一条路：用户在输入框里亲手放进去的东西。
 *
 * 【先编码再预检】
 *
 * 预检只看落盘字节，限额只有一套，弹窗里列的数字就是真要发出去的数字。落盘只存副本、不留
 * 原路径：原文件在采集时解码进内存，之后改名删除都不影响已发与回放。
 *
 * 【去元数据靠重编码】
 *
 * 图片一律重新编码（有 alpha 用 PNG，否则 JPEG q=88，长边 ≤ 1568）：EXIF、GPS、设备信息、
 * 文本块全部消失。代价是动图、HDR、ICC 色彩管理丢失 —— 只收静态图。
 *
 * 与 `AgentArtifactStore` 同层同习惯：自带 `root`，测试传临时目录。
 */

#pragma once

#include "AgentTypes.hpp"

#include <QByteArray>
#include <QHash>
#include <QImage>
#include <QSize>
#include <QString>
#include <QStringList>

struct EncodedAttachment {
    QString fileName;
    QString sourcePath;         ///< 来自磁盘时才有
    QString mimeType;           ///< image/png | image/jpeg | text/plain
    QByteArray bytes;           ///< 落盘内容：图片已重编码，文本已脱敏
    int width = 0;
    int height = 0;
    QStringList redactedKinds;  ///< 文本附件里遮挡掉的凭据类别
    QString problem;            ///< 非空 = 这一个没编出来
};

class AgentAttachmentStore {
public:
    explicit AgentAttachmentStore(const QString &root = QString());

    void setRoot(const QString &root);
    QString root() const { return m_root; }
    QString sessionDir(const QString &sessionId) const;

    /// 原图尺寸闸门：长边 > 4096 或总像素 > 16 M 直接拒，不静默缩。读盘前先问它。
    static bool checkSourceSize(const QSize &size, QString *problem);
    /// 纯内存：闸门、缩放、选格式、编码。失败写 `out->problem`。
    static void encodeImage(const QImage &image, const QString &fileName, EncodedAttachment *out);
    /// 纯内存：脱敏、UTF-8。失败写 `out->problem`。
    static void encodeText(const QString &text, const QString &fileName, EncodedAttachment *out);

    /// 配额复核、加密、落盘。
    bool put(const QString &sessionId, bool encrypted, const EncodedAttachment &encoded,
             Agent::Attachment *out, QString *problem = nullptr);
    bool read(const QString &sessionId, const Agent::Attachment &attachment, QByteArray *bytes,
              QString *problem = nullptr);
    /// 图片 → data URL，按 sha256 缓存，上限 64 MB。
    bool dataUrl(const QString &sessionId, const Agent::Attachment &attachment, QString *url,
                 QString *problem = nullptr);
    /// 文本附件 → 正文。
    bool text(const QString &sessionId, const Agent::Attachment &attachment, QString *text,
              QString *problem = nullptr);
    /// ≤ 96 px 长边的缩略图，内存缓存最多 128 条。读不到时给一张空图（界面画灰底占位）。
    QImage thumbnail(const QString &sessionId, const Agent::Attachment &attachment);

    qint64 sessionBytes(const QString &sessionId) const;
    static qint64 defaultSessionQuotaBytes();   // 64 MB，与 artifacts 对齐
    void setSessionQuotaBytes(qint64 bytes) { m_sessionQuotaBytes = bytes; }
    qint64 sessionQuotaBytes() const { return m_sessionQuotaBytes; }
    void clearCaches();
    bool removeSession(const QString &sessionId);

    /// 单条消息最多几个附件（预检与界面共用同一个数）。
    static int maxAttachments();
    /// 单张图片重编码后的上限（字节）。
    static qint64 maxImageBytes();
    /// 单个文本附件的上限（字节）。
    static qint64 maxTextBytes();
    /// 单条消息的合计上限（字节）。
    static qint64 maxTotalBytes();
    /// 重编码后长边缩到多少。
    static int encodeLongEdge();

private:
    QString pathFor(const QString &sessionId, const QString &attachmentId) const;
    void rememberDataUrl(const QString &key, const QString &url);
    void rememberThumbnail(const QString &key, const QImage &image);

    QString m_root;
    qint64 m_sessionQuotaBytes = defaultSessionQuotaBytes();
    QHash<QString, QString> m_dataUrls;
    QStringList m_dataUrlOrder;
    qint64 m_dataUrlBytes = 0;
    QHash<QString, QImage> m_thumbnails;
    QStringList m_thumbnailOrder;
};
