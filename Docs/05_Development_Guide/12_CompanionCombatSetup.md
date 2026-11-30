# 队友战斗执行与回执（#20）

2026-10-28，开发分支 `codex/companion-combat-issue20`，从 `main` 的 `f0c60c3` 建立。#19 中暂时无法实施的验收继续留待后续，不阻塞本次开发；不据自动化结果关闭 #19、#20 或总体验收 #22。

## 当前实现

Alice 新增原生 ASC、战斗资源属性及两项真实 GAS 能力。默认由 `BT_AliceScoped` 调度战斗，空闲时运行原 `BT_Alice` 跟随子树。保留原蓝图 Health 组件并与 GAS 同步，不重复创建蓝图已有组件。

| 指令 | 服务能力 / 正式 action_type | 当前执行参数 |
| --- | --- | --- |
| `艾莉，普攻` / `EIRIN basic attack` | `ability.alice.basic_attack` / `basic_attack` | 伤害 12，距离 3 米，冷却 0.5 秒，Montage 命中通知触发伤害，无资源消耗 |
| `艾莉，爆破` / `EIRIN burst` | `ability.alice.explosion` / `burst` | 伤害 35，距离 12 米，冷却 4 秒，Montage 命中通知触发伤害，消耗 20 / 100 资源 |

两项能力都通过现有 `AesirDamageExecutionCalculation` 对当前敌人施加 GameplayEffect，实际伤害仍受目标状态影响。Alice 的普攻和爆破现已增加 Montage 播放与命中通知代码，资产生成及验证进度见下方动画接入记录。爆破当前为单目标技能，尚无爆炸特效或范围伤害。普攻超距时会尝试自动接近，爆破仍要求目标已经位于射程内。BT 战斗分支在接近、施放和收招期间保持活动，不暂停自己的树；原生直接执行的兼容路径仍暂时暂停默认 AI 后恢复。视线阻挡、无敌、冷却、资源不足或不可打断时拒绝，不能把回复文字当作执行成功。

服务只接收/发送 `accepted`、`executed`、`rejected`、`expired`、`cancelled` 五种回执结果。启动与命中是日志阶段，不是额外的协议结果。`accepted` 表示接收；正常动画播放时，真实 GAS 扣血后继续等待收招结束再报告 `executed`。致死伤害同步触发遭遇结束或命中后被中断时，已发生的伤害仍记为 `executed`。

## 关卡和现有聊天窗口

`LevelFlowDirector.BeginBossCombat(PrimaryHostile)` 先进入本地 BossCombat，再使用聊天子系统已绑定的存档和 run，通过 `/v1/scoped/encounters/control` 开启同伴遭遇。绑定未就绪时定时重试，同伴服务不可用时本地战斗继续。开始菜单与开场阶段不会开启遭遇。

原型 GameMode 每 0.2 秒检查已登记目标 Boss 的血量，探索阶段目标受到伤害时尝试开始遭遇。关卡入口也可调用 `BeginBossCombat`，传入存活的目标。GameMode 汇总目标和玩家死亡事件，发布结果后进入 Results 并结束同伴遭遇。[目标登记与结果页](17_MatchResultSetup.md)

战斗阶段继续使用现有聊天快捷键/窗口。聊天子系统暂停探索心跳，将输入和“重试/取消”交给战斗子系统。遭遇关闭后恢复原 run 的探索链；关闭未确认时退役旧绑定。换存档、切图、角色失效、凭据变化或服务拒绝绑定时立即停止本地执行。旧敌人的死亡监听会在遭遇关闭时移除。

客户端在消费、GAS 激活及命中前复核绑定、遭遇、当前阶段、角色/目标状态和有效期；指令不能指定任意 Actor、坐标或未制作能力。四种已发布来源 `player_command/autonomy/event/fallback` 均适用相同执行检查。

## 去重、重试与取证

同一逻辑请求重试保留原 request ID、快照和首次发送时间；相同 directive ID 不再启动第二次 GAS。同 ID 不同内容拒绝。回执的 `order_id` 为原 directive ID，携带原 request、run、encounter、NPC 和策略版本，序号按指令递增。终态无法被迟到 accepted 或其他终态覆盖。

