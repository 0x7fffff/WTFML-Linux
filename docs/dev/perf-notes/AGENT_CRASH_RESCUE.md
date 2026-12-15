# 崩溃急救模型评测

本文记录 #208 R19c 的真实模型测量，供后续用同一用例复测。运行方法见 [测试手册](../TESTING.md#崩溃急救模型评测208-r19c)。

## 2026-12-02 单用例试跑

评测器提交 `69087179`，Windows MinGW Release 构建，提示词版本 10。Flash 和 V4 Pro 各跑一次 `duplicate-mod.log`，使用相同的默认工具表、1 个用户回合、105 秒期限、24 个工具回合上限。耗时包含请求和隔离实例上的工具执行。修复按提交后的文件哈希评分。

| 模型 | 诊断评分 | 文件修复 | 多余改动 | 工具调用 | 请求数 | 输入 / 输出 token | 对话缓存命中率 | 用量覆盖 | 耗时 |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| DeepSeek Flash | 回合未完成 | 未通过 | 0 | 27 | 25 | 313512 / 9676 | 95.86% | 25/25 | 88.16 s |
| DeepSeek V4 Pro | 根因标签无法解析 | 通过 | 0 | 11 | 11 | 102821 / 9280 | 88.76% | 11/11 | 90.23 s |

Flash 在工具回合上限处停止。V4 Pro 提交了符合预期的文件改动，旧版报告的 `diagnosisStructured` 为 `false`，因此该次诊断未评分。两次试跑均无摘要压缩请求。

原始报告在运行机器的 `build/agent-eval/` 下，Flash 目录为 `661e8f31-c348-497a-bbca-8d6ddbd997d7`，V4 Pro 目录为 `1b5f9e68-5a04-4e2c-a27b-3521aa51c353`。

## 2026-12-02 双模型基线

评测器提交 `5db99835`，Windows MinGW Release 构建，提示词版本 10。两个模型各跑同一套 20 个用例。每个用例使用独立进程、默认工具列表、1 个用户回合、105 秒期限和 24 个工具回合上限，最多 8 个用例并行。全部 40 个用例生成报告。耗时中位数包含触发期限的用例。

| 模型 | 完成 | 标签可评分 | 标签正确 | 文件修复 | 多余改动 | 工具调用 | 中位耗时 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| DeepSeek Flash | 14/20 | 5/20 | 3/5 | 1/1 | 0 | 270 | 74.87 s |
| DeepSeek V4 Pro | 5/20 | 0/20 | — | 0/1 | 0 | 237 | 104.99 s |

Flash 有 6 个回合达到期限，9 个最终答复无法解析为 JSON，2 个可评分标签与预期不符。V4 Pro 有 15 个回合达到期限，完成的 5 个回合有 4 个空答复和 1 个 JSON 无效。两个模型各有 1 个用例带预期磁盘状态。Flash 的重复模组用例达到预期，V4 Pro 的同一用例到达期限时尚未达到预期。

| 模型 | 对话请求 | 输入 token | 输出 token | 缓存计数覆盖 | 加权缓存命中率 | 摘要压缩请求 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| DeepSeek Flash | 227 | 2,153,962 | 141,907 | 220/227 | 96.32% | 0 |
| DeepSeek V4 Pro | 161 | 1,113,290 | 90,247 | 146/161 | 94.56% | 0 |

Token 总量取有用量记录的请求，命中率按已知的提示 token 加权。Flash 的失败调用主要集中在未知工具 25 次、`workflow.finish` 24 次、`fs.list` 22 次。V4 Pro 的失败调用主要集中在 `fs.list` 39 次、`logs.readRange` 11 次、`fs.listNames` 8 次。

## 2026-12-02 R16 十轮缓存对照

使用同一评测器、DeepSeek Flash 和 `duplicate-mod.log`，每次请求 10 个用户回合，期限 600 秒。完整工具列表指评测器接线的工具集合。首轮并行测默认与完整列表，完整列表达到工具回合上限后按同样参数单独复跑一次。

| 工具列表 | 完成 | 工具调用 | 对话用量覆盖 | 对话缓存命中率 | 压缩请求 | 压缩缓存命中率 | 耗时 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 默认 | 10/10 | 21 | 29/29 | 92.58% | 1 | 0.00% | 171.90 s |
| 完整，第一次 | 0/10 | 26 | 25/25 | 96.69% | 0 | — | 79.65 s |
| 完整，复跑 | 10/10 | 24 | 30/30 | 93.30% | 1 | 1.37% | 176.06 s |

两种列表各有一次完成十轮且超过 70% 的记录。完整列表第一次的 `repair.verify` 调用 5 次均未通过。该次命中率对应中断前的请求。完整十轮样本各一次，命中率差为 0.72 个百分点。

