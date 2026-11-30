# 课程汇报：需求、分析模型与设计类追踪

本表按[需求分析文档](Word/AesirWarden需求分析文档.docx)第 5～7 章和[需求追踪](02_Traceability.md)，逐项连接 18 个主要用例、领域分析模型、设计类图与实现。静态模型的覆盖范围、源码依据和运行验证见各行及证据链接。

分析图编号与可编辑源见 [UML 索引](../UML/README.md)。A02、A05、A08 是完整项目的游戏分析基线。[D13](../UML/src/13_GameDesignClasses.drawio)是流程与结果的历史设计快照，D14～D16 保留其原有 UE 设计范围。D17、D18 是独立服务仓历史快照 `26e4b8d3f46c91f765f4ffafe901d991c03ebe32` 的局部设计，D19 是重试的拟议设计。服务源码核对位置为本机 `D:/YYchainsaw/.codex-worktrees/aesir-ai-service-alignment-20261023`，对应的运行后端待确认。UE 源码依据为 HEAD `2adad0a` 及核对时的工作区变更。表中“局部”表示覆盖各行所列职责。一个需求可涉及多个用例，一个用例也可涉及多个需求。

G-UC-01 和 G-UC-05 的局部模型见[需求分析文档](Word/AesirWarden需求分析文档.docx)第 7 章补充，以及独立交付中的 `用例模型.png`、`概念类图.png`、`包图.png`、`设计类图.png` 和两个用例配套的顺序图、通信图。第 6 章规约分别按 4 步和 5 步追踪。

## 逐用例对应

