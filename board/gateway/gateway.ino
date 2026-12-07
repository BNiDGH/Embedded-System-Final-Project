/*
 * Gateway CB302 (ESP32-S3): HC-SR04 + OV7670 + servo (+ พัดลมในเวอร์ชัน 1)
 *
 * มี 2 เวอร์ชัน เลือกด้วย FAN_ON_NODE ใน config.h (ต้องตรงกับ sensor_node/config.h)
 *   FAN_ON_NODE 0 (เดิม)  gateway ตัดสินพัดลมเองและขับรีเลย์ GPIO 47
 *   FAN_ON_NODE 1         node ตัดสินและขับพัดลมเอง (รีเลย์ KY-019 ที่ GPIO 25) — gateway รับแค่สถานะ
 *
 * ทำ 4 อย่างตามโจทย์
 *   1. รับ ESP-NOW จาก node แล้วตอบ ack (task espnow_rx)
 *   2. ตัดสินใจพัดลมเองแบบ real-time ด้วย hysteresis + timeout + max on-time (task control)
 *      — เฉพาะเวอร์ชัน 1; เวอร์ชัน 2 รับสถานะพัดลมจาก node แทน
 *   3. ส่งภาพให้ AI แล้วเอา x_norm มาหมุน servo แบบ closed loop (task ai)
 *   4. ส่งข้อมูลดิบ/เหตุการณ์ขึ้น cloud พร้อม spool ลง flash เมื่อเน็ตหลุด (task net)
 *
 * ไลบรารี (Arduino IDE Library Manager)
 *   - ArduinoJson (bblanchon) 6.x
 *   - ESP32Servo (Kevin Harrington)
 *   - esp32-camera (Espressif) ถ้าใช้ OV7670 และบอร์ดมี PSRAM
 *
 * ตั้งค่า Wi-Fi / ที่อยู่ cloud / token ใน secrets.h (ดู secrets.h.example)
 *
 * หมายเหตุช่องสัญญาณ: gateway ต่อ Wi-Fi เราเตอร์ ลำคลื่นจึงเป็นช่องของ AP
 * ตั้ง WEARWISE_CHANNEL ฝั่ง node ให้ตรงกับช่องนี้ (ดูค่าที่ gateway ปริ๊นต์ตอนบูต)
 */

#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <ESP32Servo.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <time.h>

#include "config.h"
#include "../common/wearwise_protocol.h"

#if WEARWISE_CAMERA
#include "esp_camera.h"
#include "img_converters.h"
#include <mbedtls/base64.h>
#endif

// ESP-NOW callback เปลี่ยนรูปแบบระหว่าง Arduino core 2.x กับ 3.x:
//   2.x  onEspNowRecv(const uint8_t *mac, const uint8_t *data, int len)
//   3.x  onEspNowRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len)
// ใช้ typedef ตัวเดียวเพื่อไม่ให้ Arduino สร้าง prototype จาก #if ผิดฝั่ง
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
typedef esp_now_recv_info_t wearwise_recv_info_t;
#else
typedef uint8_t wearwise_recv_info_t;  // 2.x: พารามิเตอร์แรกคือ MAC address
#endif

// ------------------------------------------------------------- สถานะกลาง

// ช่องสะสมค่าของ 1 นาที (ใช้ทำค่าเฉลี่ยตอนออฟไลน์ — รายละเอียดในส่วน spool)
// ต้องประกาศตรงนี้เพราะ Arduino สร้าง prototype ฟังก์ชันไว้บนสุดของไฟล์
struct MinuteSlot {
  uint32_t minute = 0;    // millis()/60000
  uint32_t firstSeq = 0;  // เลขไฟล์ดิบแรก/สุดท้ายของนาทีนี้ (0 = ไม่ได้เขียนดิบ)
  uint32_t lastSeq = 0;
  uint16_t nNode = 0;
  float sTemp = 0, sHum = 0, sGas = 0, sLux = 0, sHop = 0;
  uint16_t nGw = 0;
  float sDist = 0, sServo = 0;
  uint16_t nPerson = 0, nFan = 0, nEstop = 0;
  char nodeId[12] = {0};
  double ts = 0;
  bool emitted = true;  // true = ช่องว่าง (ค่าว่างตั้งต้น), false = กำลังใช้งาน
};

struct NodeState {
  bool valid = false;
  uint32_t lastSeen = 0;
  uint32_t seq = 0;
  float temp = 0, hum = 0, gas = 0, lux = 0, hopMs = 0;
  uint8_t retries = 0;
};

static NodeState nodeState;
static portMUX_TYPE nodeMux = portMUX_INITIALIZER_UNLOCKED;

static volatile bool estopOn = false;
static bool fanOn = false;
#if !FAN_ON_NODE
static uint32_t fanSince = 0;
#endif
static char fanReason[128] = "-";

/*
 * ตัดไบต์ท้ายที่เป็นอักขระ UTF-8 ไม่ครบ
 * snprintf/strncpy ที่บัฟเฟอร์สั้นตัดกลางอักขระไทยได้ ทำให้ JSON ที่ส่งขึ้น cloud
 * มีไบต์ UTF-8 เสียทั้งก้อน -> cloud ตอบ 400 Bad Request -> งานค้างใน spool ตลอดไป
 */
static void cutUtf8Tail(char *s) {
  if (!s) return;
  size_t n = strlen(s);
  while (n > 0) {
    size_t start = n - 1;
    while (start > 0 && ((unsigned char)s[start] & 0xC0) == 0x80) start--;
    const unsigned char lead = (unsigned char)s[start];
    size_t need = 0;
    if ((lead & 0x80) == 0x00) need = 1;
    else if ((lead & 0xE0) == 0xC0) need = 2;
    else if ((lead & 0xF0) == 0xE0) need = 3;
    else if ((lead & 0xF8) == 0xF0) need = 4;
    if (need && n - start >= need) return;  // อักขระสุดท้ายครบแล้ว
    s[start] = '\0';                        // ตัดอักขระที่ขาดกลางทางทิ้ง
    n = start;
  }
}
static int servoAngle = SERVO_SAFE;
static int servoWritten = -1;
static uint32_t gatewaySeq = 0;
static bool timeSynced = false;

// ค่าจาก HC-SR04 ถูกเขียนโดย task control ที่เดียว task อื่นอ่านอย่างเดียว
static volatile bool personPresent = false;
static volatile float lastDistCm = 0.0f;

static bool espnowReady = false;

static QueueHandle_t rxQueue = nullptr;
static TaskHandle_t netTaskHandle = nullptr;
static WebServer web(80);
static Servo servo;

#if WEARWISE_CAMERA
static bool cameraReady = false;
#endif

// ------------------------------------------------------------ spool flash

/*
 * ทุกอย่างที่ต้องขึ้น cloud จะถูกเขียนลง flash ก่อน (store-and-forward)
 * ถ้าเน็ตหลุด ข้อมูลยังอยู่และจะถูกส่งเมื่อกลับมา (E4)
 */
static SemaphoreHandle_t spoolMux = nullptr;
static SemaphoreHandle_t rowBatchMux = nullptr;
static uint32_t spoolCounter = 0;
// จำนวนงานใน spool แบบ cache: อัปเดตตอนเขียน/ลบงานเท่านั้น
// (อ่านจาก dir ทุกครั้งที่ /status ถูกเรียกจะช้าและแย่ง mutex กับ task ส่งข้อมูล)
static volatile int spoolJobs = 0;

// ค่าวัดสำหรับตารางผลในเล่มรายงาน (ดูที่ GET /status)
static volatile uint16_t lastNetMs = 0;    // POST ล่าสุดไป cloud (round trip)
static volatile uint16_t lastAiRtMs = 0;   // POST ล่าสุดไป AI (round trip รวมอ่าน body)
static volatile uint16_t lastAiMs = 0;     // เวลาประมวลผลฝั่ง AI ของเฟรมล่าสุด
// HTTP code ของ POST ล่าสุด (<=0 = ต่อไม่ติด/ส่งไม่ได้) เพื่อดูว่าคิวติดเพราะอะไร
static volatile int lastNetCode = 0;
// เวลาล่าสุดที่ cloud ตอบสำเร็จ (ใช้ตัดสินว่ายังเก็บแถวดิบได้อยู่ไหม)
static volatile uint32_t lastCloudOkMs = 0;

static int spoolCountLocked() {
  File dir = LittleFS.open("/spool");
  if (!dir) return 0;
  int n = 0;
  File f = dir.openNextFile();
  while (f) {
    if (!f.isDirectory()) n++;
    f = dir.openNextFile();
  }
  return n;
}

// ชื่อไฟล์เรียงตามเลขลำดับ การอ่าน/ลบ "ไฟล์แรก" จึงเป็นของเก่าสุดที่ยังไม่ส่ง
static String spoolOldestLocked() {
  File dir = LittleFS.open("/spool");
  if (!dir) return "";
  File f = dir.openNextFile();
  while (f) {
    if (!f.isDirectory()) return String("/spool/") + f.name();
    f = dir.openNextFile();
  }
  return "";
}

// คืนเลข seq ของงานที่เขียนลง flash (0 = เขียนไม่สำเร็จ)
// tag: 'r' = แถวดิบของ /cloud/rows, 'j' = งานอื่น (event/pick/ค่าเฉลี่ย)
static uint32_t pushCloud(const char *path, const String &json, char tag = 'j') {
  if (xSemaphoreTake(spoolMux, pdMS_TO_TICKS(200)) != pdTRUE) return 0;

  if (!LittleFS.exists("/spool")) LittleFS.mkdir("/spool");
  char name[48];
  const uint32_t seq = ++spoolCounter;
  snprintf(name, sizeof(name), "/spool/%c%09lu.job", tag, (unsigned long)seq);
  uint32_t written = 0;
  File f = LittleFS.open(name, FILE_WRITE);
  if (f) {
    f.print(path);
    f.print('\n');
    f.print(json);
    f.close();
    written = seq;
    spoolJobs++;
  }
  // ตรวจเพดานเป็นระยะ ไม่ใช่ทุกครั้ง: ตอนออฟไลน์มีไฟล์เป็นพัน
  // ใช้ค่าที่ cache ไว้แทนการนับไดเรกทอรีใหม่ทั้งรอบ
  if ((seq & 15) == 0 && spoolJobs > SPOOL_MAX_JOBS) {
    String victim = spoolOldestLocked();
    if (victim.length() && LittleFS.remove(victim) && spoolJobs > 0) spoolJobs--;
  }
  xSemaphoreGive(spoolMux);

  if (netTaskHandle) xTaskNotifyGive(netTaskHandle);
  return written;
}

