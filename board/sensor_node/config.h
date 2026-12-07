/*
 * Sensor node NA709: DHT22 + MQ-135 + BH1750 บน ESP32
 *
 * แก้ขาให้ตรงกับสายที่ต่อจริง ถ้าใช้บอร์ดอื่นให้ปรับ MQ135_ADC_MAX เป็น 4095 (ESP32)
 *
 * NODE_UPLOAD เลือกทางส่งข้อมูล (ดูคำอธิบายด้านล่าง) ค่าเริ่มต้นคือโหมด 1:
 * node ต่อ Wi-Fi เดียวกับ gateway เพื่อให้วิทยุอยู่ช่องเดียวกัน แล้วยังส่งผ่าน
 * ESP-NOW — แก้ปัญหา "node ไม่ส่งข้อมูล" เพราะตั้ง NODE_CHANNEL ไม่ตรงช่อง AP
 */
#pragma once

#define NODE_ID "NA709"

/*
 * ---------- ทางส่งข้อมูล ----------
 * 0 = ESP-NOW -> gateway เท่านั้น (node ไม่ต่อ Wi-Fi) — พฤติกรรมเดิม
 *     ต้องตั้ง NODE_CHANNEL ให้ตรงช่อง Wi-Fi ของ gateway (gateway พิมพ์ตอนบูต)
 * 1 = node ต่อ Wi-Fi แล้วยังส่ง ESP-NOW ผ่าน gateway (แนะนำ)
 *     node จะใช้ช่องของ AP อัตโนมัติ จึงไม่ต้องกังวลเรื่อง NODE_CHANNEL
 * 2 = node ต่อ Wi-Fi แล้ว POST แถวขึ้น cloud เอง (ไม่ต้องมี gateway)
 *     ใช้เมื่อ ESP-NOW ยังไม่ทำงาน หรืออยากลด hop; cloud ต้องอยู่ในวงเดียวกัน
 *
 * โหมด 1/2 ต้องมี secrets.h ในโฟลเดอร์นี้ (คัดลอกจาก secrets.h.example)
 * ถ้ายังไม่ได้ใส่รหัส Wi-Fi เฟิร์มแวร์จะถอยไปใช้โหมด 0 ให้เอง
 *
 * ข้อจำกัดของโหมด 2: node ไม่ได้รับ ack/E-stop จาก gateway แล้ว
 * (พัดลมฝั่ง node ยังตัดสินเองได้ตามปกติถ้า FAN_ON_NODE 1)
 */
#ifndef NODE_UPLOAD
#define NODE_UPLOAD 1
#endif

#if NODE_UPLOAD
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
#ifndef API_TOKEN
#define API_TOKEN ""
#endif
#define HTTP_TIMEOUT_MS 5000
#endif

// ใช้เมื่อ NODE_UPLOAD 0 หรือต่อ Wi-Fi ไม่สำเร็จ: ต้องตรงกับช่องของ gateway
// ESP-NOW กับ Wi-Fi ใช้วิทยุตัวเดียวกัน จึงต้องอยู่ช่องเดียวกัน
#define NODE_CHANNEL 11

// ---------- ขาเซนเซอร์ ----------
#define DHT_PIN 4
#define DHT_TYPE DHT22
#define MQ135_PIN 34          // ต้องเป็น ADC1 (GPIO32-39) จึงจะอ่านได้ขณะ Wi-Fi เปิด
#define I2C_SDA 21
#define I2C_SCL 22
#define STATUS_LED 2

// ---------- MQ-135 ----------
// R0 ต้องคาลิเบรตในอากาศสะอาด (ปกติ 5-20 kOhm) ค่าเริ่มต้นเป็นค่าตัวอย่าง
#define MQ135_R0_KOHM 10.0f
#define MQ135_RL_KOHM 10.0f
#define MQ135_ADC_MAX 4095.0f
#define MQ135_ADC_VREF 3.3f  // แรงดันอ้างอิงของ ADC (ESP32)
#define MQ135_VCC 5.0f       // แรงดันที่จ่ายให้โมดูล = Vc ในสูตร Rs
#define MQ135_DIVIDER 2.0f   // R 10k + 10k แบ่งครึ่งก่อนเข้า ADC (คูณกลับเป็นแรงดัน AO)
#define MQ135_WARMUP_MS (180UL * 1000UL)  // เซนเซอร์ต้องอุ่นก่อนอ่านค่าจริง

