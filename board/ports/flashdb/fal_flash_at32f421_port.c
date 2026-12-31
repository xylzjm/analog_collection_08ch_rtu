#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "at32f421_flash.h"

/* 先包含 fdb_cfg.h 再包含 fal.h：elog 的 log_* 先就位，随后被 FAL 静默覆盖
 * （fal_def.h 先 undef 再重新定义），与中间件各 TU 一致。 */
#include "fdb_cfg.h"

#include "fal.h"

/** @brief 长时间擦除/编程循环中的喂狗钩子。 */
#define WATCHDOG_FEED() ((void)0)

/*----------------------------------------------------------------------------*/
/* 范围检查与初始化                                                           */
/*----------------------------------------------------------------------------*/

/** @brief 检查请求范围；先比较剩余长度，避免 offset + size 回绕。 */
static int in_range(long offset, size_t size)
{
    size_t const len = at32f421_onchip_flash.len;

    return (offset >= 0L)
           && ((size_t)offset <= len)
           && (size <= len - (size_t)offset);
}

/** @brief 初始化成功；时钟与引脚已由板级负责。 */
static int init(void)
{
    return 1;
}

/*----------------------------------------------------------------------------*/
/* 闪存读写与擦除                                                             */
/*----------------------------------------------------------------------------*/

/** @brief 通过内存映射地址读取片上闪存。 */
static int read(long offset, uint8_t* buf, size_t size)
{
    uint32_t addr;

    if ( !in_range(offset, size) ) {
        return -1;
    }
    addr = at32f421_onchip_flash.addr + (uint32_t)offset;

    memcpy(buf, (const void*)addr, size);
    return (int)size;
}

/**
 * @brief 逐字节编程以匹配 KV 写入粒度，写后回读校验。
 * @note 失败时重新锁定闪存，不直接返回未锁定的错误状态。
 */
static int write(long offset, const uint8_t* buf, size_t size)
{
    uint32_t addr;
    size_t i;

    if ( !in_range(offset, size) ) {
        return -1;
    }
    addr = at32f421_onchip_flash.addr + (uint32_t)offset;

    flash_unlock();
    for ( i = 0; i < size; ++i ) {
        if ( flash_byte_program(addr + (uint32_t)i, buf[i])
             != FLASH_OPERATE_DONE ) {
            flash_lock();
            return -1;
        }
        WATCHDOG_FEED();
    }

    if ( memcmp((const void*)addr, buf, size) != 0 ) {
        flash_lock();
        return -1;
    }
    flash_lock();
    return (int)size;
}

/**
 * @brief 校验块对齐与范围，再按块擦除。
 * @note 块对齐防止擦出请求范围；失败时重新锁定闪存。
 */
static int erase(long offset, size_t size)
{
    uint32_t addr;
    size_t const blk_size = at32f421_onchip_flash.blk_size;
    size_t erased;

    if ( !in_range(offset, size)
         || (((size_t)offset % blk_size) != 0U)
         || ((size % blk_size) != 0U) ) {
        return -1;
    }
    addr = at32f421_onchip_flash.addr + (uint32_t)offset;

    flash_unlock();
    for ( erased = 0; erased < size; erased += blk_size ) {
        if ( flash_sector_erase(addr + (uint32_t)erased)
             != FLASH_OPERATE_DONE ) {
            flash_lock();
            return -1;
        }
        WATCHDOG_FEED();
    }
    flash_lock();
    return (int)size;
}

/*----------------------------------------------------------------------------*/
/* FAL 设备绑定                                                               */
/*----------------------------------------------------------------------------*/

/** @brief 片上闪存设备及其端口绑定；定义在操作函数之后。 */
const struct fal_flash_dev at32f421_onchip_flash = {
    .name     = "at32f421_onchip",
    .addr     = 0x08000000,
    .len      = 64 * 1024,
    .blk_size = 1024,
    .ops      = {init, read, write, erase},
    /* 设备名与分区表一致；写粒度唯一取自 FDB_WRITE_GRAN。 */
    .write_gran = FDB_WRITE_GRAN};
