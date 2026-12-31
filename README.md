# analog_collection_08ch_rtu

8 通道模拟量输入 RTU 固件（4-20 mA、0-10 V、PT100、热电偶），目标 MCU 为 AT32F421C8T7
（Cortex-M4，120 MHz，64 KB Flash，16 KB SRAM，固件链接区 60 KB）。C99、armclang（AC6）、
microlib、QP/C 8.1.3（QV 协作内核）。

本文是板级、构建与硬件参考。应用层设计见 `docs/qp-application-design.md`，各活动对象见
`docs/ao/*.md`，纯模块契约见 `docs/component/*.md`，寄存器手册见
`docs/manual/modbus_registers.md`，板上测试手册见 `board_test/README.md`。

## 目录与构建目标

```text
app/                    组合根、活动对象（一 AO 一对 *_ao.h/.c）、共享词汇 app.h 与纯模块
board/inc, board/src    板级硬件、引脚映射与板级设备适配
board/ports/            SEGGER RTT、EasyLogger、FlashDB/FAL、QP 移植层
board/vendor_wk/        AT32 WorkBench 生成的外设初始化代码
tests/                  宿主纯逻辑测试装置（tests/run_host_tests.ps1 纳管）
board_test/             板上驱动层测试固件（RTT 命令树六用例 + 主菜单 addr 诊断）
```

- `app/`：`main.c`（组合根与事件池容量）、`app.h`（通道模型、信号、事件载荷）、活动对象
  `channel_ao`/`cold_junction_ao`/`modbus_ao`，纯逻辑模块 `reg_map`（读取编码、写定位、
  候选合并）、`channel_rules`（配置校验+归一化、基址校验、工厂系数恒等/限幅）、
  `channel_filter`（码值中值+EMA 滤波），以及持久化模块 `param_store`（唯一包含 `flashdb.h`
  的生产编译单元，持有 `fdb_kvdb` 单实例、KV schema/默认表与读写回读验证）。
- `tests/`：6 个宿主纯逻辑可执行（`-Suite fast|full`，默认 `fast`，当前两层等价）：
  `test_reg_map`、`test_config_validate`、`test_channel_cal`、`test_analog_input_convert`、
  `test_channel_filter`、`test_channel_filter_disabled`。只链接纯逻辑源码，不链接 QP/C 或
  FlashDB；不在 EIDE 构建内，不影响 ROM/RAM，也不能说明目标板时序。
- `board_test/`：驱动层 RTT 命令树固件，不链接 `app/`、QP、EasyLogger 与 FlashDB。
- EIDE 固定两个 target：`prod`（生产固件）与 `board_test`（板级测试固件），宏与编译集在
  `.eide/eide.yml` 显式定义；硬件固定新板引脚映射，通过 EIDE 切换 target，不手工改
  `excludeList`。

## 构建与烧录

- 唯一构建系统 EIDE（VS Code 任务 `build`/`rebuild`/`clean`/`flash`/`build and flash`，
  或项目 uid `2b2c107904df4cdb1e97e57d6947db29` 的 EIDE MCP 工具）。
- ARMCLANG 6，C99，microlib；两个 target 都用 `-O1`（`-O0` 下完整 QP 运行时加 FlashDB KV
  层会超过 60 KB Flash）。实时 ROM/RAM 占用与余量以链接器输出为准。
- 两个 target 的 `defineList` 都定义 `AT32F421C8T7`，默认均不定义 `BOARD_CHANNEL_COUNT`
  （即全部 8 个板位）。SKU 变体在 `defineList` 中定义 `BOARD_CHANNEL_COUNT=N`（1..8），由
  `board/inc/board_config.h` 校验。
- include 顺序：`board/ports/easylogger` 必须排在
  `../middleware/EasyLogger/easylogger/inc` 之前，否则模板 `elog_cfg.h` 遮蔽板级配置。
- 烧录**禁止整片擦除**：最后 4 KB（`0x0800F000..0x0800FFFF`）是 `fdb_kvdb` 参数分区，
  固件 ROM 只链接到 `0x08000000..0x0800EFFF`（60 KB）；整片擦除会清掉已固化配置与工厂
  校准系数，校准系数须由上位机留档。

## 启动顺序

```c
log_init();     /* RTT + EasyLogger，必须先于 board_init() */
board_init();   /* 板级硬件与驱动对象；末尾等待 TMP75 与拨码 RC 稳定 */
```

