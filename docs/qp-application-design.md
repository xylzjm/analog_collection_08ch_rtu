# QP 应用层总体设计（8 通道模拟量采集 RTU）

本文是 `app/` 层设计总体卷：模块地图、事件契约、数据/配置模型、容量与启动。AO 细节见
`docs/ao/`，数据空间映射见 `docs/component/reg_map.md`：

| 文档 | 对象 |
| --- | --- |
| `docs/ao/channel_ao.md` | `AoChannel` 通道采集 AO（同类 ×8，`app/channel_ao.h/.c`） |
| `docs/ao/cold_junction_ao.md` | `AoColdJunction` 冷端温度 AO（TMP75，`app/cold_junction_ao.h/.c`） |
| `docs/ao/modbus_ao.md` | `AoModbus` Modbus 从站 AO（镜像+写事务+故障位域，持久化经 `param_store`，`app/modbus_ao.h/.c`） |
| `docs/component/reg_map.md` | `reg_map` 数据空间映射（读取编码、写定位与候选合并，无状态，`app/reg_map.h/.c`） |
| `docs/component/channel_rules.md` | `channel_rules` 配置与校准规则纯逻辑（配置校验+归一化、基址范围与工厂校准恒等/限幅，`app/channel_rules.h/.c`） |

支持模块（非 AO）：`channel_rules`（配置与校准规则纯逻辑，见上表与
`docs/component/channel_rules.md`）与 `param_store`（`app/param_store.h/.c`，无独立文档，
持有 FlashDB 参数库、KV schema/默认表与写后回读验证），被 AoModbus 的写事务与启动加载调用，见 §3 与
`modbus_ao.md` §6。

## 1. 基线与关键设计决策

| 项目 | 内容 |
| --- | --- |
| 需求 | 8 路独立模拟输入（TC/PT100/4-20 mA/0-10 V），冷端单片 TMP75；TC/PT100 断线检测与测量互斥、正常测量期 3 s 检查、确认断线后锁存检测态并 1 s 重检、先检后测；Modbus 按通道配置、设备地址与默认锁定的出厂两点校准（4 槽 k/b，复位生效）；通道故障经状态寄存器独立上报，冷端+设备故障合并为设备故障位域；配置/校准写经变化检查后同步固化 |
| 平台/执行 | AT32F421C8T7（120 MHz，60 KB ROM/16 KB SRAM）；生产目标 `prod` 使用 armclang -O1 + microlib（-O0 超 ROM 预算）；QP/C 8.1.3，QV 协作内核（AO 间不抢占，ISR 只投递）；SysTick 1 ms 唯一 tick 源；QHsm 手写状态处理函数 |
| 构建/测试 | EIDE（uid `2b2c107904df4cdb1e97e57d6947db29`，target：`prod`/`board_test`/`app_test`，板级引脚固定使用新板映射）；断言统一 `Q_ASSERT`/`Q_onError`（RTT 直写）；宿主纯逻辑测试 6 个可执行（`-Suite fast|full`，默认 `fast`），板上测试固件 `board_test`/`app_test`（§9） |

### 架构形状的理由（why）

1. **一个 AO 一个文件**（QP/C 示例式）：AO 是"状态机+定时器+事件接口"的自然封装，
   `channel_ao.*`/`cold_junction_ao.*`/`modbus_ao.*` 各自独立成对，`app.h` 只留共享
   词汇（通道模型、信号、载荷）。旧版按 inc/src 分层把同一状态机拆散在多级目录里；
   文件即对象后，导航、评审、测试都以对象为单位。
2. **回调网必须消失**：旧设计里被动组件经函数指针回调 AO（apply 结果 `on_applied`、
   提交通知 `cfg_notifier`）——被动模块持有指向 AO 的边，所有权倒挂、事件契约被
   旁路、测试要造假回调。现在 apply 结果就是 `CFG_APPLIED_SIG` 事件（AoChannel
   发布，AoModbus 订阅记账 `config.applied_mask`），提交成功由 `publish_cfg()` 直接发布
   `CONFIG_SET_SIG`：AO 之间只经事件通信，被动代码不再回调活动对象。校准系数的 RAM 副本也
   只经 `CONFIG_SET_SIG` 进入 AoChannel；AoModbus 的 `active_cal[]` 在启动时与 `config.cal[]` 一起初始化，
   运行期校准写只更新 `config.cal[]` 维护镜像，所有 CONFIG_SET 均携带 active_cal，复位后才换为新值。
   `cfg_applied_evt_t` 携带 `applied` 标志：apply 成功发布 `{applied=1}`，运行期断线
   检测写失败降级 Unconfigured 发布 `{applied=0}` 清 applied_mask 对应位（否则该位仍为 1，
   同值重写无法触发重试）；configure 失败不发布（提交时已清 `applied`，维持 0 即
   可证无需失败回调）。