发送到 `/v1/scoped/tactical/executions` 的回执重试保留原 HTTP ID、`reported_at` 和 sequence。正常遭遇关闭最多等待 8 秒，然后本地失效并尽力补发已捕获回执。切图/失效路径也仅尽力发送；尚未实现 #21 的磁盘待发队列或离线持久确认。

按同一 `request` / `directive` 在 UE Output Log 中查找：

```text
Companion encounter bound
Companion combat response
Companion combat execution ... result=accepted
Companion combat GAS started
Companion combat GAS hit ... damage=...
Companion combat execution ... result=executed
Companion combat receipt acknowledged ... result=executed sequence=2
```

未满足“等眩晕再爆破”的条件时，服务返回澄清/none，不在 UE 注册未来动作。只有当前快照已满足的受支持条件才可即时执行。

## Python 配套改动和服务器

服务端原本未发布 `basic_attack` action。配套补丁新增正式动作、明确普攻意图与中英文解析、能力 ready 检查，以及未满足眩晕条件的澄清行为。未改变原有集火指令语义。

可审查补丁与前后 SHA256 清单位于 `Scripts/Companion/Service/`。基于服务源码 `e10b2b33f1b7a1b69f47c28de9eeb315b72ccb39` 制作；应用前逐文件校验，保留服务器既有 DeepSeek 改动和 `.env`。

已同步到 `baota-server:/www/wwwroot/aesir-ai-service`，原文件备份在站点外 `/etc/aesir-ai/dev/backups/issue20-20261028T020851Z/`。运行中的单进程服务已重启，监听 `127.0.0.1:18011`；`https://ai.yychainsaw.xyz/health` 返回 200。密钥和真实玩家数据未复制到工程。服务仍使用原 DeepSeek 配置；本轮不额外消耗真实模型调用来测试规则战斗指令。

需要手动启动时，从服务器项目根目录执行：

```bash
cd /www/wwwroot/aesir-ai-service
.venv/bin/python -m scripts.run_server --host 127.0.0.1 --port 18011
```

该端口已有进程时不要重复启动。当前采用单进程内存协调；重启后 UE 应重新 Play，重新发现 service instance 和绑定。

## 本轮验证记录

| 检查 | 实际结果及边界 |
| --- | --- |
| UE Editor Win64 Development | 构建通过，`Saved/Companion/Issue20BuildFinal.log`。存在引擎弃用提示与本机 MSVC 非首选版本提示 |
| 队友自动化 | 16 项通过，0 失败；含 4 项真实 GAS 执行、作用域/时限、回执生命周期及原探索回归。最终报告 `Saved/Companion/Issue20VerifiedRegression/index.json` |
| 真实 GAS 证据 | 隔离游戏世界实际扣血、资源消耗、冷却拒绝、四类来源、重复无二次伤害、命中前取消、致死时同步关闭。测试没有连接线上玩家存档 |
| 本机 HTTP 集成 | 上述 16 项中的两项实际连接隔离 Python 服务，验证探索兼容、遭遇控制、正式普攻/爆破、稳定重放、回执重试及重复/迟到不倒退终态。HTTP 测试的快照和回执为夹具，不冒充真实关卡伤害 |
| 菜单自动化 | 16 项通过，0 失败、0 测试警告；`Saved/Companion/Issue20MenuRegression/index.json` |
| Python 回归 | 353 项通过，1 条 Starlette 依赖弃用提示；隔离源码镜像执行，记录 `Saved/Companion/CombatServicePatch/validation.json` |
| 域名健康 | 补丁应用并重启后，本机监听和公网 HTTPS `/health` 均返回 200，不据此声明真实地图战斗端到端通过 |

4 项 GAS 测试带已知夹具警告：原生测试敌人没有蓝图武器 mesh / trace sockets，以及首次使用 GAS 时未配置 GameplayCue 搜索路径的引擎提示。不能将本轮写成“零警告”。

### Main 真实地图复验（2026-10-28）

用户随后完成两次 PIE。UE 日志及服务器执行记录确认以下结果，时间均为北京时间：

