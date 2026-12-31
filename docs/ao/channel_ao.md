# AoChannel — 通道采集活动对象（×8 实例）

单类 8 实例（ch1..ch8），每实例独占一路 SIG24131（SPI1 共享、独立片选）与该路前端
开关；一个 AO 一个文件（`app/channel_ao.h/.c`）。总体设计见
`docs/qp-application-design.md`。

## 1. 基线与范围

| 项目 | 内容 |
| --- | --- |
| 需求 | 按配置（TC/PT100/4-20 mA/0-10 V）周期采样，经工厂 k/b 与用户 gain/offset 输出工程量，并上报未校准前端量 M；TC/PT100 断线检测与测量互斥、正常测量期 3 s 检查，确认断线后锁存检测态并 1 s 重检；**先检后测**（上电/改配后先断线检查再出首值）；上报通道状态 |
| 状态机 | QHsm 手写（`Q_TRAN`/`Q_SUPER`），一状态一处理函数 |
| 独占资源 | `analog_input_t`（构造注入：`channel_ao_ctor(me, ch, input)`，组合根经 `analog_input_board_get(ch)` 接线——板级 API 与 AO/事件层均 0 基）：SIG24131 配置/读数、CV/COM 前端开关、IDAC |
| 依赖接口 | `analog_input.h` 六操作：`configure / read_sample / convert / enable_break_detection / disable_break_detection / check_wire_break`（全部非阻塞，延迟经出参返回；断线检查为三步契约 `enable`(返延迟)→`[等→check]` 循环直到 `OK`（中间步 `PENDING`+`wait_ms`）→`disable`(返延迟)） |
| 扩展变量 | `cfg`（生效配置）、`cal`（本通道 32 B 工厂系数副本）、`pending`（待应用）、`cjc_temp`/`cjc_valid` 缓存、`wire`（断线结果）、`settle_ms`、`filt`（码值滤波状态，`channel_filter_t`） |

## 2. 职责与不变量

1. **模式互斥不变量**：硬件任一时刻只处于"测量模式"或"断线检测模式"；`read_sample/convert`
   仅测量模式合法，`check_wire_break` 仅检测模式合法（接口契约）。
2. **配置所有权**：`cfg` 是生效配置的唯一副本，变更只能经 `CONFIG_SET_SIG` 进入，
   经 `pending` + `APPLY_SIG` 隔离重入（§6）。
3. **校准语义**：滤波后码值经板级 `analog_input_convert()`（`ops->convert`）先换算为未校准
   前端物理量 M，再按 `M' = M*k + b` 做工厂校正，然后进行传感器/量程换算；AO 最后施加用户
   “换算工程值 × gain + offset”。这里的 `context.gain/offset` 承载工厂 k/b。TC 的 M 是不含
   冷端补偿的 mV，工厂校正后的 mV 才加 CJC 查表；PT100 用校正后 ohm 做 CVD 与范围检查；
   线性型用校正后 mA/V 做 `linear_min/max` 映射并保留外推。
4. **测量值有效性**：`MEASURE_SIG.value` 与 `frontend` 的有效性均由 `status` 决定：`status == 0` 时
   分别为滤波后校准工程值与未校准 M；`status != 0`（状态 1..8）时唯一发布出口 `publish()` 统一置为
   规范静默 NaN（float32 位型 `0x7FC00000`）。TC 通道在冷端无效期间不输出换算值
   （状态 6、值 NaN）；健康检测轮不发布新结果、状态维持上一结果（**无"检测中"
   过渡码**）。检查完成时：确认断线立即发布 NaN+故障码并转 `Broken` 锁存（每 1 s
   重检，每轮检查完成发布一条）；完好则 `disable` 回测量、状态 0 随首个测量值上报；
   锁存期间不采样、不滤波、不转换，Modbus 镜像保持上次 NaN+故障码；恢复健康后
   disable 回测量，首拍成功采样经 `publish()` 记录 `fault cleared` 并恢复正常工程值。
5. 所有等待（稳定拍、窗口、采样周期）都是状态 + 时间事件，无忙等无阻塞。
6. **改配隔离不变量**：改配不同 dispatch 重入——`CONFIG_SET_SIG` 只缓存 `pending`
   并投递 `APPLY_SIG`、转 Unconfigured，真正 `configure()` 在下一 dispatch 才执行；
   定时器迟到事件经 FIFO 必落 Unconfigured 被默认忽略（零守卫定理与纪律见 §6）。

## 3. 事件契约与通道状态码

