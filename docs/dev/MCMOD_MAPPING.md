# 模组中文名映射表

本文说明如何为 WTFML 整理带 MC 百科链接的模组中文名映射表。

## 生成表格

在仓库根目录运行 [构建脚本](../../tools/build-mcmod-map.py)。脚本使用 Python 3 标准库，输出 UTF-8 JSON。启动器的下载模块已经使用 Qt 的 `QJsonDocument` 读取资源元数据，接入时可以直接解析 JSON，并按平台与项目 ID 查找。生成表目前供维护者审核和后续接入。

### 按站点地图自动采集

```powershell
python tools/build-mcmod-map.py --from-sitemap --online --continuous
```

脚本从 [MC 百科站点地图](https://www.mcmod.cn/sitemap.xml) 取得模组链接，去重后按条目编号从小到大处理。站点地图和条目读取共用每轮请求额度。结果写到 `build/tmp-WTFML-mcmod/mod-map-sitemap.json`，其中 `sitemap_cursor` 记录最后一个处理完成的编号。连续模式每轮写入进度、休息至少 5 秒后自动继续，处理完索引就退出。按 Ctrl+C 可以停止，下次运行同一条命令会复用进度和缓存。省略 `--continuous` 时只跑一轮。

缓存目录内的站点地图决定本次要处理的编号范围。子索引按字节分段保存，下载被打断后，同一条命令会接着下载。脚本拿齐子索引再开始查条目，也可以把已下载的 `sitemap.xml` 和各 `sitemap数字.xml` 放进缓存目录。需要换用新的站点地图快照时，可以用 `--cache-dir` 选择新缓存，再用 `--output` 生成一份新表。

### 两人分段采集

`--stop-at` 包含指定编号。编号没有收录时，采到边界内最后一个有效条目就结束。两边可使用同一份已下载的站点地图副本。

有正序进度的一方先用 Ctrl+C 停下旧命令，再接着采到 16999。

```powershell
python tools/build-mcmod-map.py --from-sitemap --online --continuous --curseforge-mirror --stop-at 16999
```

另一方从站点地图中的最大编号倒着采到 17000，进度写到 `build/tmp-WTFML-mcmod/mod-map-sitemap-reverse.json`，缓存写到 `build/tmp-WTFML-mcmod-cache-reverse/`。补查倒序结果时保留 `--reverse` 并去掉 `--stop-at`。

```powershell
python tools/build-mcmod-map.py --from-sitemap --online --continuous --curseforge-mirror --reverse --stop-at 17000
```

两边结束后，把两份表放到同一个工作区，再离线合并。合并按百科编号去重，字段冲突会提示核对，结果写到 `build/tmp-WTFML-mcmod/mod-map-merged.json`。

```powershell
python tools/build-mcmod-map.py --merge build/tmp-WTFML-mcmod/mod-map-sitemap.json build/tmp-WTFML-mcmod/mod-map-sitemap-reverse.json
```

### 指定条目

可直接在命令里填一个或多个编号。编号取自条目地址，例如 `class/2785.html` 对应 `2785`。结果默认写到 `build/tmp-WTFML-mcmod/mod-map-by-id.json`。

```powershell
python tools/build-mcmod-map.py --ids 2785 --online
```

需要保存或共享清单时，把条目写到 `build/tmp-WTFML-mcmod/seed.json`。随后运行 `python tools/build-mcmod-map.py --online` 即可读取这份清单，结果写到 `build/tmp-WTFML-mcmod/mod-map.json`。

```json
{
  "format": 1,
  "entries": [
    {"mcmod_id": 2785}
  ]
}
```

把已另存的网页放到缓存目录，命名为 `<百科编号>.html`，然后运行以下命令。生成结果也可以作为下一次的输入，已有人工填写的字段优先。

```powershell
python tools/build-mcmod-map.py --input build/tmp-WTFML-mcmod/seed.json --output build/tmp-WTFML-mcmod/mod-map.json
```

默认完全离线，网页缓存放在 `build/tmp-WTFML-mcmod-cache/`，可用 `--cache-dir` 指定目录。联网首次访问百科前检查 `robots.txt`，连续运行时每隔 15 分钟按需刷新。百科与 CurseForge 查询可以同时运行，同一站点逐个请求。百科请求至少间隔 2 秒，站点要求更长时按站点间隔执行。平台 API 请求至少间隔 3 秒。所有站点合计每轮默认最多 12 个请求，连续模式默认每轮最多 30 个，额度可用 `--max-requests` 调整。连续模式复用已解析的站点地图。

条目或项目遇到 HTTP 502、503 或 504 时，额度允许就等至少 8 秒重试一次，仍失败则留待补查并继续。百科条目失败会记入表中的 `sitemap_retry`。遇到限流、服务器要求等待、必要索引失败或同一站点连续三项出现网关错误时，脚本保存进度后停止联网。

## 字段和核对

| 字段 | 含义 |
| --- | --- |
| `mcmod_id` | MC 百科条目编号，整数。 |
| `name_zh` | 中文名称。 |
| `name_en` | 原名，通常为英文。 |
| `curseforge_id` | CurseForge 项目编号，整数。 |
| `modrinth_id` | Modrinth 的 8 位项目 ID。 |

条目链接按 `https://www.mcmod.cn/class/<mcmod_id>.html` 重建。新版生成和合并结果省略 `source_url`，旧表仍可作为续跑、补查和合并的输入。

缺少的字段省略。脚本根据百科条目里的项目链接查询。Modrinth 每次最多合并 20 个不同的 slug。CurseForge 按 slug 精确查询，有 `CURSEFORGE_API_KEY` 时走官方接口。没有密钥时可显式加 `--curseforge-mirror` 使用 [MCIM](https://www.mcimirror.top/guide/platform/curseforge)，镜像请求共用现有的间隔与额度。链接有多个候选时提示人工核对，也可以在平台项目页查到编号后直接填写。脚本遇到重复的平台 ID 会保留候选供检查，并返回失败状态。

要给现有站点地图映射表补查平台 ID，可运行下方命令。补查从现有缓存读取百科网页，另会重试 `sitemap_retry` 记录的条目。补查保留正常采集的 `sitemap_cursor`。

```powershell
python tools/build-mcmod-map.py --from-sitemap --resolve-pending --online --continuous --curseforge-mirror
```

### 核对合并表的缺失项目 ID

用本地带平台 ID 的完整表核对。正序缓存使用默认目录，倒序缓存可以直接从原压缩包读取。报告列出每个平台的缺失项、可查的项目链接、多个候选和已有 ID 的重复归属。

```powershell
python tools/build-mcmod-map.py --audit-platform-ids build/tmp-WTFML-mcmod/mod-map-merged.json --audit-zip 'D:/Downloads/tmp-WTFML-mcmod (1).zip' --audit-modrinth
```

去掉 `--audit-modrinth` 可全程离线。启用时，每批最多核对 40 个候选链接，请求至少间隔 1 秒，遇到接口限流保存进度。报告写入 `build/tmp-WTFML-mcmod/mod-map-platform-audit.json`，再次运行会复用已核对的批次。要重新查一遍，可用 `--output` 指定新报告。报告只记录匹配结果，源表不会被改动。CurseForge 候选按链接整理，官方 API 需要密钥，其条款也限制代理访问和 API 数据持久化。[Modrinth 批量接口](https://docs.modrinth.com/api/operations/getprojects/) · [Modrinth 请求限额](https://docs.modrinth.com/api/#ratelimits) · [CurseForge API 条款](https://support.curseforge.com/support/solutions/articles/9000207405-curseforge-3rd-party-api-terms-and-conditions)

### 导出百科相关链接

```powershell
python tools/build-mcmod-map.py --audit-platform-ids build/tmp-WTFML-mcmod/mod-map-verified-local.json --audit-zip 'D:/Downloads/tmp-WTFML-mcmod (1).zip' --output build/tmp-WTFML-mcmod/mod-map-url-audit.json --export-project-urls build/tmp-WTFML-mcmod/mod-map-project-urls.json
```

脚本从已缓存条目的「相关链接」提取 CurseForge 和 Modrinth 地址，在本地解码百科跳转链接。网址表按 `mcmod_id` 关联，去除版本、文件子路径和跟踪参数，保留百科的加载器等标签。一个条目有多个平台项目时保留全部地址。启用 `--audit-modrinth` 可批量核对这些链接，多链接条目的匹配结果列在 `ambiguous_matches`，供核对归属。[MC 百科条目编辑文档](https://mcmod.readthedocs.io/zh/latest/mod/#官方信息)

## 署名与发布

百科条目编号及名称来自 MC 百科与相应条目贡献者。WTFML 项目贡献者负责提取名称和编号、合并校对及维护映射表。JSON 随附说明应保留条目链接规则、原来源提供的署名与版权声明，以及整理内容和日期。条目地址可从 `mcmod_id` 重建，署名与编辑记录可在各条目查看。[MC 百科](https://www.mcmod.cn/) · [MC 百科字段文档](https://mcmod.readthedocs.io/zh/latest/mod/)

MC 百科页脚将开放公共编辑的内容标为 CC BY-NC-SA 3.0，另有声明的内容适用其自身声明。百科名称索引沿用该许可，随表提供许可链接，并注明非商业性使用和相同方式共享。3.0 第 4(b) 条允许符合定义的改编作品采用同许可要素的后续版本，原始内容仍按原许可授权。仓库根目录的 GPL-3.0 适用于启动器代码，独立数据文件应附上自己的来源和许可说明。[CC BY-NC-SA 3.0 法律文本](https://creativecommons.org/licenses/by-nc-sa/3.0/legalcode) · [Creative Commons 兼容许可说明](https://creativecommons.org/compatible-licenses/#BY-NC-SA)

完整归档中的 CurseForge 项目编号来自 MCIM 查询，Modrinth 项目编号来自 Modrinth 官方 API。公开发布平台字段前核对其来源许可和再发布条款。MC 百科的 CC 许可只覆盖它授权的内容，平台的名称、项目编号与服务条款按各自来源标注。采集缓存包含原始网页和接口响应，存放在本地构建目录。[MCIM 声明](https://github.com/mcmod-info-mirror/mcim-api#声明) · [CurseForge API 条款](https://support.curseforge.com/support/solutions/articles/9000207405-curseforge-3rd-party-api-terms-and-conditions) · [Modrinth 使用条款](https://modrinth.com/legal/terms)

