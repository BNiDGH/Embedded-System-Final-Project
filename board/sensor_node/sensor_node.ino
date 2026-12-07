/*
 * WearWise sensor node NA709 (ESP32)
 *
 * อ่าน DHT22 (อุณหภูมิ/ความชื้น), MQ-135 (ก๊าซ), BH1750 (แสง)
 * แล้วส่งผ่าน ESP-NOW ไปยัง gateway พร้อม ack/retry และคิวสำรองในหน่วยความจำ
 *
 * NODE_UPLOAD ใน config.h เลือกทางส่ง:
 *   0 = ESP-NOW เท่านั้น (ไม่ต่อ Wi-Fi)
 *   1 = ต่อ Wi-Fi แล้วใช้ ESP-NOW ผ่าน gateway (ช่องตรงกับ AP อัตโนมัติ)
 *   2 = ต่อ Wi-Fi แล้ว POST แถวขึ้น cloud เอง ไม่ผ่าน gateway
 *
 * มี 2 เวอร์ชัน เลือกด้วย FAN_ON_NODE ใน config.h
 *   FAN_ON_NODE 0 (เดิม)  node ไม่ยุ่งกับพัดลม — gateway เป็นคนตัดสินและขับรีเลย์ GPIO 47
 *   FAN_ON_NODE 1         node ตัดสินพัดลมเองจาก DHT22/MQ-135 และขับรีเลย์ KY-019 ที่ GPIO 25
 *
 * FreeRTOS: 3 task
 *   taskSample  คิวออกแบบ priority 1  อ่านเซนเซอร์ทุก SAMPLE_INTERVAL_MS
 *   taskTx      priority 2            ส่ง ESP-NOW + รอ ack + ส่งซ้ำ
 *   taskStats   priority 1            heartbeat ทาง Serial (ไม่บล็อกงานส่ง)
 *
 * ไลบรารี (Arduino IDE Library Manager)
 *   - DHT sensor library (Adafruit) + Adafruit Unified Sensor
 *   - BH1750 (Christopher Laws)
 *
 * ใช้ ESP32 Arduino core 2.x หรือ 3.x (callback ESP-NOW รองรับทั้งสองเวอร์ชัน)
 */

#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <DHT.h>
#include <Wire.h>
#include <BH1750.h>

#include "config.h"
#include "../common/wearwise_protocol.h"

// ESP-NOW callback เปลี่ยนรูปแบบระหว่าง Arduino core 2.x กับ 3.x:
//   2.x  onDataRecv(const uint8_t *mac, const uint8_t *data, int len)
//   3.x  onDataRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len)
// ใช้ typedef ตัวเดียวเพื่อไม่ให้ Arduino สร้าง prototype จาก #if ผิดฝั่ง
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
typedef esp_now_recv_info_t wearwise_recv_info_t;
#else
typedef uint8_t wearwise_recv_info_t;  // 2.x: พารามิเตอร์แรกคือ MAC address
#endif

static DHT dht(DHT_PIN, DHT_TYPE);
static BH1750 lightMeter(0x23);

static QueueHandle_t txQueue = nullptr;

// ค่าที่ callback ฝั่งรับ ack เขียนไว้ (volatile เพราะอยู่นอก task)
static volatile uint32_t ackSeq = 0;
static volatile bool ackFan = false;
static volatile bool ackEstop = false;
static volatile uint32_t ackAtMs = 0;

static uint32_t seqCounter = 0;
static float lastRttMs = 0.0f;
static bool hasLastReading = false;
static float lastTemp = 0.0f;
static float lastHum = 0.0f;
#if FAN_ON_NODE
static float lastGas = 0.0f;  // ส่งไปกับรายงานสถานะพัดลม
#endif

static const uint8_t BROADCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

// ทางส่งที่ใช้จริง (ลดรูปเป็น 0 ได้ถ้ายังไม่ได้ใส่รหัส Wi-Fi)
static uint8_t uploadMode = NODE_UPLOAD;

#if NODE_UPLOAD
static bool wifiHaveCreds() {
  return strcmp(WIFI_SSID, "CHANGE_ME") != 0 && strlen(WIFI_SSID) > 0;
}

static bool wifiConnect(uint32_t timeoutMs) {
  if (!wifiHaveCreds()) return false;
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  const uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < timeoutMs) {
    delay(200);
    Serial.print('.');
  }
  Serial.println();
  return WiFi.status() == WL_CONNECTED;
}
#endif

// ---------------------------------------------------------------- ESP-NOW

