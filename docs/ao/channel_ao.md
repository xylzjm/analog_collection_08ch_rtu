# AoChannel — 通道采集活动对象（×8 实例）

单类 8 实例（`ch1..ch8`），每实例独占一路 SIG24131（SPI1 共享、独立片选）与该路前端开关；
一 AO 一文件（`app/channel_ao.h/.c`）。总体设计见 `docs/qp-application-design.md`，板级电气
与断线阈值锚点见 `README.md`「模拟输入」。

## 1. 基线与范围

| 项目 | 内容 |
| --- | --- |
| 需求 | 按配置（TC/PT100/4-20 mA/0-10 V）周期采样，经工厂 k/b 与用户 gain/offset 输出工程量并上报未校准 M；TC/PT100 断线检测与测量互斥、正常测量期 3 s 检查，确认断线后锁存检测态并 1 s 重检；先检后测；上报通道状态 |
| 状态机 | QHsm 手写（`Q_TRAN`/`Q_SUPER`），一状态一处理函数 |
| 独占资源 | `analog_input_t`（构造注入 `channel_ao_ctor(me, ch, input)`，组合根经 `analog_input_board_get(ch)` 接线；通道号 0 基）：SIG24131 配置/读数、CV/COM 前端开关、IDAC |
| 依赖接口 | `analog_input.h` 六操作：`configure/read_sample/convert/enable_break_detection/disable_break_detection/check_wire_break`（非阻塞，延迟经出参返回；断线检查 `enable` 返延迟 → `[等 → check]` 循环直到 OK（中间 PENDING+wait_ms）→ `disable` 返延迟） |
| 扩展变量 | `cfg`、`cal`（32 B 工厂系数副本）、`pending`、`cjc_temp/cjc_valid` 缓存、`wire`、`settle_ms`、`filt`（`channel_filter_t`）、`fault_status`（日志边沿基线） |

## 2. 职责与不变量

1. **模式互斥**：硬件任一时刻只处于测量模式或断线检测模式；`read_sample/convert` 仅测量
   模式合法，`check_wire_break` 仅检测模式合法。
2. **配置所有权**：`cfg` 是生效配置唯一副本，只经 `CONFIG_SET_SIG` 进入，经 `pending` +
   `APPLY_SIG` 隔离重入（§6）。
3. **校准语义**：滤波码值经 `analog_input_convert()`（`ops->convert`）先换算为未校准 M，
   再按 `M' = M*k + b` 做工厂校正，然后做传感器/量程换算；AO 最后施加用户“换算工程值 ×
   gain + offset”。`context.gain/offset` 承载工厂 k/b。TC 的 M 是不含冷端补偿的 mV，工厂
   校正后才加 CJC 查表；PT100 用校正后 ohm 做 CVD 与范围检查；线性型用校正后 mA/V 做
   `linear_min/max` 映射并保留外推。
4. **测量值有效性**：`MEASURE_SIG.value` 与 `frontend` 由 `status` 决定：0 时为滤波后校准
   工程值与未校准 M；非 0（1..8）时唯一出口 `publish()` 统一置为规范静默 NaN
   （`0x7FC00000`）。TC 在冷端无效期间不输出换算值（状态 6、NaN）；健康检测轮不发布新
   结果、状态维持上一结果（无“检测中”过渡码）；断线在检查完成时揭示并锁存至 Broken（每
   1 s 重检、每轮发布一条 NaN+故障码，期间不采样/不滤波/不转换）；恢复健康后 disable 回
   测量，首拍成功经 `publish()` 恢复并记 `fault cleared`。
5. **无忙等**：所有等待（稳定拍、窗口、采样周期）都是状态 + 时间事件。
6. **改配隔离**：`CONFIG_SET_SIG` 只缓存 `pending`、投 `APPLY_SIG` 并转 Unconfigured，
   真正 `configure()` 在下一 dispatch 执行；迟到定时器事件经 FIFO 必落 Unconfigured 被
   忽略（§6）。

## 3. 事件契约与通道状态码

