/**
 * wlw_http —— ESP32-S3 智能外卖箱（直连自建服务器）
 *
 * 与旧版 wlw.ino 的区别：
 *   - 不再连 OneNET，改为 HTTP + JSON 直连 http://47.122.112.204
 *   - 每 REPORT_INTERVAL_MS 上报位置/安全/工作状态，响应里带回排队指令
 *   - 处理 new_order / delivered / order_cancelled / alarm_ack 四类指令并回执
 *   - 串口（UART1）收到 "NNFF" 立即上报危险事件；收到 "safe" 恢复正常
 *   - 新单时 UART2 发 "AA x FF"，送达后发 "BB x FF"，并播放 use/take 提示音
 *   - MPU6050（I2C 47/48）检测姿态，相对开机姿态倾斜过大即上报不安全
 *
 * 依赖：
 *   - esp32 by Espressif Systems 4.0.0
 *   - ArduinoJson 7.x
 *   - ESP32-audioI2S-master 4.0.1
 *
 * 板卡：ESP32S3 Dev Module
 *   Flash Size 16MB / PSRAM OPI / Partition 16M Flash (3MB APP/9.9MB FATFS)
 */

#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <SPI.h>
#include <SD.h>
#include <FS.h>
#include <Wire.h>
#include <time.h>
#include "Audio.h"

/* ============================================================
 * 1. 参数配置（按需修改）
 * ============================================================ */

/* ---------- WiFi ---------- */
#define WIFI_SSID          "M245_D3F1"
#define WIFI_PASSWORD      "Ab028076"

/* ---------- 自建服务器 ---------- */
#define SERVER_HOST        "47.122.112.204"
#define SERVER_PORT        80
/* 管理后台「设备」页创建时生成，换 Key 后记得同步修改 */
#define DEVICE_KEY         "dv_lXHyHYC8yZvWyKa6TzKK8IXyAFn2UIDC"

/* ---------- 周期 ---------- */
#define REPORT_INTERVAL_MS   5000    /* 上报 + 拉取指令 */
#define HTTP_TIMEOUT_MS      4000
#define ALARM_THROTTLE_MS    10000   /* 同类告警最短间隔，避免刷屏 */
#define STATUS_LOG_MS        30000

/* ---------- 默认位置（未接 GPS 时上报此坐标，WGS-84） ---------- */
#define POSITION_LONGITUDE   113.03087
#define POSITION_LATITUDE    34.75855

/* ---------- SD 卡提示音 ---------- */
#define MP3_FILE_DEL_FMT     "voice/del%d.mp3"    /* delivered：del1 ~ del3 */
#define MP3_FILE_TAKE_FMT    "voice/take%d.mp3"   /* 紧跟 del：take1 ~ take3 */
#define MP3_FILE_USE_FMT     "voice/use%d.mp3"    /* new_order：use1 ~ use3 */
#define MP3_FILE_ERR_FMT     "voice/err%d.mp3"    /* CCFF：err1 ~ err3 */
#define MP3_FILE_SUCCESS     "voice/success.mp3"  /* SSFF */
#define MP3_FILE_HELP        "voice/help.mp3"     /* NNFF */
#define AUDIO_VOLUME         21          /* 0~21 */
#define PLAY_START_GRACE_MS  3000        /* 提示音迟迟不起播（文件缺失等）时的判定宽限 */

/* ---------- 与 master 的串口链路 ---------- */
/* 按实际接线修改；默认用 UART1 的空闲引脚，避免和 SD/I2S 冲突 */
#define LINK_RX_PIN          18
#define LINK_TX_PIN          17
#define LINK_BAUD            115200

/* ---------- 分格指令串口（UART2） ---------- */
/* GPIO15/16 避开了 SD(9~13)、I2S(40~42)、链路串口(17/18)、USB(19/20)、日志(43/44) */
#define DISP_TX_PIN          15
#define DISP_RX_PIN          16
#define DISP_BAUD            115200
#define DISP_SLOT_COUNT      3

/* ---------- MPU6050 姿态检测（I2C） ---------- */
/* GPIO47/48 为 S3 的空闲脚；若开发板 GPIO48 板载 RGB 灯，灯可能乱闪，可换成 GPIO4/5 */
#define MPU_SDA_PIN          47
#define MPU_SCL_PIN          48
#define MPU_I2C_ADDR         0x68
#define MPU_POLL_MS          50        /* 采样周期 */
#define TILT_UNSAFE_DEG      50.0f     /* 相对开机姿态倾斜超过 50° 判为不安全 */
#define TILT_SAFE_DEG        30.0f     /* 回到 30° 以内并保持一段时间才恢复 */
#define TILT_UNSAFE_HOLD_MS  1000
#define TILT_SAFE_HOLD_MS    2000

/* ---------- 硬件引脚（与旧版一致） ---------- */
#define SD_MOSI   11
#define SD_MISO   9
#define SD_SCK    13
#define SD_CS     10

#define I2S_BCLK  41
#define I2S_LRC   42
#define I2S_DOUT  40

