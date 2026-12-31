/*
 * This file is part of the EasyLogger Library.
 *
 * Copyright (c) 2015, Armink, <armink.ztl@gmail.com>
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files (the
 * 'Software'), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED 'AS IS', WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include <elog.h>

#include "SEGGER_RTT.h"

/*----------------------------------------------------------------------------*/
/* 初始化与输出                                                               */
/*----------------------------------------------------------------------------*/

ElogErrCode elog_port_init(void)
{
    ElogErrCode result = ELOG_NO_ERR;

    /* RTT 已在 log_init() 中就绪，此回调无需初始化资源。 */
    return result;
}

ElogErrCode elog_port_deinit(void)
{
    return ELOG_NO_ERR;
}

void elog_port_output(const char* log, size_t size)
{
    /* NO_BLOCK_SKIP：RTT 缓冲不足时跳过写入，不阻塞调用。 */
    (void)SEGGER_RTT_Write(0U, log, (unsigned)size);
}

/*----------------------------------------------------------------------------*/
/* 输出锁                                                                     */
/*----------------------------------------------------------------------------*/

void elog_port_output_lock(void)
{
    /* 有意为空：QV 协作调度且禁止 ISR 日志；改变边界时须补临界区。 */
}

void elog_port_output_unlock(void)
{
    /* 与锁定端口一样有意为空；使用边界见 README。 */
}

/*----------------------------------------------------------------------------*/
/* 附加信息                                                                   */
/*----------------------------------------------------------------------------*/

const char* elog_port_get_time(void)
{
    /* 当前格式仅含级别与标签，时间、进程与线程信息均返回空串。 */
    return "";
}

const char* elog_port_get_p_info(void)
{
    return "";
}

const char* elog_port_get_t_info(void)
{
    return "";
}