3. **镜像即变化检查快照**："同值免写"需要最近一次成功固化的值作比较基准，而类型化
   镜像 `config.cfg[]/cal[]` 本来就在固化成功后才更新——再存一份 snapshot 是第二个可漂移的源。
   变化检查就是 `memcmp(新值, me->config.cfg[ch])`（`config.cfg_ok_mask` 对应位标记有效性）；写事务纪律
   "先固化、后动镜像"同时保住"镜像=已固化配置"与比较基准的正确性。
4. **故障位 b2/b3 是推导量**：b1（写失败）是瞬时事件的锁存，必须显式存；b2（加载
   失败，含校准缺键/不可读/损坏）与 b3（存储初始化失败）从加载终局状态每帧现算（`modbus_ao.md` §5），
   零维护且不可能"位与状态不一致"。推导有两道守卫：b2 仅在 `store.db_ok` 时存在（存储
   没打开只报 b3，不把"未加载"误报成"加载失败"）；b2 扫描只看已装配通道（SKU
   掩码，未装配位置不报故障）。
5. **reg_map 独立纯模块；存储与校验抽成 param_store/channel_rules**：`reg_map` 是
   互操作规格的函数化（几何、读取编码、写定位与异常口径），无状态、可独立宿主测试、
   读回调与写事务共用——独立成模块的理由不变。持久化原先折叠进 `modbus_ao.c`，
   但它本质是纯 IO 边界：
   现抽为 `param_store`（拥有 `fdb_kvdb` 单实例、KV schema/默认表与写后回读验证，全部
   `fdb_*` 入口只在这一个生产 TU），配置、地址与校准规则抽为纯逻辑 `channel_rules`
   （`channel_cfg_validate` 校验+归一化同一次操作、失败不改入参，`channel_cal_validate` 限幅，
   写事务与 KV 读入共用）。两者都不持有 AO 状态、不回调活动
   对象——调用方向只有 AO→模块（`param_store` 加载时也调用 `channel_rules`），
   `param_store_save_*` 返回
   `PARAM_STORE_COMMIT_*`，同值免写（`current/current_ok` 比较）下沉在它的提交路径里，
   AO 只据返回值更新镜像、记 b1/b2 与映射异常码（OK→EX 00 已固化、NO_CHANGE→免写、
   ERR→EX 04），“EX 00 ⟺ 读回一致”的判定在 `param_commit` 内。
   行为、寄存器/KV/事件/日志语义不变。取舍：AoModbus 减负、边界职责清晰、
   校验可独立宿主测试（存储因要链接 FlashDB 不进宿主），代价是镜像与存储之间多一层显式传参
   （旧回调网的教训仍然
   适用：一旦让存储反向通知 AO 就回到所有权倒挂）。写语义由板上 `app_test` 的
   `modbus_ao_test`（`writetest`/`caltest`）覆盖。
6. **速率 tick 表算出来，8 位置表只有一个宏**：13 档速率只有两个用途——驱动配置
   （mHz）与采样节拍（tick 数）。`APP_RATE_LIST` 一个 X 宏生成枚举与 mHz 表，tick
   数由 `ceil(1e6/mHz)` 现算（每次 Measuring entry 一次整数除法），不存在第二份
   手写表。同理 `board_config.h` 的 `BOARD_POSITIONS` 是唯一 8 位置清单：`reg_map` 跨度表与 KV
   默认表都由它展开，SKU 布局不可能漂移。

### 固定的 wire 契约（各归其文）

寄存器映射/异常码/故障位域/通道状态码见 `modbus_ao.md` §4–§5 与 `channel_ao.md` §3；
写入=同步固化+写后读回（EX 00 ⟺ 已固化，`modbus_ao.md` §6）；先检后测与改配隔离
（`channel_ao.md` §6）；从站线上地址 = 基址 + 组合根上电采样并锁存的拨码码
（`modbus_ao.md` §2 第 3 条）；出厂校准解锁、系数表与前端量见 `modbus_ao.md` §4–§6 与
`docs/manual/modbus_registers.md`；启动序 channels→modbus→cold_junction（§8）。

## 2. 需求与可度量约束