#define SD_SPEED_HZ         400000    /* 默认 400kHz 挂载，长线/弱供电下最稳 */
#define SD_LOW_SPEED_HZ     200000
#define SD_FALLBACK_HZ      100000

/* ============================================================
 * 2. 日志端口（USB CDC + UART0 同时输出）
 * ============================================================ */

class LogPort : public Print {
public:
    void begin(unsigned long baud) {
        Serial.begin(baud);
#if ARDUINO_USB_CDC_ON_BOOT
        Serial0.begin(baud);
#endif
    }

    size_t write(uint8_t c) override {
        size_t n = 0;
#if ARDUINO_USB_CDC_ON_BOOT
        n += Serial0.write(c);
#endif
        n += Serial.write(c);
        return n;
    }
};

static LogPort LOG;

/* ============================================================
 * 3. 全局状态
 * ============================================================ */

static Audio  audio;
static HardwareSerial LinkSerial(1);
static HardwareSerial DispSerial(2);

static bool   safeState     = true;      /* 开机默认安全 */
static bool   workedState   = true;
static double positionLon   = POSITION_LONGITUDE;
static double positionLat   = POSITION_LATITUDE;

static bool   hasOrder      = false;
static int    orderId       = 0;
static String orderNo;
static String orderAddress;
static double destLng       = 0.0;
static double destLat       = 0.0;

static int    nextSlot   = 1;       /* 下一单用第几格：1→2→3→1… */
static int    orderSlot  = 1;       /* 最近一单的格子 */

struct SlotRec { String orderNo; int slot; };
static SlotRec slotRec[DISP_SLOT_COUNT];
static int     slotRecIdx = 0;

/* 订单 → 卡号回传：失败时挂起，随每次上报重试（最多 20 次） */
static bool     slotReportPending = false;
static int      slotReportOrderId = 0;
static int      slotReportSlot    = 0;
static uint8_t  slotReportTries   = 0;

/* 播报时序：delX.mp3 播完 → 发 BB → 播 takeX.mp3 */
enum PlayStage : uint8_t { SEQ_IDLE, SEQ_DELIVERED, SEQ_TAKE };
static PlayStage seqStage       = SEQ_IDLE;
static int       seqSlot        = 1;
static int       lastBbSlot     = 1;   /* 最近一次发 BB 时的格子 */
static uint32_t  seqStartMs     = 0;
static bool      seqRunningSeen = false;
static volatile bool audioEofFlag = false;

static uint32_t lastReportMs  = 0;
static uint32_t lastAlarmMs   = 0;
static uint32_t lastStatusMs  = 0;
static uint32_t lastWifiRetryMs = 0;
static uint32_t lastMountMs   = 0;
static bool     sdReady       = false;

static String   linkBuf;
static String   dispBuf;
static String   logInBuf;

/* MPU6050 状态 */
static bool     mpuReady      = false;
static bool     mpuHasRef     = false;
static float    mpuRefX       = 0.0f;   /* 开机时的重力方向（单位向量） */
static float    mpuRefY       = 0.0f;
static float    mpuRefZ       = 1.0f;
static bool     tiltBad       = false;  /* 当前姿态判定为不安全 */
static float    tiltDeg       = 0.0f;   /* 相对开机姿态的夹角 */
static uint32_t mpuLastPollMs = 0;
static uint32_t tiltBadSince  = 0;
static uint32_t tiltOkSince   = 0;
static bool     timeSynced = false;
static uint32_t reportFailCount = 0;

/* ============================================================
 * 4. 工具函数
 * ============================================================ */

static String jsonEscape(const String &in)
{
    String out;
    out.reserve(in.length() + 8);
    for (size_t i = 0; i < in.length(); ++i) {
        char c = in[i];
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[7];
                    snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += c;
                }
        }
    }
    return out;
}

/* 统一的 HTTP 请求；成功返回 HTTP 状态码，失败返回负数 */
static int httpJson(const char *method, const String &path,
                    const String &body, String &response)
{
    if (WiFi.status() != WL_CONNECTED) {
        return -1;
    }
    HTTPClient http;
    String url = String("http://") + SERVER_HOST + ":" + String(SERVER_PORT) + path;
    if (!http.begin(url)) {
        LOG.printf("[http] begin 失败: %s\n", url.c_str());
        return -2;
    }
    http.addHeader("Content-Type", "application/json");
    http.addHeader("X-Device-Key", DEVICE_KEY);
    http.setTimeout(HTTP_TIMEOUT_MS);
    http.setReuse(false);

    int code;
    if (strcmp(method, "POST") == 0) {
        code = http.POST(body);
    } else {
        code = http.GET();
    }
    if (code > 0) {
        response = http.getString();
    }
    http.end();
    return code;
}

/* 接入 GPS 后，在解析到新坐标时调用 */
void setPosition(double lon, double lat)
{
    if (!isnan(lon) && !isnan(lat) && (lon != 0.0 || lat != 0.0)) {
        positionLon = lon;
        positionLat = lat;
    }
}

/* 向分格串口发一行指令，例如 "AA 1 FF\r\n" */
static void sendSlotCommand(const char *tag, int slot)
{
    DispSerial.printf("%s %d FF\r\n", tag, slot);
    LOG.printf("[disp] -> %s %d FF\n", tag, slot);
}

