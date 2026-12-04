/*
 * for_test_board/check_gateway/check_gateway.ino
 * สเก็ตช์ "ตรวจการต่อสาย" ของ gateway CB302 (ESP32-S3) — ไม่ใช่เฟิร์มแวร์ทำงานจริง
 *
 * ใช้เมื่อประกอบกล่องเสร็จแล้ว อยากรู้ว่าต่อครบ/ถูกขาหรือยัง
 *   cd for_test_board                                    (คำสั่ง .ini หาไฟล์จากโฟลเดอร์ปัจจุบัน)
 *   pio run -c pio-check-gateway.ini -t upload
 *   pio device monitor -b 115200                         (ไม่มี option -c)
 * หรือเปิดด้วย Arduino IDE (ESP32S3 Dev Module + ไลบรารี ArduinoJson/esp32-camera)
 *
 * ตรวจอัตโนมัติ : กล้อง OV7670 (PID + ขอเฟรมได้จริง), HC-SR04, LittleFS/spool,
 *                 Wi-Fi, ESP-NOW และขาซ้ำใน config.h
 * ต้องดูด้วยตา  : LED สถานะ
 *
 * ชุดทดลองนี้ gateway เหลือแค่กล้อง + HC-SR04: ชุดขับพัดลม (MOS) ย้ายไปบอร์ด node
 * (GPIO 25) และ servo ยังไม่ติดตั้ง สเก็ตช์นี้จึงไม่ทดสอบพัดลม/servo — ดู ../board/README.md
 *
 * หมายเหตุ: ใช้ LittleFS.begin(false) = ไม่ฟอร์แมต ข้อมูล spool เดิมจึงไม่หาย
 */

#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <LittleFS.h>
#include "esp_camera.h"

#include "../../board/gateway/config.h"
#include "../../board/common/wearwise_protocol.h"

// LEDC ที่ใช้จ่าย XCLK เอง — ใช้ channel 2 ไม่ให้ชน timer ที่ esp32-camera ใช้
#define CAM_XCLK_LEDC_CHANNEL 2

enum Result { RES_OK, RES_FAIL, RES_EYE };
static uint8_t nOk = 0, nFail = 0, nEye = 0;

static void report(const char *item, Result r, const String &detail) {
  const char *tag = (r == RES_OK) ? "PASS" : (r == RES_FAIL ? "FAIL" : "EYE ");
  if (r == RES_OK) nOk++;
  else if (r == RES_FAIL) nFail++;
  else nEye++;
  Serial.printf("[%s] %-20s %s\n", tag, item, detail.c_str());
}

// ------------------------------------------------------------------ ขาซ้ำ

static void testPins() {
  struct PinUse {
    const char *name;
    int pin;
  };
  static const PinUse uses[] = {
      {"CAM XCLK", CAM_PIN_XCLK},     {"CAM SIOD", CAM_PIN_SIOD},
      {"CAM SIOC", CAM_PIN_SIOC},     {"CAM VSYNC", CAM_PIN_VSYNC},
      {"CAM HREF", CAM_PIN_HREF},     {"CAM PCLK", CAM_PIN_PCLK},
      {"CAM D0", CAM_PIN_D0},         {"CAM D1", CAM_PIN_D1},
      {"CAM D2", CAM_PIN_D2},         {"CAM D3", CAM_PIN_D3},
      {"CAM D4", CAM_PIN_D4},         {"CAM D5", CAM_PIN_D5},
      {"CAM D6", CAM_PIN_D6},         {"CAM D7", CAM_PIN_D7},
      {"HC-SR04 TRIG", TRIG_PIN},     {"HC-SR04 ECHO", ECHO_PIN},
      {"LED สถานะ", STATUS_LED_PIN},
  };
  const uint8_t n = sizeof(uses) / sizeof(uses[0]);

  for (uint8_t i = 0; i < n; i++) {
    for (uint8_t j = i + 1; j < n; j++) {
      if (uses[i].pin < 0 || uses[j].pin < 0) continue;
      if (uses[i].pin == uses[j].pin) {
        report("ขาซ้ำใน config.h", RES_FAIL,
               String(uses[i].name) + " กับ " + uses[j].name + " ใช้ GPIO " + String(uses[i].pin));
        return;
      }
    }
  }
  report("ขาซ้ำใน config.h", RES_OK, String(n) + " ขา ไม่ทับกัน");
}

// ---------------------------------------------------------------- HC-SR04