| 信号 | 参数 | 来源 → 本 AO | 存储 | 处理与过期 |
| --- | --- | --- | --- | --- |
| `CONFIG_SET_SIG` | `{ch, cfg, cal}`（`ch` 0 基，与镜像/KV 同基；构造入参 `ch` 亦 0 基） | 发布（AoModbus：启动加载 / 原配置写帧提交成功） | 池B 动态 | `ch != me` 显式忽略；命中→复制 `pending=cfg` 与本地 `cal`、post `APPLY_SIG` + 转 Unconfigured（§6） |
| `APPLY_SIG` | 无 | `applyEvt` 静态自投 | 静态 | 仅 Unconfigured 响应：`configure(pending)`→重入先检后测；该态唯一出边 |
| `CJC_SIG` | `{temp_c, valid}` | 发布（ColdJunction 1 Hz） | 池A 动态 | 复制进 `cjc_temp`/`cjc_valid` 缓存，不保存事件指针 |
| `SAMPLE_SIG` | 无 | `te_sample` 自投 | 静态 | 仅 Measuring 响应；采样一步 |
| `SETTLE_SIG` | 无 | `te_settle` 自投 | 静态 | Checking=检查步就绪（`PENDING` 循环续 arm）；Settling=转换就绪；迟到事件结构上不可达（§6） |
| `BREAK_WINDOW_SIG` | 无 | `te_break` 自投 | 静态 | Measuring=3 s 正常窗口→Detecting（经 INIT 进 Checking 首检）；Broken=1 s 重检→Checking（由 Checking entry 再次 enable）；他态默认忽略 |
| `DETECT_ABORT_SIG` | 无 | 仅 `start_detection()` 失败（Checking entry 的 enable 失败，含 Broken→Checking 重检 enable 失败）时自投：`publish(7)` + `publish_applied(0)` + post `DETECT_ABORT_SIG` | 静态 | 仅 Detecting 超状态响应→Unconfigured（撤定时器，等上位机重写）；检查错误/disable 失败不投递此事件 |
| 输出 `MEASURE_SIG` | `{ch, value, frontend, status}`（`ch` 0 基） | 本 AO 发布 | 池A 动态 | 每次采样一条（含故障早退分支；`status` 非 0 时 `value` 与 `frontend` 均为规范 NaN）；断线检查 OK 且故障时发布一条（首次揭示与锁存期每 1 s 重检完成各一条）；恢复状态 0 随首个测量值 |
| 输出 `CFG_APPLIED_SIG` | `{ch, applied}` | 本 AO 发布 | 池A 动态 | apply 成功发布 `applied=1`；运行期写失败降级 Unconfigured 发布 `applied=0` 清 AoModbus 记账；configure 失败不发布（applied 维持 0，状态 7 + 同值重写重试） |

通道状态码（`status`，u16，与寄存器映射一致，wire 编码固定）：

| 码 | 含义 | 触发 |
| --- | --- | --- |
| 0 | 正常 | 有效测量 |
| 1 | 未配置（无生效配置） | AoModbus 镜像初值表达（含 flash 加载失败），测量值初值为规范 NaN，等待上位机下发；重配隔离途经不发布（状态维持，无闪烁） |
| 2 | 热电偶断线 | TC 通道断线检查发现回路开路（线位不可分辨） |
| 3 | PT100 激励线 P（AIN_P）断 | PT100 通道 `ANALOG_INPUT_WIRE_BROKEN_LEAD_P`（泛型 `BROKEN_LEAD` 兜底同码） |
| 4 | PT100 激励线 N（AIN_N）断 | PT100 通道 `ANALOG_INPUT_WIRE_BROKEN_LEAD_N` |
| 5 | PT100 回流线断 | PT100 通道 `ANALOG_INPUT_WIRE_BROKEN_RETURN` |
| 6 | 冷端无效（TC） | `!cjc_valid` 时的采样拍 |
| 7 | 硬件/IO 错误 | `configure/read_sample` 返回 ERR_IO/ERR_STATE；断线检测运行期写失败（enable/check 写 N 相/disable）降级；断线检查读失败；PT100 泛型 `BROKEN` |
| 8 | 转换超量程 | `analog_input_convert()` 返回 ERR_CONVERSION，或 AO 施加用户 gain/offset 后结果非有限/溢出 |

测量值契约：`status == 0` 时 `value` 为滤波后工厂/用户校准工程值，`frontend` 为
滤波后、工厂校正前的 M；`status != 0`（码 1..8）时唯一发布出口 `publish()` 把两者统一置为
规范静默 NaN（float32 位型 `0x7FC00000`，`float_quiet_nan()`；高字 `0x7FC0`、低字 `0x0000`）；
故障恢复后下一拍成功采样恢复正常值。

断线码按**通道类型**解释：TC 通道任一断线结果一律报 2（回路开路，两根线位不可
分辨）；PT100 按线位报 3/4/5；PT100 收到不可分辨的 `ANALOG_INPUT_WIRE_BROKEN`
（本板前端不产生）视为前端契约违约，报 7。PT100 内部四态（P/N 单端饱和指纹）
直接映射到对外状态码：都不饱和→NORMAL；仅 P 饱和→`BROKEN_LEAD_P`（3）；
仅 N 饱和→`BROKEN_LEAD_N`（4）；两脚都饱和→`BROKEN_RETURN`（5，含
P+N/P+REF/N+REF/三线全断等多线断归并）。
断线在检查完成时揭示并锁存至 Broken（1 s 重检，期间不采样）；恢复健康后 disable 回测量。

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