/* 记住「订单号 → 格子」，送达时按单号找回同一格 */
static void rememberSlot(const String &no, int slot)
{
    if (no.isEmpty()) {
        return;
    }
    slotRec[slotRecIdx].orderNo = no;
    slotRec[slotRecIdx].slot    = slot;
    slotRecIdx = (slotRecIdx + 1) % DISP_SLOT_COUNT;
}

static int slotForOrder(const String &no)
{
    for (const SlotRec &r : slotRec) {
        if (!r.orderNo.isEmpty() && r.orderNo == no) {
            return r.slot;
        }
    }
    return orderSlot;
}

/* ============================================================
 * 5. 服务器交互
 * ============================================================ */

static void playAudio(const String &name);
static void playVoice(const char *fmt, int n);
static void pollPlaySequence();

/* 把「订单 → 卡号」回传给服务器；失败则挂起，随每次上报重试 */
static bool reportOrderSlot(int orderId, int slot)
{
    if (orderId <= 0 || slot < 1 || slot > DISP_SLOT_COUNT) {
        return true;
    }
    String path = String("/api/v1/device/orders/") + String(orderId) + "/slot";
    String body = String("{\"slot\":") + String(slot) + "}";
    String response;
    int code = httpJson("POST", path, body, response);
    if (code == 200) {
        slotReportPending = false;
        slotReportTries   = 0;
        LOG.printf("[order] 已回传卡号：订单 %d -> 卡 %d\n", orderId, slot);
        return true;
    }
    slotReportPending = true;
    slotReportOrderId = orderId;
    slotReportSlot    = slot;
    if (slotReportTries < 255) {
        slotReportTries++;
    }
    LOG.printf("[order] 卡号回传失败 code=%d（第 %u 次，稍后重试）\n",
               code, static_cast<unsigned>(slotReportTries));
    return false;
}

static void ackCommand(int id, bool ok)
{
    String response;
    String path = String("/api/v1/device/commands/") + String(id) + "/ack";
    int code = httpJson("POST", path, ok ? "{\"ok\":true}" : "{\"ok\":false}", response);
    if (code != 200) {
        LOG.printf("[http] 指令 %d 回执失败 code=%d\n", id, code);
    }
}

static void handleCommand(JsonObject cmd)
{
    int id = cmd["id"] | 0;
    const char *name = cmd["cmd"] | "";
    JsonObject params = cmd["params"].as<JsonObject>();

    LOG.printf("[cmd] #%d %s\n", id, name);

    if (strcmp(name, "new_order") == 0) {
        orderId      = params["order_id"] | 0;
        orderNo      = params["order_no"].as<String>();
        destLat      = params["destination"]["lat"] | 0.0;
        destLng      = params["destination"]["lng"] | 0.0;
        orderAddress = params["address"].as<String>();
        hasOrder     = true;

        /* 第 1/2/3 单依次用 1/2/3 格，第 4 单回到 1 格 */
        orderSlot = nextSlot;
        nextSlot  = orderSlot % DISP_SLOT_COUNT + 1;
        rememberSlot(orderNo, orderSlot);

        LOG.printf("[order] 新外卖单 %s -> %.6f, %.6f %s（第 %d 格）\n",
                   orderNo.c_str(), destLat, destLng, orderAddress.c_str(), orderSlot);
        sendSlotCommand("AA", orderSlot);
        reportOrderSlot(orderId, orderSlot);
        playVoice(MP3_FILE_USE_FMT, orderSlot);
    } else if (strcmp(name, "delivered") == 0) {
        hasOrder       = false;
        int serverSlot = params["slot"] | 0;
        /* 服务器下发的卡号优先，缺失时按订单号找回 */
        seqSlot        = (serverSlot >= 1 && serverSlot <= DISP_SLOT_COUNT)
                             ? serverSlot
                             : slotForOrder(params["order_no"] | "");
        seqStage       = SEQ_DELIVERED;
        seqStartMs     = millis();
        seqRunningSeen = false;
        audioEofFlag   = false;
        LOG.printf("[order] 已送达 %s（%d 米），第 %d 格\n",
                   (const char *)(params["order_no"] | ""),
                   (int)(params["distance_m"] | 0), seqSlot);
        playVoice(MP3_FILE_DEL_FMT, seqSlot);
    } else if (strcmp(name, "order_cancelled") == 0) {
        hasOrder = false;
        LOG.printf("[order] 订单已取消 %s（卡 %d）\n",
                   (const char *)(params["order_no"] | ""),
                   (int)(params["slot"] | 0));
    } else if (strcmp(name, "alarm_ack") == 0) {
        /* 服务器确认告警后恢复安全状态；姿态仍不安全时保持 false，避免反复报警 */
        if (tiltBad) {
            safeState = false;
            LOG.println("[alarm] 服务器已确认告警，但姿态仍不安全，safe 保持 false");
        } else {
            safeState = true;
            LOG.println("[alarm] 服务器已确认告警，safe 恢复为 true");
        }
    } else {
        LOG.printf("[cmd] 未知指令，忽略\n");
    }

    ackCommand(id, true);
}