| 类别 | 要求 |
| --- | --- |
| 外部输入 | Modbus RTU 帧（9600 8N1，USART1 ISR）；TMP75 温度（软 I2C）；8 通道 SIG24131 采样（SPI1） |
| 周期/响应 | 每通道 2.5~100 Hz（13 档 `rate_code_t`）；冷端 1 Hz；断线检测窗口 3 s（正常测量期）+ 切换空窗，确认断线后锁存 Broken（Detecting 子状态）并每 1 s 重检（不采样、不 disable）；稳定规则：每相建立 2 个转换，`ANALOG_INPUT_BOARD_SETTLE_CONVERSIONS` = 2；`enable`→`check` PENDING 循环→`disable` 三步非阻塞契约（健康或检查错误路径）；TC/PT100 检测相统一固定 100 Hz，PT100 每相 settle=20 ms、检测相窗口恒约 40 ms（P/N 两相各 20 ms），TC 检测相等待 150 ms（GAIN_16 下约 73 ms 即饱和，150 ms 为实测收紧后的保守值）；`disable` 后恢复测量按通道原速率再等 2 个转换周期（默认 10 Hz 为 200 ms），从进入检测（或重检恢复）到首个测量值 PT100 = 40 ms + 通道 settle、TC = 150 ms + 通道 settle（通道 100 Hz 时 60/170 ms，默认 10 Hz 时 240/350 ms））；Modbus 应答 ≤ 一个最长他人 RTC（目标 ≤ 40 ms） |
| 最坏突发 | 启动 ≤8×`CONFIG_SET_SIG`；写帧限单通道块（1 帧 1 条配置事件）；测量发布 8×100 Hz = 800 事件/s |
| 最长 RTC | 通道采样步 ≤ 1 ms；冷端步 ≤ 3 ms；Modbus 读帧 ≤ 0.5 ms；写帧（含同步固化）≤ 30 ms |
| 资源约束 | ROM 链接 60 KB、SRAM 16 KB 硬门；实时占用与余量以链接器输出为准，本文不维护构建基线 |
| 故障与安全 | 加载失败不下发不顶替（b2；基址回默认1），固化失败EX04+b1 |
| 地址与断言 | 拨码采样失败按码0、非法基址为1，不置b2/b3；断言fail-safe停机 |

## 3. 活动对象划分与职责

```text
                    ┌────────────────────────────┐
   USART1/TMR14 ─── │ AoModbus         prio 11   │ 镜像 / 写事务 / 故障位域
   (板级端口)       │  modbus_ao.c               │◄── MEASURE_SIG ──┐
                    │  （调 reg_map / config_    │◄── CJC_SIG ──┐   │
                    │   validate / param_store） │              │   │
                    └──────────┬─────────────────┘          ┌───┴───┴────────┐
                  发布 CONFIG_SET_SIG                       │ AoColdJunction │ TMP75+软I2C
                  订阅 CFG_APPLIED_SIG                      │    prio 10     │
                    ┌────────────┐ ×8 SIG24131[ch]+前端开关 └────────────────┘
   SPI1(共享) ───── │ AoChannel  │ prio 2..9
                    └────────────┘

调用链：AoModbus ──普通调用（无回调）──► param_store.c ──► FlashDB(param) 分区
                    ┌────────────────────────────┐
   持久化层 ─────── │ param_store.c              │ fdb_kvdb 单例、
                    │  KV schema/param_defaults  │ 写后回读 + 加载校验
                    └────────────────────────────┘
```

| 对象 | 职责/不变量 | 独占资源 | 优先级 | 最长 RTC | 选择理由 |
| --- | --- | --- | --- | --- | --- |
| `AoChannel` ×8 | 该通道采集全生命周期：配置与工厂系数应用、采样滤波、未校准 M、工厂 k/b、传感器/量程与用户校准、断线检测循环、通道状态；公共转换结果必须有限，否则状态 8；不变量：测量/断线硬件模式互斥 | 本通道 `analog_input_t` | 2..9 | ≤ 1 ms | 8 路各有速率/模式/故障生命周期 |
| `AoColdJunction` | 冷端温度供给与有效性；不变量：`CJC_SIG` 每 1 s 心跳（含失败时 invalid） | TMP75 + 软 I2C 总线 | 10 | ≤ 3 ms | 整板唯一 TMP75/I2C 主，多 TC 共享一个冷端源 |
| `AoModbus` | 协议、写事务（校验→固化→镜像/发布）、地址/故障、默认锁定的出厂校准维护；持久化经 `param_store`，边界校验经 `channel_rules` | 从站核心、参数分区（`param_store`） | 11 | 见§2 | ISR 队列；同步固化 |

AoModbus 负责协议终结、类型化镜像、写事务、地址与故障位域合成；持久化与边界校验由它
单向调用 `param_store`/`channel_rules` 完成。写事务校验后
同步固化并回读，再更新镜像。最长 RTC：写帧（含同步固化）≤30 ms，其余≤0.5 ms。
帧事件来自 ISR 需独立队列吸收；EX 04 要求同步固化完成后再返回。
地址合成使用 KV 基址与构造时注入的拨码码：组合根上电采样一次，AoModbus 只保存
`dip_code`，不访问 GPIO。
被动模块共三个：`reg_map`（操作级纯模块：读取编码、写定位与候选合并，由数据空间回调
与写事务调用）、`channel_rules`（配置校验+归一化、从站基址范围与工厂校准规则，
`channel_cfg_validate`/`channel_cfg_addr_valid`/`channel_cal_validate`，写事务与 KV 加载共用）
与 `param_store`（FlashDB KV 读写、同值免写与写后回读验证）。三者都不持有 AO 状态、不回调活动对象，只有 AO 与 `param_store`
单向调用它们。曾并列的"被动组件"
（配置校验、类型化镜像、写事务、参数存储）中，类型化镜像与写事务仍折叠在 `modbus_ao.c`
——它们的接口只是把 AO 字段搬出搬进，独立成组件的代价就是回调网（§1 理由 2/3）；只有
纯校验与存储这两个规格/IO 边界抽成独立模块（§1 理由 5）。

