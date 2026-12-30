# channel_cal — 工厂校准纯逻辑

`app/channel_cal.h/.c` 是无 QP 运行时的纯模块，供 `modbus_ao.c`、`param_store.c`、
`channel_ao.c`、`app_test` 注入路径与宿主测试共用。模块不访问 Flash、不访问 GPIO、不写日志。

## 1. 系数与槽序

`ch_cal_t` 定义在 `app.h`，固定 32 B：`float k[4]`、`float b[4]` 各 16 B。
`CH_CAL_SLOT_COUNT` 直接派生自 `CH_TYPE_MAX`。槽 0/1/2/3 与 `ch_type_t` 的
TC/PT100/4-20 mA/0-10 V 同序，TC 八个分型共用槽 0。
工厂校正为 `M' = M*k + b`；M 的单位随输入类型变化，不由本模块做传感器换算。
板级 `analog_input_convert()` 的 `context.gain/offset` 承载工厂 k/b，恒等值为 1/0；用户
gain/offset 由 `channel_ao` 在接口返回后施加。

`ch_cal_identity()` 将四槽置为 k=1.0、b=0.0。`ch_cal_validate()` 检查所有值为有限 float32，
并检查 k∈[0.5,2.0] 及 b 的绝对值限幅：TC 10 mV、PT100 50 ohm、4-20 mA 10 mA、0-10 V 5 V。
比较依赖 IEEE 有序语义，构建不得启用 fast-math/finite-math 改变该契约。

## 2. KV 值

`cal/ch0..7` 的 KV 值直接是 32 B `ch_cal_t`，无记录头或版本字段：

| 字段 | 类型 | 契约 |
| --- | --- | --- |
| k[4] | float[4] | 槽序工厂增益，偏移 0 |
| b[4] | float[4] | 槽序工厂偏置，偏移 16 |

源码保留 `CH_TYPE_MAX` 与 `CH_TYPE_0_10V+1` 的枚举关系检查；`ch_cal_t` 的 k/b 偏移由宿主
`test_channel_cal.c` 的 `offsetof` 检查。本板为小端 IEEE-754 float32；同一结构用于保存和读取。
KV 读入与协议写入均在边界调用 `ch_cal_validate()`，无独立 KV 记录编解码函数。

## 3. 边界职责

- 协议写入：AO 完成读-改-写后调用 `ch_cal_validate()` 一次，非法回 EX 03。
- KV 读入：`param_store_load_cal()` 读取 32 B `ch_cal_t` 并在键边界调用 `ch_cal_validate()` 一次，
  失败不写输出；缺键、不可读
  （含 CRC 坏键）及可读损坏由 `load_all()` 保持 identity 兜底并让 `config.cal_ok_mask`
  对应位保持 0（b2），成功重写后置位。
- 空盘首次启动由 `param_store` 的 `param_defaults` 预写 `cal/ch0..7` identity；加载失败不再静默。
- 内部调用方传非空对象地址；本模块不为不可达路径添加重复 NULL/范围兜底。
- 纯模块本身不保存解锁状态；解锁魔数和 RAM 生命周期只在 `modbus_ao.c`。锁定只限制校准区
  82..209 的写入，读取校准系数与前端 M 不经过本模块，也不受锁定限制。

宿主 `tests/test_channel_cal.c` 覆盖 `ch_cal_t` 32 B 布局、恒等、每槽 k/b 边界、NaN/Inf，
以及 `ch_config_t/ch_cal_t/measure_evt_t/config_set_evt_t` 与池块尺寸。