`board_init()` 依次执行：

1. 120 MHz 时钟树、Flash 等待周期、外设时钟门控；
2. TMR6 1 MHz 时基（`wk_delay_us/ms` 与 SIG24131 复位等待依赖它）；
3. `wk_gpio_config()`（I2C_SDA/SCL 与 USART_DE）与 `board_pinmap_init()`（GPIOA/B/C/F
   时钟、COM/CV 低、nCS 高、地址拨码输入）；
4. USART1、SPI1、TMR14 初始化；
5. SIG24131 全部设备对象构造与上电复位（共享一次 43 ms 等待）；
6. 软 I2C 构造与初始化、TMP75 构造与 0x48 探测；
7. `dip_switch_board_ctor()` 构造地址拨码驱动对象（不读 GPIO、不锁存，失败记日志）；
8. `analog_input_board_ctor_all()`；
9. `wk_delay_ms(TMP75_SETTLE_WAIT_MS)` 等待 300 ms（覆盖 TMP75 首次转换与拨码 RC）。

返回后 `main()` 调用 `dip_switch_read()` 一次，把 0..7 的 `dip_code`（失败为 0）传给
`modbus_ao_ctor()`；运行期不再采样拨码。参数数据库由 `modbus_ao_ctor()` 经
`param_store_open()` 打开（`fdb_kvdb_init()` 内部自行调用 `fal_init()`），时点仍在
`QActive_start()`/`QF_run()` 之前。SysTick（1 ms）与 NVIC 优先级在 `QF_onStartup()` 配置，
不在 `board_init()` 内。日志必须先于 `board_init()` 初始化，否则其中的 `elog_error()`
诊断会丢失。

## 日志链路

```text
elog_* / FDB_PRINT / printf -> EasyLogger -> SEGGER_RTT_Write(0, ...) -> RTT Viewer
```

- RTT up channel 0，1 KB 缓冲，`SEGGER_RTT_MODE_NO_BLOCK_SKIP`；缓冲区不足整行丢弃，没有
  RTT 主机读取时日志不能作为唯一证据。`printf` 经 `fputc()` 逐字节重定向到 RTT 仅作兜底。
- EasyLogger：行缓冲 256 B，输出级别 `ELOG_LVL_DEBUG`，格式 `LVL | TAG`，不开异步、缓冲与
  颜色；`elog_cfg.h` 保持 `ELOG_FMT_USING_*` 未定义（省约 0.86 KB ROM）。
- 标签：`modbus_ao`（`param_store` 沿用）、`board`、`channel_ao`、`cold_junction_ao`；
  格式串一律英文 ASCII，RTT Viewer 以 Latin-1 显示。
- 生产固件只输出 L1 关键事件，严禁在采样路径输出采样值、滤波中间量或统计窗等观测日志；
  具体日志点见 `docs/ao/*.md`。中断上下文不得打日志（`elog_port_output_lock/unlock`
  为空）。FlashDB 的 `FDB_PRINT` 转到 `elog_raw()`，一条日志可能拆成多次 RTT 写入；FAL
  自带 ANSI 转义。

## FlashDB / FAL

- 片内 Flash 64 KB、1 KB 扇区，支持字节编程。参数分区 `fdb_kvdb` 位于
  `0x0800F000..0x0800FFFF`（偏移 60 KB、长度 4 KB），分区名源为 `board_config.h` 的
  `BOARD_PARAM_PARTITION`（`fal_cfg.h` 与 `param_store_open()` 共用）。
- FAL 设备 `at32f421_onchip`：`blk_size = 1024`，`write_gran = FDB_WRITE_GRAN`；静态分区表
  与缓存（`FAL_PART_HAS_TABLE_CFG`，不依赖 malloc）。端口做溢出安全范围检查，擦除要求
  offset/size 按 1 KB 对齐，写逐字节 `flash_byte_program()` 并回读校验。
- FlashDB：`FDB_USING_KVDB`、`FDB_USING_FAL_MODE`、`FDB_WRITE_GRAN = 8`（唯一来源，分叉
  会静默破坏 KV 布局）；`FDB_KV_AUTO_UPDATE` 关闭（防静默补键掩盖损坏）；
  `FDB_DEBUG_ENABLE` 当前打开。