## 4. 事件契约总表

| 信号/事件类型 | 参数布局 | 生产者 → 消费者 | 路由 | 存储 | 顺序/过期 | 最坏产生率 |
| --- | --- | --- | --- | --- | --- | --- |
| `FRAME_SIG` | 无参 | TMR14/USART ISR（`on_frame_received`）→ `AoModbus` | 直接 FIFO | 静态 | 每帧一次 | ≤1 在途（核心 CAPTURED 期丢弃字节） |
| `TX_DONE_SIG`/`TX_TIMEOUT_SIG` | 无参 | TX ISR → `AoModbus` | 直接 FIFO | 静态 | 仅诊断计数 | ≤1 在途 |
| `CONFIG_SET_SIG` | `{ch, cfg, cal}`（`ch` **0 基**，与镜像/KV/寄存器块同基） | `AoModbus`（启动加载 / 原配置写帧提交成功）→ 8×`AoChannel` | 发布—订阅 | 动态 池B | 仅提交成功后发布；cfg 为新配置、cal 固定取 active_cal；接收者按 `ch` 过滤并复制 cfg/cal；命中→改配隔离（channel_ao.md §6）；校准写本身不发布 | 启动 ≤8；写帧 1 |
| `APPLY_SIG` | 无 | `applyEvt` 自投（静态，8 通道共用） | 自投 FIFO | 静态 | 仅 Unconfigured 响应：`configure(pending)`→先检后测重入 | 每次改配 1 |
| `CFG_APPLIED_SIG` | `{ch, applied}` | `AoChannel` → `AoModbus` | 发布—订阅 | 动态 池A | apply 成功发布 `applied=1`，AoModbus 置 `config.applied_mask` 对应位；运行期断线检测写失败降级发布 `applied=0` 清对应位；configure 失败不发布（状态 7 + 同值重写重试） | 每次改配成功 1 / 降级 1 |
| `MEASURE_SIG` | `{ch, value, frontend, status}`（status 为 `ch_status_t`） | `AoChannel` → `AoModbus` | 发布—订阅 | 动态 池A | `status == 0` 时 value = 滤波后工厂/用户校准工程值，frontend = 工厂校正前未校准 M；`status != 0`（1..8）时两者均为规范 NaN `0x7FC00000`；每次采样一条，断线检查 OK 且故障时首次揭示与锁存期每 1 s 重检完成各发布一条，恢复 0 随首个测量值；只保留最新，镜像覆盖写 | 8×100 Hz = 800/s（正常测量期） |
| `CJC_SIG` | `{temp_c, valid}` | `AoColdJunction` → 8×`AoChannel`、`AoModbus` | 发布—订阅 | 动态 池A | 心跳 1 Hz，通道缓存最近一条 | 1 Hz + 启动 1 |
| `SAMPLE_SIG`/`SETTLE_SIG`/`BREAK_WINDOW_SIG`/`TICK_SIG` | 无参 | 各 AO 时间事件自投 | 自投 FIFO | 静态 `QTimeEvt` | 迟到事件经改配隔离落 Unconfigured（channel_ao.md §6） | 见各 AO 文档 |
| `DETECT_ABORT_SIG` | 无参 | `AoChannel` 仅 `start_detection()` 失败（Checking entry 或 Broken→Checking 重检 enable 失败）时自投；检查/disable 失败不投递 | 自投 FIFO | 静态 | 仅 Detecting 超状态响应→Unconfigured（运行期写失败降级，按 FIFO 后续派发；channel_ao.md §4） | 失败时 1 |

