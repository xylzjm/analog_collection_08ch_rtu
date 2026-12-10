# AoChannel — 通道采集活动对象（×8 实例）

单类 8 实例（ch1..ch8），每实例独占一路 SIG24131（SPI1 共享、独立片选）与该路前端
开关；一个 AO 一个文件（`app/channel_ao.h/.c`）。总体设计见
`docs/qp-application-design.md`。

## 1. 基线与范围

| 项目 | 内容 |
| --- | --- |
| 需求 | 按配置（TC/PT100/4-20 mA/0-10 V）周期采样输出校准工程量；TC/PT100 断线检测与测量互斥、3 s 切换；**先检后测**（上电/改配后先断线检查再出首值）；上报通道状态 |
| 状态机 | QHsm 手写（`Q_TRAN`/`Q_SUPER`），一状态一处理函数 |
| 独占资源 | `analog_input_t`（构造注入：`channel_ao_ctor(me, ch, input)`，组合根经 `analog_input_board_get(ch)` 接线——板级 API 与 AO/事件层均 0 基）：SIG24131 配置/读数、CV/COM 前端开关、IDAC |
| 依赖接口 | `analog_input.h` 六操作：`configure / read_sample / convert / enable_break_detection / disable_break_detection / check_wire_break`（全部非阻塞，延迟经出参返回） |
| 扩展变量 | `cfg`（生效配置）、`pending`（待应用）、`cjc_temp`/`cjc_valid` 缓存、`wire`（断线结果）、`last_value`、`settle_ms`、`filt`（码值滤波状态，`channel_filter_t`）、`log`（日志状态，`channel_ao_log_t`，第 9 节） |

## 2. 职责与不变量

1. **模式互斥不变量**：硬件任一时刻只处于"测量模式"或"断线检测模式"；`read_sample/convert`
   仅测量模式合法，`check_wire_break` 仅检测模式合法（接口契约）。
2. **配置所有权**：`cfg` 是生效配置的唯一副本，变更只能经 `CONFIG_SET_SIG` 进入，
   经 `pending` + `APPLY_SIG` 隔离重入（§6）。
3. **校准语义**：`convert()` 直接输出校准后工程量（板级换算模块内完成
   `raw × gain + offset`；TC 已含冷端补偿，线性型已按 `linear_min/max` 映射）。
4. **测量值有效性**：TC 通道在冷端无效期间不输出换算值（状态 5、值冻结）；断线检测
   期间值冻结、状态维持上一结果（**无"检测中"过渡码**，断线在检查完成时揭示）。
5. 所有等待（稳定拍、窗口、采样周期）都是状态 + 时间事件，无忙等无阻塞。
6. **改配隔离不变量**：改配不同 dispatch 重入——`CONFIG_SET_SIG` 只缓存 `pending`
   并投递 `APPLY_SIG`、转 Unconfigured，真正 `configure()` 在下一 dispatch 才执行；
   定时器迟到事件经 FIFO 必落 Unconfigured 被默认忽略（零守卫定理与纪律见 §6）。

## 3. 事件契约与通道状态码

| 信号 | 参数 | 来源 → 本 AO | 存储 | 处理与过期 |
| --- | --- | --- | --- | --- |
| `CONFIG_SET_SIG` | `{ch, cfg}`（`ch` 0 基，与镜像/KV 同基；构造入参 `ch` 亦 0 基） | 发布（AoModbus：启动加载 / 写帧提交成功） | 池B 动态 | `ch != me` 显式忽略；命中→改配隔离（`pending=cfg` + post `APPLY_SIG` + 转 Unconfigured，§6） |
| `APPLY_SIG` | 无 | `applyEvt` 静态自投 | 静态 | 仅 Unconfigured 响应：`configure(pending)`→重入先检后测；该态唯一出边 |
| `CJC_SIG` | `{temp_c, valid}` | 发布（ColdJunction 1 Hz） | 池A 动态 | 复制进 `cjc_temp`/`cjc_valid` 缓存，不保存事件指针 |
| `SAMPLE_SIG` | 无 | `te_sample` 自投 | 静态 | 仅 Measuring 响应；采样一步 |
| `SETTLE_SIG` | 无 | `te_settle` 自投 | 静态 | Detecting=检查就绪；Settling=转换就绪；迟到事件结构上不可达（§6） |
| `BREAK_WINDOW_SIG` | 无 | `te_break` 自投 | 静态 | 仅 Measuring 响应→Detecting；他态默认忽略 |
| 输出 `MEASURE_SIG` | `{ch, value, status}`（`ch` 0 基） | 本 AO 发布 | 池A 动态 | 每次采样一条（含冻结分支）；断线检查发现断线即时揭示一条 |
| 输出 `CFG_APPLIED_SIG` | `{ch}` | 本 AO 发布 | 池A 动态 | apply 成功才发布（无 ok 字段：失败只发状态 6，不改变 AoModbus 记账） |