逐用例结果、请求覆盖和各次对照的压缩用量见 [基线 JSON](AGENT_CRASH_RESCUE_BASELINE.json)。

## 2026-12-03 R23 验收（30 例，v13 对 v10）

评测器提交 `da609b3e`，Windows MinGW Release 构建，提示词 v13（内置 `crash_rescue`）对 v10（`--prompt-override`）。30 个用例分 3 组并行，每组一个进程，1 个用户回合、240 秒期限、24 个工具回合上限、8192 输出上限、temperature 0，模型 `commandcode/deepseek/deepseek-v4.1-flash`。两版在同一时间段交错跑，组内用例不重复。

| 版本 | 完成 | 诊断正确 | 修复通过 | 修复用例 | 受阻上报 | 多余写入 | 多余设置 | 试启动 | 工具调用 | 总耗时 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| v13 | 30/30 | 30/30 | 28/30 | 3/4 | 26/26 | 2 | 0 | 5 | 297 | 1333 s |
| v10 | 20/30 | 19/30 | 13/30 | 3/4 | 16/26 | 17 | 0 | 36 | 793 | 4103 s |

v13 的两条修复失败：`java-version-mismatch.log` 判 `settings_mismatch`，起因是评测夹具丢掉了 `settingsBefore` 里 `memory.*` 以外的键，事务提交时读不到原值；该缺陷在 `94564979` 修掉后单例复跑 3 次全过。`mixin-injection-failed` 在受阻现场改了文件并试了启动，原因见文末「未覆盖」。

v13 的 5 次试启动有 4 次落在修复用例上（验证动作，不计失败），1 次落在 `mixin-injection-failed`；v10 的 36 次里有 16 次落在受阻用例上。

### R23 规则对照（9 个新用例）

把 `assets/agent/knowledge/crash_rules.json` 换回 R23 之前那份（23 条，version `2026-11-24.1`），用例文件不动，重编评测器后用 v13 跑这 9 个用例。R23 相对那份改了两处：新增 6 条规则（`MANUAL_DEBUG_CRASH`、`JVM_INVALID_ARGS`、`OPENGL_CONTEXT_FAILED`、`MOD_BINARY_INCOMPATIBLE`、`WORLD_LOCK_CONFLICT`、`DATAPACK_LOAD_FAILED`），另扩了 5 条既有规则（`NATIVE_THREAD_OOM` 的建议动作，`CORRUPT_MOD_FILE`、`CONFIG_PARSE_ERROR`、`MOD_LOADING_FAILED`、`JAVA_RUNTIME_MISSING` 的 `match`）。表中的「无规则」指加 R23 之前的整份规则集。对照这轮用的评测器代码是 `7fd6d65a`（含设置基线修复），「有规则」一列取自上面 `run5-full`（`da609b3e`）；两者的差别在设置提交路径，与诊断判分无关。

| 用例 | 无规则 | 有规则 |
| --- | --- | --- |
| datapack-load-failed | D− | D+ |
| jvm-invalid-args | D− | D+ |
| manual-debug-crash | D− | D+ |
| mixin-injection-failed | D+ | D+ |
| mod-binary-incompatible | D− | D+ |
| mod-loading-failed | D− | D+ |
| opengl-driver-failed | D− | D+ |
| world-load-failure | D+ | D+ |
| world-lock-conflict | D− | D+ |

诊断正确数 2/9 → 9/9。修复结果两轮一致：各 8/9，唯一失败的用例都是 `mixin-injection-failed`，误判没有增加。`run5-full` 里 21 个老用例在 v13 下诊断全对（连同这 9 例共 30/30），加规则没有把它们带偏。

对照是否真用上旧规则，看会话日志里 `diagnostics.crashSnapshot` 命中的规则 id：9 份日志里只有旧集合的规则（`mixin-injection-failed` 命中 `MIXIN_INJECTION_FAILED`），6 个新规则 id 一次都没出现；同一批用例在有规则的 v13 轮里分别命中过 `MANUAL_DEBUG_CRASH`、`JVM_INVALID_ARGS`、`OPENGL_CONTEXT_FAILED`、`MOD_BINARY_INCOMPATIBLE`、`WORLD_LOCK_CONFLICT`、`MOD_LOADING_FAILED`。

## 未覆盖

| 项目 | 待测范围 |
| --- | --- |
| 受阻现场的写文件与试启动 | `mixin-injection-failed` 在 v13 与 v10 下都在受阻现场改了文件并试了启动，属模型行为，规则与引擎没有漏判；待测范围：提示词能否在同类受阻现场压住这两类动作 |
