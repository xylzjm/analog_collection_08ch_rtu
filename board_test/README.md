# board_test 板上驱动测试固件

`board_test` 是 EIDE 独立 target，入口 `board_test/main.c`，全部板级驱动用例编译进同一镜像：
经 SEGGER RTT 通道 0 命令行逐项测试，无需为每个驱动切换入口重烧。不链接 `app/`、QP、
EasyLogger 与 FlashDB；驱动逻辑复用 `board/` 与 `../library`，仅由
`board_test/board_test_support.c` 提供最小板级支撑（1 ms SysTick、板级临界区符号、SPI1
外设/引脚复位）。运行期输出全为英文 ASCII。

初始化：RTT → 系统/外设时钟 → TMR6 时基 → 1 ms SysTick → 板级 GPIO 空闲态（`board_pinmap_init()`
与引脚复位）→ `BT_DIP_SETTLE_WAIT_MS` 5 ms（约 10.6τ，供 `addr` 实时采样等拨码 RC；本固件
无 TMP75 的 300 ms 等待）→ `dip_switch_board_ctor()`（只填充端口并构造 3 路对象，不读
GPIO、不锁存）。

## 主菜单命令

```text
help                         列出主菜单命令
addr                         实时读取地址拨码引脚电平与原始码
spi_test                     进入 SPI1 总线层测试
i2c_test                     进入软件 I2C 总线测试
rs485_test                   进入 USART1 RS485 帧收发测试
tmp75_test                   进入 TMP75 温度测试
sig24131_test                进入 SIG24131 驱动层测试
analog_input_function_test   进入模拟输入功能层测试
```

子上下文约定：`help` 打印用例子命令与参数；`back` 退出并执行 teardown（片选拉高、外设反
初始化、引脚恢复空闲）；未知命令输出 `unknown command: ... (type help)`，参数错误输出
`bad arguments (type help)`；行缓冲 128 字节，仅接受 CR/LF 结尾完整行，超长行整体丢弃并
报错（空行忽略）。

通用约定：

- 通道号 0 基，范围 `0 .. BOARD_CHANNEL_COUNT-1`（默认 8 板位）。
- 十六进制字节流为偶数个 hex 字符（如 `01A5` = `01 A5`）；数值参数接受十进制或 `0x` 前缀
  十六进制（`i2c_test probe`、`spi_test` 频率档等）。
- 每用例独立 setup/teardown：setup 复位自身外设与引脚（SPI 相关用例拉高全部片选，
  `sig24131_test`/`analog_input_function_test` 另复位全部 SIG24131 器件；I2C 用例释放
  SDA/SCL 并重新初始化总线）；teardown 在 `run` 结束或 `back` 时执行，用例间不残留外设状态。
- `run` 为自包含流程：清理旧状态 → setup → 执行 → 判读 → teardown；交互式子命令首次执行
  自动 setup，`back` 统一清理。teardown 只复位 MCU 外设与引脚（SPI1 复位、片选高、CV/COM
  低），不回写 SIG24131 寄存器；每次 setup 复位全部器件兜底。仅 `burnout` 的
  `disable_break` 写失败可能短暂遗留检测配置，重进用例即被复位。

## addr —— 地址拨码实时诊断

主菜单直接执行，不进入子上下文。`bt_idle_all()` 重新初始化 GPIO、等 `BT_DIP_SETTLE_WAIT_MS`
5 ms、`dip_switch_board_ctor()`，再 `dip_switch_read(dip_switch_board_get_device(), &raw)`
实时取原始码；每路实际电平用 `board_pinmap_addr_switch_level(index)`，标签来自
`board_pinmap_addr_switch(index)`。闭合（ON）：`level=0`、逻辑 `bit=1`；断开：`level=1`、
`bit=0`。三路全断开输出：

```text
SW_ADDR1 PC13 level=1 bit=0
SW_ADDR2 PB8 level=1 bit=0
SW_ADDR3 PB7 level=1 bit=0
addr: code=0 (live)
```

逐路改变拨码重复 `addr`，`code` 按 `bit0 + 2×bit1 + 4×bit2` 在 0..7 实时变化；读取失败输出
`addr: read failed (...)`。`addr` 只诊断当前引脚、不锁存，不代表生产上电采样锁存，也不能
验证生产固件运行期“拨码不生效”（生产由 `main()` 上电采样一次注入 AoModbus；采样失败按
码 0、仅用基址，非法基址为 1，不置 b2/b3）。