- KV 键（`param_defaults` 共 17 行）：`cfg/ch0..7`（`ch_config_t` 本体 20 B）、`dev/addr`
  （u16 基址，默认 1）、`cal/ch0..7`（32 B `ch_cal_t`，无头/版本字段）。`cal` 与
  `cfg`/`dev` 同表并预写 identity；键名由 `BOARD_POSITIONS` 展开，少通道 SKU 保持 8 位置
  布局。`cfg_ok_mask`/`cal_ok_mask` bit ch=1 表示已固化且可用，加载失败清位；缺键、CRC
  坏键及可读损坏均回退 identity 并置 b2（`cal_ok_mask` 位为 0 是 b2 校准来源）。FlashDB
  无法区分 CRC 坏键与真正缺键，二者同走不可查找路径。详见 `docs/ao/modbus_ao.md`。

## 板级资源

### 时钟与中断

- 系统时钟 120 MHz；SysTick 1 ms、优先级 15；USART1 与 TMR14 抢占优先级均为 5，彼此不得
  互相抢占。TMR6 为 1 MHz 时基（`wk_delay_us/ms`、软 I2C 位延时）；TMR14 10 us/tick，16
  位周期覆盖 T3.5 与 9600 baud TX 看门狗。

### SIG24131

- 多片 SIG24131 共用 SPI1，每片独立 GPIO 片选；构造时释放片选，上电后统一复位并共享一次
  43 ms 等待。SPI 传输带 10 ms 超时，超时返回 `SIG24131_ERR_IO`。
- 传输时序三处要求：帧前清 RX 残留、帧尾等移位器空闲（BF）再放片选、CS 拉低后 100 µs
  再起首时钟。手册 t8 的 CS 建立仅 50 ns，但芯片侧 CS 边沿实测滞后约 37 µs 且带回弹；根因
  是 CS 路径独走 LTV-247 光电三极管光耦（存储约 25 µs + 10K 下拉被动放电），SPI 三线走
  CMT8042W0 数字隔离器（9 ns），速度差 4 个数量级。100 µs 为盖过回弹的实测值（上板配置
  写+回读压测 51/51 全过），比 200 µs 每帧省 100 µs；若再现滑窗乱码，退回 200 µs。
- 复位到 `board_pinmap_init()` 之间片选浮空：现电路光耦 LED 灭、输出被 10K 下拉为低，8 路
  片选全有效（共享 MISO 争用，单芯片台架不可见）。改版换 CS 隔离器须选默认输出高的型号
  （非 F 后缀），使掉电/复位窗口自动保持不选中。

### 固定新板引脚映射

- 全部 target 使用同一组新板引脚；旧板硬件停用，旧 COM/CV/nCS 定义仅在
  `board/src/board_pinmap.c` 的 `#if 0` 块留档，不参与编译。
- `board_pinmap` 定义 COM/CV/nCS 与地址拨码输入绑定及标签字符串；`board_pinmap_init()`
  在 `wk_gpio_config()` 后使能 GPIOA/B/C/F 时钟，将 COM/CV 置低、nCS 置高（推挽输出、
  MODERATE、无上下拉），地址拨码配置为无上下拉输入。`board/vendor_wk/` 生成代码只保留
  I2C_SDA/SCL 与 USART_DE 初始化，不包含 COM/CV/nCS/SW_ADDR 宏，也不使能 GPIOB/C/F 时钟。
- 通道引脚（通道号 0 基，COM / CV / nCS）：

| 通道 | COM / CV / nCS | 通道 | COM / CV / nCS |
| --- | --- | --- | --- |
| 0 | PB3 / PB5 / PB6 | 4 | PB14 / PB13 / PB12 |
| 1 | PC15 / PF0 / PC14 | 5 | PB10 / PB2 / PB1 |
| 2 | PB11 / PF7 / PF6 | 6 | PB0 / PA4 / PA3 |
| 3 | PA12 / PA8 / PB15 | 7 | PF1 / PA15 / PB4 |

- 共用引脚：I2C_SDA=PA1、I2C_SCL=PA2、USART_DE=PA11、USART_TX=PA9、USART_RX=PA10、
  SPI1 SCK/MISO/MOSI=PA5/PA6/PA7、地址拨码 PC13/PB8/PB7、SWD PA13/PA14。

### 地址拨码

