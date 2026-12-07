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
 *
 * ค่าเริ่มต้น = 1 เพราะชุดสุดท้ายใช้พัดลมผ่านรีเลย์ KY-019 บน node (GPIO 25)
 * ถ้าเปลี่ยนกลับไปใช้รีเลย์บน gateway (GPIO 47) ให้แก้เป็น 0 ทั้งสองไฟล์
 * (PlatformIO env ที่ตรงกัน: gateway = gateway_fan, node = node_fan)
 */
#ifndef FAN_ON_NODE
#define FAN_ON_NODE 1
#endif

// ---------- ขา GPIO (ESP32-S3) ----------
// หลีกเลี่ยงขาที่กล้องใช้อยู่ (4-13, 15-18) และขาของ flash/PSRAM/USB
// ขาที่เหลือว่างมีน้อย จึงจับคู่ตามตารางใน board/README.md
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
// 15 s = 3 รอบส่งของ node (SAMPLE_INTERVAL_MS 5000) — เผื่อแพ็กเก็ตหาย 1-2 รอบ
// ไม่ให้พัดลมถูกตัดสินว่า "node หาย" ทั้งที่แค่ส่งถี่น้อยลง
#define NODE_TIMEOUT_MS (15UL * 1000UL)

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
#define COMPACT_TICK_MS 1000  // task compact ตื่นมาดูทุก 1 s แต่ทำงานจริงเมื่อขึ้นนาทีใหม่
/*
 * เพดานเวลาของแถว gateway (heartbeat) — ไม่ใช่รอบส่งปกติแล้ว
 * ส่งเพิ่มทันทีเมื่อ person/fan/estop/servo/ระยะเปลี่ยนเกิน deadband (ดูด้านล่าง)
 */
#define GATEWAY_ROW_MS (30UL * 1000UL)
/*
 * ภาพที่ส่งให้ AI: เดิมทุก 4 s คุณภาพ JPEG 80 (base64 ~20-30 KB/เฟรม)
 *   AI_INTERVAL_MS 5000 -> 4 เฟรม/ชุด 20 s (โหวตยังพอ) และแย่งแบนด์วิดท์กับ upload นổอยลง
 *   AI_JPEG_QUALITY 60 -> ไฟล์เล็กลงราว 35-45% ที่ QVGA, YOLO ยังตรวจคนได้ปกติ
 */
#define AI_INTERVAL_MS 5000
#define AI_JPEG_QUALITY 60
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
 * ---------- รวมแถวเป็นชุดก่อนส่งขึ้น cloud (ทำความเร็วขา board -> cloud) ----------
 * เดิม 1 แถว = 1 ไฟล์ใน LittleFS + 1 HTTP POST ที่ต่อ TCP ใหม่ทุกครั้ง
 *   node ส่งทุก 2 s + gateway เขียนแถวทุก 2 s = ~1 งาน/วินาที ซึ่งมากกว่าที่
 *   ลิงก์ส่งได้จริง งานจึงค้างใน spool มากขึ้นเรื่อย ๆ
 * ใหม่: ดองแถวใน RAM แล้วเขียนเป็นไฟล์เดียว ยิงเป็น {"rows":[...]} ครั้งเดียว
 *   (cloud/app.py รองรับ {"rows":[...]} อยู่แล้ว) พร้อมเปิด keep-alive
 *   -> จำนวนไฟล์และจำนวน request ลดลง ~90%
 * ชุดหนึ่งต้องอยู่ภายในนาทีเดียวกันเสมอ (นาทีใหม่ = เทชุดเดิมก่อน)
 */
#ifndef ROW_BATCH_MAX
#define ROW_BATCH_MAX 16          // จำนวนแถวสูงสุดต่อ 1 ไฟล์/1 POST
#endif
#ifndef ROW_BATCH_BYTES
#define ROW_BATCH_BYTES 2500      // ไบต์สูงสุดของแถวในชุดเดียว
#endif
#ifndef ROW_BATCH_MAX_MS
#define ROW_BATCH_MAX_MS 4000UL   // ดองนานสุดก่อนยิง แม้ยังไม่ครบจำนวน
#endif
#ifndef UPLOAD_WAKE_MS
#define UPLOAD_WAKE_MS 250UL      // คาบที่ task net ตื่นมาดูงานค้าง (เดิม 1000 ms)
#endif
#ifndef UPLOAD_HTTP_REUSE
#define UPLOAD_HTTP_REUSE 1       // 1 = ต่อ TCP ค้างไว้ ไม่ต้อง handshake ทุก POST
#endif

/*
 * ---------- ถอยหลังเมื่อส่งไม่สำเร็จ (exponential backoff) ----------
 * เดิมส่งพลาดแล้วลองใหม่ทุก 250 ms = สร้าง connection ซ้ำ ~4 ครั้ง/วินาที
 * จน cloud/แบนด์วิดท์ยิ่งหนัก (และงานก็ไม่ขึ้นอยู่ดี)
 * ใหม่: พลาด -> 1, 2, 4, 8, 16, 30, 30 ... วินาที (เพดาน UPLOAD_BACKOFF_MAX_MS)
 *   สำเร็จหรือเน็ตกลับมา = รีเซ็ตทันที งานยังอยู่ใน flash ไม่หาย междуรอ
 */
#ifndef UPLOAD_BACKOFF_MIN_MS
#define UPLOAD_BACKOFF_MIN_MS 1000UL
#endif
#ifndef UPLOAD_BACKOFF_MAX_MS
#define UPLOAD_BACKOFF_MAX_MS 30000UL
#endif

/*
 * ---------- deadband: ส่งแถวเมื่อค่า "เปลี่ยนพอ" ----------
 * เดิมเขียนแถวทุก 2 s แม้อากาศนิ่ง ทำให้ข้อมูลซ้ำเดิมขึ้น cloud ทุกครั้ง
 * ตอนนี้ส่งเมื่อค่าเปลี่ยนเกินเกณฑ์ หรืออย่างช้านาทีละ 1 แถว (heartbeat)
 * ใช้กับ: แถวของ node (t/h/g/l) และแถวของ gateway (person/fan/estop/servo/dist)
 * ผลคือตอนไม่มีอะไรเกิดขึ้น แถวลดจาก ~60/นาที เหลือ ~3/นาที
 */
#ifndef DEADBAND_TEMP
#define DEADBAND_TEMP 0.3f     // °C
#endif
#ifndef DEADBAND_HUM
#define DEADBAND_HUM 1.0f      // %RH
#endif
#ifndef DEADBAND_GAS
#define DEADBAND_GAS 10.0f     // ppm
#endif
#ifndef DEADBAND_LUX
#define DEADBAND_LUX 10.0f     // lx
#endif
#ifndef DEADBAND_DIST_CM
#define DEADBAND_DIST_CM 5.0f  // cm (HC-SR04)
#endif
#ifndef NODE_ROW_MS
#define NODE_ROW_MS 60000UL    // เพดาน: อย่างน้อยนาทีละ 1 แถวต่อ node
#endif

/*
 * ---------- กล้อง OV7670 ----------
 * WEARWISE_CAMERA 0 = ปิดกล้อง (ระบบยังทำงานได้ แต่ M4 closed loop จะไม่มี)
 *
 * OV7670 ไม่มี JPEG encoder จึงตั้ง pixel format เป็น RGB565 แล้วให้
 * frame2jpg() แปลงก่อนส่งให้ AI ฝั่ง server
 *
 * ขาชุดนี้คัดลอกมาจากกล่องที่ทดสอบผ่านแล้วใน for_test_board/testmodul/camconlor_final.md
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