static void reportAndPoll()
{
    JsonDocument doc;

    time_t nowSec = time(nullptr);
    if (nowSec > 1700000000) {
        doc["ts"] = static_cast<uint64_t>(nowSec) * 1000ULL;
    }
    doc["position"]["lat"] = positionLat;
    doc["position"]["lng"] = positionLon;
    doc["safe"]   = safeState;
    doc["props"]["worked"] = workedState;
    if (mpuReady) {
        doc["props"]["tilt"] = static_cast<int>(lroundf(tiltDeg));
    }
    if (hasOrder) {
        doc["props"]["order_no"] = orderNo;
    }

    String body;
    serializeJson(doc, body);

    String response;
    int code = httpJson("POST", "/api/v1/device/report", body, response);
    if (code != 200) {
        reportFailCount++;
        if (reportFailCount == 1 || reportFailCount % 12 == 0) {
            LOG.printf("[http] 上报失败 code=%d（已连续 %lu 次）\n",
                       code, static_cast<unsigned long>(reportFailCount));
        }
        return;
    }
    reportFailCount = 0;

    if (slotReportPending && slotReportTries < 20) {
        reportOrderSlot(slotReportOrderId, slotReportSlot);
    }

    JsonDocument res;
    DeserializationError err = deserializeJson(res, response);
    if (err) {
        LOG.printf("[http] 响应解析失败: %s\n", err.c_str());
        return;
    }

    JsonArray commands = res["commands"].as<JsonArray>();
    for (JsonObject cmd : commands) {
        handleCommand(cmd);
    }
}

/* 上报危险事件；detail 为串口文本或按钮提示 */
static void reportAlarm(const char *detail)
{
    uint32_t now = millis();
    if (now - lastAlarmMs < ALARM_THROTTLE_MS) {
        LOG.println("[alarm] 距上次上报不足 10 秒，本次合并");
        return;
    }
    lastAlarmMs = now;

    JsonDocument doc;
    doc["type"]   = "unsafe";
    doc["detail"] = String(detail).substring(0, 180);
    time_t nowSec = time(nullptr);
    if (nowSec > 1700000000) {
        doc["ts"] = static_cast<uint64_t>(nowSec) * 1000ULL;
    }

    String body;
    serializeJson(doc, body);

    String response;
    int code = httpJson("POST", "/api/v1/device/alarm", body, response);
    if (code == 200) {
        LOG.printf("[alarm] 已上报: %s\n", detail);
    } else {
        LOG.printf("[alarm] 上报失败 code=%d\n", code);
    }
}

/* ============================================================
 * 6. 串口链路：接收 master 的 "no safe" / "safe"
 * ============================================================ */

/* NNFF：上报告警，并在由安全转为不安全时播 help.mp3 */
static void triggerUnsafe(const char *source, const char *detail)
{
    bool wasSafe = safeState;
    safeState = false;
    reportAlarm(detail);
    LOG.printf("[%s] 不安全（%s），safe=false\n", source, detail);
    if (wasSafe) {
        playAudio(MP3_FILE_HELP);
    }
}

static void handleLinkLine(String line)
{
    line.trim();
    if (line.isEmpty()) {
        return;
    }
    /* 串口偶发帧错误会在行首带噪声字节，只保留可打印字符再识别 */
    String clean;
    for (size_t i = 0; i < line.length(); ++i) {
        unsigned char ch = static_cast<unsigned char>(line[i]);
        if (ch >= 0x20 && ch <= 0x7E) {
            clean += static_cast<char>(ch);
        }
    }
    clean.replace(" ", "");
    clean.toUpperCase();
    String lower = line;
    lower.toLowerCase();
    LOG.printf("[link] <- %s\n", line.c_str());

    if (clean.indexOf("NNFF") >= 0) {
        triggerUnsafe("link", "NNFF");
    } else if (clean == "SAFE") {
        safeState = true;
    } else if (lower.startsWith("pos ")) {
        /* 可选：master 转发 GPS 坐标，格式 "pos <lon> <lat>" */
        double lon = 0.0, lat = 0.0;
        if (sscanf(line.c_str(), "pos %lf %lf", &lon, &lat) == 2) {
            setPosition(lon, lat);
            LOG.printf("[link] 位置更新 %.6f, %.6f\n", lon, lat);
        }
    }
}

static void pollLinkSerial()
{
    while (LinkSerial.available()) {
        char c = static_cast<char>(LinkSerial.read());
        if (c == '\r') {
            continue;
        }
        if (c == '\n') {
            handleLinkLine(linkBuf);
            linkBuf = "";
        } else if (linkBuf.length() < 96) {
            linkBuf += c;
        }
    }
}

/* ============================================================
 * 6b. 分格串口接收：对端发 "CCFF" 表示取餐失败
 *     调试时默认串口（USB CDC / UART0）发 CCFF 也触发
 * ============================================================ */

