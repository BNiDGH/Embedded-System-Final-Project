# WearWise — board firmware (ของจริง)

เฟิร์มแวร์ ESP32 สองบอร์ด ใช้แทน `mock_node.py` / `mock_gateway.py` ในชุดจำลอง

| บอร์ด | ไฟล์เปิดใน Arduino IDE | หน้าที่ |
|---|---|---|
| Sensor node NA709 (ESP32) | `sensor_node/sensor_node.ino` | DHT22 + MQ-135 + BH1750 → ESP-NOW + ack/retry |
| Gateway CB302 (ESP32-S3) | `gateway/gateway.ino` | ESP-NOW RX, HC-SR04, พัดลม, servo, OV7670, ขึ้น cloud |

> ⚠️ **ผังที่ใช้ลองบอร์ดจริงรอบแรกต่างจากตารางข้างล่าง**: gateway เหลือแค่กล้อง OV7670 + HC-SR04
> (ถอด servo ออก) และชุดขับพัดลม (รีเลย์ KY-019, ไฟจากแบต 18650) ย้ายไปบอร์ด sensor ที่ GPIO 25 —
> ดู [`PINMAP_TRIAL.md`](PINMAP_TRIAL.md) (สเก็ตช์ตรวจสายทั้งสองไฟล์อัปเดตตามผังนี้แล้ว)
> เฟิร์มแวร์รองรับทั้งสองผัง เลือกด้วย `FAN_ON_NODE` — หัวข้อ “สองเวอร์ชันของพัดลม” ด้านล่าง

## อุปกรณ์

**Sensor node**

| อุปกรณ์ | ขา | หมายเหตุ |
|---|---|---|
| DHT22 | GPIO 4 | ดึงขึ้น 10 kΩ |
| MQ-135 (AO) | GPIO 34 | ต้องเป็น ADC1, AO ผ่าน divider (VCC 5V) |
| BH1750 (SDA/SCL) | GPIO 21 / 22 | I²C address 0x23 |
| LED สถานะ | GPIO 2 | กระพริบ = ยังทำงาน |

**Gateway (ESP32-S3)**

| อุปกรณ์ | ขา | หมายเหตุ |
|---|---|---|
| HC-SR04 TRIG / ECHO | GPIO 14 / 21 | ECHO ผ่าน ISR, 5V ต้องผ่าน divider 10k+10k |
| รีเลย์พัดลม | GPIO 47 | active HIGH (แก้ `RELAY_ACTIVE_LEVEL` ได้) |
| Servo | GPIO 40 | 50 Hz, ช่วง 1000–2000 µs (`SERVO_MIN_US`/`SERVO_MAX_US`) |
| LED สถานะ Wi-Fi/ESP-NOW | GPIO 2 | กะพริบสั้นทุก 2 วินาที = ปกติ (ดู `PINMAP.md`) |
| OV7670 | GPIO 4–13, 15–18 | ตรงกับกล่องที่ทดสอบแล้ว ดู `PINMAP.md` |

แผนผังขาครบทั้งสองบอร์ด (รวมขาที่ห้ามใช้และไฟเลี้ยง) อยู่ที่ [`PINMAP.md`](PINMAP.md)

พัดลม DC 5V 2 สาย: สายบวกต่อตรง +5V ของแหล่งจ่าย, สายลบต่อ `NO` ของรีเลย์, `COM` ต่อ GND
ของแหล่งจ่าย (รายละเอียด + วิธีหาไฟ 5V อยู่หัวข้อ 0.1–0.2 ใน `PINMAP.md`) ห้ามต่อ mains ลอย ๆ
ตามกฎความปลอดภัย M7

ถ้าเลี้ยงด้วยบอร์ดพาวเวอร์แบงก์ 4 ขา (`B- B+ OUT- OUT+`) ให้อ่านคู่มือประกอบทีละขั้นที่
[`FAN_WIRING.md`](FAN_WIRING.md) — สรุป: `B±` ต่อแบต 18650, `OUT±` เป็นไฟ 5V,
พัดลมตัดฝั่งลบด้วยรีเลย์เดิม **ไม่ต้องใช้ MOS module**

