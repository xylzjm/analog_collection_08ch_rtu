# analog_collection_08ch_rtu

8 通道模拟量采集 RTU 固件，目标 MCU 为 AT32F421C8T7（Cortex-M4，120 MHz，64 KB Flash，16 KB SRAM）。

本文档保存代码中不再保留的设计说明、初始化顺序、资源分配和移植注意事项。源码注释只保留简洁的 Doxygen 函数/类型/宏说明，以及实现中的关键约束提醒。

## 目录与分层

```text
app/                    应用入口、应用对象（每 AO 一对文件）与共享词汇
board/inc, board/src    板级硬件与板级设备适配
board/ports/            中间件移植层
board/vendor_wk/        WorkBench 生成的外设初始化代码
tests/                  宿主纯逻辑测试装置（run_host_tests.ps1 统一纳管）
board_test/             板上驱动层测试固件（RTT 命令树六用例，手册见 board_test/README.md）
app_test/               板上应用层逐 AO 隔离测试固件（手册见 app_test/README.md）
```

- `app/`：组合根 `main.c`（含事件池容量）、日志初始化、共享词汇头 `app.h`（通道模型、信号、事件载荷）与应用对象：一个活动对象一对 `*_ao.h/.c` 文件（`channel_ao`、`cold_junction_ao`、`modbus_ao`），数据空间映射 `reg_map.h/.c`（读取编码、写定位与候选合并），通道配置、地址与工厂校准规则纯逻辑 `channel_rules.h/.c`（配置校验+归一化同一次操作、失败不改入参，`channel_cfg_addr_valid()` 校验 1..240 基址，工厂系数恒等/限幅/32 B `ch_cal_t`），码值软件滤波 `channel_filter.h/.c`（中值 + EMA 级联，中值窗口 `CHANNEL_FILTER_WINDOW` 编译期配置——默认 3、必须为正奇数，τ = 0.2 s，全通道同参；原有遥测值为滤波后工程值，另有未校准前端量 M），参数持久化 `param_store.h/.c`（唯一包含 `flashdb.h` 的生产编译单元：`fdb_kvdb` 单实例、KV schema/默认表、加载值校验、读写与写后回读验证）。
- `tests/`：6 个宿主纯逻辑测试可执行，按 `-Suite fast|full` 分层（默认 `fast`；当前两层等价，均为日常门禁）：`test_reg_map`、`test_config_validate`、`test_analog_input_convert`、`test_channel_cal`、`test_channel_filter`、`test_channel_filter_disabled`。只链接纯逻辑源码，不链接 QP/C，不含设备假件或 FlashDB 桩（`param_store` 不进宿主测试）。`tests/run_host_tests.ps1` 编译并运行这些纯逻辑测试，共享对象缓存进 `build/host/obj/`；`tests/` 不在 EIDE 构建内，不影响 ROM/RAM，也说明不了目标板时序。
- 板上测试固件：`board_test/` 是驱动层 RTT 命令树固件（SPI/I2C/RS485/TMP75/SIG24131/模拟输入功能六个用例；主菜单另有 `addr` 实时诊断命令，不进入子上下文、不属于六个驱动用例），`app_test/` 是应用层逐 AO 隔离状态机测试固件（含 L2 状态轨迹）；各自的操作手册分别为 `board_test/README.md` 与 `app_test/README.md`。
- EIDE 构建目标：`prod`（生产固件）、`board_test`、`app_test`；硬件固定使用新板引脚映射。用 EIDE 的切换 target 选择当前目标后构建/烧录，不再手工改 `excludeList`。
- `board/`：时钟、外设、SysTick/NVIC 与板级设备对象，包括地址拨码的硬件适配；不初始化日志、不在 `board_init()` 内打开 FlashDB。
- `board/ports/`：SEGGER RTT、EasyLogger、FlashDB/FAL、QP 的移植代码。
- `board/vendor_wk/`：WorkBench 生成代码，保留其原始注释。

应用层设计（活动对象划分、事件契约、容量与启动）见 `docs/qp-application-design.md`，每个活动对象的独立设计文档见 `docs/ao/`（`channel_ao.md` ×8 实例、`cold_junction_ao.md`、`modbus_ao.md`），数据空间映射见 `docs/component/reg_map.md`，配置与校准规则纯逻辑见 `docs/component/channel_rules.md`；本文只描述板级、驱动与移植。应用层已按设计实现（10 个活动对象 + 纯模块 `reg_map`、`channel_rules`、`channel_filter`；AoModbus 自含镜像、写事务与事件，读写映射经 `reg_map`，持久化经 `param_store`），板上行为（时序、固化、断线码、出厂校准）尚待硬件验证。

## 启动顺序

