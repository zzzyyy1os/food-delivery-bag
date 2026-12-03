#ifndef __NRF24L01_CONFIG_H
#define __NRF24L01_CONFIG_H

/* SPI模式：0 = 软件模拟SPI，1 = 硬件SPI */
/* 选择硬件SPI时，需要在CubeMX中配置好SPI外设，并保证下面的句柄已初始化 */
#define NRF24L01_USE_HARDWARE_SPI		1

/* 硬件SPI句柄和单字节传输超时（毫秒），软件SPI时忽略 */
#define NRF24L01_SPI_HANDLE				hspi1
#define NRF24L01_SPI_TIMEOUT			1000

/* CE引脚：收发使能 */
#define NRF24L01_CE_PORT				GPIOA
#define NRF24L01_CE_PIN					GPIO_PIN_3
#define NRF24L01_CE_CLK_ENABLE()		__HAL_RCC_GPIOA_CLK_ENABLE()

/* CSN引脚：片选 */
#define NRF24L01_CSN_PORT				GPIOA
#define NRF24L01_CSN_PIN				GPIO_PIN_4
#define NRF24L01_CSN_CLK_ENABLE()		__HAL_RCC_GPIOA_CLK_ENABLE()

/* SCK引脚：SPI时钟（硬件SPI时由SPI1外设驱动，仅作记录） */
#define NRF24L01_SCK_PORT				GPIOA
#define NRF24L01_SCK_PIN				GPIO_PIN_5
#define NRF24L01_SCK_CLK_ENABLE()		__HAL_RCC_GPIOA_CLK_ENABLE()

/* MOSI引脚：SPI主机输出（硬件SPI时由SPI1外设驱动，仅作记录） */
#define NRF24L01_MOSI_PORT				GPIOA
#define NRF24L01_MOSI_PIN				GPIO_PIN_7
#define NRF24L01_MOSI_CLK_ENABLE()		__HAL_RCC_GPIOA_CLK_ENABLE()

/* MISO引脚：SPI主机输入（硬件SPI时由SPI1外设驱动，仅作记录） */
#define NRF24L01_MISO_PORT				GPIOA
#define NRF24L01_MISO_PIN				GPIO_PIN_6
#define NRF24L01_MISO_CLK_ENABLE()		__HAL_RCC_GPIOA_CLK_ENABLE()

#define NRF24L01_GPIO_CLK_ENABLE()		do {	\
											NRF24L01_CE_CLK_ENABLE();	\
											NRF24L01_CSN_CLK_ENABLE();	\
											NRF24L01_SCK_CLK_ENABLE();	\
											NRF24L01_MOSI_CLK_ENABLE();	\
											NRF24L01_MISO_CLK_ENABLE();	\
										} while (0)


/* 通信参数 */
/* 收发双方必须保持一致，否则无法进行通信 */

/* 发送数据包宽度，范围：1~32字节，需与config.h中的NRF_APP_PACKET_WIDTH一致 */
#define NRF24L01_TX_PACKET_WIDTH		12

/* 接收通道0数据包宽度，范围：1~32字节，需与config.h中的NRF_APP_PACKET_WIDTH一致 */
#define NRF24L01_RX_PACKET_WIDTH		12

/* 发送地址初值，固定5字节，运行时可通过全局数组NRF24L01_TxAddress修改 */
#define NRF24L01_TX_ADDRESS_INIT		{0x11, 0x22, 0x33, 0x44, 0x55}

/* 接收通道0地址初值，固定5字节，运行时可通过全局数组NRF24L01_RxAddress修改 */
#define NRF24L01_RX_ADDRESS_INIT		{0x11, 0x22, 0x33, 0x44, 0x55}

/* 发送时循环读取状态寄存器的次数，用于超时判断，具体值可以实测确定 */
#define NRF24L01_SEND_TIMEOUT			10000

/* 通信参数 */
/* 寄存器初值 */

/* 配置寄存器：不屏蔽中断，使能CRC，CRC为1字节，PWR_UP = 0，PRIM_RX = 0 */
#define NRF24L01_INIT_CONFIG			0x08

/* 使能自动应答，开启接收通道0~通道5的自动应答 */
#define NRF24L01_INIT_EN_AA				0x3F

/* 使能接收通道，只开启接收通道0 */
#define NRF24L01_INIT_EN_RXADDR			0x01

/* 设置地址宽度，地址宽度为5字节，驱动程序按5字节地址编写，请勿修改 */
#define NRF24L01_INIT_SETUP_AW			0x03

/* 设置自动重传，间隔250us，重传3次 */
#define NRF24L01_INIT_SETUP_RETR		0x03

/* 射频通道，频率为(2400 + 2)MHz = 2.402GHz */
#define NRF24L01_INIT_RF_CH				0x02

/* 射频设置，通信速率为2Mbps，发射功率为0dBm */
#define NRF24L01_INIT_RF_SETUP			0x0E

/* 寄存器初值 */


#endif
