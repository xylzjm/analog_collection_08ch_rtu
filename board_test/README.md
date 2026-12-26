# board_test 板上驱动测试固件

`board_test` 是 EIDE 的独立构建目标（target），入口为 `board_test/main.c`。它把全部板级驱动用例编译进同一个镜像：烧录一次后，通过 SEGGER RTT 通道 0 的命令行逐项测试，不再需要为每个驱动单独切换入口并重新烧录。`board_test` 不链接 `app/`、QP、EasyLogger 与 FlashDB；驱动逻辑复用 `board/` 与 `../library` 的现有源码，仅由 `board_test/board_test_support.c` 提供最小板级支撑（1 ms SysTick 节拍、板级临界区符号以及 SPI1 外设/引脚复位）。

运行期全部输出为英文 ASCII，经 RTT Viewer 等工具以通道 0 交互。初始化路径为：
RTT -> 系统与外设时钟 -> TMR6 时基 -> 板级 GPIO 空闲态 -> 5 ms RC 稳定等待
-> 拨码驱动构造（不读 GPIO），另启用 1 ms SysTick 供驱动层 `board_tick_get()` 超时使用。
board_test 没有 TMP75 的 300 ms 等待，`bt_idle_all()` 用文件内局部常量
`BT_DIP_SETTLE_WAIT_MS` 等 5 ms（约 10.6τ），为随后 `addr` 的实时诊断采样等 RC 稳定；
驱动构造本身不读 GPIO、不锁存。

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

进入任意 `*_test` 子上下文后：

- `help` 打印该用例的子命令与参数说明；
- `back` 退出子上下文，并执行该用例的 teardown（片选拉高、外设反初始化、引脚恢复空闲态）；
- 未知命令输出 `unknown command: ... (type help)`，参数错误输出 `bad arguments (type help)`；
- 行缓冲 128 字节，只接受以 CR/LF 结尾的完整行；超长行整体丢弃并报错。

`addr` 是主菜单直接执行的诊断命令，不进入子上下文，原有六个驱动用例的分工不变。
它调用 `bt_idle_all()` 重新初始化板级 GPIO，按文件内局部常量 `BT_DIP_SETTLE_WAIT_MS`
等待 5 ms（本路径没有 TMP75 的 300 ms 等待），随后调用 `dip_switch_board_ctor()`。
构造只填充端口并装配驱动对象，不读 GPIO、不锁存。然后 `addr` 调用
`dip_switch_read(dip_switch_board_get_device(), &raw)` 实时取原始码，每路实际电平用
`board_pinmap_addr_switch_level(index)` 读取，标签来自 `board_pinmap_addr_switch(index)`。
闭合（ON）时实际 `level=0`、逻辑 `bit=1`；断开时 `level=1`、`bit=0`。典型输出如下（三路全断开）：

```text
SW_ADDR1 PC13 level=1 bit=0
SW_ADDR2 PB8 level=1 bit=0
SW_ADDR3 PB7 level=1 bit=0
addr: code=0 (live)
```

逐路改变拨码并重复执行 `addr`，`code` 应按 `bit0 + 2×bit1 + 4×bit2` 在 0..7 内实时变化。
生产 Modbus 地址使用 `main()` 每次上电采样一次并注入 AoModbus 的 `dip_code`；运行中拨动
拨码不改变线上地址，必须复位或重新上电重新采样。`addr` 用于诊断当前引脚，不锁存任何拨码状态，
不代表生产上电采样锁存，也不能验证生产固件运行期“拨码不生效”的行为。
`board_test` 是需经 SWD 烧写的独立测试固件，不属于 `prod`。输出均为英文 ASCII；
若 `dip_switch_read()` 返回失败，会打印 `addr: read failed (...)`。
生产 Modbus 地址在拨码采样失败时按码 0，仅用基址（非法基址为 1），不置 b2/b3。

通用约定：