```c
log_init();     /* SEGGER RTT + EasyLogger */
board_init();   /* 板级硬件与驱动对象；末尾等待 TMP75 及拨码 RC 稳定 */
```

`board_init()` 只负责板级硬件：

1. 120 MHz 时钟树、Flash 等待周期、外设时钟门控
2. TMR6 1 MHz 时基
3. `wk_gpio_config()` 与 `board_pinmap_init()`，后者释放片选、配置 DE 低电平和地址拨码输入
4. USART1、SPI1、TMR14 初始化
5. SIG24131 设备对象构造与上电复位
6. 软 I2C 总线构造与初始化、TMP75 构造、0x48 探测
7. 调用 `dip_switch_board_ctor()` 构造地址拨码 3 路驱动对象；
   不读 GPIO、不锁存，失败记录 `elog_error`
8. analog_input 板级对象构造
9. 等待 `TMP75_SETTLE_WAIT_MS`（300 ms，远大于拨码 RC 的 τ=0.47 ms）；无需额外 5 ms

`main()` 在 `board_init()` 返回后调用
`dip_switch_read(dip_switch_board_get_device(), &dip_raw)` 一次，将 0..7 的 `dip_code`
（读取失败为 0）传入 `modbus_ao_ctor()`。AoModbus 只保存该注入值，不访问 GPIO；
运行期不再采样拨码。

SysTick/NVIC 在 `QF_onStartup()` 配置（SysTick 1 ms、NVIC 优先级），不在 `board_init()` 内。

日志必须先于 `board_init()` 初始化，`board_init()` 内的 `elog_error()` 诊断信息才可见。

参数存储的初始化不在 `board_init()` 内。`app/param_store.c` 是唯一包含 `flashdb.h` 的生产编译单元，由 `modbus_ao_ctor()` 经 `param_store_open()` 调用 `fdb_kvdb_init()` 打开 `fdb_kvdb` 分区（FlashDB 在 `_fdb_init_ex` 内自行调用 `fal_init()`，无需显式调用；仍在 `QF_run()` 之前）。日志必须在 `fdb_kvdb_init()` 之前启动。持久化写语义由板上 `app_test` 的 `modbus_ao_test`（`writetest`/`caltest`）在目标板上覆盖；宿主纯逻辑测试不覆盖 FlashDB。

## 日志链路

```text
elog_* / FDB_PRINT / printf
        -> EasyLogger
        -> SEGGER_RTT_Write(0, ...)
        -> RTT Viewer
```

- RTT up channel 0，1 KB 缓冲区，`SEGGER_RTT_MODE_NO_BLOCK_SKIP`。
- 缓冲区不足时整行丢弃；没有 RTT 主机读取时日志不能作为唯一证据。
- `printf` 通过 `fputc()` 逐字节重定向到 RTT，仅作兜底；高频日志使用 EasyLogger。
- EasyLogger 行缓冲 256 B，输出级别 `ELOG_LVL_DEBUG`，格式 `LVL | TAG`，不开异步、缓冲和颜色；输出不含文件/函数/行号字段（`elog_cfg.h` 注释掉 `ELOG_FMT_USING_*`，全工程省约 0.86 KB ROM）。
- 标签约定：`modbus_ao`、`board`、`channel_ao`、`cold_junction_ao`；日志格式串一律英文 ASCII，RTT Viewer 以 Latin-1 显示。
- 日志分层：生产固件只输出 L1 关键事件（`channel_ao` 配置生效/失败、量程变更、故障进入/清除/切换；`cold_junction_ao` 读失败/连续失败无效/恢复；`modbus_ao` 提交/加载/初始化、队列低水位与 TX 诊断（`tx done=%u timeout=%u`，debug 级）；`board` 初始化与故障诊断），严禁采样值、滤波中间量或统计窗等观测类日志；状态机轨迹（L2）只在 `app_test` 固件编译。
- `elog_cfg.h` 必须位于 EasyLogger 中间件 include 目录之前，否则会使用模板配置。
- 当前约定不在中断上下文打日志；`elog_port_output_lock/unlock` 为空，多任务或 ISR 日志需要补临界区。
- FlashDB 的 `FDB_PRINT` 直接转到 `elog_raw()`，因此 FlashDB 一条日志可能分成多次 RTT 写入。

## FlashDB / FAL