static void testSonar() {
  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);
  digitalWrite(TRIG_PIN, LOW);
  delay(60);

  uint8_t got = 0;
  float lo = 1e9f, hi = 0;

  for (uint8_t i = 0; i < 5; i++) {
    digitalWrite(TRIG_PIN, LOW);
    delayMicroseconds(2);
    digitalWrite(TRIG_PIN, HIGH);
    delayMicroseconds(10);
    digitalWrite(TRIG_PIN, LOW);

    // สเก็ตช์ตรวจใช้ pulseIn ให้อ่านง่าย ส่วนเฟิร์มแวร์จริงใช้ ISR
    const unsigned long us = pulseIn(ECHO_PIN, HIGH, 30000UL);
    delay(60);
    if (us == 0) continue;

    const float cm = us / 58.0f;
    if (cm < 2.0f || cm > 450.0f) continue;
    got++;
    if (cm < lo) lo = cm;
    if (cm > hi) hi = cm;
  }

  if (!got) {
    report("HC-SR04", RES_FAIL,
           "ไม่ได้พัลส์ ECHO เลย — ตรวจ VCC=5V, TRIG=GPIO14, ECHO ผ่าน R10k+R10k ไป GPIO21/GND");
  } else {
    report("HC-SR04", RES_OK, String(got) + "/5 ครั้ง, ระยะ " + String(lo, 1) + "-" + String(hi, 1) +
                                  " cm");
  }
}

// -------------------------------------------------------------- LittleFS

static void testFs() {
  if (!LittleFS.begin(false)) {  // false = ห้ามฟอร์แมต (spool เดิมต้องอยู่)
    report("LittleFS", RES_FAIL, "mount ไม่ได้ — เคยอัปโหลด filesystem แล้วหรือยัง");
    return;
  }

  bool io = false;
  File f = LittleFS.open("/selftest.txt", "w");
  if (f) {
    f.print("ok");
    f.close();
    f = LittleFS.open("/selftest.txt", "r");
    io = f && f.readString() == "ok";
    if (f) f.close();
    LittleFS.remove("/selftest.txt");
  }

  uint16_t jobs = 0;
  File dir = LittleFS.open("/spool");
  if (dir) {
    for (File e = dir.openNextFile(); e; e = dir.openNextFile()) {
      if (!e.isDirectory()) jobs++;
    }
    dir.close();
  }

  report("LittleFS + spool", io ? RES_OK : RES_FAIL,
         String(LittleFS.usedBytes() / 1024) + "/" + String(LittleFS.totalBytes() / 1024) +
             " KB ที่ใช้, งานค้าง " + String(jobs));
}

// ------------------------------------------------------------------ กล้อง

static void testCamera() {
  // ใช้ชุดค่าเดียวกับ testmodul/camconlor_final.ino ที่ทดสอบผ่าน:
  // เปิด XCLK เอง 10 MHz ก่อน esp_camera_init() ไม่งั้นไดรเวอร์หาเซนเซอร์ไม่เจอ
  ledcSetup(CAM_XCLK_LEDC_CHANNEL, 10000000, 1);
  ledcAttachPin(CAM_PIN_XCLK, CAM_XCLK_LEDC_CHANNEL);
  ledcWrite(CAM_XCLK_LEDC_CHANNEL, 1);
  delay(300);

  camera_config_t cfg = {};
  // ช่อง LEDC นี้ไม่ถูกใช้เพราะ pin_xclk = -1
  cfg.ledc_channel = LEDC_CHANNEL_1;
  cfg.ledc_timer = LEDC_TIMER_1;
  cfg.pin_pwdn = CAM_PIN_PWDN;
  cfg.pin_reset = CAM_PIN_RESET;
  cfg.pin_xclk = -1;  // เราจ่าย XCLK เองด้านบน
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
  cfg.pixel_format = PIXFORMAT_RGB565;  // OV7670 ไม่มี JPEG encoder
  cfg.frame_size = FRAMESIZE_QVGA;
  cfg.jpeg_quality = 12;
  cfg.fb_count = 1;
  cfg.fb_location = CAMERA_FB_IN_DRAM;
  cfg.grab_mode = CAMERA_GRAB_LATEST;

  const esp_err_t err = esp_camera_init(&cfg);
  if (err != ESP_OK) {
    report("กล้อง OV7670", RES_FAIL,
           "esp_camera_init 0x" + String((unsigned)err, HEX) +
               " — ตรวจ 3V3, XCLK 15, SIOD 4, SIOC 5, D0-D7");
    return;
  }

  sensor_t *s = esp_camera_sensor_get();
  const uint16_t pid = s ? s->id.PID : 0;

  camera_fb_t *fb = esp_camera_fb_get();
  const size_t len = fb ? fb->len : 0;
  const bool frame = fb && fb->len > 100;
  if (fb) esp_camera_fb_return(fb);

  String d = "PID=0x";
  if (pid < 0x10) d += "0";
  d += String(pid, HEX);
  d += frame ? (" , ได้เฟรม " + String((unsigned)len) + " B") : " , ไม่ได้เฟรม";

  esp_camera_deinit();  // คืนขาให้การทดสอบอื่น

  if (!frame) {
    report("กล้อง OV7670", RES_FAIL, d + " — ตรวจ RESET=3V3 / PWDN=GND และสาย PCLK");
  } else if (pid != 0x76) {
    report("กล้อง OV7670", RES_EYE, d + " (OV7670 ปกติ PID=0x76 แต่มีเฟรม = ใช้ได้)");
  } else {
    report("กล้อง OV7670", RES_OK, d);
  }
}

