# 智能外卖箱 · 设备端接入文档

面向 ESP32（以及后续 master / slave）的接口规范。设备通过 HTTP + JSON 直连服务器。

- 服务地址：`http://47.122.112.204`
- 数据格式：UTF-8 JSON
- 鉴权：每个设备一个 Key，放在请求头 `X-Device-Key`

---

## 1. 获取设备 Key

由管理员在管理后台「设备 → 新建设备」生成，形如：

```
dv_x8f2kQ...（只在创建时显示一次）
```

> Key 是设备的唯一凭据，不要写进公开仓库；泄露后在后台点「换 Key」即可作废旧值。

每台设备 **5 秒上报一次** 位置，服务器会在上报响应里**顺带下发排队指令**，因此设备不需要额外高频轮询。设备离线时指令会在 5 分钟后过期。

---

## 2. 上报位置

```
POST /api/v1/device/report
X-Device-Key: dv_xxx
Content-Type: application/json
```

请求体：

```json
{
  "ts": 1732260000000,
  "position": { "lat": 30.5928, "lng": 114.3055 },
  "safe": true,
  "props": { "worked": true, "battery": 87 }
}
```

| 字段 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `ts` | number | 否 | 毫秒时间戳。省略或与服务器时间相差超过 5 分钟时，服务器改用当前时间 |
| `position.lat` | number | 否 | 纬度，WGS-84（GPS 原始坐标） |
| `position.lng` | number | 否 | 经度，WGS-84 |
| `safe` | boolean | 否 | 安全状态；串口收到 `no safe` 后应立即上报 `false` |
| `props` | object | 否 | 其他自定义属性，原样入库 |

> 坐标系必须是 **WGS-84**（GPS 模块原始输出）。网页端会自行转换成高德使用的 GCJ-02，设备不需要处理。

响应（200）：

```json
{
  "ok": true,
  "serverTime": 1732260000123,
  "commands": [
    {
      "id": 12,
      "cmd": "new_order",
      "params": {
        "order_id": 3,
        "order_no": "A1024",
        "destination": { "lat": 30.6001, "lng": 114.3122 },
        "address": "武汉市洪山区某某路"
      }
    }
  ]
}
```

`commands` 为空数组表示没有新指令。**收到指令后必须调用确认接口**，否则后台会认为指令一直未送达。

---

## 3. 单独拉取指令（可选）

如果设备在两次上报之间想更快拿到指令，可以调用：

```
GET /api/v1/device/commands
X-Device-Key: dv_xxx
```

响应结构同上报接口（`ok`、`serverTime`、`commands`）。调用后这些指令会被标记为「已下发」，不会重复返回。

---

## 4. 确认指令

```
POST /api/v1/device/commands/{id}/ack
X-Device-Key: dv_xxx
Content-Type: application/json
```

```json
{ "ok": true, "result": { "msg": "beep done" } }
```

`ok: false` 表示执行失败，后台会记录为 failed。

---

## 5. 回传卡号（订单 → 箱格）

设备收到 `new_order` 后，要告诉服务器这一单放在哪个卡（箱格编号 1/2/3）：

```
POST /api/v1/device/orders/{order_id}/slot
X-Device-Key: dv_xxx
Content-Type: application/json
```

```json
{ "slot": 2 }
```

- `order_id` 取自 `new_order` 指令的 `params.order_id`
- `slot` 只能是 1、2、3
- 成功返回 `{"ok":true,"orderId":3,"slot":2}`；订单不存在或不属于本设备返回 404，卡号非法返回 400
- 卡号会实时显示在管理后台订单列表和骑手端，骑手据此去对应箱格取餐

建议收到 `new_order` 后立即调用一次；失败时在后续上报周期里重试，直到成功。

---

## 6. 指令类型