static void triggerTakeFailed(const char *source)
{
    LOG.printf("[%s] 取餐失败，播放第 %d 格 err\n", source, lastBbSlot);
    playVoice(MP3_FILE_ERR_FMT, lastBbSlot);
}

static void pollSerialLine(Stream &s, String &buf, const char *tag, bool masterCmds)
{
    while (s.available()) {
        char c = static_cast<char>(s.read());
        if (c == '\r') {
            continue;
        }
        if (c == '\n') {
            String line = buf;
            buf = "";
            line.trim();
            /* 串口偶发帧错误会在行首带噪声字节，只保留可打印字符再识别 */
            String clean;
            for (size_t i = 0; i < line.length(); ++i) {
                unsigned char ch = static_cast<unsigned char>(line[i]);
                if (ch >= 0x20 && ch <= 0x7E) {
                    clean += static_cast<char>(ch);
                }
            }
            clean.replace(" ", "");
            clean.toUpperCase();
            if (clean.isEmpty()) {
                continue;
            }
            LOG.printf("[%s] <- %s\n", tag, line.c_str());

            if (clean.indexOf("CCFF") >= 0) {
                triggerTakeFailed(tag);
            } else if (clean.indexOf("SSFF") >= 0) {
                LOG.printf("[%s] 取餐成功\n", tag);
                playAudio(MP3_FILE_SUCCESS);
            } else if (clean.indexOf("NNFF") >= 0) {
                triggerUnsafe(tag, "NNFF");
            } else if (masterCmds) {
                /* 调试口额外接受 master 的其他指令（safe / pos） */
                handleLinkLine(line);
            }
        } else if (buf.length() < 32) {
            buf += c;
        }
    }
}

static void pollDispSerial()
{
    pollSerialLine(DispSerial, dispBuf, "disp", false);
}

static void pollLogSerial()
{
    pollSerialLine(Serial, logInBuf, "test", true);
#if ARDUINO_USB_CDC_ON_BOOT
    pollSerialLine(Serial0, logInBuf, "test", true);
#endif
}

/* ============================================================
 * 6c. MPU6050 姿态检测（I2C）
 *     以开机时的姿态为基准，倾斜超过阈值且持续一段时间判为不安全
 * ============================================================ */

static bool mpuWriteReg(uint8_t reg, uint8_t val)
{
    Wire.beginTransmission(MPU_I2C_ADDR);
    Wire.write(reg);
    Wire.write(val);
    return Wire.endTransmission() == 0;
}

static bool mpuReadRegs(uint8_t reg, uint8_t *buf, uint8_t len)
{
    Wire.beginTransmission(MPU_I2C_ADDR);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0) {
        return false;
    }
    if (Wire.requestFrom(MPU_I2C_ADDR, len) != len) {
        return false;
    }
    for (uint8_t i = 0; i < len; ++i) {
        buf[i] = Wire.read();
    }
    return true;
}

/* 读一次加速度（单位 g） */
static bool mpuReadAccel(float &fx, float &fy, float &fz)
{
    uint8_t buf[6];
    if (!mpuReadRegs(0x3B, buf, 6)) {
        return false;
    }
    fx = static_cast<int16_t>((buf[0] << 8) | buf[1]) / 16384.0f;
    fy = static_cast<int16_t>((buf[2] << 8) | buf[3]) / 16384.0f;
    fz = static_cast<int16_t>((buf[4] << 8) | buf[5]) / 16384.0f;
    return true;
}

/* 取 20 次平均，把开机时的重力方向记成基准 */
static bool mpuCaptureReference()
{
    float sx = 0.0f, sy = 0.0f, sz = 0.0f;
    int n = 0;
    for (int i = 0; i < 20; ++i) {
        float fx, fy, fz;
        if (mpuReadAccel(fx, fy, fz)) {
            sx += fx;
            sy += fy;
            sz += fz;
            n++;
        }
        delay(15);
    }
    if (n < 5) {
        return false;
    }
    float m = sqrtf(sx * sx + sy * sy + sz * sz);
    if (m < 0.2f) {
        return false;
    }
    mpuRefX = sx / m;
    mpuRefY = sy / m;
    mpuRefZ = sz / m;
    mpuHasRef = true;
    return true;
}

static bool mpuInit()
{
    Wire.begin(MPU_SDA_PIN, MPU_SCL_PIN);
    Wire.setTimeOut(50);

    uint8_t who = 0;
    if (!mpuReadRegs(0x75, &who, 1)) {
        LOG.println("[mpu] 未检测到 MPU6050（I2C 无应答）");
        return false;
    }
    if (who != 0x68 && who != 0x70) {
        LOG.printf("[mpu] I2C 上不是 MPU6050（WHO_AM_I=0x%02X）\n", who);
        return false;
    }

    mpuWriteReg(0x6B, 0x00);   /* 退出睡眠 */
    mpuWriteReg(0x1A, 0x03);   /* DLPF ≈ 44Hz */
    mpuWriteReg(0x19, 0x09);   /* 采样率 ≈ 100Hz */
    delay(100);

    if (!mpuCaptureReference()) {
        LOG.println("[mpu] 读取开机姿态失败，姿态检测不可用");
        return false;
    }
    LOG.printf("[mpu] MPU6050 就绪 SDA=%d SCL=%d，阈值 %.0f°/%.0f°\n",
               MPU_SDA_PIN, MPU_SCL_PIN, (double)TILT_UNSAFE_DEG, (double)TILT_SAFE_DEG);
    return true;
}