| 检查 | 实际结果 |
| --- | --- |
| 菜单与战斗切换 | 第二轮 10:19:19 进入探索，10:19:24 进入 BossCombat 并绑定遭遇；run=`85ebee7c-4d3a-c5e3-4470-82a4dbbf86cc`，encounter=`f46db17e-4089-a7db-9d85-458c1b2de676` |
| 普攻距离检查 | 10:19:25、10:20:13 两次均为 `rejected / TARGET_OUT_OF_RANGE`，两次 sequence=1 回执均获确认。没有普攻启动或伤害，因此仅记拒绝链通过，不记普攻命中通过 |
| 爆破实际执行 | 10:20:34.317 接收并启动 GAS，34.672 明确由 `BP_AliceCompanion` 命中敌人，实际伤害 35，34.733 确认 executed。request=`887f44c4-4a39-42fa-16a3-158ba3e6627a`，directive=`dadf6716-e4c1-46f4-bd02-eb812faf299b` |
| 服务端记录 | SSH 只读核对当前遭遇，共找到两条普攻 rejected，以及同一爆破的 accepted sequence=1、executed sequence=2，原 request/directive 与 UE 日志一致 |
| 请求与响应 | 战斗阶段 25 次请求、25 次响应：22 次 none、2 次普攻拒绝、1 次爆破；没有战斗阶段 HTTP 错误。none 不能计作攻击执行 |

10:20:41 的 Results 切换发生在 Stop PIE 的 `BeginTearingDown` 后，不能记作击败敌人、死亡或恢复探索通过。本轮没有主动重放/乱序、取消、过期或冷却拦截的实测证据；对应自动化结果与真实地图手测继续分别记账。

首次 PIE 在 10:18:24 经本机代理 `127.0.0.1:7897` 连接时出现 libcurl 35 / TLS 错误，10:18:39 重新绑定成功。两次 RecastNavMesh 警告均在退出清理阶段。另有编辑器预览加载时 `ABP_Alice` 的 GetCharacterOwner 空引用警告，未据此推断本次 GAS 失败；没有发现 Fatal/Ensure。未更改代理设置、动画蓝图或导航配置。

本轮筛选日志和不含聊天正文/凭据的记录保存在 `Saved/Companion/Issue20Playtest-20261028/`。据此将 Main 内爆破伤害与回执闭环记为通过，#20 整体验收仍未关闭。

### 后续集中手测

重新打开 UE、启动 Main，按原开始菜单进入探索。接近敌人并产生一次实际伤害，等待 `Companion encounter bound`。让 Alice 位于普攻射程外、附近有可导航路线，发送一次 `EIRIN basic attack`，观察同一 request/directive 的 `approach started` → `approach reached` → `GAS started` → `montage started` → `montage hit notify` → `GAS hit damage=12` → 收招结束后的 `executed` 回执。再集中验证爆破、立即重复爆破、治疗/护盾拒绝，以及敌人死亡后回到探索。动画动作与伤害时点一并观察；特效尚未接入，仍需以血量、资源、日志与回执取证。

除上节已确认的 Main 爆破与距离拒绝外，普攻实际命中、导航接近、动画表现、录屏、打包、Bearer、地图切换/死亡故障注入及 #21 持久恢复仍按后续环境集中验收。本轮没有要求用户逐项执行这些测试。

### 普攻自动接近补齐（2026-10-28）

针对上述两次超距拒绝，新增普攻接近阶段。只导航到当前绑定的敌人，移动目标持续由 UE 的 actor-goal 路径跟踪；不接受服务传入的任意坐标，不请求部分路径，不通过扩大伤害距离代替接近。导航接受半径为 2.6 米，并关闭角色/目标胶囊半径叠加；真正启动和命中仍检查 3 米的实际距离与视线。

接近保留原 request/directive、首次发送截止时间和回执序号，不延长 TTL；另有默认 4 秒的本地接近上限。接近期间能力状态为 blocked，当前行为为 approaching，尚未进入 GAS casting，不扣资源、不造成伤害。到达后再次检查存活、绑定、阶段、资源、冷却与忙碌状态，才启动原普攻。

取消、目标失效、原期限到期、路径失败/阻挡/偏离、接近超时及外部移动替换均结束原指令并回报原因。清理时先撤销回调，只终止本指令捕获的 MoveId；旧完成回调不会停止新移动或启动旧攻击。恢复行为树仅恢复本执行器拥有的暂停，并检查健康、控制器、阶段和树仍已启动。

