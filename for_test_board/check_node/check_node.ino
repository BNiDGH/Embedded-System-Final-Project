/*
 * for_test_board/check_node/check_node.ino
 * สเก็ตช์ "ตรวจการต่อสาย" ของ sensor node NA709 (ESP32) — ไม่ใช่เฟิร์มแวร์ทำงานจริง
 *
 *   cd for_test_board                              (คำสั่ง .ini หาไฟล์จากโฟลเดอร์ปัจจุบัน)
 *   pio run -c pio-check-node.ini -t upload
 *   pio device monitor -b 115200                   (ไม่มี option -c)
 *
 * ตรวจ: DHT22, BH1750 (สแกน I2C ด้วย), MQ-135 (ทั้งค่า ADC และแรงดันที่ AO),
 *       ชุดขับพัดลม (รีเลย์, S = GPIO 25), LED สถานะ, ESP-NOW + ack จาก gateway
 *       และขาซ้ำใน config.h
 *
 * ชุดทดลองนี้ชุดพัดลมย้ายจาก gateway มาอยู่บอร์ด node (GPIO 25) และ gateway
 * ไม่มี servo แล้ว — ดู ../board/README.md
 *
 * หมายเหตุ: สเก็ตช์นี้อ่าน MQ-135 ทันทีโดยไม่รอ warmup 180 วินาที
 *           ค่า ppm ที่ได้จึงใช้ดูว่ามีสัญญาณเท่านั้น ยังไม่ใช่ค่าที่คาลิเบรตแล้ว
 *           gateway ต้องรันเฟิร์มแวร์จริงอยู่ ESP-NOW จึงจะได้ ack
 */

#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <Wire.h>
#include <DHT.h>
#include <BH1750.h>

#include "../../board/sensor_node/config.h"
#include "../../board/common/wearwise_protocol.h"

// ชุดขับพัดลม (รีเลย์ KY-019) อยู่บอร์ด node — ตรงกับเฟิร์มแวร์เวอร์ชัน 2
// (FAN_ON_NODE 1 ใน sensor_node/config.h ใช้ FAN_PIN 25 เดียวกัน)
// S ของรีเลย์ = GPIO 25, + รับ OUT+ 5V จากบอร์ดพาวเวอร์แบงก์ 18650
#define FAN_PIN 25
#define FAN_ACTIVE_LEVEL HIGH

enum Result { RES_OK, RES_FAIL, RES_EYE };
static uint8_t nOk = 0, nFail = 0, nEye = 0;

// ESP-NOW callback เปลี่ยนรูปแบบระหว่าง Arduino core 2.x กับ 3.x
// ต้องประกาศ typedef นี้ก่อนฟังก์ชันตัวแรก ไม่ให้ Arduino สร้าง prototype ผิดฝั่ง
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
typedef esp_now_recv_info_t wearwise_recv_info_t;
#else
typedef uint8_t wearwise_recv_info_t;  // 2.x: พารามิเตอร์แรกคือ MAC address
#endif

static void report(const char *item, Result r, const String &detail) {
  const char *tag = (r == RES_OK) ? "PASS" : (r == RES_FAIL ? "FAIL" : "EYE ");
  if (r == RES_OK) nOk++;
  else if (r == RES_FAIL) nFail++;
  else nEye++;
  Serial.printf("[%s] %-18s %s\n", tag, item, detail.c_str());
}

static DHT dht(DHT_PIN, DHT_TYPE);
static BH1750 lightMeter(0x23);

// ------------------------------------------------------------------ ขาซ้ำ

