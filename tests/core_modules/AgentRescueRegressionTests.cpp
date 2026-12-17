/**
 * @file AgentRescueRegressionTests.cpp
 * @brief M8 端到端回归夹具：旧报告+缺失 Forge 核心库、双平台模组修复闭环。
 */

#include "Support.hpp"

#include "../acceptance/agent_rescue/rescue_fixtures.hpp"

void runAgentRescueRegressionTests() {
    const RescueFixtures::Result result = RescueFixtures::runAll();
    for (const QString &failure : result.failures) {
        check(false, QStringLiteral("M8 回归夹具：%1").arg(failure));
    }
    check(result.ok(), QStringLiteral("M8 回归夹具：CASE-1/CASE-2 全部断言通过"));
}