断线检测的三步非阻塞契约（`analog_input.h`）：`enable_break_detection(&delay)`
返回建立延迟 → 到期后反复调用 `check_wire_break(&wire, &wait)`：返回
`ANALOG_INPUT_PENDING` 表示只推进了一相（等 `wait` 再调），返回 `ANALOG_INPUT_OK`
时 `wire` 为最终结果且 `wait=0`（TC 一次 OK；PT100 P 相后返回 PENDING，N 相后
OK）→ `disable_break_detection(&delay)` 写回测量并返回测量建立延迟。AoChannel 的
Detecting 超状态含 Checking（以 `te_settle` 驱动该循环）与 Broken（锁存断线）；
检查确认断线时转 `Broken`、不调用 disable，并以 `te_break` 单次 1 s
（`CHANNEL_AO_BREAK_RETRY_MS`）到期后 `Q_TRAN(Checking)` 重检（Checking entry 再次
调用 `enable_break_detection` 开始新一轮；板级实现将 PT100 重置回 P 相、TC 重写检测
配置）。检查错误（非 OK/非 PENDING，含 check 读失败与 check 写 N 相失败）则先复位
`wire=NORMAL` 再发布状态 7，随后 disable 成功回 Settling 正常采样、失败直接降级
Unconfigured（不经 `DETECT_ABORT_SIG`）；OK+NORMAL 后 disable 失败同样直接降级
Unconfigured（补发状态 7 + applied=0，不经 `DETECT_ABORT_SIG`）。

动态事件由生产者 `Q_NEW` 填完字段再移交，发布后不得再访问；无订阅者时框架回收。
动态事件只三类（池A：MEASURE/CFG_APPLIED/CJC；池B：CONFIG_SET），池容量定义在
`main.c`、尺寸守卫在 `app.h`。不使用 defer/recall——配置写不积压，变化检查吸收重复。

**已删除的旁路**（重构要点）：`on_applied` 回调（apply 结果）、`cfg_notifier`
（提交通知）、`param_bind_store`/`param_boot_load` 胶合一并删除——apply 结果走
`CFG_APPLIED_SIG`，提交直接发布 `CONFIG_SET_SIG`，存储是 `param_store` 模块
（FlashDB 边界收敛在这一个 TU，AO 与它之间仍是普通函数调用，没有回调），
启动加载是 AoModbus 初始转换内的普通函数调用。已知良性差异：同值重写在通道的
`CFG_APPLIED` 排空前到达时可能多触发一次重通知（配置相同，主站看到的 EX 00 不变）。

## 5. 数据与配置模型

### 通道配置 `ch_config_t`（`app.h`）

| 字段 | 类型 | 语义 | 校验/归一化 |
| --- | --- | --- | --- |
| `type` | `uint8_t` | 0=TC 1=PT100 2=4-20 mA 3=0-10 V；`CH_TYPE_MAX=4` 表示类型数且无效 | 0..`CH_TYPE_MAX-1` |
| `tc_type` | `uint8_t` | 0=B 1=E 2=J 3=K 4=N 5=R 6=S 7=T | TC 时 ∈{0..7}；非 TC 归一 0xFF |
| `rate_code` | `uint16_t` | 速率枚举码（0..12，2=10 Hz 出厂默认） | ∈ 0..12 |
| `linear_min`/`linear_max` | `float` | 线性输入上下限工程值（仅 2/3 型） | 有限浮点；非线性型归一 0.0 |
| `offset`/`gain` | `float` | 用户校准：`value = 换算工程值 × gain + offset`，在工厂 k/b 之后施加 | 有限浮点 |

结构本体**就是** KV 值格式与寄存器块的编解码源，布局不得变动（尺寸以 `sizeof` 为准，
加载路径按运行时长度校验）。
校验+归一化是同一操作（`app/channel_rules.c` 的 `channel_cfg_validate`，失败不改入参；
写路径由 `holding_write()` 调用、KV 加载由 `param_store_load_cfg()` 调用）：
语义等价的配置必须字节相等——变化检查（memcmp）依赖这一点。寄存器层的类型/分度
**合成单码**（0..7=TC B..T，8=PT100，9=4-20 mA，10=0-10 V），与 struct 字段的映射
由 `reg_map` 编解码。

速率：13 档 `rate_code_t`（`APP_RATE_LIST` 展开，2.5 Hz..100 Hz）；驱动配置用 mHz
（表值即 `ANALOG_INPUT_BOARD_RATE_*`），采样节拍 tick = `ceil(1e6/mHz)` 现算，
速率恒 ≤ 标称（13 档中 9 档恰为整毫秒，15/30/60/80 Hz 向上取整，误差 ≤ 3.8%）。
8 位置板卡布局由 `board_config.h` 的 `BOARD_POSITIONS` 单宏承载：`reg_map` 跨度表与 KV 默认表
（`cfg/ch0..7`、`dev/addr`、`cal/ch0..7`，共 17 行，即 `param_store.c` 的 `param_defaults`）都由它展开。

### 工厂校准模型 `ch_cal_t`（`app.h`）