- 三路输入 `SW_ADDR1=PC13`（bit0）、`SW_ADDR2=PB8`（bit1）、`SW_ADDR3=PB7`（bit2）；每路
  外部 4.7 kΩ 上拉到 3V3、100 nF 对地滤波，MCU 侧无上下拉输入。闭合（ON）读低电平并换算
  为逻辑 1；拨码码 = bit0 + 2×bit1 + 4×bit2，范围 0..7。
- `board_pinmap` 是引脚绑定与标签唯一出处；`dip_switch_board` 只做驱动适配：`ctor()` 注入
  `read_pin()` 并构造固定 3 路驱动，不读 GPIO、不校验绑定；`get_device()` 返回驱动对象，
  需要码时调用方直接 `dip_switch_read()`，适配器不缓存。
- `board_pinmap_init()` 只配置输入，RC 稳定等待由调用方负责（τ = 4.7 kΩ × 100 nF =
  0.47 ms）。生产路径在 `i2c_soft_probe()` 后、`analog_input_board_ctor_all()` 前构造驱动，
  末尾 300 ms 等待覆盖拨码 RC，随后 `main()` 采样一次并注入 AoModbus。
- `board_test` 的 `bt_idle_all()` 用局部常量 `BT_DIP_SETTLE_WAIT_MS` 等 5 ms（约 10.6τ）
  再构造驱动；`addr` 实时读取原始码与逐路实际电平（`board_pinmap_addr_switch_level()`），
  不换算低有效或不锁存。

### I2C 软总线

- PA1=SDA、PA2=SCL，开漏输出、初始置高、`GPIO_PULL_NONE`，依赖外部上拉；不使用硬件 I2C。
- 半周期经 `i2c_soft_config_t.half_period_us` 配置，本板填 0（默认 5 µs，名义 100 kHz 以内，
  库不校验下限）。位延时用 `wk_delay_us()`（TMR6 轮询，关中断下可工作）；临界区用
  `board_critical_enter/exit`，与 QP 共享嵌套计数，只按边沿屏蔽 5–20 µs，不包整事务。
- 仅任务上下文、禁止 ISR；单实例非线程安全，调用方负责串行。`i2c_soft_board_init()` 失败
  只记日志不阻塞启动；`i2c_soft_init()` 成功后才能发起事务。

### TMP75

- 单片 TMP75，地址 0x48（A2–A0 接地），ALERT 未接、不处理。按上电默认配置运行（9-bit
  连续转换、比较器模式，步进 0.5 °C），应用层不写配置寄存器。
- `board_init()` 末尾显式等待 `TMP75_SETTLE_WAIT_MS`（300 ms，覆盖 12-bit 最坏转换时间），
  返回时至少完成一次转换，避免首读上电 0 °C 假值。将来提高分辨率属板级职责：写
  `tmp75_write_config()` 后延时 ≥ `tmp75_conversion_time_ms()` 再返回。
- 启动只对 0x48 做一次 `i2c_soft_probe()`；NACK 只说明地址/接线问题，不表示温度可读。
  `tmp75_board_get_device()` 取对象后调用 `tmp75_read_temperature()`。
- 板级 `transfer` 遇 `I2C_SOFT_ERR_BUS` 先恢复总线并重试一次，全部失败统一映射为
  `TMP75_ERR_IO`；启动 probe 直接调用 `i2c_soft_probe()` 以保留原始状态码。

### 模拟输入

- 4-20 mA 采样电阻 200 Ω；电压/电流前端衰减比 5:1；TC/4-20 mA/0-10 V 增益 32/2/1，PT100
  增益 8。热电偶与 PT100 共用差分对 AIN5/AIN4；4-20 mA 与 0-10 V 用 AIN0/AVSS。
- 测量相参考：TC / 4-20 mA / 0-10 V 用内部 2.5 V（`SIG24131_REF_INTERNAL_2V5`）；PT100
  用外部比例式参考（`SIG24131_REF_EXTERNAL`，1650 Ω 参考电阻，500 µA 激励）。断线检测相
  TC 与 PT100 均用内部 2.5 V。所有模式 `internal_reference_enable=0`（REF_EN 关闭，不驱动
  REFP 节点）。
- CV/COM 电平按类型切换（COM/CV）：PT100=0/0、0-10 V=1/0、4-20 mA=1/1、热电偶=1/0。
- 采样率：默认 10 Hz，配置后 2 个转换周期稳定；本板上限 100 Hz
  （`ANALOG_INPUT_BOARD_MAX_SAMPLE_RATE_MILLIHZ`），档位 2.5..100 Hz 见
  `ANALOG_INPUT_BOARD_RATE_*`；超上限由 `analog_input_configure()` 返回
  `ANALOG_INPUT_ERR_UNSUPPORTED`。