static void pollMpu()
{
    if (!mpuReady) {
        return;
    }
    uint32_t now = millis();
    if (now - mpuLastPollMs < MPU_POLL_MS) {
        return;
    }
    mpuLastPollMs = now;

    float fx, fy, fz;
    if (!mpuReadAccel(fx, fy, fz)) {
        return;
    }
    float mag = sqrtf(fx * fx + fy * fy + fz * fz);
    if (mag < 0.2f) {
        return;   /* 自由落体或数据异常，本次跳过 */
    }

    float dot = (fx * mpuRefX + fy * mpuRefY + fz * mpuRefZ) / mag;
    if (dot > 1.0f) {
        dot = 1.0f;
    } else if (dot < -1.0f) {
        dot = -1.0f;
    }
    tiltDeg = acosf(dot) * 57.2958f;

    bool badNow = tiltDeg > TILT_UNSAFE_DEG;
    bool okNow  = tiltDeg < TILT_SAFE_DEG;

    if (!tiltBad) {
        if (!badNow) {
            tiltBadSince = 0;
            return;
        }
        if (tiltBadSince == 0) {
            tiltBadSince = now;
        } else if (now - tiltBadSince >= TILT_UNSAFE_HOLD_MS) {
            tiltBad      = true;
            tiltBadSince = 0;
            tiltOkSince  = 0;
            char detail[32];
            snprintf(detail, sizeof(detail), "tilt %.0fdeg", (double)tiltDeg);
            triggerUnsafe("mpu", detail);
        }
    } else {
        if (!okNow) {
            tiltOkSince = 0;
            return;
        }
        if (tiltOkSince == 0) {
            tiltOkSince = now;
        } else if (now - tiltOkSince >= TILT_SAFE_HOLD_MS) {
            tiltBad     = false;
            tiltOkSince = 0;
            safeState   = true;
            LOG.printf("[mpu] 姿态恢复（%.0f°），safe=true\n", (double)tiltDeg);
        }
    }
}

/* ============================================================
 * 7. SD 卡与音频
 * ============================================================ */

/* SD 上的 mp3 索引：这张卡上 SD.exists()（stat）会卡 1~2 秒还误报不存在，
 * 所以只在挂载后扫一遍目录建索引，播放时查内存 */
#define MP3_INDEX_MAX 32
static String mp3Index[MP3_INDEX_MAX];
static int    mp3IndexCount = 0;
static bool   mp3IndexValid = false;

/* 挂载后立即验证根目录能否打开：
 *   某些卡/接线在 20MHz 下能挂载，但真正读文件时超时，
 *   表现为 SD.open 每次卡 1~2 秒后失败。这里失败就降速重试。 */
static bool mountAndVerify(uint32_t freqHz)
{
    if (!SD.begin(SD_CS, SPI, freqHz, "/sd", 5)) {
        SD.end();
        return false;
    }
    LOG.printf("[sd] 挂载成功 @%luHz, %.1f MB\n",
               static_cast<unsigned long>(freqHz), SD.totalBytes() / 1048576.0);
    if (SD.totalBytes() == 0) {
        LOG.println("[sd] 警告：读不到容量信息，卡通信不稳（检查杜邦线长度/共地/供电）");
    }

    File root = SD.open("/");
    bool readable = root && root.isDirectory();
    if (root) {
        root.close();
    }
    if (!readable) {
        LOG.println("[sd] 根目录读不出来，降速重试");
        SD.end();
        return false;
    }
    LOG.println("[sd] 根目录可读");
    return true;
}

static bool mountSD()
{
    mp3IndexValid = false;
    mp3IndexCount = 0;

    pinMode(SD_CS, OUTPUT);
    digitalWrite(SD_CS, HIGH);
    delay(10);

    SPI.begin(SD_SCK, SD_MISO, SD_MOSI);

    const uint32_t speeds[] = {SD_SPEED_HZ, SD_LOW_SPEED_HZ, SD_FALLBACK_HZ};
    for (uint32_t hz : speeds) {
        if (mountAndVerify(hz)) {
            return true;
        }
        delay(50);
    }

    LOG.println("[sd] 挂载失败（检查卡是否插紧、接线、供电、FAT16/FAT32）");
    return false;
}

/* SD 卡路径规则（esp32 core 4.x）：
 *   SD.begin(..., "/sd") 之后，FS 接口的路径要以 "/" 开头且不含挂载点。
 *   正确： "/voice/del1.mp3"
 *   错误： "/sd/voice/delivered.mp3"（变成 /sd/sd/...）、"voice/x.mp3"（变成 /sdvoice/...）
 */
static String normalizeSdPath(String p)
{
    p.trim();
    if (p.startsWith("/sd/")) {
        p = p.substring(3);
    }
    if (!p.startsWith("/")) {
        p = String("/") + p;
    }
    return p;
}