static void onDataRecv(const wearwise_recv_info_t *info, const uint8_t *data, int len) {
  (void)info;
  if (len < (int)sizeof(AckPacket)) return;
  AckPacket ack;
  memcpy(&ack, data, sizeof(ack));
  if (ack.magic != WEARWISE_MAGIC || ack.type != MSG_ACK) return;
  if (strncmp(ack.node_id, NODE_ID, sizeof(ack.node_id)) != 0) return;
  ackSeq = ack.ack_seq;
  ackFan = ack.fan != 0;
  ackEstop = ack.estop != 0;
  ackAtMs = millis();
}

static bool espnowBegin() {
  WiFi.mode(WIFI_STA);
  // โหมด 1: ต่อ AP อยู่แล้ว -> ใช้ช่องของ AP ให้ตรงกับ gateway อัตโนมัติ
  // (ห้าม WiFi.disconnect() ตอนเชื่อมอยู่ เพราะจะตัดเน็ตและรีเซ็ตช่องวิทยุ)
  uint8_t ch = NODE_CHANNEL;
  if (WiFi.status() == WL_CONNECTED) {
    ch = (uint8_t)WiFi.channel();
  } else {
    WiFi.disconnect();
    esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
  }

  if (esp_now_init() != ESP_OK) return false;
  esp_now_register_recv_cb(onDataRecv);

  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, BROADCAST, 6);
  peer.channel = ch;
  peer.encrypt = false;
  if (!esp_now_is_peer_exist(BROADCAST)) {
    if (esp_now_add_peer(&peer) != ESP_OK) return false;
  }
  return true;
}

// ------------------------------------------------------------- เซนเซอร์

static float readGasPpm() {
  if (millis() < MQ135_WARMUP_MS) return 0.0f;  // ยังอุ่นไม่ครบ ให้ค่า 0 แทนค่าผิด

  uint32_t sum = 0;
  for (int i = 0; i < 16; i++) {
    sum += analogRead(MQ135_PIN);
    delay(2);
  }
  // AO ของโมดูล (จ่าย 5V) ถูกแบ่งครึ่งด้วย R 10k+10k ก่อนเข้า ADC จึงคูณกลับ
  float volts = (sum / 16.0f) * (MQ135_ADC_VREF / MQ135_ADC_MAX) * MQ135_DIVIDER;
  if (volts < 0.01f) return 0.0f;
  // กันค่าติดเพดาน: ถ้า AO ใกล้ VCC สูตร Rs จะระเบิด
  if (volts > MQ135_VCC - 0.05f) volts = MQ135_VCC - 0.05f;

  // Rs จากวงจรแบ่งแรงดันของโมดูล MQ-135 แล้วเทียบกับ R0 ที่คาลิเบรตไว้
  float rs = ((MQ135_VCC - volts) / volts) * MQ135_RL_KOHM;
  float ratio = rs / MQ135_R0_KOHM;
  if (ratio <= 0.0f) return 0.0f;

  // เส้นโค้งมาตรฐานของ MQ-135 (ประมาณค่า CO2/NH3 โดยสรุปเป็น ppm รวม)
  float ppm = 116.6020682f * powf(ratio, -2.769034857f);
  return isnan(ppm) ? 0.0f : ppm;
}

static void fillPacket(SensorPacket &p) {
  memset(&p, 0, sizeof(p));
  p.magic = WEARWISE_MAGIC;
  p.type = MSG_SENSOR;
  strncpy(p.node_id, NODE_ID, sizeof(p.node_id) - 1);
  p.seq = ++seqCounter;
  p.uptime_ms = millis();
  p.rtt_ms = lastRttMs;
  p.retries = 0;

  float t = dht.readTemperature();
  float h = dht.readHumidity();
  if (!isnan(t) && !isnan(h)) {
    lastTemp = t;
    lastHum = h;
    hasLastReading = true;
  }
  // อ่านไม่สำเร็จใช้ค่าเดิม ไม่ส่ง NaN ขึ้น cloud
  p.temp = hasLastReading ? lastTemp : 0.0f;
  p.hum = hasLastReading ? lastHum : 0.0f;

  float lux = lightMeter.readLightLevel();
  p.lux = (isnan(lux) || lux < 0) ? 0.0f : lux;
  p.gas = readGasPpm();
#if FAN_ON_NODE
  lastGas = p.gas;
#endif
}

// ------------------------------------------------ พัดลม (รีเลย์ KY-019 ที่ GPIO 25)