// คืนชื่อไฟล์ของงานเก่าสุดพร้อม path/body (ยังไม่ลบ)
// ไฟล์ที่เปิดไม่ได้หรือว่าง (ไฟดับ/reset ตอนเขียน) จะถูกทิ้งแล้วข้ามไปไฟล์ถัดไป
// ไม่ทำแบบนั้นหัวคิวจะค้างที่ไฟล์เสียไฟล์เดียว แล้ว task net เข้าใจว่า "ไม่มีงาน" ตลอดไป
static bool spoolPeek(String &name, String &path, String &body) {
  if (xSemaphoreTake(spoolMux, pdMS_TO_TICKS(200)) != pdTRUE) return false;
  bool found = false;
  for (int guard = 0; guard < 64; guard++) {
    name = spoolOldestLocked();
    if (!name.length()) break;
    path = "";
    body = "";
    File f = LittleFS.open(name, "r");
    bool bad = !f;
    if (f) {
      path = f.readStringUntil('\n');
      body = f.readString();
      f.close();
      bad = path.length() == 0;
    }
    if (bad) {
      Serial.printf("[spool] ทิ้งงานเสีย %s\n", name.c_str());
      if (LittleFS.remove(name) && spoolJobs > 0) spoolJobs--;
      continue;
    }
    found = true;
    break;
  }
  xSemaphoreGive(spoolMux);
  path.trim();
  return found;
}

static void spoolDelete(const String &name) {
  if (!name.length()) return;
  if (xSemaphoreTake(spoolMux, pdMS_TO_TICKS(200)) != pdTRUE) return;
  if (LittleFS.remove(name) && spoolJobs > 0) spoolJobs--;
  xSemaphoreGive(spoolMux);
}

// ---------------------------------------------------------------- network

static bool postJson(const String &url, const String &body, int *statusOut = nullptr) {
  if (WiFi.status() != WL_CONNECTED) return false;
  HTTPClient http;
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.setConnectTimeout(3000);
  if (!http.begin(url)) return false;
  http.addHeader("Content-Type", "application/json");
  if (strlen(API_TOKEN) > 0) http.addHeader("X-Auth-Token", API_TOKEN);
#if UPLOAD_HTTP_REUSE
  // ต่อ TCP ค้างไว้: ชุดถัดไปข้าม handshake/TLS-less connect (~20-40 ms ต่อครั้ง)
  http.setReuse(true);
#endif
  const uint32_t t0 = millis();
  int code = http.POST(body);
  const uint32_t dt = millis() - t0;
  http.end();
  lastNetCode = code;
  if (statusOut) *statusOut = code;
  if (code >= 200 && code < 300) {
    lastNetMs = (uint16_t)(dt > 60000 ? 60000 : dt);
    return true;
  }
  return false;
}

static double epochNow() {
  time_t t = time(nullptr);
  return (t > 1600000000) ? (double)t + (millis() % 1000) / 1000.0 : 0.0;
}

// template เพื่อรับ doc ขนาดใดก็ได้ (StaticJsonDocument<384> ที่ส่งเข้ามา
// จะไม่ถูกแปลงเป็น temporary แล้วผูกกับ reference ไม่ได้)
// รับ JsonDocument ฐาน จึงใช้ได้กับ StaticJsonDocument ทุกขนาด
// (เดิมประกาศเป็น StaticJsonDocument<512>& ทำให้ doc ขนาดอื่นผูกไม่ได้)
static String jsonOf(const JsonDocument &doc) {
  String out;
  serializeJson(doc, out);
  return out;
}

// -------------------------------------- spool: แถวดิบ + ค่าเฉลี่ย 1 นาที

/*
 * นโยบายเมื่อส่งขึ้น cloud ไม่ได้ (Wi-Fi/cloud ล่ม หรือยังไม่ได้ต่อ Wi-Fi)
 *   - 15 นาทีแรก: เขียนแถวดิบทุกแถวเหมือนเดิม (ไฟล์ละ 1 งาน) เผื่อเน็ตกลับมาเร็ว
 *   - หลังจากนั้น: หยุดเขียนแถวดิบ รวมเป็น "ค่าเฉลี่ย 1 นาที" นาทีละ 1 ไฟล์
 *   - แถวดิบของนาทีที่ยังค้างอยู่จะถูกรวบเป็นค่าเฉลี่ยแล้วลบเมื่อครบ 15 นาที
 *
 * ทำไมต้องทำ: LittleFS จองไฟล์ละ 1 บล็อก 4 KB การเขียน 2 แถว/2 วินาที
 * = 86,400 ไฟล์/วัน (~345 MB) ล้น 7 MB ภายใน 3 นาที
 * แต่ค่าเฉลี่ย 1 นาทีใช้เพียง ~1,440 ไฟล์/วัน (~5.9 MB) = อยู่ได้ 24 ชม.
 *
 * ข้อแลกเปลี่ยน: รายละเอียดระดับวินาทีมีแค่ 15 นาทีแรก และค่าเฉลี่ย 1 แถวรวม
 * ทั้งข้อมูล node + gateway (node_id ใช้ของแหล่งที่มีข้อมูล ฟิลด์อีกฝั่งยังอยู่ในแถว)
 */

static MinuteSlot minuteSlots[SPOOL_MINUTE_SLOTS];

// ---------------------------------------- รวมแถวดิบเป็นชุด (batch)
/*
 * แถวดิบไม่ถูกเขียนลง flash ทันที แต่ดองใน RAM ก่อนแล้วเขียนเป็นงานเดียว
 * (ไฟล์เดียวมียอดหลายแถว) เพื่อลดทั้งจำนวนไฟล์และจำนวน HTTP request
 *
 * ประกาศไว้ตรงนี้เพราะ Arduino สร้าง prototype ฟังก์ชันไว้บนสุดของไฟล์
 */
static String rowBatch;              // ข้อความ JSON ของแถว คั่นด้วย ','
static uint16_t rowBatchCount = 0;
static uint16_t rowBatchMinute = 0;  // นาที (slot) ของชุดที่กำลังดอง
static int8_t rowBatchSlot = -1;     // index ใน minuteSlots (ใช้อัปเดต firstSeq/lastSeq)
static uint32_t rowBatchStartMs = 0;
static size_t rowBatchBytes = 0;

// ต้องเรียกขณะถือ rowBatchMux
static void flushRowBatchLocked() {
  if (!rowBatchCount) return;

  String body;
  body.reserve(rowBatch.length() + 16);
  body += "{\"rows\":[";
  body += rowBatch;
  body += "]}";

  const uint32_t minute = rowBatchMinute;
  const int8_t idx = rowBatchSlot;
  rowBatch = "";
  rowBatchCount = 0;
  rowBatchBytes = 0;
  rowBatchSlot = -1;

  // 1 ชุด = 1 ไฟล์ใน spool = 1 POST (cloud รับ {"rows":[...]} ได้อยู่แล้ว)
  const uint32_t seq = pushCloud("/cloud/rows", body, 'r');
  if (seq && idx >= 0 && idx < (int8_t)SPOOL_MINUTE_SLOTS) {
    MinuteSlot &slot = minuteSlots[idx];
    if (slot.minute == minute && !slot.emitted) {
      if (!slot.firstSeq) slot.firstSeq = seq;
      slot.lastSeq = seq;
    }
  }
}

static void flushRowBatch() {
  if (!rowBatchMux) return;
  if (xSemaphoreTake(rowBatchMux, pdMS_TO_TICKS(300)) != pdTRUE) return;
  flushRowBatchLocked();
  xSemaphoreGive(rowBatchMux);
}

// ดองนานเกิน ROW_BATCH_MAX_MS หรือยัง (เรียกจาก task net ทุก UPLOAD_WAKE_MS)
static void rowBatchAgeTick() {
  if (!rowBatchCount || !rowBatchStartMs) return;
  if (millis() - rowBatchStartMs < ROW_BATCH_MAX_MS) return;
  flushRowBatch();
}

// ต่อแถวเข้าชุด; เต็มชุด/ขึ้นนาทีใหม่ = เทชุดเดิมลง spool ก่อน
static void rowBatchAdd(const String &rowJson, int8_t slotIdx, uint32_t minute) {
  if (!rowBatchMux) return;
  if (xSemaphoreTake(rowBatchMux, pdMS_TO_TICKS(300)) != pdTRUE) return;

  if (rowBatchCount &&
      (minute != rowBatchMinute || rowBatchCount >= ROW_BATCH_MAX ||
       rowBatchBytes + rowJson.length() + 1 > ROW_BATCH_BYTES)) {
    flushRowBatchLocked();
  }
  if (!rowBatchCount) {
    rowBatchMinute = (uint16_t)minute;
    rowBatchSlot = slotIdx;
    rowBatchStartMs = millis();
  }
  rowBatch.reserve(rowBatch.length() + rowJson.length() + 2);
  if (rowBatchCount) rowBatch += ',';
  rowBatch += rowJson;
  rowBatchBytes += rowJson.length() + 1;
  rowBatchCount++;

  xSemaphoreGive(rowBatchMux);
  if (netTaskHandle) xTaskNotifyGive(netTaskHandle);
}

// ยังอยู่ในหน้าต่างที่เก็บแถวดิบอยู่ไหม (ถ้าไม่ = เริ่มรวมค่าเฉลี่ย)
static bool rawAllowed() {
  return (uint32_t)(millis() - lastCloudOkMs) < SPOOL_RAW_WINDOW_MS;
}

static MinuteSlot *minuteSlot(uint32_t minute) {
  MinuteSlot *reuse = nullptr;
  for (uint8_t i = 0; i < SPOOL_MINUTE_SLOTS; i++) {
    MinuteSlot &s = minuteSlots[i];
    if (!s.emitted && s.minute == minute) return &s;
    if (!reuse && s.emitted) reuse = &s;
  }
  if (!reuse) {
    // ไม่ควรเกิด: 24 ช่องพอสำหรับหน้าต่าง 15 นาที — กันไว้ด้วยการหยิบช่องเก่าสุด
    Serial.println("[spool] ช่องนาทีเต็ม ผิดปกติ");
    reuse = &minuteSlots[0];
    for (uint8_t i = 1; i < SPOOL_MINUTE_SLOTS; i++) {
      if (minuteSlots[i].minute < reuse->minute) reuse = &minuteSlots[i];
    }
  }
  *reuse = MinuteSlot();
  reuse->minute = minute;
  reuse->emitted = false;
  return reuse;
}

