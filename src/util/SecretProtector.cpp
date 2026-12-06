/**
 * @file SecretProtector.cpp
 * @brief Windows DPAPI 和 Linux Secret Service 加密存储。
 */

#include "SecretProtector.hpp"

#include <QDebug>

// Linux 移植：此分支只在 Windows 目标或指定的 Windows 工具链启用。
#if defined(Q_OS_WIN)
// NOTE: windows.h 放在所有 Qt 头之后；NOMINMAX 给 std::min/std::max 让路。
#ifndef NOMINMAX
#define NOMINMAX
#endif
// Linux 移植：此头文件来自 Windows SDK，Linux 目标应使用独立平台实现。
#include <windows.h>
#include <dpapi.h>
#elif defined(Q_OS_LINUX)
#include <QDir>
#include <QLockFile>
#include <QMutex>
#include <QScopeGuard>
#include <QStandardPaths>
#include <limits>
#include <memory>
#pragma push_macro("signals")
#undef signals
#include <libsecret/secret.h>
#pragma pop_macro("signals")
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#endif

namespace SecretProtector {

QByteArray withMagic(const QByteArray &blob, const QByteArray &magic) {
    return magic + blob;
}

bool hasMagic(const QByteArray &stored, const QByteArray &magic) {
    return !magic.isEmpty() && stored.startsWith(magic);
}

// Linux 移植：此分支只在 Windows 目标或指定的 Windows 工具链启用。
#if defined(Q_OS_WIN)
namespace {
/// 调 DPAPI 的公共部分。out 用 LocalFree 还回去是微软的约定。
QByteArray dpapiCall(const QByteArray &input, bool protect, const wchar_t *description) {
    if (input.isEmpty()) {
        return {};
    }

    DATA_BLOB in{};
    in.pbData = reinterpret_cast<BYTE *>(const_cast<char *>(input.constData()));
    in.cbData = static_cast<DWORD>(input.size());

    DATA_BLOB out{};
    const BOOL ok = protect
                        ? CryptProtectData(&in, description, nullptr, nullptr, nullptr,
                                           CRYPTPROTECT_UI_FORBIDDEN, &out)
                        : CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr,
                                             CRYPTPROTECT_UI_FORBIDDEN, &out);
    if (ok == FALSE) {
        qWarning() << "DPAPI" << (protect ? "加密" : "解密") << "失败，错误码"
                   << int(GetLastError());
        return {};
    }

    const QByteArray result(reinterpret_cast<const char *>(out.pbData), int(out.cbData));
    LocalFree(out.pbData);
    return result;
}
}  // namespace
#elif defined(Q_OS_LINUX)
namespace {
constexpr int kKeyBytes = 32;
constexpr int kNonceBytes = 12;
constexpr int kTagBytes = 16;
constexpr auto kLinuxMagic = "WTFML-GCM-1\n";

const SecretSchema kSchema{
    "io.github.wtfml.LauncherKey", SECRET_SCHEMA_NONE,
    {{"version", SECRET_SCHEMA_ATTRIBUTE_STRING}, {nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING}},
    0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr
};

QByteArray loadKey(bool create) {
    static QMutex mutex;
    QMutexLocker guard(&mutex);
    QLockFile lock(QDir(QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation))
                       .filePath(QStringLiteral("wtfml-secret-service-key.lock")));
    // 串行化不同实例首次生成密钥，避免同时创建时覆盖先写入的一份。
    if (create && (QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation).isEmpty() ||
                   !lock.tryLock(2000))) return {};
    GError *error = nullptr;
    char *saved = secret_password_lookup_sync(&kSchema, nullptr, &error, "version", "1", nullptr);
    if (error) {
        g_error_free(error);
        if (saved) secret_password_free(saved);
        return {};
    }
    if (saved) {
        const auto key = QByteArray::fromBase64(QByteArray(saved), QByteArray::AbortOnBase64DecodingErrors);
        secret_password_free(saved);
        return key.size() == kKeyBytes ? key : QByteArray();
    }
    if (!create) return {};
    QByteArray key(kKeyBytes, Qt::Uninitialized);
    if (RAND_bytes(reinterpret_cast<unsigned char *>(key.data()), kKeyBytes) != 1) return {};
    auto encoded = key.toBase64();
    const auto wipe = qScopeGuard([&] { OPENSSL_cleanse(encoded.data(), size_t(encoded.size())); });
    const bool stored = secret_password_store_sync(&kSchema, SECRET_COLLECTION_DEFAULT,
        "WTFML data protection", encoded.constData(), nullptr, &error, "version", "1", nullptr);
    if (error) g_error_free(error);
    if (stored) return key;
    OPENSSL_cleanse(key.data(), size_t(key.size()));
    return {};
}