/*
 * เวอร์ชัน 2: node ตัดสินพัดลมเอง เพราะค่าที่ใช้ตัดสิน (DHT22 / MQ-135)
 * อ่านอยู่บนบอร์ดนี้ ไม่ต้องรอส่งข้ามอากาศไปให้ gateway คิดแล้วส่งคำสั่งกลับ
 *
 * เงื่อนไขเหมือนเดิมทุกข้อ
 *   - เปิดเมื่อความชื้น >= HUM_ON หรือก๊าซ >= GAS_ON
 *   - ปิดเมื่อต่ำกว่าทั้ง HUM_OFF และ GAS_OFF (hysteresis)
 *   - ตัดไฟเมื่อเปิดต่อเนื่องครบ FAN_MAX_ON_MS
 *   - หยุดฉุกเฉิน (estop) ที่มากับ ack = ปิดทันที
 * ต่างจากเดิมจุดเดียว: หลังครบ FAN_MAX_ON_MS จะไม่เปิดซ้ำจนค่าลดลงต่ำกว่า
 * เกณฑ์ปิด (เดิม gateway เปิดกลับในรอบถัดไปทันที เพดานเวลาจึงไม่มีผลจริง)
 *
 * gateway รู้สถานะผ่าน FanStatePacket (MSG_FANSTATE) เพื่อรายงานขึ้น cloud
 */
#if FAN_ON_NODE
static bool fanOn = false;
static bool fanLocked = false;  // ปิดเพราะครบเพดานเวลา: รอค่าลดก่อนเปิดใหม่
static uint32_t fanOnSince = 0;
static uint8_t fanReason = FAN_REASON_NONE;
static volatile bool fanDirty = true;  // true = สถานะล่าสุดยังไม่ถึง gateway
static uint32_t fanLastSentMs = 0;

static const char *fanReasonText(uint8_t code) {
  switch (code) {
    case FAN_REASON_HUM_HIGH: return "ความชื้นถึงเกณฑ์เปิด";
    case FAN_REASON_GAS_HIGH: return "ก๊าซถึงเกณฑ์เปิด";
    case FAN_REASON_BELOW: return "ค่าต่ำกว่าเกณฑ์ปิด";
    case FAN_REASON_MAX_ON: return "ครบเวลา FAN_MAX_ON_MS";
    case FAN_REASON_ESTOP: return "หยุดฉุกเฉิน";
    case FAN_REASON_NO_SENSOR: return "อ่าน DHT22 ไม่ได้";
    default: return "-";
  }
}

static void fanSet(bool on, uint8_t reason) {
  const bool changed = (on != fanOn);
  const bool reasonChanged = (reason != fanReason);
  fanOn = on;
  fanReason = reason;

  if (changed) {
    digitalWrite(FAN_PIN, on ? FAN_ACTIVE_LEVEL : !FAN_ACTIVE_LEVEL);
    fanOnSince = on ? millis() : 0;
    Serial.printf("[fan] %s: %s\n", on ? "เปิด" : "ปิด", fanReasonText(reason));
  }
  if (changed || reasonChanged) fanDirty = true;
}

static void fanDecision(const SensorPacket &p) {
  const uint32_t now = millis();

  if (ackEstop) {
    fanLocked = false;
    fanSet(false, FAN_REASON_ESTOP);
    return;
  }
  if (!hasLastReading || p.hum <= 0.0f) {
    // อ่าน DHT22 ไม่ได้ = ไม่มีข้อมูลตัดสิน ปลอดภัยไว้ก่อน
    fanLocked = false;
    fanSet(false, FAN_REASON_NO_SENSOR);
    return;
  }
  if (fanOn && fanOnSince && (now - fanOnSince >= FAN_MAX_ON_MS)) {
    fanSet(false, FAN_REASON_MAX_ON);
    fanLocked = true;
    return;
  }
  if (fanOn) {
    if (p.hum < HUM_OFF && p.gas < GAS_OFF) {
      fanSet(false, FAN_REASON_BELOW);
      fanLocked = false;
    }
    return;
  }
  if (fanLocked) {
    if (p.hum < HUM_OFF && p.gas < GAS_OFF) fanLocked = false;
    return;
  }
  if (p.hum >= HUM_ON) {
    fanSet(true, FAN_REASON_HUM_HIGH);
  } else if (p.gas >= GAS_ON) {
    fanSet(true, FAN_REASON_GAS_HIGH);
  }
}