ชุดทดลองนี้ใช้ **รีเลย์ KY-019** ที่ GPIO 25 ของ node: `S`→GPIO 25, `+`→`OUT+` 5V,
`−`→`OUT−`, `COM`→`OUT−`, `NO`→สายดำพัดลม, สายแดงพัดลม→`OUT+` (ดู `FAN_WIRING.md` หัวข้อ 3–4)

## สองเวอร์ชันของพัดลม (เลือกตอนคอมไพล์)

ตรรกะพัดลมมี 2 แบบ ใช้โค้ดชุดเดียวกัน เลือกด้วย `FAN_ON_NODE` — ค่าเริ่มต้น `0` คือแบบเดิม
ต้องตั้ง **ทั้งสองบอร์ดให้ตรงกัน** ไม่งั้นพัดลมจะไม่มีใครขับ หรือถูกขับซ้ำจากสองที่

| | เวอร์ชัน 1 (เดิม) `FAN_ON_NODE 0` | เวอร์ชัน 2 `FAN_ON_NODE 1` |
|---|---|---|
| ใครตัดสิน | gateway จากค่าที่ node ส่งมา | node จาก DHT22/MQ-135 ที่อ่านเอง |
| ขับพัดลมที่ | รีเลย์ GPIO 47 (gateway) | รีเลย์ KY-019 GPIO 25 (node) |
| รายงานขึ้น cloud | gateway เขียน `fan`/`note` เอง | node ส่ง `MSG_FANSTATE` ให้ gateway รายงาน |
| ใช้เมื่อ | ชุดเดิม/ยังไม่ย้ายสาย | ชุดทดลองนี้ (พัดลมอยู่กับ node + แบต 18650) |

```bash
pio run -c pio-node.ini -e node_fan -t upload        # node เวอร์ชัน 2
pio run -c pio-gateway.ini -e gateway_fan -t upload  # gateway เวอร์ชัน 2
```

Arduino IDE ไม่มี build flags: แก้ `#define FAN_ON_NODE 1` ใน `sensor_node/config.h` **และ**
`gateway/config.h` แล้วอัปโหลดทั้งสองบอร์ด (แก้กลับเป็น `0` เมื่อใช้ชุดเดิมกับรีเลย์)

เวอร์ชัน 2 ต่างจากเดิมจุดเดียว: หลังเปิดต่อเนื่องครบ `FAN_MAX_ON_MS` (180 s) พัดลมจะไม่เปิดซ้ำ
จนค่าลดลงต่ำกว่าเกณฑ์ปิด (เดิม gateway เปิดกลับในรอบถัดไป ทำให้เพดานเวลากันความร้อนไม่มีผล)
หยุดฉุกเฉินยังทำงานเหมือนเดิม: gateway ส่ง `estop` ใน ack แล้ว node ปิดพัดลมเองภายในรอบถัดไป (~2 s)

## ตรวจสายก่อนใช้งานจริง

มีสเก็ตช์แยกสำหรับตรวจการต่อสายของแต่ละบอร์ด (ไม่ใช่เฟิร์มแวร์ทำงานจริง)

> **ทุกคำสั่งในเอกสารนี้ต้องรันในโฟลเดอร์ `board/`** — `pio run -c <ไฟล์.ini>` หาไฟล์แบบ
> relative จากโฟลเดอร์ปัจจุบัน ถ้ารันจาก root ของ repo จะได้
> `Error: File 'pio-check-gateway.ini' does not exist`

```bash
cd board                                     # ถ้ายังอยู่ที่ root ของ repo
pio run -c pio-check-gateway.ini -t upload   # check_gateway/check_gateway.ino
pio run -c pio-check-node.ini -t upload      # check_node/check_node.ino
pio device monitor -b 115200                 # ไม่มี option -c; เติม -p COM5 ถ้ามีพอร์ตหลายตัว
```

พิมพ์ `[PASS]` / `[FAIL]` / `[EYE ]` ทีละรายการ แล้วเข้าเมนูคำสั่งเพื่อทดสอบพัดลม/servo/LED ด้วยตา

## อีกทาง: คอมไพล์ด้วย PlatformIO (ไม่ต้องเปิด Arduino IDE)