| 状态 | 定性含义/合法事件 | entry / initial | 超状态不变量/退出 |
| --- | --- | --- | --- |
| `Unconfigured` | 无生效配置/改配隔离中，不碰硬件测量路径；唯一出边 `APPLY_SIG` | entry：disarm 全部定时器（无条件）；**不发布状态**（镜像维持，无 1 码闪烁） | Working 不变量：`cfg` 已被 `analog_input_configure()` 接受 |
| `Working` | 配置生效；`CJC_SIG`/`CONFIG_SET_SIG` 公共处理 | initial：可检测型→Detecting，线性型→Settling | — |
| `Detecting` | 断线检测超状态（硬件检测模式）；不采样/不滤波/不转换 | **无 entry**；`Q_INIT_SIG`→`Checking` | `Q_EXIT_SIG`：撤防 `te_settle` 与 `te_break`；`DETECT_ABORT_SIG`→Unconfigured；default→Working |
| `Checking` | 一轮断线检查（PT100 两相推进中）；健康轮不发布、状态维持 | entry：`start_detection()` 调 `enable_break_detection(&d)`，非 OK→状态 7 + `CFG_APPLIED_SIG{applied=0}` + 自投 `DETECT_ABORT_SIG`；OK→arm `te_settle(d)`（不发布断线结果） | SETTLE_SIG 处理检查步（见下）；default→Detecting |
| `Broken` | 断线锁存子状态；不 disable、不采样，1 s 重检 | entry：arm `te_break` 单次 `CHANNEL_AO_BREAK_RETRY_MS`（1000 ms，period 0） | exit：撤防 `te_break`；`BREAK_WINDOW_SIG`→`Checking`（由 Checking entry 重新 enable）；default→Detecting |
| `Settling` | 硬件在测量模式，等首个有效转换 | entry：arm `te_settle(settle_ms)` | exit：撤防 `te_settle`；`SETTLE_SIG`：`do_sample()`→Measuring |
| `Measuring` | 周期采样循环 | entry：arm `te_sample(ticks)`；可检测型 arm `te_break(3000)` | exit：撤防 `te_sample`、`te_break`；`SAMPLE_SIG`：`do_sample()`；`BREAK_WINDOW_SIG`→Detecting（经 INIT 进 Checking） |

事件—配置—行为要点：

- `CONFIG_SET_SIG`（`ch==me`，Unconfigured 与 Working 都适用）：复制 `pending=cfg` 与 `cal`，
  工厂系数只在收到本事件时替换，校准寄存器写本身不触发；Working 及其子状态按**改配隔离**（§6）——先撤防三个
  定时器，再 post `APPLY_SIG` + 转 Unconfigured；Checking/Broken 经
  Working 超状态同一路径退出（Detecting exit 再次撤防 `te_settle`/`te_break`）。
  `ch != me` 的 guard 失败返回 `Q_UNHANDLED`（超状态链最终忽略，行为等价）。
- `APPLY_SIG`（仅 Unconfigured）：`configure(pending)` 成功 → `cfg=pending`、
  `settle_ms=d`、复位 `wire=NORMAL` 与 `fault_status=OK`、复位滤波并发布
  `CFG_APPLIED_SIG {ch, applied=1}` → 可检测型进 Detecting（Q_INIT→Checking）、线性型进
  Settling（**先检后测**重入，此刻 FIFO 已无迟到事件）。成功路径必复位
  `wire`/`fault_status`（防断线锁存态改配后旧 `wire` 残留；日志边沿同步归零）；失败 →
  发布状态 7 留 Unconfigured，等下一次写配置（失败路径不复位，不发布
  `CFG_APPLIED_SIG`，`config.applied_mask` 对应位保持 0，同值重写即重试）；Unconfigured
  等待期间不采样。
- `Detecting` 超状态：无 entry；`Q_INIT_SIG`→`Q_TRAN(Checking)`；`Q_EXIT_SIG` 撤防
  `te_settle` 与 `te_break`；`DETECT_ABORT_SIG`→Unconfigured（撤销全部定时器，等上位机
  重写；不自动重试）；default→Working。
- `Checking` entry：`start_detection()` 调 `enable_break_detection(&d)`：非 OK → 发布
  状态 7 + 发布 `CFG_APPLIED_SIG {ch, applied=0}` + 自投 `DETECT_ABORT_SIG`（后续 FIFO
  派发处理，见 §7）；OK → arm `te_settle(d)`。
