# 队友执行回执持久化与恢复（#21 第一阶段）

2026-10-30。本阶段在 #19/#20 的身份、绑定和真实执行回执链上增加本地持久队列与历史归档，不据此关闭 #20、#21 或总体验收 #22。普攻的 Main 实测通过情况仍以对应游戏日志为证；本文的隔离 SQL 结果不能替代真实 GAS、动画或伤害。

## 当前范围

| 模块 | 本阶段行为 |
| --- | --- |
| `FReceiptOutbox` | 保存实际 UE 执行回执，按服务 origin 与完整 game/player/save/npc 作用域分区；修改成功落盘后才替换内存中的持久队列 |
| `CompanionRecoveryProtocol` | 严格校验权威状态、历史 directive 身份与归档确认；构建既有 `/recovery/receipts` 信封，不输出可执行动作 |
| `UCompanionRecoverySubsystem` | 消费权威 generation/epoch/version 元数据，重连后核对原指令，补交未确认回执；不重放旧聊天、心跳、音频或攻击建议 |
| 聊天窗口 | 显示待确认、恢复未启用、保存失败等状态，提供“重试同步”；与“重试上一条”聊天请求区分 |
| 隔离测试服务 | 单进程、回环 HTTP、SQLite 显式测试模式、规则指令与 mock 对话，无线上凭据和真实模型调用 |

只队列已经由 UE 执行器报告的 `accepted`、`executed`、`rejected`、`expired`、`cancelled`，不添加 started/hit/completed 等协议枚举。`accepted` 只代表接收，不能代替实际伤害；归档也不能将一次历史事实变成新的世界动作。

## 落盘、隔离与失败边界

队列位于 `Saved/Companion/Recovery/Outbox/`，文件名由服务 origin 和完整 game/player/save/npc 分区生成。同玩家不同存档、不同玩家同名存档、同存档不同 NPC 或不同服务 origin 不共用队列。恢复身份来自已认证的 context/binding，不允许客户端自行切换玩家 UUID。

真实执行回执生成后、HTTP 发送前尝试同步落盘。队列保留原 run、encounter、memory_epoch、save_generation、request/directive ID、sequence、reported_at、实时请求 ID，以及已创建的归档批次 ID 和预期版本。文件不保存 Bearer、模型密钥、聊天正文或可执行 payload；凭据仍只从进程环境读取。

写入采用跨进程提交锁、已加载文件指纹核对、同目录临时文件与磁盘 flush，随后原子替换目标文件。Windows 使用 `MoveFileExW` 替换，避免先删除旧文件再写入的失败窗口。写入、确认删除或替换失败时不把候选修改伪装为已持久化，也不覆盖外部已经修改的队列。损坏文件、未知 schema、作用域不匹配及冲突内容会拒绝打开或提交，保留原文件供核对。

| 限制或异常 | 处理 |
| --- | --- |
| 每分区最多 256 条、文件最多 4 MiB | 拒绝新增并显示未保存状态，不静默淘汰原记录；已有队列继续尝试同步 |
| 捕获时尚未获得权威 save_generation | 允许以“世代未确认”落盘；不能事后套用新世代，不能进入历史归档 |
| generation 与当前权威状态不同 | 保留原记录并暂停该条补交，不冒认当前存档世代 |
| 队列年龄超过 7 天或创建时间比当前 UTC 超前 5 分钟以上 | 保留并暂停该条补交，显示需要核对；不静默删除，不据重试刷新记录年龄 |
| 断网、超时或传输确认不明 | 保留原记录和归档批次身份，按 2～60 秒退避；单次 HTTP 预算 8 秒 |
| 本地存储失败 | 明确显示未能保存或更新；原实时链路不因此冒充持久成功，已经发生的事实不会改写为新的动作 |

普通实时回执或历史归档响应必须通过原作用域与关联校验，才删除相应本地记录；删除也要成功落盘。历史 directive 的 GET 查询只用于身份核对，不是回执确认，不能单凭它清空队列。

退出、切图或会话失效会先撤销旧回调，再释放本地会话；退出不等待云端。尚未确认的已保存条目继续留在磁盘，下次发现并绑定同一作用域后再处理。活动队列计数只表示当前打开的分区，不是所有玩家与存档的全局待发总数。

## 恢复顺序