- 片内 Flash：64 KB，1 KB 扇区，支持字节编程。
- 参数分区：`fdb_kvdb`，`0x0800F000..0x0800FFFF`，偏移 60 KB，长度 4 KB；分区名单源 `board_config.h` 的 `BOARD_PARAM_PARTITION`（`fal_cfg.h` 与 `fdb_kvdb_init()` 共同消费）。
- 固件 ROM 区域为 `0x08000000..0x0800EFFF`（60 KB）。
- FAL 设备：`at32f421_onchip`，`blk_size = 1024`，`write_gran = FDB_WRITE_GRAN`（单源：FAL 端口直接消费 `fdb_cfg.h` 的值）。
- FlashDB：`FDB_USING_KVDB`、`FDB_USING_FAL_MODE`、`FDB_WRITE_GRAN = 8`。
- `FDB_WRITE_GRAN` 是唯一来源：FAL 端口用它的值构造 `fal_flash_dev.write_gran`；手工改动分叉会静默破坏 KV 格式。
- `FAL_PART_HAS_TABLE_CFG` 使用静态分区表和缓存，不依赖 malloc。
- FAL 端口对读写擦做溢出安全的范围检查；擦除要求 offset 和 size 都按 1 KB 对齐。
- 写操作逐字节调用 `flash_byte_program()` 并回读校验。
- 参数库还保存 `cal/ch0..7` 出厂校准，每键直接保存 32 B `ch_cal_t`（4 槽 k/b，无头字段）。
  cal 随 cfg/dev 加入默认参数表（`param_defaults`，由 `param_store` 持有，共 17 行）并预写 identity；缺键、CRC 坏键及可读损坏均回退恒等并清
  `config.cal_ok_mask` 对应位（b2），成功重写置位。`config.cfg_ok_mask/cal_ok_mask` 的 bit ch=1
  表示已固化且可用，加载失败清位。
  现有 FlashDB 无法区分 CRC 坏键与真正缺键，二者同走不可查找路径但均置 b2，详见 `docs/ao/modbus_ao.md`。
  原有 `cfg/ch0..7` 与 `dev/addr` 布局不变。
- `FDB_DEBUG_ENABLE` 当前打开，发布构建可关闭以节省 ROM 和 RTT 流量。
- FAL/FDB 日志走 `printf` / `elog_raw`，FAL 自带 ANSI 转义，RTT Viewer 中可能可见。

## 板级资源

### 时钟与中断

- 系统时钟 120 MHz。
- SysTick：1 ms，优先级 15。
- USART1、TMR14：抢占优先级 5。
- TMR6：1 MHz 时基，供 `wk_delay_us/ms` 使用。
- TMR14：10 us/tick，16 位周期覆盖 T3.5 和 9600 baud 下的 TX 看门狗。

### SIG24131

- 多片 SIG24131 共用 SPI1，每片独立 GPIO 片选。
- 构造时释放片选；上电后统一复位，共享一次 43 ms 等待。
- SPI 传输带超时，超时返回 `SIG24131_ERR_IO`。
- 传输时序三处有意为之：帧前清 RX 残留、帧尾等移位器空闲（BF）再放片选、CS 拉低后
  100 µs 再起首时钟。手册 t8 的 CS 建立只要 50 ns，但芯片侧 CS 边沿实测滞后约 37 µs
  且带阈值回弹，回弹会让芯片 SPI 接口中途复位、位计数错位（读回逐次滑窗乱码）；
  根因在硬件：CS 路径独走 LTV-247 光电三极管光耦（存储时间约 25 µs + 10K 下拉被动
  放电），SPI 三线走 CMT8042W0 数字隔离器（9 ns），两者速度差 4 个数量级；
  100 µs 是盖过回弹的实测取值（上板配置写+回读压测 51/51 全过），每帧还比 200 µs 省
  100 µs 给 8×100 Hz 采样留余量；若现场再现滑窗乱码，退回 200 µs。
- 复位到 `board_pinmap_init()` 之间片选引脚浮空：现电路光耦 LED 灭、输出被 10K 下拉摁低
  = 8 路片选全部有效（共享 MISO 总线争用，台架只贴一片故隐身）。改版换 CS 隔离器时
  必须选默认输出高的型号（非 F 后缀），掉电/复位窗口自动保持不选中。
- 板级通道数统一在 `board/inc/board_config.h` 定义（`BOARD_CHANNEL_COUNT`；SKU 变体在 `defineList` 中预定义它，取值 1..8，未定义则默认全部板位）；它是“已装配通道数”的唯一名字，板级与应用代码都直接使用它。

### 固定新板引脚映射

- 硬件固定使用新板，全部 target 均编译同一组新板引脚。旧板硬件已停用，其 COM/CV/nCS 定义仅在 `board/src/board_pinmap.c` 的 `#if 0` 块中留档，不参与构建。
- `board_pinmap`（`board/inc/board_pinmap.h`、`board/src/board_pinmap.c`）定义 COM/CV/nCS 与地址拨码输入引脚绑定及对应标签字符串；`board_pinmap_init()` 在 `wk_gpio_config()` 后使能 GPIOA/B/C/F 时钟，将新板 COM/CV 复位为低电平、nCS 置高电平（推挽输出、MODERATE、无上下拉），地址拨码输入配置为无上下拉输入。`board/vendor_wk/` 生成代码只保留 I2C_SDA/SCL 与 USART_DE 初始化，不再包含 COM/CV/nCS/SW_ADDR 引脚宏，也不再使能 GPIOB/C/F 时钟。
- 新板引脚（通道号 0 基，格式 COM / CV / nCS）：