| 信号 | 参数/存储 | 来源与处理 |
| --- | --- | --- |
| `CONFIG_SET_SIG` | `{ch, cfg, cal}`，池B | 发布（AoModbus：启动加载 / 原配置写帧提交成功）；`ch != me` 忽略；命中→复制 `pending=cfg` 与本地 `cal`、post `APPLY_SIG` + 转 Unconfigured（§6） |
| `APPLY_SIG` | 无，静态自投 | `applyEvt`（8 通道共用）；仅 Unconfigured 响应：`configure(pending)`→先检后测重入；该态唯一出边 |
| `CJC_SIG` | `{temp_c, valid}`，池A | 发布（AoColdJunction 1 Hz）；复制进缓存，不保存事件指针 |
| `SAMPLE_SIG`/`SETTLE_SIG`/`BREAK_WINDOW_SIG` | 无，静态 `QTimeEvt` | `te_sample` 仅 Measuring 响应；`te_settle` 用于 Checking 检查步就绪（PENDING 续 arm）与 Settling 转换就绪；`te_break` Measuring 3 s 窗口→Detecting，Broken 1 s 重检→Checking，他态忽略 |
| `DETECT_ABORT_SIG` | 无，静态自投 | 仅 `start_detection()` 失败（Checking entry 或 Broken→Checking 重检 enable 失败）时：发布 `publish(7)` + `publish_applied(0)` + 自投；仅 Detecting 超状态响应→Unconfigured；检查/disable 失败不投递 |
| 输出 `MEASURE_SIG` | `{ch, value, frontend, status}`，池A | 每次采样一条（含故障早退）；断线检查完成（首次揭示与 1 s 重检）各一条；恢复 0 随首个测量值 |
| 输出 `CFG_APPLIED_SIG` | `{ch, applied}`，池A | apply 成功 `applied=1`；运行期写失败降级 `applied=0`；configure 失败不发布（applied 保持 0，状态 7 + 同值重写重试） |

通道状态码（`status`，u16）：

| 码 | 含义 | 触发 |
| --- | --- | --- |
| 0 | 正常 | 有效测量 |
| 1 | 未配置 | 无生效配置（AoModbus 镜像初值，含加载失败）；等待上位机下发；改配隔离途经不发布（无闪烁） |
| 2 | 热电偶断线 | TC 检查发现回路开路（线位不可分辨） |
| 3 | PT100 激励线 P（AIN_P）断 | `BROKEN_LEAD_P`（泛型 `BROKEN_LEAD` 兜底同码） |
| 4 | PT100 激励线 N（AIN_N）断 | `BROKEN_LEAD_N` |
| 5 | PT100 回流线断 | `BROKEN_RETURN`（含多线全断归并） |
| 6 | 冷端无效（TC） | `!cjc_valid` 时的采样拍 |
| 7 | 硬件/IO 错误 | `configure/read_sample` 返回非 OK；检测运行期写失败（enable/check 写 N 相/disable）降级；检查读失败；PT100 泛型 `BROKEN`/不可分辨断线（前端违约） |
| 8 | 转换超量程 | `analog_input_convert()` 返回 `ERR_CONVERSION`，或用户 gain/offset 后非有限/溢出 |

断线码按类型解释：TC 任一断线结果报 2；PT100 按线位报 3/4/5；PT100 不可分辨结果（本板前端
不产生）视为契约违约报 7。测量值契约：状态 0 时 `value` 为滤波后工厂/用户校准工程值、
`frontend` 为滤波后工厂校正前 M；任何非 0 状态经 `publish()` 置两者为规范静默 NaN
（`float_quiet_nan()`，高字 `0x7FC0`、低字 `0x0000`），恢复后下一拍成功采样恢复。

## 4. 状态机

```text
AoChannel (top, 初始 → Unconfigured)
├── Unconfigured
└── Working
    ├── Detecting            （断线检测超状态）
    │   ├── Checking         （一轮检查：enable → PENDING/SETTLE）
    │   └── Broken           （断线锁存：1 s 重检）
    ├── Settling             （测量硬件模式，转换稳定）
    └── Measuring            （测量硬件模式，周期采样）
```