static String baseName(String p)
{
    int idx = p.lastIndexOf('/');
    return idx >= 0 ? p.substring(idx + 1) : p;
}

static bool isMp3Name(const String &name)
{
    String lower = name;
    lower.toLowerCase();
    return lower.endsWith(".mp3");
}

static void addMp3Index(const String &path)
{
    for (int i = 0; i < mp3IndexCount; ++i) {
        if (mp3Index[i].equalsIgnoreCase(path)) {
            return;
        }
    }
    if (mp3IndexCount < MP3_INDEX_MAX) {
        mp3Index[mp3IndexCount++] = path;
    }
}

static void indexMp3Dir(const String &dir)
{
    File d = SD.open(dir.c_str());
    if (!d || !d.isDirectory()) {
        return;
    }
    File f = d.openNextFile();
    while (f) {
        String name = baseName(String(f.name()));
        bool isDir  = f.isDirectory();
        f.close();
        if (!isDir && isMp3Name(name)) {
            String full = (dir == "/") ? String("/") + name : String(dir) + "/" + name;
            addMp3Index(normalizeSdPath(full));
        }
        f = d.openNextFile();
    }
    d.close();
}

/* 扫根目录和一级子目录（/voice 等） */
static void buildMp3Index()
{
    mp3IndexCount = 0;
    mp3IndexValid = true;
    indexMp3Dir("/");

    File root = SD.open("/");
    if (!root || !root.isDirectory()) {
        return;
    }
    File f = root.openNextFile();
    while (f) {
        bool isDir = f.isDirectory();
        String name = baseName(String(f.name()));
        f.close();
        if (isDir) {
            indexMp3Dir(String("/") + name);
        }
        f = root.openNextFile();
    }
    root.close();
    LOG.printf("[sd] 音频索引 %d 个\n", mp3IndexCount);
}

static String indexPath(const String &path)
{
    for (int i = 0; i < mp3IndexCount; ++i) {
        if (mp3Index[i].equalsIgnoreCase(path)) {
            return mp3Index[i];
        }
    }
    return String();
}

static String lookupAudio(const String &name)
{
    String base  = baseName(name);
    String found = indexPath(normalizeSdPath(name));
    if (found.isEmpty()) {
        found = indexPath(String("/voice/") + base);
    }
    if (found.isEmpty()) {
        found = indexPath(String("/") + base);
    }
    return found;
}

static String findAudioFile(const String &name)
{
    if (!mp3IndexValid) {
        buildMp3Index();
    }
    String found = lookupAudio(name);
    if (!found.isEmpty()) {
        return found;
    }
    /* 可能是挂载后又拷进来的文件，重建索引再找一次 */
    buildMp3Index();
    return lookupAudio(name);
}

static void listDir(const char *dir)
{
    File d = SD.open(dir);
    if (!d || !d.isDirectory()) {
        LOG.printf("[sd] 目录不可读: %s\n", dir);
        return;
    }
    LOG.printf("[sd] 目录 %s:\n", dir);
    File f = d.openNextFile();
    while (f) {
        LOG.printf("   %-4s %s (%lu bytes)\n", f.isDirectory() ? "DIR" : "FILE",
                   String(f.name()).c_str(), static_cast<unsigned long>(f.size()));
        f.close();
        f = d.openNextFile();
    }
    d.close();
}

/* 卡在长线/弱供电下偶发读超时，connecttoFS 会失败：
 * 先直接重试，再重新挂载 SD 后重试一次 */
static bool openAudioFile(const String &path)
{
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (audio.connecttoFS(SD, path.c_str())) {
            return true;
        }
        LOG.printf("[mp3] 打开 %s 失败（第 %d 次）\n", path.c_str(), attempt + 1);
        audio.stopSong();
        if (attempt == 1) {
            SD.end();
            sdReady = mountSD();
            if (!sdReady) {
                LOG.println("[sd] 重新挂载失败，放弃本次播放");
                return false;
            }
        }
    }
    return false;
}

static void playAudio(const String &name)
{
    if (!sdReady) {
        LOG.println("[mp3] SD 卡未就绪，跳过播放");
        return;
    }
    String path = findAudioFile(name);
    if (path.isEmpty()) {
        LOG.printf("[mp3] 没找到 %s（索引 %d 个文件）\n", name.c_str(), mp3IndexCount);
        return;
    }
    LOG.printf("[mp3] 使用文件 %s\n", path.c_str());
    audio.stopSong();
    if (openAudioFile(path)) {
        LOG.printf("[mp3] 播放 %s\n", path.c_str());
    } else {
        LOG.printf("[mp3] 放弃播放 %s\n", path.c_str());
    }
}

static void playVoice(const char *fmt, int n)
{
    char path[32];
    snprintf(path, sizeof(path), fmt, n);
    playAudio(String(path));
}

/* ESP32-audioI2S 4.x 的事件回调：只用 evt_eof 判断一段播完 */
static void onAudioInfo(Audio::msg_t m)
{
    if (m.e == Audio::evt_eof) {
        audioEofFlag = true;
    }
}