| 通道 | COM / CV / nCS |
| --- | --- |
| 0 | PB3 / PB5 / PB6 |
| 1 | PC15 / PF0 / PC14 |
| 2 | PB11 / PF7 / PF6 |
| 3 | PA12 / PA8 / PB15 |
| 4 | PB14 / PB13 / PB12 |
| 5 | PB10 / PB2 / PB1 |
| 6 | PB0 / PA4 / PA3 |
| 7 | PF1 / PA15 / PB4 |

- 共用引脚：I2C_SDA=PA1、I2C_SCL=PA2、USART_DE=PA11、USART_TX=PA9、USART_RX=PA10、SPI1 SCK/MISO/MOSI=PA5/PA6/PA7、地址拨码输入 PC13/PB8/PB7、SWD PA13/PA14。

### 地址拨码

- 三路输入为 `SW_ADDR1=PC13`、`SW_ADDR2=PB8`、`SW_ADDR3=PB7`，分别对应拨码码的 bit0、bit1、bit2。每路有外部 4.7 kΩ 上拉到 3V3，并有 100 nF 对地滤波；MCU 侧配置为 `GPIO_MODE_INPUT`、`GPIO_PULL_NONE`，不使用内部上下拉。
- 拨码闭合（ON）时 GPIO 读低电平，板级软件将其换算为逻辑 1；拨码码为 `bit0 + 2×bit1 + 4×bit2`，范围 0..7。断开时实际引脚电平为 1、逻辑位为 0。
- `board_pinmap` 是地址拨码引脚绑定与标签字符串的唯一定义处，并提供绑定与实际电平访问接口。
  `dip_switch_board` 只做驱动适配：`ctor()` 填充 `read_pin` 端口并构造固定 3 路对象，不读 GPIO、
  不校验绑定；`get_device()` 返回驱动对象。需要码时调用方直接 `dip_switch_read()`，适配器不缓存。
  `board_pinmap_init()` 只配置输入；RC 稳定等待由调用方负责，构造本身不延时去抖。
- 生产 `board_init()` 在 `i2c_soft_probe` 之后、`analog_input_board_ctor_all()` 之前调用
  `dip_switch_board_ctor()`，失败记录 `elog_error`；末尾 `wk_delay_ms(TMP75_SETTLE_WAIT_MS)`
  （300 ms）让 TMP75 稳定，也覆盖拨码 RC（τ=4.7 kΩ×100 nF=0.47 ms），无需额外 5 ms。
  随后 `main()` 调用 `dip_switch_read()` 一次，把 `dip_code` 传入 `modbus_ao_ctor()`，早于 AO 启动。
- `board_test` 的 `bt_idle_all()` 没有 TMP75 的 300 ms 等待，使用文件内局部常量
  `BT_DIP_SETTLE_WAIT_MS` 等待 5 ms（约 10.6τ），为 `addr` 实时诊断采样等 RC 稳定，
  再调用 `dip_switch_board_ctor()`；驱动构造不读 GPIO、不锁存。`addr` 直接调用
  `dip_switch_read(dip_switch_board_get_device(), &raw)`，逐路实际电平使用
  `board_pinmap_addr_switch_level(index)`，不进行低有效换算或锁存。

### I2C 软总线

- PA1 = SDA，PA2 = SCL，开漏输出、初始置高、`GPIO_PULL_NONE`，依赖外部上拉；不使用硬件 I2C。
- 半周期按实例配置：`i2c_soft_config_t.half_period_us`，本板填 `0`，解析为默认 5 µs（名义 100 kHz 以内，标准模式最稳）。库不校验下限，低于 5 µs 即离开标准模式。
- 位延时用 `wk_delay_us()`，基于 TMR6 轮询计数，可在关中断下工作。
- 临界区用 `board_critical_enter/exit`，与 QP 共享同一个嵌套计数；库只做逐边沿 5–20 µs 的屏蔽，不包整事务。
- 仅任务上下文，禁止 ISR；单实例非线程安全，调用方负责串行。
- `i2c_soft_board_init()` 失败只记录日志、不阻塞启动；`i2c_soft_init()` 成功后才能发起事务。

### TMP75