QByteArray cryptLinux(const QByteArray &payload, const QByteArray &magic, bool encrypt) {
    if (payload.size() > std::numeric_limits<int>::max() - kTagBytes) return {};
    QByteArray key = loadKey(encrypt);
    if (key.size() != kKeyBytes) return {};
    const auto wipeKey = qScopeGuard([&] { OPENSSL_cleanse(key.data(), size_t(key.size())); });
    QByteArray nonce(kNonceBytes, Qt::Uninitialized);
    QByteArray tag(kTagBytes, Qt::Uninitialized);
    QByteArrayView content(payload);
    if (encrypt) {
        if (RAND_bytes(reinterpret_cast<unsigned char *>(nonce.data()), kNonceBytes) != 1) return {};
    } else {
        if (payload.size() <= kNonceBytes + kTagBytes) return {};
        nonce = content.first(kNonceBytes).toByteArray();
        tag = content.last(kTagBytes).toByteArray();
        content = content.sliced(kNonceBytes, content.size() - kNonceBytes - kTagBytes);
    }

    std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> context(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    if (!context) return {};
    auto *ctx = context.get();
    if (EVP_CipherInit_ex(ctx, EVP_aes_256_gcm(), nullptr,
                         reinterpret_cast<const unsigned char *>(key.constData()),
                         reinterpret_cast<const unsigned char *>(nonce.constData()), encrypt ? 1 : 0) != 1) return {};
    const QByteArray authenticated = magic + kLinuxMagic;
    int ignored = 0;
    if (EVP_CipherUpdate(ctx, nullptr, &ignored,
            reinterpret_cast<const unsigned char *>(authenticated.constData()), int(authenticated.size())) != 1) return {};
    if (!encrypt && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, kTagBytes, tag.data()) != 1) return {};

    QByteArray output(content.size() + kTagBytes, Qt::Uninitialized);
    auto *raw = reinterpret_cast<unsigned char *>(output.data());
    int written = 0;
    int final = 0;
    if (EVP_CipherUpdate(ctx, raw, &written, reinterpret_cast<const unsigned char *>(content.data()), int(content.size())) != 1 ||
        EVP_CipherFinal_ex(ctx, raw + written, &final) != 1) {
        OPENSSL_cleanse(output.data(), size_t(output.size()));
        return {};
    }
    output.resize(written + final);
    if (!encrypt) return output;
    if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, kTagBytes, tag.data()) != 1) return {};
    return authenticated + nonce + output + tag;
}
}  // namespace
#endif

QByteArray protect(const QByteArray &plain, const QByteArray &magic) {
    if (plain.isEmpty() || magic.isEmpty()) {
        return {};
    }
// Linux 移植：此分支只在 Windows 目标或指定的 Windows 工具链启用。
#if defined(Q_OS_WIN)
    const QByteArray blob = dpapiCall(plain, true, L"WTFML 敏感数据");
    if (blob.isEmpty()) {
        return {};
    }
    return withMagic(blob, magic);
#elif defined(Q_OS_LINUX)
    return cryptLinux(plain, magic, true);
#else
    // Windows 是发布目标。别的平台上不假装有加密：返回空 = 拒绝保存。
    return {};
#endif
}

QByteArray unprotect(const QByteArray &stored, const QByteArray &magic) {
    if (!hasMagic(stored, magic)) {
        return {};
    }
// Linux 移植：此分支只在 Windows 目标或指定的 Windows 工具链启用。
#if defined(Q_OS_WIN)
    return dpapiCall(stored.mid(magic.size()), false, nullptr);
#elif defined(Q_OS_LINUX)
    const auto header = magic + kLinuxMagic;
    if (!stored.startsWith(header)) return {};
    return cryptLinux(stored.mid(header.size()), magic, false);
#else
    return {};
#endif
}

}  // namespace SecretProtector