- 通道号从 0 开始，范围 `0 .. BOARD_CHANNEL_COUNT-1`（默认 8 板位）。
- 十六进制字节流为偶数个 hex 字符，例如 `01A5` 表示两个字节 `01 A5`。
- 数值参数接受十进制或 `0x` 前缀十六进制（`i2c_test probe`、`spi_test` 的频率档等）。
- 每个用例都有独立的 setup/teardown：setup 复位自身使用的外设与引脚（SPI 相关用例会拉高全部片选，其中 `sig24131_test`/`analog_input_function_test` 另会在 setup 中复位全部 SIG24131 器件；I2C 用例会释放 SDA/SCL 并重新初始化总线），teardown 在每个 `run` 结束或 `back` 时执行，用例之间不会残留外设状态。
- `run` 是自包含的一键流程：先清理旧状态，再 setup、执行、输出判读结果、teardown；交互式子命令首次执行时自动 setup，`back` 时统一清理。
- teardown 只复位 MCU 侧外设与引脚（SPI1 复位、片选高、CV/COM 低），不回写 SIG24131 器件寄存器；每次 setup 都会复位全部器件兜底。仅当 `burnout` 的 `disable_break` 写失败时可能短暂遗留检测配置（TC burnout 电流或 PT100 P/N 单端检测相），重进用例即被复位。

## 6 个用例与分工

### spi_test —— SPI1 总线层

只验证 MCU 侧 SPI1 外设、引脚复用和片选 GPIO 的物理/总线路径，不发送任何 SIG24131 命令、不解释寄存器协议。

| 子命令 | 作用 |
| --- | --- |
| `pins` | 打印各片选（CS0..CS7）实际电平及当前 SPI1 模式/分频 |
| `cfg` | 显示当前 SPI1 模式与分频（默认 mode 1、div 2^7 = 937.5 kHz） |
| `cfg <mode> <div>` | 设置 SPI1 模式 0..3 与分频档 0..9（DIV_2..DIV_1024） |
| `cs <ch\|a> <0\|1>` | 设置单路或全部片选并回读实际电平 |
| `xfer <ch> <hex>` | 在指定片选上做 1..16 字节 SPI1 全双工原始传输，打印 `tx`/`rx` |
| `run [ch]` | 默认通道 0：setup、打印配置、发送 `00 00`、检查片选释放、teardown |

操作步骤与判读：

1. `spi_test`，再输入 `pins`：空闲时全部 `csN ...=1`；若某路为 0，先查该片选是否被外部拉低或 GPIO 配置异常。
2. `cs a 0` / `cs a 1` 配合万用表或逻辑分析仪：命令回显的 `pin=` 应与指令一致；`cs a 1` 后恢复全部高电平。
3. `xfer 0 21090000`（或任意 1..16 字节 hex）：在逻辑分析仪上观察 PA5(SCK)/PA7(MOSI) 上出现对应字节的 mode 1 波形，片选拉低后延时 100 us 建立时间才开始首字节时钟；打印的 `rx` 为 MISO 回读字节。若打印 `spi timeout` 表示标志等待超时（10 ms）。
4. `run 0` 输出 `spi_test: PASS` 表示传输完成且片选已释放；`rx` 值取决于外部器件，总线层不判断协议内容，若需判断 SIG24131 应答是否正常请用 `sig24131_test`。

与 `sig24131_test` 的分工：`spi_test` 是“示波器/逻辑分析仪前的裸总线层”（模式、分频、片选、任意字节）；`sig24131_test` 是“SIG24131 驱动层”（配置写+回读校验、转换码读取、采样稳定性），后者通过 `sig24131_board` 驱动调用同一 SPI1 路径。

### sig24131_test —— SIG24131 驱动层

通过 `sig24131_board` 构造全部通道驱动对象，并在 setup 中复位全部器件（统一等待 43 ms）。测试配置固定为：内部 2.5 V 参考、增益 4、MUX AIN0 对 AVSS、10 Hz 数据率，写配置时驱动自动回读校验。`cfg0`/`cfg1`/`cfg` 提供不经配置结构体的寄存器级原始读写，用于台架自由实验（例如 burnout × vbias 四格矩阵）：原始写会被后续 `write`/`run`/其他用例重配置覆盖，写后请立即用 `cfg` 从寄存器读回验证；读回值反映器件实际寄存器，只读位（CONF0 bit23）和增益大于 2 时不受控（缓冲器强制开启）的 BUF 位，回读可能与写入不同。

