/**
 * @file Elevation.hpp
 * @brief 「这个文件夹要管理员才能写」的判据、以及向 Windows 索取一次写权限的入口。
 *
 * 【为什么需要这一层】
 *
 * 游戏目录落在 `Users:(RX)` 这种 ACL 下（`D:\WTFtest2` 就是这样）时，本程序建目录、
 * 写库、补客户端全部返回 `ERROR_ACCESS_DENIED`。这些失败在下游被当成"下载失败 / 网络错误"，
 * 用户看到的是一串文件名，智能体也只能猜"磁盘满 / 只读 / 杀软"。这一层回答两件事：
 *
 * 1. 现在能不能写（`probeWrite`：真建一个临时目录再删掉，不信任何缓存）；
 * 2. 不能写的时候，怎么向 Windows 要一次权限（`grantWriteAcl`：`ShellExecuteEx(runas)`
 *    拉起本程序的管理员副本，由它给这个文件夹加一条「当前用户可修改」的继承 ACE）。
 *
 * 权限落在文件系统上，所以**一次授权之后永久有效**：重启启动器、重启游戏都还在，
 * 本程序自己始终以普通用户身份运行，游戏也不提权。
 *
 * 进程**不能给自己提权**（清单是 `asInvoker`，`CreateProcess` 拉自己仍是普通权限），
 * 只有 `ShellExecuteEx` 的 `runas` 会让系统弹 UAC。所以这里永远是新进程：一次性授权用完即退。
 *
 * 限制：exFAT / FAT32 / 网络盘没有 ACL，`supportsAcl()` 为假，这种盘上只能把游戏目录换到
 * 本机 NTFS 盘，或以管理员身份手动运行启动器；UAC 被组策略或安全软件禁用时同上。
 */

#pragma once

#include <QString>
#include <QtGlobal>

namespace Elevation {

/// 写探针的结论。
enum class WriteAccess {
    Writable,  ///< 能在该路径（或它最近的已存在祖先）里建目录。
    Denied,    ///< 存在但没有权限（ACL 拒绝 / 只读卷 / 只读属性）。
    Missing,   ///< 路径与它的所有祖先都不存在（盘不在）。
    Unknown,   ///< 其它失败（磁盘满、设备错误……），原因在 detail 里。
};

/// 真建一个临时目录再删掉，判定这个路径现在能不能写。@p path 可以还不存在。
WriteAccess probeWrite(const QString &path, QString *detail = nullptr);

/// `probeWrite(path) == Writable` 的简写。
bool writable(const QString &path);

/// 这个路径所在的卷支持设置 ACL 吗（NTFS / ReFS 才算）。
bool supportsAcl(const QString &path);

/// 让路径落到最近一个**已经存在**的祖先（`probeWrite` / `supportsAcl` 都问它）。
QString nearestExistingDir(const QString &path);

/// 本进程是不是已经在管理员上下文里跑。
bool isProcessElevated();

/// 当前用户（本进程令牌里的用户）的 SID 字符串，形如 `S-1-5-21-…`；取不到返回空。
QString currentUserSid();

/// 向 Windows 要一次管理员确认，由本程序的管理员副本给 @p root 加一条
/// 「当前用户可修改」的继承 ACE（`(OI)(CI)M`）。阻塞到那份副本退出。
/// @return 授权成功且探针通过返回 true；用户点了「否」、或提权失败返回 false，
///         原因写进 @p problem（用户取消时是「已取消」）。
bool grantWriteAcl(const QString &root, QString *problem = nullptr);

/// `main.cpp` 的 `--fs-grant-acl=` 分支调它：给 @p root 加一条授权 @p sidText 可修改的
/// 继承 ACE，失败则扫一遍子树逐个补。返回进程退出码（0 = 成功）。
/// @p parentPid 是调用方启动器的 PID（由 `--fs-grant-parent=` 传入）；非 0 时核对父进程
/// 确实是本程序的普通启动器进程，防止任意本机程序直接构造命令行借 UAC 授权。
int runGrantAclChild(const QString &root, const QString &sidText, quint32 parentPid = 0);

}  // namespace Elevation