同时修正真实 `UBehaviorTreeComponent` 暂停后 `IsRunning()==false` 的恢复判断，避免攻击完成后无法恢复原 AI。自动化使用真实运行时行为树验证自身暂停恢复、保留外部暂停以及不重启已被外部停止的树。

Editor 构建通过；本轮队友回归 29 项通过、0 失败，包含新增 13 项接近边界、原 GAS/作用域/回执回归，以及两项连接本机隔离 Python 服务的 HTTP 契约测试。菜单回归 16 项通过、0 失败、0 测试警告，报告为 `Saved/Companion/CombatApproachMenuRegression/index.json`。新增测试使用真实 PathFollowingComponent 的脚本路径与模拟到达，实际 GAS 扣血 12；它们不证明 Main 地图 NavMesh 已完成真实寻路。原生敌人夹具缺少武器 mesh 的警告仍存在。本轮没有改动服务器协议或再次部署 Python。

构建日志为 `Saved/Companion/CombatApproachBuildFinal.log`，最终报告为 `Saved/Companion/CombatApproachVerifiedRegression/index.json`。Main 上“接近后普攻命中”的手测仍待进行；上节 10:19～10:20 的记录保留为补齐前版本的历史实测。

### 行为树调度接入（2026-10-29）

用户确认将战斗行为接入 BT。现已生成并配置以下真实项目资产：

- `Content/Aesir/AI/Companions/BT_AliceScoped.uasset`：Selector 优先执行战斗 Sequence 和原生 `Execute Scoped Companion Directive` Task；空闲时通过 RunBehavior 运行原 `BT_Alice`。
- `Content/Aesir/AI/Companions/BB_AliceScoped.uasset`：继承原 `BB_Alice`，新增 `ScopedCombatHasDirective`（bool）、`ScopedCombatDirectiveId`（string）、`ScopedCombatTarget`（Actor）。
- `BP_AliceAIController` 的默认 `BehaviorTreeAsset` 已指向新树，`BP_AliceCompanion` 仍引用这个 Controller。新树含可在编辑器查看和调试的 graph，原 BT/BB 文件字节保持不变。

战斗 Blackboard 条件使用 `Observer Aborts=Both`，可以抢占正在执行的默认跟随子树，并在条件取消时中断原任务。协议响应仍先经原 C++ 执行器检查身份、作用域、角色、能力、目标及首次发送时限；收到后报告 accepted，只入队并发布黑板，不从 HTTP 回调直接启动 GAS。BT Task 捕获原 directive ID 后才启动同一执行器的接近/施法，并等待实际终态。

BT 战斗 Task 不暂停它自己的行为树。任务被停止、装饰器中断或所有者变化时，只能取消它捕获的指令，不能取消随后排队的新指令。已发生的致死伤害即使同步触发 BT 结束，也保留 executed。旧指令取消、新指令在同一帧排队时，会在旧任务退出后请求一次根分支重评估，避免新指令滞留在跟随分支。所有这些路径仍使用原 request/directive、截止时间和五种回执结果。

原生 AAIController 的兼容直接执行路径继续保留，供无该 BT 的隔离执行测试使用；正常 Alice 配置通过原生 Controller 检查真实正在运行的根树、Task 类型和三个黑板键后开启 BT 路由。等待 BT 的指令也有有效期检查，不因树停止或未 Tick 而续期。

可以在编辑器打开 `BT_AliceScoped`，Play 后选择 Alice 对应的运行实例观察。发送 `EIRIN basic attack` 或 `EIRIN burst`，观察战斗分支；在 Output Log 按同一 directive 查找：

```text
Companion BT combat routing ready ... tree=BT_AliceScoped
Companion combat queued for BT ... directive=...
Companion BT task entered ... directive=...
Companion combat approach started / reached ...
Companion combat GAS started / hit ...
Companion combat execution ... result=executed
Companion combat receipt acknowledged ... result=executed
```

只有超距普攻需要 approach 日志。终态清空黑板会触发 Both 装饰器的分支中断，所以 BT 调试器可能将刚结束的节点显示为 Aborted；执行成功与否应结合权威的 GAS 实际伤害和 executed 回执判断，不能把节点显示覆盖成新的取消结果。