// ชื่อไฟล์ใน spool: <tag><9 หลัก>.job
static bool spoolNameSeq(const char *name, char *tag, uint32_t *seq) {
  const size_t len = strlen(name);
  if (len != 14 || strcmp(name + len - 4, ".job") != 0) return false;
  char *end = nullptr;
  const unsigned long v = strtoul(name + 1, &end, 10);
  if (end != name + len - 4) return false;
  if (tag) *tag = name[0];
  if (seq) *seq = (uint32_t)v;
  return true;
}

static uint16_t spoolRangeCount(char tag, uint32_t first, uint32_t last) {
  if (!first || last < first) return 0;
  if (xSemaphoreTake(spoolMux, pdMS_TO_TICKS(200)) != pdTRUE) return 0;
  uint16_t n = 0;
  File dir = LittleFS.open("/spool");
  if (dir) {
    for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
      char t;
      uint32_t s;
      if (!f.isDirectory() && spoolNameSeq(f.name(), &t, &s) && t == tag && s >= first && s <= last) n++;
    }
    dir.close();
  }
  xSemaphoreGive(spoolMux);
  return n;
}

// ลบไฟล์ดิบทั้งหมดในช่วง seq ที่ระบุ
// เดิมหยุดที่ 300 ไฟล์ต่อรอบ แต่ผู้เรียกตั้ง emitted = true ไปแล้ว
// -> ไฟล์ที่เหลือจะถูกลืม ค้างใน flash และไปซ้ำกับค่าเฉลี่ยที่เขียนไว้
// ตอนนี้ลบจนหมดช่วง โดยปล่อย mutex เป็นช่วง ๆ ให้ task อื่นได้ทํางาน
static void spoolRemoveRange(char tag, uint32_t first, uint32_t last) {
  if (!first || last < first) return;
  uint16_t removed = 0;
  for (;;) {
    String victim;
    if (xSemaphoreTake(spoolMux, pdMS_TO_TICKS(200)) != pdTRUE) return;
    File dir = LittleFS.open("/spool");
    if (dir) {
      for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
        char t;
        uint32_t s;
        if (!f.isDirectory() && spoolNameSeq(f.name(), &t, &s) && t == tag && s >= first && s <= last) {
          victim = String("/spool/") + f.name();
          break;
        }
      }
      dir.close();
    }
    if (victim.length()) {
      if (LittleFS.remove(victim) && spoolJobs > 0) spoolJobs--;
      removed++;
    }
    xSemaphoreGive(spoolMux);

    if (!victim.length()) break;                       // ลบครบทุกไฟล์ในช่วงแล้ว
    if ((removed % 20) == 0) vTaskDelay(pdMS_TO_TICKS(1));  // พักหายใจทุก 20 ไฟล์
  }
}

/*
 * กู้ลำดับงานจากไฟล์ที่ค้างอยู่ตอนบูต (ชื่อไฟล์ = <tag><9 หลัก>.job)
 * ถ้าไม่ทำ spoolCounter จะเริ่มที่ 1 ใหม่ทุกครั้งที่รีบูต -> ชื่อชนไฟล์เก่า
 * และ LittleFS.open(FILE_WRITE) เขียนทับงานที่ยังไม่ส่ง (ข้อมูลหายเงียบ ๆ)
 */
static void spoolCounterRecover() {
  uint32_t maxSeq = 0;
  File dir = LittleFS.open("/spool");
  if (dir) {
    for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
      if (f.isDirectory()) continue;
      char tag;
      uint32_t seq;
      if (spoolNameSeq(f.name(), &tag, &seq) && seq > maxSeq) maxSeq = seq;
    }
    dir.close();
  }
  spoolCounter = maxSeq;
  spoolJobs = spoolCountLocked();
  if (maxSeq) {
    Serial.printf("[spool] งานค้าง %u ไฟล์ ต่อลำดับจาก #%lu (ไม่เขียนทับของเก่า)\n",
                  (unsigned)spoolJobs, (unsigned long)maxSeq);
  }
}

static void writeAggregate(MinuteSlot &s) {
  StaticJsonDocument<512> d;
  if (s.ts > 0) d["ts"] = s.ts;
  d["node_id"] = s.nodeId[0] ? s.nodeId : GATEWAY_ID;

  if (s.nNode) {
    const float n = (float)s.nNode;
    d["temp"] = roundf(s.sTemp / n * 10) / 10.0f;
    d["hum"] = roundf(s.sHum / n * 10) / 10.0f;
    d["gas"] = roundf(s.sGas / n);
    d["lux"] = roundf(s.sLux / n);
    d["hop_ms"] = roundf(s.sHop / n * 10) / 10.0f;
  }
  if (s.nGw) {
    const float g = (float)s.nGw;
    d["dist_cm"] = roundf(s.sDist / g * 10) / 10.0f;
    d["person"] = (s.nPerson * 2 > s.nGw) ? 1 : 0;
    d["fan"] = (s.nFan * 2 > s.nGw) ? 1 : 0;
    d["estop"] = s.nEstop ? 1 : 0;
    d["servo"] = (int)roundf(s.sServo / g);
    if (!s.nNode) d["hop_ms"] = 0;
  }
  d["note"] = "ค่าเฉลี่ย 1 นาที (ออฟไลน์)";

  pushCloud("/cloud/rows", jsonOf(d));
}

// เรียกแทน pushCloud("/cloud/rows", ...) เพื่อสะสมค่าเฉลี่ยรายนาทีด้วย
static void pushRow(bool isNode, const JsonDocument &doc) {
  const uint32_t minute = millis() / SPOOL_MINUTE_MS;
  MinuteSlot *s = minuteSlot(minute);
  const int8_t slotIdx = s ? (int8_t)(s - minuteSlots) : -1;
  if (s) {
    if (s->nNode + s->nGw == 0) {
      s->ts = epochNow();
      const char *id = doc["n"] | "";
      strncpy(s->nodeId, id, sizeof(s->nodeId) - 1);
      s->nodeId[sizeof(s->nodeId) - 1] = '\0';
    }
    // แถวดิบใช้ key ย่อ (t/h/g/l/m/d/v/p/f/e) ตามที่ cloud/app.py แปลงกลับ
    if (isNode) {
      s->nNode++;
      s->sTemp += (doc["t"] | 0.0f);
      s->sHum += (doc["h"] | 0.0f);
      s->sGas += (doc["g"] | 0.0f);
      s->sLux += (doc["l"] | 0.0f);
      s->sHop += (doc["m"] | 0.0f);
    } else {
      s->nGw++;
      s->sDist += (doc["d"] | 0.0f);
      s->sServo += (doc["v"] | 0.0f);
      s->nPerson += (uint16_t)(doc["p"] | 0);
      s->nFan += (uint16_t)(doc["f"] | 0);
      s->nEstop += (uint16_t)(doc["e"] | 0);
    }
  }

  // ออฟไลน์นานแล้ว: เก็บเฉพาะค่าเฉลี่ยรายนาที แต่ต้องเทแถวที่ดองไว้ลง flash ก่อน
  if (!rawAllowed()) {
    flushRowBatch();
    return;
  }

  String json;
  serializeJson(doc, json);
  rowBatchAdd(json, slotIdx, minute);
}

// เรียกจาก loop(): รวบแถวดิบที่นานเกินหน้าต่างเป็นค่าเฉลี่ย 1 นาที
static void spoolCompactTick() {
  const uint32_t nowMin = millis() / SPOOL_MINUTE_MS;
  // แถวที่ยังดองค้างของนาทีที่ผ่านไปแล้ว ต้องลง flash ก่อนรวบเป็นค่าเฉลี่ย
  if (rowBatchCount && nowMin > rowBatchMinute) flushRowBatch();
  for (uint8_t i = 0; i < SPOOL_MINUTE_SLOTS; i++) {
    MinuteSlot &s = minuteSlots[i];
    if (s.emitted || nowMin <= s.minute) continue;
    // ยังออนไลน์อยู่: ให้เวลาอัปโหลดก่อนจนครบ 15 นาที
    if (rawAllowed() && (nowMin - s.minute) < SPOOL_RAW_KEEP_MIN) continue;

    if (!s.firstSeq) {
      // นาทีนี้เก็บเป็นค่าเฉลี่ยอยู่แล้ว (ไม่ได้เขียนแถวดิบลง flash)
      if (s.nNode || s.nGw) writeAggregate(s);
    } else {
      const uint16_t pending = spoolRangeCount('r', s.firstSeq, s.lastSeq);
      if (pending) {
        writeAggregate(s);
        spoolRemoveRange('r', s.firstSeq, s.lastSeq);
        Serial.printf("[spool] รวมนาที %lu เป็นค่าเฉลี่ย (%u ไฟล์ดิบ)\n",
                      (unsigned long)s.minute, pending);
      }
      // ไม่มีไฟล์ค้าง = อัปโหลดขึ้น cloud ครบแล้ว ไม่ต้องเก็บซ้ำ
    }
    s.emitted = true;
  }
}

static void postEvent(const char *kind, const String &text) {
  // ข้อความภาษาไทยยาวได้ถึง ~200 ไบต์ (ชื่อเสื้อผ้า 60 ไบต์ + คำอธิบาย) จึงใช้ 512
  char safe[256];
  strncpy(safe, text.c_str(), sizeof(safe) - 1);
  safe[sizeof(safe) - 1] = '\0';
  cutUtf8Tail(safe);  // ต้นทางอาจตัดกลางอักขระไทยมาแล้ว
  StaticJsonDocument<512> d;
  d["node_id"] = GATEWAY_ID;
  d["kind"] = kind;
  d["text"] = safe;
  double ts = epochNow();
  if (ts > 0) d["ts"] = ts;
  pushCloud("/cloud/events", jsonOf(d));
}

