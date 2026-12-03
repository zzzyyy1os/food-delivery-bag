#include <string.h>

#include "usart.h"
#include "pn532.h"

/* ---------------------------- 帧常量 ------------------------------------ */
#define PN532_PREAMBLE          0x00u
#define PN532_STARTCODE1        0x00u
#define PN532_STARTCODE2        0xFFu
#define PN532_POSTAMBLE         0x00u
#define PN532_TFI_HOST          0xD4u
#define PN532_TFI_PN532         0xD5u

#define PN532_FRAME_BUF_SIZE    (PN532_MAX_DATA_LEN + 8u)

/* ---------------------------- 命令码 ------------------------------------ */
#define PN532_CMD_GET_FIRMWARE_VERSION      0x02u
#define PN532_CMD_SAM_CONFIGURATION         0x14u
#define PN532_CMD_RFCONFIGURATION           0x32u
#define PN532_CMD_IN_LIST_PASSIVE_TARGET    0x4Au

/* HSU 唤醒序列：0x55 0x55 + 14 个 0x00 */
static const uint8_t s_wakeup[16] = {
    0x55u, 0x55u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
};

/* ======================== 底层 UART 收发 ================================ */

static uint32_t pn532_remaining_ms(uint32_t deadline)
{
    int32_t remain = (int32_t)(deadline - HAL_GetTick());
    return (remain > 0) ? (uint32_t)remain : 0u;
}

static pn532_status_t pn532_uart_write(const uint8_t *data, uint16_t len)
{
    if (HAL_UART_Transmit(&PN532_UART, (uint8_t *)data, len, PN532_ACK_TIMEOUT_MS) != HAL_OK) {
        return PN532_ERR_TIMEOUT;
    }
    return PN532_OK;
}

static pn532_status_t pn532_uart_read_byte(uint8_t *byte, uint32_t deadline)
{
    uint32_t remain = pn532_remaining_ms(deadline);

    if (remain == 0u) {
        return PN532_ERR_TIMEOUT;
    }
    if (HAL_UART_Receive(&PN532_UART, byte, 1u, remain) != HAL_OK) {
        return PN532_ERR_TIMEOUT;
    }
    return PN532_OK;
}

/* 清空接收缓冲：直到连续 2 ms 没有新字节（最多丢弃 256 字节） */
static void pn532_flush_rx(void)
{
    uint8_t dummy;

    for (uint16_t i = 0u; i < 256u; i++) {
        if (HAL_UART_Receive(&PN532_UART, &dummy, 1u, 2u) != HAL_OK) {
            break;
        }
    }
}

/* 组帧并发送（with_wakeup 非 0 时在帧前拼 16 字节唤醒序列，一次发送） */
static pn532_status_t pn532_write_frame(const uint8_t *data, uint8_t data_len, uint8_t with_wakeup)
{
    uint8_t frame[sizeof(s_wakeup) + PN532_FRAME_BUF_SIZE];
    uint8_t len;
    uint8_t dcs;
    uint16_t n = 0u;

    if ((data_len == 0u) || (data_len > PN532_MAX_DATA_LEN)) {
        return PN532_ERR_PARAM;
    }

    if (with_wakeup != 0u) {
        memcpy(frame, s_wakeup, sizeof(s_wakeup));
        n = (uint16_t)sizeof(s_wakeup);
    }

    len = (uint8_t)(data_len + 1u);   /* LEN = TFI + 数据 */

    frame[n++] = PN532_PREAMBLE;
    frame[n++] = PN532_STARTCODE1;
    frame[n++] = PN532_STARTCODE2;
    frame[n++] = len;
    frame[n++] = (uint8_t)(~len + 1u);                  /* LCS */

    dcs = PN532_TFI_HOST;
    frame[n++] = PN532_TFI_HOST;
    for (uint8_t i = 0u; i < data_len; i++) {
        frame[n++] = data[i];
        dcs = (uint8_t)(dcs + data[i]);
    }
    frame[n++] = (uint8_t)(~dcs + 1u);                  /* DCS */
    frame[n++] = PN532_POSTAMBLE;

    return pn532_uart_write(frame, n);
}

/**
 * @brief  读取一帧（数据帧或 ACK 帧），读取前跳过杂散字节直到 00 00 FF。
 */