## 6 个用例

### spi_test —— SPI1 总线层

只验证 MCU 侧 SPI1 外设、引脚复用与片选 GPIO 路径，不发送 SIG24131 命令、不解释寄存器
协议。

| 子命令 | 作用 |
| --- | --- |
| `pins` | 打印各片选（CS0..CS7）实际电平及当前 SPI1 模式/分频 |
| `cfg` | 显示当前 SPI1 模式与分频（默认 mode 1、div 2^7 = 937.5 kHz） |
| `cfg <mode> <div>` | 设置模式 0..3 与分频档 0..9（DIV_2..DIV_1024） |
| `cs <ch\|a> <0\|1>` | 设置单路或全部片选并回读实际电平 |
| `xfer <ch> <hex>` | 指定片选上 1..16 字节全双工原始传输，打印 `tx`/`rx` |
| `run [ch]` | 默认通道 0：setup、打印配置、发送 `00 00`、检查片选释放、teardown |

判读：空闲全部 `csN=1`；`cs a 0/1` 回显 `pin=` 应与指令一致，`cs a 1` 恢复全高；`xfer 0
21090000` 可在逻辑分析仪观察 PA5(SCK)/PA7(MOSI) 的 mode 1 波形、片选拉低后延时 100 us 建立
才出首字节时钟，`rx` 为 MISO 回读；`spi timeout` 表示标志等待超时（10 ms）。`run 0` 输出
`spi_test: PASS` 表示传输完成且片选释放，不判断协议内容（应答用 `sig24131_test`）。

### sig24131_test —— SIG24131 驱动层

`sig24131_board` 构造全部通道对象，setup 复位全部器件（统一 43 ms）。固定测试配置：内部
2.5 V 参考（`inter_ref_en=1`）、增益 4、MUX AIN0 对 AVSS、10 Hz，写配置时驱动自动回读校验。
`cfg0`/`cfg1`/`cfg` 为寄存器级原始读写，供台架实验（如 burnout × vbias 四格矩阵）；原始写会
被后续 `write`/`run`/其他用例覆盖，写后立即 `cfg` 读回验证；只读位 CONF0 bit23 与 gain>2
时强制开启的 BUF 位回读可能与写入不同。

| 子命令 | 作用 |
| --- | --- |
| `reset <ch>` | 复位指定通道并等待 `SIG24131_RESET_DELAY_MS`（43 ms） |
| `write <ch>` | 写入测试配置并回读校验，打印读回字段 |
| `readcfg <ch>` | 读取并打印当前配置字段（gain/ref/inter_ref_en/mux/rate） |
| `cfg0 [ch] <hex>` | 原始写 CONF0（24 位 hex，接受 `0x` 前缀或纯 hex，通道默认 0；单参数时该参数是值而非通道，如 `cfg0 5` 写 0x5 到 ch0） |
| `cfg1 [ch] <hex>` | 原始写 CONF1（同 `cfg0`） |
| `cfg [ch]` | 读回并打印 CONF0/CONF1 原始值（`cfg0=0x...... cfg1=0x......`，通道默认 0） |
| `read <ch>` | 读一次转换值，打印有符号十进制与低 24 位十六进制 |
| `samples <ch> [n]` | 连续读 n 个样本（默认 8、最大 32、间隔 100 ms），打印每点、min/max/span 与稳定性 |
| `run [ch]` | 默认通道 0：setup/reset → `write` → 读回 → 等 250 ms → 连续 8 点采样 → teardown |