static bool ensureWifi(uint32_t budgetMs = 12000) {
  if (WiFi.status() == WL_CONNECTED) return true;
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < budgetMs) {
    vTaskDelay(pdMS_TO_TICKS(200));
  }
  if (WiFi.status() != WL_CONNECTED) return false;

  Serial.printf("[net] WiFi connected %s (channel %d) <- ตั้ง NODE_CHANNEL ของ node เป็น %d\n",
                WiFi.localIP().toString().c_str(), WiFi.channel(), WiFi.channel());
  // ปิด modem-sleep: เปิดไว้จะทำให้แต่ละ HTTP request แกว่ง 100-300 ms
  // (แลกกับกินไฟขึ้นเล็กน้อย ซึ่งไม่ใช่ปัญหาของตู้ที่เสียบไฟตลอด)
  WiFi.setSleep(false);
  if (!timeSynced) {
    configTime(0, 0, "pool.ntp.org", "time.google.com");
    struct tm tmNow;
    if (getLocalTime(&tmNow, 5000)) timeSynced = true;
  }
  return true;
}

// ------------------------------------------------------------------- fan

#if !FAN_ON_NODE
// ---------- เวอร์ชัน 1: gateway ตัดสินและขับรีเลย์เอง ----------

static void setFan(bool on, const char *reason) {
  strncpy(fanReason, reason, sizeof(fanReason) - 1);
  fanReason[sizeof(fanReason) - 1] = '\0';
  cutUtf8Tail(fanReason);
  if (on == fanOn) return;

  fanOn = on;
  digitalWrite(FAN_RELAY_PIN, on ? RELAY_ACTIVE_LEVEL : !RELAY_ACTIVE_LEVEL);
  fanSince = on ? millis() : 0;

  char text[140];
  snprintf(text, sizeof(text), "พัดลม%s: %s", on ? "เปิด" : "ปิด", reason);
  postEvent("fan", text);
  Serial.printf("[fan] %s\n", text);
}

static bool liveNode(uint32_t now) {
  portENTER_CRITICAL(&nodeMux);
  bool ok = nodeState.valid && (now - nodeState.lastSeen < NODE_TIMEOUT_MS);
  portEXIT_CRITICAL(&nodeMux);
  return ok;
}

static void fanDecision(uint32_t now) {
  if (estopOn) {
    setFan(false, "หยุดฉุกเฉิน");
    servoAngle = SERVO_SAFE;
    return;
  }
  if (!liveNode(now)) {
    setFan(false, "ไม่ได้รับข้อมูลจาก node เกิน NODE_TIMEOUT_MS");
    return;
  }

  float hum, gas;
  portENTER_CRITICAL(&nodeMux);
  hum = nodeState.hum;
  gas = nodeState.gas;
  portEXIT_CRITICAL(&nodeMux);

  char reason[96];
  if (!fanOn && (hum >= HUM_ON || gas >= GAS_ON)) {
    snprintf(reason, sizeof(reason), "ความชื้น %.0f%% / ก๊าซ %.0f ถึงเกณฑ์เปิด", hum, gas);
    setFan(true, reason);
  } else if (fanOn && hum < HUM_OFF && gas < GAS_OFF) {
    snprintf(reason, sizeof(reason), "ความชื้น %.0f%% / ก๊าซ %.0f ต่ำกว่าเกณฑ์ปิด", hum, gas);
    setFan(false, reason);
  } else if (fanOn && fanSince && (now - fanSince > FAN_MAX_ON_MS)) {
    setFan(false, "ครบเวลา FAN_MAX_ON_MS กันพัดลมร้อนเกิน");
  }
}

#else
// ---------- เวอร์ชัน 2: node ขับพัดลมเอง gateway เป็นผู้รับรายงาน ----------
/*
 * gateway ไม่มีรีเลย์แล้ว จึงไม่มีคำตัดสินใด ๆ — เก็บสถานะที่ node ส่งมา
 * (MSG_FANSTATE) ไว้ใช้ในแถว cloud, ack และ /status
 */
static QueueHandle_t fanQueue = nullptr;

static void fanMirrorUpdate(const FanStatePacket &f) {
  const bool wasOn = fanOn;
  fanOn = f.on != 0;

  char reason[128];
  switch (f.reason) {
    case FAN_REASON_HUM_HIGH:
      snprintf(reason, sizeof(reason), "ความชื้น %.0f%% ถึงเกณฑ์เปิด (ก๊าซ %.0f)", f.hum, f.gas);
      break;
    case FAN_REASON_GAS_HIGH:
      snprintf(reason, sizeof(reason), "ก๊าซ %.0f ถึงเกณฑ์เปิด (ความชื้น %.0f%%)", f.gas, f.hum);
      break;
    case FAN_REASON_BELOW:
      snprintf(reason, sizeof(reason), "ความชื้น %.0f%% / ก๊าซ %.0f ต่ำกว่าเกณฑ์ปิด", f.hum, f.gas);
      break;
    case FAN_REASON_MAX_ON:
      snprintf(reason, sizeof(reason), "เปิดต่อเนื่องครบเพดานเวลา node ตัดไฟเอง");
      break;
    case FAN_REASON_ESTOP:
      snprintf(reason, sizeof(reason), "หยุดฉุกเฉิน");
      break;
    case FAN_REASON_NO_SENSOR:
      snprintf(reason, sizeof(reason), "node อ่าน DHT22 ไม่ได้");
      break;
    default:
      snprintf(reason, sizeof(reason), "node รายงานสถานะ (seq %lu)", (unsigned long)f.seq);
      break;
  }

  cutUtf8Tail(reason);
  strncpy(fanReason, reason, sizeof(fanReason) - 1);
  fanReason[sizeof(fanReason) - 1] = '\0';
  cutUtf8Tail(fanReason);
  if (fanOn == wasOn) return;

  char text[192];
  snprintf(text, sizeof(text), "พัดลม%s: %s", fanOn ? "เปิด" : "ปิด", reason);
  postEvent("fan", text);
  Serial.printf("[fan] %s (จาก node %s)\n", text, f.node_id);
}
#endif

// -------------------------------------------------------------- HC-SR04

static volatile uint32_t echoStartUs = 0;
static volatile uint32_t echoWidthUs = 0;
static portMUX_TYPE echoMux = portMUX_INITIALIZER_UNLOCKED;

void IRAM_ATTR echoISR() {
  uint32_t nowUs = micros();
  if (digitalRead(ECHO_PIN) == HIGH) {
    echoStartUs = nowUs;
  } else if (echoStartUs) {
    uint32_t width = nowUs - echoStartUs;
    portENTER_CRITICAL_ISR(&echoMux);
    echoWidthUs = width;
    portEXIT_CRITICAL_ISR(&echoMux);
    echoStartUs = 0;
  }
}

