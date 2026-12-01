# 崩溃急救用例库

给智能体崩溃诊断回归用。每个 `*.json` 是一份脱敏现场：

- `report`：引用 `tests/meta/agent/` 下已有的脱敏日志；
- 或 `log`：内嵌的脱敏日志；
- `mods` / `instance`：当时的模组清单与实例配置；
- `rootCause` / `phase` / `expectedAction`：期望的根因、阶段与建议动作。
- `filesBefore` / `filesAfter`：评测中的可选文件夹具。键为实例相对路径，值为 UTF-8 文件内容。后者的 `null` 表示对应文件应移除，未列出的文件应保持原样。省略 `filesAfter` 的用例只计诊断分。

数据只含编造的模组名、脱敏路径和公开错误文本。不要放用户名、真实存档路径、账号令牌或原始 `minecraft` 目录。

用例由 `tests/core_modules/AgentCrashRescueCases.cpp` 回放；新增现场时同时补根因规则并跑 `verify_agent`。
