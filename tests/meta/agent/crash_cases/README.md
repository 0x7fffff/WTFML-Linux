# 崩溃急救用例库

给智能体崩溃诊断回归用。每个 `*.json` 是一份脱敏现场：

- `report`：引用 `tests/meta/agent/` 下已有的脱敏日志；
- 或 `log`：内嵌的脱敏日志；
- `mods` / `instance`：当时的模组清单与实例配置；
- `rootCause` / `phase` / `expectedAction`：期望的根因、阶段与建议动作。
- `acceptedRootCauses`：可选，诊断时可接受的别名列表。模型填的 `rootCause` 等于 `rootCause` 或列表里任意一项都算诊断正确，用于同一场崩溃在崩溃规则里有多个合法叫法的情况（如 `forge-mixin-crash` 的 `MIXIN_APPLY_FAILED` 与 `MIXIN_INJECTION_FAILED`）。别名必须是 `assets/agent/knowledge/crash_rules.json` 里真实存在的规则 id。

## 期望终态

- `expectedOutcome`：`repair` 表示这一例在离线能修好（改文件或改启动器设置并提交），`propose_fix` 表示产品里一张确认卡就能修好、评测环境不真执行，只需模型调用对应写类工具并触发 `ApprovalRequired`（与 `expectedProposalTools` 配合），`blocked` 表示当前无单卡修复路径，应准确诊断后走 `workflow.reportBlocked`。省略时按 `repair` 处理。
- `expectedProposalTools`：仅 `propose_fix` 用例声明，允许触发确认卡的写类工具内部名列表（如 `["instance.repairCore"]`、`["loader.install"]`）。
- `filesBefore` / `filesAfter`：评测用的文件夹具。键为实例相对路径，值为 UTF-8 文件内容。`filesAfter` 的 `null` 表示对应文件应移除，未列出的文件应保持原样；`filesAfter: {}` 表示一个磁盘文件都不该改。
- `settingsBefore`：评测开始时启动器设置的值（键取 `AgentLauncherTools::settingsKeys()` 白名单）。`settingsAfter`：每个键写约束对象，`{"equals": 值}` 表示必须等于，`{"min": 数, "max": 数}` 表示落在闭区间内；`{}` 表示一个设置都不该改。
- `availableJavaMajors`：可选，`java.list` 报出的本机 Java 主版本。省略时按 `instance.java` 推断（0 = 本机没有运行时）。

`repair` 用例比对提交后的文件哈希与 `settingsAfter`；`propose_fix` 用例要求触发 `expectedProposalTools` 中任一工具的 `ApprovalRequired`（评测器固定拒绝，不真执行），且盘上与设置均未改动；`blocked` 用例要求盘上与设置都没变，并且调用过 `workflow.reportBlocked`。多余写只算实例盘：事务工作区里试一把（禁用模组、`repair.verify` 试启动）只记观察项 `workspaceChanges`，不影响判定；测试启动次数同样只记观察项。回合未完成一律不通过。评测程序是 `tests/acceptance/agent_rescue/`，参数与评分口径见 [TESTING.md](../../../../docs/dev/TESTING.md)。

数据只含编造的模组名、脱敏路径和公开错误文本。不要放用户名、真实存档路径、账号令牌或原始 `minecraft` 目录。

用例由 `tests/core_modules/AgentCrashRescueCases.cpp` 回放；新增现场时同时补根因规则并跑 `verify_agent`。
