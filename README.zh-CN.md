<p align="center"><a href="README.md">English</a> | <b>简体中文</b></p>

<p align="center">
  <img src="assets/readme/hero.webp" alt="WTFML · Wonderful Tremendous Fantastic Minecraft Launcher" width="100%">
</p>

<p align="center">优雅、易用、一站式的现代 Minecraft 启动器。</p>

<p align="center">
  <a href="https://github.com/0x7fffff/WTFML-Linux/releases"><img src="assets/readme/download-zh.svg" alt="下载最新版" height="48"></a>
</p>

Ubuntu 24.04 x86-64 预览版。下载 AppImage，赋予执行权限后运行。没有 FUSE 时，可加 `--appimage-extract-and-run` 启动。本项目基于 [WTFML](https://github.com/Hyperlands/WTFML) 进行 Linux 移植。

<p align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL--3.0-blue" alt="许可：GPL-3.0"></a>
  <a href="https://hyperlands.github.io"><img src="https://img.shields.io/badge/%E5%AE%98%E7%BD%91-hyperlands.github.io-6C68BC" alt="官网"></a>
  <a href="https://discord.gg/FUWDcnDGVp"><img src="https://img.shields.io/badge/Discord-5865F2?logo=discord&amp;logoColor=white" alt="Discord"></a>
  <a href="https://x.com/WTFML_mc"><img src="https://img.shields.io/badge/@WTFML__mc-000000?logo=x&amp;logoColor=white" alt="X：@WTFML_mc"></a>
  <a href="https://www.youtube.com/@WTFML-mc"><img src="https://img.shields.io/badge/YouTube-FF0000?logo=youtube&amp;logoColor=white" alt="YouTube"></a>
</p>

<br>

## <img src="assets/readme/h-home.svg" alt="主页" height="40">

<p align="center">
  <img src="assets/readme/shot-home.webp" alt="主页：问候、每日一言、当前实例与启动按钮" width="100%">
</p>

## <img src="assets/readme/h-features.svg" alt="功能" height="40">

- **一站式**：原版、Fabric、Quilt、Forge、NeoForge 客户端，另有 Paper、Purpur、Spigot 服务端。
- **账号**：微软账号或离线账号，能存好几个随时切换，皮肤和披风也在这里换。
- **整合包**：导入 ZIP、mrpack、CurseForge 导出包和 MultiMC / Prism 实例；装了 7-Zip 还能导入 RAR、7z。
- **实例**：分组、收藏；模组、资源包、光影、数据包、存档、服务器列表都在一处管。
- **放心升级**：换新游戏版本时可以另存一份副本，也可以原地升级；原地升级前先做完整快照并校验，出了问题能回滚。
- **下载**：并发、断点续传、限速、代理；已有的文件先校验，能用就不再下。
- **Java**：找出本机装好的 Java，缺了就从 Adoptium 下一个。
- **服务端**：控制台、`server.properties` 编辑、白名单 / OP / 封禁、备份。
- **工具箱**：附魔顺序、坐标换算、信标、酿造、旗帜、彩色文本、服务器延迟等。
- **智能体**：接入兼容 OpenAI 接口的模型，陪你一起看日志和崩溃报告；不经你同意，什么都不改。
- **HUD**：只有一条输入条的小窗，选实例、启动、与智能体对话都在这里完成。
- **外观**：三套风景主题配磨砂玻璃，背景图和主题色都能换成自己的。

<details>
<summary><b>更多截图</b></summary>

<br>

<table>
  <tr>
    <td width="50%"><img src="assets/readme/shot-library.webp" alt="管理页"><br><sub>管理：实例列表与分组</sub></td>
    <td width="50%"><img src="assets/readme/shot-download.webp" alt="下载页"><br><sub>下载：游戏版本与加载器</sub></td>
  </tr>
  <tr>
    <td width="50%"><img src="assets/readme/shot-settings.webp" alt="设置页"><br><sub>设置：更改即时保存</sub></td>
    <td width="50%"><img src="assets/readme/shot-toolbox.webp" alt="工具箱"><br><sub>工具箱：常用计算与查询工具</sub></td>
  </tr>
  <tr>
    <td width="50%"><img src="assets/readme/shot-agent.webp" alt="智能体页"><br><sub>智能体：围绕当前实例对话</sub></td>
    <td width="50%"><img src="assets/readme/themes.webp" alt="同一个主页在三套主题下的样子"><br><sub>主题：暮色雪山、冰川碧湖、落日海崖</sub></td>
  </tr>
</table>

</details>

<details>
<summary><b>常见问题</b></summary>

<br>

**数据放在哪里**

游戏数据保存在所选的游戏文件夹，默认为 `~/.local/share/WTFML/.minecraft`。设置遵循 `XDG_CONFIG_HOME`，默认在 `~/.config/WTFML`。保存微软登录凭据需要解锁系统密钥环。

**日志在哪里**

`<游戏文件夹>/logs/wtfml.log`，每次启动重写一份。游戏自己的输出在单独的日志窗口里，不进这份文件。

**能同时开两个窗口吗**

同一个游戏文件夹同时只能开一个启动器窗口，第二个在打开前就会被拒绝；换一个游戏文件夹就可以。

**智能体的对话存在哪里**

Linux 的智能体数据保存在 XDG 数据目录的 `WTFML/agent` 下。会话正文可加密，密钥由系统密钥环保护。

</details>

## <img src="assets/readme/h-contributing.svg" alt="参与开发" height="40">

欢迎提 issue 和 PR。遇到问题时附上 `logs/wtfml.log`，能省很多来回。

- 构建、运行与目录结构：[docs/dev/BUILDING.md](docs/dev/BUILDING.md)
- 测试怎么跑：[docs/dev/TESTING.md](docs/dev/TESTING.md)
- 发版说明（中英两版）与 Discord 更新：[docs/dev/RELEASE_NOTES.md](docs/dev/RELEASE_NOTES.md)
- 文档索引：[docs/README.md](docs/README.md)
- 仓库规则（目录布局、文档、提交）：[AGENTS.md](AGENTS.md)

## <img src="assets/readme/h-contributors.svg" alt="贡献者" height="40">

<a href="https://github.com/Hyperlands/WTFML/graphs/contributors"><img src="https://contrib.rocks/image?repo=Hyperlands/WTFML" alt="贡献者"></a>

## <img src="assets/readme/h-license.svg" alt="许可" height="40">

WTFML 以 [GNU GPL v3](LICENSE) 发布。界面里的 Dancing Script 与霞鹜文楷遵循 SIL Open Font License；三套主题的风景照来自 Wikimedia Commons，作者与许可见 [assets/scenes/README.md](assets/scenes/README.md)。