| 子命令 | 作用 |
| --- | --- |
| `reset <ch>` | 复位指定通道并等待 `SIG24131_RESET_DELAY_MS`（43 ms） |
| `write <ch>` | 写入上述测试配置并回读校验，随后打印读回字段 |
| `readcfg <ch>` | 读取并打印当前配置字段（gain/ref/inter_ref_en/mux/rate） |
| `cfg0 [ch] <hex>` | 原始写 CONF0（24 位 hex，接受 `0x` 前缀或纯 hex，通道默认 0；单参数时该参数是 `<hex>` 值而非通道，如 `cfg0 5` 写 0x5 到 ch0）；不经过配置结构体，后续重配置会覆盖 |
| `cfg1 [ch] <hex>` | 原始写 CONF1（格式同 `cfg0`）；不经过配置结构体，后续重配置会覆盖 |
| `cfg [ch]` | 从器件 SPI 读回并打印 CONF0/CONF1 原始值（`cfg0=0x...... cfg1=0x......`，通道默认 0） |
| `read <ch>` | 读取一次转换值，打印有符号十进制与低 24 位十六进制 |
| `samples <ch> [n]` | 连续读取 n 个样本（默认 8，最大 32，间隔 100 ms），打印每点、min/max/span 与稳定性判读 |
| `run [ch]` | 通道默认 0：setup/reset -> `write` -> 读回 -> 等 250 ms -> 连续 8 点采样 -> teardown |

操作步骤与判读：

1. `sig24131_test` 后先 `write 0`：输出 `write_config: OK` 且 `cfg gain=2 ref=2 inter_ref_en=1 mux_p=0 mux_n=11 rate=0x02`（枚举值：GAIN_4=2、REF_INTERNAL_2V5=2、MUX_AVSS=11、RATE_10=0x02）。若为 `ERR_IO`，回查供电、SPI 波形与片选；若为 `ERR_VERIFY`，说明写后回读比特不一致（驱动已做读回校验）。
2. `read 0`：打印 `ch0 raw dec=... hex=0x...`。输入短路/已知电压时码值应落在预期量级；若恒为 0xFFFFFF/0x000000 等极端值，检查前端接线或 MUX 配置。
3. `samples 0 8`：在输入稳定时观察 `min/max/span`；`span <= 4096` 判为 `stability: PASS`，否则 `FAIL`（阈值定义在 `board_test/sig24131_test.c`）。`run 0` 在所有读写成功且稳定性 PASS 时输出 `sig24131_test: PASS`。
4. 寄存器级自由实验（如 burnout 与 vbias 四格矩阵）：`write 0` 后测试配置对应 CONF0=`0x010000`、CONF1=`0x22020B`；CONF0 bit11 为 burnout（BCS）、bit19 为 vbias。先 `cfg 0` 确认基线，再按需原始写 CONF0 并用 `cfg 0` 读回验证，例如 `cfg0 0 010000`（vbias off/burnout off）、`cfg0 0 090000`（vbias on/burnout off）、`cfg0 0 010800`（vbias off/burnout on）、`cfg0 0 090800`（vbias on/burnout on），随后用 `read 0` 或 `samples 0 8` 记录原始码。`cfg1 0 22020B` 可原始写 CONF1；非法 hex 或超过 `0xFFFFFF` 的值输出 `bad arguments (type help)`。注意原始写之后任何 `write`/`run` 都会按测试配置重写 CONF0/CONF1 并覆盖这些值，退出再进入用例的 setup 也会复位器件。

### i2c_test —— 软件 I2C 总线（PA1=SDA，PA2=SCL）

setup 调用 `bt_idle_all()` 恢复引脚空闲态并调用 `i2c_soft_board_init()`（构造+总线空闲检查）；teardown 把 SDA/SCL 释放为高电平开漏空闲态。标准扫描范围 `0x08..0x77`。

| 子命令 | 作用 |
| --- | --- |
| `pins` | 打印 SDA/SCL 实际电平（1 为释放/高） |
| `scan` | 依次探测 `0x08..0x77`，列出应答地址、found 与 errors 计数 |
| `probe <addr>` | 单独探测一个 7 位地址（十进制或 0x 十六进制，0x01..0x77） |
| `pulse [n]` | 释放总线后以 5 us 半周期在 SCL 上打 n 个脉冲（默认 9，最大 100），并打印前后线电平 |
| `recover` | 执行 `i2c_soft_bus_recover()`（最多 9 个脉冲+STOP），打印结果和线电平 |
| `run` | setup -> 打印 init 状态和线电平 -> scan -> pulse 9 -> recover -> teardown |

操作步骤与判读：