- 单片 TMP75，地址 0x48（A2–A0 接地），ALERT 未接，不处理。
- 按上电默认配置运行：9-bit 分辨率、连续转换、比较器模式，实际步进 0.5 °C（冷端补偿已接受该量化），应用层不写配置寄存器。首次转换完成前的读数是上电 0 °C 假值；板级契约：`board_init()` 末尾显式等待 `TMP75_SETTLE_WAIT_MS`（300 ms，覆盖 12-bit 最坏转换时间，不依赖 SIG24131 的 43 ms 等待），返回时 TMP75 至少已完成一次转换（首读不会读到上电 0 °C 假值）。将来需要更高分辨率时在板级初始化调用 `tmp75_write_config()`，写后延时 ≥ `tmp75_conversion_time_ms()` 再返回。
- 启动时只对 0x48 做一次 `i2c_soft_probe()`：NACK 只说明地址/接线问题，不表示温度可读。
- 读取方式：`tmp75_board_get_device()` 取设备对象，再调用 `tmp75_read_temperature()`。
- 板级 `transfer` 把所有 I2C 失败统一映射为 `TMP75_ERR_IO`；启动 probe 直接调用 `i2c_soft_probe()` 以保留原始状态码。

### 模拟输入

- 4-20 mA 采样电阻 200 Ω。
- 电压/电流前端衰减比 5:1。
- TC / 4-20 mA / 0-10 V 参考选择内部 2.5 V 基准（`reference=SIG24131_REF_INTERNAL_2V5`，`internal_reference_enable=0` 保持 REF_EN 关闭、不驱动 REFP 节点）；PT100 采用 1650 Ω 参考电阻和 500 uA 激励电流。
- 热电偶增益 32，4-20 mA 增益 2，0-10 V 增益 1，PT100 增益 8。
- 测量换算链：滤波码值 → 未校准前端物理量 M（TC mV 不含冷端补偿、PT100 ohm、
  4-20 mA mA、0-10 V V）→ `M' = M*k + b` 工厂校正 → 传感器/量程换算 → 用户 gain/offset。
  `analog_input_convert()` 是 raw code → 工程量的唯一入口，`context.gain/offset` 承载工厂 k/b，
  恒等为 1/0；纯数学 helper 位于 `analog_input_convert.h`，不访问对象/config/ops，也不施加用户校准。
  AoChannel 在接口返回后施加用户 gain/offset 并检查有限；M 由 `analog_input_convert_frontend()`
  单独计算。任一步失败由 AoChannel 发布状态 8 与规范 NaN。断线检测、configure 的原始码路径不受 k/b 影响。
- 热电偶与 PT100 共用差分对 AIN5/AIN4；4-20 mA 与 0-10 V 使用 AIN0/AVSS。
- CV/COM 电平按输入类型切换（实际引脚由 `board_pinmap` 固定为新板映射）：
  - PT100：COM=0，CV=0
  - 0-10 V：COM=1，CV=0
  - 4-20 mA：COM=1，CV=1
  - 热电偶：COM=1，CV=0
- 默认采样率 10 Hz；配置后需要 2 个转换周期稳定。
- 本板采样率上限 100 Hz（`ANALOG_INPUT_BOARD_MAX_SAMPLE_RATE_MILLIHZ`，即 `ANALOG_INPUT_BOARD_RATE_100_HZ`）：SIG24131 本身可到 9.6 kHz，但前端切换、8 通道轮询和遥测链路都按 100 Hz 设计，更高速率由 `analog_input_configure()` 返回 `ANALOG_INPUT_ERR_UNSUPPORTED`。
- 速率单位 mHz，可用档位 2.5 Hz 至 100 Hz，见 `ANALOG_INPUT_BOARD_RATE_*`。
- 热电偶断线检测使用 burnout 电流（bcs=1）、打开 vbias（vbias=1）并切到 GAIN_16：vbias 提供低阻偏置，GAIN_16 放大开路差模使检测等待 150 ms 时已在 ADC 端饱和；vbias=0 虽能让差模饱和到电源轨，但 burnout 小电流充输入电容太慢。

#### PT100 断线检测（单端共模指纹 v2，2026-12-18 台架定案）