| cmd | 触发时机 | params 示例 | 设备应做什么 |
|---|---|---|---|
| `new_order` | 骑手提交了新外卖单 | `{"order_id":3,"order_no":"A1024","destination":{"lat":30.6,"lng":114.31},"address":"..."}` | 记录目的地，分配箱格（1/2/3）并回传卡号（见第 5 节），提示骑手，然后 ack |
| `delivered` | 服务器判定已到达目的地 50 米内 | `{"order_id":3,"order_no":"A1024","slot":2,"distance_m":23}` | 播放「已送达」语音/提示（按 `slot` 对应的箱子），然后 ack |
| `order_cancelled` | 管理员取消了订单 | `{"order_id":3,"order_no":"A1024","slot":2}` | 清除当前目的地，然后 ack |
| `alarm_ack` | 管理员或骑手确认了危险告警 | `{"event_id":8}` | 停止告警提示，然后 ack |

> `delivered`、`order_cancelled` 会带上该订单的卡号 `slot`（1/2/3）。设备直接用它即可，不必再按 `order_no` 自己找回；设备尚未回传过卡号时为 `null`，此时可按自己记录的订单→卡号映射处理。

---

## 7. 危险事件上报

串口收到 `no safe`（来自 master / 传感器）时：

```
POST /api/v1/device/alarm
X-Device-Key: dv_xxx
Content-Type: application/json
```

```json
{ "type": "unsafe", "detail": "no safe", "ts": 1732260000000 }
```

| type | 说明 |
|---|---|
| `unsafe` | 常规不安全状态（推荐） |
| `sos` | 紧急求助 |
| `other` | 其他 |

响应：

```json
{ "ok": true, "eventId": 8 }
```

服务端会立即把事件推给管理后台和该设备的骑手端，并把设备的 `safe` 置为 `false`。

---

## 8. 查询自身信息（可选，便于调试）

```
GET /api/v1/device/me
X-Device-Key: dv_xxx
```

```json
{
  "ok": true,
  "data": {
    "id": 1,
    "name": "外卖箱-01",
    "status": "online",
    "riderId": 2,
    "activeOrder": { "id": 3, "order_no": "A1024", "dest_lat": 30.6, "dest_lng": 114.31, "status": "assigned" },
    "deliveryRadiusM": 50,
    "serverTime": 1732260000123
  }
}
```

---

## 9. 错误响应

| HTTP 状态 | 含义 | 设备处理建议 |
|---|---|---|
| 401 | Key 缺失或无效 | 检查 `X-Device-Key`，不要无限重试 |
| 404 | 指令 ID 不存在 | 丢弃该指令 |
| 429 | 请求过于频繁 | 退避后重试 |
| 5xx | 服务器内部错误 | 5 秒后重试 |

失败响应示例：

```json
{ "ok": false, "error": "invalid device key" }
```

---

## 10. ESP32 Arduino 参考实现

依赖库：`ArduinoJson`（v6 或 v7）、`HTTPClient`（ESP32 自带）。