// ส่งสถานะพัดลมให้ gateway (เรียกจากเจ้าของ ESP-NOW TX เท่านั้น)
static void fanReport(uint32_t seq) {
  const uint32_t now = millis();
  if (!fanDirty && (now - fanLastSentMs) < FAN_REPORT_MS) return;

  FanStatePacket f = {};
  f.magic = WEARWISE_MAGIC;
  f.type = MSG_FANSTATE;
  strncpy(f.node_id, NODE_ID, sizeof(f.node_id) - 1);
  f.seq = seq;
  f.on = fanOn ? 1 : 0;
  f.reason = fanReason;
  f.estop = ackEstop ? 1 : 0;
  f.locked = fanLocked ? 1 : 0;
  f.hum = lastHum;
  f.gas = lastGas;
  f.on_ms = (fanOn && fanOnSince) ? (now - fanOnSince) : 0;

  if (esp_now_send(BROADCAST, (uint8_t *)&f, sizeof(f)) == ESP_OK) {
    fanDirty = false;
    fanLastSentMs = now;
  }
}
#endif

// ---------------------------------------------------------------- การส่ง

#if NODE_UPLOAD
// ---------- deadband (โหมด 2): ไม่ส่งแถวซ้ำตอนค่าไม่ขยับ ----------
static bool lastRowValid = false;
static uint32_t lastRowMs = 0;
static float lastRowTemp = 0, lastRowHum = 0, lastRowGas = 0, lastRowLux = 0;

static bool rowWorthUploading(const SensorPacket &p) {
  if (!lastRowValid) return true;
  if (fabsf(p.temp - lastRowTemp) >= DEADBAND_TEMP) return true;
  if (fabsf(p.hum - lastRowHum) >= DEADBAND_HUM) return true;
  if (fabsf(p.gas - lastRowGas) >= DEADBAND_GAS) return true;
  if (fabsf(p.lux - lastRowLux) >= DEADBAND_LUX) return true;
  return (millis() - lastRowMs) >= NODE_ROW_MS;
}

static void rememberRow(const SensorPacket &p) {
  lastRowValid = true;
  lastRowMs = millis();
  lastRowTemp = p.temp;
  lastRowHum = p.hum;
  lastRowGas = p.gas;
  lastRowLux = p.lux;
}

// โหมด 2: POST แถวเดียวขึ้น cloud โดยตรง (รูปแบบเดียวกับแถวที่ gateway ส่ง)
// ไม่ส่ง ts ไปด้วย: cloud ประทับเวลาด้วยนาฬิกา server ซึ่งตรงกว่าเวลาของ node
// key ย่อ (n/q/t/h/g/l) — cloud/app.py แปลงกลับเป็นชื่อเต็มให้เอง
static bool sendHttpRow(const SensorPacket &p) {
  if (WiFi.status() != WL_CONNECTED) return false;

  StaticJsonDocument<256> d;
  d["n"] = NODE_ID;
  d["q"] = p.seq;
  d["t"] = roundf(p.temp * 10) / 10.0f;
  d["h"] = roundf(p.hum * 10) / 10.0f;
  d["g"] = roundf(p.gas);
  d["l"] = roundf(p.lux);
#if FAN_ON_NODE
  d["f"] = fanOn ? 1 : 0;
  d["e"] = ackEstop ? 1 : 0;
#endif

  String body;
  body.reserve(measureJson(d) + 1);
  serializeJson(d, body);

  HTTPClient http;
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.setConnectTimeout(3000);
  if (!http.begin(String(CLOUD_URL) + "/cloud/rows")) return false;
  http.addHeader("Content-Type", "application/json");
  if (strlen(API_TOKEN) > 0) http.addHeader("X-Auth-Token", API_TOKEN);
  const int code = http.POST(body);
  http.end();
  return code >= 200 && code < 300;
}
#endif

// ส่งหนึ่งแพ็กเก็ต รอ ack ของ seq นั้น ไม่เกิน ACK_TIMEOUT_MS ต่อครั้ง
static bool sendWithAck(SensorPacket p) {
  for (uint8_t attempt = 0; attempt < TX_RETRY_MAX; attempt++) {
    p.retries = attempt;
    uint32_t sentAt = millis();
    ackSeq = 0;

    if (esp_now_send(BROADCAST, (uint8_t *)&p, sizeof(p)) == ESP_OK) {
      while (millis() - sentAt < ACK_TIMEOUT_MS) {
        if (ackSeq == p.seq) {
          lastRttMs = (float)(millis() - sentAt);
          return true;
        }
        vTaskDelay(pdMS_TO_TICKS(4));
      }
    } else {
      vTaskDelay(pdMS_TO_TICKS(20));
    }
  }
  return false;
}