มีไฟล์ config ให้แล้ว 2 ไฟล์ (แยกเพราะ `src_dir` ตั้งได้ระดับโปรเจกต์เท่านั้น) แต่ละไฟล์มี
2 env สำหรับพัดลม 2 เวอร์ชัน จึงต้องระบุ `-e` เสมอ

```bash
pip install platformio
cd board                                        # ไฟล์ .ini อยู่ที่นี่
pio run -c pio-node.ini -e node                 # sensor node เวอร์ชัน 1
pio run -c pio-node.ini -e node_fan             # sensor node เวอร์ชัน 2
pio run -c pio-gateway.ini -e gateway           # gateway เวอร์ชัน 1
pio run -c pio-gateway.ini -e gateway_fan       # gateway เวอร์ชัน 2
pio run -c pio-gateway.ini -e gateway -t upload
pio device monitor -b 115200                    # เลือกพอร์ตด้วย -p COM5 ถ้าจำเป็น
```

ไลบรารีถูกติดตั้งอัตโนมัติตาม `lib_deps` (ArduinoJson, ESP32Servo, DHT, BH1750,
esp32-camera จาก GitHub) — ไฟล์ `.ino`/`.h` ชุดเดียวกับที่เปิดใน Arduino IDE
ทั้งสอง env คอมไพล์ผ่าน (Espressif 32 platform 7.1.1 / Arduino core 2.0.17):
node Flash 58% / RAM 13.5%, gateway Flash 32% / RAM 19%

## ไลบรารีที่ต้องติดตั้ง

Library Manager: `DHT sensor library` (Adafruit) + `Adafruit Unified Sensor`,
`BH1750` (Christopher Laws), `ArduinoJson` (bennn 6.x), `ESP32Servo`,
`esp32-camera` (Espressif — ติดตั้งผ่าน GitHub/ZIP ถ้า Library Manager ไม่มี)

## วิธีตั้งค่าและอัปโหลด

1. **Gateway**: คัดลอก `gateway/secrets.h.example` → `gateway/secrets.h`
   แล้วใส่ SSID/รหัส Wi-Fi, IP ของเครื่องที่รัน cloud+AI และ `API_TOKEN`
   (`secrets.h` ถูก ignore ไม่ขึ้น Git)
2. เปิด `sensor_node/sensor_node.ino` เลือกบอร์ด ESP32 Dev Module
3. เปิด `gateway/gateway.ino` เลือกบอร์ด ESP32S3 Dev Module
   เปิด `PSRAM: OPI PSRAM` ถ้าใช้กล้อง
4. **Node**: คัดลอก `sensor_node/secrets.h.example` → `sensor_node/secrets.h`
   ใส่ SSID/รหัส Wi-Fi เดียวกับ gateway (และ `CLOUD_URL` ด้วยถ้าใช้โหมด 2)
5. ตั้ง `NODE_UPLOAD` ใน `sensor_node/config.h`:
   - `1` (แนะนำ) node ต่อ Wi-Fi เองแล้วยังส่ง ESP-NOW ผ่าน gateway —
     วิทยุจะอยู่ช่องเดียวกับ AP อัตโนมัติ ไม่ต้องตั้ง `NODE_CHANNEL`
   - `2` node ส่ง HTTP ตรงขึ้น cloud ไม่ผ่าน gateway (ESP-NOW เสียก็ยังมีข้อมูล)
   - `0` ไม่ต่อ Wi-Fi ใช้ ESP-NOW เท่านั้น ต้องตั้ง `NODE_CHANNEL` ให้ตรงช่อง
     ที่ gateway พิมพ์ตอนบูต
6. อัปโหลด gateway ก่อน แล้วอัปโหลด node — Serial ของ node ต้องขึ้น
   `[net] Wi-Fi OK ... ช่อง X` (โหมด 1/2) หรือ `ESP-NOW พร้อม` (โหมด 0)

## คาลิเบรต MQ-135

`MQ135_R0_KOHM` ตั้งต้น 10 kΩ เป็นเพียงค่าตัวอย่าง ให้ทำตามนี้