```cpp
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>

static const char* BASE_URL   = "http://47.122.112.204";
static const char* DEVICE_KEY = "dv_在这里填入你的设备Key";

static void ackCommand(int id, bool ok) {
  HTTPClient http;
  http.begin(String(BASE_URL) + "/api/v1/device/commands/" + String(id) + "/ack");
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Device-Key", DEVICE_KEY);
  http.POST(ok ? "{\"ok\":true}" : "{\"ok\":false}");
  http.end();
}

static void reportSlot(int orderId, int slot) {
  HTTPClient http;
  http.begin(String(BASE_URL) + "/api/v1/device/orders/" + String(orderId) + "/slot");
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Device-Key", DEVICE_KEY);
  http.POST(String("{\"slot\":") + String(slot) + "}");
  http.end();
}

static void handleCommand(JsonObject cmd) {
  int id = cmd["id"].as<int>();
  const char* name = cmd["cmd"] | "";
  Serial.printf("[cmd] %d %s\n", id, name);

  if (strcmp(name, "new_order") == 0) {
    int orderId = cmd["params"]["order_id"] | 0;
    const char* no = cmd["params"]["order_no"] | "";
    double lat = cmd["params"]["destination"]["lat"] | 0.0;
    double lng = cmd["params"]["destination"]["lng"] | 0.0;
    Serial.printf("new order %s -> %.6f, %.6f\n", no, lat, lng);
    int slot = 1; // TODO: 按空闲箱格分配 1/2/3
    reportSlot(orderId, slot);
  } else if (strcmp(name, "delivered") == 0) {
    Serial.println("delivered");
    // TODO: 播放送达提示
  } else if (strcmp(name, "order_cancelled") == 0) {
    // TODO: 清除目的地
  } else if (strcmp(name, "alarm_ack") == 0) {
    // TODO: 停止告警
  }
  ackCommand(id, true);
}

// 每 5 秒调用一次
void reportAndPoll(double lat, double lng, bool safe, bool worked) {
  if (WiFi.status() != WL_CONNECTED) return;

  StaticJsonDocument<512> doc;
  doc["ts"] = (uint64_t)time(nullptr) * 1000ULL;
  JsonObject pos = doc.createNestedObject("position");
  pos["lat"] = lat;
  pos["lng"] = lng;
  doc["safe"] = safe;
  JsonObject props = doc.createNestedObject("props");
  props["worked"] = worked;

  String body;
  serializeJson(doc, body);

  HTTPClient http;
  http.begin(String(BASE_URL) + "/api/v1/device/report");
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Device-Key", DEVICE_KEY);
  http.setTimeout(5000);

  int code = http.POST(body);
  if (code == 200) {
    String payload = http.getString();
    StaticJsonDocument<2048> resp;
    DeserializationError err = deserializeJson(resp, payload);
    if (!err) {
      for (JsonObject cmd : resp["commands"].as<JsonArray>()) {
        handleCommand(cmd);
      }
    }
  } else {
    Serial.printf("report failed: %d\n", code);
  }
  http.end();
}

// 串口收到 "no safe" 时调用
void reportUnsafe() {
  if (WiFi.status() != WL_CONNECTED) return;
  HTTPClient http;
  http.begin(String(BASE_URL) + "/api/v1/device/alarm");
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Device-Key", DEVICE_KEY);
  http.POST("{\"type\":\"unsafe\",\"detail\":\"no safe\"}");
  http.end();
}
```

> 使用的是 ArduinoJson v6 风格。v7 中把 `StaticJsonDocument<N>` 换成 `JsonDocument`，`createNestedObject` 换成 `doc["position"].to<JsonObject>()` 即可。

---

## 11. 串口与 master/slave 的配合（建议）

当前方案里，危险状态由串口数据驱动：

```
master / 传感器 --串口--> ESP32 --HTTP--> 服务器
```

建议的串口约定了两种报文（文本行，`\n` 结尾，便于 ESP32 解析）：

| 串口收到 | ESP32 动作 |
|---|---|
| `no safe` | 立即 `POST /api/v1/device/alarm`（`type: "unsafe"`），并把下一次上报的 `safe` 设为 `false` |
| `safe` | 下一次上报 `safe: true` |

如果 master 需要知道「新增外卖单」，可以直接把 ESP32 收到 `new_order` 时的目的地通过串口转发给 master（例如 `ORDER 30.600100 114.312200 A1024`），由 master 决定声光提示。

---

## 12. 联调清单

1. 后台新建设备 → 复制 Key
2. ESP32 填好 WiFi 与 `DEVICE_KEY`，`reportAndPoll()` 每 5 秒调用一次
3. 后台设备列表应显示「在线」，详情页地图出现点位
4. 骑手端提交订单 → 设备串口打印 `[cmd] N new_order`，随后 `ack` 成功
5. 把设备坐标改到目的地 30 米内再上报 → 订单变「已送达」，串口打印 `[cmd] N delivered`
6. 串口发 `no safe`（或直接调用 `reportUnsafe()`）→ 后台告警列表出现记录，骑手端弹出红色告警
7. 停止上报 15 秒 → 设备显示离线，并产生一条离线事件