static void testPins() {
  struct PinUse {
    const char *name;
    int pin;
  };
  static const PinUse uses[] = {
      {"DHT22 DATA", DHT_PIN},  {"MQ-135 AO", MQ135_PIN},
      {"BH1750 SDA", I2C_SDA},  {"BH1750 SCL", I2C_SCL},
      {"พัดลม (MOS)", FAN_PIN},
      {"LED สถานะ", STATUS_LED},
  };
  const uint8_t n = sizeof(uses) / sizeof(uses[0]);

  for (uint8_t i = 0; i < n; i++) {
    for (uint8_t j = i + 1; j < n; j++) {
      if (uses[i].pin == uses[j].pin) {
        report("ขาซ้ำใน config.h", RES_FAIL,
               String(uses[i].name) + " กับ " + uses[j].name + " ใช้ GPIO " + String(uses[i].pin));
        return;
      }
    }
  }
  report("ขาซ้ำใน config.h", RES_OK, String(n) + " ขา ไม่ทับกัน");
}

// ------------------------------------------------------------------- DHT22

static void testDht() {
  dht.begin();
  float t = NAN, h = NAN;
  for (uint8_t i = 0; i < 3 && isnan(t); i++) {
    delay(2500);  // DHT22 ต้องเว้นอย่างน้อย 2 วินาทีระหว่างการอ่าน
    t = dht.readTemperature();
    h = dht.readHumidity();
  }

  if (isnan(t) || isnan(h) || t < -40 || t > 80 || h < 0 || h > 100) {
    report("DHT22", RES_FAIL,
           "อ่านไม่ได้ — ตรวจ VCC=3V3, DATA=GPIO4, R ดึงขึ้น 10k ไป 3V3, GND");
    return;
  }
  report("DHT22", RES_OK, String(t, 1) + " C , " + String(h, 1) + " %RH");
}

// ------------------------------------------------------------ I2C + BH1750

static String i2cScan() {
  String found;
  for (uint8_t a = 1; a < 127; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) {
      found += "0x";
      if (a < 0x10) found += "0";
      found += String(a, HEX);
      found += " ";
    }
  }
  found.trim();
  return found;
}

static void testBh1750() {
  Wire.begin(I2C_SDA, I2C_SCL);
  delay(50);
  const String found = i2cScan();

  if (found.length() == 0) {
    report("BH1750", RES_FAIL,
           "ไม่พบอุปกรณ์ I2C เลย — ตรวจ SCL=GPIO22, SDA=GPIO21, VCC=3V3, GND");
    return;
  }

  const bool at23 = found.indexOf("0x23") >= 0;
  const bool at5c = found.indexOf("0x5c") >= 0;

  if (!at23) {
    report("BH1750", RES_FAIL,
           "เจอ I2C [" + found + "] แต่ไม่ใช่ 0x23 — ADDR ต่อ 3V3 อยู่หรือเปล่า (0x5C = ต่อ 3V3)");
    return;
  }

  if (!lightMeter.begin(BH1750::CONTINUOUS_HIGH_RES_MODE)) {
    report("BH1750", RES_FAIL, "เจอ 0x23 แต่เริ่มโหมดวัดไม่ได้ (ไลบรารี/สาย SDA-SCL สลับกัน?)");
    return;
  }

  delay(200);
  const float lux = lightMeter.readLightLevel();
  if (isnan(lux) || lux < 0) {
    report("BH1750", RES_FAIL, "อ่านค่าแสงไม่ได้");
    return;
  }

  String d = String(lux, 1) + " lx (I2C: " + found + ")";
  if (at5c) d += " มี 0x5C ด้วย แปลว่า ADDR ไม่ได้ต่อ GND";
  report("BH1750", RES_OK, d);
}

// ----------------------------------------------------------------- MQ-135