通道状态码（`status`，u16，与寄存器映射一致，wire 值冻结）：

| 码 | 含义 | 触发 |
| --- | --- | --- |
| 0 | 正常 | 有效测量 |
| 1 | 未配置（无生效配置） | AoModbus 镜像初值表达（含 flash 加载失败），等待上位机下发；重配隔离途经不发布（状态维持，无闪烁） |
| 2 | 热电偶断线 | TC 通道断线检查发现回路开路（线位不可分辨） |
| 3 | PT100 激励线断 | PT100 通道 `ANALOG_INPUT_WIRE_BROKEN_LEAD` |
| 4 | PT100 回流线断 | PT100 通道 `ANALOG_INPUT_WIRE_BROKEN_RETURN` |
| 5 | 冷端无效（TC） | `!cjc_valid` 时的采样拍 |
| 6 | 硬件/IO 错误 | `configure/read_sample` 返回 ERR_IO/ERR_STATE |
| 7 | 转换超量程 | `convert` 返回 ERR_CONVERSION |

断线码按**通道类型**解释：TC 通道任一断线结果一律报 2（回路开路，两根线位不可
分辨）；PT100 按线位报 3/4；PT100 收到不可分辨的 `ANALOG_INPUT_WIRE_BROKEN`
（本板前端不产生）视为前端契约违约，报 6。断线在检查完成时揭示、采样拍持续维持。

## 4. 状态机

```text
AoChannel (top, 初始 → Unconfigured)
├── Unconfigured
└── Working
    ├── Detecting    （断线检测硬件模式）
    ├── Settling     （测量硬件模式，转换稳定）
    └── Measuring    （测量硬件模式，周期采样）
```

| 状态 | 定性含义/合法事件 | entry | initial/超状态不变量 |
| --- | --- | --- | --- |
| `Unconfigured` | 无生效配置/改配隔离中，不碰硬件测量路径；唯一出边 `APPLY_SIG` | disarm 全部定时器（无条件）；**不发布状态**（镜像维持，无 1 码闪烁） | Working 不变量：`cfg` 已被 `analog_input_configure()` 接受 |
| `Working` | 配置生效；`CJC_SIG`/`CONFIG_SET_SIG` 公共处理 | — | initial 目标由配置类型决定（APPLY_SIG 重入路径） |
| `Detecting` | 硬件在断线检测模式，值冻结、状态维持 | `enable_break_detection(&d)`→arm `te_settle(d)`（不发布） | `check_wire_break` 只在此态合法 |
| `Settling` | 硬件在测量模式，等首个有效转换 | arm `te_settle(settle_ms)` | `settle_ms` 由来源转换写入 |
| `Measuring` | 周期采样循环 | arm `te_sample(ticks)`；可检测型 arm `te_break(3000)` | `read_sample/convert` 只在此态合法 |

事件—配置—行为要点：

- `CONFIG_SET_SIG`（`ch==me`，Working 叶）：**改配隔离**（§6）——先撤防三个定时器，
  再 `pending=cfg` + post `APPLY_SIG` + 转 Unconfigured；Unconfigured 内命中则只合并
  到最新 `pending`（连续改配合并为一次 configure）。
- `APPLY_SIG`（仅 Unconfigured）：`configure(pending)` 成功 → `cfg=pending`、
  `settle_ms=d`、发布 `CFG_APPLIED_SIG {ch}` → 可检测型进 Detecting、线性型进
  Settling（**先检后测**重入，此刻 FIFO 已无迟到事件）；失败 → 发布状态 6 留
  Unconfigured，等下一次写配置（无 ok 回调——失败不改变 AoModbus 记账，
  `config.applied[ch]` 保持 0，同值重写即重试）。
