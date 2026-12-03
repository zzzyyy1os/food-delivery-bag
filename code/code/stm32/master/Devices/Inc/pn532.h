#ifndef PN532_H
#define PN532_H

#include <stdint.h>

#include "pn532_config.h"

/* 返回值：0 成功，负数为错误码 */
typedef enum {
    PN532_OK = 0,
    PN532_ERR_PARAM = -1,      /* 参数错误 */
    PN532_ERR_TIMEOUT = -2,    /* 等待响应超时 */
    PN532_ERR_ACK = -3,        /* 收不到 ACK（通信异常或模块休眠） */
    PN532_ERR_FRAME = -4,      /* 帧格式/校验和错误 */
    PN532_ERR_RESPONSE = -5,   /* 响应内容与预期不符 */
    PN532_ERR_NO_CARD = -6,    /* 寻卡未检测到卡片 */
} pn532_status_t;

/* 寻卡结果 */
typedef struct {
    uint8_t uid_len;                /* UID 长度：4 / 7 / 10 */
    uint8_t uid[PN532_UID_MAX];     /* UID 字节 */
    uint8_t sens_res[2];            /* ATQA（SENS_RES） */
    uint8_t sel_res;                /* SAK（SEL_RES）：Classic 通常 0x08 */
} pn532_target_t;

/**
 * @brief  初始化：SAMConfiguration 正常模式 + 寻卡重试次数设为 1。
 * @retval PN532_OK 成功
 * @note   调用前串口必须已按 115200 8N1 初始化完毕。
 */
pn532_status_t pn532_init(void);

/**
 * @brief  读取固件版本。
 * @param  fw 输出 4 字节：{IC, Ver, Rev, Support}，例如 32 01 06 07
 * @retval PN532_OK 成功
 */
pn532_status_t pn532_get_firmware_version(uint8_t fw[4]);

/**
 * @brief  寻卡（106 kbps ISO14443A），并输出 UID。
 * @param  target 输出卡片信息；成功时 target->uid / uid_len 有效
 * @retval PN532_OK 找到卡片
 * @retval PN532_ERR_NO_CARD 未检测到卡片
 * @note   只支持 13.56 MHz ISO14443A（MIFARE Classic / NTAG / Ultralight）。
 */
pn532_status_t pn532_list_passive_target(pn532_target_t *target);

#endif