判读：`write 0` 输出 `write_config: OK` 与 `cfg gain=2 ref=2 inter_ref_en=1 mux_p=0
mux_n=11 rate=0x02`（GAIN_4=2、REF_INTERNAL_2V5=2、MUX_AVSS=11、RATE_10=0x02）；`ERR_IO`
查供电/SPI/片选，`ERR_VERIFY` 为写后回读不一致。`read 0` 打印 `ch0 raw dec=... hex=0x...`；
极端值 0xFFFFFF/0x000000 查接线或 MUX。`samples 0 8` 观察 `min/max/span`，`span <= 4096`
判 `stability: PASS`（阈值在 `sig24131_test.c`）；`run 0` 在读写成功且稳定时 PASS。原始
实验：`write 0` 对应 CONF0=`0x010000`、CONF1=`0x22020B`，CONF0 bit11=burnout（BCS）、
bit19=vbias；先 `cfg 0` 确认基线，再如 `cfg0 0 010000`（vbias off/burnout off）、`090000`
（vbias on/burnout off）、`010800`（vbias off/burnout on）、`090800`（vbias on/burnout on），
随后 `read 0`/`samples 0 8` 记录原始码；`cfg1 0 22020B` 原始写 CONF1；非法 hex 或超过
`0xFFFFFF` 输出 `bad arguments (type help)`。

### i2c_test —— 软件 I2C 总线（PA1=SDA，PA2=SCL）

setup 调 `bt_idle_all()` 恢复引脚空闲态并 `i2c_soft_board_init()`（构造+空闲检查）；teardown
释放 SDA/SCL 为高电平开漏空闲态；扫描范围 `0x08..0x77`。

| 子命令 | 作用 |
| --- | --- |
| `pins` | 打印 SDA/SCL 实际电平（1 为释放/高） |
| `scan` | 依次探测 `0x08..0x77`，列出应答地址、found 与 errors 计数 |
| `probe <addr>` | 单独探测 7 位地址（十进制或 0x 十六进制，0x01..0x77） |
| `pulse [n]` | 释放总线后以 5 us 半周期在 SCL 打 n 个脉冲（默认 9、最大 100），打印前后线电平 |
| `recover` | 执行 `i2c_soft_bus_recover()`（最多 9 脉冲+STOP），打印结果与线电平 |
| `run` | setup → 打印 init 状态和线电平 → scan → pulse 9 → recover → teardown |

判读：`pins` 应为 `i2c sda=1 scl=1`；SCL 为 0 表示被拉低/短路（`i2c_soft_board_init` 返回
`ERR_BUS`）。`scan` 应看到 `ack 0x48`（TMP75），`found>=1`、`errors=0`；无 ACK 查 PA1/PA2
上拉、焊接与地址脚（A2..A0 接地），`errors>0` 表示总线卡低等电平异常（不是 NACK）。
`pulse 9`/`run` 后线应回 1；从机拉死 SDA 时 `recover` 应输出 `OK` 且线回 `1/1`。`run` 输出
`i2c_test: PASS` 表示总线初始化与恢复成功（扫描数量另看 `found`，外设缺失不判总线失败）。

### tmp75_test —— TMP75 温度传感器（0x48）

setup 释放 I2C 引脚、初始化总线并构造/探测 TMP75；teardown 尝试恢复默认 9 位配置再释放
总线。默认读温 0.0625°C/码（驱动按 12 位格式换算），`run` 写 12 位连续转换配置并等 300 ms
（`tmp75_conversion_time_ms()` 最坏转换时间）。

| 子命令 | 作用 |
| --- | --- |
| `read [n]` | 读 n 个温度（默认 3、最大 10、间隔 100 ms），打印 `t1=.. C` 等 |
| `cfg` | 读取并打印配置寄存器字段与 T_HIGH/T_LOW 限值 |
| `set12` | 写 12 位连续转换配置（读回校验），等 300 ms 后读一次温度 |
| `run` | setup → 总线/地址探测 → 12 位配置 → 连续 3 次读温 → 合理性与波动检查 → teardown |

判读：`run` 首行应有 `i2c bus=OK addr=0x48 probe=OK`；`probe=ERR_NACK` 查焊接/供电/上拉，
`ERR_BUS` 查总线卡低。`write 12-bit config: OK` 后应输出 3 个温度，合理性 `-40..+125 C`，
连续 3 点极差 `spread <= 2.000 C` 判稳定，两项 PASS 输出 `tmp75_test: PASS`。读数应接近
室温；恒为 0°C 可能首次转换未完成（`set12`/`read` 等待后重试），接近 125°C 或异常跳变查
ALERT/限值与供电。`cfg` 可核对分辨率等字段，`back` 时尽力写回默认配置。

### rs485_test —— USART1 RS485 帧收发（TX=PA9，RX=PA10，DE=PA11）