- Detecting `SETTLE_SIG`：`check_wire_break` → 断线即发布状态 2/3/4（按类型），
  完好不发布（0 随首条测量值）→ Settling。Settling `SETTLE_SIG`：`do_sample()` →
  Measuring。Measuring `SAMPLE_SIG`：`do_sample()`；`BREAK_WINDOW_SIG` → Detecting。
- 迟到定时器事件（撤防失败漏达）落 Unconfigured 或不处理它们的叶子，QHsm 默认
  忽略——防御性无害（§6 保证其结构上不可达）。

模型检查：初始转换目标 Unconfigured 无守卫；Detecting/Settling entry 不读触发事件
参数（延迟经扩展变量 `settle_ms` 传递）；所有副作用在处理函数 switch 分支内。

## 5. `do_sample()` 动作

```text
wire != OK                            → 发布状态 2/3/4（值冻结），返回
read_sample(&code)                    失败 → 发布状态 6（值冻结），返回
TC 且 !cjc_valid                      → 发布状态 5（值冻结），返回
code = channel_filter_push(&filt, code)   滤波码值（convert 之前）
convert(code, ctx, &value)            失败 → 发布状态 7（值冻结），返回
last_value 更新；发布 MEASURE_SIG(ch, value, 0)
```

`值冻结` = 值字段填 `last_value`（尚无首值时 0），有效性以状态码为准。`ctx` 组装：
全部字段无条件填写（`cold_junction = cjc_temp`、`linear_min/linear_max = cfg.*`、
`gain/offset = cfg.*`），各输入类型只消费自己需要的字段。

### 软件滤波（码值域，`channel_filter.*`）

- **位置与形态**：`do_sample()` 内对 ADC 码值滤波、再 `convert()` 换算；滤波值经
  转换后即遥测值（输入寄存器 +0..+1 = 滤波后工程值，上位机唯一可见值）。不滤冷端
  温度、不加原始值寄存器；采样三值与统计窗日志见第 9 节。
- **算法**：中值-3 + 一阶 EMA 级联（int32 进、int32 出，在 `convert()` 之前）。中值
  级对单调转换可交换（仿射映射下逐位等价于滤工程值）；输出向最近整数取整
  （±0.5 LSB 量化）。
- **参数编译期固定、全通道同参**（`channel_filter.h` 单一出处：τ = 0.2 s、窗口 3、
  `CHANNEL_FILTER_ENABLE` 默认 1）：不进 KV、不动 `ch_config_t`/寄存器布局，避开
  已部署设备的 load_cfg 迁移陷阱。α = 1/(1+τ·R) 按生效速率现算（速率档经
  `rate_millihz()` 查表取得；α 本身现算、无查表、无 libm）。阶跃 95 % 落定
  ≈ 3τ = 0.6 s（τR ≫ 1 的档位；低速档离散修正显著，落定约 4 个样本，已知
  接受项）。
- **准入规则**：通过 wire/read/CJC 三道前置检查的样点才进窗（CJC 无效拍不进窗，
  与冻结语义对齐）；`convert` 失败的真实激励样点已进窗——状态 7（超量程）由此
  描述的是滤波后码值（convert 的入参）而非原始样点，恢复行为分两种情形：
  持续越界（≥2 拍进窗）把 EMA 拉向被拒码值，恢复首拍可能过冲（测试固化的
  2667/2111 轨迹）；单/双拍毛刺被中值掩掉，状态 7 最多延迟 2 拍才揭示（单拍
  越界根本不揭示）。冻结值永不进窗（故障分支早退在推入之前，结构上自然
  成立）。Settling 首拍走完整滤波路径，首次推入预填窗口与 EMA，首值立即有效、
  无暖机跳变。
- **状态与复位**：`channel_filter_t`（中值窗口 3×int32 + 计数 + EMA 状态 + α，
  24 B/实例）内嵌 `channel_ao_t`，每 AO 独占。改配（APPLY 成功路径）复位窗口并按
  新速率重算 α——换类型/换速率必复位，防跨量程脏窗口残留。