- `Checking` `SETTLE_SIG`：调用 `check_wire_break(&ws, &wait)`：
  - 返回 `ANALOG_INPUT_PENDING`：arm `te_settle(wait)`，留在 Checking 等下一步
    （PT100 P 相→N 相两相推进；TC 一次即 OK）。
  - 返回 `ANALOG_INPUT_OK` 且 `ws` 为 NORMAL：不发布（状态 0 随首条测量值）；调用
    `disable_break_detection(&d)`：OK → `settle_ms=d` 转 Settling；非 OK → 补发状态 7 +
    发布 `CFG_APPLIED_SIG {ch, applied=0}` 后直接 `Q_TRAN(Unconfigured)`（不投递
    `DETECT_ABORT_SIG`）。
  - 返回 `ANALOG_INPUT_OK` 且 `ws != NORMAL`：更新 `wire`、映射 `code`，发布
    NaN+故障码（TC 2 / PT100 3、4、5）；**不调用 `disable_break_detection`、不转
    Settling、不 arm `te_sample`**，`Q_TRAN(Broken)` 锁存。每轮检查完成发布一次
    `MEASURE_SIG`（同状态不重复日志；PT100 故障类型变化走 `fault changed`）。
  - 返回非 OK（ERR_*，检查错误不是断线结论；含 check 读失败与 check 写 N 相失败）：
    **先把 `wire` 复位为 `ANALOG_INPUT_WIRE_NORMAL`**（不能沿用旧断线锁存），再发布
    状态 7；随后调用 `disable_break_detection(&d)`：OK → `settle_ms=d` 转 Settling
    （随后 `do_sample()` 走正常采样：仍读失败自然再报 7，成功则发布真实值/状态 0
    并从 7 `fault cleared`）；非 OK（如 check 写 N 相失败后板级已
    `mark_unconfigured()`，disable 返回 ERR_STATE）→ 发布 `CFG_APPLIED_SIG
    {ch, applied=0}` 后直接 `Q_TRAN(Unconfigured)`（不再重复状态 7，**不投递
    `DETECT_ABORT_SIG`**）。
- `Broken` entry：arm `te_break` 单次 1000 ms（`CHANNEL_AO_BREAK_RETRY_MS`，period 0）；
  exit 撤防 `te_break`。`Broken` `BREAK_WINDOW_SIG`：`Q_TRAN(Checking)`，由 Checking
  entry 再次 `enable_break_detection` 开始新一轮（PT100 重置回 P 相并返每相延迟，TC
  重写检测配置返 150 ms）；enable 失败经 `start_detection()` fail-stop（`publish(7)` +
  `publish_applied(0)` + 自投 `DETECT_ABORT_SIG`）。锁存期间不 arm `te_sample`、不采样/
  不滤波/不转换，Modbus 镜像保持上次 NaN+故障码。
- `Settling` `SETTLE_SIG`：`do_sample()` → Measuring。Measuring `SAMPLE_SIG`：
  `do_sample()`；`BREAK_WINDOW_SIG`（3 s 周期）→ Detecting（经 INIT 进 Checking 首检）。
  恢复健康后 Checking 中 `OK+NORMAL` 调用 disable 回 Settling，首拍 `do_sample()`
  发布正常值并触发 `fault cleared`。
- 运行期写失败降级 Unconfigured 时（上述 enable/disable 写失败路径，含 check 写
  N 相失败后 disable 返回 ERR_STATE）发布 `CFG_APPLIED_SIG {applied=0}`：AoModbus
  清 `config.applied_mask` 对应位，上位机同值重写命中"无变化且 applied_mask 对应位为 0"分支重新发布
  `CONFIG_SET_SIG` 即重试；不新增 Recovering 态、重试定时器或半写回滚。
- 迟到定时器事件（撤防失败漏达）落 Unconfigured 或不处理它们的叶子，QHsm 默认
  忽略——防御性无害（§6 保证其结构上不可达）。

模型检查：初始转换目标 Unconfigured 无守卫；Checking/Broken/Settling entry 不读触发
事件参数（延迟经扩展变量 `settle_ms` 传递）；Detecting 为复合状态，`Q_INIT_SIG` 明确
返回 `Q_TRAN(Checking)`；所有 entry 不返回 `Q_TRAN`；所有副作用在状态处理函数 switch
分支内。

## 5. `do_sample()` 动作

```text
wire != OK                            → 发布状态 2/3/4/5（发布口置 NaN），返回
read_sample(&code)                    失败 → 发布状态 7（发布口置 NaN），返回
TC 且 !cjc_valid                      → 发布状态 6（发布口置 NaN），返回
code = channel_filter_push(&filt, code)   滤波码值（换算之前）
ctx.gain/offset = cal.k/b[type]           工厂 k/b
value = analog_input_convert(input, code, &ctx)  raw→M→M'=M*k+b→工程量
frontend = analog_input_convert_frontend(type, code) 未校准 M
result = value * cfg.gain + cfg.offset    非有限 → 发布状态 8（两者 NaN），返回
发布 MEASURE_SIG(ch, result, frontend, 0)
```