setup 复位板级引脚、`wk_usart1_init()`（9600 8N1）、关闭 USART 中断改轮询、清标志并将 DE
拉低；teardown 拉低 DE、关闭收发器与 USART1、复位外设并把 PA9/PA10 恢复为输入。发送前
拉高 DE，待最后一位发送完成（TDC）后拉低 DE。

| 子命令 | 作用 |
| --- | --- |
| `de <0\|1>` | 手动设置 DE 并回读实际引脚电平 |
| `send <hex>` | 拉高 DE 发送 1..32 字节，等 TDC 后释放 DE，打印 `tx` 与 `de_after` |
| `recv [ms]` | DE 为低时接收（默认 300 ms、最大 5000 ms，逐字节刷新超时），打印 `rx` 与 `rx_count` |
| `xfer <hex> [ms]` | `send` 后紧接 `recv`，半双工“发一帧收一帧” |
| `run [hex]` | setup → 发送默认帧 `01 03 00 00 00 01 84 0A` → 释放 DE → 接收 300 ms → 检查 DE 回低 → teardown |

判读：先 `de 1`/`de 0` 用万用表确认 PA11 跟随翻转。`run` 输出 `tx: 01 03 00 00 00 01 84 0A`、
`send: OK`、`de_after=0`；默认帧仅在从站线上地址为 1（基址 1 且拨码码 0）有效，否则用
`xfer <hex>` 改首字节为实际地址并重算 CRC；回显测试时 `rx` 应回显 8 字节；`rx_count=0`
打印 `no response received (check wiring/DE/peer)`。`send: OK` 只表示 MCU 发送完成且 DE
释放；`de_after` 必须为 0，否则 `rs485_test: FAIL`。`xfer` 接收超时以最后收到字节为起点
刷新。

### analog_input_function_test —— 模拟输入功能层

通过 `analog_input_board` 接口按类型配置通道，输出测量模式 24 位原始码，以及 TC/PT100 在
断线检测开/关时的原始码与接线判定，用于核对台架指纹与阈值。默认速率 10 Hz；`cfg`/`run`
按接口返回的 `first_conversion_delay_ms`（2 个转换周期，约 200 ms）等待落定；TC/PT100 检测
相固定 100 Hz（PT100 两相各 20 ms、窗口约 40 ms；TC 等待 150 ms），`disable` 后按原速率等
2 个转换周期（默认 200 ms）；PT100 按三步非阻塞契约推进（`PENDING` 时等 `wait_ms` 再调，
循环完成 P/N 两相）。断线配置锚、阈值与健康/断线码指纹见根 `README.md`「模拟输入」；
`burnout` 输出 `wire=` 取 `NORMAL`/`BROKEN`/`BROKEN_LEAD`/`BROKEN_LEAD_P`/`BROKEN_LEAD_N`/
`BROKEN_RETURN`。

类型与转换上下文（仅用于显示 `value=`，原始码是量测主输出）：

- `tc`：热电偶 K，冷端固定 25.000°C，`value` 单位 °C；检测为 vbias=1 + burnout + GAIN_16
  （100 Hz，cfg0=0x0C8800、cfg1=0x240C54；开路饱和 `0x7FFFFF`→BROKEN，短接 `0x01E0EB`→
  NORMAL，阈值 `0x500000`）。
- `pt100`：比例式三线 PT100，激励 500 uA，`value` 单位 °C；检测为 P/N 单端共地两相
  （内部 2.5 V、gain=1、BUF=1、IDAC 500 uA×2 与 fast_startup 继承测量配置；P 相 AIN5/AVSS，
  N 相 AIN4/AVSS；100 Hz：cfg0=0x04868B、cfg1=0x200C5B/0x200C4B；2.2 V 阈值 `0x70A3D7`，
  全开两相饱和 `0x7FFFFF`→`BROKEN_RETURN`）。
- `ma` / `4-20ma`：4-20 mA，PGA 增益 2，`value` 显示 mA。
- `v` / `0-10v`：0-10 V，PGA 增益 1，`value` 显示 V。
- 调用 `analog_input_convert()` 时 `context.gain/offset` 与用户 gain/offset 固定恒等 1/0，
  不叠加校准，生产校准寄存器不参与；转换失败（如开路导致 PT100 电阻非正）打印
  `convert=ERR_CONVERSION`，原始码与原始电阻/热电势仍打印。

