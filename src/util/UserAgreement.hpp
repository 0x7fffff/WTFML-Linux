/**
 * @file UserAgreement.hpp
 * @brief 用户协议正文的加载（运行时资源，不进 `docs/`、不进 `.ts`）。
 *
 * 协议是**用户读的东西**：显示在「设置 → 关于 → 用户协议」里、随 exe 发布。文本放在
 * `assets/legal/user-agreement.zh-CN.txt` 与 `user-agreement.en.txt`（资源路径
 * `:/legal/user-agreement.…`）。
 *
 * 界面层不 include `src/`，所以正文由 `LauncherPreferencesController` 读出来交给
 * `MainWindowUI::setAboutUserAgreement()`；那一层读不到资源时不显示这一节。
 */

#pragma once

#include <QString>

namespace UserAgreement {

/// 协议正文（换行已统一为 `\n`，首尾空白已去掉）。资源读不到时返回空串。
/// @param language `"zh-CN"` / `"en"`；空 = 按界面语言（`UiLanguage::isEnglish()`），
///        英文那一份缺失时回落中文。
QString text(const QString &language = QString());

}  // namespace UserAgreement
