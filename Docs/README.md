# 开发笔记

这套文档供自己继续开发 UE、接入 Python 服务，以及准备演示和研究资料。先按下面的问题找入口。

| 我现在想做什么 | 从这里看 |
| --- | --- |
| 看当前目标和下一步 | [当前计划](05_Development_Guide/06_DevelopmentRoadmap.md) · [UE 任务看板](https://github.com/users/YYchainsAw/projects/2/views/3) |
| 查看12月31日交付安排、每周14小时预算与Issue分配 | [年底交付评估与任务分配](05_Development_Guide/14_YearEndDeliveryAssessment.md) |
| 查游戏流程和玩法规则 | [第一关流程](02_Design_Doc/GDD/01_GameFlow.md) · [战斗](02_Design_Doc/GDD/03_CombatDesign.md) · [Boss](02_Design_Doc/GDD/04_EnemyDesign.md) · [技能与成长草案](02_Design_Doc/GDD/05_MagicSystem.md) |
| 给蓝图和场景接线 | [流程控制器接入](05_Development_Guide/05_LevelFlowGuide.md) · [技术架构](02_Design_Doc/TDD/01_Architecture.md) · [GAS](02_Design_Doc/TDD/02_GasArchitecture.md) |
| 启动、编译、改配置或恢复工程 | [工程速查](05_Development_Guide/01_ProjectQuickReference.md) |
| 定位完整私有资产快照、逐文件哈希与独立恢复记录 | [工程基线与恢复](05_Development_Guide/15_ProjectBaselineRecovery.md) |
| 逐项对照15项AI能力的位置、已有计划、同步与断网边界 | [AI部署与离线行为](02_Design_Doc/TDD/06_Deployment.md) · [ADR-003](02_Design_Doc/TDD/Decisions/03_ADR003SplitAIDeployment.md) |
| 接入已采纳的对话编排、实时语音、游戏Agent、记忆和云端演进 | [NPC交互与服务演进](02_Design_Doc/TDD/07_NPCInteractionEvolution.md)，20项职责、用例扩展与交付依赖 |
| 按服务已实现能力升级UE，并验证文本动作与断网恢复 | [NPC v0.4跨仓接入基线](02_Design_Doc/TDD/08_NPCScopedHandoff.md)，锁定两仓提交、Bearer/绑定/epoch、支持边界和UE验收切片 |
| 配置和验证队友文本聊天、跟随与等待 | [队友文本接入](05_Development_Guide/11_CompanionTextSetup.md)，#19 配置、UI、取消/重试和实际验证边界 |
| 查 Bug 或检查改动有没有影响旧功能 | [已知问题](06_Test_Doc/02_KnownIssues.md) · [日常检查表](06_Test_Doc/01_VerificationMatrix.md) · [打包检查](07_Release/01_ReleaseChecklist.md) |
| 验证 DarkRuins 地图的性能与分区加载 | [完整测试流程与控制台命令](06_Test_Doc/03_DarkRuinsPerformanceTest.md) · [实测结果、迁移与优化交接](06_Test_Doc/04_DarkRuinsPerformanceAndMigrationHandoff.md) |
| 接入 RL Boss 或做对照实验 | [Boss RL 入口](08_RL_Research/README.md) |
| 复测 Boss 策略连续错误、合法恢复与 BT 接管 | [Boss 回退验证](05_Development_Guide/16_BossPolicyFallbackVerification.md)，UE #2 的回调与回环 HTTP 测试 |
| 设置 Main 的目标 Boss、验证胜败与结果页 | [第一关目标 Boss 与结果页](05_Development_Guide/17_MatchResultSetup.md) |
| 构建 Windows BT 包、验证包内胜败流程 | [Windows BT 基线构建与验证](05_Development_Guide/18_WindowsBTBaseline.md) |
| 查看课程 Word、说明对象职责或检查需求与 UML | [Word需求文档修订稿](09_Course_Analysis/Word/AesirWarden需求分析文档.docx) · [课程分析与基线](09_Course_Analysis/README.md) · [重试对象分析](09_Course_Analysis/01_RetryObjectAnalysis.md) · [需求追踪](09_Course_Analysis/02_Traceability.md) |

## 配套资料

- [项目简介](01_Project_Overview/01_ProjectBrief.md)和[范围](01_Project_Overview/02_GoalsAndScope.md)：介绍项目及已经确定的目标。
- [个人开发约定](03_Code_Standard/01_ProjectConventions.md)：命名、蓝图组织和日志等速查。
- [UML 源与预览](UML/README.md)：12份draw.io源、17页Desktop导出图，含新增部署及对话/语音生命周期；Technical保留历史参考。
- [素材与贡献来源](01_Project_Overview/05_CreditsAndProvenance.md)：素材归属和展示署名。
- [本轮建模证据](09_Course_Analysis/03_AIModelingEvidence.md)：真实输入、AI预审与修订，人工审查和运行验收分别登记。

Word位于Docs内的修订副本沿用COURSE-20261018-R1，已按2026-10-21的DEP/EVO扩展更新为版本1.2，共80页；外部原件保留。NPC原图与新增部署/语音图已由MCP保存、Desktop导出，Word回填范围及实际分页检查见[建模记录](09_Course_Analysis/03_AIModelingEvidence.md)。成员最终语义接受及UE/服务/实验运行验收仍需分别记录。

## 怎么维护

- 任务的进行中、阻塞和完成状态只在 GitHub 看板更新；本地计划只维护目标、顺序和开发入口。
- 一条规则只在一处完整说明。流程规则归游戏流程，接口归契约，Bug 状态归已知问题，其余页面用链接引用。
- 设计说明写清“要做什么、为什么、怎么接、还有什么没确定”。具体方案待确认时保留问题，不自动扩成任务。
- 日常检查记日期、结果和异常；正式打包与研究实验再记录完整的代码、资产、模型和测试条件。