1. เปิดบอร์ดในอากาศสะอาด อุ่น 3 นาที
2. อ่าน `Rs` จาก Serial หรือคำนวณจากแรงดัน AO
3. R0 = Rs ในอากาศสะอาด แล้วใส่ค่าใน `config.h`
4. ถ้าค่า ppm ยังเพี้ยน ให้เทียบกับเซนเซอร์อ้างอิงแล้วปรับ `MQ135_RL_KOHM` ตามโมดูลจริง

## สิ่งที่เฟิร์มแวร์ทำจริง (ไม่ใช่จำลอง)

- **Reliable link (E4)**: node ส่ง ESP-NOW แล้วรอ `AckPacket` ของ seq นั้น
  สูงสุด 5 ครั้ง; ไม่ได้ ack = เก็บที่หัวคิวแล้วส่งรอบหน้า; node รายงาน RTT
  ของ ack ล่าสุดในแพ็กเก็ตถัดไป (`rtt_ms`)
- **FreeRTOS (E1)**: node มี 3 task, gateway มี 4 task คุยกันด้วย queue
- **ISR (E2)**: ECHO ของ HC-SR04 วัดความกว้างพัลส์ใน ISR แล้วประมวลผลใน task
- **Real-time control**: พัดลมตัดสินบน gateway ด้วย hysteresis, timeout 10 s
  และตัดไฟเมื่อเปิดต่อเนื่องเกิน 180 s
- **AI closed loop (M4)**: gateway จับภาพ OV7670 → POST `/ai/aim` → ได้ `x_norm`
  → แปลงเป็นมุม servo (20°–160°) → สั่ง servo จริง
- **1 ชุด = 1 ครั้งหยิบ**: เมื่อ HC-SR04 เห็นคนในระยะ < `PERSON_CM` gateway จะยิง AI
  ทุก `AI_INTERVAL_MS` (4 s) ต่อเนื่อง `AI_SESSION_MS` (20 s) แล้วโหวตผลทุกเฟรม
  สรุปเป็นป้ายเดียวและส่ง `/api/pick` **ครั้งเดียว** หลังจากนั้นต้องพ้นระยะก่อน
  (ต่อเนื่อง ~1 s) และผ่าน `PICK_COOLDOWN_MS` (60 s) จึงเริ่มชุดใหม่ได้
- **Store-and-forward (E4)**: ทุก payload ถูกเขียนลง LittleFS ก่อนส่งขึ้น cloud
  ถ้า Wi-Fi/cloud ล่มจะค้างในคิวและส่งเมื่อกลับมา
  - **15 นาทีแรกที่นับจากอัปโหลด cloud สำเร็จครั้งล่าสุด**: เก็บแถวดิบทุกแถว (ระดับวินาที)
  - **หลังจากนั้น**: รวมเป็นค่าเฉลี่ย 1 นาที นาทีละ 1 ไฟล์ (ออฟไลน์ 24 ชม.
    = ~1,440 ไฟล์ ~5.9 MB จาก 7 MB) และแถวดิบของนาทีนั้นถูกลบเมื่อรวบแล้ว
  - เพดานคิว `SPOOL_MAX_JOBS 1600` ไฟล์; เกินจะทิ้งไฟล์เก่าสุด
  - ตอนออฟไลน์งด event ประจำของ AI (ทุก 30 วิ) เหลือเฉพาะ event ตอนมีคนเข้ามาใหม่
- **E-stop**: `POST /estop` ที่ gateway ปิดพัดลมทันทีและ servo กลับมุมปลอดภัย

## payload ที่ส่งขึ้น cloud

`POST /cloud/rows` (จาก gateway, ผ่าน spool)

```json
{"ts":1767000000.5,"node_id":"NA709","seq":12,"temp":27.4,"hum":58.2,
 "gas":310,"lux":120,"hop_ms":8.4,"note":"node -> gateway"}
```

`POST /cloud/rows` (แถวของ gateway เอง — เติมค่าเซนเซอร์ของ node ล่าสุดมาด้วย)

