# 已知问题与限制

> 初始来源为2026-10-18静态核对。各条目按实际修复和复测更新。尚未执行的目标检查见[开发检查清单](01_VerificationMatrix.md)，业务未决项见[课程基线](../09_Course_Analysis/README.md)。

| ID | 问题 / 限制 | 状态与依据 | 处理和复测 |
| --- | --- | --- | --- |
| KI-01 | Policy Client在检查action_id前ResetFailures，连续缺失/越界动作可能每次重新从1计数，达不到阈值 | 2026-11-16已修复；Editor中8个回调测试和8类真实HTTP故障测试通过，0失败/跳过；[PolicyClient](../../Source/AesirWarden/Private/AI/Boss/AesirBossPolicyClientComponent.cpp) | [复测与证据](../05_Development_Guide/16_BossPolicyFallbackVerification.md)：全部字段合法才清零，三连错实际启动BT；Main中继续战斗/真实终局及Windows包仍待验，#2保持Open |
| KI-02 | GameMode只在BeginPlay枚举敌人，动态Boss可能漏计，普通敌人可能影响胜利条件 | 2026-11-16修复。Main明确登记 `BP_AesirBoss3`，动态生成可显式登记和注销。六项规则与 Main 胜负验证通过 | [目标登记与复测](../05_Development_Guide/17_MatchResultSetup.md) |
| KI-05 | 当前默认地图 `/Game/Main.Main` 及外部Actor、第三方依赖未完整进入公开仓库，公开克隆不能直接运行 | 2026-11-05核对当前配置；公开边界仍存在：[DefaultEngine.ini](../../Config/DefaultEngine.ini)、[.gitignore](../../.gitignore) | 按[私有工程基线与恢复](../05_Development_Guide/15_ProjectBaselineRecovery.md)恢复完整Content，依[Windows BT 执行说明](../05_Development_Guide/18_WindowsBTBaseline.md)记录 BUILD-01 实际包 |
| KI-06 | EndBossEpisode只结束遥测，决策可能继续并自动新建段 | 2026-11-16 GameMode终局入口已停BT与PolicyClient，并锁定新动作及策略段。Main 实测覆盖 BT Episode 终止 | 仍待真实 PPO 在途回调、返回与重试验收。参见 MATCH-01b、C-08b 与 RL-FAULT-01f |

完整工程、第三方资产和原始实验数据独立备份，正式构建/实验记录代码提交、资产快照与模型版本。NPC阶段回执、语音上下文和服务模型校验等尚未闭环的目标及协议差异分别保留在[NPC交界](../02_Design_Doc/TDD/05_NetworkNote.md)和[RL契约](../08_RL_Research/01_BossRLContract.md)，不把所有未开发目标登记成已复现Bug。

新增问题写现象、最短复现步骤和影响范围；修复后保留解决日期及实际复测结果。状态只随实际修复和验证更新，文档修订不代替运行证据。