static void taskSample(void *) {
  for (;;) {
    SensorPacket p;
    fillPacket(p);
#if FAN_ON_NODE
    fanDecision(p);
#endif

    if (xQueueSend(txQueue, &p, pdMS_TO_TICKS(200)) != pdTRUE) {
      SensorPacket dropped;
      xQueueReceive(txQueue, &dropped, 0);  // คิวเต็ม = ทิ้งของเก่าสุด กันหน่วยความจำบวม
      xQueueSend(txQueue, &p, 0);
      Serial.println("[node] คิวเต็ม: ทิ้งแพ็กเก็ตเก่าสุด");
    }
    vTaskDelay(pdMS_TO_TICKS(SAMPLE_INTERVAL_MS));
  }
}

static void taskTx(void *) {
  for (;;) {
    SensorPacket p;
    if (xQueuePeek(txQueue, &p, portMAX_DELAY) != pdTRUE) continue;

#if NODE_UPLOAD
    if (uploadMode == 2) {
      if (!rowWorthUploading(p)) {
        // ค่าไม่เปลี่ยนพอ: ทิ้งแพ็กเก็ตนี้ ไม่ต้องยิง HTTP (heartbeat อยู่ใน rowWorthUploading)
        xQueueReceive(txQueue, &p, 0);
        continue;
      }
      if (sendHttpRow(p)) {
        xQueueReceive(txQueue, &p, 0);
        rememberRow(p);
        Serial.printf("[%s#%lu] temp=%.1f hum=%.1f gas=%.0f lux=%.0f -> cloud (WiFi)\n",
                      NODE_ID, (unsigned long)p.seq, p.temp, p.hum, p.gas, p.lux);
      } else {
        Serial.printf("[%s#%lu] ส่ง cloud ไม่ได้ (ค้าง %d) จะลองใหม่\n",
                      NODE_ID, (unsigned long)p.seq, uxQueueMessagesWaiting(txQueue));
        if (WiFi.status() != WL_CONNECTED) WiFi.reconnect();
        vTaskDelay(pdMS_TO_TICKS(1000));
      }
      continue;
    }
#endif

    if (sendWithAck(p)) {
      xQueueReceive(txQueue, &p, 0);  // ได้ ack แล้วเอาออกจากคิว
#if FAN_ON_NODE
      fanReport(p.seq);  // node เป็นคนขับพัดลม จึงต้องบอก gateway ด้วยว่าเปิดอยู่ไหม
#endif
      Serial.printf("[%s#%lu] temp=%.1f hum=%.1f gas=%.0f lux=%.0f ack rtt=%.1f ms fan=%s\n",
                    NODE_ID, (unsigned long)p.seq, p.temp, p.hum, p.gas, p.lux,
                    lastRttMs, ackFan ? "ON" : "off");
    } else {
      // เก็บไว้ที่หัวคิวแล้วลองรอบหน้า (store-and-forward ฝั่ง node)
      Serial.printf("[%s#%lu] ไม่ได้ ack (ค้าง %d) จะส่งซ้ำ\n",
                    NODE_ID, (unsigned long)p.seq, uxQueueMessagesWaiting(txQueue));
      vTaskDelay(pdMS_TO_TICKS(500));
    }
  }
}

static void taskStats(void *) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(15000));
    Serial.printf("[node] heap=%u bytes, queued=%u, estop=%s\n",
                  (unsigned)ESP.getFreeHeap(),
                  (unsigned)uxQueueMessagesWaiting(txQueue),
                  ackEstop ? "YES" : "no");
#if NODE_UPLOAD
    if (uploadMode > 0) {
      Serial.printf("[node] wifi=%s ch=%d rssi=%d dBm\n",
                    WiFi.status() == WL_CONNECTED ? "ok" : "lost",
                    WiFi.channel(), WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0);
    }
#endif
  }
}

// ------------------------------------------------- โหมดหลับ (ถ้าเปิดใช้)

