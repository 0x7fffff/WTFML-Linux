/**
 * @file AgentTerms.hpp
 * @brief 智能体使用条款的正文与版本号（运行时资源，不进 `docs/`、不进 `.ts`）。
 *
 * 条款是**用户读的东西**：显示在界面上、随 exe 发布。文本放在
 * `assets/agent/legal/terms.zh-CN.txt` 与 `terms.en.txt`（资源路径 `:/agent/legal/…`），
 * 首行 `Version: N` 是版本标记，显示时去掉。
 *
 * 同意记录不放在 profile 里（那是"这台机器上的这个人"同意过的，换模型服务不该重问一遍），
 * 走全局 `QSettings` 的 `Agent/UserTermsVersion`（见 `AgentSettings`）。
 */

#pragma once

#include <QString>

namespace AgentTerms {

/// 条款实质内容变化时 +1；只改措辞不必动。`AgentTermsTests` 比对两份文件首行与它一致。
int currentVersion();

/// 条款正文（已去掉首行版本标记）。
/// @param language `"zh-CN"` / `"en"`；空 = 按界面语言（`UiLanguage::isEnglish()`），
///        英文那一份缺失时回落中文。资源读不到时返回空串 —— 调用方据此不弹窗、不发送。
QString text(const QString &language = QString());

}  // namespace AgentTerms