`analog_input_convert()` 是 raw code → 工程量的唯一入口，经板级 `ops->convert` 在内部完成
M、工厂 k/b 与传感器/量程换算；`context.gain/offset` 在此承载工厂 k/b，恒等值为 1/0。
用户 `cfg.gain/cfg.offset` 由 AO 在接口返回后施加，结果非有限时发布状态 8。
M 由纯 `analog_input_convert_frontend()` 单独计算，失败同样发布状态 8；任一步失败都不发布
Inf/NaN 成功结果。`publish()` 是所有 `MEASURE_SIG` 的唯一出口：
`status != CH_STATUS_OK` 时把 `value` 与 `frontend` 均置为规范静默 NaN（`float_quiet_nan()`）；
`status == 0` 时分别透传工程值与未校准 M。故障分支不参与滤波/换算输出。
`ctx` 组装填写 `cold_junction=cjc_temp`、`linear_min/linear_max=cfg.*`、
`gain/offset=cal.k/b[type]`；用户 `cfg.gain/cfg.offset` 不写入 ctx。

### 软件滤波（码值域，`channel_filter.*`）

- **位置与形态**：`do_sample()` 内对 ADC 码值滤波，再由 `analog_input_convert()` 完成
  未校准 M、工厂 k/b 与传感器/量程换算，AO 随后施加用户 gain/offset；原有输入寄存器
  +0..+1 = 滤波后工程值，维护用 27..28 起为未校准 M。不滤冷端温度、不加原始 ADC 码值寄存器。
- **算法**：奇数窗口中值 + 一阶 EMA 级联（int32 进、int32 出，在 `convert()` 之前）。
  中值级对单调转换可交换（仿射映射下逐位等价于滤工程值）；输出向最近整数取整
  （±0.5 LSB 量化）。
- **参数编译期固定、全通道同参**（`channel_filter.h` 单一出处：τ = 0.2 s、
  中值窗口 `CHANNEL_FILTER_WINDOW`（默认 3、必须为正奇数，否则 `#error`）、
  `CHANNEL_FILTER_ENABLE` 默认 1）：不进 KV、不动 `ch_config_t`/寄存器布局，避开
  已部署设备的 load_cfg 迁移陷阱。α = 1/(1+τ·R) 按生效速率现算（速率档经
  `rate_millihz()` 查表取得；α 本身现算、无查表、无 libm）。阶跃 95 % 落定
  ≈ 3τ = 0.6 s（τR ≫ 1 的档位；低速档离散修正显著，落定约 4 个样本，已知
  接受项）。
- **准入规则**：通过 wire/read/CJC 三道前置检查的样点才进窗（CJC 无效拍不进窗；
  故障拍发布 NaN，不参与滤波）；`convert` 失败的真实激励样点已进窗——状态 8（超
  量程）由此描述的是滤波后码值（convert 的入参）而非原始样点，恢复行为分两种情
  形：持续越界（≥2 拍进窗）把 EMA 拉向被拒码值，恢复首拍可能过冲；单/双拍毛刺
  被中值掩掉，状态 8 默认窗口下最多延迟 2 拍才揭示（单拍越界根本不揭示）。故障早退分支
  在推入之前返回，因此不会进窗；发布口按状态置 NaN 不改变滤波状态。Settling
  首拍走完整滤波路径，首次推入预填窗口与 EMA，首值立即有效、无暖机跳变。
- **状态与复位**：`channel_filter_t`（中值窗口 `CHANNEL_FILTER_WINDOW`×int32 + 计数
  + EMA 状态 + α，默认 24 B/实例）内嵌 `channel_ao_t`，每 AO 独占。改配（APPLY
  成功路径）复位窗口并按新速率重算 α——换类型/换速率必复位，防跨量程脏窗口残留。
- **总开关**：`CHANNEL_FILTER_ENABLE = 0` 时 `channel_filter_push()` 直通，
  `channel_filter_init()/channel_filter_reset()` 编译为 no-op（保留签名），
  开关同时是 ROM 逃生口，接口形状不变（宿主测试 `test_channel_filter_disabled`
  固定该契约）。

已知接受项（不在本轮处理）：低速档 EMA 平滑弱（主要防护是中值，默认窗口 3）；100 Hz 下
50 Hz 混叠不归本滤波；TC/PT100 的 EMA 曲率误差可忽略；冷端温度不滤（CJ 噪声不被
平滑）；断线检测模式切换不复位滤波——Detecting/Settling 空窗期间不采样，窗口/EMA
跨检测空窗保留旧值，恢复 Measuring 首拍按配置速率 α 计权旧状态（带空窗滞后）；
输出 ±0.5 LSB 量化，满量程（2^23）处 float 状态自身粒度约 1 LSB；无板上
raw 对比手段。