static void runOnceAndSleep() {
  SensorPacket p;
  fillPacket(p);
#if FAN_ON_NODE
  fanDecision(p);
#endif
  bool ok;
#if NODE_UPLOAD
  if (uploadMode == 2) ok = sendHttpRow(p);
  else ok = sendWithAck(p);
#else
  ok = sendWithAck(p);
#endif
#if FAN_ON_NODE
  if (uploadMode != 2) fanReport(p.seq);  // ส่งสถานะพัดลมรอบเดียวนี้ให้ gateway ก่อนหลับ
#endif
  Serial.printf("[node] one-shot %s, %.1f ms -> deep sleep %ds\n",
                ok ? "ACK" : "FAIL", lastRttMs, DEEP_SLEEP_S);
  Serial.flush();
  esp_sleep_enable_timer_wakeup((uint64_t)DEEP_SLEEP_S * 1000000ULL);
  esp_deep_sleep_start();
}

// ---------------------------------------------------------------- setup

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.printf("\n[%s] WearWise sensor node (DHT22, MQ-135, BH1750) fan=%s\n", NODE_ID,
                FAN_ON_NODE ? "node GPIO25 (relay KY-019)" : "gateway (GPIO47)");
  Serial.printf("[node] NODE_UPLOAD=%d (%s)\n", NODE_UPLOAD,
                NODE_UPLOAD == 0 ? "ESP-NOW เท่านั้น" :
                NODE_UPLOAD == 1 ? "WiFi + ESP-NOW ผ่าน gateway" : "WiFi -> cloud ตรง");

  pinMode(STATUS_LED, OUTPUT);
#if FAN_ON_NODE
  pinMode(FAN_PIN, OUTPUT);
  digitalWrite(FAN_PIN, !FAN_ACTIVE_LEVEL);  // เริ่มที่ "ปิดพัดลม"
#endif
  analogReadResolution(12);
  analogSetPinAttenuation(MQ135_PIN, ADC_11db);

  Wire.begin(I2C_SDA, I2C_SCL);
  dht.begin();
  if (!lightMeter.begin(BH1750::CONTINUOUS_HIGH_RES_MODE)) {
    Serial.println("[node] BH1750 ไม่ตอบสนอง ตรวจสาย I2C");
  }

  uploadMode = NODE_UPLOAD;
#if NODE_UPLOAD
  if (!wifiHaveCreds()) {
    uploadMode = 0;
    Serial.println("[net] ยังไม่มี Wi-Fi ใน secrets.h -> ใช้ ESP-NOW อย่างเดียว");
  } else {
    Serial.printf("[net] ต่อ Wi-Fi %s ...", WIFI_SSID);
    if (wifiConnect(20000)) {
      Serial.printf("[net] Wi-Fi OK %s ช่อง %d\n",
                    WiFi.localIP().toString().c_str(), WiFi.channel());
    } else if (uploadMode == 2) {
      Serial.println("[net] ต่อ Wi-Fi ไม่ได้ (โหมด 2) จะลองใหม่ระหว่างทำงาน");
    } else {
      Serial.printf("[net] ต่อ Wi-Fi ไม่ได้ ใช้ NODE_CHANNEL %d แทน\n", NODE_CHANNEL);
    }
  }
#endif

  if (uploadMode != 2) {
    if (!espnowBegin()) {
      Serial.println("[node] เริ่ม ESP-NOW ไม่ได้ กำลังรีสตาร์ต");
      delay(3000);
      ESP.restart();
    }
    Serial.println("[node] ESP-NOW พร้อม (broadcast mode)");
  } else {
    Serial.println("[node] โหมด WiFi: ส่ง HTTP ตรงขึ้น cloud");
  }

  if (DEEP_SLEEP_S > 0) {
    runOnceAndSleep();
    return;
  }

  txQueue = xQueueCreate(TX_QUEUE_LEN, sizeof(SensorPacket));
  xTaskCreatePinnedToCore(taskSample, "sample", 4096, nullptr, 1, nullptr, 1);
  // 6144: โหมด 2 ใช้ HTTPClient + String จึงต้องการ stack มากกว่า ESP-NOW อย่างเดียว
  xTaskCreatePinnedToCore(taskTx, "espnow_tx", 6144, nullptr, 2, nullptr, 0);
  xTaskCreatePinnedToCore(taskStats, "stats", 2560, nullptr, 1, nullptr, 1);
  Serial.println("[node] tasks started");
}

void loop() {
  // งานทั้งหมดอยู่ใน FreeRTOS task; loop ใช้แค่กระพริบ LED ให้เห็นว่าบอร์ดยังทำงาน
  static uint32_t nextBlink = 0;
  if (millis() >= nextBlink) {
    digitalWrite(STATUS_LED, !digitalRead(STATUS_LED));
    nextBlink = millis() + (ackEstop ? 200 : 1000);
  }
  vTaskDelay(pdMS_TO_TICKS(50));
}