- 转换链：滤波码值 → 未校准前端物理量 M（TC mV 不含冷端补偿、PT100 ohm、4-20 mA mA、
  0-10 V V）→ `M' = M*k + b` 工厂校正 → 传感器/量程换算 → 用户 gain/offset。
  `analog_input_convert()` 是 raw code → 工程量唯一入口，`context.gain/offset` 承载工厂
  k/b（恒等 1/0）；AoChannel 返回后施加用户 gain/offset 并检查有限；M 由
  `analog_input_convert_frontend()` 单独计算。任一步失败发布状态 8 与规范 NaN。断线检测
  与 configure 原始码路径不受 k/b 影响。`analog_input_convert.h` 的 helper 只含纯数学，
  不访问对象/config/ops，不施加用户校准。
- 断线检测 API 为三步非阻塞契约：`enable_break_detection(&delay)` →
  `check_wire_break(&wire,&wait)`（`PENDING` 表示已推进一相，按 `wait` 再调；`OK` 返最终
  结果）→ `disable_break_detection(&delay)`。检测相固定 100 Hz（100000 mHz，DR 码 `0x0C`），
  不随通道速率：PT100 P/N 每相 2 转换 settle=20 ms，检测窗约 40 ms；TC 等待 150 ms
  （`ANALOG_INPUT_BOARD_TC_BREAK_SETTLE_MS`）。`disable` 后按通道原速率等 2 转换周期
  （默认 10 Hz 为 200 ms）；应用层先检后测与重检时序见 `docs/ao/channel_ao.md`。

#### PT100 断线检测（P/N 单端饱和判据）

- 两发单端对地采样：检测相内部 2.5 V、gain=1、BUF=1、IDAC 500 µA×2 与 fast_startup 继承
  测量配置；P 相 `mux_p=AIN5/mux_n=AVSS`，N 相 `mux_p=AIN4/mux_n=AVSS`。
- 台架配置锚（检测相 100 Hz）：cfg0=`0x04868B`（BUF=1）；P 相 cfg1=`0x200C5B`；N 相
  cfg1=`0x200C4B`。
- 实测码指纹（健康 400 Ω；BUF=0 台架锚，BUF=1 配置已上板确认）：P=`0x61FBA2`（1.9137 V）、
  N=`0x53F42B`（1.6397 V）；断 AIN_P：P=`0x7FFFFF`（正饱和）、N≈0.82 V（`0x29FCCF`）；
  断 AIN_N 对称；断 AIN_REF（回流，含 P+N/P+REF/N+REF/三线全断）：两脚均 `0x7FFFFF`；
  元件本体烧断≈断 P。
- 判据为每脚“饱和/未饱和”二值，阈值精确 2.2 V（码 `0x70A3D7`，约 7381975），接近健康
  最坏 `0x61FBA2` 与正满量程 `0x7FFFFF`（2.5 V）的中点（真中点 `0x70FDD0`≈2.2069 V）；
  禁止使用 `0x600000`（低于健康读数会误判）。四态映射：都不饱和→NORMAL；仅 P 饱和→
  `BROKEN_LEAD_P`（状态 3）；仅 N 饱和→`BROKEN_LEAD_N`（状态 4）；都饱和→
  `BROKEN_RETURN`（状态 5，含多线全断）；泛型 `BROKEN_LEAD` 兜底状态 3；PT100 泛型
  `BROKEN` 映射状态 7。
- 失败语义：configure/enable/check 写 N 相/disable 的配置写失败为 fail-stop——驱动
  `mark_unconfigured()` + phase=IDLE 并返回错误（CONF0 成功/CONF1 失败不回滚，必须全量
  configure）；check 读原始码失败不改配置，仅 phase=IDLE 并返回错误。

#### 热电偶断线检测（burnout + vbias + GAIN_16）

- 检测配置：vbias=1 + burnout（bcs=1）+ GAIN_16，cfg0=`0x0C8800`（bit19 vbias、bit18
  fast_startup、bit15 buf、bit11 burnout；bit16 REF_EN=0），cfg1=`0x240C54`（100 Hz、
  gain=16、内部 2.5 V、AIN5/AIN4）。