1. `i2c_test` 后 `pins`：高电平应为 `i2c sda=1 scl=1`；若 SCL 为 0，总线可能被从机拉低或外部短路，`i2c_soft_board_init` 会返回 `ERR_BUS`。
2. `scan`：板上应有 TMP75，预期看到 `ack 0x48`，且 `found>=1`、`errors=0`。若没有任何 ACK，检查 PA1/PA2 上拉、焊接及地址脚（A2..A0 接地）；若 `errors>0`，说明总线电平异常（不是 NACK，而是卡低等错误）。
3. `pulse 9` 或 `run`：脉冲后 SDA/SCL 应恢复为 1；“位拍”用于确认开漏释放和 GPIO 读回正常。若从机把 SDA 拉死，`recover` 应输出 `OK` 且线回到 `1/1`。
4. `run` 输出 `i2c_test: PASS` 表示总线初始化与恢复均成功（扫描到几个设备另行看 `found`，不因外设缺失而把总线判为失败）。

### tmp75_test —— TMP75 温度传感器（0x48）

setup 释放 I2C 引脚、初始化总线并构造/探测 TMP75；teardown 尝试恢复默认 9 位配置后再释放总线。默认读温为 0.0625°C/码（驱动按 12 位格式换算），`run` 会写入 12 位连续转换配置并等待 300 ms（`tmp75_conversion_time_ms()` 的最坏转换时间）。

| 子命令 | 作用 |
| --- | --- |
| `read [n]` | 读取 n 个温度（默认 3，最大 10，间隔 100 ms），打印 `t1=.. C` 等 |
| `cfg` | 读取并打印配置寄存器字段与 T_HIGH/T_LOW 限值 |
| `set12` | 写入 12 位连续转换配置（读回校验），等 300 ms 后读一次温度 |
| `run` | setup -> 总线/地址探测 -> 12 位配置 -> 连续 3 次读温 -> 合理性与波动检查 -> teardown |

操作步骤与判读：

1. `tmp75_test` 后 `run`：首行应显示 `i2c bus=OK addr=0x48 probe=OK`。若 `probe=ERR_NACK`，说明 0x48 无应答（查焊接、供电、I2C 上拉）；`ERR_BUS` 查总线是否卡低。
2. `write 12-bit config: OK` 后应输出 3 个温度值；合理性范围检查为 `-40 .. +125 C`（器件工作范围），连续 3 点极差 `spread <= 2.000 C` 判为稳定。两项都 PASS 时输出 `tmp75_test: PASS`。
3. 读数应接近室温（例如 20..35°C）；若恒为 0°C，可能是首次转换尚未完成（可再执行 `set12`/`read` 等待后重试）或器件未真正工作；若接近 125°C/异常跳变，检查 ALERT/限值与供电环境。
4. `cfg` 可核对分辨率等字段；退出 `back` 时固件会尽力写回默认配置。

### rs485_test —— USART1 RS485 帧收发（TX=PA9，RX=PA10，DE=PA11）

setup 复位板级引脚、调用 `wk_usart1_init()`（9600 8N1）、关闭 USART 中断改用轮询、清空标志并将 DE 拉低；teardown 拉低 DE、关闭收发器与 USART1、复位 USART 外设并把 PA9/PA10 恢复为输入。发送时先拉高 DE，待最后一位发送完成（TDC）后拉低 DE。

| 子命令 | 作用 |
| --- | --- |
| `de <0\|1>` | 手动设置 DE 并回读实际引脚电平 |
| `send <hex>` | 拉高 DE 发送 1..32 字节，等待 TDC 后释放 DE，打印 `tx` 与 `de_after` |
| `recv [ms]` | 在 DE 为低时接收字节（默认 300 ms，最大 5000 ms，逐字节刷新超时），打印 `rx` 与 `rx_count` |
| `xfer <hex> [ms]` | `send` 后紧接 `recv`，用于半双工“发一帧收一帧” |
| `run [hex]` | setup -> 发送默认 Modbus RTU 读帧 `01 03 00 00 00 01 84 0A`（默认帧不变；首字节 01 仅在线上地址为 1 时有效，其他情况用自定义 hex）-> 释放 DE -> 接收 300 ms -> 检查 DE 已回低 -> teardown |

操作步骤与判读：