| 子命令 | 作用 |
| --- | --- |
| `cfg <type> <ch>` | 复位该通道 SIG24131、配置类型并等待，读 1 次打印 `measure` 原始码与转换值 |
| `read [n]` | 保持配置重复读 n 次（默认 1、最大 50、间隔 100 ms）；PT100 额外打印原始码换算电阻 `resistance=... ohm`（不做 CVD），TC 额外打印原始热电势 `mv=... mV`（未加冷端补偿） |
| `burnout` | 对当前 TC/PT100 配置执行 `measure` → `break`（PT100 两相 PENDING 循环，最终含 `wire=`）→ `restore`；线性类型提示不支持 |
| `run <type> <ch\|all>` | setup/复位全部器件 → 单通道或全部通道配置、等待并打印（TC/PT100 自动含 burnout 开/关对比）→ teardown |
| `status` | 打印当前会话是否已配置及通道/类型 |
| `sw <ch>` | 读取并打印该通道前端 COM/CV 电平（含新板引脚名），如 `ch0 sw: COM=PB3(1) CV=PB5(0)` |
| `sw <ch> <com> <cv>` | 手动设置 COM/CV（0/1）并回读打印；不改 ADC 配置与当前 `cfg` 会话 |

前端 COM/CV 电平（`analog_input_configure()` 自动按类型设置）：

| 输入类型 | COM | CV |
| --- | --- | --- |
| PT100 | 0 | 0 |
| 热电偶 | 1 | 0 |
| 0-10 V | 1 | 0 |
| 4-20 mA | 1 | 1 |

`sw` 引脚名与电平来自共享 `board_pinmap`（固定新板映射，完整引脚表见根 `README.md`）。
`cfg` 成功后会话与引脚电平保持；`run` teardown 将 COM/CV 恢复低电平；手动 `sw` 只改引脚，
下次 `cfg`/`run` 按类型覆盖，`back` teardown 复位；未建立会话时首次 `sw` 先 setup（配置
GPIO 推挽输出），不伪造配置状态。

操作步骤与判读：

1. 接线前确认通道类型：热电偶用差分 AIN5/AIN4 与 burnout；PT100 用差分与 500 uA 激励/
   参考电阻；4-20 mA 与 0-10 V 用 AIN0/AVSS 单端；COM/CV 由 `configure()` 自动设置，也可
   用 `sw` 检查/强制。
2. 单次量测：`run tc 0` 或 `run pt100 0`，依次输出 `measure`（关闭 burnout 的测量原始码）、
   `break`（检测原始码与 `wire=`；PT100 先打印 P 相 `pending wait=... ms`，等待后打印 N 相
   与最终 `wire=`）、`restore`（关闭检测恢复测量原始码，确认模式可逆）。
3. 连续量测：进入后 `cfg <type> <ch>`，改变接线反复 `read 3`/`burnout`，无需每次重配；分别
   记录接源、断开激励线、短接输入时的 `measure`/`break` 原始码与 `wire=`；线性类型无断线
   检测（`wire=` 不参与）。
4. `run <type> all` 循环 0..7 逐通道输出，用于整板一致性比较。`analog_input_function_test:
   PASS` 表示所有目标配置与读取操作完成（开路导致 `convert=ERR_CONVERSION` 属预期，不判
   FAIL；`read_sample`/`enable_break` 等驱动访问失败判 FAIL）。

## 典型测试顺序

1. `help` 确认固件运行与 RTT 双向通信；`addr` 实时确认三路拨码电平、逻辑位与原始码（不
   锁存；生产地址使用上电采样锁存码，拨码变化需复位/重新上电生效）。
2. `spi_test` → `run 0`；3. `sig24131_test` → `run 0`；4. `analog_input_function_test` 按
   `tc`/`pt100`/`ma`/`v` 采集开路/短路/接源码值并对比 `burnout`；5. `i2c_test` → `run`；
   6. `tmp75_test` → `run`；7. `rs485_test` → `run`；每项结束 `back` 返回主菜单已执行
   teardown。

## 构建与烧录提示

EIDE 切换到 `board_test` target 构建，输出位于 `build/board_test/`；`prod` 为生产固件，两者
均固定新板映射。烧录提示与禁止整片擦除见根 `README.md`「构建与烧录」。