- **总开关**：`CHANNEL_FILTER_ENABLE = 0` 时 `channel_filter_push()` 直通，
  `channel_filter_init()/channel_filter_reset()` 编译为 no-op（保留签名），
  开关同时是 ROM 逃生口，接口形状不变（宿主测试 `test_channel_filter_disabled`
  固定该契约）。

已知接受项（不在本轮处理）：低速档 EMA 平滑弱（主要防护是中值-3）；100 Hz 下
50 Hz 混叠不归本滤波；TC/PT100 的 EMA 曲率误差可忽略；冷端温度不滤（CJ 噪声不被
平滑）；断线检测模式切换不复位滤波——Detecting/Settling 空窗期间不采样，窗口/EMA
跨检测空窗保留旧值，恢复 Measuring 首拍按配置速率 α 计权旧状态（带空窗滞后）；
输出 ±0.5 LSB 量化，满量程（2^23）处 float 状态自身粒度约 1 LSB；无板上
raw 对比手段。

## 6. 定时设计与改配隔离

采样周期 = `ceil(1e6/R)` tick（R 单位 mHz，现算而非查表——见总体设计 §1 理由 6），
`te_sample` 为周期定时器（Measuring entry arm 一次），速率恒 ≤ 标称。稳定延迟
（`configure/enable/disable` 返回，整毫秒）直接 arm，0 至少 arm 1 拍。

### 定时器竞态的结构规避（零守卫）

竞态：改配事件与 `te_settle` 到期同队竞速时，迟到到期会落进重入后的状态被误当
"就绪"（提前 `check_wire_break` = 假断线报警，提前 `do_sample` = 违先检后测）。
QP 不自动丢弃迟到事件（`QTimeEvt_disarm` 契约明言由状态机处理）。

规避机制：**改配经 Unconfigured 隔离 + `APPLY_SIG` 跨派发延迟重入**。定理依赖三条
结构事实（评审可机械检查，违反即定理失效）：Unconfigured 不 arm 任何定时器、
唯一出边（转换）是 `APPLY_SIG`；定时器 arm 只发生在 Detecting/Settling/Measuring
的 entry；叶 exit 无条件撤防自己的定时器（返回值忽略——无锁存，误调无毒）。改配转换
**先撤防三个定时器**，再"缓存 `pending` + post `APPLY_SIG` + 转 Unconfigured"。
顺序不可颠倒：撤防先于 post 保证任何迟到到期都
入队在 `APPLY_SIG` 之前（撤防前已到期 = 先入队；撤防后定时器停摆 = 不可能再投）。
由 FIFO 全序：迟到事件必先于 `APPLY_SIG` 派发 ⇒ 落点恒为 Unconfigured ⇒ 被默认
忽略；`APPLY_SIG` 派发时队列已无同类定时器事件，新 arm 代永不与旧事件混淆。
**零守卫、零旗标、零计数**，无挂死失败模式。

不采用 `QTimeEvt_wasDisarmed` 守卫（锁存有双改配覆盖、boot 毒化等缺陷，失败模式
是静默挂死）；纯信号拆分方案因迟到事件与真事件代际不可辨识而不可行。

## 7. 容量与故障路径

| 项目 | 数值 |
| --- | --- |
| 队列 | 13（启动 8×CONFIG_SET + 1×CJC + ≤3 tick + 1×APPLY = 13，无显式余量，安全来自总体设计 §7 的抽干性质——四项并不同时出现；×8 = 104 槽） |
| QTimeEvt | 3/通道（24 个）；静态 `APPLY_SIG` 8 通道共用 1 个 |
| RTC | SPI ≈0.3 ms + 浮点换算 ≈0.5 ms（-O1 估算，**实测收口**）≤ 1 ms |

| 故障 | 分类 | 处理 |
| --- | --- | --- |
| 断线 | 合法异常 | TC→2、PT100→3/4（该通道状态寄存器），检查完成即揭示、采样拍维持 |
| SIG24131 IO 错误 | 合法异常 | 状态 6，下拍重试；连续失败不升级（读失败逐拍 warn 带 streak，见第 9 节） |
| 冷端失效 | 合法异常 | TC 状态 5 值冻结，CJC 恢复后自动续测 |
| `convert` 超量程 | 合法异常 | 状态 7，值冻结，下一拍继续 |
| configure 失败 | 合法异常 | 状态 6 + 降级 Unconfigured 等待重配 |
| 队列/池耗尽 | Bug/容量缺陷 | 满队由 `QActive_post_` 的自检（<130>）断言暴露，不静默丢 |