固定 32 B：`float k[4]` 与 `float b[4]` 各 16 B，槽 0/1/2/3 = TC / PT100 / 4-20 mA /
0-10 V，与 `ch_type_t` 的 0..`CH_TYPE_MAX-1` 同序，`CH_CAL_SLOT_COUNT` 由 `CH_TYPE_MAX`
直接派生，TC 八个分型共用槽 0。板级 `analog_input_convert()` 是 raw code → 工程量的唯一入口，
经 `ops->convert` 完成 raw→M→`M'=M*k+b`→传感器/量程换算，`context.gain/offset` 承载工厂 k/b，
恒等值为 1/0。AoChannel 随后施加用户 `cfg.gain/cfg.offset` 并检查有限；M 由纯
`analog_input_convert_frontend()` 单独计算。`analog_input_convert.h` 的转换 helper 只含纯数学，
不访问对象/config/ops，也不施加用户校准。AoChannel 每实例保存 32 B 本地 cal 副本，
构造为 identity，只在命中 `CONFIG_SET_SIG` 时复制事件中的 cal，不新增状态机状态。

`app/channel_rules.h/.c` 的校准规则是纯逻辑：identity、有限值、k=0.5..2.0、b 按槽限幅（TC ±10 mV、
PT100 ±50 ohm、4-20 mA ±10 mA、0-10 V ±5 V）及 32 B `ch_cal_t` 校验。协议写入与 KV 读入
分别在边界调用同一 `channel_cal_validate()`（前者由 AO 写事务，后者由 `param_store` 加载路径）；
不增加观察日志。

### 持久化格式（cfg/cal 均无版本字段）

KV 键 `cfg/ch0`..`cfg/ch7`（值 = `ch_config_t` 本体）、`cal/ch0`..`cal/ch7`（值 = 32 B
`ch_cal_t`：`float k[4]`、`float b[4]`，无头字段）、`dev/addr`（值 = u16，出厂默认 1，基址范围 1..240）。
KV 值直接为 `ch_cal_t`，无头字段、无版本字段。
cal 随 cfg/dev 进入 `param_store` 的 `param_defaults` 并预写 identity；缺键、CRC 坏键及可读损坏均回 identity
并清 `cal_ok_mask` 对应位（b2），成功重写置位。FlashDB 仍无法区分 CRC 坏键与真正缺键，二者同走
不可查找路径但均置 b2，见 `modbus_ao.md` §5。
线上从站地址 = 基址 + 组合根上电采样并锁存的 3 位拨码码
（0..7）。加载侧按
各键的语义与范围校验（键存在性、长度与值的校验在 `param_store` 内完成）：cfg 缺失/损坏/非法一律加载失败——通道不下发、不顶替、报 b2；cal 缺键、不可读及损坏均 identity + 清 cal_ok_mask 位/b2；地址
基址例外地回到默认基址 1 并保留加载失败标志（详见 `modbus_ao.md` §5–§6）。空 flash 首启
由默认表物化、不报故障；`FDB_KV_AUTO_UPDATE` 保持关闭（防静默补键掩盖损坏）。
cfg/addr/cal 均不设版本字段；cal 默认表预写 identity，不改变既有 cfg/addr 布局。

## 6. 定时与过期（总表）

| 时间事件 | 所有者 | 一次性/周期 | arm 时点 | 迟到防护 |
| --- | --- | --- | --- | --- |
| `te_sample` | AoChannel[ch] | 周期（tick=ceil(1e6/mHz)） | Measuring entry | 信号仅 Measuring 处理 |
| `te_settle` | AoChannel[ch] | one-shot | Checking entry（`start_detection`）；Settling entry；Checking 处理 `SETTLE_SIG` 且 `check_wire_break` 返回 `ANALOG_INPUT_PENDING` 时续 arm；Broken→Checking 重检 entry（`BREAK_WINDOW_SIG` 转 Checking） | 改配隔离（channel_ao.md §6） |
| `te_break` | AoChannel[ch] | Measuring 周期 3000 ms / Broken one-shot 1000 ms | Measuring entry（可检测型）；Broken entry（Checking 检查 OK 且 wire!=NORMAL 转 Broken） | 同 `te_sample` |
| `te_tick` | AoColdJunction | 周期 1000 ms | Starting entry | 无切换场景 |

tick 分辨率 1 ms；0 延迟至少 arm 1 拍；非整毫秒周期向上取整（§5）。定时器迟到事件
的结构性规避（改配经 Unconfigured 隔离 + `APPLY_SIG` 跨派发重入，零守卫）见
`channel_ao.md` §6。Checking 的 `SETTLE_SIG` 续 arm（`PENDING` 路径）、Broken entry
arm `te_break` 与 `Broken→Checking` 重检 arm `te_settle` 均不破坏零守卫定理：
Working 改配先撤防三个定时器再投 `APPLY_SIG` 并转 Unconfigured，FIFO 全序保证迟到
的 `SETTLE_SIG`/`BREAK_WINDOW_SIG` 只能落 Unconfigured 被忽略，不会在 Detecting
子状态续 arm。

## 7. 并发与容量预算（总表）

容量与资源数字是设计口径，不再随每次构建记账；实时 ROM/RAM 占用与余量以链接器输出
为准。