1. 用 USB-RS485 转换器（A/B 对应）或回环跳线连接总线；`rs485_test` 后先 `de 1` / `de 0` 用万用表确认 PA11 电平随指令翻转。
2. `run`：输出 `tx: 01 03 00 00 00 01 84 0A` 与 `send: OK`、`de_after=0`。若接了从站，
   仅当对端基址为 1 且上电拨码码为 0（线上地址 1）时，默认帧读保持寄存器 0 才应收到回复。
   拨码非 0 或基址不为 1 时，须用 `xfer <hex>` 把首字节改为实际线上地址并重算 CRC
   （或按实际地址发帧），否则无响应属正常。若做本机/适配器回显测试，`rx` 应回显发送的 8 字节。
   `rx_count=0` 时固件打印 `no response received (check wiring/DE/peer)`。
3. 判读：`send: OK` 只表示 MCU 发送完成且 DE 已释放；总线是否真正有波形/对端是否应答看 `rx` 与逻辑分析仪/转换器。`de_after` 必须为 0，否则判定 `rs485_test: FAIL`。
4. `xfer 010300000001840A 500` 可自定义帧与等待时间；修改自定义测试时注意接收超时以最后收到的字节为起点刷新。

### analog_input_function_test —— 模拟输入功能层（新板断线阈值定标量测台）

通过 `analog_input_board` 接口按输入类型配置通道，输出测量模式下的 24 位原始码值，以及 TC/PT100 在断线检测打开与关闭时的原始码与接线判定，用于核对台架指纹与板级阈值。默认采样率使用板级默认 10 Hz；`cfg`/`run` 内按接口返回的 `first_conversion_delay_ms`（2 个转换周期，约 200 ms）等待落定；TC/PT100 检测相统一固定 100 Hz（PT100 每相 settle=20 ms、检测相窗口恒约 40 ms，TC 检测相等待 150 ms，GAIN_16 下约 73 ms 即饱和，150 ms 为实测收紧后的保守值）；`disable` 后恢复测量按通道原速率再等 2 个转换周期（默认 10 Hz 为 200 ms），从进入检测到首个测量值 PT100 = 40 ms + 通道 settle、TC = 150 ms + 通道 settle（通道 100 Hz 时 60/170 ms，默认 10 Hz 时 240/350 ms）。PT100 断线检查按三步非阻塞契约推进（`check_wire_break` 返回 `PENDING` 时等 `wait_ms` 再调），用例在循环中完成 P/N 两相。

类型与转换上下文（仅用于显示 `value=`，原始码是量测台主输出）：

- `tc`：热电偶类型 K，冷端固定 25.000°C，`value` 单位为 °C；断线检测为 burnout 电流＋vbias=1＋GAIN_16 模式（检测相固定 100 Hz，cfg0=0x0C8800、cfg1=0x240C54；开路饱和 raw=0x7FFFFF，短接 raw≈0x01E0EB，阈值 0x500000/1.5625 V 等效输入 97.66 mV）。
- `pt100`：比例式三线 PT100，激励 500 uA，`value` 单位为 °C；断线检测为 P/N 单端共地两相（reference 选择内部 2.5 V、gain=1、BUF=1、IDAC 500 uA×2 与 fast_startup 继承测量配置；P 相 AIN5/AVSS，N 相 AIN4/AVSS，检测相固定 100 Hz：cfg0=0x04868B、cfg1=0x200C5B/0x200C4B；TC 断线 cfg0=0x0C8800、cfg1=0x240C54）。板上确认（2026-12-18）：TC 断线 GAIN_16 方案两发确认（开路饱和 0x7FFFFF→BROKEN，短接 0x01E0EB→NORMAL，阈值 0x500000）；PT100 100 Hz 检测相与 BUF=1 配置经 burnout 测试确认（全开两相饱和 0x7FFFFF→BROKEN_RETURN）。历史 vbias=0 饱和太慢、vbias=1＋单位增益稳态 1.685 V 但 τ≈0.75 s 太慢，加等待不可行。
- `ma` / `4-20ma`：4-20 mA 电流输入，PGA 增益 2，`value` 按 4..20 mA 直接显示 mA。
- `v` / `0-10v`：0-10 V 电压输入，PGA 增益 1，`value` 按 0..10 V 直接显示 V。
- 校准系数固定为 gain=1、offset=0；转换失败（例如开路导致 PT100 电阻非正）会打印 `convert=ERR_CONVERSION`，但原始码与原始电阻/热电势仍会打印。