| 用例和关联需求 | 分析图 | 设计图及源码依据 | 当前边界与待核查 |
| --- | --- | --- | --- |
| G-UC-01 开始游戏；GAME-FR01 | A02、A05、A08。第 7 章局部模型补充开场演出与探索交接 | 第 7 章设计类图、顺序图与通信图。步骤 1 由[菜单 `HandleStartClicked`](../../Source/AesirWarden/Private/UI/AesirMainMenuWidget.cpp#L367)发出开始事件。步骤 2 由[`RequestStartGame`](../../Source/AesirWarden/Private/Framework/Flow/AesirLevelFlowDirector.cpp#L255)校验开始条件并切换开场。步骤 3 由[营火起点](../../Source/AesirWarden/Private/Framework/Flow/AesirCampfireStart.cpp#L265)联动[开场相机](../../Source/AesirWarden/Private/Framework/Flow/AesirOpeningCameraComponent.cpp#L240)和起身动画。步骤 4 由[`EnterExploration`](../../Source/AesirWarden/Private/Framework/Flow/AesirLevelFlowDirector.cpp#L477)恢复镜头、输入和 HUD | 2026-11-05菜单16项自动化测试与 Main 菜单至探索冒烟测试通过。完整 FLOW-01 待验。见[基线验证记录](../05_Development_Guide/15_ProjectBaselineRecovery.md#2026-11-05实际结果) |
| G-UC-02 探索关卡；GAME-FR02 | A02、A05、A08 | D13 局部：`LevelFlowDirector::EnterExploration` 与 `CurrentState`；[流程实现](../../Source/AesirWarden/Private/Framework/Flow/AesirLevelFlowDirector.cpp) | 探索状态与控制交接可从源码定位；不由类图推断完整关卡探索和运行效果。 |
| G-UC-03 挑战 Boss；GAME-FR02 | A02、A05、A08、A09 | D13 局部：`BeginBossCombat` 与[GameMode](../../Source/AesirWarden/Private/Framework/AesirCombatPrototypeGameMode.cpp) 的遭遇监测；D14 展示 Boss 决策部分 | 现有入口要求同伴服务交接成功；Boss 入场过场、异常出口、遭遇与策略生命周期整体符合需求仍需核查及运行验证。 |
| G-UC-04 进行战斗；GAME-FR03/04/05 | A05、A09 | D14 局部：Boss 的策略、观测和共享执行；D16 局部：玩家及战斗、生命、状态和 GAS 组件；[BossActionComponent](../../Source/AesirWarden/Public/AI/Boss/AesirBossActionComponent.h)、[战斗状态](../../Source/AesirWarden/Public/Combat/AesirCombatStateComponent.h)、[生命组件](../../Source/AesirWarden/Public/Combat/AesirHealthComponent.h) | 两图没有穷举防御分类与所有 GAS 类；具体规则、窗口及运行结果需按 C-02～06 和 RL-ACTION-01 核查。 |
| G-UC-05 查看结算；GAME-FR05 | A02、A05、A08。第 7 章局部模型补充登记目标、归并死亡与结果呈现 | 第 7 章设计类图、顺序图与通信图。GameMode [登记唯一目标](../../Source/AesirWarden/Private/Framework/AesirCombatPrototypeGameMode.cpp#L46)，步骤 1、2 [归并死亡帧并判定](../../Source/AesirWarden/Private/Framework/AesirCombatPrototypeGameMode.cpp#L114)，步骤 3 [锁定结果并停止战斗](../../Source/AesirWarden/Private/Framework/AesirCombatPrototypeGameMode.cpp#L173)。步骤 4 由[玩家控制器](../../Source/AesirWarden/Private/Framework/AesirCombatPrototypePlayerController.cpp#L379)创建或复用[结果页](../../Source/AesirWarden/Private/UI/AesirCombatResultWidget.cpp#L85)并切换至仅 UI 输入。步骤 5 转交 G-UC-06/07/08。D13 所示的兼容字段 `RemainingEnemies` 现用于蓝图诊断 | 2026-11-16六项隔离规则测试、Main 的 GAS 调血胜败与结算后追加 GAS 伤害检查通过。现行 C++ 调用 `OnCombatEnded` 后随即显示结果。GDD 的收尾演出与显示时序、真实 PPO 迟到回包、完整手打、按钮跳转及 Windows 包待验。见[结算验证记录](../05_Development_Guide/17_MatchResultSetup.md#恢复与复测) |
| G-UC-06 重试；GAME-FR06 | A05、A08；[重试对象分析](01_RetryObjectAnalysis.md) | D19 为由 BCE 职责细化的**拟议设计**；[重试技术边界](../02_Design_Doc/TDD/04_SaveSystem.md)说明目标恢复职责 | 当前未确认游戏局重试、恢复失败出口和旧局隔离的完整实现。D19 中的类及接口均为拟议，不假称同名源码类；C-08 系列待验。 |
| G-UC-07 返回菜单；GAME-FR07 | A05、A08 | D13 含冷启动菜单入口，但**未覆盖结算后返回菜单的完整设计**；[LevelFlowDirector](../../Source/AesirWarden/Public/Framework/Flow/AesirLevelFlowDirector.h) 可定位现有 `EnterMainMenu` | 不将已有菜单入口等同于已完成旧局清理及返回流程；连续操作和旧指令隔离待核查。 |
| G-UC-08 退出游戏；GAME-FR08 | A02、A08 | D13 局部：菜单 `OnQuitRequested` 绑定 `LevelFlowDirector::RequestQuitGame`，见[流程实现](../../Source/AesirWarden/Private/Framework/Flow/AesirLevelFlowDirector.cpp) | 源码入口限定菜单状态；结算及恢复失败出口、服务挂起时退出与打包进程结束仍需按 EXIT-01～03 验证。 |
| R-UC-01 训练并选择候选策略；RL-FR01/06 | A03a、A07a | D18 局部：服务历史快照 `scripts/rl/boss/train.py` 的训练入口、`rl/boss/env.py` 的环境和 `rl/boss/evaluation.py` 的评估；[训练记录](../08_RL_Research/02_TrainingHistory.md)记载选模来源 | 训练与训练期评估代码不证明已完成独立测试、完整选模验收或复现；2026-09-29 的选模快照不是本轮重新运行结果。 |
| R-UC-02 部署冻结策略并接入战斗；RL-FR02/03/04 | A03b、A07a/b、A09 | D14 局部：[BossAIController](../../Source/AesirWarden/Public/AI/Boss/AesirBossAIController.h)、[PolicyClient](../../Source/AesirWarden/Public/AI/Boss/AesirBossPolicyClientComponent.h)、[Observation](../../Source/AesirWarden/Public/AI/Boss/AesirBossObservationComponent.h)、[Action](../../Source/AesirWarden/Public/AI/Boss/AesirBossActionComponent.h) 和 [Telemetry](../../Source/AesirWarden/Public/AI/Boss/AesirBossTelemetryComponent.h)；D18 为服务历史快照中的模型加载与推理 | 两图表达部分 UE 请求执行及服务推理；模型身份/哈希及完整响应校验、连续错误回退、终局停请求等按 [RL 契约](../08_RL_Research/01_BossRLContract.md)、KI-01 和 KI-06 核验，不能凭图判通过。 |
| R-UC-03 独立对照评估；RL-FR05/06 | A03c、A07a/b | D18 局部：历史快照 `rl/boss/evaluation.py` 的模拟器评估及报告；[评估方案](../08_RL_Research/03_EvaluationProtocol.md)和[训练记录](../08_RL_Research/02_TrainingHistory.md)规定数据及报告边界 | 训练期评估和规则模拟策略不能分别冒充独立测试及 UE BT；UE BT/PPO 成组对照、回退单独归组及统计结果仍需采集。 |
| NPC-UC01 人格化对话；NPC-FR01/08 | A04、A06、A12a/b | D15 局部：[聊天 Widget](../../Source/AesirWarden/Public/UI/AesirCompanionChatWidget.h)、[ChatSubsystem](../../Source/AesirWarden/Public/Services/Companion/CompanionChatSubsystem.h)；D17 服务历史快照的 agent_step、对话模块及记忆存储 | 人格、记忆、模型/规则降级属于跨服务职责；实际后端、作用域、外发和运行效果仍需核验。 |
| NPC-UC02 文本协作指令；NPC-FR02/08/09 | A04、A06、A10 | D15 局部：ChatSubsystem、[同伴 AI Controller](../../Source/AesirWarden/Public/AI/Companion/AesirCompanionAIController.h)、[CombatSubsystem](../../Source/AesirWarden/Public/Services/Companion/CompanionCombatSubsystem.h)、[CombatComponent](../../Source/AesirWarden/Public/AI/Companion/AesirCompanionCombatComponent.h)；D17 为服务历史快照的指令入口和登记 | 代码包含探索与战斗指令接入及执行职责；授权能力数量、跨端协议、真实动作和各阶段回执需按 NPC-COMMAND-01/RECEIPT-01 核查。接受建议不等于动作完成。 |
| NPC-UC03 语音协作入口；NPC-FR03/08 | A04、A10、A12a/b | D13～D19 **未覆盖语音采集、ASR 和播放设计**；[NPC 接入基线](../02_Design_Doc/TDD/08_NPCScopedHandoff.md)保留历史服务约束 | 历史 v0.4 基线中 scoped 语音尚未实现，具体供应商、音频格式与外发仍待 DEC-05；需按当前服务版本及 NPC-VOICE-01 另行验证。 |
| NPC-UC04 自主行为心跳；NPC-FR04/08/09 | A04、A06、A10 | D15 局部：[ChatSubsystem](../../Source/AesirWarden/Public/Services/Companion/CompanionChatSubsystem.h) 的 `TickHeartbeat` 和 [CombatSubsystem](../../Source/AesirWarden/Public/Services/Companion/CompanionCombatSubsystem.h) 的 `TickCombat`、执行/回执职责 | 心跳相关代码不证明每个抑制条件、有效期及真实回执均符合需求；NPC-AUTO-01 和 NPC-RECEIPT-01 待核验。 |
| NPC-UC05 世界事件；NPC-FR05/08/09 | A04、A06、A10 | D15 包含战斗执行回执及恢复局部；D17 展示历史服务 `app/api/v1/scoped.py` 的 world_event 到事件策略的部分调用 | 未确认世界事件到记忆/关系更新的完整设计；去重和持久结果需跨端核验，回执或队列类存在不能证明 NPC-EVENT-01 通过。 |
| NPC-UC06 查询与解释；NPC-FR06/08 | A04、A06 | D17 局部：历史服务 scoped `console_view` 调用 console 状态/记忆查询和 `MemoryStore`；[历史服务接入基线](../02_Design_Doc/TDD/08_NPCScopedHandoff.md)记录接口及权限边界 | 该历史版本提供调试接口不等于当前部署可达、指定历史决策可解释或权限安全已验收；按 NPC-QUERY-01 核查。 |
| NPC-UC07 指定记忆重置；NPC-FR07/08 | A04、A06 | D17 局部：历史服务 scoped `memory_reset` 调用 `app/scoped/storage.py` 中的重置函数及会话清理；[历史服务接入基线](../02_Design_Doc/TDD/08_NPCScopedHandoff.md)记录接口 | 历史服务接口与 [RecoverySubsystem](../../Source/AesirWarden/Public/Services/Companion/CompanionRecoverySubsystem.h) 的恢复职责不等同于本用例已完成；持久清理失败、人格/关系保留和作用域隔离按 NPC-RESET-01 核查。 |

## 汇报时如何解释

1. 从 Word 需求和用例出发，以 A05/A06/A07 说明领域概念、职责及关系；以 G-UC-06 举例解释分析对象为何存在、多重性和失败约束。
2. 用第 7 章补充的上下游关系与交互图说明开始和结算的现行实现，D13 可用于回查旧设计。用 D16 说明玩家战斗组件，用 D14/D18 说明 Boss 的 UE 执行与服务训练推理，用 D15/D17 说明同伴的 UE 和历史服务端。Boss 回退和 NPC 执行顺序见 A09/A10。
3. 用上表说明每个主要用例落在什么分析图和设计图；语音、完整独立评估等没有完整设计覆盖，应说明缺口。D19 是重试设计建议，其中拟议类不能冒称当前源码实现。
4. 最后说明已发现的需求与实现差距以及未执行的验收。服务历史基线和当前工作区可能已演进，跨仓验收须记录实际两端版本、配置和结果。

## 审查状态

本页是依据现有需求文档、追踪表和当前工作区源码作的静态追踪，不是课程成员最终模型审查、Blueprint 资产逐项核验或 UE/服务联调记录。各项检查的实际步骤与结果统一记录在[验证矩阵](../06_Test_Doc/01_VerificationMatrix.md)；模型审查记录见[建模与修订记录](03_AIModelingEvidence.md)。DEC-03～05 等未决事项见[课程基线](README.md#待决项)。
