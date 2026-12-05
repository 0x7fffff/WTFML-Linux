/**
 * @file AgentSkillsTests.cpp
 * @brief 内置技能（模式）：提示词资源、白名单与只读约束逐条钉住。
 */

#include "Support.hpp"

#include "agent/AgentKnowledgeRules.hpp"
#include "agent/AgentPlayToolEngine.hpp"
#include "agent/AgentPromptLibrary.hpp"
#include "agent/AgentSkill.hpp"
#include "agent/AgentTool.hpp"

void runAgentSkillsTests() {
    const QList<AgentSkill> skills = AgentSkillRegistry::builtins();
    // #209 决定 1：内部模式只剩主入口 general、崩溃急救 crash-rescue、只由 HUD 发起的 play。
    check(skills.size() == 3, "技能：只剩三个内置技能", QString::number(skills.size()));

    const AgentSkill general = AgentSkillRegistry::find(QStringLiteral("general"));
    check(general.id == QStringLiteral("general"), "技能：general 可查");
    check(general.name == QStringLiteral("自由对话"), "技能：名字是自由对话");
    check(!general.allowedTools.isEmpty(), "技能：主入口有显式工具白名单（S5.6）");
    check(general.allowedTools.contains(QStringLiteral("fs.read")) &&
              general.allowedTools.contains(QStringLiteral("diagnostics.crashSnapshot")) &&
              general.allowedTools.contains(QStringLiteral("web.fetch")) &&
              general.allowedTools.contains(QStringLiteral("mcp__*")),
          "技能：主入口保留文件/诊断/联网/MCP 工具");
    // 主入口拿到除 play.* 外的全部内置工具：修复事务、测试启动、二分、计划工具都在里面。
    check(general.allowedTools.contains(QStringLiteral("instance.testLaunch")) &&
              general.allowedTools.contains(QStringLiteral("repair.begin")) &&
              general.allowedTools.contains(QStringLiteral("repair.finish")) &&
              general.allowedTools.contains(QStringLiteral("mods.installFix")) &&
              general.allowedTools.contains(QStringLiteral("mods.bisect")) &&
              general.allowedTools.contains(QStringLiteral("instance.repairCore")) &&
              general.allowedTools.contains(QStringLiteral("workflow.submitPlan")) &&
              general.allowedTools.contains(QStringLiteral("workflow.requestBudget")) &&
              general.allowedTools.contains(QStringLiteral("workflow.reportBlocked")) &&
              general.allowedTools.contains(QStringLiteral("fs.write")) &&
              general.allowedTools.contains(QStringLiteral("command.diagnose")),
          "技能：主入口带全部内置工具（含修复事务与计划工具）");
    check(general.allows(QStringLiteral("mcp__server__tool")) &&
              !general.allows(QStringLiteral("play.launch")),
          "技能：通配白名单只放行对应前缀，play.* 不进主入口");
    check(!general.requiresPlan, "技能：主入口不要求提交计划");
    check(!general.readOnly, "技能：主入口不是只读模式");
    check(general.promptId == QStringLiteral("general"), "提示词：general 的资源 id");
    check(general.promptVersion >= 8, "提示词：general 有版本号");
    check(general.systemPrompt.contains(QStringLiteral("resources.search")) &&
              general.systemPrompt.contains(QStringLiteral("resources.install")) &&
              general.systemPrompt.contains(QStringLiteral("already_installed")) &&
              general.systemPrompt.contains(QStringLiteral("mods.installFix")) &&
              general.systemPrompt.contains(QStringLiteral("backup.restore")),
          "提示词：general 写清资源搜索、安装边界、已装提示与撤销");
    check(general.promptProblem.isEmpty(), "提示词：general 资源可加载", general.promptProblem);
    check(general.promptHash.size() == 64, "提示词：general 有 SHA-256", general.promptHash);
    check(general.systemPrompt.contains(QStringLiteral("tools")) &&
              general.systemPrompt.contains(QStringLiteral("user confirmation")),
          "技能：系统提示与实际下发的工具一致（可读、写入须确认）");
    check(general.systemPrompt.contains(QStringLiteral("evidence")) &&
              general.systemPrompt.contains(QStringLiteral("cannot confirm")),
          "技能：系统提示要求引用证据");
    check(general.systemPrompt.contains(QStringLiteral("credentials")),
          "提示词：共享规则覆盖凭据");
    check(general.systemPrompt.contains(
              QStringLiteral("Reply in the language of the user's most recent message")) &&
              general.systemPrompt.contains(
                  QStringLiteral("interface language stated in the context")),
          "提示词：共享规则要求按最新消息或界面语言回复");
    // general 也拼 repair_protocol：事务、预算、阻塞的契约不再只挂在崩溃急救上。
    check(general.systemPrompt.contains(QStringLiteral("repair.begin")) &&
              general.systemPrompt.contains(QStringLiteral("at most 1 active transaction")),
          "提示词：主入口也带修复协议");

    const AgentSkill crash = AgentSkillRegistry::find(QStringLiteral("crash-rescue"));
    check(crash.allowedTools == general.allowedTools,
          "技能：崩溃急救与主入口的工具集完全相同，切急救只换提示词");
    check(!crash.requiresPlan, "技能：崩溃急救不再以计划为写操作前提");
    check(!crash.readOnly, "技能：崩溃急救允许写");
    check(crash.allowedTools.contains(QStringLiteral("settings.set")),
          "技能：崩溃急救能用设置工具");
    check(crash.allowedTools.contains(QStringLiteral("backup.create")),
          "技能：崩溃急救能建备份");
    check(crash.allowedTools.contains(QStringLiteral("instance.testLaunch")),
          "技能：崩溃急救能做隔离测试启动");
    check(crash.allowedTools.contains(QStringLiteral("repair.begin")) &&
              crash.allowedTools.contains(QStringLiteral("repair.finish")),
          "技能：崩溃急救能用修复事务");
    check(crash.requiredTools.contains(QStringLiteral("diagnostics.crash")),
          "技能：崩溃急救必须拿到现场才能报完成");
    check(crash.promptId == QStringLiteral("crash_rescue"), "提示词：崩溃急救的资源 id");
    check(crash.systemPrompt.contains(QStringLiteral("workflow.submitPlan")) &&
              crash.systemPrompt.contains(QStringLiteral("workflow.finish")),
          "提示词：崩溃急救带修复协议");
    check(crash.systemPrompt.contains(QStringLiteral("verification step")) &&
              crash.systemPrompt.contains(QStringLiteral("rollback method")),
          "提示词：修复协议要求验证与回退");

    // 删掉的三个技能查不到；旧会话读回时由 `usableSkill()` 落到 general。
    for (const QString &gone : {QStringLiteral("inspection"), QStringLiteral("upgrade"),
                                QStringLiteral("mods")}) {
        check(AgentSkillRegistry::find(gone).id.isEmpty() &&
                  !AgentSkillRegistry::contains(gone),
              "技能：已删除的技能查不到", gone);
    }

    for (const AgentSkill &skill : skills) {
        check(!skill.promptHash.isEmpty(), "提示词：每个技能都有哈希", skill.id);
        check(skill.systemPrompt.size() <= AgentPromptLibrary::maxPromptBytes(),
              "提示词：每个技能不超过硬上限", skill.id);
        // 证据编号那句在 repair_protocol.md 里，只有带协议的技能收到它；play 不带协议。
        if (skill.id != QStringLiteral("play")) {
            check(skill.systemPrompt.contains(QStringLiteral("evidence id")),
                  "提示词：共享规则覆盖每个技能", skill.id);
        }
        if (skill.id == QStringLiteral("play")) continue;
        check(!skill.allows(QStringLiteral("play.launch")) &&
                  !skill.allows(QStringLiteral("play.install")),
              "技能：除启动游戏外都不含 play.*", skill.id);
    }

    // ------------------------------------------------------------ Prompt V2（S5.6）
    {
        const AgentSkill crashV2 = AgentSkillRegistry::find(QStringLiteral("crash-rescue"));
        // 六类条款：执行优先、验证、回滚、证据、禁止猜测、审批边界。
        check(crashV2.systemPrompt.contains(QStringLiteral("Act directly")),
              "提示词 V2：崩溃急救写了执行优先", crashV2.id);
        check(crashV2.systemPrompt.contains(QStringLiteral("repair.verify")) ||
                  crashV2.systemPrompt.contains(QStringLiteral("verify")),
              "提示词 V2：崩溃急救要求验证");
        check(crashV2.systemPrompt.contains(QStringLiteral("rollback")),
              "提示词 V2：崩溃急救要求失败回滚");
        check(crashV2.systemPrompt.contains(QStringLiteral("evidence id")),
              "提示词 V2：崩溃急救要求引用证据");
        check(crashV2.systemPrompt.contains(QStringLiteral("Do not guess")),
              "提示词 V2：崩溃急救禁止猜测");
        check(crashV2.systemPrompt.contains(QStringLiteral("approval")),
              "提示词 V2：崩溃急救写明审批边界");
        check(crashV2.systemPrompt.contains(QStringLiteral("diagnostics.crashSnapshot")) &&
                  crashV2.systemPrompt.contains(QStringLiteral("matchedRules")),
              "提示词 V2：崩溃急救先调 crashSnapshot 并按规则走");
        check(crashV2.systemPrompt.contains(QStringLiteral("fixed_verified")) &&
                  crashV2.systemPrompt.contains(QStringLiteral("fixed_unverified")) &&
                  crashV2.systemPrompt.contains(QStringLiteral("mitigated")) &&
                  crashV2.systemPrompt.contains(QStringLiteral("not_fixed")) &&
                  crashV2.systemPrompt.contains(QStringLiteral("needs_user")),
              "提示词 V2：崩溃急救写清五个报告状态");
        check(crashV2.systemPrompt.contains(
                  QStringLiteral("whether a tool, a permission, or external information is missing")),
              "提示词 V2：需要用户时说清缺什么");
        check(crashV2.systemPrompt.contains(QStringLiteral("mods.bisect")),
              "提示词 V2：崩溃急救指向二分工具");
        check(crashV2.promptVersion >= 14 &&
                  crashV2.systemPrompt.contains(QStringLiteral("rootCause")) &&
                  crashV2.systemPrompt.contains(QStringLiteral("Do not output JSON")),
              "提示词 V2：崩溃急救 v14 结构化字段走工具参数且用户回复不输出 JSON");
        check(crashV2.systemPrompt.contains(QStringLiteral("$from")) &&
                  crashV2.systemPrompt.contains(QStringLiteral("step:0.result.data.workspaceId")) &&
                  crashV2.systemPrompt.contains(QStringLiteral("invalid_arguments")) &&
                  crashV2.systemPrompt.contains(QStringLiteral("unsupported_operation")) &&
                  crashV2.systemPrompt.contains(QStringLiteral("transaction_conflict")) &&
                  crashV2.systemPrompt.contains(QStringLiteral("fs.list")) &&
                  crashV2.systemPrompt.contains(QStringLiteral("active tool list")) &&
                  crashV2.systemPrompt.contains(QStringLiteral("diagnostics.crash")) &&
                  crashV2.systemPrompt.contains(QStringLiteral("diagnostics.crashSnapshot")) &&
                  crashV2.systemPrompt.contains(QStringLiteral("java.autoSelect")) &&
                  crashV2.systemPrompt.contains(QStringLiteral("no_action_needed")) &&
                  crashV2.systemPrompt.contains(QStringLiteral("these are the only milestones")),
              "提示词 V2：崩溃急救 v13 包含 $from、错误码、工具边界、设置/阻塞分界与验证里程碑约束");
        check(!crashV2.systemPrompt.contains(QStringLiteral("world_loaded")),
              "提示词 V2：崩溃急救不再提示 world_loaded");

        // 提示词里不许背崩溃类型表：知识库里的签名串一个都不能出现。
        const AgentKnowledge::CrashRuleSet rules = AgentKnowledge::loadCrashRules();
        check(rules.ok(), "提示词 V2：知识库规则可用", rules.resourceProblem);
        QStringList leaked;
        for (const AgentSkill &skill : skills) {
            for (const AgentKnowledge::CrashRule &rule : rules.rules) {
                for (const QString &needle : rule.match) {
                    if (needle.size() >= 8 && skill.systemPrompt.contains(needle)) {
                        leaked.append(QStringLiteral("%1→%2").arg(skill.id, needle));
                    }
                }
            }
        }
        check(leaked.isEmpty(), "提示词 V2：没有崩溃签名清单", leaked.join(QStringLiteral("; ")));

        // 压缩提示词是独立文件，不属于任何模式；白名单与 check-agent-release.ps1 一致。
        QString compactionProblem;
        const AgentPrompt compaction =
            AgentPromptLibrary::load(QStringLiteral("compaction"), &compactionProblem);
        check(compaction.ok() && compactionProblem.isEmpty(),
              "提示词：压缩请求的提示词可加载", compactionProblem);
        check(compaction.text.toUtf8().size() <= AgentPromptLibrary::maxSkillPromptBytes(),
              "提示词：压缩提示词在 8 KB 预算内",
              QString::number(compaction.text.toUtf8().size()));

        // 预算：common ≤4 KB、单技能 ≤8 KB、组合 ≤16 KB。
        const AgentPrompt common = AgentPromptLibrary::load(QStringLiteral("common"));
        check(common.ok() &&
                  common.text.toUtf8().size() <= AgentPromptLibrary::maxCommonPromptBytes(),
              "提示词 V2：common 在 4 KB 预算内",
              QString::number(common.text.toUtf8().size()));
        for (const AgentSkill &skill : skills) {
            check(skill.systemPrompt.toUtf8().size() <=
                      AgentPromptLibrary::maxComposedPromptBytes(),
                  "提示词 V2：组合后不超过 16 KB", skill.id);
            QString problem;
            const AgentPrompt single = AgentPromptLibrary::load(skill.promptId, &problem);
            check(single.ok() &&
                      single.text.toUtf8().size() <= AgentPromptLibrary::maxSkillPromptBytes(),
                  "提示词 V2：单个技能不超过 8 KB", skill.id);
        }

        // 提示词只引用当期白名单里存在的工具。
        QStringList outside;
        for (const AgentSkill &skill : skills) {
            for (const AgentToolSpec &spec : AgentToolRegistry::builtins()) {
                if (!skill.systemPrompt.contains(spec.name)) continue;
                if (!skill.allows(spec.name)) {
                    outside.append(QStringLiteral("%1→%2").arg(skill.id, spec.name));
                }
            }
        }
        check(outside.isEmpty(), "提示词 V2：提示词里的工具都在该模式白名单里",
              outside.join(QStringLiteral("; ")));

        // 修复协议挂在 general 与 crash-rescue 上，只有启动游戏不带。
        check(crashV2.systemPrompt.contains(QStringLiteral("workflow.submitPlan")),
              "提示词 V2：崩溃急救带修复协议");
        const AgentSkill playSkill = AgentSkillRegistry::find(QStringLiteral("play"));
        check(!playSkill.systemPrompt.contains(QStringLiteral("repair.begin")),
              "提示词 V2：启动游戏不带事务协议");
    }

    QString missingProblem;
    const AgentPrompt missing = AgentPromptLibrary::load(QStringLiteral("missing"), &missingProblem);
    check(missing.text.isEmpty() && !missingProblem.isEmpty(),
          "提示词：缺失资源明确报错", missingProblem);
    check(AgentPromptLibrary::resourcePath(QStringLiteral("../common")).isEmpty(),
          "提示词：非法 id 不拼资源路径");
    check(AgentPromptLibrary::validId(QStringLiteral("crash_rescue")) &&
              !AgentPromptLibrary::validId(QStringLiteral("crash/rescue")),
          "提示词：id 只接受安全字符");
    check(AgentPromptLibrary::maxPromptBytes() > 0, "提示词：有大小上限");

    QString composeProblem;
    const AgentPrompt withoutProtocol =
        AgentPromptLibrary::compose(QStringLiteral("crash_rescue"), false, &composeProblem);
    check(withoutProtocol.ok() && composeProblem.isEmpty(),
          "提示词：组合技能不带协议");
    // 模式本体会说「计划里放 repair.begin、写操作带 workspaceId」；协议那一段补的是
    // 事务/预算/阻塞/续跑这四条**行为规则**，不带协议时不该出现。
    check(!withoutProtocol.text.contains(QStringLiteral("at most 1 active transaction")),
          "提示词：不带协议时不出现事务唯一性规则");
    check(!withoutProtocol.text.contains(QStringLiteral("audit summary")),
          "提示词：不带协议时不出现 Auto-safe 审计规则");
    check(!withoutProtocol.text.contains(QStringLiteral("non-retryable tool error")),
          "提示词：不带协议时不出现硬错误封口规则");
    const AgentPrompt withProtocol =
        AgentPromptLibrary::compose(QStringLiteral("crash_rescue"), true, &composeProblem);
    check(withProtocol.ok() && composeProblem.isEmpty(),
          "提示词：组合技能带协议");
    check(withProtocol.text.contains(QStringLiteral("workflow.submitPlan")),
          "提示词：带协议时包含计划工具");

    // ------------------------------------------------------------ 启动游戏（B5）
    {
        const AgentSkill play = AgentSkillRegistry::find(QStringLiteral("play"));
        const QStringList expectedTools{
            QStringLiteral("play.instances"),     QStringLiteral("play.launch"),
            QStringLiteral("play.gameVersions"),  QStringLiteral("play.loaderVersions"),
            QStringLiteral("play.searchModpacks"), QStringLiteral("play.modpackVersions"),
            QStringLiteral("play.install")};
        check(play.id == QStringLiteral("play"), "技能：启动游戏已注册");
        check(play.name == QStringLiteral("启动游戏"), "技能：名字是启动游戏");
        check(play.allowedTools.size() == 7 && play.allowedTools == expectedTools,
              "技能：启动游戏白名单恰好是七个 play.* 工具", play.allowedTools.join(QLatin1Char(',')));
        check(!play.requiresPlan && play.maxSteps == 0, "技能：启动游戏不要计划、不限步数");
        check(!play.readOnly, "技能：启动游戏有写工具（安装、启动）");
        check(play.requiredTools.isEmpty(), "技能：启动游戏没有必碰工具");
        check(play.promptId == QStringLiteral("play"), "提示词：启动游戏的资源 id");
        check(play.promptProblem.isEmpty(), "提示词：启动游戏资源可加载", play.promptProblem);
        check(play.completionCriteria.contains(QStringLiteral("launch")),
              "技能：启动游戏有完成判据");
        check(play.systemPrompt.contains(QStringLiteral("play.instances")) &&
                  play.systemPrompt.contains(QStringLiteral("play.install")),
              "提示词：启动游戏写了工具顺序");
        check(play.systemPrompt.contains(QStringLiteral("play.launch")),
              "提示词：启动游戏要求直接启动已有实例");
        // N1：证据编号只有诊断类工具才产生，play 的提示词里不该再要求它。
        check(!play.systemPrompt.contains(QStringLiteral("evidence id")) &&
                  !play.systemPrompt.contains(QStringLiteral("`E1`")),
              "提示词：启动游戏不再要求证据编号（N1）");
        check(AgentSkillRegistry::find(QStringLiteral("crash-rescue"))
                  .systemPrompt.contains(QStringLiteral("cannot confirm")),
              "提示词：崩溃急救仍要求「拿不到证据就说无法确认」（N1）");

        QStringList outside;
        for (const AgentToolSpec &spec : AgentPlayToolEngine::specs()) {
            if (!play.systemPrompt.contains(spec.name)) continue;
            if (!play.allows(spec.name)) outside.append(spec.name);
        }
        check(outside.isEmpty(), "提示词：启动游戏只引用白名单内的工具", outside.join(' '));

        // 其它模式都不许看见 play.*；启动游戏也不带任何别的工具。
        QStringList leaks;
        for (const AgentSkill &skill : skills) {
            if (skill.id == QStringLiteral("play")) continue;
            for (const QString &tool : expectedTools) {
                if (skill.allows(tool)) leaks.append(skill.id + QStringLiteral("→") + tool);
            }
        }
        check(leaks.isEmpty(), "技能：其它模式白名单都不含 play.*", leaks.join(' '));
        check(!play.allows(QStringLiteral("fs.read")) &&
                  !play.allows(QStringLiteral("mcp__server__tool")) &&
                  !play.allows(QStringLiteral("instance.launch")),
              "技能：启动游戏不放行其它工具");

        const AgentPrompt prompt = AgentPromptLibrary::load(QStringLiteral("play"));
        check(prompt.ok() && prompt.text.toUtf8().size() <= AgentPromptLibrary::maxSkillPromptBytes(),
              "提示词：play.md 在 8 KB 预算内");
        check(play.systemPrompt.toUtf8().size() <= AgentPromptLibrary::maxComposedPromptBytes(),
              "提示词：common + play 不超过 16 KB");

        const AgentPrompt common = AgentPromptLibrary::load(QStringLiteral("common"));
        check(common.text.contains(QStringLiteral("in play mode")) &&
                  !common.text.contains(QStringLiteral("the locked instance of this session")),
              "提示词：common 首句改成按模式区分（§7.1）");
    }

    check(AgentSkillRegistry::contains(QStringLiteral("general")), "技能：注册表 contains");
    check(!AgentSkillRegistry::contains(QStringLiteral("diagnose")),
          "技能：未注册的 id 仍然被拒");
    check(AgentSkillRegistry::find(QStringLiteral("missing")).id.isEmpty(),
          "技能：未知 id 返回空结构");
}