生成入口为 `Scripts/Editor/setup_companion_combat_bt.py`，先备份将修改的三个包，拒绝覆盖不兼容或未保存的树，并校验原 BT/BB 哈希不变。`Scripts/Editor/verify_companion_combat_bt.py` 在全新进程中只读检查已保存 graph/runtime、真实 Blueprint 默认引用链、原生战斗和 ASC 组件，以及六个资产的哈希；不会启动 PIE 或保存资产。

本轮 Editor 构建通过，10 项真实 BT 专项回归通过，覆盖分支抢占/恢复、普攻实际扣血 12、处理中断不扣血、队列有效期、稳定重放、同帧替换、同步监听替换、致死中断和原生 Controller 桥接。资产重新生成和只读重载校验均退出 0，0 错误、0 警告。证据位于 `Saved/Companion/BTIntegration/`、`CompanionBTAssetFreshSetup.log`、`CompanionBTAssetVerification.log` 及 `CompanionBTReplacementRegression/index.json`。

最终联合回归 **55 项通过、0 失败、0 跳过**：队友 39 项（其中 BT 新增 10 项），菜单 16 项；两项 HTTP 测试实际连接本机隔离 Python 服务且完成清理，并非未启用跳过。报告为 `Saved/Companion/CompanionBTFinalRegression/index.json`，构建日志为 `CompanionBTBuildFinal.log`。27 项测试带前述原生敌人武器夹具/GameplayCue 搜索路径提示，不能记作零警告。

额外重跑生成脚本确认 `changed=false`，六个相关资产字节不变；幂等与只读联合校验命令行退出 0，日志 `Saved/Companion/CompanionBTIdempotency.log`。本轮使用 memory/mock 隔离服务，未修改或重启线上 Python，也未调用真实 LLM。

这些测试运行于隔离世界，未访问线上玩家存档。Main 地图内 BT 调试、真实 NavMesh 接近与完整战斗仍待集中复验；上述 BT 验证完成时尚未接入动画或特效，不据此关闭 #20。后续动画工作记录如下。

### Alice 战斗动画接入（2026-10-29）

本轮选择从本机完整 Sparrow 素材恢复动画，来源工程为 `D:\YYchainsaw\Unreal-Projects\AesirCombatPrototype`。恢复前会逐骨比较骨骼名称、父子关系及参考姿态，匹配当前 Alice 的 Sparrow 骨骼后，才复制以下两个片段；不需要重定向玩家动画。

| 动作 | Sparrow 片段 | 项目 Montage | Alice 默认属性 |
| --- | --- | --- | --- |
| 普攻 | `Primary_Fire_Med`（1 秒，命中点 0.32 秒） | `AM_Alice_BasicAttack` | `BasicAttackMontage` |
| 爆破 | `Q_Ability`（1.7 秒，命中点 0.765 秒） | `AM_Alice_Explosion` | `ExplosionMontage` |

Montage 位于 `/Game/Aesir/Animations/Companions/Alice/Montages/`，默认播放速率为 1。现有 `ABP_Alice` 已有连接到输出姿态的 `DefaultSlot`，继续保留原移动图。两个恢复片段位于本机忽略的 `Content/ThirdParty/Epic/ParagonSparrow/Characters/Heroes/Sparrow/Animations/`，不会随公共仓库提交；新检出工程仍需先补齐对应授权素材。

每个 Montage 只配置一个 `CompanionCombatHit` 分支点通知。运行时核对通知名称、捕获的 Montage 实例 ID、Montage 资产和 SkeletalMeshComponent，再施加一次真实 GAS 伤害；重复或旧实例的通知不能重复扣血。原片段自带的通知会从恢复副本中清除，避免重复发射或触发来源工程的声音。存在来源释放标记时采用该标记时点，否则使用初始比例选点；最终动作与命中帧仍需 Main 画面复验。

能力在前摇和收招期间都保持忙碌，BT 等待终态后继续。命中前取消或动画中断，不造成伤害；命中后中断保留已发生的伤害并报告 `executed`。自然播完却未收到有效命中通知时返回 `ANIMATION_HIT_NOTIFY_MISSING`；超时仅终止能力，不补造伤害。真实 Alice 缺少 mesh、AnimInstance 或 Montage 时明确拒绝，不使用旧定时器执行不可见攻击。0.15 / 0.35 秒前摇计时仅保留给无视觉资产的原生隔离测试夹具。