// ยิง trigger แล้วอ่านความกว้างพัลส์ที่ ISR เก็บไว้ (ไม่ busy-poll ใน ISR)
static bool readDistanceCm(float &cm) {
  digitalWrite(TRIG_PIN, LOW);
  delayMicroseconds(2);
  digitalWrite(TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(TRIG_PIN, LOW);

  uint32_t waitUntil = millis() + 60;
  while (millis() < waitUntil) {
    uint32_t width;
    portENTER_CRITICAL(&echoMux);
    width = echoWidthUs;
    if (width > 0) echoWidthUs = 0;
    portEXIT_CRITICAL(&echoMux);

    if (width > 0) {
      cm = width / 58.0f;
      return cm > 2.0f && cm < 450.0f;
    }
    vTaskDelay(pdMS_TO_TICKS(2));
  }
  return false;
}

// ------------------------------------------------------------------ AI

#if WEARWISE_CAMERA
// ค่าทั้งหมดคัดลอกจาก for_test_board/testmodul/camconlor_final.ino ที่ทดสอบผ่านบนกล่องจริง
// จุดที่เคยพลาด: ต้องเปิด XCLK เอง 10 MHz ก่อน esp_camera_init() ไดรเวอร์เริ่ม
// นาฬิกาเองเร็วเกินไปจน SCCB หาเซนเซอร์ไม่เจอ (0x105 / 0x106)
#define CAM_XCLK_LEDC_CHANNEL 2  // ห้ามใช้ channel 0: ESP32Servo จองให้ servo

// ความละเอียดปัจจุบัน: เริ่มที่ QVGA แล้วลดเองถ้าจัดหน่วยความจำ encode ไม่พอ
static framesize_t camFrameSize = FRAMESIZE_QVGA;

static bool cameraStart(framesize_t fs) {
  ledcSetup(CAM_XCLK_LEDC_CHANNEL, 10000000, 1);
  ledcAttachPin(CAM_PIN_XCLK, CAM_XCLK_LEDC_CHANNEL);
  ledcWrite(CAM_XCLK_LEDC_CHANNEL, 1);
  delay(300);

  camera_config_t cfg = {};
  // ช่อง LEDC นี้ไม่ถูกใช้เพราะ pin_xclk = -1 (เราจ่าย XCLK เองข้างบน)
  cfg.ledc_channel = LEDC_CHANNEL_1;
  cfg.ledc_timer = LEDC_TIMER_1;
  cfg.pin_pwdn = CAM_PIN_PWDN;
  cfg.pin_reset = CAM_PIN_RESET;
  cfg.pin_xclk = -1;  // ไดรเวอร์ไม่ต้องสร้าง XCLK เอง
  cfg.pin_sccb_sda = CAM_PIN_SIOD;
  cfg.pin_sccb_scl = CAM_PIN_SIOC;
  cfg.pin_d7 = CAM_PIN_D7;
  cfg.pin_d6 = CAM_PIN_D6;
  cfg.pin_d5 = CAM_PIN_D5;
  cfg.pin_d4 = CAM_PIN_D4;
  cfg.pin_d3 = CAM_PIN_D3;
  cfg.pin_d2 = CAM_PIN_D2;
  cfg.pin_d1 = CAM_PIN_D1;
  cfg.pin_d0 = CAM_PIN_D0;
  cfg.pin_vsync = CAM_PIN_VSYNC;
  cfg.pin_href = CAM_PIN_HREF;
  cfg.pin_pclk = CAM_PIN_PCLK;
  cfg.xclk_freq_hz = 10000000;
  cfg.pixel_format = PIXFORMAT_RGB565;  // OV7670 ไม่มี JPEG encoder ในตัว
  cfg.frame_size = fs;
  cfg.jpeg_quality = 12;
  cfg.fb_count = 1;
#if defined(BOARD_HAS_PSRAM)
  cfg.fb_location = CAMERA_FB_IN_PSRAM;  // มี PSRAM ก็ย้าย framebuffer ไปนั่นเพื่อเหลือ DRAM
#else
  cfg.fb_location = CAMERA_FB_IN_DRAM;   // กล่องที่ทดสอบผ่านไม่ใช้ PSRAM
#endif
  cfg.grab_mode = CAMERA_GRAB_LATEST;

  esp_err_t err = esp_camera_init(&cfg);
  if (err != ESP_OK) {
    Serial.printf("[cam] init failed 0x%x (ตรวจสาย OV7670 / XCLK ที่ GPIO %d)\n",
                  err, CAM_PIN_XCLK);
    return false;
  }

  // เหมือนสเก็ตช์ทดสอบ: ตรึงขา RGB (38/48) เป็น LOW กันสัญญาณรบกวนทำให้ไฟติดเอง
  pinMode(38, OUTPUT);
  digitalWrite(38, LOW);
  pinMode(48, OUTPUT);
  digitalWrite(48, LOW);
  return true;
}

static bool cameraBegin() { return cameraStart(camFrameSize); }

/*
 * frame2jpg() จองบัฟเฟอร์ภาพ JPEG ขนาด ~ (width x height x 2) + 3100 ไบต์
 * QVGA RGB565 = 153 KB (framebuffer) + 157 KB (บัฟเฟอร์ JPEG) = 310 KB
 * ซึ่งเกิน DRAM ที่เหลือหลัง WiFi/HTTP/LittleFS -> "to_jpg: JPG buffer malloc failed"
 * QQVGA = 38 KB + 41 KB = 79 KB จึงผ่าน
 * ลดครั้งเดียวต่อการบูต (ไม่กระพริบไปมา) แล้วเริ่มกล้องใหม่ที่ความละเอียดต่ำลง
 */
static void cameraDowngrade() {
  if (camFrameSize <= FRAMESIZE_QQVGA) return;
  esp_camera_deinit();
  camFrameSize = FRAMESIZE_QQVGA;
  cameraReady = cameraStart(camFrameSize);
  Serial.printf("[cam] ลดความละเอียดเป็น QQVGA (DRAM ไม่พอ encode JPEG) ready=%d\n",
                (int)cameraReady);
}

/*
 * frame2jpg() ของ esp32-camera จองบัฟเฟอร์ JPEG แบบเหมารวม 128 KB ทุกครั้ง
 * (fmt2jpg: int jpg_buf_len = 128*1024) ซึ่งไม่เหลือที่ใน DRAM หลัง WiFi/HTTP
 * -> "E to_jpg: JPG buffer malloc failed" แม้จะลดความละเอียดลงแล้วก็ตาม
 * ทางออก: ใช้ frame2jpg_cb() ที่เขียน JPEG ออกมาเป็นตอน ๆ ลงบัฟเฟอร์ที่เราจองเอง
 */
#define CAM_JPEG_MAX (48 * 1024)  // QVGA Q60 ปกติ 10-25 KB

struct JpgSink {
  uint8_t *buf;
  size_t cap;
  size_t len;
  bool overflow;
};

static size_t jpgSinkCb(void *arg, size_t index, const void *data, size_t len) {
  (void)index;
  JpgSink *s = (JpgSink *)arg;
  if (!data || len == 0) return 0;  // สิ้นสุดภาพ
  if (s->len + len > s->cap) {
    s->overflow = true;
    return 0;
  }
  memcpy(s->buf + s->len, data, len);
  s->len += len;
  return len;
}

// จับภาพแล้วแปลงเป็น JPEG base64 (OV7670 ให้ RGB565 เราจึง encode เอง)
static String captureBase64Jpeg() {
  if (!cameraReady) return "";
  camera_fb_t *fb = esp_camera_fb_get();
  if (!fb) return "";

  uint8_t *jpg = nullptr;
  size_t jpgLen = 0;
  bool ownJpg = false;

  if (fb->format == PIXFORMAT_JPEG) {
    jpg = fb->buf;
    jpgLen = fb->len;
  } else {
    JpgSink sink = {(uint8_t *)malloc(CAM_JPEG_MAX), CAM_JPEG_MAX, 0, false};
    const bool ok = sink.buf && frame2jpg_cb(fb, AI_JPEG_QUALITY, jpgSinkCb, &sink) &&
                    !sink.overflow && sink.len > 0;
    if (!ok) {
      Serial.printf("[cam] encode JPEG ไม่สำเร็จ (malloc=%d overflow=%d) — ลดความละเอียด\n",
                    (int)(sink.buf != nullptr), (int)sink.overflow);
      if (sink.buf) free(sink.buf);
      esp_camera_fb_return(fb);
      cameraDowngrade();
      return "";
    }
    jpg = sink.buf;
    jpgLen = sink.len;
    ownJpg = true;
  }

  size_t b64Len = 0;
  mbedtls_base64_encode(nullptr, 0, &b64Len, jpg, jpgLen);

  // Arduino String ไม่มี resize(): จองบัฟเฟอร์เองแล้วสร้าง String จากผลลัพธ์
  // (mbedtls_base64_encode เติม '\0' ให้เมื่อ olen เผื่อไว้ 1 ไบต์)
  char *buf = (char *)malloc(b64Len + 1);
  String out;
  if (!buf) {
    // base64 ไม่มีที่พอ: ลดความละเอียดเพื่อรอบหน้า
    if (ownJpg) free(jpg);
    esp_camera_fb_return(fb);
    cameraDowngrade();
    return "";
  }
  size_t written = 0;
  int rc = mbedtls_base64_encode((unsigned char *)buf, b64Len + 1,
                                 &written, jpg, jpgLen);
  if (rc == 0) out = String(buf);
  free(buf);

  if (ownJpg) free(jpg);
  esp_camera_fb_return(fb);
  return out;
}
#endif

static void countPick(const String &label) {
  StaticJsonDocument<128> d;
  d["node_id"] = GATEWAY_ID;
  d["label"] = label;
  // ผ่าน spool เหมือนข้อมูลอื่น: cloud ล่มก็ไม่หาย
  pushCloud("/api/pick", jsonOf(d));
}

static uint32_t lastAiEventMs = 0;

#if WEARWISE_CAMERA
/*
 * connection เดียวใช้ซ้ำทุกเฟรม (keep-alive)
 * เดิมสร้าง HTTPClient ในฟังก์ชันและ end() ทุกเฟรม = TCP handshake ใหม่ทุก 4-5 s
 * ตอนนี้ไม่เรียก end() เมื่อสำเร็จ socket จึงค้างไว้ให้เฟรมถัดไปใช้ต่อ
 * (ถ้า error ค่อย end() + เริ่มใหม่ในเฟรมหน้า)
 */
static HTTPClient aiHttp;
static bool aiHttpReady = false;

static void aiHttpReset() {
  if (aiHttpReady) aiHttp.end();
  aiHttpReady = false;
}
#endif

// คืน true เมื่อ AI เจอเป้าและได้ป้ายมาใน labelOut (ใช้โหวตสรุปเป็น 1 ชุด)
static bool aimCamera(bool approach, String &labelOut) {
#if WEARWISE_CAMERA
  if (!cameraReady) return false;
  String frame = captureBase64Jpeg();
  if (frame.length() == 0) return false;

  // ประกอบ JSON เอง: เลี่ยงสำเนาภาพอีกชุดที่ DynamicJsonDocument + serializeJson ทำ
  // (base64 มีแต่ A-Za-z0-9+/= จึงไม่มีอักขระที่ต้อง escape)
  String body;
  body.reserve(frame.length() + 96);
  body += "{\"node_id\":\"";
  body += GATEWAY_ID;
  body += "\",\"approach\":";
  body += approach ? "true" : "false";
  const double ts = epochNow();
  if (ts > 0) {
    body += ",\"t_sent\":";
    body += String(ts, 3);
  }
  body += ",\"image_b64\":\"";
  body += frame;
  body += "\"}";

  StaticJsonDocument<512> r;
  {
    if (!aiHttpReady) {
      aiHttp.setTimeout(HTTP_TIMEOUT_MS);
      aiHttp.setConnectTimeout(3000);
      if (!aiHttp.begin(String(AI_URL) + "/ai/aim")) return false;
      aiHttp.setReuse(true);  // ต่อ TCP ค้างไว้ ไม่ handshake ใหม่ทุกเฟรม
      aiHttpReady = true;
    }
    // addHeader ค่าเริ่มต้น replace=true: header ไม่ทับซ้อนกันข้ามเฟรม
    aiHttp.addHeader("Content-Type", "application/json");
    if (strlen(API_TOKEN) > 0) aiHttp.addHeader("X-Auth-Token", API_TOKEN);
    const uint32_t t0 = millis();
    const int code = aiHttp.POST(body);
    if (code < 200 || code >= 300) {
      aiHttpReset();  // ให้เฟรมหน้าเริ่ม connection ใหม่
      postEvent("ai", "เรียก AI ไม่สำเร็จ HTTP " + String(code));
      return false;
    }
    DeserializationError err = deserializeJson(r, aiHttp.getStream());
    if (err) {
      aiHttpReset();
      return false;
    }
    const uint32_t dt = millis() - t0;
    lastAiRtMs = (uint16_t)(dt > 60000 ? 60000 : dt);
    lastAiMs = (uint16_t)(r["ai_ms"] | 0.0f);
  }

  if (!r["found"].as<bool>()) {
    servoAngle = SERVO_SAFE;
    postEvent("ai", "AI ไม่พบเป้า กล้องกลับมุมปลอดภัย");
    return false;
  }

  float x = r["x_norm"] | 0.5f;
  int angle = (int)roundf(SERVO_MIN + x * (SERVO_MAX - SERVO_MIN));
  if (angle < SERVO_MIN) angle = SERVO_MIN;
  if (angle > SERVO_MAX) angle = SERVO_MAX;
  servoAngle = angle;

  char text[200];
  snprintf(text, sizeof(text), "AI เห็น %s (%.0f%%) x=%.2f -> servo %d องศา (%.0f ms)",
           (const char *)(r["label"] | "ไม่ทราบ"), (r["confidence"] | 0.0f) * 100.0f, x, angle,
           r["ai_ms"] | 0.0f);
  // ไม่ยิง event ทุกเฟรม: ส่งตอนมีคนเข้ามาใหม่หรือทุก 30 วินาที
  // ตอนออฟไลน์ยาว ๆ งด event ประจำรอบ (เหลือเฉพาะตอนมีคนเข้ามาใหม่)
  // ไม่งั้น event จะกินโควต้าไฟล์จนค่าเฉลี่ย 24 ชม.ไม่พอ
  if (approach || (rawAllowed() && millis() - lastAiEventMs > 30000)) {
    lastAiEventMs = millis();
    postEvent("ai", text);
  }
  Serial.printf("[ai] %s\n", text);

  // ยังไม่นับหยิบตรงนี้: task AI จะโหวตทุกเฟรมแล้วสรุปเป็น 1 ชุดตอนจบ 20 วินาที
  labelOut = String((const char *)(r["label"] | ""));
  return true;
#else
  (void)approach;
  (void)labelOut;
  return false;
#endif
}

// ---------------------------------------------------- สรุปชุดจับภาพ (1 ชุด = 1 ครั้งหยิบ)

struct PickVote {
  char label[64];  // ชื่อเสื้อผ้าเป็นภาษาไทยได้ 20 ตัวอักษร = 60 ไบต์
  uint8_t frames;
};

static PickVote pickVotes[PICK_MAX_LABELS];
static uint8_t pickVoteUsed = 0;
static uint16_t sessionFrames = 0;

static void pickVotesReset() {
  memset(pickVotes, 0, sizeof(pickVotes));
  pickVoteUsed = 0;
  sessionFrames = 0;
}

static void pickVoteAdd(const String &label) {
  if (!label.length()) return;
  for (uint8_t i = 0; i < pickVoteUsed; i++) {
    if (strcmp(label.c_str(), pickVotes[i].label) == 0) {
      if (pickVotes[i].frames < 255) pickVotes[i].frames++;
      return;
    }
  }
  if (pickVoteUsed >= PICK_MAX_LABELS) return;
  const size_t n = sizeof(pickVotes[0].label) - 1;
  strncpy(pickVotes[pickVoteUsed].label, label.c_str(), n);
  pickVotes[pickVoteUsed].label[n] = '\0';
  pickVotes[pickVoteUsed].frames = 1;
  pickVoteUsed++;
}

// สรุปทั้งชุดเป็นป้ายเดียว (ป้ายที่ AI เห็นบ่อยที่สุด) แล้วนับหยิบ 1 ครั้ง
static void aiSessionFinish() {
  uint8_t best = 0;
  for (uint8_t i = 1; i < pickVoteUsed; i++) {
    if (pickVotes[i].frames > pickVotes[best].frames) best = i;
  }
  if (!pickVoteUsed) {
    char none[200];
    snprintf(none, sizeof(none), "จับภาพ %u วินาทีแล้วไม่พบเสื้อผ้า — ไม่นับเป็นชุดใหม่",
             (unsigned)(AI_SESSION_MS / 1000));
    postEvent("ai", none);
    return;
  }

  char text[320];
  snprintf(text, sizeof(text), "สรุป %u วินาที: %s (%u/%u เฟรม) — นับเป็น 1 ชุด",
           (unsigned)(AI_SESSION_MS / 1000), pickVotes[best].label,
           (unsigned)pickVotes[best].frames, (unsigned)sessionFrames);
  postEvent("ai", text);
  Serial.printf("[ai] %s\n", text);
  countPick(String(pickVotes[best].label));
}

// ----------------------------------------------------------- deadband แถว
/*
 * อากาศในตู้เปลี่ยนช้า: ส่งแถวทุก 5 s ทั้งที่ค่าเท่าเดิมคือข้อมูลซ้ำ
 * จึงส่งเมื่อค่าเปลี่ยนเกินเกณฑ์ และมี heartbeat กันข้อมูลขาดตอนค่ากิ่ง
 */
struct RowGate {
  bool valid = false;
  uint32_t lastMs = 0;
  float temp = 0, hum = 0, gas = 0, lux = 0, dist = 0;
  uint8_t person = 0, fan = 0, estop = 0, servo = 0;
};

static RowGate nodeGate;
static RowGate gwGate;

static void nodeGateRemember(const SensorPacket &p) {
  nodeGate.valid = true;
  nodeGate.lastMs = millis();
  nodeGate.temp = p.temp;
  nodeGate.hum = p.hum;
  nodeGate.gas = p.gas;
  nodeGate.lux = p.lux;
}

static bool nodeRowWanted(const SensorPacket &p, uint32_t now) {
  if (!nodeGate.valid) return true;
  if (fabsf(p.temp - nodeGate.temp) >= DEADBAND_TEMP) return true;
  if (fabsf(p.hum - nodeGate.hum) >= DEADBAND_HUM) return true;
  if (fabsf(p.gas - nodeGate.gas) >= DEADBAND_GAS) return true;
  if (fabsf(p.lux - nodeGate.lux) >= DEADBAND_LUX) return true;
  return (now - nodeGate.lastMs) >= NODE_ROW_MS;
}

static bool gwRowWanted(bool haveEcho, float cm, uint32_t now) {
  if (!gwGate.valid) return true;
  if (gwGate.person != (personPresent ? 1 : 0)) return true;
  if (gwGate.fan != (fanOn ? 1 : 0)) return true;
  if (gwGate.estop != (estopOn ? 1 : 0)) return true;
  if (gwGate.servo != (uint8_t)servoAngle) return true;
  if (haveEcho && fabsf(cm - gwGate.dist) >= DEADBAND_DIST_CM) return true;
  return (now - gwGate.lastMs) >= GATEWAY_ROW_MS;
}

static void gwGateRemember(bool haveEcho, float cm) {
  gwGate.valid = true;
  gwGate.lastMs = millis();
  if (haveEcho) gwGate.dist = cm;
  gwGate.person = personPresent ? 1 : 0;
  gwGate.fan = fanOn ? 1 : 0;
  gwGate.estop = estopOn ? 1 : 0;
  gwGate.servo = (uint8_t)servoAngle;
}

// --------------------------------------------------------------- tasks

static void taskEspNowRx(void *) {
  SensorPacket p;
  for (;;) {
#if FAN_ON_NODE
    // สถานะพัดลมมาจาก node: อัปเดตก่อนแล้วค่อยรอแพ็กเก็ตเซนเซอร์
    FanStatePacket f;
    while (xQueueReceive(fanQueue, &f, 0) == pdTRUE) fanMirrorUpdate(f);
#endif
    if (xQueueReceive(rxQueue, &p, pdMS_TO_TICKS(500)) != pdTRUE) continue;
    uint32_t now = millis();

    portENTER_CRITICAL(&nodeMux);
    nodeState.valid = true;
    nodeState.lastSeen = now;
    nodeState.seq = p.seq;
    nodeState.temp = p.temp;
    nodeState.hum = p.hum;
    nodeState.gas = p.gas;
    nodeState.lux = p.lux;
    nodeState.hopMs = p.rtt_ms;
    nodeState.retries = p.retries;
    portEXIT_CRITICAL(&nodeMux);

    AckPacket ack = {};
    ack.magic = WEARWISE_MAGIC;
    ack.type = MSG_ACK;
    strncpy(ack.node_id, p.node_id, sizeof(ack.node_id) - 1);
    ack.ack_seq = p.seq;
    ack.fan = fanOn ? 1 : 0;
    ack.estop = estopOn ? 1 : 0;
    const uint8_t bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    esp_now_send(bcast, (uint8_t *)&ack, sizeof(ack));

    // deadband: ส่งแถวเมื่อค่าเปลี่ยนพอ หรือครบ NODE_ROW_MS (ค่าที่ไม่ขยับไม่ต้องส่งซ้ำ)
    if (nodeRowWanted(p, now)) {
      nodeGateRemember(p);
      // key ย่อ (cloud/app.py แปลงกลับเป็นชื่อเต็ม) ลดขนาดแถวลงราว 40%
      StaticJsonDocument<256> d;
      double ts = epochNow();
      if (ts > 0) d["ts"] = ts;
      d["n"] = p.node_id;
      d["q"] = p.seq;
      d["t"] = roundf(p.temp * 10) / 10.0f;
      d["h"] = roundf(p.hum * 10) / 10.0f;
      d["g"] = roundf(p.gas);
      d["l"] = roundf(p.lux);
      d["m"] = roundf(p.rtt_ms * 10) / 10.0f;
      pushRow(true, d);
    }

    Serial.printf("[rx] %s#%lu hum=%.1f gas=%.0f rtt=%.1f ms retry=%u\n",
                  p.node_id, (unsigned long)p.seq, p.hum, p.gas, p.rtt_ms, p.retries);
  }
}

// เป็นเจ้าของ HC-SR04 แต่ผู้เดียว: อ่านระยะ ตัดสินพัดลม และเขียนแถวของ gateway
static void taskControl(void *) {
  uint32_t lastRow = 0;

  for (;;) {
    uint32_t now = millis();
    float cm = 0;
    bool haveEcho = readDistanceCm(cm);
    personPresent = haveEcho && cm < PERSON_CM;
    if (haveEcho) lastDistCm = cm;

#if !FAN_ON_NODE
    fanDecision(now);
#endif

    if (servoAngle != servoWritten) {
      servo.write(servoAngle);
      servoWritten = servoAngle;
    }

    // ส่งเมื่อมีอะไรเปลี่ยน (คน/พัดลม/e-stop/servo/ระยะ) หรือครบ GATEWAY_ROW_MS
    if (now - lastRow >= GATEWAY_ROW_MS || gwRowWanted(haveEcho, cm, now)) {
      gatewaySeq++;
      lastRow = now;
      gwGateRemember(haveEcho, cm);
      StaticJsonDocument<384> d;
      double ts = epochNow();
      if (ts > 0) d["ts"] = ts;
      d["n"] = GATEWAY_ID;
      d["q"] = gatewaySeq;
      if (haveEcho) d["d"] = roundf(cm * 10) / 10.0f;
      d["p"] = personPresent ? 1 : 0;
      d["f"] = fanOn ? 1 : 0;
      d["v"] = servoAngle;
      d["e"] = estopOn ? 1 : 0;

      // แถวนี้เก็บเฉพาะค่าที่ gateway วัดเอง (ระยะ/คน/พัดลม/servo/e-stop)
      // ค่า temp/hum/gas/lux ขึ้น cloud จากแถวของ node แล้ว ไม่ต้องส่งซ้ำ
      // dashboard รวมสองแหล่งด้วย node_id/ts เอง
      // note เก็บเฉพาะแถว gateway (เหตุผลพัดลม) เพราะ dashboard ใช้แสดง
      d["note"] = fanReason;
      pushRow(false, d);
    }

    vTaskDelay(pdMS_TO_TICKS(CONTROL_INTERVAL_MS));
  }
}

/*
 * กล้องทำงานเป็น "ชุด":
 *   1) มีคนในระยะ + ยังไม่ถึงคิวจับภาพ -> เริ่มชุด ยิง AI ทุก AI_INTERVAL_MS
 *   2) ครบ AI_SESSION_MS (20 s) -> โหวตทุกเฟรมแล้วสรุปเป็น 1 ชุด + นับหยิบ 1 ครั้ง
 *   3) ต้องพ้นระยะต่อเนื่อง ~1 s (กัน sensor สะดุด) แล้วผ่าน PICK_COOLDOWN_MS (60 s)
 *      จึงเริ่มชุดใหม่ได้ — คนยืนแช่หน้าตู้จะไม่ถูกนับซ้ำ
 */
static void taskAi(void *) {
  uint32_t lastAi = 0;
  uint32_t sessionStart = 0;
  uint32_t lastSessionEnd = 0;
  uint32_t absentSince = 0;
  bool sessionOn = false;
  bool armed = true;  // false = ยังไม่พ้นระยะหลังจบชุด
  bool prevPerson = false;

  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(200));
    const uint32_t now = millis();
    const bool person = personPresent;
    const bool approach = person && !prevPerson;

    if (person) {
      absentSince = 0;
    } else if (!absentSince) {
      absentSince = now ? now : 1;
    }
    if (!person && absentSince && (now - absentSince) >= 1000) armed = true;
    prevPerson = person;

    if (estopOn) {
      if (sessionOn) {
        sessionOn = false;
        postEvent("ai", "หยุดฉุกเฉิน: ยกเลิกชุดจับภาพ ไม่นับหยิบ");
      }
      continue;
    }

    if (!sessionOn) {
      if (!person || !armed) continue;
      if (lastSessionEnd && (now - lastSessionEnd) < PICK_COOLDOWN_MS) continue;

      sessionOn = true;
      sessionStart = now;
      lastAi = 0;                 // ยิงเฟรมแรกทันที
      pickVotesReset();
      postEvent("ai", "เริ่มจับภาพ 20 วินาที (จบแล้วสรุปเป็น 1 ชุด)");
    }

    if ((now - sessionStart) >= AI_SESSION_MS) {
      aiSessionFinish();
      sessionOn = false;
      lastSessionEnd = now;
      armed = false;                  // ต้องออกนอกระยะก่อน
      continue;
    }

    if (lastAi && (now - lastAi) < AI_INTERVAL_MS) continue;
    lastAi = now;

    // ส่ง approach=true เฉพาะเฟรมแรกของชุด เพื่อให้ AI/cloud เห็นว่าเป็นจุดเริ่ม
    const bool firstFrame = (sessionFrames == 0);
    sessionFrames++;  // นับทุกเฟรมที่ยิง (ตัวหารของ "x/y เฟรม" ในข้อความสรุป)
    String label;
    if (aimCamera(approach && firstFrame, label)) pickVoteAdd(label);
  }
}

