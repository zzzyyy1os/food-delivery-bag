#ifndef __PN532_CONFIG_H__
#define __PN532_CONFIG_H__

#define PN532_UART                  huart2
#define PN532_ACK_TIMEOUT_MS        100u
#define PN532_RESPONSE_TIMEOUT_MS   500u

/* 硬件复位后HSU可能需要唤醒序列，保持自动唤醒开启 */
#define PN532_AUTO_WAKEUP           1

#define PN532_MAX_DATA_LEN          64u
#define PN532_UID_MAX               10u

/* 硬件复位：RSTPDN为低电平复位，拉高正常工作 */
#define PN532_USE_RST_PIN           1
#define PN532_RST_PORT              GPIOD
#define PN532_RST_PIN               GPIO_PIN_7
#define PN532_RST_CLK_ENABLE()      __HAL_RCC_GPIOD_CLK_ENABLE()

#endif
