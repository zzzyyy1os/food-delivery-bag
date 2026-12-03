#ifndef __CONFIG_H
#define __CONFIG_H

/* 从机编号：烧录不同从机时只改这个数字（1、2 或 3），对应卡号自动选择 */
#ifndef SLAVE_NO
#define SLAVE_NO				2
#endif

#if (SLAVE_NO < 1) || (SLAVE_NO > 3)
#error "SLAVE_NO must be 1..3"
#endif

/* 三张卡片对应的UID，必须与master的SlaveUidList顺序一致 */
#define SLAVE_UID_CARD1			{0x04, 0x84, 0x16, 0xAA, 0x87, 0x26, 0x81}
#define SLAVE_UID_CARD2			{0x04, 0xCF, 0x11, 0xAA, 0x87, 0x26, 0x81}
#define SLAVE_UID_CARD3			{0x04, 0xBD, 0xFA, 0xA9, 0x87, 0x26, 0x81}

/* 根据SLAVE_NO选择本机的卡片UID */
#if SLAVE_NO == 1
#define SLAVE_UID				SLAVE_UID_CARD1
#elif SLAVE_NO == 2
#define SLAVE_UID				SLAVE_UID_CARD2
#elif SLAVE_NO == 3
#define SLAVE_UID				SLAVE_UID_CARD3
#endif

/* 卡片UID长度，必须与master端一致 */
#define SLAVE_UID_LEN			7

#if (SLAVE_UID_LEN < 1) || (SLAVE_UID_LEN > 10)
#error "SLAVE_UID_LEN must be 1..10"
#endif

/* 应用层数据包布局，与master端保持一致 */
#define NRF_APP_PACKET_WIDTH	12u
#define NRF_APP_CMD_INDEX		0u
#define NRF_APP_UID_LEN_INDEX	1u
#define NRF_APP_UID_OFFSET		2u
#define NRF_APP_UID_MAX			10u

/* 应用层命令 */
#define NRF_CMD_LED_ON			0x01u		/* 点亮本机LED */
#define NRF_CMD_LED_OFF			0x02u		/* 熄灭本机LED */

#endif
