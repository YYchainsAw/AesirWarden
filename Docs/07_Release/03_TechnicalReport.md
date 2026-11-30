# AesirWarden技术报告

本文件从G0阶段开始积累，最终服务于[年底交付#31](https://github.com/YYchainsAw/AesirWarden/issues/31)。未执行项保留为待验证，不把规划、源码存在或服务测试写成真实游戏结果。

## 交付问题与范围

目标是可玩Windows动作战斗原型，至少包含真实冻结策略控制的RL Boss、AI集成演示和技术报告。个人投入每周14小时，2026-12-31前交付；[任务分配](../05_Development_Guide/14_YearEndDeliveryAssessment.md)记录预算和切片。

## 系统与分工

UE负责当前世界、观测、导航/动画/GAS、真实伤害、胜败和重试；Boss模型负责高层动作选择，本地推理与BT使用同一执行边界；NPC服务负责语言、人格和受支持意图，UE复核与执行。

本人承担UE、Boss RL和整合；NPC服务维护者承担该服务及约定交接。最终报告用真实提交、差异和运行证据说明个人工作，原始素材作者单列。

## 实现与设计依据

- [共享Boss执行边界ADR](../02_Design_Doc/TDD/Decisions/01_ADR001SharedBossExecutor.md)：BT/RL选择高层动作，执行规则由GAS统一复核。
- [部署边界](../02_Design_Doc/TDD/Decisions/03_ADR003SplitAIDeployment.md)：Boss本地推理，NPC远程语义，实时世界权威在UE。
- 开源方法、选定模型及实际适配：待R0/R1/R2完成后补入，不把其他引擎/MPE模型直接当UE实战成果。

## 版本与证据入口

源码、完整私有资产、引擎与构建/恢复结果集中维护于[工程基线与恢复](../05_Development_Guide/15_ProjectBaselineRecovery.md)。功能实测引用[验证矩阵](../06_Test_Doc/01_VerificationMatrix.md)和相应开发指南，最终包/模型/服务另记精确版本与哈希。

## 实际验证结果

| 对象 | 本轮结果 | 证据 |
| --- | --- | --- |
| G0完整资产快照及独立恢复 | 2026-11-05：14,492文件快照/恢复/运行后校验通过；93项动作Editor构建成功，菜单16测试、9项资产加载和Main菜单→探索smoke通过 | [基线结果](Evidence/ProjectBaseline20261105.json)，完整日志与截图见私有快照verification |
| 完整BT游戏循环 | 待M1验收 | #4/#7/#8 |
| 真实RL Boss与回退 | 待M2验收 | #5/#18/#29及AI #96 |
| Alice首版集中验收 | 待本期复验；历史普攻Main链路已有通过记录 | #19/#20/#30及对应指南 |
| 最终Windows/描述性对照 | 待交付版本验收 | #31 |

## 限制与后续

现有项目包含未进入公开仓库的地图、外部Actor、第三方角色/动画。完整快照用于私有恢复；素材获取与许可、真实模型质量、完整游戏重试和cooked包分别验证。报告不从少量演示回合推断统计显著性或玩家体验提升；完整语音/同步与多敌偏好研究不由首版局部结果自动完成。