| 状态 | 含义/合法事件 | entry / initial | 退出/超状态 |
| --- | --- | --- | --- |
| `Unconfigured` | 无生效配置/改配隔离中，不碰硬件测量路径；唯一出边 `APPLY_SIG` | entry：disarm 全部定时器；不发布状态 | Working 不变量：`cfg` 已被 `configure()` 接受 |
| `Working` | 配置生效；公共处理 `CJC_SIG`/`CONFIG_SET_SIG` | initial：可检测型→Detecting，线性型→Settling | 改配公共路径（见下） |
| `Detecting` | 检测超状态（硬件检测模式）；不采样/不滤波/不转换 | 无 entry；`Q_INIT_SIG`→`Checking` | exit 撤防 `te_settle`/`te_break`；`DETECT_ABORT_SIG`→Unconfigured；default→Working |
| `Checking` | 一轮检查（PT100 两相推进）；健康轮不发布 | entry：`start_detection()`；非 OK→状态 7 + applied=0 + 自投 abort；OK→arm `te_settle(d)` | `SETTLE_SIG` 处理检查步；default→Detecting |
| `Broken` | 断线锁存；不 disable、不采样，1 s 重检 | entry：arm `te_break` 单次 1000 ms（`CHANNEL_AO_BREAK_RETRY_MS`，period 0） | exit 撤防 `te_break`；`BREAK_WINDOW_SIG`→`Checking`（重新 enable）；default→Detecting |
| `Settling` | 测量模式，等首个有效转换 | entry：arm `te_settle(settle_ms)` | exit 撤防 `te_settle`；`SETTLE_SIG`：`do_sample()`→Measuring |
| `Measuring` | 周期采样 | entry：arm `te_sample(ticks)`；可检测型 arm `te_break(3000)` 周期 | exit 撤防 `te_sample`/`te_break`；`SAMPLE_SIG`：`do_sample()`；`BREAK_WINDOW_SIG`→Detecting（经 INIT 进 Checking） |

行为要点：

- `CONFIG_SET_SIG`（`ch==me`，Unconfigured 与 Working 均适用）：复制 `pending=cfg` 与 `cal`
  （工厂系数只在收到本事件时替换，校准写不触发）；Working 及子状态先撤防三个定时器、缓存
  pending、投 `APPLY_SIG` 后转 Unconfigured；迟到事件经 FIFO 先于 `APPLY_SIG` 派发并落
  Unconfigured；`ch != me` 返回 `Q_UNHANDLED`。
- `APPLY_SIG`（仅 Unconfigured）：`configure(pending)` 成功 → `cfg=pending`、`settle_ms=d`、
  复位 `wire=NORMAL`/`fault_status=OK`、复位滤波并发布 `CFG_APPLIED_SIG{applied=1}` → 经
  Working initial 进 Detecting（可检测型）或 Settling（线性型）；失败 → 发布状态 7、保持
  Unconfigured 等下一次写配置（不发布 `CFG_APPLIED_SIG`，`applied_mask` 位保持 0，同值
  重写重试）；等待期间不采样。
- `Checking` entry：enable 失败 → 状态 7 + `CFG_APPLIED_SIG{applied=0}` + 自投
  `DETECT_ABORT_SIG`（后续由 Detecting 处理→Unconfigured，不自动重试）。
- `Checking` `SETTLE_SIG`：调 `check_wire_break(&ws,&wait)`：
  - `PENDING`：arm `te_settle(wait)` 留在 Checking（PT100 P 相→N 相；TC 一次 OK）。
  - `OK` 且 `ws==NORMAL`：不发布；`disable_break_detection(&d)` 成功 → `settle_ms=d` 转
    Settling；失败 → 补发状态 7 + applied=0 后直接转 Unconfigured（不投 abort）。
  - `OK` 且 `ws!=NORMAL`：更新 `wire`、映射故障码，发布 NaN+故障码（TC 2 / PT100 3、4、5），
    不 disable、不转 Settling、不 arm `te_sample`，转 Broken 锁存；每轮检查发布一次（PT100
    故障类型变化走 `fault changed`）。
  - 非 OK（检查错误，含 check 读失败与 check 写 N 相失败）：发布状态 7 并复位 `wire=NORMAL`，
    随后 `disable_break_detection(&d)`：成功 → `settle_ms=d` 转 Settling（后续采样仍失败再
    报 7，成功则恢复）；失败（如写 N 相失败后板级已 `mark_unconfigured()`）→ 发布
    `CFG_APPLIED_SIG{applied=0}` 后直接转 Unconfigured（不重复状态 7，不投 abort）。
- `Broken`：`BREAK_WINDOW_SIG` → `Q_TRAN(Checking)` 由 Checking entry 再次 enable（PT100 回
  P 相、TC 重写检测配置）；enable 失败经 `start_detection()` fail-stop（状态 7 + applied=0 +
  自投 abort）。锁存期间不 arm `te_sample`、不采样/不滤波/不转换，镜像保持上次 NaN+故障码。