static pn532_status_t pn532_read_frame(uint8_t *data, uint8_t *data_len,
                                       uint8_t *is_ack, uint32_t timeout_ms)
{
    uint32_t deadline = HAL_GetTick() + timeout_ms;
    uint32_t window = 0u;
    uint8_t b, len, lcs, sum, dcs;
    pn532_status_t r;

    /* 1) 同步到 00 00 FF */
    for (;;) {
        r = pn532_uart_read_byte(&b, deadline);
        if (r != PN532_OK) {
            return r;
        }
        window = ((window << 8) | b) & 0xFFFFFFu;
        if (window == 0x0000FFu) {
            break;
        }
    }

    /* 2) LEN / LCS */
    r = pn532_uart_read_byte(&len, deadline);
    if (r != PN532_OK) {
        return r;
    }
    r = pn532_uart_read_byte(&lcs, deadline);
    if (r != PN532_OK) {
        return r;
    }

    /* ACK 帧：00 00 FF 00 FF 00 */
    if ((len == 0x00u) && (lcs == 0xFFu)) {
        r = pn532_uart_read_byte(&b, deadline);
        if (r != PN532_OK) {
            return r;
        }
        *is_ack = 1u;
        *data_len = 0u;
        return PN532_OK;
    }

    /* NACK/错误帧：00 00 FF FF 00 00 */
    if ((len == 0xFFu) && (lcs == 0x00u)) {
        (void)pn532_uart_read_byte(&b, deadline);
        return PN532_ERR_ACK;
    }

    /* 3) 长度与校验和 */
    if (((uint16_t)len + (uint16_t)lcs) != 0x100u) {
        return PN532_ERR_FRAME;
    }
    if ((len < 1u) || (len > (PN532_MAX_DATA_LEN + 1u))) {
        return PN532_ERR_FRAME;
    }

    /* 4) 数据 + DCS */
    sum = 0u;
    for (uint8_t i = 0u; i < len; i++) {
        r = pn532_uart_read_byte(&data[i], deadline);
        if (r != PN532_OK) {
            return r;
        }
        sum = (uint8_t)(sum + data[i]);
    }
    r = pn532_uart_read_byte(&dcs, deadline);
    if (r != PN532_OK) {
        return r;
    }
    if ((uint8_t)(sum + dcs) != 0x00u) {
        return PN532_ERR_FRAME;
    }

    (void)pn532_uart_read_byte(&b, deadline);   /* postamble，不校验 */

    *is_ack = 0u;
    *data_len = len;
    return PN532_OK;
}

/* 发送一条命令并等待 ACK + 响应（with_wakeup 指定是否带唤醒序列） */
static pn532_status_t pn532_try_command(const uint8_t *cmd, uint8_t cmd_len,
                                        uint8_t *resp, uint8_t *resp_len, uint8_t with_wakeup)
{
    uint8_t frame[PN532_FRAME_BUF_SIZE];
    uint8_t len = 0u;
    uint8_t is_ack = 0u;
    uint32_t deadline;
    pn532_status_t r;

    /* 清掉可能残留的上一帧数据，避免迟到的响应打乱本次通信 */
    pn532_flush_rx();

    r = pn532_write_frame(cmd, cmd_len, with_wakeup);
    if (r != PN532_OK) {
        return r;
    }

    /* 1) 等待 ACK */
    r = pn532_read_frame(frame, &len, &is_ack, PN532_ACK_TIMEOUT_MS);
    if (r != PN532_OK) {
        pn532_flush_rx();
        return (r == PN532_ERR_TIMEOUT) ? PN532_ERR_ACK : r;
    }
    if (is_ack == 0u) {
        pn532_flush_rx();
        return PN532_ERR_ACK;
    }

    /* 2) 等待响应帧（忽略多余的 ACK） */
    deadline = HAL_GetTick() + PN532_RESPONSE_TIMEOUT_MS;
    for (;;) {
        uint32_t remain = pn532_remaining_ms(deadline);

        if (remain == 0u) {
            pn532_flush_rx();
            return PN532_ERR_TIMEOUT;
        }
        r = pn532_read_frame(frame, &len, &is_ack, remain);
        if (r != PN532_OK) {
            pn532_flush_rx();
            return r;
        }
        if (is_ack == 0u) {
            break;
        }
    }

    /* 3) 校验 TFI 与响应码（响应码 = 命令码 + 1） */
    if ((len < 2u) || (frame[0] != PN532_TFI_PN532) ||
        (frame[1] != (uint8_t)(cmd[0] + 1u))) {
        pn532_flush_rx();
        return PN532_ERR_RESPONSE;
    }

    if (resp_len != NULL) {
        *resp_len = (uint8_t)(len - 2u);
    }
    if ((resp != NULL) && (len > 2u)) {
        memcpy(resp, frame + 2u, (size_t)(len - 2u));
    }
    return PN532_OK;
}

/* 自动唤醒：先直接发；收不到 ACK 再带唤醒序列重试一次 */
static pn532_status_t pn532_command(const uint8_t *cmd, uint8_t cmd_len,
                                    uint8_t *resp, uint8_t *resp_len)
{
    pn532_status_t r;

    r = pn532_try_command(cmd, cmd_len, resp, resp_len, 0u);
#if PN532_AUTO_WAKEUP
    if (r == PN532_ERR_ACK) {
        r = pn532_try_command(cmd, cmd_len, resp, resp_len, 1u);
    }
#endif
    return r;
}