// ---------- เวอร์ชันพัดลม ----------
/*
 * 0 = เวอร์ชัน 1 (เดิม): พัดลมต่อรีเลย์บน gateway GPIO 47 — node ไม่ยุ่งกับพัดลม
 * 1 = เวอร์ชัน 2: พัดลมต่อรีเลย์ (KY-019) บน node GPIO 25 และ node ตัดสินเองจาก DHT22/MQ-135
 *
 * ต้องตั้งให้ตรงกับ gateway/config.h ของบอร์ดคู่กัน (PlatformIO เลือกด้วย env
 * node_fan/gateway_fan, Arduino IDE ให้แก้ค่านี้ทั้งสองไฟล์)
 *
 * ค่าเริ่มต้น = 1 เพราะชุดสุดท้ายใช้พัดลม 5V ผ่านรีเลย์ KY-019 ที่ GPIO 25
 * (ไม่ใช้โมดูล MOS) — ถ้าใช้รีเลย์บน gateway GPIO 47 ให้แก้เป็น 0 ทั้งสองไฟล์
 */
#ifndef FAN_ON_NODE
#define FAN_ON_NODE 1
#endif

#if FAN_ON_NODE
// ---------- พัดลม (รีเลย์ KY-019) ----------
#define FAN_PIN 25
#define FAN_ACTIVE_LEVEL HIGH   // S ของ KY-019 เป็น active HIGH (ถ้าโมดูล active LOW ให้แก้เป็น LOW)

// เกณฑ์เดียวกับที่ gateway เคยใช้ (hysteresis กันพัดลมกระพริบ)
#define HUM_ON 75.0f   // %RH ถึงเกณฑ์นี้ = เปิด
#define HUM_OFF 65.0f  // %RH ต่ำกว่านี้ (และก๊าซต่ำกว่า GAS_OFF) = ปิด
#define GAS_ON 450.0f  // ppm
#define GAS_OFF 350.0f
#define FAN_MAX_ON_MS (180UL * 1000UL)  // เปิดต่อเนื่องสูงสุด กันพัดลมร้อนเกิน
#define FAN_REPORT_MS (10UL * 1000UL)   // ส่งสถานะซ้ำทุก 10 s แม้ไม่เปลี่ยน
#endif

// ---------- จังหวะการทำงาน ----------
/*
 * 5 s ต่อรอบ (เดิม 2 s): ลดจำนวนแถวที่ต้องส่งขึ้น cloud ~2.5 เท่าโดยยังเห็น
 * การเปลี่ยนแปลงของอากาศได้ทัน (DHT22 เองก็อัปเดตช้า ~2 s อยู่แล้ว)
 */
#define SAMPLE_INTERVAL_MS 5000
#define ACK_TIMEOUT_MS 150
#define TX_RETRY_MAX 5
#define TX_QUEUE_LEN 24

// 0 = ทำงานต่อเนื่อง (ค่าเริ่มต้น) / > 0 = ตื่นมาอ่าน-ส่ง-หลับ (โหมดประหยัดไฟ)
// ถ้าเปิดโหมดหลับ ต้องวัดกระแสจริงและรายงานในเล่มด้วย (E3)
#define DEEP_SLEEP_S 0

/*
 * ---------- deadband (ใช้กับ NODE_UPLOAD 2 เท่านั้น) ----------
 * ส่งแถวขึ้น cloud เฉพาะเมื่อค่าเปลี่ยนเกินเกณฑ์ หรือครบ NODE_ROW_MS
 * (โหมด 1 ส่งผ่าน ESP-NOW ทุก SAMPLE_INTERVAL_MS แล้วให้ gateway กรอง deadband เอง)
 */
#define DEADBAND_TEMP 0.3f
#define DEADBAND_HUM 1.0f
#define DEADBAND_GAS 10.0f
#define DEADBAND_LUX 10.0f
#define NODE_ROW_MS 60000UL  // เพดาน: อย่างน้อยนาทีละ 1 แถว