- `Settling`/`Measuring`：Settling `SETTLE_SIG` 执行 `do_sample()` 并转 Measuring；
  Measuring `SAMPLE_SIG` 执行 `do_sample()`，`BREAK_WINDOW_SIG`（3 s 周期）→ Detecting；
  恢复健康后 Checking `OK+NORMAL` disable 回 Settling，首拍发布正常值并 `fault cleared`。
- 运行期写失败降级：发布 `CFG_APPLIED_SIG{applied=0}` 清 `applied_mask` 位，上位机同值重写
  命中“无变化且 applied_mask 位为 0”分支重新发布 `CONFIG_SET_SIG` 即重试；无 Recovering 态、
  重试定时器或半写回滚。
- 模型检查：初始转换目标 Unconfigured 无守卫；Checking/Broken/Settling entry 不读触发事件
  参数（延迟经 `settle_ms`）；Detecting 显式 `Q_INIT_SIG`→Checking；entry 不返回 `Q_TRAN`；
  副作用在状态处理函数 switch 分支内。

## 5. `do_sample()` 与软件滤波

```text
wire != NORMAL                         → 映射 2/3/4/5（违约 7），发布状态（值/前端 NaN），返回
read_sample(&raw) 失败                  → 发布状态 7（NaN），返回
TC 且 !cjc_valid                        → 发布状态 6（NaN），返回
code = channel_filter_push(&filt, raw) 滤波码值（换算之前）
ctx.gain/offset = cal.k/b[type]        工厂 k/b；ctx 另填 cold_junction/linear_min/max
value = analog_input_convert(input, code, &ctx)   raw→M→M'=M*k+b→工程量
frontend = analog_input_convert_frontend(type, code) 未校准 M
result = value * cfg.gain + cfg.offset  非有限 → 发布状态 8（NaN），返回
发布 MEASURE_SIG(ch, result, frontend, 0)
```

`analog_input_convert()` 是 raw→工程量唯一入口，`context.gain/offset` 承载工厂 k/b（恒等
1/0）；用户 `cfg.gain/cfg.offset` 由 AO 返回后施加，非有限发布状态 8；M 由纯
`analog_input_convert_frontend()` 单独计算，失败同样状态 8。`publish()` 是 `MEASURE_SIG`
唯一出口：非 OK 时把 `value`/`frontend` 置规范静默 NaN；故障分支不参与滤波/换算输出。

软件滤波（`channel_filter.*`，码值域）：

- **位置**：`do_sample()` 内对 ADC 码值滤波再换算，AO 最后施加用户 gain/offset；输入寄存器
  +0..+1 = 滤波后工程值，27..42 为未校准 M；不滤冷端、不增加原始码值寄存器。
- **算法**：奇数窗口中值 + 一阶 EMA 级联（int32 进、int32 出，在 `convert()` 前）；中值级
  对单调转换可交换（仿射映射下逐位等价于滤工程值）；输出向最近整数取整（±0.5 LSB）。
- **参数编译期固定、全通道同参**（单一出处 `channel_filter.h`）：τ = 0.2 s
  （`CHANNEL_FILTER_TAU_SEC`）、`CHANNEL_FILTER_WINDOW` 默认 3（必须正奇数否则 `#error`）、
  `CHANNEL_FILTER_ENABLE` 默认 1；不进 KV、不动 `ch_config_t`/寄存器布局。α = 1/(1+τ·R)
  按生效速率现算（`rate_millihz()` 查表，无 libm）；阶跃 95% 落定 ≈3τ = 0.6 s（τR≫1 档位；
  低速档离散修正显著，落定约 4 个样本）。
- **准入与失败**：通过 wire/read/CJC 前置检查的样点才进窗；故障早退在推入前返回，不进窗；
  `convert` 失败的激励样点已进窗，状态 8 描述滤波后码值入参：持续越界（≥2 拍）拉偏 EMA，
  恢复首拍可能过冲，单拍毛刺被中值掩掉（默认窗口最多延迟 2 拍揭示单拍越界）。发布口按状态
  置 NaN 不改变滤波状态；Settling 首拍走完整路径，首次推入预填窗口与 EMA，首值立即可用。
- **状态与复位**：`channel_filter_t`（窗口×int32 + 计数 + EMA + α，默认 24 B/实例）内嵌
  `channel_ao_t`；APPLY 成功按新速率 `channel_filter_init()` 复位并重算 α（换类型/速率必
  复位）。`CHANNEL_FILTER_ENABLE=0` 时 `push()` 直通、`init()/reset()` 为 no-op（保留签名，
  ROM 逃生口；`test_channel_filter_disabled` 固定该契约）。
