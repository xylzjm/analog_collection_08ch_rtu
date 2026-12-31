/**
 * @file board_test_support.c
 * @brief board_test 的最小板级支撑。
 *
 * 不链接 QP 与 EasyLogger；这里补齐驱动所需的节拍与临界区符号。
 */

#include "SEGGER_RTT.h"

#include "at32f421_wk_config.h"
#include "wk_gpio.h"
#include "wk_spi.h"
#include "wk_system.h"

#include "board.h"
#include "board_pinmap.h"
#include "dip_switch_board.h"

#include "board_test.h"

/*----------------------------------------------------------------------------*/
/* 共享状态与常量                                                             */
/*----------------------------------------------------------------------------*/

/** @brief 1 ms SysTick 中断累计的毫秒数。 */
static volatile uint32_t s_tick_ms;

/** @brief 与 board.h 临界区宏共享的嵌套计数。 */
uint32_t volatile board_crit_nest;

/** @brief SPI1 总线引脚：SCK/MISO/MOSI 依次为 PA5/PA6/PA7。 */
#define SPI_SCK_PIN  GPIO_PINS_5
#define SPI_MISO_PIN GPIO_PINS_6
#define SPI_MOSI_PIN GPIO_PINS_7

/** @brief 为 addr 实时诊断采样等 RC 稳定的时间（5 ms≈10.6τ）。 */
#define BT_DIP_SETTLE_WAIT_MS 5U

/*----------------------------------------------------------------------------*/
/* 时基与故障处理                                                             */
/*----------------------------------------------------------------------------*/

void SysTick_Handler(void)
{
    ++s_tick_ms;
}

uint32_t board_tick_get(void)
{
    return s_tick_ms;
}

_Noreturn void board_crit_error_(int id)
{
    (void)SEGGER_RTT_printf(0U, "board critical error (%d)\r\n", id);
    for ( ;; ) {
    }
}

void HardFault_Handler(void)
{
    (void)SEGGER_RTT_printf(0U, "HardFault\r\n");
    for ( ;; ) {
    }
}

/*----------------------------------------------------------------------------*/
/* 内部辅助                                                                   */
/*----------------------------------------------------------------------------*/

/** @brief 先拉低并配置 SCK/MOSI，再将 MISO 置为无上下拉输入。 */
static void spi_pins_idle(void)
{
    gpio_init_type gpio_init_struct;

    gpio_bits_reset(GPIOA, SPI_SCK_PIN | SPI_MOSI_PIN);
    gpio_default_para_init(&gpio_init_struct);
    gpio_init_struct.gpio_drive_strength = GPIO_DRIVE_STRENGTH_MODERATE;
    gpio_init_struct.gpio_out_type       = GPIO_OUTPUT_PUSH_PULL;
    gpio_init_struct.gpio_mode           = GPIO_MODE_OUTPUT;
    gpio_init_struct.gpio_pins           = SPI_SCK_PIN | SPI_MOSI_PIN;
    gpio_init_struct.gpio_pull           = GPIO_PULL_NONE;
    gpio_init(GPIOA, &gpio_init_struct);

    gpio_default_para_init(&gpio_init_struct);
    gpio_init_struct.gpio_mode = GPIO_MODE_INPUT;
    gpio_init_struct.gpio_pins = SPI_MISO_PIN;
    gpio_init_struct.gpio_pull = GPIO_PULL_NONE;
    gpio_init(GPIOA, &gpio_init_struct);
}

/*----------------------------------------------------------------------------*/
/* 初始化与清理                                                               */
/*----------------------------------------------------------------------------*/

void bt_tick_init(void)
{
    nvic_priority_group_config(NVIC_PRIORITY_GROUP_4);
    NVIC_SetPriority(SysTick_IRQn,
                     NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 15, 0));
    (void)systick_interrupt_config(1000U);
}

void bt_idle_all(void)
{
    dip_switch_status_t status;

    wk_gpio_config();
    board_pinmap_init();
    /* ctor 不读 GPIO；5 ms 等待为随后 addr 的实时诊断采样提供 RC 稳定时间。 */
    wk_delay_ms(BT_DIP_SETTLE_WAIT_MS);
    status = dip_switch_board_ctor();
    if ( status != DIP_SWITCH_OK ) {
        (void)SEGGER_RTT_printf(0U, "dip_switch_board_ctor failed (%d)\r\n",
                                (int)status);
    }
}

void bt_spi_setup(void)
{
    bt_idle_all();
    wk_spi1_init();
}

void bt_spi_teardown(void)
{
    bt_idle_all();
    spi_enable(SPI1, FALSE);
    crm_periph_reset(CRM_SPI1_PERIPH_RESET, TRUE);
    crm_periph_reset(CRM_SPI1_PERIPH_RESET, FALSE);
    spi_pins_idle();
}