// ---------------------------------------------------------------- Wi-Fi

static void testWifi() {
  if (WiFi.status() != WL_CONNECTED) {
    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    const uint32_t t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) delay(200);
  }

  if (WiFi.status() == WL_CONNECTED) {
    report("Wi-Fi", RES_OK, WiFi.localIP().toString() + " , ch=" + String(WiFi.channel()) +
                                 " , RSSI " + String(WiFi.RSSI()) + " dBm");
  } else {
    report("Wi-Fi", RES_FAIL,
           "ต่อ \"" + String(WIFI_SSID) + "\" ไม่ได้ — แก้ secrets.h แล้วตั้ง NODE_CHANNEL ของ node "
           "ให้เท่ากับช่อง AP");
  }
}

static void testEspNow() {
  WiFi.mode(WIFI_STA);
  if (esp_now_init() != ESP_OK) {
    report("ESP-NOW", RES_FAIL, "esp_now_init ล้มเหลว (Wi-Fi ยังไม่พร้อม?)");
    return;
  }
  esp_now_peer_info_t peer = {};
  const uint8_t bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  memcpy(peer.peer_addr, bcast, 6);
  peer.channel = WiFi.channel();
  peer.encrypt = false;
  const esp_err_t e = esp_now_add_peer(&peer);
  esp_now_deinit();

  if (e == ESP_OK || e == ESP_ERR_ESPNOW_EXIST) {
    report("ESP-NOW", RES_OK,
           "พร้อมที่ ch=" + String(WiFi.channel()) + " — เปิด node แล้วดู log [rx] ที่นี่");
  } else {
    report("ESP-NOW", RES_FAIL, "add peer ไม่ได้ 0x" + String((unsigned)e, HEX));
  }
}

// ------------------------------------------------------- ของที่ต้องดูด้วยตา
// ชุดพัดลมกับ servo ไม่ได้อยู่บนบอร์ดนี้แล้ว จึงเหลือแค่ LED ให้ดูด้วยตา

static void blinkLed(uint8_t times) {
  for (uint8_t i = 0; i < times; i++) {
    digitalWrite(STATUS_LED_PIN, HIGH);
    delay(120);
    digitalWrite(STATUS_LED_PIN, LOW);
    delay(120);
  }
}

static void runAll() {
  nOk = nFail = nEye = 0;
  Serial.println("\n================ ตรวจการต่อสาย gateway ================");
  testPins();
  blinkLed(3);
  report("LED สถานะ", RES_EYE, "กะพริบ 3 ครั้งเมื่อเริ่มตรวจ — ไม่ติดให้สลับขั้ว LED / ตรวจ R 220");
  testSonar();
  testCamera();
  testFs();
  testWifi();
  testEspNow();
  Serial.printf("------------------------------------------------------\n"
                "สรุป: PASS %u , FAIL %u , ต้องดูด้วยตา %u\n",
                nOk, nFail, nEye);
  if (nFail == 0) Serial.println("ผล: ขาที่ตรวจได้ตอบครบทุกตัว");
  else Serial.println("ผล: มีข้อที่ไม่ผ่าน ดูบรรทัด FAIL ด้านบน");
  printMenu();
}

static void printMenu() {
  Serial.println(
      "\nคำสั่ง: 1=วัดระยะ HC-SR04  2=ตรวจกล้องซ้ำ  3=กะพริบ LED  4=ตรวจ LittleFS\n"
      "        5=ตรวจ Wi-Fi/ESP-NOW                     r=ตรวจทั้งหมดใหม่");
}

// ---------------------------------------------------------------- setup

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.printf("\n[%s] check_gateway — สเก็ตช์ตรวจสาย (ไม่ใช่เฟิร์มแวร์ทำงานจริง)\n", GATEWAY_ID);

  pinMode(STATUS_LED_PIN, OUTPUT);
  digitalWrite(STATUS_LED_PIN, LOW);
  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);

  runAll();
}

void loop() {
  while (Serial.available()) {
    const char c = (char)Serial.read();
    if (c == '\r' || c == '\n' || c == ' ') continue;
    switch (c) {
      case '1':
        testSonar();
        break;
      case '2':
        testCamera();
        break;
      case '3':
        blinkLed(3);
        report("LED สถานะ", RES_EYE, "กะพริบ 3 ครั้ง");
        break;
      case '4':
        testFs();
        break;
      case '5':
        testWifi();
        testEspNow();
        break;
      case 'r':
      case 'R':
        runAll();
        break;
      case '?':
        printMenu();
        break;
      default:
        printMenu();
        break;
    }
  }
  delay(20);
}
