# Boss 策略错误与 BT 回退验证

对应 [UE #2](https://github.com/YYchainsAw/AesirWarden/issues/2)、KI-01 和 BR-RL-03。本轮只修复当前请求的响应校验与连续失败恢复；终局/重试生命周期由 #17 跟踪，本地模型托管由 #29 跟踪。

## 修复规则

- 完整合法的可行动响应在动作字段校验后清零；连续缺失、越界或小数动作继续累计，第 3 次调用既有 BT 接管入口。
- 完整合法的 `actionable=false` 响应清零且不执行动作；`action_id` 可以缺失或为 `null`，不能同时携带可执行动作。
- 响应字段保持 JSON 原始类型，序号和 Schema 精确匹配；不接受字符串代替数字/布尔、截断小数或先转换越界动作。
- `reason` 必须是非空字符串，`inference_milliseconds` 必须是有限非负数；仅通过全部校验后更新遥测模型标识。

服务字段依据固定 [AI 提交 3cb11368 的 BossPolicyResponse](https://github.com/YYchainsAw/aesir-ai-service/blob/3cb11368d0c94da429c39caa0d6d7f93e164aee1/rl/boss/inference_app.py)。本轮仍仅检查模型标识非空，正式部署模型身份和哈希核对另验。

## 重跑

关闭编辑器后，在工程根目录运行：

```powershell
py -3.11 Scripts/Boss/verify_policy_fallback.py --build
```

工具使用本机 UE 5.8 编译 Editor，在 Entry/NullRHI 执行 `Aesir.Boss.Policy`。可用 `--engine`、`--project` 和 `--output` 指定位置；省略 `--build` 时使用已有 Editor 二进制。输出包含构建/运行日志、原始 Automation 报告和 `summary.json`，默认保存在 `Saved/Verification/BossPolicy/` 的新目录。

测试服务仅监听随机回环端口，无需 Python 第三方依赖或真实模型。八种 HTTP 故障分别为缺失动作、越界动作、混合错误、坏 JSON、错误 Schema、HTTP 503、断连和超时。它们通过 UE 的真实 HTTP 请求及原回退入口检查计数、BT 启动和回退策略记录。回调注入测试另检查合法动作/无动作恢复、类型/必填字段和旧请求隔离。

工具仅为验证子进程设置测试服务地址，将 NPC 地址设为回环端口 9、存档设为 `disabled-baseline`，并移除 Bearer；不修改全局环境或项目服务配置。必须有 8 个回调及 8 个 HTTP 用例各自成功，且每类 HTTP 场景确实收到请求；跳过或漏掉任一套件都会失败。

## 2026-11-16 实际结果

| 检查 | 结果 |
| --- | --- |
| UE 5.8 Editor 构建 | 生产改动 34 动作、101.90 秒成功；最终测试修订增量构建 7.58 秒成功 |
| 自动化 | 16 成功，0 失败、未运行或跳过；含 8 回调用例与 8 个真实 HTTP 用例 |
| 故障请求 | 八类故障各 3 次，共 24 次；第三次错误停止策略轮询并启动实际 BT Brain |
| 合法恢复 | 错误两次后合法动作/无动作清零；null 与省略动作分别验证；错误响应不改写模型标识 |
| 旧回调 | 取消/替换/回退后旧结果被忽略，新请求仍可正常处理 |
| 警告 | 断连 29 条、超时 3 条底层 HTTP 警告保留；构建仍有既有编译器版本及弃用警告 |

代码基点为 `2adad0ad141b31148ce1216febf8f97c4b8a03ed`，分支 `fix/boss-policy-failure-fallback`；工作区包含既有未提交成果，确切本轮文件以 SHA-256 为准。最终运行用时 27.38 秒（含增量构建），原始证据在 `Saved/Verification/BossPolicy/20261116T020406056848Z/` 的 `Build.log`、`Unreal.log`、`Automation/index.json` 和 `summary.json`；[仓库内结果索引](../07_Release/Evidence/BossPolicyFallback20261116.json)保存文件哈希、测试清单、请求计数及范围。

## 验收边界

这些是 UE Editor 内的协议、传输与回退集成测试。测试 BT 用于确认真实 Brain 启动，不能代替 Main 中 Boss 动画、真实伤害、胜败、连续重试或 Windows cooked 包。RL-FAULT-01a..g 中仍需实际战斗/生命周期的部分继续保留；#2 的整场 BT 战斗和终局条件不能仅凭本工具关闭。

运行结果归档到 [发布证据目录](../07_Release/Evidence/)，原始大日志保留在本地输出目录。