static void testMq135() {
  analogReadResolution(12);
  analogSetPinAttenuation(MQ135_PIN, ADC_11db);

  uint32_t sum = 0;
  for (uint8_t i = 0; i < 16; i++) {
    sum += analogRead(MQ135_PIN);
    delay(2);
  }
  const float raw = sum / 16.0f;
  const float voltsAdc = raw * (MQ135_ADC_VREF / MQ135_ADC_MAX);  // แรงดันที่ขา ESP32
  const float voltsAo = voltsAdc * MQ135_DIVIDER;                 // แรงดันที่ AO จริง

  String d = "ADC " + String(raw, 0) + " = " + String(voltsAdc, 2) + " V ที่ขา , AO " +
             String(voltsAo, 2) + " V";

  if (raw < 30) {
    report("MQ-135", RES_FAIL, d + " — ไม่มีสัญญาณ: ตรวจ AO -> R10k -> GPIO34 และ R10k -> GND");
    return;
  }
  if (raw > 4000) {
    report("MQ-135", RES_FAIL, d + " — ADC อิ่มตัว: divider 10k+10k ครบหรือยัง / วัด AO ด้วยมิเตอร์");
    return;
  }

  // สูตรเดียวกับ sensor_node.ino แต่ไม่รอ warmup (ใช้ดูว่ามีสัญญาณเท่านั้น)
  float v = voltsAo;
  if (v > MQ135_VCC - 0.05f) v = MQ135_VCC - 0.05f;
  const float rs = ((MQ135_VCC - v) / v) * MQ135_RL_KOHM;
  const float ppm = 116.6020682f * powf(rs / MQ135_R0_KOHM, -2.769034857f);

  report("MQ-135", RES_OK,
         d + " , Rs " + String(rs, 1) + " kOhm , ~" + String(ppm, 0) +
             " ppm (ยังไม่อุ่นครบ ค่าจริงต้องรอ 3 นาที)");
}

// ------------------------------------------------------------ พัดลม (MOS)

static bool fanIsOn = false;

static void setFan(bool on) {
  fanIsOn = on;
  digitalWrite(FAN_PIN, on ? FAN_ACTIVE_LEVEL : !FAN_ACTIVE_LEVEL);
  Serial.printf("[fan] MOS %s (GPIO %d = %s)\n", on ? "ON" : "OFF", FAN_PIN,
                on ? (FAN_ACTIVE_LEVEL ? "HIGH" : "LOW") : (FAN_ACTIVE_LEVEL ? "LOW" : "HIGH"));
}

// ---------------------------------------------------------------- LED

static void blinkLed(uint8_t times) {
  for (uint8_t i = 0; i < times; i++) {
    digitalWrite(STATUS_LED, HIGH);
    delay(120);
    digitalWrite(STATUS_LED, LOW);
    delay(120);
  }
}

// -------------------------------------------------------------- ESP-NOW

static volatile uint32_t ackSeq = 0;

static void onRecv(const wearwise_recv_info_t *info, const uint8_t *data, int len) {
  (void)info;
  if (len < (int)sizeof(AckPacket)) return;
  AckPacket a;
  memcpy(&a, data, sizeof(a));
  if (a.magic != WEARWISE_MAGIC || a.type != MSG_ACK) return;
  if (strncmp(a.node_id, NODE_ID, sizeof(a.node_id)) != 0) return;
  ackSeq = a.ack_seq;
}