- 旧"测量参考电阻压降"方案废弃：厂家确认 SIG24131 测不了参考端电压（读数 2.496 V 为假值）；旧比例阈值函数与相关常量已清除。
- 新方案为两发单端对地采样：reference 选择内部 2.5 V、gain=1、BUF=1（`input_buffer_enable=1`）、IDAC 500 µA×2 与 fast_startup 继承测量配置。P 相对地 `mux_p=AIN5/mux_n=AVSS`，N 相对地 `mux_p=AIN4/mux_n=AVSS`；所有输入类型 REF_EN=0（`internal_reference_enable=0`，不驱动 REFP 节点，台架实测验证可用，以台架为准）。
- 台架配置锚（检测相固定 100 Hz）：cfg0=`0x04868B`（BUF=1）；P 相 cfg1=`0x200C5B`；N 相 cfg1=`0x200C4B`；TC 断线 cfg0=`0x0C8800`（fast_startup+vbias+buf+burnout；bit16 REF_EN=0）、cfg1=`0x240C54`（GAIN_16）。
- 实测码指纹（健康 400 Ω；BUF=0 台架锚，BUF=1 配置已上板确认）：P=`0x61FBA2`（1.9137 V）、N=`0x53F42B`（1.6397 V）；断 AIN_P：P=`0x7FFFFF`（正饱和）、N≈0.82 V（`0x29FCCF`）；断 AIN_N 对称；断 AIN_REF（回流，含 P+N / P+REF / N+REF / 三线全断）：两脚均 `0x7FFFFF`；元件本体烧断≈断 P。
- 判据是每脚"饱和/未饱和"二值。阈值是精确 2.2 V（码 `0x70A3D7`，约 7381975），接近健康最坏 `0x61FBA2`（1.914 V）与满量程 `0x7FFFFF`（2.5 V）两端点的中值（真中点 `0x70FDD0`≈2.2069 V）（`analog_input_board.c` 的 `rtd_wire_saturated()`）；禁止使用 `0x600000`（1.875 V，低于健康读数会误判）。
- 四态映射（细分对外状态码）：都不饱和→NORMAL；仅 P 饱和→BROKEN_LEAD_P（状态 3）；仅 N 饱和→BROKEN_LEAD_N（状态 4）；两脚都饱和→BROKEN_RETURN（状态 5，含多线全断）。泛型 BROKEN_LEAD 兜底映射状态 3；PT100 泛型 BROKEN 映射状态 7（硬件错误）。
- 检测分 P/N 两相非阻塞推进：`enable_break_detection()` 写 P 相并返回建立延迟；`check_wire_break()` 第一次读 P 相、写 N 相并返回 `ANALOG_INPUT_PENDING`+`wait_ms`，到期第二次读 N 相并返回最终结果；`disable_break_detection()` 写回测量配置。应用层确认断线时不调用 disable、留在检测态 Broken（Detecting 超状态的锁存子状态）并每 1 s 重检（Broken 到期转 Checking，由 Checking entry 再次 `enable_break_detection` 开始新一轮，PT100 回 P 相、TC 重写检测配置）；恢复健康或检查错误时才 disable 回测量（检查错误先复位 `wire=NORMAL`，disable 成功回测量、失败直接降级 Unconfigured，不经 `DETECT_ABORT_SIG`；见 `docs/ao/channel_ao.md`）。TC/PT100 检测相统一固定 100 Hz（100000 mHz，DR 码 `0x0C`），不再随通道速率。PT100 P/N 两相各按 2 转换建立，每相 settle=20 ms，检测相窗口恒约 40 ms（P/N 两相各 20 ms，不再随通道速率）；TC 检测相固定等待 150 ms（`ANALOG_INPUT_BOARD_TC_BREAK_SETTLE_MS`，GAIN_16 下约 73 ms 即饱和，150 ms 为实测收紧后的保守值；100 Hz 数据率可保留）。`disable` 后恢复测量按通道原速率再等 2 个转换周期（默认 10 Hz 为 200 ms），故从进入检测（或重检恢复）到首个测量值：PT100 = 40 ms + 通道 settle、TC = 150 ms + 通道 settle（通道 100 Hz 时 60/170 ms，默认 10 Hz 时 240/350 ms）。
- 板上确认（2026-12-18）：TC 断线 GAIN_16 方案两发确认（开路饱和 `0x7FFFFF`→BROKEN，短接 `0x01E0EB`→NORMAL，阈值 `0x500000`）；PT100 100 Hz 检测相与 BUF=1 配置经 burnout 测试确认（全开两相饱和 `0x7FFFFF`→BROKEN_RETURN）。历史 vbias=0 饱和太慢、vbias=1＋单位增益稳态 1.685 V 但 τ≈0.75 s 太慢，加等待不可行。
- 失败语义 v3：configure/enable/check 写 N 相/disable 的配置写失败为 fail-stop——`mark_unconfigured()` + phase=IDLE + 返回错误（CONF0 成/CONF1 败无回滚，必须全量 configure 重写）；AO 发布状态 7 并发布 `CFG_APPLIED_SIG {applied=0}` 后降级 Unconfigured，等上位机同值重写重试。check 读原始码失败不改配置，仅 phase=IDLE 并返回错误（AO 发布 7 后调用 disable 写回测量，成功则进 Settling 本轮放弃、下窗口再检，失败则降级 Unconfigured）。
- 热电偶开路（burnout）机理与判据（2026-12-18 台架实测＋板上两发确认）：检测配置为 vbias=1＋burnout（bcs=1）＋GAIN_16，cfg0=`0x0C8800`（bit19 vbias、bit18 fast_startup、bit15 buf、bit11 burnout；bit16 REF_EN=0），cfg1=`0x240C54`（100 Hz、gain=16、reference 选择内部 2.5 V、AIN5/AIN4）。vbias=1 偏置下开路差模稳态≈1.685 V（AIN_P≈3.3 V、AIN_N≈1.625 V），但充电 τ≈0.75 s、自然稳需 2 s+；200 ms 时仅≈0.394 V 仍在爬升，经 GAIN_16 放大后顶满量程、饱和 `0x7FFFFF`（约 73 ms 即达饱和输入 0.156 V），高于阈值 `0x500000`（等效 ADC 输出 1.5625 V／输入 97.66 mV，码=97.66 mV×16/2.5 V×2^23）判 BROKEN。接通热电偶时回路信号为 mV 级（K 型满量程 EMF≈54.9 mV → 输出≈0.878 V → 码≈0x2CF6xx），距阈值 1.78×；AIN_P/AIN_N 短接（模拟健康）实测 raw=`0x01E0EB`（等效输入 2.29 mV，burnout 电流×约 1 kΩ 短接电阻）。阈值到饱和码 1.6×，位于健康上限与开路饱和锚之间，两侧余量充足。gain>2 时器件忽略 BUF 位并强制开启输入缓冲（驱动校验掩码 BUF，实测无害），`input_buffer_enable=1` 的语义保留。历史：vbias=0 虽能饱和但 burnout 小电流充输入电容太慢（20/200 ms 均未到轨）；vbias=1＋单位增益稳态 1.685 V 但 τ≈0.75 s，加等待不可行，故改为 GAIN_16。设计边界：高阻或半断等非理想开路不保证判出。