```json
{"ts":1767000002.1,"node_id":"CB302","seq":31,"temp":27.4,"hum":58.2,
 "gas":310,"lux":120,"dist_cm":48.0,"person":1,"fan":1,"servo":112,
 "estop":0,"hop_ms":8.4,"note":"ความชื้น 78% ถึงเกณฑ์เปิด"}
```

ทุกบรรทัดมี `temp`/`hum`/`gas`/`lux` ครบชุดในตัวเอง: แถวของ node มีค่าที่วัดรอบนั้น
ส่วนแถวของ gateway เติมค่าจาก node ล่าสุดที่ยังสด (ไม่เกิน `NODE_TIMEOUT_MS`)
ถ้า node หายเกิน 10 s จะเว้นว่างไว้ ไม่ใช่เอาค่าเก่ามาใส่
และแต่ละแถวถูก POST แยก 1 คำขอ (`{"rows":[...]}` ยังรับได้ แต่เฟิร์มแวร์ไม่ใช้)

`POST /cloud/events` — `{"node_id","kind","text"}` โดย `kind` เป็น
`fan|ai|pick|estop|boot` และ cloud เป็นคนส่ง Discord ต่อ

`POST /api/pick` — `{"node_id":"CB302","label":"เสื้อยืดสีขาว"}` เมื่อมีคนเข้ามาใหม่
cloud จึงนับจำนวนครั้งและกันนับซ้ำด้วย cooldown

## ถ้า node ไม่ส่งข้อมูล (เช่น NA710 ไม่ขึ้นบน dashboard)

เช็คตามลำดับนี้ เร็วที่สุดอยู่บนสุด:

1. **ช่องวิทยุไม่ตรงกัน** — สาเหตุที่พบบ่อยที่สุด gateway ใช้ช่องของ Wi-Fi ที่ต่อ
   (ดู log `[net] WiFi connected ... (channel 6)`) แต่ node ตั้ง `NODE_CHANNEL 11`
   ตายตัว → ตั้ง `NODE_UPLOAD 1` แล้วใส่ `secrets.h` ให้ node ต่อ Wi-Fi เดียวกัน
   (node จะใช้ช่อง AP เอง) หรือแก้ `NODE_CHANNEL` ให้ตรงเลขนั้น
2. **ยังไม่ใส่ secrets.h ฝั่ง node** — เฟิร์มแวร์จะถอยไปโหมด 0 เองและพิมพ์
   `[net] ยังไม่มี Wi-Fi ใน secrets.h`
3. **ESP-NOW ยังไม่พร้อม** — gateway ต้องพิมพ์ `[espnow] ready`; node ต้องพิมพ์
   `ESP-NOW พร้อม (broadcast mode)` ไม่งั้นดู `esp_now_init` ล้มเหลว/รีสตาร์ตวน
4. **ไม่ต้องรอ gateway เลย** — ตั้ง `NODE_UPLOAD 2` ให้ node POST `/cloud/rows`
   ตรง (แก้ `CLOUD_URL` ใน `secrets.h` ให้เป็น IP เครื่อง cloud) แล้วดู Serial
   `-> cloud (WiFi)`; ตรวจว่า cloud รับด้วย `GET /api/state` หรือแท็บข้อมูลดิบ
5. **NTP/เวลาไม่เกี่ยว** — โหมด 2 ไม่ส่ง `ts` ไป cloud จะประทับเวลาด้วยนาฬิกา server
   จึงไม่ต้องกังวลว่านาฬิกา node จะเพี้ยน

## Log ที่ควรเห็น

```
[node] NODE_UPLOAD=1 (WiFi + ESP-NOW ผ่าน gateway)
[net] ต่อ Wi-Fi MyHome ...
[net] Wi-Fi OK 192.168.1.61 ช่อง 6
[node] ESP-NOW พร้อม (broadcast mode)
[NA709#12] temp=27.4 hum=58.2 gas=310 lux=120 ack rtt=8.4 ms fan=off
[net] WiFi connected 192.168.1.60 (channel 6) <- ตั้ง NODE_CHANNEL ของ node เป็น 6
[rx] NA709#12 hum=58.2 gas=310 rtt=8.4 ms retry=0
[ai] AI เห็น เสื้อยืดสีขาว (93%) x=0.62 -> servo 107 องศา (96 ms)
```
