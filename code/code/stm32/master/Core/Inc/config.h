#ifndef __CONFIG_H
#define __CONFIG_H

#include <stdint.h>

/* 从机数量，同时也是SlaveUidList数组的长度，上位机命令 x 的范围为 1..SLAVE_COUNT */
#define SLAVE_COUNT				3

/* 卡片UID长度：MIFARE Classic通常为4字节，NTAG等为7字节，最大10字节 */
#define SLAVE_UID_LEN			7

#if (SLAVE_UID_LEN < 1) || (SLAVE_UID_LEN > 10)
#error "SLAVE_UID_LEN must be 1..10"
#endif

/* 上位机命令中的从机编号是一位数字，因此从机数量不能超过9 */
#if (SLAVE_COUNT < 1) || (SLAVE_COUNT > 9)
#error "SLAVE_COUNT must be 1..9"
#endif

/* 所有从机的卡片UID，定义在config.c中，顺序决定按键轮询的顺序 */
extern const uint8_t SlaveUidList[SLAVE_COUNT][SLAVE_UID_LEN];

/* 应用层数据包布局：[0]=命令，[1]=UID长度，[2..11]=UID，不足补0 */
#define NRF_APP_PACKET_WIDTH	12u
#define NRF_APP_CMD_INDEX		0u
#define NRF_APP_UID_LEN_INDEX	1u
#define NRF_APP_UID_OFFSET		2u
#define NRF_APP_UID_MAX			10u

/* 应用层命令 */
#define NRF_CMD_LED_ON			0x01u		/* 点亮指定UID从机的LED */
#define NRF_CMD_LED_OFF			0x02u		/* 熄灭指定UID从机的LED */

#endif
