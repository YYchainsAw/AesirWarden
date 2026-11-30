# 工程基线、私有资产快照与恢复

本页是 [UE #1](https://github.com/YYchainsAw/AesirWarden/issues/1) 的恢复入口，也是后续 #8/#18 包索引的追加位置。公开仓库不包含完整地图、外部Actor和第三方原始资产；本地完整快照仅作受限恢复，不上传公开Git或作为独立素材包分发。

## 当前基线

| 项目 | 记录 |
| --- | --- |
| 快照ID | `20261105-G0-01` |
| 代码基点 | `2adad0ad141b31148ce1216febf8f97c4b8a03ed`，包含快照时未提交工作区；实际文件以manifest为准 |
| 本次工作分支 | `docs/project-baseline-20261105` |
| 私有快照位置 | `D:/YYchainsaw/Builds/AesirWarden/Baselines/20261105-G0-01` |
| 独立恢复验证位置 | `D:/YYchainsaw/Builds/AesirWarden/RestoreChecks/20261105-G0-01/Project` |
| 当前入口 | `/Game/Main.Main`；必须同时恢复完整Content及Main的外部Actor/Object |
| 引擎 | `D:/Program Files/Epic/UE_5.8`，5.8.0，CL55116800，`++UE5+Release-5.8` |
| 构建目标 | `AesirWardenEditor Win64 Development`；Windows cooked包由#8另验 |
| 索引与校验 | 快照根目录`manifest.json`、`manifest.sha256`；**14,492文件、29,202,668,027字节**，包含逐文件SHA-256、代码状态、引擎及插件描述指纹 |
| Manifest SHA-256 | `8420aae4674cb50a9a6afa1b40bcce47bccea9598820e09067ef886c0bcf8231` |
| 恢复工具SHA-256 | `recovery-tools/project_baseline.py`：`1f143a102335940ace3cd54a64b51ce4d5511f3c04d68faa061dba5ed2fbdda4` |
| 本次验证 | 2026-11-05完整快照、独立恢复及运行后复核均14,492文件校验通过；全量Editor构建、菜单16项、9项资产加载、Main启动smoke通过；[结果索引](../07_Release/Evidence/ProjectBaseline20261105.json) |

当前Content约27GiB，Main外部Actor约8,823包、外部Object89包。精确文件数、字节数和哈希在实际快照manifest记录；不能只保存115KB左右的Main.umap。

## 快照保存什么

`project/`保存完整Content、Source、Config、Docs、Scripts、SourceArt、项目描述与仓库规则文件，包含未提交/未跟踪的当前功能。`metadata/`保存代码基点/工作区清单、二进制差异、Git历史bundle和引擎/插件指纹。真实工程文件是恢复依据，Git bundle不含LFS大文件载荷，不能单独代替Content。

不复制Binaries、Intermediate、DerivedDataCache、Saved、IDE缓存、凭据和运行时玩家数据。恢复后重新构建和生成缓存；不会因缺少本机SaveId或服务令牌而要求先部署NPC/RL。引擎本体不在项目快照中，需要自行安装记录的引擎构建。

快照project载荷保持创建时原样。本次恢复脚本修订与测试放在独立`recovery-tools/`，哈希见上表和toolkit-manifest.json；本基线应使用该修订工具，不使用project内更早的脚本副本。恢复验证报告、日志及只读资产核查工具放在verification/，不改写原Content或manifest。

## 创建新的私有快照

在原工程关闭资产保存操作后运行；输出必须是工程外尚不存在的新目录。脚本不覆盖已有快照，检测复制期间源文件变化、未拉取的LFS指针、路径越界与磁盘余量。

```powershell
py -3.11 Scripts/Project/project_baseline.py create `
  --snapshot 'D:\YYchainsaw\Builds\AesirWarden\Baselines\20261105-G0-01' `
  --engine 'D:\Program Files\Epic\UE_5.8'

py -3.11 Scripts/Project/project_baseline.py verify `
  --snapshot 'D:\YYchainsaw\Builds\AesirWarden\Baselines\20261105-G0-01'
```

示例ID已存在时必须选择新ID，不覆盖历史基线。校验失败应保留原快照和失败记录，定位差异，不用删除原工程解决。

## 从快照恢复

确认已安装UE5.8.0及记录的启用插件。`GASToolsets`是引擎实验编辑器插件，不是可随游戏重分发的运行库；`WaterExtras`依赖Water且属于实验样例内容，正式打包适用性在#8核验。插件描述路径和哈希见metadata/engine.json。

```powershell
py -3.11 'D:\YYchainsaw\Builds\AesirWarden\Baselines\20261105-G0-01\recovery-tools\project_baseline.py' restore `
  --snapshot 'D:\YYchainsaw\Builds\AesirWarden\Baselines\20261105-G0-01' `
  --destination 'D:\YYchainsaw\Builds\AesirWarden\RestoreChecks\20261105-G0-01\Project'

& 'D:\Program Files\Epic\UE_5.8\Engine\Build\BatchFiles\Build.bat' `
  AesirWardenEditor Win64 Development `
  '-Project=D:\YYchainsaw\Builds\AesirWarden\RestoreChecks\20261105-G0-01\Project\AesirWarden.uproject' `
  -WaitMutex -NoHotReloadFromIDE
```

恢复目标必须是新目录，脚本拒绝原工程、原工程内部、快照内部或任何已存在目录。恢复完成按manifest核对每个文件；新生成的构建/缓存不属于原资产校验范围。恢复副本直接用uproject生成IDE文件；metadata/history.bundle保留历史供后续Git恢复，重建开发仓库时使用完整project载荷恢复LFS文件，并保留未提交工作区说明。

## 不依赖AI服务的启动验证

仅给验证子进程设置：`AESIR_NPC_BASE_URL=http://127.0.0.1:9`、`AESIR_NPC_SAVE_ID=disabled-baseline`，移除该子进程的`AESIR_NPC_BEARER_TOKEN`。这会阻止本次验证使用线上存档/LLM；不修改原工程或全局环境。BT基线无需启动8012模型服务。

先在Entry用NullRHI运行已有`Aesir.Menu`自动化，再以`-game -RenderOffscreen`打开Main运行`Aesir.Menu.Smoke`。必须核对原始自动化结果、`START_MENU_MAIN_SMOKE_PASS`和没有`...FAIL`，不能只看进程退出码。Main smoke覆盖真实地图依赖和菜单→探索，不代替完整Boss胜败/重试或Windows cooked包。

本次实际命令与子进程隔离配置保存在快照`verification/run_validation.py`及各`*-result.json`中。重复验证使用该副本入口；需要换恢复位置时先核对脚本中的PROJECT_ROOT/VERIFY/ENGINE，不操作原工程。只读资产核查脚本位于`verification/verify_project_baseline.py`，读取实际`bUseReinforcementLearningPolicy=false`和`BT_AesirBoss`配置，未保存资产。

## 2026-11-05实际结果

| 检查 | 结果 | 原始证据（相对私有快照根目录） |
| --- | --- | --- |
| 快照完整性 | 14,492文件，0校验失败；Git历史bundle匹配 | verification/snapshot.json、manifest.json |
| 独立恢复与运行后校验 | 14,492文件，0校验失败；未复用Binaries/Intermediate | verification/restored.json |
| Editor重新构建 | 93项构建动作成功，151.49秒 | verification/RestoreBuild.log |
| 菜单自动化 | 16通过，0失败、0未运行，测试项0警告 | verification/MenuAutomation/index.json、menu-result.json |
| 资产与BT默认值 | 9项资产加载通过；Boss默认RL=false，BT引用正确；Main外部Actor8,823、Object89 | verification/AssetAudit.json、audit-result.json |
| Main独立游戏进程 | 菜单停留10秒时3个Boss不决策，玩家150生命不变；坐姿/起身、镜头、输入和HUD交接通过 | verification/main.log、main-result.json、screenshots/ |
| 恢复工具边界测试 | 6项通过，覆盖越界、既有目标、LFS指针、历史bundle和篡改检测 | Scripts/Project/test_project_baseline.py；修订副本在recovery-tools |

本轮没有启动NPC/LLM或RL服务；仅对验证子进程使用无效SaveId及回环地址。截图已做目视核对。验证结束后再次对恢复工程全部manifest文件校验通过，说明加载与测试未改写基线资产；原Main、Alice及核心流程源码的选择性哈希也与快照一致。

首次恢复被Windows并发创建目录时的路径检查中止，失败副本保留为恢复目录旁的`Project-FailedAttempt1`；修订工具先串行建立目标父目录，再并发复制，完整重跑通过。原快照、失败记录及原工程未覆盖。

构建仍有非首选MSVC及引擎弃用API警告；Main的-game日志保留编辑器widget、GameplayCue路径、WorldPartitionHLODUtilities与AlembicLibrary导入提示。它们没有阻断本轮smoke；不能写成运行零警告，cooked包的影响由#8继续核验。

## 第三方来源与恢复边界

| 内容 | 当前可定位来源 | 仍需保留的边界 |
| --- | --- | --- |
| Main场景 | 本机DarkRuinsMegascansSample；[迁移记录](../06_Test_Doc/04_DarkRuinsPerformanceAndMigrationHandoff.md) | 历史迁移哈希不能代替当前工程完整快照；领取/授权记录另核对 |
| Alice普攻/爆破动画 | 当前Content/ThirdParty/Epic/ParagonSparrow工作副本；[动画记录](12_CompanionCombatSetup.md) | 旧来源工程AesirCombatPrototype当前不存在，直接恢复现有Content；Sparrow领取与许可证明仍待确认 |
| 营火与Niagara | [来源清单](../01_Project_Overview/05_CreditsAndProvenance.md)中的Quixel/Fab和Epic样例 | 原作者与本人整合边界分开，许可版本/获取记录仍需归档 |
| Kenney UI | SourceArt下现存CC0 License.txt | 具体文件随私有快照保存，发布署名按来源记录 |
| Source Han Serif | SourceArt下原OTF和OFL.txt | 字体版本和许可文件随快照保存 |
| Emberhold | SourceArt/UI/Emberhold/SOURCE_AND_LICENSE.md | 原ZIP与解压LICENSE当前不存在；不得宣称原包/许可证原件已备份，当前工程工作副本仅作私有恢复 |

完整恢复可定位不等于所有第三方资产允许公开独立再分发；正式展示/发布的来源与许可核对仍归AUTH-01。

## 后续交付索引

| 类型 | 位置与状态 |
| --- | --- |
| 私有源码/资产 | 上述manifest、verification/summary.json及[仓库内结果索引](../07_Release/Evidence/ProjectBaseline20261105.json)已补齐 |
| BT cooked Windows包 | 待#8生成后追加包位置、哈希、代码/资产基线和实测日志 |
| RL Windows运行包 | 既有研发快照与AI #95/#96分别记录；最终模型与UE #18结果另追加 |
| 最终演示与报告 | [UE #31](https://github.com/YYchainsAw/AesirWarden/issues/31)及[报告提纲](../07_Release/03_TechnicalReport.md) |