## 6. 定时设计与改配隔离

采样周期 = `ceil(1e6/R)` tick（R 单位 mHz，现算而非查表——见总体设计 §1 理由 6），
`te_sample` 为周期定时器（Measuring entry arm 一次），速率恒 ≤ 标称。稳定延迟
（`configure/enable/disable` 返回，整毫秒）直接 arm，0 至少 arm 1 拍。

断线检测相数据率统一固定 100 Hz（100000 mHz，DR 码 0x0C），TC 与 PT100 检测相
都适用，不再随通道速率；恢复测量延迟仍按通道原速率。PT100 P/N 两相各按
`SETTLE_CONVERSIONS=2` 拍建立，每相 settle=20 ms，PT100 检测相窗口恒约 40 ms
（P/N 两相各 20 ms，不再随通道速率）；TC 检测相固定等待 150 ms
（`ANALOG_INPUT_BOARD_TC_BREAK_SETTLE_MS`，GAIN_16 下约 73 ms 即饱和，150 ms
为实测收紧后的保守值；100 Hz 数据率可保留）。确认断线后锁存在 Broken（Detecting
超状态子状态），以 `te_break` 单次 1000 ms（`CHANNEL_AO_BREAK_RETRY_MS`）到期后
`Q_TRAN(Checking)` 重检；Checking entry 再次 `enable_break_detection` 后按 PT100
40 ms（两相）/ TC 150 ms 的检查窗推进，期间不采样。`disable` 后恢复测量按通道原速率再等 2 个转换周期（默认 10 Hz 为 200 ms），
故从进入检测（或重检恢复）到首个测量值：PT100 = 40 ms + 通道 settle、
TC = 150 ms + 通道 settle（通道 100 Hz 时 60/170 ms，默认 10 Hz 时 240/350 ms）。
板上确认（2026-12-18）：TC 断线 GAIN_16 方案两发确认
（开路饱和 0x7FFFFF→BROKEN，短接 0x01E0EB→NORMAL，阈值 0x500000）；PT100 100 Hz
检测相与 BUF=1 配置（CONF0=0x04868B）经 burnout 测试确认（全开两相饱和 0x7FFFFF→
BROKEN_RETURN）。历史 vbias=0 饱和太慢、vbias=1＋单位增益稳态 1.685 V 但 τ≈0.75 s
太慢，加等待不可行。

### 定时器竞态的结构规避（零守卫）

竞态：改配事件与 `te_settle` 到期同队竞速时，迟到到期会落进重入后的状态被误当
"就绪"（提前 `check_wire_break` = 假断线报警，提前 `do_sample` = 违先检后测）。
QP 不自动丢弃迟到事件（`QTimeEvt_disarm` 契约明言由状态机处理）。

规避机制：**改配经 Unconfigured 隔离 + `APPLY_SIG` 跨派发延迟重入**。定理依赖三条
结构事实（评审可机械检查，违反即定理失效）：Unconfigured 不 arm 任何定时器、
唯一出边（转换）是 `APPLY_SIG`；定时器 arm 只发生在：
  - `Checking` entry（`start_detection()` arm `te_settle`）；
  - `Checking` 处理 `SETTLE_SIG` 且 `PENDING` 时续 arm `te_settle`；
  - `Broken` entry（arm `te_break` 单次 1000 ms）；
  - `Settling` entry（arm `te_settle`）；
  - `Measuring` entry（arm `te_sample`、可检测型 arm `te_break` 3000 ms 周期）。
exit 无条件撤防自己的定时器（返回值忽略——无锁存，误调无毒）：`Detecting` exit
撤防 `te_settle` 与 `te_break`，`Broken` exit 撤防 `te_break`，`Settling` exit 撤防
`te_settle`，`Measuring` exit 撤防 `te_sample` 与 `te_break`，`Unconfigured` entry
撤防全部三个。改配转换 **先撤防三个定时器**，再"缓存 `pending` + post `APPLY_SIG` +
转 Unconfigured"。顺序不可颠倒：撤防先于 post 保证任何迟到到期都入队在 `APPLY_SIG`
之前（撤防前已到期 = 先入队；撤防后定时器停摆 = 不可能再投）。由 FIFO 全序：迟到
事件必先于 `APPLY_SIG` 派发 ⇒ 落点恒为 Unconfigured ⇒ 被默认忽略；`APPLY_SIG`
派发时队列已无同类定时器事件，新 arm 代永不与旧事件混淆。
`Checking` 的 `PENDING` 续 arm、`Broken` entry arm 与 `Broken → Checking` 重检
（由 Checking entry 再 arm `te_settle`）均不破坏零守卫定理：这些 arm 只在
Checking/Broken 派发对应事件或 entry 时发生；Working 收到改配先撤防三个定时器、
再投 `APPLY_SIG` 并转 Unconfigured，FIFO 全序保证迟到的 `SETTLE_SIG`/
`BREAK_WINDOW_SIG` 只能落在 Unconfigured 被忽略，不会在 Detecting 子状态续 arm。
**零守卫、零旗标、零计数**，无挂死失败模式。

