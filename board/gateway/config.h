/*
 * Gateway CB302 configuration
 *
 * Wi-Fi/cloud secrets: คัดลอก secrets.h.example เป็น secrets.h แล้วเติมค่า
 * (secrets.h ถูก gitignore ไว้ ไม่ให้รหัสผ่านขึ้น Git — E5)
 */
#pragma once

#if __has_include("secrets.h")
#include "secrets.h"
#endif

#ifndef WIFI_SSID
#define WIFI_SSID "CHANGE_ME"
#endif
#ifndef WIFI_PASS
#define WIFI_PASS "CHANGE_ME"
#endif
#ifndef CLOUD_URL
#define CLOUD_URL "http://192.168.1.50:8000"
#endif
#ifndef AI_URL
#define AI_URL "http://192.168.1.50:8001"
#endif
#ifndef API_TOKEN
#define API_TOKEN ""  // ต้องตรงกับ INGEST_TOKEN ใน cloud/.env (เว้นว่าง = ไม่ตรวจ)
#endif

#define GATEWAY_ID "CB302"

// ---------- เวอร์ชันพัดลม ----------
/*
 * 0 = เวอร์ชัน 1 (เดิม): พัดลมต่อรีเลย์บน gateway GPIO 47 — gateway ตัดสินเอง
 * 1 = เวอร์ชัน 2: พัดลมต่อรีเลย์ KY-019 บน node GPIO 25 — node ตัดสินเอง
 *    gateway แค่รับสถานะ MSG_FANSTATE ไปรายงานขึ้น cloud
 *
 * ต้องตั้งให้ตรงกับ sensor_node/config.h ของบอร์ดคู่กัน
 */
#ifndef FAN_ON_NODE
#define FAN_ON_NODE 0
#endif

// ---------- ขา GPIO (ESP32-S3) ----------
// หลีกเลี่ยงขาที่กล้องใช้อยู่ (4-13, 15-18) และขาของ flash/PSRAM/USB
// ขาที่เหลือว่างมีน้อย จึงจับคู่ตามตารางใน board/PINMAP.md
#define TRIG_PIN 14
#define ECHO_PIN 21               // 5V จาก HC-SR04 ต้องผ่าน divider 10k+10k ก่อนเข้าขานี้
#if !FAN_ON_NODE
#define FAN_RELAY_PIN 47
#define RELAY_ACTIVE_LEVEL HIGH   // โมดูลรีเลย์ส่วนมาก active HIGH; ถ้าใช้ active LOW ให้แก้เป็น LOW
#endif
#define SERVO_PIN 40              // GPIO 39-42 เป็น JTAG ใช้ได้เมื่อไม่ต่อดีบักเกอร์
#define STATUS_LED_PIN 2          // LED สถานะ Wi-Fi / ESP-NOW (ผ่าน R 220-330 โอห์ม)

// ---------- actuator ----------
#define SERVO_MIN 20
#define SERVO_MAX 160
#define SERVO_SAFE 90

/*
 * ช่วงความกว้างพัลส์ (ไมโครวินาที) ที่ servo ยอมรับ
 * SG90/MG90S ส่วนใหญ่รับ 1000–2000 us; ค่าเดิม 500–2400 ต่ำเกินไปจนก้าน
 * ถูกดันชนสต็อปในตัว servo แล้วค้างสั่น (stall) ไม่ยอมขยับ
 * ถ้า servo รุ่นที่รับ 500–2500 จริง ให้แก้สองค่านี้ (อย่าแก้ SERVO_MIN/MAX)
 */
#define SERVO_MIN_US 1000
#define SERVO_MAX_US 2000

// ถือว่า "ข้อมูล node ยังสด" ภายในเวลานี้ ใช้ทั้งตอนตัดสินพัดลม (เวอร์ชัน 1)
// และตอนเติมค่าเซนเซอร์ลงแถวของ gateway
#define NODE_TIMEOUT_MS (10UL * 1000UL)

// ---------- ตรรกะพัดลม (เวอร์ชัน 1 เท่านั้น: อยู่บน gateway จึงตอบสนองได้ทันที) ----------
#if !FAN_ON_NODE
#define HUM_ON 75.0f
#define HUM_OFF 65.0f
#define GAS_ON 450.0f
#define GAS_OFF 350.0f
#define FAN_MAX_ON_MS (180UL * 1000UL)
#endif