| 子命令 | 作用 |
| --- | --- |
| `cfg <type> <ch>` | 复位该通道 SIG24131、配置类型并等待，随后读 1 次并打印 `measure` 原始码与转换值 |
| `read [n]` | 保持当前配置，重复读 n 次（默认 1，最大 50，间隔 100 ms），每次打印原始码与转换值；PT100 额外打印由原始码换算的电阻 `resistance=... ohm`（未做 CVD 温度换算），TC 额外打印由原始码换算的原始热电势 `mv=... mV`（未加冷端补偿） |
| `burnout` | 对当前 TC/PT100 配置执行检测开/关对比：`measure` -> `break`（PT100 两相 `PENDING` 循环，最终含 `wire=`）-> `restore`；线性类型提示不支持 |
| `run <type> <ch\|all>` | 自包含流程：setup/复位全部器件 -> 对单通道或全部通道配置、等待并打印（TC/PT100 自动包含 burnout 开/关对比）-> teardown |
| `status` | 打印当前交互会话是否已配置及通道/类型 |
| `sw <ch>` | 读取并打印该通道当前前端 `COM`/`CV` 引脚电平（含当前修订的引脚名），如 REV1 `ch0 sw: COM=PA4(1) CV=PB1(0)`、REV2 `ch0 sw: COM=PB3(1) CV=PB5(0)` |
| `sw <ch> <com> <cv>` | 手动设置该通道前端 `COM`/`CV` 电平（`0`/`1`），写入后回读并打印当前电平；不改变 ADC 配置与当前 `cfg` 会话 |

前端 `COM`/`CV` 电平（`analog_input_configure()` 自动按输入类型设置）：

| 输入类型 | COM | CV |
| --- | --- | --- |
| PT100 | 0 | 0 |
| 热电偶 | 1 | 0 |
| 0-10 V | 1 | 0 |
| 4-20 mA | 1 | 1 |

`sw` 打印的引脚名与电平来自共享 `board_pinmap`，随 `BOARD_HW_REV` 变化（REV1 旧板对应 `*` target，REV2 新板对应 `*_rev2` target；完整两版对照见仓库根 `README.md`）。

`cfg` 成功后会话与引脚电平保持；`run` 结束时的 teardown 会把 `COM`/`CV` 恢复为低电平；手动 `sw` 只改引脚电平，下次 `cfg`/`run` 会按类型覆盖，`back` 退出上下文时由 teardown 复位。未建立会话时首次 `sw` 会先执行 setup（配置 GPIO 为推挽输出），不会改变或伪造当前配置状态。

操作步骤与判读（断线阈值定标）：

1. 接线前确认通道与类型对应：热电偶使用差分 AIN5/AIN4 与 burnout；PT100 使用差分与 500 uA 激励/参考电阻；4-20 mA 与 0-10 V 使用 AIN0/AVSS 单端输入。`CV/COM` 前端开关由 `analog_input_configure()` 自动设置，teardown 恢复为低电平；需要单独检查或强制引脚电平时可使用 `sw` 命令。
2. 单次量测：`run tc 0` 或 `run pt100 0`。输出顺序为：
   - `ch0 measure: raw dec=... hex=0x... value=...`（关闭 burnout 的正常测量模式原始码）；
   - `ch0 break: raw dec=... hex=0x... [pending wait=... ms | wire=...]`（断线检测模式原始码与判定，`wire` 取 `NORMAL`/`BROKEN`/`BROKEN_LEAD`/`BROKEN_LEAD_P`/`BROKEN_LEAD_N`/`BROKEN_RETURN`）；TC 一次即 `wire=`，PT100 先打印 P 相 `pending wait=... ms`，等待后打印 N 相与最终 `wire=`；
   - `ch0 restore: raw ...`（关闭检测后恢复测量模式的原始码，用于确认模式切换可逆）。
3. 连续量测：进入 `analog_input_function_test` 后执行 `cfg <type> <ch>`，之后改变外部接线，反复执行 `read 3` 或 `burnout`，无需每次重新配置；例如：
   - PT100：分别接 100 Ω 标准电阻（接源）、断开一根激励线（开路/断线）和短接输入（短路），记录 `measure`/`break` 的 `raw` 与 `wire=`；
   - 热电偶：分别接毫伏源/短接输入端与断开输入端，记录 `measure` 与 `break` 原始码；
   - 4-20 mA / 0-10 V：分别接电流/电压源、开路与短路，记录 `measure` 原始码（线性类型无断线检测，`wire=` 不参与）。