QV 协作内核：任一 AO 的响应窗口 = 他人最长 RTC（AoModbus 写回调同步固化 ≤ 30 ms）
+ 在途积压。队列安全依赖两条**调度性质**：QV 每次激活只派发一条事件；AoModbus
优先级 11 高于全部发布者（2..10），发布事件一入队它就被激活、立刻抽干。**改优先级
或新增高于 11 的发布者会让此论证静默失效，须重新核算**。实测证据：`QActive_getQueueMin()`
低水位上报（AoModbus 每 60 个 CJC 心跳输出一次全部 AO 水位）。

| 队列 | 深度 | 依据 | RAM |
| --- | --- | --- | --- |
| AoChannel[ch] ×8 | 13 | 启动 8×CONFIG_SET + 1×CJC + ≤3 tick + 1×APPLY = 13，无显式余量；安全来自本节的抽干性质（四项并不同时出现） | 416 B |
| AoColdJunction | 4 | 1 Hz tick + 裕量 | 16 B |
| AoModbus | 16 | 峰值 ≈ 单次 RTC 扇出（≤8×MEASURE+1×CJC）+ 1×FRAME ≈ 10 + 裕量 | 64 B |

| 事件池 | 块 | 块数 | 依据 | RAM |
| --- | --- | --- | --- | --- |
| 池A（MEASURE/CFG_APPLIED/CJC） | 24 B | 16 | `measure_evt_t=24 B`，一轮发布 8×MEASURE+1×CJC + 裕量 | 384 B |
| 池B（CONFIG_SET） | 64 B | 16 | `config_set_evt_t=64 B`（含 32 B cal），启动 ≤8 实例 + 裕量 | 1024 B |

其余：静态事件 5 个（`applyEvt`、`detectAbortEvt`、`frameEvt`、`txDoneEvt`、`txTimeoutEvt`）。
AO 结构以编译器为准，本文不维护 ROM/RAM 构建基线；25 个 QTimeEvt 内嵌 AO。
校准引入 AoChannel 每实例 32 B cal、AoModbus 每通道 32 B cal 与 4 B frontend 镜像，
另有本次启动 active_cal 32 B/通道；事件池较原 20/32 B 块分别增加 64 B 与 512 B。CPU 预算
**待实测**（-O1）：
8 通道全开 100 Hz ≈ 64% CPU 估算；超预算处置顺序：限 Σ 采样率 → `analog_input_math`
单独 -O1 → 降最大档位，不得丢样本维持"稳定"。

## 8. 启动、停止与故障安全

```c
log_init();                       /* RTT + EasyLogger，必须最先 */
board_init();                    /* 构造驱动；末尾等 TMP75 及拨码 RC 稳定 */
QF_init(); QActive_psInit(subscrSto, MAX_SIG); QF_poolInit(...);   /* 池A、池B */
dip_code = 0U; dip_raw = 0U;     /* 在 main() 顶部声明后赋值 */
if ( dip_switch_read(dip_switch_board_get_device(), &dip_raw) == DIP_SWITCH_OK ) {
    dip_code = (uint8_t)dip_raw;
}
modbus_ao_ctor(&modbus,
               modbus_slave_board_get(), modbus_slave_board_config(), dip_code);
        /* 参数库在 ctor 内打开；回调/身份在 AO 内补齐，一步构造 */
channel_ao_ctor(...); cold_junction_ao_ctor(...);            /* 设备注入 */
QActive_start(ch1..ch8);          /* prio 2..9 */
QActive_start(modbus);            /* prio 11：初始转换内启动加载并发布 CONFIG_SET_SIG */
QActive_start(cold_junction);     /* prio 10：首拍 CJC 晚于全部订阅者 */
QF_run();
```

1. **订阅者先于发布者**：AoModbus 初始转换（`QActive_start` 内、`QF_run` 前）加载
   参数（cfg/cal/addr）并发布启动 `CONFIG_SET_SIG{ch,cfg,cal}`，故 8 通道必须先启动（订阅在各 AO 初始转换内）。
   向未启动对象投递由 `QActive_post_` 断言兜底。
2. **参数库在构造内打开**：`modbus_ao_ctor()` 内调用 `param_store_open()`（内部
   `fdb_kvdb_init()`）打开 `fdb_kvdb` 分区；打开失败 = `store.db_ok=0` → b3、后续提交恒 EX 04（fail-safe）。
3. prioSpec 一律 `Q_PRIO(prio, 0U)`（QV 无抢占阈值，共享主栈）；SysTick 1 ms 经
   `QTIMEEVT_TICK_X` 接入（`board/src/board.c`）。