/*
 * ส่งงานใน spool ขึ้น cloud
 *   - สำเร็จ: ไล่ส่งต่อทันทีจนกว่าจะไม่มีงานหรือล้มเหลว
 *   - ล้มเหลว: ถอยหลังแบบ exponential 1, 2, 4, 8, 16, 30, 30 ... วินาที
 *     ระหว่างรอไม่สร้าง connection ใหม่ งานยังอยู่ใน flash จึงไม่มีข้อมูลหาย
 *   - เน็ตหลุด/กลับมา: รีเซ็ตการถอยหลัง ให้ลองทันทีที่ Wi-Fi ต่อได้
 */
static void taskNet(void *) {
  uint32_t lastWifiTry = 0;
  uint32_t backoffMs = 0;   // 0 = ปกติ, >0 = กำลังถอยหลังหลังส่งไม่สำเร็จ
  uint32_t waitUntil = 0;   // millis ที่จะลองใหม่ (0 = ไม่จำกัดเวลา)

  for (;;) {
    // ตื่นพอดีตอนหมดเวลาถอยหลัง ไม่ต้องตื่นถี่เปล่า ๆ ระหว่างรอ
    uint32_t waitMs = UPLOAD_WAKE_MS;
    if (waitUntil) {
      const int32_t left = (int32_t)(waitUntil - millis());
      if (left > 0 && (uint32_t)left < waitMs) waitMs = (uint32_t)left;
    }
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(waitMs));
    rowBatchAgeTick();  // ครบ ROW_BATCH_MAX_MS แล้วยิงเลย ไม่รอให้เต็มชุด

    if (WiFi.status() != WL_CONNECTED) {
      backoffMs = 0;  // เน็ตหลุด ไม่ใช่ cloud ช้า: เริ่มนับใหม่เมื่อต่อได้
      waitUntil = 0;
      if (millis() - lastWifiTry > 10000) {
        lastWifiTry = millis();
        ensureWifi();
      }
      continue;
    }

    if (waitUntil && (int32_t)(millis() - waitUntil) < 0) continue;  // ยังไม่ถึงคิวลองใหม่

    String name, path, body;
    bool empty = !spoolPeek(name, path, body);
    bool failed = false;
    while (!empty) {
      int code = 0;
      if (!postJson(String(CLOUD_URL) + path, body, &code)) {  // ยังไม่ขึ้น เก็บไว้ก่อน
        if (code >= 400 && code < 500) {
          // cloud ปฏิเสธคำขอ (JSON เสีย/token ผิด): ลองใหม่กี่ครั้งก็ไม่ผ่าน
          // ทิ้งงานนี้แล้วไปงานถัดไป ไม่งั้นคิวทั้งก้อนค้างอยู่ที่ไฟล์แรกตลอดไป
          Serial.printf("[net] cloud ปฏิเสธ HTTP %d — ทิ้งงานเสีย %s\n", code, name.c_str());
          spoolDelete(name);
          empty = !spoolPeek(name, path, body);
          continue;
        }
        failed = true;
        break;
      }
      lastCloudOkMs = millis();  // cloud ตอบจริง = กลับไปเก็บแถวดิบได้
      spoolDelete(name);
      empty = !spoolPeek(name, path, body);
    }
    if (empty) lastCloudOkMs = millis();  // ไม่มีงานค้าง = ถือว่าปกติ

    if (failed) {
      uint32_t next = backoffMs ? backoffMs * 2 : UPLOAD_BACKOFF_MIN_MS;
      if (next > UPLOAD_BACKOFF_MAX_MS) next = UPLOAD_BACKOFF_MAX_MS;
      backoffMs = next;
      waitUntil = millis() + backoffMs;
      Serial.printf("[net] ส่งขึ้น cloud ไม่สำเร็จ (%lu งานค้าง) ถอยหลัง %lu ms\n",
                    (unsigned long)spoolCountLocked(), (unsigned long)backoffMs);
    } else if (backoffMs) {
      backoffMs = 0;
      waitUntil = 0;
      Serial.println("[net] cloud กลับมาแล้ว ส่งต่อทันที");
    }
  }
}

