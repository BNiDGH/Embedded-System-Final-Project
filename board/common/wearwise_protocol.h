/*
 * WearWise: shared ESP-NOW protocol (sensor node <-> gateway)
 *
 * โครงสร้างนี้เป็นสัญญาระหว่างเฟิร์มแวร์สองบอร์ด ต้องเหมือนกันทั้งสองฝั่ง
 * ทุกแพ็กเก็ตขึ้นต้นด้วย magic + type เพื่อให้ฝั่งรับตรวจแพ็กเก็ตขยะได้
 */
#pragma once

#include <stdint.h>

#define WEARWISE_MAGIC 0x5757          // 'W''W'
#define WEARWISE_CHANNEL 1             // ต้องตั้ง Wi-Fi channel เดียวกันทั้งสองบอร์ด
#define WEARWISE_MAX_PAYLOAD 250       // ขีดจำกัดของ ESP-NOW

enum WearWiseMsg : uint8_t {
  MSG_SENSOR = 1,    // node -> gateway
  MSG_ACK = 2,       // gateway -> node (application-level ack)
  MSG_CMD = 3,       // gateway -> node (สำรองไว้สั่งงาน)
  MSG_FANSTATE = 4,  // node -> gateway: สถานะพัดลม (เฉพาะรุ่นที่ node ขับพัดลมเอง)
};

// node -> gateway
struct __attribute__((packed)) SensorPacket {
  uint16_t magic;
  uint8_t type;
  char node_id[12];
  uint32_t seq;
  uint32_t uptime_ms;
  float temp;    // °C      (DHT22)
  float hum;     // %RH     (DHT22)
  float gas;     // ppm     (MQ-135, ประมาณจาก Rs/R0)
  float lux;     // lx      (BH1750)
  float rtt_ms;  // RTT ของแพ็กเก็ตก่อนหน้า (node วัดเองจากตอนรอ ack)
  uint8_t retries;
};

// gateway -> node
struct __attribute__((packed)) AckPacket {
  uint16_t magic;
  uint8_t type;
  char node_id[12];
  uint32_t ack_seq;
  uint8_t fan;
  uint8_t estop;
};

// gateway -> node (คำสั่ง)
struct __attribute__((packed)) CmdPacket {
  uint16_t magic;
  uint8_t type;
  uint8_t estop;
};

// เหตุผลที่ node ตัดสินพัดลม (ส่งไปให้ gateway รายงานขึ้น cloud เป็นข้อความ)
enum FanReasonCode : uint8_t {
  FAN_REASON_NONE = 0,      // ยังไม่มีการตัดสิน / ไม่ทราบเหตุผล
  FAN_REASON_HUM_HIGH = 1,  // ความชื้นถึงเกณฑ์เปิด
  FAN_REASON_GAS_HIGH = 2,  // ก๊าซถึงเกณฑ์เปิด
  FAN_REASON_BELOW = 3,     // ต่ำกว่าเกณฑ์ปิด (hysteresis)
  FAN_REASON_MAX_ON = 4,    // เปิดต่อเนื่องครบเพดานเวลา
  FAN_REASON_ESTOP = 5,     // หยุดฉุกเฉิน
  FAN_REASON_NO_SENSOR = 6, // อ่าน DHT22 ไม่ได้
};

/*
 * node -> gateway: สถานะพัดลม (เฉพาะเฟิร์มแวร์รุ่น FAN_ON_NODE = 1)
 *
 * เพิ่มทีหลังโดยไม่แตะ SensorPacket/AckPacket เดิม — gateway รุ่นเก่าที่ไม่รู้จัก
 * แพ็กเก็ตนี้จะทิ้งไปเอง (type ไม่ตรง) โปรโตคอลเดิมจึงยังใช้ได้เหมือนเดิม
 */
struct __attribute__((packed)) FanStatePacket {
  uint16_t magic;
  uint8_t type;      // MSG_FANSTATE
  char node_id[12];
  uint32_t seq;      // seq ของ SensorPacket ที่ใช้ตัดสินรอบนี้
  uint8_t on;        // 1 = พัดลมกำลังหมุน
  uint8_t reason;    // FanReasonCode
  uint8_t estop;     // สถานะหยุดฉุกเฉินที่ node เห็นตอนตัดสิน
  uint8_t locked;    // 1 = ถูกกันไว้หลังครบเพดานเวลา จนค่าลดต่ำกว่าเกณฑ์ปิด
  float hum;         // %RH ที่ใช้ตัดสิน
  float gas;         // ppm ที่ใช้ตัดสิน
  uint32_t on_ms;    // เปิดต่อเนื่องมากี่ ms (0 = ปิด)
};

static_assert(sizeof(SensorPacket) <= WEARWISE_MAX_PAYLOAD, "SensorPacket ใหญ่เกิน ESP-NOW");
static_assert(sizeof(AckPacket) <= WEARWISE_MAX_PAYLOAD, "AckPacket ใหญ่เกิน ESP-NOW");
static_assert(sizeof(FanStatePacket) <= WEARWISE_MAX_PAYLOAD, "FanStatePacket ใหญ่เกิน ESP-NOW");