1. 通过原 context/run 链重新发现并绑定，取得可信玩家与存档作用域。
2. GET `/v1/scoped/recovery/state`，严格核对作用域和当前服务实例，读取权威 save_generation、memory_epoch、state_version。本阶段只缓存元数据，不缓存完整记忆正文或本地关系总分。
3. 对旧 run 或已经释放的 encounter 中的待确认项，GET `/v1/scoped/recovery/directives/{directive_id}`，核对原 request、run、instance、epoch 和指令身份。未知或不匹配的记录保留原关联，不换 ID 重新执行。
4. 把稳定归档批次 ID、expected_state_version 与原回执一并落盘，再 POST `/v1/scoped/recovery/receipts`。普通网络重试沿用这份原批次，不改回执内容、序号或时间。
5. 只有明确收到 `409 / STATE_VERSION_CONFLICT`，才清除该批次准备状态、重拉权威状态，并用新批次 ID 保留原回执身份重试。其他冲突、unknown 或未确认结果不能借换 ID 重做。
6. 校验归档确认后删除本地记录。服务可能重放旧实例提交的安全确认，响应 instance 不必等于当前实例，但原 scope、request、run 等关联仍必须一致；不能将旧确认当成新动作。

当前活动 encounter 的回执继续走 #20 原实时发送与原请求重试。历史补交只处理旧 run 或显式释放的 encounter，不与当前实时链抢先执行世界操作。`stored=0` 可以是合法确认：重复回执或终态之后被忽略的新 accepted 不意味着需要再攻击一次。

聊天窗口的“重试同步”只重新检查持久队列与权威状态，不发送旧聊天，不重启旧技能。世代未知、保留期限或来源冲突等条目即使重试也不能靠重新编号绕过校验。

## 线上前提

2026-10-30 再次通过 SSH 只读核对，`baota-server:/www/wwwroot/aesir-ai-service` 仍为提交 `1fed4c7c891121b720544d072d01064d924febe6`，配置读取结果仍为 `storage=json`、`identity=development`；未输出密钥或玩家正文，未改变服务器配置。

JSON 开发存储没有启用持久 recovery API，可能返回 `RECOVERY_UNAVAILABLE`。本轮不自动迁移、重启或修改线上服务，当前对话和战斗连接沿用现有配置。后续需要独立完成 SQL schema/存储、Bearer 与存档授权准备，再验证真实重连和迁移边界；本地 SQLite 仅是显式隔离测试后端，不能称作生产 SQL/Bearer 已部署。

## 当前验证记录

| 检查 | 已有证据与边界 |
| --- | --- |
| Python 语法 | 两个新脚本 `py_compile` 通过 |
| 隔离 SQL HTTP | 9 项通过；服务启动 3 次、重启 2 次，最终自有进程已停止；无真实模型、无真实 UE 伤害、未以此验证 UE 磁盘队列 |
| 回执恢复覆盖 | 稳定指令重放、实时/归档共同去重、丢失确认后原批次重试、终态不倒退、版本冲突后新批次保留原回执、跨重启原身份确认、reset 后旧 epoch 归档、确认再次重启可读、未知指令拒绝 |
| reset 样本有效性 | 先断言 mock 对话生成非空记忆，再断言 reset 清空记忆并保留关系与 save_generation；旧回执归档不恢复记忆或重复改变关系 |
| UE 构建 | Editor Win64 Development 构建通过，最终日志 `Saved/Companion/RecoveryBuildHttpFixtureFix.log` |
| UE 协议、队列与生命周期 | 新增 34 项通过：协议 8 项、持久队列 12 项、生命周期 14 项；包含独占提交锁、容量不冻结、损坏文件保留、同步状态回调关闭或确认删除 |
| UE 到隔离 SQL 的真实 HTTP | `Aesir.Companion.Recovery.HttpContract.DiskReloadAndVersionConflict` 通过，实际调用生产恢复模块完成权威状态、两条回执落盘、客户端对象重建、历史身份查询、409 后新批次补交、SQL 确认、磁盘删除及 run 清理；回执是显式测试夹具，不冒充 GAS 伤害 |
| 队友、动画、BT、菜单联合结果 | 最终 109 个不同测试全部通过，0 未运行、0 未解决失败。联合首轮 108 项通过，唯一 HTTP 夹具漏带顶层 encounter_id 导致 422；仅修正该测试后增量编译并专项复验通过，未重复运行其余已通过项 |

