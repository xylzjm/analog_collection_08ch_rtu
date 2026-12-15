/**
 * @file board_test.h
 * @brief board_test 板上驱动测试固件的共享声明。
 */

#ifndef BOARD_TEST_H
#define BOARD_TEST_H

#include <stdint.h>

/** @brief 命令行缓冲长度（含结尾 NUL）。 */
#define BOARD_TEST_LINE_BUF_SIZE 128U

/** @brief 每次轮询 RTT 下行缓冲的块长度。 */
#define BOARD_TEST_READ_CHUNK_SIZE 16U

/** @brief 单次十六进制命令允许的最大字节数。 */
#define BOARD_TEST_HEX_MAX_BYTES 32U

/*----------------------------------------------------------------------------*/
/* 命令行工具                                                                 */
/*----------------------------------------------------------------------------*/

/**
 * @brief 判断两个 C 字符串是否完全相同。
 *
 * @param a 字符串 a。
 * @param b 字符串 b。
 * @return 相同返回 1，否则返回 0。
 */
uint8_t bt_str_eq(char const* a, char const* b);

/**
 * @brief 以空格切分命令行，就地把分隔符改写为 NUL。
 *
 * @param line    可改写的命令行。
 * @param tok     记号指针输出（只填前 max_tok 个）。
 * @param max_tok tok 容量。
 * @return 记号总数（可能大于 max_tok，供调用方拒绝多余参数）。
 */
uint8_t bt_line_split(char* line, char* tok[], uint8_t max_tok);

/**
 * @brief 解析十六进制字节流（字符数必须非零、为偶数且不超过容量）。
 *
 * @param text      字节流文本。
 * @param bytes     字节输出缓冲。
 * @param max_bytes 缓冲容量。
 * @return 解析出的字节数；格式非法返回 0。
 */
uint8_t bt_hex_parse(char const* text, uint8_t* bytes, uint8_t max_bytes);

/**
 * @brief 解析无符号十进制或 0x 前缀十六进制整数。
 *
 * @param text  数字文本。
 * @param value 解析结果输出。
 * @return 解析成功返回 1，否则返回 0。
 */
uint8_t bt_u32_parse(char const* text, uint32_t* value);

/** @brief 打印参数错误提示。 */
void bt_error_print(void);

/**
 * @brief 打印未知命令的友好提示。
 *
 * @param command 无法识别的命令文本。
 */
void bt_unknown_print(char const* command);

/**
 * @brief 打印带标签的字节流（"label: XX XX"）。
 *
 * @param label 标签文本。
 * @param data  字节数据。
 * @param len   字节数；为 0 时打印 "(none)"。
 */
void bt_bytes_print(char const* label, uint8_t const* data, uint8_t len);

/**
 * @brief 打印原始码值（有符号十进制与低 24 位十六进制），不换行。
 *
 * @param code 有符号 24 位码值。
 */
void bt_code_print(int32_t code);

/**
 * @brief 打印三位小数定点数（浮点不进入 RTT printf），不换行。
 *
 * @param value 待打印数值。
 */
void bt_fixed3_print(float value);

/*----------------------------------------------------------------------------*/
/* 板级支撑                                                                   */
/*----------------------------------------------------------------------------*/

/** @brief 配置 1 ms SysTick 节拍，为 board_tick_get() 提供时基。 */
void bt_tick_init(void);

/** @brief 恢复全部板级 GPIO 空闲态（片选高、DE 低、I2C 高、前端开关复位）。 */
void bt_idle_all(void);

/** @brief 初始化 SPI1 与引脚并保持全部片选为高。 */
void bt_spi_setup(void);

/** @brief 片选拉高、禁用并复位 SPI1，再把 SPI 引脚恢复为空闲 GPIO。 */
void bt_spi_teardown(void);

/*----------------------------------------------------------------------------*/
/* 六个测试用例                                                               */
/*----------------------------------------------------------------------------*/

/** @brief 打印 spi_test 子命令帮助。 */
void spi_test_help(void);

/**
 * @brief 执行 spi_test 子命令。
 *
 * @param tok   命令记号数组。
 * @param argc  记号总数。
 */
void spi_test_exec(char* tok[], uint8_t argc);

/** @brief 退出 spi_test 时的外设与引脚清理。 */
void spi_test_leave(void);

/** @brief 打印 i2c_test 子命令帮助。 */
void i2c_test_help(void);

/**
 * @brief 执行 i2c_test 子命令。
 *
 * @param tok   命令记号数组。
 * @param argc  记号总数。
 */
void i2c_test_exec(char* tok[], uint8_t argc);

/** @brief 退出 i2c_test 时的外设与引脚清理。 */
void i2c_test_leave(void);

/** @brief 打印 rs485_test 子命令帮助。 */
void rs485_test_help(void);

/**
 * @brief 执行 rs485_test 子命令。
 *
 * @param tok   命令记号数组。
 * @param argc  记号总数。
 */
void rs485_test_exec(char* tok[], uint8_t argc);

/** @brief 退出 rs485_test 时的外设与引脚清理。 */
void rs485_test_leave(void);

/** @brief 打印 tmp75_test 子命令帮助。 */
void tmp75_test_help(void);

/**
 * @brief 执行 tmp75_test 子命令。
 *
 * @param tok   命令记号数组。
 * @param argc  记号总数。
 */
void tmp75_test_exec(char* tok[], uint8_t argc);

/** @brief 退出 tmp75_test 时的外设与引脚清理。 */
void tmp75_test_leave(void);

/** @brief 打印 sig24131_test 子命令帮助。 */
void sig24131_test_help(void);

/**
 * @brief 执行 sig24131_test 子命令。
 *
 * @param tok   命令记号数组。
 * @param argc  记号总数。
 */
void sig24131_test_exec(char* tok[], uint8_t argc);

/** @brief 退出 sig24131_test 时的外设与引脚清理。 */
void sig24131_test_leave(void);

/** @brief 打印 analog_input_function_test 子命令帮助。 */
void analog_input_test_help(void);

/**
 * @brief 执行 analog_input_function_test 子命令。
 *
 * @param tok   命令记号数组。
 * @param argc  记号总数。
 */
void analog_input_test_exec(char* tok[], uint8_t argc);

/** @brief 退出 analog_input_function_test 时的外设与引脚清理。 */
void analog_input_test_leave(void);

#endif