/*
 * รวบแถวดิบเป็นค่าเฉลี่ยรายนาที — แยกออกจาก loop() โดยเฉพาะ
 *
 * เดิม spoolCompactTick() ทำงานใน loop() ซึ่งเป็น task เดียวกับ web.handleClient()
 * ตอนคิวใหญ่ (เป็นพันไฟล์) การนับ/ลบไฟล์กินเวลาหลายร้อย ms ต่อนาที
 * ทำให้ POST /estop และ GET /status ตอบช้า — ย้ายมาที่นี่ priority ต่ำสุด
 */
static void taskSpoolCompact(void *) {
  uint32_t lastMinute = 0;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(COMPACT_TICK_MS));
    const uint32_t nowMin = millis() / SPOOL_MINUTE_MS;
    if (nowMin == lastMinute) continue;  // ทำงานจริงเฉพาะตอนขึ้นนาทีใหม่
    lastMinute = nowMin;
    spoolCompactTick();
    vTaskDelay(pdMS_TO_TICKS(50));  // เปิดช่องให้ task อื่นแทรกได้ระหว่างเก็บกวาด
  }
}

// ------------------------------------------------------------- HTTP local

static void handleEstop() {
  StaticJsonDocument<64> d;
  if (deserializeJson(d, web.arg("plain")) != DeserializationError::Ok) {
    web.send(400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
    return;
  }
  estopOn = d["on"] | true;
  if (estopOn) {
#if FAN_ON_NODE
    // สั่งพัดลมตรง ๆ ไม่ได้แล้ว: node เห็น estop ใน ack แล้วปิดเองภายในรอบส่งถัดไป
    // (~SAMPLE_INTERVAL_MS) ที่นี่แค่สะท้อนสถานะให้หน้าจอเห็นทันที
    fanOn = false;
    strncpy(fanReason, "หยุดฉุกเฉิน (รอ node ปิดพัดลม)", sizeof(fanReason) - 1);
    fanReason[sizeof(fanReason) - 1] = '\0';
#else
    setFan(false, "หยุดฉุกเฉิน");
#endif
    servoAngle = SERVO_SAFE;
  }
  postEvent("estop", estopOn ? "กดหยุดฉุกเฉิน: ปิดพัดลมและกล้องกลับมุมปลอดภัย"
                             : "ปลดล็อกหยุดฉุกเฉิน ระบบกลับมาทำงาน");

  StaticJsonDocument<128> out;
  out["ok"] = true;
  out["estop"] = estopOn;
  out["fan"] = fanOn;
  out["servo"] = servoAngle;
  String s;
  serializeJson(out, s);
  web.send(200, "application/json", s);
}

static void handleStatus() {
  StaticJsonDocument<384> d;
  d["ok"] = true;
  d["node_valid"] = nodeState.valid;
  d["estop"] = estopOn;
  d["fan"] = fanOn;
  d["fan_reason"] = fanReason;  // เวอร์ชัน 2 = เหตุผลที่ node รายงานมา
  d["servo"] = servoAngle;
  d["queued_jobs"] = spoolJobs;  // ค่าจาก cache: ไม่สแกน dir และไม่แย่ง spoolMux
  d["net_ms"] = lastNetMs;       // สำหรับตารางวัดผล: cloud round trip
  d["ai_rt_ms"] = lastAiRtMs;    // สำหรับตารางวัดผล: AI round trip
  d["ai_ms"] = lastAiMs;         // สำหรับตารางวัดผล: เวลาประมวลผลฝั่ง AI
  d["wifi_rssi"] = WiFi.RSSI();
  d["wifi_channel"] = WiFi.channel();
  d["up_ms"] = millis();         // ใช้ดูว่าบอร์ดรีบูตหรือไม่
  d["net_code"] = lastNetCode;   // HTTP code ของ POST ล่าสุด
  d["dist_cm"] = roundf(lastDistCm * 10) / 10.0f;  // ระยะจาก HC-SR04 ล่าสุด
  d["person"] = personPresent;                     // ตอนนี้มีคนในระยะหรือไม่
  String s;
  serializeJson(d, s);
  web.send(200, "application/json", s);
}

// ทดสอบกล้องหนึ่งเฟรม: บอกความยาว JPEG/base64 โดยไม่ส่งขึ้น AI
// (ใช้ตรวจว่า frame2jpg() จัดหน่วยความจำได้หรือไม่ — "JPG buffer malloc failed")
static void handleCam() {
  StaticJsonDocument<256> d;
#if WEARWISE_CAMERA
  const uint32_t t0 = millis();
  String b64 = captureBase64Jpeg();
  d["ok"] = b64.length() > 0;
  d["b64_len"] = (int)b64.length();
  d["frame_size"] = (int)camFrameSize;  // 3 = QVGA, 1 = QQVGA
  d["camera_ready"] = cameraReady;
  d["ms"] = millis() - t0;
#else
  d["ok"] = false;
  d["error"] = "WEARWISE_CAMERA=0";
#endif
  String s;
  serializeJson(d, s);
  web.send(200, "application/json", s);
}

// ดูว่าหัวคิว spool เป็นงานอะไร/อ่านได้ไหม (ใช้วินิจฉัยคิวที่ไม่ขยับ)
static void handleSpool() {
  String name, path, body;
  const bool readable = spoolPeek(name, path, body);
  StaticJsonDocument<384> d;
  d["queued"] = spoolJobs;
  d["readable"] = readable;
  d["name"] = name;
  d["path"] = path;
  d["body_len"] = (int)body.length();
  d["net_code"] = lastNetCode;
  String s;
  serializeJson(d, s);
  web.send(200, "application/json", s);
}

// ล้างคิว spool ทั้งหมด: ใช้เมื่อไฟล์เก่าเสียจนคิวเดินต่อไม่ได้
static void handleSpoolClear() {
  int removed = 0;
  if (xSemaphoreTake(spoolMux, pdMS_TO_TICKS(1000)) == pdTRUE) {
    File dir = LittleFS.open("/spool");
    if (dir) {
      File f = dir.openNextFile();
      while (f) {
        String n = f.name();
        f.close();
        if (!n.startsWith("/")) n = "/spool/" + n;
        if (LittleFS.remove(n)) removed++;
        f = dir.openNextFile();
      }
      dir.close();
    }
    spoolJobs = 0;
    spoolCounter = 0;
    xSemaphoreGive(spoolMux);
  }
  StaticJsonDocument<128> d;
  d["ok"] = true;
  d["removed"] = removed;
  String s;
  serializeJson(d, s);
  web.send(200, "application/json", s);
}

// ---------------------------------------------------------------- setup

// แยกตัวจัดการออกจาก callback เพื่อให้ signature ที่ขึ้นกับเวอร์ชัน core
// อยู่ที่เดียว (ดู typedef wearwise_recv_info_t ด้านบน)
static void handleEspNowFrame(const uint8_t *data, int len) {
  if (len < 3) return;
  uint16_t magic;
  memcpy(&magic, data, 2);
  if (magic != WEARWISE_MAGIC) return;

  BaseType_t woken = pdFALSE;
  const uint8_t type = data[2];

  if (type == MSG_SENSOR) {
    if (len != (int)sizeof(SensorPacket)) return;
    SensorPacket p;
    memcpy(&p, data, sizeof(p));
    xQueueSendFromISR(rxQueue, &p, &woken);
#if FAN_ON_NODE
  } else if (type == MSG_FANSTATE) {
    if (len != (int)sizeof(FanStatePacket) || !fanQueue) return;
    FanStatePacket f;
    memcpy(&f, data, sizeof(f));
    xQueueSendFromISR(fanQueue, &f, &woken);
#endif
  } else {
    return;
  }
  if (woken) portYIELD_FROM_ISR();
}

static void onEspNowRecv(const wearwise_recv_info_t *arg, const uint8_t *data, int len) {
  (void)arg;  // ที่อยู่ผู้ส่งไม่จำเป็น: ใช้ node_id ในแพ็กเก็ตแทน
  handleEspNowFrame(data, len);
}

static bool espnowInit() {
  // ไม่ตั้ง channel ที่นี่: gateway ใช้ channel ของ Wi-Fi ที่ต่ออยู่ (ดู log ตอนบูต)
  WiFi.mode(WIFI_STA);
  if (esp_now_init() != ESP_OK) return false;
  esp_now_register_recv_cb(onEspNowRecv);

  esp_now_peer_info_t peer = {};
  const uint8_t bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  memcpy(peer.peer_addr, bcast, 6);
  peer.channel = WiFi.channel();
  peer.encrypt = false;
  esp_now_add_peer(&peer);
  return true;
}

// LED สถานะ (non-blocking): ดูข้อความใน board/README.md
//   กะพริบเร็ว 100/300 ms      = ยังไม่ต่อ Wi-Fi
//   กะพริบ 3 ครั้งแล้วหยุด     = Wi-Fi ต่อได้ แต่ ESP-NOW ไม่พร้อม
//   กระพริบสั้นทุก 2 วินาที     = ปกติ (Wi-Fi + ESP-NOW พร้อม)
static void statusLedTick() {
  const uint32_t now = millis();
  bool on;
  if (WiFi.status() != WL_CONNECTED) {
    on = (now % 400) < 100;
  } else if (!espnowReady) {
    const uint32_t t = now % 2000;
    on = t < 100 || (t >= 250 && t < 350) || (t >= 500 && t < 600);
  } else {
    on = (now % 2000) < 50;
  }
  digitalWrite(STATUS_LED_PIN, on ? HIGH : LOW);
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.printf("\n[%s] WearWise gateway (HC-SR04, OV7670, servo) fan=%s\n", GATEWAY_ID,
                FAN_ON_NODE ? "node GPIO25 (relay KY-019)" : "gateway GPIO47 (relay)");

  pinMode(STATUS_LED_PIN, OUTPUT);
  digitalWrite(STATUS_LED_PIN, LOW);

  spoolMux = xSemaphoreCreateMutex();
  rowBatchMux = xSemaphoreCreateMutex();
  lastCloudOkMs = millis();
  rxQueue = xQueueCreate(16, sizeof(SensorPacket));
  if (!LittleFS.begin(true)) Serial.println("[spool] LittleFS mount failed");
  if (!LittleFS.exists("/spool")) LittleFS.mkdir("/spool");
  spoolCounterRecover();  // กันเขียนทับงานที่ค้างจากรอบก่อน

#if FAN_ON_NODE
  fanQueue = xQueueCreate(8, sizeof(FanStatePacket));
#else
  pinMode(FAN_RELAY_PIN, OUTPUT);
  digitalWrite(FAN_RELAY_PIN, !RELAY_ACTIVE_LEVEL);
#endif

  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);
  digitalWrite(TRIG_PIN, LOW);
  attachInterrupt(digitalPinToInterrupt(ECHO_PIN), echoISR, CHANGE);

  servo.setPeriodHertz(50);
  servo.attach(SERVO_PIN, SERVO_MIN_US, SERVO_MAX_US);
  servo.write(SERVO_SAFE);
  servoWritten = SERVO_SAFE;

  ensureWifi();
  espnowReady = espnowInit();
  if (!espnowReady) Serial.println("[espnow] init failed");
  else Serial.println("[espnow] ready");
  // espnowInit() เรียก WiFi.mode() ซ้ำ ซึ่งอาจคืนค่า modem-sleep เป็นค่าปกติ
  WiFi.setSleep(false);

#if WEARWISE_CAMERA
  cameraReady = cameraBegin();
#endif

  web.on("/estop", HTTP_POST, handleEstop);
  web.on("/status", HTTP_GET, handleStatus);
  web.on("/spool", HTTP_GET, handleSpool);
  web.on("/spool/clear", HTTP_POST, handleSpoolClear);
  web.on("/cam", HTTP_GET, handleCam);
  web.begin();

  xTaskCreatePinnedToCore(taskEspNowRx, "espnow_rx", 4096, nullptr, 4, nullptr, 0);
  xTaskCreatePinnedToCore(taskControl, "control", 4096, nullptr, 3, nullptr, 1);
  xTaskCreatePinnedToCore(taskAi, "ai", 12288, nullptr, 2, nullptr, 1);
  xTaskCreatePinnedToCore(taskNet, "net", 8192, nullptr, 1, &netTaskHandle, 0);
  // compact อยู่คอร์เดียวกับ loop (คอร์ 1) แต่แยก task จึงไม่บล็อก web server
  xTaskCreatePinnedToCore(taskSpoolCompact, "compact", 4096, nullptr, 1, nullptr, 1);

  postEvent("boot", "gateway เริ่มทำงาน");
  Serial.println("[boot] tasks started");
}

void loop() {
  // เหลือแค่เสิร์ฟ HTTP โลคอลกับ LED — งานหนัก (ส่งข้อมูล/รวมค่าเฉลี่ย) อยู่คนละ task
  // ทำให้ POST /estop ตอบได้ทันทีแม้ spool กำลังเก็บกวาดหรือ upload ค้าง
  web.handleClient();
  statusLedTick();
  delay(2);
}