static void testEspNow() {
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_channel(NODE_CHANNEL, WIFI_SECOND_CHAN_NONE);

  if (esp_now_init() != ESP_OK) {
    report("ESP-NOW", RES_FAIL, "esp_now_init ล้มเหลว");
    return;
  }
  esp_now_register_recv_cb(onRecv);

  esp_now_peer_info_t peer = {};
  const uint8_t bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  memcpy(peer.peer_addr, bcast, 6);
  peer.channel = NODE_CHANNEL;
  peer.encrypt = false;
  if (!esp_now_is_peer_exist(bcast)) {
    const esp_err_t e = esp_now_add_peer(&peer);
    if (e != ESP_OK) {
      report("ESP-NOW", RES_FAIL, "add peer ไม่ได้ 0x" + String((unsigned)e, HEX));
      return;
    }
  }

  bool got = false;
  uint32_t rtt = 0;
  for (uint8_t attempt = 0; attempt < 3 && !got; attempt++) {
    SensorPacket p = {};
    p.magic = WEARWISE_MAGIC;
    p.type = MSG_SENSOR;
    strncpy(p.node_id, NODE_ID, sizeof(p.node_id) - 1);
    p.seq = 9000 + attempt;
    p.uptime_ms = millis();

    ackSeq = 0;
    const uint32_t t0 = millis();
    if (esp_now_send(bcast, (uint8_t *)&p, sizeof(p)) != ESP_OK) {
      delay(50);
      continue;
    }
    while (millis() - t0 < 500) {
      if (ackSeq == p.seq) {
        got = true;
        rtt = millis() - t0;
        break;
      }
      delay(4);
    }
  }

  if (got) {
    report("ESP-NOW -> gw", RES_OK,
           "ได้ ack ใน " + String(rtt) + " ms ที่ ch=" + String(NODE_CHANNEL));
  } else {
    report("ESP-NOW -> gw", RES_EYE,
           "ไม่พบ gateway ที่ ch=" + String(NODE_CHANNEL) +
               " — เปิด gateway (เฟิร์มแวร์จริง) และตั้ง NODE_CHANNEL ให้ตรงช่อง AP");
  }
}

// ---------------------------------------------------------------- runner

static void printMenu();

static void runAll() {
  nOk = nFail = nEye = 0;
  Serial.println("\n=============== ตรวจการต่อสาย sensor node ===============");
  testPins();
  blinkLed(3);
  report("LED สถานะ", RES_EYE, "กะพริบ 3 ครั้งเมื่อเริ่มตรวจ — ไม่ติดให้สลับขั้ว LED / ตรวจ R 220");
  testDht();
  testBh1750();
  testMq135();
  testEspNow();
  Serial.printf("--------------------------------------------------------\n"
                "สรุป: PASS %u , FAIL %u , ต้องดูด้วยตา %u\n",
                nOk, nFail, nEye);
  if (nFail == 0) Serial.println("ผล: ขาที่ตรวจได้ตอบครบทุกตัว");
  else Serial.println("ผล: มีข้อที่ไม่ผ่าน ดูบรรทัด FAIL ด้านบน");
  printMenu();
}

static void printMenu() {
  Serial.println(
      "\nคำสั่ง: 1=กะพริบ LED  2=อ่าน DHT22  3=อ่าน BH1750  4=อ่าน MQ-135\n"
      "        5=ทดสอบ ESP-NOW  6=สลับพัดลม (MOS)   r=ตรวจทั้งหมดใหม่");
}

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.printf("\n[%s] check_node — สเก็ตช์ตรวจสาย (ไม่ใช่เฟิร์มแวร์ทำงานจริง)\n", NODE_ID);

  pinMode(STATUS_LED, OUTPUT);
  digitalWrite(STATUS_LED, LOW);
  pinMode(FAN_PIN, OUTPUT);
  digitalWrite(FAN_PIN, !FAN_ACTIVE_LEVEL);  // เริ่มที่ "ปิดพัดลม"

  runAll();
}

void loop() {
  while (Serial.available()) {
    const char c = (char)Serial.read();
    if (c == '\r' || c == '\n' || c == ' ') continue;
    switch (c) {
      case '1':
        blinkLed(3);
        report("LED สถานะ", RES_EYE, "กะพริบ 3 ครั้ง");
        break;
      case '2':
        testDht();
        break;
      case '3':
        testBh1750();
        break;
      case '4':
        testMq135();
        break;
      case '5':
        testEspNow();
        break;
      case '6':
        setFan(!fanIsOn);
        report("พัดลม (MOS)", RES_EYE, fanIsOn ? "สั่ง ON — พัดลมต้องหมุน" : "สั่ง OFF — พัดลมต้องหยุด");
        break;
      case 'r':
      case 'R':
        runAll();
        break;
      default:
        printMenu();
        break;
    }
  }
  delay(20);
}