// ---------- จังหวะงาน ----------
#define CONTROL_INTERVAL_MS 200
#define GATEWAY_ROW_MS 2000
#define AI_INTERVAL_MS 4000
#define PERSON_CM 80.0f

/*
 * ---------- ชุดจับภาพ = 1 ครั้งที่หยิบ ----------
 * เมื่อมีคนอยู่ในระยะ (HC-SR04 < PERSON_CM) ให้รันกล้องต่อเนื่อง AI_SESSION_MS
 * แล้วสรุปผลทุกเฟรมเป็น "1 ชุด" (ป้ายที่เจอบ่อยที่สุด) และนับหยิบ 1 ครั้ง
 * หลังสรุปแล้วต้องพ้นระยะก่อน และผ่านไป PICK_COOLDOWN_MS จึงเริ่มชุดใหม่ได้
 * กันคนยืนแช่หน้าตู้แล้วนับหยิบซ้ำทุกครั้งที่ AI เห็น
 */
#define AI_SESSION_MS (20UL * 1000UL)    // ความยาวชุดจับภาพ
#define PICK_COOLDOWN_MS (60UL * 1000UL) // เว้นขั้นต่ำหลังจบชุดก่อนเริ่มชุดใหม่
#define PICK_MAX_LABELS 8                // จำนวนป้ายที่จำได้ต่อชุด
#define HTTP_TIMEOUT_MS 5000

/*
 * ---------- spool + ค่าเฉลี่ยตอนออฟไลน์ ----------
 * 15 นาทีแรกเก็บแถวดิบทุกแถว หลังจากนั้นรวมเป็นค่าเฉลี่ย 1 นาที (1 ไฟล์/นาที)
 * ทำให้ออฟไลน์ 24 ชม. ใช้ ~1,440 ไฟล์ (~5.9 MB จาก LittleFS 7 MB)
 * แทนที่จะเป็น 86,400 ไฟล์ (~345 MB) และล้นภายใน 3 นาที
 */
#define SPOOL_MAX_JOBS 1600  // ~6.5 MB: พอสำหรับ 1,440 ค่าเฉลี่ย/วัน + event/pick
#define SPOOL_RAW_WINDOW_MS (15UL * 60UL * 1000UL)  // หน้าต่างเก็บแถวดิบ
#define SPOOL_RAW_KEEP_MIN 15                       // นาที: รอ upload ก่อนรวบเป็นค่าเฉลี่ย
#define SPOOL_MINUTE_MS 60000UL
#define SPOOL_MINUTE_SLOTS 24                       // จำนวนนาทีที่จำใน RAM

/*
 * ---------- กล้อง OV7670 ----------
 * WEARWISE_CAMERA 0 = ปิดกล้อง (ระบบยังทำงานได้ แต่ M4 closed loop จะไม่มี)
 *
 * OV7670 ไม่มี JPEG encoder จึงตั้ง pixel format เป็น RGB565 แล้วให้
 * frame2jpg() แปลงก่อนส่งให้ AI ฝั่ง server
 *
 * ขาชุดนี้คัดลอกมาจากกล่องที่ทดสอบผ่านแล้วใน testmodul/camconlor_final.md
 * ตรงกับสายจริงในกล่อง ห้ามแก้ปนกับขา HC-SR04/รีเลย์/servo
 */
#define WEARWISE_CAMERA 1
#define CAM_PIN_PWDN -1
#define CAM_PIN_RESET -1
#define CAM_PIN_XCLK 15
#define CAM_PIN_SIOD 4
#define CAM_PIN_SIOC 5
#define CAM_PIN_VSYNC 6
#define CAM_PIN_HREF 7
#define CAM_PIN_PCLK 13
#define CAM_PIN_D0 11
#define CAM_PIN_D1 9
#define CAM_PIN_D2 8
#define CAM_PIN_D3 10
#define CAM_PIN_D4 12
#define CAM_PIN_D5 18
#define CAM_PIN_D6 17
#define CAM_PIN_D7 16