## 8. 验证要点

宿主测试 `tests/test_channel_ao.c`（真实 QP dispatch + 事件/tick 注入）覆盖：先检后测
轨迹、3 s 循环、状态码映射（含 `wire_status_code` 用例）、改配竞态穷举（迟到事件全落
Unconfigured、连续改配合并为一次 configure）、速率档位（fake 调用日志）、滤波集成
（发布值 = convert(滤波码值)、单点毛刺抹除、故障拍冻结值且窗口不动、CJC 无效拍
不进窗、APPLY 复位无旧量程残留、超量程进窗后的恢复轨迹）。纯模块
`tests/test_channel_filter.c`（另有 `-DCHANNEL_FILTER_ENABLE=0` 直通变体
`test_channel_filter_disabled`）覆盖：毛刺抹除、阶跃落定样本数对照 τ = 0.2 s 解析值
（多速率档）、α 边界（2.5/100 Hz）、历史极值界、±0.5 LSB 量化界、复位重填、
仿射交换性（含滤波生效的敏感性断言，恒等实现可证伪）。日志捕获测试
`tests/test_channel_ao_log.c`（白盒捕获，同一源以 N=1 与 N=3 两个构建注册）
钉死：每样点输出、N>1 节流边界、统计窗 min/max/pp/avg 算术、改配清窗、
`read_streak` 计数与饱和、掩码门控、val %.5f 直打（不 UB、不截断）、win_n 封顶不溢出、
错误/断线四行（点 9~12）、CJC 变更检测（含哨兵首拍）、LSB 四锚点。
上板验证：断线注入（2 / 3、4）、冷端失效（5）、8×100 Hz 压测（队列 `getQueueMin` ≥ 5）。

## 9. 应用层日志

日志代码全部位于 `app/channel_ao.c` 的“应用层日志”专区（格式串只出现在该
专区），状态在 `channel_ao_t::log`（`channel_ao_log_t`，只被日志专区读写，
改配时整体清零）。配置宏的唯一出处是 `app/channel_ao.h`：

| 宏 | 默认 | 含义 |
| --- | --- | --- |
| `CHANNEL_AO_LOG_MEAS` | 1 | 采样值日志总开关；0 时编译裁剪每样点与统计窗输出，错误/状态日志不受它控制 |
| `CHANNEL_AO_LOG_MASK` | 0xFF | 每通道一位（bit 0 = ch0，0 基），1 = 输出；0 时该通道全部日志静默且不做记账 |
| `CHANNEL_AO_LOG_MEAS_N` | 1 | 采样值节流：每 N 样点一行；1 = 每样点全量 |

默认全量档（MEAS=1、MASK=0xFF、MEAS_N=1）在 8×100 Hz 下约 800 行/s：每行都在
AO 上下文里同步格式化，经 RTT（1 KB 缓冲、`NO_BLOCK_SKIP`，缓冲不足整行丢弃）
上送；出厂与压测场景用 `CHANNEL_AO_LOG_MEAS_N` 或掩码收敛流量。

### 9.1 日志点清单

tag：采样类 `ch_meas`（点 1、2），状态/错误类 `channel_ao`（其余）；格式串
全英文 ASCII。点 3 与点 11 由原有两行逐字迁入，级别不变。