不采用 `QTimeEvt_wasDisarmed` 守卫（锁存有双改配覆盖、boot 毒化等缺陷，失败模式
是静默挂死）；纯信号拆分方案因迟到事件与真事件代际不可辨识而不可行。

## 7. 容量与故障路径

| 项目 | 数值 |
| --- | --- |
| 队列 | 13（启动 8×CONFIG_SET + 1×CJC + ≤3 tick + 1×APPLY = 13，无显式余量，安全来自总体设计 §7 的抽干性质——四项并不同时出现；×8 = 104 槽） |
| 静态事件 | `APPLY_SIG` 与 `DETECT_ABORT_SIG` 各 1 个，8 通道共用（ROM） |
| QTimeEvt | 3/通道（24 个） |
| RTC | SPI ≈0.3 ms + 浮点换算 ≈0.5 ms（-O1 估算，**实测收口**）≤ 1 ms |

`DETECT_ABORT_SIG` 在 Checking entry 或 Broken→Checking 重检 enable 失败时由该通道
产生，投递到自身队列，按 FIFO 后续派发（在同一 AO 的后续 RTC 处理，不扩大 13 槽
上界）。

| 故障 | 分类 | 处理 |
| --- | --- | --- |
| 断线 | 合法异常 | TC→2、PT100→3/4/5（该通道状态寄存器，四态直接对应）；Checking 检查 OK 且非 NORMAL 即发布 NaN+故障码并 `Q_TRAN(Broken)` 锁存（不 disable、不采样），Broken 每 1 s 重检（`BREAK_WINDOW_SIG`→Checking）并每轮发布一条；恢复后 Checking `OK+NORMAL` disable→Settling |
| 检测启动 enable 失败（Checking entry 或 Broken→Checking 重检） | 合法异常 | `start_detection()`：`publish(7)` + `publish_applied(0)` + 自投 `DETECT_ABORT_SIG`；由 Detecting 超状态响应 `DETECT_ABORT_SIG` 转 Unconfigured 等上位机重写（板级 `mark_unconfigured()` + phase=IDLE） |
| 检查错误（check 返回非 OK/非 PENDING：含 check 读失败与 check 写 N 相失败） | 合法异常 | 检查错误不是断线结论：先复位 `wire=NORMAL`，`publish(7)`；随后 `disable_break_detection`：成功→`settle_ms=d` 转 Settling（随后 `do_sample()` 正常采样；仍读失败再报 7，成功则状态 0 + `fault cleared`）；失败（如 check 写 N 相失败后板级 `mark_unconfigured()`，disable 返回 ERR_STATE）→`publish_applied(0)` + 直接 `Q_TRAN(Unconfigured)`，不重复发 7、**不投递 `DETECT_ABORT_SIG`** |
| 检查 OK+NORMAL 后 disable 失败 | 合法异常 | 补发 `publish(7)` + `publish_applied(0)` + 直接 `Q_TRAN(Unconfigured)`（不投递 `DETECT_ABORT_SIG`） |
| SIG24131 IO 错误 | 合法异常 | 状态 7，下拍重试；连续失败不升级 |
| 冷端失效 | 合法异常 | TC 状态 6（测量值 NaN），CJC 恢复后自动续测 |
| `convert` 超量程/非有限 | 合法异常 | 状态 8（工程值与前端 M 均 NaN），下一拍继续；PT100 校正后非正电阻、超范围，以及线性跨度或用户 gain/offset 溢出均走此路径 |
| configure 失败 | 合法异常 | 状态 7 + 降级 Unconfigured 等待重配（不发布 CFG_APPLIED，applied 保持 0） |
| 队列/池耗尽 | Bug/容量缺陷 | 满队由 `QActive_post_` 的自检（<130>）断言暴露，不静默丢 |

上表所有非 0 状态经 `publish()` 发布的测量值均为规范 NaN（float32 位型 `0x7FC00000`）。

## 8. 日志点

生产固件只输出 L1 结果层关键事件（tag `channel_ao`），严禁采样值、滤波中间量或统计
窗等观测类日志；状态机轨迹（L2）仅由 `app_test` 的三通钩子输出。源码现有 5 个日志
调用点（配置侧 2 个、故障迁移 3 个）：