/* SAMConfiguration：正常模式（Mode=0x01, Timeout=0x14, IRQ=0x01） */
static pn532_status_t pn532_sam_config(void)
{
    uint8_t cmd[4] = { PN532_CMD_SAM_CONFIGURATION, 0x01u, 0x14u, 0x01u };

    return pn532_command(cmd, sizeof(cmd), NULL, NULL);
}

/* RFConfiguration 配置项 5：MxRtyATR, MxRtyPSL, MxRtyPassiveActivation */
static pn532_status_t pn532_set_passive_retries(uint8_t retries)
{
    uint8_t cmd[5] = { PN532_CMD_RFCONFIGURATION, 0x05u, 0xFFu, 0x01u, retries };

    return pn532_command(cmd, sizeof(cmd), NULL, NULL);
}

/* ======================== 对外接口 ====================================== */

#if PN532_USE_RST_PIN
static void pn532_hw_reset(void)
{
    GPIO_InitTypeDef gpio = {0};

    PN532_RST_CLK_ENABLE();

    gpio.Pin = PN532_RST_PIN;
    gpio.Mode = GPIO_MODE_OUTPUT_PP;
    gpio.Pull = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(PN532_RST_PORT, &gpio);

    HAL_GPIO_WritePin(PN532_RST_PORT, PN532_RST_PIN, GPIO_PIN_RESET);
    HAL_Delay(20u);
    HAL_GPIO_WritePin(PN532_RST_PORT, PN532_RST_PIN, GPIO_PIN_SET);
    HAL_Delay(100u);
}
#endif

pn532_status_t pn532_init(void)
{
    pn532_status_t r = PN532_ERR_TIMEOUT;

#if PN532_USE_RST_PIN
    pn532_hw_reset();
#endif

    pn532_flush_rx();

    /* 上电后模块可能需要一点时间，失败重试 3 次 */
    for (uint8_t i = 0u; i < 3u; i++) {
        r = pn532_sam_config();
        if (r == PN532_OK) {
            break;
        }
        HAL_Delay(50u);
    }
    if (r != PN532_OK) {
        return r;
    }

    /* 默认 0xFF 是无限重试，无卡时寻卡会一直不返回；设为 1 */
    return pn532_set_passive_retries(1u);
}

pn532_status_t pn532_get_firmware_version(uint8_t fw[4])
{
    uint8_t cmd[1] = { PN532_CMD_GET_FIRMWARE_VERSION };
    uint8_t buf[8];
    uint8_t len = 0u;
    pn532_status_t r;

    if (fw == NULL) {
        return PN532_ERR_PARAM;
    }

    /* 响应：D5 03 IC Ver Rev Support */
    r = pn532_command(cmd, sizeof(cmd), buf, &len);
    if (r != PN532_OK) {
        return r;
    }
    if (len < 4u) {
        return PN532_ERR_RESPONSE;
    }

    memcpy(fw, buf, 4u);
    return PN532_OK;
}

pn532_status_t pn532_list_passive_target(pn532_target_t *target)
{
    /* MaxTg=1, BrTy=0x00（106 kbps Type A）。不要追加 InitData，
     * 部分固件会把它当 SENS_RES 过滤条件，导致有卡也找不到。 */
    uint8_t cmd[3] = { PN532_CMD_IN_LIST_PASSIVE_TARGET, 0x01u, 0x00u };
    uint8_t buf[PN532_FRAME_BUF_SIZE];
    uint8_t len = 0u;
    pn532_status_t r;

    if (target == NULL) {
        return PN532_ERR_PARAM;
    }

    /* 响应：D5 4B NbTg [Tg SENS_RES(2) SEL_RES UIDLen UID ...] */
    r = pn532_command(cmd, sizeof(cmd), buf, &len);
    if (r != PN532_OK) {
        return r;
    }
    if (len < 1u) {
        return PN532_ERR_RESPONSE;
    }
    if (buf[0] == 0u) {
        return PN532_ERR_NO_CARD;
    }
    if (len < 6u) {
        return PN532_ERR_RESPONSE;
    }

    target->sens_res[0] = buf[2];
    target->sens_res[1] = buf[3];
    target->sel_res = buf[4];

    {
        uint8_t uid_len = buf[5];

        if ((uid_len == 0u) || (uid_len > PN532_UID_MAX) || ((uint16_t)(6u + uid_len) > len)) {
            return PN532_ERR_RESPONSE;
        }
        target->uid_len = uid_len;
        memcpy(target->uid, buf + 6u, uid_len);
    }

    return PN532_OK;
}