联合原始报告为 `Saved/Companion/RecoveryFullRegression/index.json`，保留首轮已解决的失败；HTTP 修正后的专项报告为 `Saved/Companion/RecoveryHttpVerifiedRegression/index.json`。最终按测试路径汇总的来源与结果位于 `Saved/Companion/RecoveryValidation/validation.json` 和 `final-test-results.json`，没有改写原始报告。109 项中 41 项带警告通过，来源为原生敌人未配武器追踪网格、既有 GameplayCue 配置及两项聊天拒绝夹具；不能写成零警告。原探索/战斗两项 HTTP 与新恢复 HTTP 共三项均实际运行，未跳过。首轮专项中损坏数据夹具直接把数组元素追加回自身触发 UE 容器断言，已先复制元素再追加；修正后的 StrictStoredSchema 在联合回归通过。

最终 SQL 报告：`Saved/Companion/RecoveryContractRuntime/Verify-2e99b362-f892-49e2-a2e1-04d0f57d571d/verification.json`。测试发生于 2026-10-30，北京时间 14:40:01～14:40:11。报告明确标记 `real_llm=false`、`real_ue_damage=false`、`ue_disk_queue_tested=false`。

## 复现隔离测试

以下 PowerShell 命令使用本机已有服务依赖环境与隔离源码镜像。脚本会清除继承的 AESIR/LLM 环境、禁用 dotenv，限制运行目录为本工程 `Saved/Companion` 的子目录，禁用代理与重定向，并只启动、终止它自己创建的回环服务进程。不要把路径换成线上数据库或真实玩家运行目录。

```powershell
$npcProject = 'D:\YYchainsaw\Unreal-Projects\AesirWarden'
$npcPython = 'D:\YYchainsaw\.codex-worktrees\aesir-ai-service-alignment-20261023\.venv\Scripts\python.exe'
$npcSource = Join-Path $npcProject 'Saved\Companion\CombatServicePatch\mirror'

& $npcPython -m py_compile (Join-Path $npcProject 'Scripts\Companion\run_recovery_contract_service.py') (Join-Path $npcProject 'Scripts\Companion\verify_recovery_contract.py')
& $npcPython (Join-Path $npcProject 'Scripts\Companion\verify_recovery_contract.py') --service-root $npcSource --port 18021
```

验证脚本要求端口未被其他进程占用，自动创建新的专属运行目录，跨两次重启使用同一测试数据库，写入脱敏 `verification.json` 后清理自有进程。不会停止已经占用端口的服务。丢失确认场景是在服务提交后丢弃应用响应正文，不代表注入了 SQL 提交失败。

要为 UE HTTP 专项单独启动 SQL 夹具，使用新的专属目录和独立端口：

```powershell
$npcRecoveryRuntime = Join-Path $npcProject ('Saved\Companion\RecoveryContractRuntime\UE-' + [guid]::NewGuid().ToString())
& $npcPython (Join-Path $npcProject 'Scripts\Companion\run_recovery_contract_service.py') --service-root $npcSource --runtime-root $npcRecoveryRuntime --port 18022
```

另一个 PowerShell 窗口运行 UE 测试时设置：

```powershell
$env:AESIR_NPC_RECOVERY_CONTRACT_URL = 'http://127.0.0.1:18022'
```

新 recovery HTTP 专项使用 `AESIR_NPC_RECOVERY_CONTRACT_URL`。原探索/战斗两项 HTTP 合同测试仍使用单独 JSON/memory 夹具与 `$env:AESIR_NPC_CONTRACT_URL = 'http://127.0.0.1:18020'`，不要将两个地址混用。未启用相应夹具而日志说明跳过时，不能把那次运行记为对应 HTTP 契约已通过。两者都只接受显式端口的回环 HTTP 测试地址，不接受线上域名或真实凭据。

## 后续范围

本阶段尚未实现 `sync/facts` 的真实事实生产、按项确认与 reset 后记忆/关系分项处理，也未实现完整记忆/关系缓存、所有未知 operation 的按 ID 查询恢复、跨设备分支读档合并或整个 #21 故障验收。`sync/state` 的消费与事实冲突恢复仍需后续接入；不增加未发布的 cursor feed，不上传本地关系总分覆盖云端。

后续应集中验证 UE 队列前后计数、客户端与服务重启、确认丢失、两玩家/同名档隔离、离线积压→reset→两端重启→旧队列补交，以及明确的 SQL/Bearer 部署证据。#20 的 Main 爆破动画、真实导航、故障注入与录屏等未完成项继续单独登记，不因本阶段服务测试通过而关闭。