4. 判读与定标：`measure`/`break` 的 `raw` 有符号十进制与低 24 位十六进制即量测用码值；`wire=NORMAL` 对应接源正常，开路/短路状态应使 `wire` 进入 `BROKEN*` 或原始码越过阈值。当前固件内置阈值集中在 `board/inc/analog_input_convert.h` 与 `board/inc/analog_input_board.h`：
   - TC：vbias=1＋burnout＋GAIN_16 下开路 200 ms 时差模≈0.394 V 仍在爬升（稳态 1.685 V、τ≈0.75 s），×16 后饱和 `0x7FFFFF`；短接实测 `0x01E0EB`（等效输入 2.29 mV）；健康 K 型满量程 EMF≈54.9 mV → 输出≈0.878 V → 码≈0x2CF6xx。阈值 `0x500000`（等效 ADC 输出 1.5625 V／输入 97.66 mV，检测相 gain=16、VREF=2.5 V）距健康上限 1.78×、到饱和码 1.6×，判 BROKEN。历史：vbias=0 饱和太慢、vbias=1＋单位增益 τ≈0.75 s 太慢，加等待不可行。
   - PT100：饱和阈值是精确 2.2 V（`0x70A3D7`，约 7381975），接近健康最坏 P=`0x61FBA2`/N=`0x53F42B` 与正满量程 `0x7FFFFF` 两端点的中值（真中点 `0x70FDD0`≈2.2069 V，禁用 `0x600000`）；断 AIN_P 为 P 饱和/N=`0x29FCCF`（约 0.82 V），断 AIN_N 对称，断 AIN_REF（含多线全断）两脚均饱和；四态映射为 NORMAL / BROKEN_LEAD_P（仅 P 饱和，状态 3；泛型 BROKEN_LEAD 兜底同码）/ BROKEN_LEAD_N（仅 N 饱和，状态 4）/ BROKEN_RETURN（都饱和，状态 5；PT100 泛型 BROKEN 映射状态 7）。检测配置写失败为 fail-stop（驱动标记未配置并返回错误），读失败不改配置仅回相位 IDLE。上述健康/断线码指纹为 BUF=0 台架锚；BUF=1 配置经 burnout 测试确认。
5. `run <type> all` 会循环 0..7 全部通道，每个通道单独输出上述字段；用于整板一致性比较。`analog_input_function_test: PASS` 表示所有目标的配置与读取操作完成（开路的 `convert=ERR_CONVERSION` 属预期，不会把测量读成功判为失败；但 `read_sample`/`enable_break` 等驱动访问失败会判 FAIL）。

## 典型测试顺序

1. `help` 确认固件运行与 RTT 双向通信正常；用 `addr` 实时确认三路拨码的电平、逻辑位与原始码。
   该命令属于独立测试固件，不锁存任何拨码状态；生产地址使用组合根上电采样锁存的码，
   拨码变化需复位或重新上电重新采样后才生效。
2. `spi_test` -> `run 0`：确认 SPI1 总线与片选基本通路。
3. `sig24131_test` -> `run 0`：确认 SIG24131 驱动配置写/回读与采样稳定。
4. `analog_input_function_test`：按 `tc`/`pt100`/`ma`/`v` 分别采集各通道开路/短路/接源码值并对比 burnout。
5. `i2c_test` -> `run`：确认软件 I2C 总线空闲、扫描到 0x48、脉冲与恢复正常。
6. `tmp75_test` -> `run`：确认温度读数在合理范围且波动正常。
7. `rs485_test` -> `run`：确认 9600 8N1 发送、DE 释放及对端应答/回显。
8. 每项结束用 `back` 返回主菜单；固件已执行对应 teardown（片选高、外设反初始化、引脚空闲），可直接进入下一项。

## 构建与烧录提示

- EIDE 中切换到 `board_test`（旧板）或 `board_test_rev2`（新板）target 构建，输出位于对应 `build/<target>/`；`prod`/`prod_rev2` 保持生产固件配置，`app_test`/`app_test_rev2` 为应用层逐 AO 隔离测试固件。
- 烧录时不要执行整片擦除：Flash 最后 4 KB（`0x0800F000..0x0800FFFF`）是 `fdb_kvdb` 参数分区，整片擦除会清掉已保存的参数与校准数据。