/* 送达时序：delivered.mp3 播完 → 发 BB → 播 takeX.mp3
 * 结束判定用 eof 回调 + isRunning 轮询双保险；文件缺失时靠宽限时间兜底 */
static void pollPlaySequence()
{
    if (seqStage == SEQ_IDLE) {
        return;
    }
    uint32_t now = millis();

    if (audio.isRunning()) {
        seqRunningSeen = true;
    }

    /* 必须确认新的一段真的起播过，避免上一段被 stopSong 时的残留回调误判 */
    bool ended  = seqRunningSeen && (audioEofFlag || !audio.isRunning());
    bool failed = !seqRunningSeen && !audioEofFlag &&
                  (now - seqStartMs >= PLAY_START_GRACE_MS);
    if (!ended && !failed) {
        return;
    }

    if (seqStage == SEQ_DELIVERED) {
        lastBbSlot     = seqSlot;
        sendSlotCommand("BB", seqSlot);
        seqStage       = SEQ_TAKE;
        seqStartMs     = now;
        seqRunningSeen = false;
        audioEofFlag   = false;
        playVoice(MP3_FILE_TAKE_FMT, seqSlot);
    } else {
        seqStage = SEQ_IDLE;
    }
}

/* ============================================================
 * 8. WiFi / 时间
 * ============================================================ */

static bool connectWiFi(uint32_t timeoutMs)
{
    LOG.printf("[wifi] 连接 %s", WIFI_SSID);
    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

    uint32_t start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < timeoutMs) {
        LOG.print(".");
        delay(500);
    }
    if (WiFi.status() == WL_CONNECTED) {
        LOG.printf("\n[wifi] 已连接，IP=%s\n", WiFi.localIP().toString().c_str());
        return true;
    }
    LOG.println("\n[wifi] 连接超时，稍后自动重试");
    return false;
}

static void ensureWiFi()
{
    if (WiFi.status() == WL_CONNECTED) {
        return;
    }
    if (millis() - lastWifiRetryMs < 10000) {
        return;
    }
    lastWifiRetryMs = millis();
    LOG.println("[wifi] 掉线，重新连接");
    WiFi.reconnect();
}

static void ensureTime()
{
    if (timeSynced || WiFi.status() != WL_CONNECTED) {
        return;
    }
    timeSynced = true;
    configTime(8 * 3600, 0, "ntp.aliyun.com", "pool.ntp.org");
    LOG.println("[time] 已请求 NTP 校时");
}

/* ============================================================
 * 9. setup / loop
 * ============================================================ */

void setup()
{
    LOG.begin(115200);
    delay(300);
    LOG.println();
    LOG.println("[wlw_http] 智能外卖箱启动（直连服务器）");

    LinkSerial.begin(LINK_BAUD, SERIAL_8N1, LINK_RX_PIN, LINK_TX_PIN);
    LOG.printf("[link] 串口链路 RX=%d TX=%d @%d\n", LINK_RX_PIN, LINK_TX_PIN, LINK_BAUD);

    DispSerial.begin(DISP_BAUD, SERIAL_8N1, DISP_RX_PIN, DISP_TX_PIN);
    LOG.printf("[disp] 分格串口 RX=%d TX=%d @%d（格子 1→2→3 循环）\n",
               DISP_RX_PIN, DISP_TX_PIN, DISP_BAUD);

    mpuReady = mpuInit();

    sdReady = mountSD();
    lastMountMs = millis();
    if (sdReady) {
        buildMp3Index();
    }

    audio.setPinout(I2S_BCLK, I2S_LRC, I2S_DOUT);
    audio.setVolume(AUDIO_VOLUME);
    audio.audio_info_callback = onAudioInfo;

    connectWiFi(20000);
    ensureTime();

    LOG.printf("[wlw_http] 服务器 %s:%d，设备 Key 前缀 %.10s…\n",
               SERVER_HOST, SERVER_PORT, DEVICE_KEY);
    LOG.printf("[wlw_http] 开机状态: safe=%s, position=%.5f,%.5f\n",
               safeState ? "true" : "false", positionLon, positionLat);
}

void loop()
{
    pollLinkSerial();
    pollDispSerial();
    pollLogSerial();
    pollMpu();
    ensureWiFi();
    ensureTime();

    uint32_t now = millis();
    if (lastReportMs == 0 || now - lastReportMs >= REPORT_INTERVAL_MS) {
        lastReportMs = now;
        reportAndPoll();
    }

    pollPlaySequence();

    if (now - lastStatusMs >= STATUS_LOG_MS) {
        lastStatusMs = now;
        LOG.printf("[status] wifi=%s safe=%s pos=%.5f,%.5f order=%s\n",
                   WiFi.status() == WL_CONNECTED ? "ok" : "down",
                   safeState ? "true" : "false",
                   positionLon, positionLat,
                   hasOrder ? orderNo.c_str() : "-");
    }

    if (!sdReady && now - lastMountMs >= 5000) {
        lastMountMs = now;
        sdReady = mountSD();
    }

    audio.loop();
    vTaskDelay(1);
}