| 事件 | 级别 | 格式串 | 触发与防刷屏语义 |
| --- | --- | --- | --- |
| 配置应用失败 | error | `ch%u: config apply failed type=%u tc=%u rate=%u (status=%d)` | `apply_pending()` 中 `analog_input_configure()` 返回非 OK；通道保持 Unconfigured 等待下一次写配置，无自动重试 |
| 配置生效 | info | `ch%u: config applied type=%u->%u tc=%u->%u rate=%u->%u linear_min=%.5f->%.5f linear_max=%.5f->%.5f` | 每次 `configure()` 成功并更新 cfg 后必打一条（含同值重写与重试重发）；5 个字段一律为应用前快照到生效配置的 old->new，线性上下限以浮点五位小数 old->new 输出，量程变化在行内看字段差异；offset/gain 不入日志 |
| 故障进入 | warn | `ch%u: fault entered: %s` | `fault_status` 边沿：上次记录为 0（`CH_STATUS_OK`）、新状态非 0 |
| 故障清除 | info | `ch%u: fault cleared: %s` | 上次记录非 0、新状态回到 0 |
| 故障切换 | warn | `ch%u: fault changed: %s -> %s` | 上次记录与新状态均非 0 且不同 |

防刷屏：`log_status_transition()` 仅在状态码变化时输出并更新 `fault_status`；每次
发布 `MEASURE_SIG`（采样拍或断线检查完成）都会经过它，因此持续性故障（含 1 s 重检
每轮发布的同故障码）或持续正常在边沿之后零输出（持续失败不重复打印）。状态名由
`status_label()` 映射
（`ok/unconfigured/tc_break/rtd_lead_p_break/rtd_lead_n_break/rtd_return_break/no_cjc/hw_error/out_of_range`）。

字段：`fault_status` 是最近一次已记录日志的通道状态码，构造时初始化为
`CH_STATUS_OK`，用作日志边沿检测。

## 9. 验证要点

`app_test` 的观察边界：

- `channel_ao_test`（逐通道构造/启动 + L2 虚表三通轨迹）可观察状态迁移与配置/故障状态
  命令：先检后测轨迹（`Detecting` 超状态经 INIT 进入叶子 `checking`）、Measuring
  3 s 正常窗口（`measuring -> checking`）、断线锁存子状态 `broken`（Checking 检查
  OK+故障 `checking -> broken`；`BREAK_WINDOW_SIG` 1 s 重检 `broken -> checking`）、
  Checking 检查错误路径（复位 `wire` 后 `checking -> settling`，不残留旧锁存）、改配
  竞态穷举（迟到事件全落 Unconfigured、连续改配合并为一次 configure）、改配成功
  复位 `wire`/`fault_status`、速率档位（手动注入）、状态命令中的
  `fault_status`/生效配置与叶子状态名（`checking`/`broken`）；`detecting` 是 Detecting
  超状态兼容名，稳定运行态显示叶子状态名。L2 轨迹只打印状态迁移与信号名，
  **不打印 `MEASURE_SIG.value`**，不能据此断言发布值、滤波中间量或故障 NaN。
- `modbus_ao_test` 只启动 AoModbus：`input <ch>` 可验证镜像构造初值（`status=1` +
  `0x7FC00000`）与手工注入 `MEASURE_SIG` 后的输入寄存器透传；`measure` 可注入 `frontend`，
  并刻意保留 value/M 的原始故障载荷注入能力，不自动归一非 0 状态载荷。生产 AoChannel 负责
  非 0 状态工程值与 M 的规范 NaN。`frontend <ch>` 可读取维护扩展块，本上下文不启动 AoChannel，
  不产生真实采样故障事件。
- 真实通道故障发布的测量值（状态非 0 ⇔ NaN `0x7FC00000`）与状态码，须在完整应用
  固件上注入真实断线/冷端/超量程故障后用 `mbpoll` FC04 同时读取测量值寄存器与状态
  寄存器验证。操作命令与样例见 `app_test/README.md`。

宿主纯逻辑测试 `tests/test_analog_input_convert.c` 覆盖未校准 M、线性映射、PT100/CVD、CJC、
`analog_input_convert_corrected()` 的类型分派、工厂 k/b 在前端域先施加的顺序、非有限/超范围
结果与 NULL 契约；`tests/test_channel_cal.c` 覆盖四槽限幅与 32 B `ch_cal_t` 布局。
`tests/test_channel_filter.c`（另有 `-DCHANNEL_FILTER_ENABLE=0` 直通
变体 `test_channel_filter_disabled`）覆盖：毛刺抹除、阶跃落定样本数对照 τ = 0.2 s
解析值（多速率档）、α 边界（2.5/100 Hz）、历史极值界、±0.5 LSB 量化界、复位重填、
仿射交换性（含滤波生效的敏感性断言，恒等实现可证伪）。

上板验证：断线注入（2 / 3、4、5）与冷端失效（6）时经 `mbpoll` FC04 同时核对状态码
及对应测量值规范 NaN、8×100 Hz 压测（队列 `getQueueMin` ≥ 5）仍需硬件收口。