先完整构建 Editor，再通过 UE Python commandlet 运行 `Scripts/Editor/setup_companion_combat_animation.py`。需要恢复片段时设置：

```powershell
$env:AESIR_SPARROW_SOURCE_PROJECT = 'D:\YYchainsaw\Unreal-Projects\AesirCombatPrototype'
```

生成脚本在 `Saved/Companion/CompanionAnimation/BeforeSetup/` 备份将修改的包，并检查来源片段、来源/目标 Skeleton、原 AnimBP 和已有移动资产的哈希不变。`Scripts/Editor/verify_companion_combat_animation.py` 在新进程只读重载，检查已保存 Montage、命中通知、真实 Alice Blueprint 默认引用及受保护文件哈希；它不启动 PIE 或保存资产。生成和只读报告分别为 `Saved/Companion/CompanionAnimation/asset_setup.json`、`asset_verification.json`。

本轮验证状态（2026-10-29）：Editor Win64 Development 构建、资产生成与新进程只读重载均通过。`Aesir.Companion.Combat.Animation` **11 项通过，0 失败**；队友/菜单联合回归 **66 项通过，0 失败、0 未运行**，其中两项 HTTP 合同测试实际连接隔离回环服务，并未跳过。专项使用真实 Alice mesh、AnimBP 和 Montage 驱动动画更新及通知派发，检查普攻/爆破伤害、收招等待、命中前取消、命中后中断、错误实例通知、缺少动画或通知、伤害回调中取消，以及启动回调中取消并保留同素材的新实例。报告分别为 `Saved/Companion/CompanionAnimationRegression/index.json`、`Saved/Companion/CompanionAnimationFullRegression/index.json`，构建日志为 `Saved/Companion/CompanionAnimationBuildFinal.log`。

联合回归包含 38 项带警告的通过项，警告为隔离敌人未配置武器追踪网格及既有 GameplayCue 搜索路径提示；没有新增动画错误。重复执行生成脚本返回 `valid=true, changed=false`，已有资产字节未改变。原 AnimBP、Skeleton、移动资产和来源素材哈希保持不变。命中点目前按动画时长比例选取，尚未据此声明 Main 画面中的动作节奏与命中帧已经人工验收。

完成自动化后，Main 集中复验以下一组场景即可：

1. 正常进入战斗，射程外发送一次普攻，观察接近、转向、拉弓动作和命中帧扣血 12；收招后 BT 继续默认行为。
2. 发送爆破，观察独立施法动作、命中时扣血 35、资源减少 20，并检查同一 directive 的 `executed` 回执得到确认。
3. 在动作期间重试同一请求，确认没有动作重启、重复扣血或重复消耗；立即再次爆破仍受冷却/忙碌检查约束。
4. 检查攻击结束后原待机/跑步恢复，并在敌人死亡、遭遇结束或 Stop PIE 后确认没有迟到伤害及遗留忙碌状态。

这组复验仍不包含爆炸特效、范围伤害、打包与 #21 持久恢复，不据动画自动化结果关闭 #20。

### 聊天发送链路排查（2026-10-29）

此前运行日志只有 `combat response ... directive=none`，不能据此认定玩家没有点击发送。14:33 这轮服务端元数据确认收到的是无文本心跳，原因码 `INTERRUPT_FORBIDDEN:ui_popup`；该判断只阻止自主行为，明确文字指令不受它限制。客户端存在两个可使文字消失的路径：战斗交接广播完整会话重置、清空未发送草稿；窗口在本地请求受理前清空输入，拒绝路径也无法保留该文本。这些是代码确认的风险，尚不能倒推为该轮用户操作的唯一原因。

当前修复将同一 save/run 的入战切换通知与完整会话重置分开：窗口保留草稿和聊天记录，AI 和玩家控制器继续处理原有交接清理；真正取消、换存档或会话失效仍完整重置。按钮和 Enter 统一提交，输入仅在请求成功进入本地队列后清空；本地拒绝保留输入并显示原有错误。成功入队不等于服务返回 directive，更不等于 BT 执行完成。不会把已经发送的探索请求自动重发成新的战斗操作。

新日志只记录来源、字符数、状态和请求 ID，不记录玩家正文、凭据或上游响应正文。按以下链路排查：