- 已接受项：低速档 EMA 平滑弱；100 Hz 下 50 Hz 混叠不归本滤波；TC/PT100 EMA 曲率误差可
  忽略；冷端不滤；检测切换不复位滤波（Detecting/Settling 空窗不采样，恢复首拍带空窗滞后）；
  输出 ±0.5 LSB 量化；无板上 raw 对比手段。

## 6. 定时设计与改配隔离

- 采样周期 = `ceil(1e6/R)` tick（R 为 mHz，现算），`te_sample` 在 Measuring entry arm 一次，
  实际速率恒 ≤ 标称；`configure/enable/disable` 返回的稳定延迟直接 arm，0 延迟至少 arm 1 拍。
- 检测相统一固定 100 Hz（100000 mHz，DR 码 `0x0C`）：PT100 P/N 两相各按
  `SETTLE_CONVERSIONS=2` 拍建立、settle=20 ms、窗口约 40 ms；TC 固定等待 150 ms
  （`ANALOG_INPUT_BOARD_TC_BREAK_SETTLE_MS`，GAIN_16 下约 73 ms 即饱和，150 ms 为实测收紧
  保守值）。`disable` 后恢复测量按原速率等 2 个转换周期（默认 10 Hz 为 200 ms）；从进入
  检测（或重检恢复）到首个测量值：PT100 = 40 ms + 通道 settle、TC = 150 ms + 通道 settle
  （100 Hz 时 60/170 ms，10 Hz 时 240/350 ms）。板上配置锚与确认见 `README.md`。

**定时器竞态的结构规避（零守卫）**：竞态是改配事件与 `te_settle` 到期同队竞速时，迟到到期
落进重入后的状态会被误当“就绪”（提前 `check_wire_break` 假断线、提前 `do_sample` 违背先检
后测）；QP 不自动丢弃迟到时间事件。机制为**改配经 Unconfigured 隔离 + `APPLY_SIG` 跨派发
延迟重入**，依赖结构事实：

1. Unconfigured 不 arm 任何定时器，唯一出边（转换）是 `APPLY_SIG`；
2. arm 只发生在 Checking entry、Checking 处理 `PENDING` 续 arm `te_settle`、Broken entry、
   Settling entry、Measuring entry；
3. 各状态 exit（及 Unconfigured entry）无条件撤防自己的定时器（忽略返回值）；
4. 改配先撤防三个定时器，再缓存 pending + post `APPLY_SIG` + 转 Unconfigured。撤防前已到
   事件先入队，撤防后停摆；FIFO 全序保证迟到事件先于 `APPLY_SIG` 派发并落 Unconfigured
   被忽略，`APPLY_SIG` 派发时已无旧定时器事件。

Checking 的 PENDING 续 arm、Broken entry arm 与 Broken→Checking 重检均在改配撤防之外，
FIFO 全序保证迟到事件不进入新状态。零守卫、零旗标、零计数，无挂死失败模式；不用
`QTimeEvt_wasDisarmed` 守卫。

## 7. 容量与故障路径

| 项目 | 数值 |
| --- | --- |
| 队列 | 13（启动 8×CONFIG_SET + 1×CJC + ≤3 tick + 1×APPLY = 13，无显式余量，安全来自总体设计 §7 抽干性质；×8 = 104 槽） |
| 静态事件 | `APPLY_SIG` 与 `DETECT_ABORT_SIG` 各 1 个，8 通道共用（ROM） |
| QTimeEvt | 3/通道（24 个） |
| RTC | SPI ≈0.3 ms + 浮点换算 ≈0.5 ms（-O1 估算，实测收口）≤ 1 ms |

`DETECT_ABORT_SIG` 在 start_detection 失败时投递到自身队列，按 FIFO 后续派发（同一 AO 后续
RTC，不扩大 13 槽上界）。