| # | 级别 | tag | 触发 | 格式串 |
| --- | --- | --- | --- | --- |
| 1 | debug | ch_meas | 转换成功的样点，节流每 N 样点一行 | `ch%u raw=%d filt=%d val=%.5f` |
| 2 | info | ch_meas | CJC 1 Hz 心跳触发；窗内有样点才输出，打完清零 | `ch%u n=%u raw[%d..%d] pp=%d raw_avg=%.5f filt[%d..%d] filt_avg=%.5f` |
| 3 | debug | channel_ao | APPLY 成功（配置被驱动接受） | `ch%u configured: type=%u rate=%u` |
| 4 | info | channel_ao | 随点 3 一条 | `ch%u LSB=%u pV/cnt` |
| 5 | info | channel_ao | 进入 Measuring（含断线窗口循环后的每次重入） | `ch%u measuring: period=%u ms` |
| 6 | debug | channel_ao | Working 中改配被隔离（同时整体清零日志状态） | `ch%u reconfig isolated` |
| 7 | info | channel_ao | 冷端 valid 或温度（变更检测按 1 mC 量化）相对上次记录变化 | `ch%u cjc valid=%u temp=%.5f` |
| 8 | warn | channel_ao | `read_sample` 失败，每次失败一条 | `ch%u read fail st=%d streak=%u` |
| 9 | warn | channel_ao | `convert` 失败（超量程），code = 滤波后码 | `ch%u convert fail code=%d` |
| 10 | warn | channel_ao | `configure` 失败（APPLY 失败） | `ch%u config fail st=%d type=%u rate=%u` |
| 11 | debug | channel_ao | 断线检查发现断线（原行迁移，级别不变） | `ch%u wire break: %u` |
| 12 | warn | channel_ao | `check_wire_break` 失败 | `ch%u wire check fail st=%d` |

`read_streak` 为连续读失败计数：失败递增、成功清零、饱和 255；点 8 每拍一条
不节流，需要安静时用掩码关断该通道。点 1 的 `raw` 是滤波前码，在
`channel_filter_push()` 之前捕获；`filt` 为滤波后码。点 3 的 `rate` 是
`APP_RATE_LIST` 速率码（0..12），点 5 的 `period` 是采样周期的 1 ms tick 数
（ceil(1e6/速率_mHz)）。

### 9.2 统计窗字段含义

- `n`：窗内样点数；`raw[a..b]`：滤波前码 min..max；`pp = b - a`（峰峰值）；
  `raw_avg = raw_sum / n`（双精度除法，`%.5f` 直打）；`filt[...]` 与 `filt_avg`
  同法（滤波后码）。
- 准入与滤波窗一致：wire/read/CJC 三道前置检查全过的样点才进窗，`convert`
  失败的样点照样进窗；故障早退与冻结拍永不进窗。
- 触发与清零：CJC 心跳（1 Hz）触发输出并清零 n/极值/和；窗空不出行；
  `tick_n`（节流）与 `read_streak` 不随窗口清零。改配隔离时日志状态整体清零，
  冷端变更检测复位为哨兵（构造后与改配后首个心跳必重报一次冷端状态）。
  `valid=0` 时打印的是上次成功读数的陈旧温度（`cold_junction_ao.c` 保留
  `temp_c`），非实时值。`temp` 的 %.5f 打印分辨率高于变更检测的 1 mC 量化，
  而 tmp75 步进至少 62.5 mC（本板 9-bit 档实际 500 mC），故无实际影响。
- 封顶：`CHANNEL_AO_LOG_WIN_MAX = 255`，到顶即停止入窗。24 位码域下
  255 × 2^23 < 2^31，样点计数与累加和绝不回绕。

### 9.3 val/temp 直读

`val` 与 `temp` 以 `%.5f` 固定 5 位小数直打浮点值，不做整数换算：`val` 是
工程值（float），`temp` 是冷端摄氏度。读法：25.5 → 25.50000；1000.7（float
即 1000.70001220703125）→ 1000.70001（舍入按 printf 语义）；-10 °C → -10.00000。
宽量程（±1e30）整数部分约 31 位，正文约 64 字节，加 EasyLogger 前缀（级别
＋tag 补齐）约 17 字节后整行约 81 字节，仍在 256 B 行缓冲内不截断。

### 9.4 LSB 标尺

输入端 pV/码 = round(2.5 V × 衰减 / (2^23 × PGA 增益))；5:1 衰减只作用于
电压/电流前端，增益见 README 板级资源：

| 类型 | 衰减 | 增益 | pV/码 |
| --- | --- | --- | --- |
| 热电偶 | 1 | 32 | 9313 |
| PT100 | 1 | 8 | 37253 |
| 4-20 mA | 5 | 2 | 745058 |
| 0-10 V | 5 | 1 | 1490116 |