```text
Companion chat submit: origin=button|enter chars=... combat=...
Companion chat send routed: mode=combat
Companion combat submit queued: request=... origin=player_command
Companion combat request: request=... origin=player_command chars=...
Companion combat response: request=... directive=... origin=player_command
Companion BT task entered: directive=...
```

本地拒绝会记录 `chat send rejected`、`chat submit rejected` 或 `combat submit rejected` 及固定原因码；后台请求明确标为 `origin=heartbeat`。队列立即发现当前场景不可用时也返回未受理、保留草稿；传输开始后的不确定失败仍按原逻辑请求重试，不另造 ID。失效守卫内不再次广播发送错误，避免重置监听器递归发送。

验证结果：Editor Win64 Development 构建通过（`Saved/Companion/ChatInputFixBuildFinal.log`）。新增 `Aesir.Companion.ChatInput` 8 项测试全部通过，包含真实窗口按钮/文本提交事件、实际 `BeginCombatHandoff`、会话重置、无存档/不确定请求/失效守卫/同步场景拒绝、接受后清空以及空输入不重复入队。队友和菜单联合回归共 **74 项通过，0 失败、0 未运行**，两项 HTTP 合同测试实际连接专用回环 mock 服务；报告为 `Saved/Companion/ChatInputFixFullRegression/index.json`。其中 41 项带警告通过，类别为原生敌人无武器追踪网格、既有 GameplayCue 配置以及两项测试故意触发的拒绝提示。没有用线上存档或真实模型调用完成这些测试。

只读加载实际 `BP_AesirPlayerController`，确认 `CompanionChatWidgetClass` 未另配蓝图，运行时使用本次修复的原生回退窗口；Controller 资产字节未修改。证据为 `Saved/Companion/ChatInputFix/widget_defaults.json`。本轮仍未据隔离回归声明 Main 中手动普攻的完整执行已经验收。

### Main 普攻、BT 与动画通知实测（2026-10-29）

用户修复后重新进入 Main，在入战前输入 5 字符草稿。北京时间 15:16:24.662 的 `chat draft preserved` 确认草稿在交接时保留；15:16:25.530 通过 Enter 提交，明确记录为 `origin=player_command`，约 293 ms 后收到 `ability.alice.basic_attack` 指令。

同一 request=`552b606e-4c7a-fde7-94be-f0aebc6ad7e1`、directive=`6f188e0a-0add-42cc-8e80-fee7062be9bd` 在 15:16:25.842 进入真实 BT Task，25.844 播放 `AM_Alice_BasicAttack`（instance=4）；26.221 收到该实例命中通知，GAS 对 Boss 造成 12 点伤害；26.847 生成 `executed / GAS_DAMAGE_APPLIED`，26.982 的 sequence=2 回执获服务确认。该指令的 BT、Montage、命中和 executed 日志各出现一次，Boss 遥测 `damage_received=12` 提供旁证。accepted sequence=1 和 executed sequence=2 是不同阶段的反馈，不能误计为两次攻击。

据此将这一轮 Main 手动普攻的“发送→服务指令→BT→Montage 通知→真实伤害→执行回执”记为通过，补充前节隔离回归留下的实机证据。该轮未出现普攻接近阶段，也没有接入动画后的爆破或故障注入，不据日志推断动画画面质量、导航验收或所有指令去重已完成。证据保存在 `Saved/Companion/Issue20Playtest-20261029-BTAnimation/`；#20、#22 仍未关闭，#21 回执持久恢复另见后续开发记录。

### 复现隔离 HTTP 回归

在配有服务依赖的 Python 环境中启动夹具，`--service-root` 指向已应用配套补丁的服务源码。脚本清除继承的 AESIR/LLM 变量、禁用 dotenv，使用专用测试存档、mock 聊天、单进程 memory 协调和独立运行目录：

```powershell
& $npcPython .\Scripts\Companion\run_contract_service.py --service-root $npcSource --port 18020
```

另一个 PowerShell 窗口设置 `$env:AESIR_NPC_CONTRACT_URL = 'http://127.0.0.1:18020'` 后运行 `Aesir.Companion` 自动化。未设置时两项 HTTP 测试会在日志中说明跳过；不要把这类运行记为 HTTP 通过。夹具只接受显式端口的回环 HTTP 地址，不接受线上域名或凭据。