- vbias=1 下开路差模稳态≈1.685 V，充电 τ≈0.75 s；约 73 ms 达饱和输入 0.156 V，经 GAIN_16
  饱和 `0x7FFFFF`。阈值 `0x500000`（等效 ADC 输出 1.5625 V / 输入 97.66 mV，码=97.66 mV×
  16/2.5 V×2^23）判 BROKEN。
- 健康锚：K 型满量程 EMF≈54.9 mV → 输出≈0.878 V → 码≈0x2CF6xx，距阈值 1.78×；
  AIN_P/AIN_N 短接实测 raw=`0x01E0EB`（等效输入 2.29 mV，burnout 电流×约 1 kΩ 短接电阻），
  阈值到饱和码 1.6×。上板两发确认：开路饱和 `0x7FFFFF`→BROKEN，短接 `0x01E0EB`→NORMAL。
- 选型依据：vbias=0 饱和太慢（20/200 ms 均未到轨）；vbias=1 + 单位增益 τ≈0.75 s 太慢，
  故用 GAIN_16。gain>2 时器件忽略 BUF 并强制开启输入缓冲（驱动校验掩码 BUF，实测无害），
  `input_buffer_enable=1` 语义保留。高阻或半断等非理想开路不保证判出。PT100 100 Hz 检测相
  与 BUF=1 配置经 burnout 测试确认（全开两相饱和 `0x7FFFFF`→`BROKEN_RETURN`）。

### Modbus RTU

- USART1：TX PA9，RX PA10，9600 8N1；RS485 DE=PA11（高驱动）；T3.5 与 TX 看门狗用
  TMR14；RX/TX 缓冲各 256 B。核心波特率单源 `BOARD_MODBUS_BAUDRATE`（`board_config.h`，
  `modbus_slave_board.c` 消费）；`wk_usart.c` 初始化字面量须与之一致。
- 板级拥有唯一从站实例并提供平台半配置 `modbus_slave_board_config()`（端口表、收发缓冲、
  波特率）；callbacks 与 identity 由 AoModbus 在 `modbus_ao_ctor()` 补齐。应用必须把
  `on_frame_received` 接到 `modbus_slave_advance()`，并在 AoModbus 上下文调用。
- 线上地址 = 寄存器 80 / KV `dev/addr` 基址（1..240，默认 1）+ 组合根上电采样锁存的 3 位
  拨码码（0..7），范围 1..247；基址与 KV 只保存基址。`callbacks.address` 在帧通过长度与
  CRC 校验后于 `advance()` 内询问且不缓存；基址写入成功后的本帧仍按旧地址应答。运行期
  拨动拨码不生效，必须复位/重新上电；采样失败按码 0（仅用基址，非法基址按 1），不写存储、
  不置 b2/b3，但会造成用户可见的地址变化。地址升级迁移与寄存器映射不兼容变更见
  `docs/manual/modbus_registers.md` §4.5。

## QP 移植与断言

- `board/src/board.c` 提供强定义 `QF_crit_entry_()`/`QF_crit_exit_()`，覆盖
  `board/ports/qp/qv_port.c` 弱实现；`board_critical_enter/exit` 通过 `board_crit_nest`
  支持嵌套，最外层进入要求中断开启、嵌套进入要求已屏蔽，违规调用 `board_crit_error_()`
  （110/111）进入 `Q_onError`。临界区用 PRIMASK 屏蔽全部中断（未启用 `QF_USE_BASEPRI`），
  同一嵌套计数服务 QP、Modbus、软 I2C 与板级模块。
- 断言统一 `Q_ASSERT()`/`Q_onError()`；`Q_onError()` 直接经 `SEGGER_RTT_Write()` 输出，可
  用于中断上下文。FlashDB 的 `FDB_ASSERT()` 桥接 `Q_onError("FlashDB", __LINE__)`
  （`Q_UNSAFE` 时为空操作）；EasyLogger 的 `ELOG_ASSERT` 经 `elog_assert_set_hook()` 桥接
  `Q_onError("EasyLogger", line)`；FAL 内部 `assert` 为空操作（`FAL_DEBUG = 0`）。

## 第三方与生成代码

以下目录保留原始版权/许可证和生成注释，不做注释清理：`board/ports/qp/`（QP 移植与配置
模板）、`board/vendor_wk/`（AT32 WorkBench 生成代码，由 `vendor_wk.ATWP` 驱动）、`.pack/`
（AT32F421 器件包）。