| 故障 | 分类 | 处理 |
| --- | --- | --- |
| 断线 | 合法异常 | TC→2、PT100→3/4/5；OK+NORMAL 才 disable；OK+故障发布 NaN+码并转 Broken 锁存（不 disable、不采样），每 1 s 重检并每轮发布一条；恢复后 disable→Settling |
| 检测启动 enable 失败 | 合法异常 | `start_detection()`：状态 7 + applied=0 + 自投 abort；Detecting 响应转 Unconfigured 等上位机重写（板级 `mark_unconfigured()` + phase=IDLE） |
| 检查错误（非 OK/非 PENDING，含读失败与写 N 相失败） | 合法异常 | 发布状态 7 并复位 `wire=NORMAL`；随后 disable：成功→Settling（仍失败再报 7，成功则状态 0 + `fault cleared`）；失败→applied=0 直接转 Unconfigured（不重复 7、不投 abort） |
| 检查 OK+NORMAL 后 disable 失败 | 合法异常 | 补发状态 7 + applied=0，直接转 Unconfigured（不投 abort） |
| SIG24131 IO 错误 | 合法异常 | 状态 7，下拍重试；连续失败不升级 |
| 冷端失效 | 合法异常 | TC 状态 6（值/前端 NaN），CJC 恢复后自动续测 |
| `convert` 超量程/非有限 | 合法异常 | 状态 8（工程值与 M 均 NaN），下一拍继续；PT100 校正后非正电阻/超范围、线性跨度或用户 gain/offset 溢出均走此路径 |
| configure 失败 | 合法异常 | 状态 7 + 降级 Unconfigured 等待重配（不发布 CFG_APPLIED，applied 保持 0） |
| 队列/池耗尽 | Bug/容量缺陷 | 满队由 `QActive_post_` 自检（<130>）断言暴露，不静默丢 |

所有非 0 状态经 `publish()` 发布的测量值均为规范 NaN（`0x7FC00000`）。

## 8. 日志点

生产固件只输出 L1 结果层关键事件（tag `channel_ao`），严禁采样值、滤波中间量或统计窗等
观测日志。5 个日志调用点（配置侧 2 个、故障迁移 3 个）：

| 事件 | 级别 | 格式串 | 触发与防刷屏 |
| --- | --- | --- | --- |
| 配置应用失败 | error | `ch%u: config apply failed type=%u tc=%u rate=%u (status=%d)` | `apply_pending()` 中 `analog_input_configure()` 非 OK；保持 Unconfigured 等下次写配置，无自动重试 |
| 配置生效 | info | `ch%u: config applied type=%u->%u tc=%u->%u rate=%u->%u linear_min=%.5f->%.5f linear_max=%.5f->%.5f` | 每次 `configure()` 成功并更新 cfg 后必打一条（含同值重写与重试重发）；字段为应用前快照到生效配置的 old->new，线性上下限五位小数；offset/gain 不入日志 |
| 故障进入 | warn | `ch%u: fault entered: %s` | `fault_status` 边沿：上次 0、新状态非 0 |
| 故障清除 | info | `ch%u: fault cleared: %s` | 上次非 0、新状态回 0 |
| 故障切换 | warn | `ch%u: fault changed: %s -> %s` | 上次与新状态均非 0 且不同 |

`log_status_transition()` 仅在状态码变化时输出并更新 `fault_status`；每次发布 `MEASURE_SIG`
（采样拍或断线检查完成）都经过它，持续故障（含 1 s 重检每轮同码）或持续正常在边沿后零
输出。状态名由 `status_label()` 映射：`ok/unconfigured/tc_break/rtd_lead_p_break/
rtd_lead_n_break/rtd_return_break/no_cjc/hw_error/out_of_range`；`fault_status` 构造时为
`CH_STATUS_OK`。

## 9. 验证要点

- 无状态轨迹接口（不使用 QS/QSpy 或测试钩子）；状态机行为由代码评审、L1 日志
  （`config applied/failed`、`fault entered/cleared/changed`）与寄存器结果验证。
- 宿主纯逻辑测试：`test_analog_input_convert` 覆盖未校准 M、线性映射、PT100/CVD、CJC、
  `corrected` 分派、工厂 k/b 先施加顺序、非有限/超范围与 NULL 契约；`test_channel_cal`
  覆盖四槽限幅与 32 B 布局；`test_channel_filter`（及 disabled 变体）覆盖毛刺抹除、阶跃落定
  样本数对照 τ=0.2 s、α 边界（2.5/100 Hz）、历史极值界、±0.5 LSB 量化界、复位重填、仿射
  交换性。
- 板上验证：`board_test` 的 `analog_input_function_test` 可核对原始码、`wire=` 与模式可逆；
  完整固件需注入真实断线（TC 2 / PT100 3、4、5）与冷端失效（6），用 `mbpoll` FC04 同时核对
  状态码、测量值规范 NaN 与前端 M，检查恢复/重检与 L1 日志；8×100 Hz 压测检查 `qmin` 低水位
  日志（≥5）仍需上板收口。