4. `modbus_slave_start()` 在 AoModbus Serving entry 执行；启动前地址基址已加载完成。
   生产 `board_init()` 在 `i2c_soft_probe` 后、`analog_input_board_ctor_all()` 前调用
   `dip_switch_board_ctor()`，只构造驱动对象，不读 GPIO、不校验绑定。
   末尾 TMP75 的 300 ms 等待覆盖拨码 RC，随后 `main()` 调用 `dip_switch_read()` 一次，
   把 0..7 的 `dip_code`（失败为 0）注入 `modbus_ao_ctor()`，早于 AO 启动，无需额外 5 ms。
   board_test 用文件内局部常量 `BT_DIP_SETTLE_WAIT_MS` 等 5 ms，为 addr 实时采样等 RC 稳定。
   library 在帧通过长度与 CRC 校验后于 `advance()` 内询问 `callbacks.address()` 且不缓存；
   AoModbus 用当前基址与注入的 `dip_code` 合成线上地址，不访问 GPIO。
   运行中拨动拨码不生效，必须复位或重新上电重新采样。

停止与故障安全：生产固件无正常停止路径（不调用 `QActive_stop()`）；`app_test` 的
上下文停止清理语义仅用于测试隔离，上板 stop 实测待做（bring-up 观察项）。断言
`Q_onError` RTT 直写后停机；合法外部异常
（Flash 写失败、TMP75 失效、SIG24131 IO 错、断线）走状态机恢复路径。掉电安全由
FlashDB 分阶段写 + CRC + 上电恢复托管（`modbus_ao.md` §6）：配置写任意时刻断电
只可能得到旧值或完整新值。

## 9. 可观测性与验证

- 日志：`elog` 分层——生产固件只输出 L1 关键事件（`channel_ao` 配置生效/失败、
  故障进入/清除/切换；`cold_junction_ao` 读失败/连续失败无效/恢复；
  `modbus_ao` 提交/加载/初始化、队列低水位与 TX 诊断（`tx done=%u timeout=%u`，
  debug 级）；`board` 初始化/故障诊断），严禁采样值
  或统计窗观测日志；L2 状态机轨迹仅在 `app_test` 编译。异常现场 `Q_onError` RTT
  直写（ISR 安全）；不使用 QS/QSpy。
- 宿主测试 6 个纯逻辑可执行（`tests/run_host_tests.ps1`，`-Suite fast|full`，默认
  `fast`；当前两层等价）：`test_reg_map`（纯映射、读取编码与写定位/候选合并）、`test_config_validate`
  （`channel_cfg_validate` 的配置校验+归一化与基址校验）、`test_analog_input_convert`
  （仅头文件纯数学公式、未校准 M、`corrected` 分派与工厂 k/b 顺序锚点）、`test_channel_cal`（限幅、KV 布局与事件尺寸）、`test_channel_filter`（码值滤波纯模块）、
  `test_channel_filter_disabled`（同一源以 `CHANNEL_FILTER_ENABLE=0` 编译的直通
  变体）。只链接纯逻辑源码，不链接 QP/C，不含设备或 FlashDB 假件（`param_store` 不进宿主）。
- 板上测试固件（EIDE 独立 target，用 switch target 构建/烧录）：
  - `board_test`：驱动层 RTT 命令树六用例；主菜单另有 `addr` 实时诊断命令，不进入子上下文、
    不属于六个驱动用例（手册 `board_test/README.md`）。
  - `app_test`：应用层逐 AO 隔离状态机测试（L2 轨迹；`modbus_ao_test` 的
    `writetest` 与 `caltest` 覆盖上板写语义守护；手册 `app_test/README.md`）。
- 上板验证要点（尚未在硬件收口）：写事务全路径（EX 00=已固化 / 03 整帧拒绝 /
  04+b1；`app_test` 的 `writetest`/`caltest` 提供上板回归）、掉电循环（旧值或新值）、断线码
  （TC 2 / PT100 3、4、5）、冷端失效 ≤3 s（3 拍）内 b0、8×100 Hz 压测低水位、Modbus
  应答时序、拨码 RC 等待（生产复用 300 ms、board_test 局部 `BT_DIP_SETTLE_WAIT_MS`=5 ms）、
  组合根上电采样一次与 `dip_code` 注入、拨码 0..7 与基址合成/边界/旧值大于 240 加载失败，
  采样失败按码 0 退化基址、运行期拨动地址不变及复位后生效、board_test addr 实时诊断，
  app_test 每次 enter 重新采样与生产差异、升级地址偏移、`QActive_stop` 清理语义。
  `writetest` 不覆盖寄存器 80、地址加载故障恢复或拨码采样失败回退；`caltest` 不模拟真实 Flash 写失败或掉电。
  校准待上板验证：解锁/复位锁定、四槽写回与复位生效、frontend 读数、锁定下写校准 EX02 与
  锁定下读校准/前端成功（含 0..209、0..42 跨跨度读）、校准损坏 b2、
  返修单通道写与未装配 SKU 的 EX02。