### Modbus RTU

- USART1：TX PA9，RX PA10，9600 8N1。核心侧波特率单源：`BOARD_MODBUS_BAUDRATE`（`board_config.h`，`modbus_slave_board.c` 消费，T3.5 与 TX 看门狗由此推导）；`wk_usart.c` 的生成初始化字面量须与其保持一致。
- RS485 DE：PA11，高电平驱动总线。
- T3.5 / TX 看门狗：TMR14。
- RX/TX 缓冲区各 256 B。
- USART1 与 TMR14 共用优先级 5，不能互相抢占。
- 板级只拥有一个从站实例，并提供平台半配置（`modbus_slave_board_config()`：
  端口表、收发缓冲、波特率）；callbacks/identity 由 AoModbus 在 `modbus_ao_ctor()` 构造时补齐，
  板级不参与从站核心组装。
  `dip_switch_board` 只提供驱动对象；组合根采样拨码并以 `dip_code` 注入 AoModbus，AO 不访问 GPIO。
- 应用必须把 `on_frame_received` 事件接到 `modbus_slave_advance()`，并在自己的上下文中调用。
- 从站地址由 `callbacks.address` 提供，核心不保存地址。最终线上地址 = `dev/addr` 基址 +
  组合根上电采样并锁存的拨码码：基址范围 1..240（出厂默认 1），拨码码范围 0..7，因此最终地址
  始终为 1..247。寄存器 80 与 KV 保存的都是基址；基址写入成功后的本帧仍按旧地址应答，
  后续帧使用新基址。
- `callbacks.address` 在库通过帧长度与 CRC 校验后、于 `advance()` 内询问且不缓存。本产品直接用
  AoModbus 保存的构造时注入 `dip_code` 与当前基址相加，不访问 GPIO。`main()` 每次上电调用
  `dip_switch_read()` 一次并传入 `dip_code`；运行中拨动拨码不改变线上地址，必须复位或重新上电
  重新采样。读取失败按码 0，线上地址退化为仅使用基址；若镜像基址非法，则退化为 1。
  该回退不写存储、不置 b2/b3，故障位不一定能指示，但会造成用户可见的线上地址变化。
  合法基址 1..240 与 `dip_code` 0..7 由构造契约和驱动固定 3 路位宽保证。
- 升级迁移提醒：旧固件线上地址就是基址，新固件 = 基址 + 上电采样并锁存的拨码码。已部署设备若
  拨码非 0，升级后线上地址会整体偏移（例如基址 200、拨码 3，旧地址 200、新地址 203）；即使
  新地址合法也不会置 b2/b3。升级前需同步更新上位机地址配置，这与 `dev/addr` 旧值 241..247
  导致的加载失败不同。
