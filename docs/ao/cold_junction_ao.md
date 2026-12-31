# AoColdJunction — 冷端温度活动对象（TMP75）

整板唯一 TMP75（0x48）与唯一软 I2C 总线的所有者，为最多 8 路热电偶提供冷端补偿温度。
总体设计见 `docs/qp-application-design.md`，TMP75/总线硬件配置见 `README.md`。

## 1. 基线与不变量

| 项目 | 内容 |
| --- | --- |
| 需求 | 周期读取 TMP75 并发布 `CJC_SIG`；失效时以 1 Hz 心跳持续发布无效；自愈重试 |
| 独占资源 | `tmp75_t`（构造注入 `tmp75_board_get_device()`）+ `i2c_soft` 总线（仅任务上下文） |
| 状态机/变量 | QHsm 手写 2 状态（Starting / Sampling）；`temp_c`、`err_cnt`（饱和计数）、`have_reading`、`te_tick`（1000 ms） |
| 假设 | TMP75 按上电默认配置运行（9-bit 连续转换、0.5 °C 量化）；应用层不写配置寄存器，改分辨率属板级职责 |

## 2. 不变量、事件与状态机

1. **心跳不变量**：`CJC_SIG` 每 1 s 恰一条（成功=有效温度；连续失败 ≥3=invalid），通道据此
   取值并判新鲜度，不自设老化计时。
2. **I2C 串行**：所有 `i2c_soft` 事务只发生在本 AO 的 RTC 步内（QV 协作天然串行），不在
   ISR 访问；总线错误恢复重试在板级 `tmp75_board` 的 transfer 内。
3. **有效性**：`valid=1` 当且仅当存在带内成功读数（-30.0..+85.0 °C）且 `err_cnt < 3`；
   失败仅递增 `err_cnt`，恢复后立即清零并回有效。温度有效性只描述冷端源本身；TC 通道消费
   方式（状态 6）见 `docs/ao/channel_ao.md`。

| 信号 | 参数 | 路由 | 说明 |
| --- | --- | --- | --- |
| `TICK_SIG` | 无 | 静态 `te_tick` 自投 | 周期 1000 ms |

输出 `CJC_SIG {float temp_c; uint8_t valid}`：发布到 8×AoChannel + AoModbus，池A 动态事件。

```text
AoColdJunction (top, 初始 → Starting)
└── Starting      （entry：首读 + 发布 + arm te_tick；一次性瞬态）
    └── Sampling  （1 Hz 周期采样）
```

| 状态/事件 | 守卫 | 动作 | 目标 |
| --- | --- | --- | --- |
| Starting entry | 首读成功且在带内 | `err_cnt=0`、`have_reading=1`、更新 `temp_c`，发布 valid=1 | — |
| Starting entry | 首读失败/越界 | `err_cnt=1`，发布 invalid（`have_reading=0`），不写 `temp_c` | — |
| Sampling `TICK_SIG` | 成功且在带内 | `err_cnt` 非 0 时记恢复日志；清零、更新 `temp_c`，发布 valid=1 | 不变 |
| Sampling `TICK_SIG` | 失败/越界 | `err_cnt++`（到 0xFF 饱和），发布 `{temp_c, err_cnt<3}` | 不变 |

Starting entry 完成后经 `Q_INIT_SIG` 自动进入 Sampling；故障自愈不设故障态，只由 `err_cnt`
与 invalid 心跳体现。`te_tick` 周期 1000 ms（`COLD_JUNCTION_AO_TICK_MS`），无 disarm 路径。

## 3. 容量、RTC 与故障路径

队列 4 槽（tick + 裕量）；QTimeEvt 1 个。RTC：软 I2C 读温度约 6 字节 ≈ 0.5~3 ms（位延时
5 µs + `wk_delay_us`），为常驻最长 RTC，需实测收口。

| 故障 | 分类 | 处理 |
| --- | --- | --- |
| TMP75 NACK/IO 错 | 合法异常（接线/器件） | `err_cnt++`，≥3 发 invalid；每 1 s 自愈重试 |
| 温度越界（-30..+85 °C 外） | 合法异常（位翻转/器件异常） | 按读失败计（`err_cnt++`），拦离谱值；带内错值是 I2C 无 CRC 的固有残余 |
| 配置寄存器被扰动（器件复位回默认） | 无影响 | 全程按默认配置运行，复位回默认即回到在用配置 |
| 上电首读 0 °C 假值窗口 | 已消除 | 板级契约：`board_init()` 返回时至少完成一次转换（将来改配置须延时 `tmp75_conversion_time_ms()`） |
| 上电探测 NACK | 合法异常 | board 层已记录；本 AO 不阻塞启动，靠心跳揭示 |

## 4. 日志点与验证

仅输出 L1 结果层三事件（tag `cold_junction_ao`），不输出周期心跳值或采样观测日志：

| 事件 | 级别 | 格式串 | 触发与防刷屏 |
| --- | --- | --- | --- |
| 传感器读失败 | warn | `sensor read failed (tmp75=%d)` | 仅 `err_cnt==0` 时故障首拍输出一次；持续失败不重复 |
| 连续失败达到无效阈值 | error | `sensor invalid after %u consecutive failures` | 仅 `err_cnt` 递增到 `COLD_JUNCTION_AO_ERR_LIMIT`（3）时输出一次；越界也按读失败计；恢复前不再输出 |
| 传感器恢复 | info | `sensor recovered (previous errors=%u)` | 成功、带内且 `err_cnt!=0` 时输出一次，携带恢复前连续失败次数 |

上板验证：断开/恢复 SDA/SCL，≤3 s（3 拍）内出现 invalid 心跳与 TC 通道状态 6，恢复后下一条
心跳 valid，并核对三条 L1 日志；冷启动（环境温度 ≠ 0 °C）首条 `CJC_SIG` 即真实值，无上电
0 °C 假值。
