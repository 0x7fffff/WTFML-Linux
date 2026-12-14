# MC 百科模组名称索引

[mod-map.json](mod-map.json) 收录 33,375 条 MC 百科模组条目的编号及可用的中英文名称，数据整理于 2026 年 12 月 14 日。条目地址由 `https://www.mcmod.cn/class/{mcmod_id}.html` 生成，原作者署名及编辑记录见对应条目。

编号与名称来自 MC 百科及各条目的贡献者。WTFML 项目贡献者负责提取、合并和去重。MC 百科以 CC BY-NC-SA 3.0 许可开放的内容沿用该许可，条目另有声明时适用该声明。许可证链接和来源也写入 JSON 的 `attribution` 字段。仓库根目录的 GPL-3.0 用于启动器代码。[MC 百科](https://www.mcmod.cn/) · [CC BY-NC-SA 3.0](https://creativecommons.org/licenses/by-nc-sa/3.0/)

[verified-projects.json](verified-projects.json) 保存钠和苹果皮两组逐项核对的项目身份。平台记录来自公开项目页。[钠的百科条目](https://www.mcmod.cn/class/2785.html) · [钠的 Modrinth 项目](https://modrinth.com/mod/sodium) · [钠的 CurseForge 项目](https://www.curseforge.com/minecraft/mc-mods/sodium) · [苹果皮的百科条目](https://www.mcmod.cn/class/744.html) · [苹果皮的 Modrinth 项目](https://modrinth.com/mod/appleskin) · [苹果皮的 CurseForge 项目](https://www.curseforge.com/minecraft/mc-mods/appleskin)

启动器读取 `%LOCALAPPDATA%\WTFML` 下可选的 `mod-map.json` 和 `mod-map-project-urls.json`。在本地更新文件后重启启动器。数据格式为 `{"format":1,"entries":[...]}`，记录以 `mcmod_id` 关联，`modrinth_id` 为项目 ID 字符串，`curseforge_id` 为整数。网址列表用 `modrinth` 或 `curseforge` 字段，元素可以是地址字符串或带 `url` 的对象。

唯一名称匹配用于百科跳转和显示名称。详情页的下载来源切换使用已确认的项目 ID。一个百科条目的多个网页地址均可保留，项目 ID 重复归属时由索引忽略该映射。

## English

WTFML contributors extracted and deduplicated entry IDs and available names from MC百科 and its contributors. To find the original attribution and edit history, substitute the entry ID into `https://www.mcmod.cn/class/{mcmod_id}.html`. Content released by MC百科 under CC BY-NC-SA 3.0 retains that license. Individual notices apply where specified. [MC百科](https://www.mcmod.cn/) · [CC BY-NC-SA 3.0](https://creativecommons.org/licenses/by-nc-sa/3.0/)