- 保持寄存器映射不兼容变更：旧布局 CHn 配置基址 `16*(n-1)`、设备 128、解锁 129、校准 130..257；
  新布局 CHn 配置基址 `10*(n-1)`（配置区 0..79 连续）、设备 80、解锁 81、校准 82..209。旧上位机
  与产线脚本必须同步更新整张寄存器映射：按旧地址读 CH2 及以后会静默落到新布局的其他字段而非
  返回异常，按旧地址写可能改错配置。详见 `docs/manual/modbus_registers.md` 的升级迁移说明。
- 出厂两点校准仅用于生产焊接后/返修后的工位：寄存器 81 默认锁定，读 0/1，连续两个固定魔数的
  单寄存器写序列解锁，复位自动锁定，无自动超时或显式重新锁定命令。保持寄存器 82..209 为
  每通道四槽 k/b；输入寄存器 0..26 不变，27..42 为未校准 M。**锁定只限制校准区 82..209 的
  写入，不限制读**：未解锁时写入范围触及 82..209 整帧返回 EX 02，读取始终放行。FC03 读
  0..209 与 FC04 读 0..42 完全放开跨跨度（可跨配置/设备/解锁/校准边界、系统区到前端区及各
  前端块），锁定下同样放行，仅越界与未装配区返回 EX 02。
  系数写需解锁后在单通道 16 寄存器块内按连续子区间写入（FC06/FC16、任意起点），
  候选四槽系数全部合法、保存并回读成功才更新维护镜像，不立即重配通道；
  CONFIG_SET 固定携带本次启动 active cal，普通改配和同值重试不会使新系数提前生效，复位/重新上电
  后才使用新值。故障字 b2 包含校准缺键、CRC 坏键及可读记录损坏；产品开发阶段不做旧存储
  自动迁移或回填。
  寄存器细节与升级说明见 `docs/manual/modbus_registers.md`。
- 临界区使用 board 的可嵌套中断屏蔽，与 QP 的 QF 临界区共享同一个嵌套计数。

## QP 移植

- `board.c` 提供强定义的 `QF_crit_entry_()` / `QF_crit_exit_()`，覆盖 `qv_port.c` 的弱实现。
- 临界区使用 `board_critical_enter()` / `board_critical_exit()`，通过 `board_crit_nest` 支持嵌套。
- 最外层进入要求中断已开启，嵌套进入要求中断已屏蔽；违规调用 `board_crit_error_()`，错误码 110/111。
- 同一嵌套计数同时服务于 QP、Modbus 和板级模块。

## 断言

- 项目统一使用 QP 的 `Q_ASSERT()` / `Q_onError()`。
- `Q_onError()` 直接通过 `SEGGER_RTT_Write()` 输出，不经过 stdio 或 EasyLogger，可用于中断上下文。
- FlashDB 的 `FDB_ASSERT()` 桥接到 `Q_onError("FlashDB", __LINE__)`；`Q_UNSAFE` 时编译为空操作。
- EasyLogger 的 `ELOG_ASSERT` 通过 `elog_assert_set_hook()` 桥接到 `Q_onError("EasyLogger", line)`。
- FAL 内部 `assert` 当前由 `fal_def.h` 定义为空操作（`FAL_DEBUG = 0`）。

## 第三方与生成代码

以下目录保留其原始版权/许可证和生成注释，不做注释清理：

- `board/ports/qp/`：QP 移植与配置模板
- `board/vendor_wk/`：WorkBench 生成代码
- `.pack/`：MCU 器件包

## 构建

- IDE：EIDE
- 构建目标：`prod`（生产固件）、`board_test`（驱动测试固件）、`app_test`（应用层逐 AO 隔离测试固件）；硬件固定使用新板映射，用 EIDE 切换 target 后构建/烧录，不手改 `excludeList`
- 编译器：ARMCLANG 6，C99；`prod` 与 `board_test` 使用 `-O1`，`app_test` 使用 `-Oz`（EIDE `level-image-size`）；`-O0` 下完整 QP 运行时与 FlashDB KV 层会超出 60 KB Flash（实时 ROM/RAM 占用与余量以链接器输出为准，本文不再维护基线数字；纯逻辑语义由宿主 gcc 测试守护）
- 运行库：microlib
- 调试构建定义：`AT32F421C8T7`（`app_test` 另定义 `APP_TEST`）；板级代码固定使用新板引脚映射
- include 顺序要求：`board/ports/easylogger` 必须早于 `../middleware/EasyLogger/easylogger/inc`
- 参数分区使用 Flash 尾部 4 KB，下载时**禁止全片擦除**：全片擦除会被设备当作崭新空片（默认表物化，工厂校准默认 identity；若键缺失或损坏则置 b2），已固化的配置与校准参数将不可恢复——校准参数必须由上位机留档，以便误擦后重新下发
