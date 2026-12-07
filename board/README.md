# board/ — เฟิร์มแวร์ ESP32 + ผังขา/อุปกรณ์ชุดสุดท้าย

เอกสารนี้เป็น **เอกสารเดียวของชั้น `board/`** รวมผังขา อุปกรณ์ที่ใช้ วิธีต่อ วิธี build
และการแก้ปัญหาไว้ในที่เดียว (เดิมแยกเป็น `PINMAP.md` และ `FAN_WIRING.md`)

ชุดสุดท้าย (final build) ต่างจากชุดทดลองเดิม 2 จุด

1. **พัดลมใช้รีเลย์ KY-019** บนบอร์ด node (GPIO 25) — **ไม่ใช้โมดูล MOS/IRF520 แล้ว**
2. **ไฟ 5V มาจากแบต 18650 ผ่าน MT3608** (บูสต์เป็น 5.0V) แทนบอร์ดพาวเวอร์แบงก์

เซนเซอร์เหมือนเดิมทุกตัว: DHT22 + MQ-135 + BH1750 บน node, OV7670 + HC-SR04 บน gateway

```
18650 (protected) ──► MT3608 (VIN) ──► 5.0V rail ──┬─ KY-019 `+` + คอยล์
                    ตั้ง VOUT = 5.0V               ├─ พัดลม 5V (สายแดง)
                                                   ├─ MQ-135 VCC (node)
                                                   ├─ HC-SR04 VCC (gateway)
                                                   └─ servo V+ (ถ้าติดตั้ง)
        GND ร่วมทุกจุด: MT3608 VOUT− = ESP32 GND = รีเลย์ `−`/COM = GND เซนเซอร์
```

---

## 1. อุปกรณ์ที่ใช้ (BOM)

| # | อุปกรณ์ | รุ่น/รหัส | จำนวน | อยู่บอร์ด | หน้าที่ |
|---|---|---|---|---|---|
| 1 | ESP32-S3 N16R8 DevKitC-1 | CB302 | 1 | gateway | ESP-NOW RX, HC-SR04, กล้อง, ขึ้น cloud |
| 2 | ESP32 NodeMCU Type-C CH9102X | NA709 | 1 | node | อ่านเซนเซอร์ 3 ตัว, ตัดสิน/ขับพัดลม |
| 3 | OV7670 (ไม่มี FIFO) | AA145 | 1 | gateway | ภาพให้ AI หาเสื้อผ้า |
| 4 | HC-SR04 (4 ขา) | AB043 | 1 | gateway | วัดระยะ/จับคนหน้าตู้ |
| 5 | DHT22 (โมดูล) | AB205 | 1 | node | อุณหภูมิ + ความชื้น |
| 6 | MQ-135 | — | 1 | node | ก๊าซ/คุณภาพอากาศ |
| 7 | BH1750 GY-302 | NB118 | 1 | node | ความสว่าง (lux) |
| 8 | **รีเลย์ KY-019 (5V 1 ช่อง)** | — | 1 | node | สวิตช์เปิด/ปิดพัดลม (แทน MOS) |
| 9 | พัดลม 5V 5010 (2 สาย) | — | 1 | node | ระบายความชื้น/ก๊าซ |
| 10 | **MT3608 boost converter** | — | 1 | ระบบไฟ | บูสต์แบต 3.7–4.2V → 5.0V |
| 11 | แบต 18650 (protected) + ถือแบต/BMS | — | 1–2 | ระบบไฟ | ต้นทางไฟ |
| 12 | Breadboard 400 จุด | AA069 | 2 | ทั้งสอง | วางวงจร |
| 13 | สายไฟสายเดี่ยว / jumper | — | — | ทั้งสอง | ต่อวงจร |
| 14 | R 10 kΩ | — | 4 (+1) | ทั้งสอง | divider ECHO, divider AO, pull-up DHT22 (ถ้าเซนเซอร์เปล่า) |
| 15 | R 220–330 Ω | — | 2 | ทั้งสอง | อนุกรม LED |
| 16 | LED 5 mm | — | 2 | ทั้งสอง | สถานะ (node ใช้ LED บนบอร์ดก็ได้) |
| 17 | Servo SG90/MG90S (ไม่บังคับ) | — | 0–1 | gateway | หมุนกล้องตาม `x_norm` (ถ้าไม่มี ปล่อย GPIO 40 ว่าง) |
| 18 | C 470–1000 µF (ไม่บังคับ) | — | 1 | 5V rail | กันไฟตกตอนพัดลมออกตัว |

> ไม่มีในชุด: ปุ่ม E-stop ทางกายภาพ (ใช้ปุ่มบน dashboard / `POST /estop`),
> PIR (ตัดออกจาก M1 — ใช้ 5 ชนิดที่มี)

---

## 2. ผังขา gateway CB302 (ESP32-S3 N16R8)

### 2.1 กล่อง OV7670 (18 ขา) — ต่อไว้แล้ว ห้ามแก้

| ขา OV7670 | ต่อไปที่ | หมายเหตุ |
|---|---|---|
| 3.3V | **3V3** ของบอร์ด | ห้ามใช้ 5V เด็ดขาด |
| GND | GND | |
| SIOD (SDA) | **GPIO 4** | SCCB data |
| SIOC (SCL) | **GPIO 5** | SCCB clock |
| XCLK | **GPIO 15** | สายสั้น |
| PCLK | **GPIO 13** | สายสั้น |
| VSYNC | **GPIO 6** | สายสั้น |
| HREF | **GPIO 7** | สายสั้น |
| D0–D7 | **GPIO 11, 9, 8, 10, 12, 18, 17, 16** | ตามลำดับ |
| RESET | **3V3** (ตรึง HIGH) | `CAM_PIN_RESET = -1` |
| PWDN | **GND** (ตรึง LOW) | `CAM_PIN_PWDN = -1` |

### 2.2 HC-SR04 — ต้องมี divider ที่ ECHO

| ขา HC-SR04 | ต่อไปที่ |
|---|---|
| VCC | **5V rail (MT3608 VOUT+)** |
| GND | GND |
| TRIG | **GPIO 14** |
| ECHO | **R1 10k → GPIO 21**, R2 10k → GND (แรงดันเข้าขา ≈ 2.5V) |

### 2.3 Servo (ถ้าติดตั้ง — ไม่บังคับ)

| สาย | ต่อไปที่ |
|---|---|
| Signal | **GPIO 40** (`SERVO_PIN`) |
| V+ | **5V rail** (ห้ามใช้ 3V3 ของบอร์ด) |
| GND | GND ร่วม |

ถ้าไม่มี servo: ไม่ต้องต่ออะไร ปล่อย GPIO 40 ว่าง (โค้ดยังรันได้ `servo.write` ไม่มีผล)

### 2.4 LED สถานะ

GPIO 2 ผ่าน R 220–330 Ω ไป GND

| รูปแบบการกะพริบ | ความหมาย |
|---|---|
| ติด 100 ms / ดับ 300 ms | ยังต่อ Wi-Fi ไม่ได้ |
| กะพริบสั้น 3 ครั้งซ้ำทุก 2 วินาที | Wi-Fi ได้ แต่ `esp_now_init()` ล้มเหลว |
| สั้น 50 ms ทุก 2 วินาที | ปกติ |

### 2.5 สรุปขา gateway ที่ใช้จริง

| หน้าที่ | GPIO |
|---|---|
| OV7670 | 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 15, 16, 17, 18 |
| HC-SR04 TRIG / ECHO | 14 / 21 (ผ่าน divider) |
| Servo (ถ้ามี) | 40 |
| LED สถานะ | 2 |
| RGB ตรึง LOW หลัง `esp_camera_init` | 38, 48 |
| รีเลย์พัดลม (เฉพาะโหมด `FAN_ON_NODE 0`, ไม่ใช้ในชุดนี้) | 47 |

**ห้ามใช้บน ESP32-S3:** 26–32 (flash), 33–37 (PSRAM octal), 19–20 (USB), 0/3/45/46 (strapping),
43–44 (UART0) — และ S3 **ไม่มี** GPIO 22–25

---

## 3. ผังขา sensor node NA709 (ESP32 Dev Module)

### 3.1 DHT22

| ขา | ต่อไปที่ |
|---|---|
| VCC | 3V3 |
| DATA | **GPIO 4** + R 10k ดึงขึ้นไป 3V3 (ถ้าเป็นเซนเซอร์เปล่า) |
| GND | GND |

### 3.2 MQ-135 — ต้องมี divider ที่ AO

| ขา | ต่อไปที่ |
|---|---|
| VCC | **5V rail** (ฮีตเตอร์ ~150 mA — 3.3V อ่านไม่ได้) |
| GND | GND |
| AO | **R1 10k → GPIO 34**, R2 10k → GND (แรงดันเข้าขา ≈ 2.5V) |
| DO | ไม่ต่อ |

`MQ135_DIVIDER = 2.0` ใน `config.h` ต้องตรงกับ R ที่ใส่จริง (10k+10k)
GPIO 34 เป็น input-only และเป็น ADC1 จึงอ่านได้ขณะ Wi-Fi/ESP-NOW เปิด

### 3.3 BH1750 / GY-302

| ขา | ต่อไปที่ |
|---|---|
| VCC | 3V3 |
| GND | GND |
| SDA | **GPIO 21** |
| SCL | **GPIO 22** |
| ADDR | **GND** (= 0x23) |

### 3.4 พัดลม + รีเลย์ KY-019 (GPIO 25) — ชุดสุดท้าย

ต่อแบบ **ตัดฝั่งลบ** ด้วยรีเลย์ (ไม่ใช้โมดูล MOS)

```
5V rail (MT3608 VOUT+) ──┬── สายแดง พัดลม
                         └── `+` (ขากลาง) KY-019

GND (MT3608 VOUT−) ──────┬── `−` KY-019
                         ├── `COM` (สกรู) KY-019
                         └── GND ของ ESP32 node   (จุดร่วมเดียว)

สายดำ พัดลม ─────────────── `NO` (สกรู) KY-019      ← ตัดฝั่งลบ
GPIO 25 ─────────────────── `S` KY-019             ← HIGH = พัดลมติด
```

| ขา KY-019 | ต่อไปที่ | หมายเหตุ |
|---|---|---|
| `S` | **GPIO 25** | active HIGH (`FAN_ACTIVE_LEVEL HIGH`) |
| `+` (ขากลาง) | **5V rail** | คอยล์ ~71 mA — ห้ามเลี้ยงจาก 3V3 |
| `−` | **GND ร่วม** | |
| `COM` | **GND** | ขาลบของแหล่งจ่าย |
| `NO` | **สายดำพัดลม** | `NC` ปล่อยว่าง |

- **ไม่ต้องมีไดโอด 1N4007** — KY-019 มีไดโอดกันไฟย้อนในบอร์ดแล้ว
- **ห้ามสลับ `S` กับ `+`** (ขากลางเป็น 5V ถ้าเอา GPIO ต่อจะพัง)
- ตรวจทิศทางก่อนอัปโหลด: แตะ `S` ที่ 3V3 → ต้องมีเสียงคลิก; ถ้าคลิกตอนแตะ GND
  = active LOW → แก้ `FAN_ACTIVE_LEVEL` เป็น `LOW`
- **ไม่ใช้โมดูล IRF520/MOS**: MOSFET standard-level ที่เกต 3.3V จะค้างกึ่งเปิด
  (พัดลมไม่หมุน/ร้อน) — ชุดนี้จึงใช้รีเลย์เท่านั้น

### 3.5 สรุปขา node ที่ใช้จริง

| หน้าที่ | GPIO |
|---|---|
| DHT22 DATA | 4 |
| MQ-135 AO (ผ่าน divider) | 34 |
| BH1750 SDA / SCL | 21 / 22 |
| รีเลย์ KY-019 `S` | 25 |
| LED สถานะ | 2 |

LED สถานะ (GPIO 2) กระพริบสลับทุก 1 วินาที และเร็วขึ้นเป็นทุก 200 ms ขณะที่ ack
จาก gateway บอกว่าหยุดฉุกเฉินอยู่ — ไม่ได้ใช้บอกสถานะ Wi-Fi (จุดนี้ gateway เป็นคนบอก)

**ห้ามใช้บน ESP32:** 6–11 (SPI flash), 34–39 เป็น input-only, 0/12/15 (strapping), 1/3 (UART0)

---

## 4. ระบบไฟ: 18650 → MT3608 → 5V rail

### 4.1 ต่อ MT3608 (ทำก่อนต่อโหลดทุกตัว)

| ขา MT3608 | ต่อไปที่ |
|---|---|
| VIN+ | **B+ ของถ่าน 18650** (ผ่าน BMS/protected cell) |
| VIN− | **B− / GND** |
| VOUT+ | **5V rail** (จุดจ่าย 5V ทั้งระบบ) |
| VOUT− | **GND ร่วม** |

ขั้นตอนตั้งค่า

1. ต่อ **เฉพาะแบตเข้า VIN** ยังไม่ต้องต่อโหลดใด ๆ
2. วัด VOUT+ ↔ VOUT− ด้วยมัลติมิเตอร์ แล้วหมุน trimpot ให้ได้ **5.0V (4.9–5.1V)**
3. ตัดไฟ → ต่อโหลด (รีเลย์/พัดลม/เซนเซอร์) → จ่ายไฟใหม่ → วัดซ้ำต้องยัง ≥4.8V
4. ถ้าพัดลมออกตัวแล้วแรงดันตก/บอร์ดรีเซ็ต → เพิ่ม C 470–1000 µF คร่อม VOUT±

### 4.2 กระแสโดยประมาณ

| โหลด | กระแส |
|---|---|
| MQ-135 (ตลอดเวลา) | ~150 mA |
| พัดลม 5010 ตอนหมุน | 100–300 mA |
| คอยล์ KY-019 ตอนเปิด | ~71 mA |
| HC-SR04 | ~15 mA |
| ESP32-S3 (peak ตอนส่ง Wi-Fi) | ~250–500 mA |
| ESP32 node | ~120–240 mA |

รวม peak ราว **0.8–1.2 A ที่ 5V** → MT3608 (จ่ายได้ ~2A) รับได้ แต่ควรใช้พัดลมเล็ก
และอย่าต่อ servo หนักพร้อมกัน ถ้าใช้ servo ให้จ่ายแยกหรือเพิ่ม C ที่ราง

### 4.3 กฎความปลอดภัยของไฟ

1. `B±` ต่อ **แบตเท่านั้น** — ห้ามป้อน `B±` เข้า ESP32/เซนเซอร์
2. **ห้ามต่อ 5V เข้า `3V3`** ของ ESP32 และไม่ควรจ่าย 5V เข้าขา `5V/VIN` พร้อมต่อ USB
3. GND ทุกแหล่ง (MT3608, ESP32 2 บอร์ด, รีเลย์, เซนเซอร์) **ต้องถึงกัน**
4. 18650 ต้องเป็นแบบ **protected** และไม่ชาร์จทิ้งไว้ไม่มีคนดู
5. ไม่มีไฟบ้าน (220V) ในวงจรนี้ — พัดลม 5V ผ่านรีเลย์เท่านั้น (M7)
6. ถ้าต้องการ E-stop ทางกายภาพ ให้ตัดไฟที่ 5V rail ด้วยสวิตช์ 2 ขั้ว (แยกจากปุ่มบน dashboard)

---

## 5. Netlist รวม (ทุกเส้น)

### Gateway CB302

| อุปกรณ์ | ขาอุปกรณ์ | ปลายทาง |
|---|---|---|
| OV7670 | 3.3V, GND | 3V3, GND |
| OV7670 | SIOD, SIOC | GPIO 4, GPIO 5 |
| OV7670 | XCLK, PCLK | GPIO 15, GPIO 13 |
| OV7670 | VSYNC, HREF | GPIO 6, GPIO 7 |
| OV7670 | D0–D7 | GPIO 11, 9, 8, 10, 12, 18, 17, 16 |
| OV7670 | RESET, PWDN | 3V3, GND |
| HC-SR04 | VCC, GND | 5V rail, GND |
| HC-SR04 | TRIG | GPIO 14 |
| HC-SR04 | ECHO | R1 10k → GPIO 21, R2 10k → GND |
| LED | + / − | R 330 → GPIO 2 / GND |
| Servo (ถ้ามี) | V+, GND, Signal | 5V rail, GND, GPIO 40 |

### Sensor node NA709

| อุปกรณ์ | ขาอุปกรณ์ | ปลายทาง |
|---|---|---|
| DHT22 | VCC, GND | 3V3, GND |
| DHT22 | DATA | GPIO 4 + R 10k → 3V3 |
| BH1750 | VCC, GND, ADDR | 3V3, GND, GND |
| BH1750 | SDA, SCL | GPIO 21, GPIO 22 |
| MQ-135 | VCC, GND | 5V rail, GND |
| MQ-135 | AO | R1 10k → GPIO 34, R2 10k → GND |
| MQ-135 | DO | ไม่ต่อ |
| KY-019 | `S`, `+`, `−` | GPIO 25, 5V rail, GND |
| KY-019 | `COM`, `NO` | GND, สายดำพัดลม |
| พัดลม | สายแดง / สายดำ | 5V rail / `NO` ของ KY-019 |
| LED | + / − | R 330 → GPIO 2 / GND |

---

## 6. ค่าในโค้ดที่ต้องตรงกับสายจริง

| ค่า | ไฟล์ | ตั้งเป็น |
|---|---|---|
| `FAN_ON_NODE` | `sensor_node/config.h` **และ** `gateway/config.h` | **1** (พัดลมบน node) |
| `FAN_PIN` / `FAN_ACTIVE_LEVEL` | `sensor_node/config.h` | 25 / `HIGH` (KY-019) |
| `RELAY_ACTIVE_LEVEL`, `FAN_RELAY_PIN` | `gateway/config.h` | ใช้เฉพาะเมื่อ `FAN_ON_NODE 0` (ไม่ใช้ในชุดนี้) |
| `NODE_CHANNEL` | `sensor_node/config.h` | ให้ตรงช่อง Wi-Fi ของ gateway (หรือ `NODE_UPLOAD 1`) |
| `MQ135_DIVIDER` | `sensor_node/config.h` | 2.0 (divider 10k+10k) |
| `MQ135_R0_KOHM` | `sensor_node/config.h` | ค่าหลังคาลิเบรตในอากาศสะอาด |
| `WEARWISE_CAMERA` | `gateway/config.h` | 1 (หรือ 0 ถ้าไม่ใช้กล้อง) |
| `SERVO_PIN` | `gateway/config.h` | 40 (ปล่อยว่างได้ถ้าไม่มี servo) |
| `WIFI_SSID/PASS`, `CLOUD_URL`, `AI_URL`, `API_TOKEN` | `gateway/secrets.h` (gitignore) | คัดลอกจาก `gateway/secrets.h.example` ตามเครื่องที่รัน cloud/AI |
| `WIFI_SSID/PASS`, `CLOUD_URL`, `API_TOKEN` | `sensor_node/secrets.h` (gitignore) | คัดลอกจาก `sensor_node/secrets.h.example` — ใช้เมื่อ `NODE_UPLOAD` ≠ 0 · node ไม่มี `AI_URL` (ไม่ยิง AI) |

---

## 7. Build / อัปโหลด

### Arduino IDE

| บอร์ด | เลือกบอร์ด | หมายเหตุ |
|---|---|---|
| gateway | **ESP32S3 Dev Module** | PSRAM: OPI PSRAM, เปิด USB CDC On Boot, Partition ตามต้องการ |
| node | **ESP32 Dev Module** | |

ไลบรารี: gateway = ArduinoJson 6.x, ESP32Servo, esp32-camera; node = DHT sensor library +
Adafruit Unified Sensor, BH1750, **ArduinoJson 6.x** (ใช้ในโหมด `NODE_UPLOAD 2` ที่ POST
แถวขึ้น cloud เอง)

### PlatformIO (ไม่ต้องใช้ Arduino IDE)

```bash
cd board
pio run -c pio-gateway.ini -e gateway_fan             # คอมไพล์ gateway (ชุดสุดท้าย)
pio run -c pio-node.ini    -e node_fan                # คอมไพล์ node (ชุดสุดท้าย)
pio run -c pio-gateway.ini -e gateway_fan -t upload   # อัปโหลด (ต้องมี secrets.h)
pio run -c pio-node.ini    -e node_fan    -t upload
pio device monitor -b 115200
```

แต่ละไฟล์ `.ini` มี 2 env (`gateway`/`gateway_fan`, `node`/`node_fan`) จึง**ต้องระบุ `-e`
ทุกครั้ง** — ถ้าไม่ระบุ PlatformIO จะคอมไพล์ทั้งสอง env และ `-t upload` จะอัปโหลดทั้งคู่
env ที่ไม่มี `_fan` คือเวอร์ชัน 1 (พัดลมบน gateway GPIO 47) · `pio device monitor` ไม่รับ `-c`
(ต่างจาก `pio run`)

ลำดับอัปโหลด: **gateway ก่อน** → จดช่อง Wi-Fi ที่ Serial ปริ๊นต์ → ใส่ `NODE_CHANNEL`
ของ node (ข้ามได้ถ้าใช้ `NODE_UPLOAD 1` ซึ่งเป็นค่าเริ่มต้น) → อัปโหลด node

สเก็ตช์ตรวจสาย (ไม่ใช่เฟิร์มแวร์จริง) อยู่ใน [`../for_test_board/`](../for_test_board/README.md)

---

## 8. เช็กลิสต์ก่อนจ่ายไฟ

> ใบตรวจแบบติ๊กได้ (ใช้ตอนต่อบอร์ดจริง ไล่ทีละขั้น + ตารางวัดไฟ):
> [`wiring_checklist.md`](wiring_checklist.md)

1. กล้องใช้ **3.3V**, HC-SR04 / MQ-135 / KY-019 / พัดลม ใช้ **5V rail** — อย่าสลับ
2. ECHO (GPIO 21) และ AO (GPIO 34) ผ่าน divider 10k+10k แล้วเท่านั้น
3. GND ของ MT3608, ESP32 ทั้งสอง, รีเลย์, เซนเซอร์ ต่อถึงกันหมด
4. MT3608 ตั้ง VOUT = 5.0V **ก่อน** ต่อโหลด
5. `S` ของ KY-019 ต่อ GPIO 25 ไม่ใช่ขากลาง (`+`)
6. `FAN_ON_NODE 1` ตรงกันทั้งสอง `config.h`
7. ไม่มีสาย 5V แตะขา `3V3`
8. วัด `5V rail` ขณะพัดลมหมุน ต้อง ≥4.8V

---

## 9. อาการที่พบบ่อย

| อาการ | สาเหตุ/วิธีแก้ |
|---|---|
| node ส่งข้อมูลไม่ถึง gateway | ช่องวิทยุไม่ตรง: gateway ใช้ช่องของ AP — ตั้ง `NODE_UPLOAD 1` + ใส่ `secrets.h` หรือแก้ `NODE_CHANNEL` ให้ตรง log `[net] WiFi connected ... (channel N)` |
| gateway ไม่ขึ้น `[espnow] ready` | `esp_now_init()` ล้มเหลว — ตรวจ Wi-Fi เปิดอยู่ และบอร์ดรับ 2.4GHz |
| กล้อง init ไม่ผ่าน `0x105/0x106` | XCLK ต้อง 10 MHz เปิดเองด้วย LEDC + `pin_xclk = -1` (โค้ดตั้งไว้แล้ว) — ตรวจสาย SIOD/SIOC/XCLK/3V3 |
| พัดลมไม่หมุนแต่รีเลย์คลิก | สายดำ/แดงสลับ หรือ `NO`–`COM` ต่อผิดฝั่ง (ใช้ `NO` ไม่ใช่ `NC`) |
| รีเลย์ไม่คลิก | `S` ไม่ได้อยู่ GPIO 25 / โมดูล active LOW (แก้ `FAN_ACTIVE_LEVEL`) / คอยล์ไม่ได้ 5V |
| node รีเซ็ตตอนพัดลมออกตัว | 5V ตก — เพิ่ม C 470–1000 µF คร่อม 5V rail หรือใช้แบตที่จ่ายกระแสได้มากกว่า |
| MQ-135 ได้ค่าน้อยมาก | ฮีตเตอร์ยังไม่อุ่น (`MQ135_WARMUP_MS` 180 s) หรือจ่าย 3.3V แทน 5V |
| ค่า ppm เพี้ยนทั้งช่วง | `MQ135_DIVIDER` ไม่ตรงกับ R จริง หรือ `R0` ยังไม่คาลิเบรต |
| ข้อมูลไม่ขึ้น cloud | ดู log `[net] ... ถอยหลัง N ms` (backoff) — cloud/Wi-Fi ล่ม ข้อมูลยังอยู่ใน spool และส่งเองเมื่อกลับมา |
| dashboard ขึ้น offline ทั้งที่ทำงาน | heartbeat ใหม่ = node 60 s / gateway 30 s — ต้องตั้ง `ONLINE_WINDOW_S=90` ใน `cloud/.env` |

---

## 10. พัดลม: ทำไมเปลี่ยนจาก MOS มาเป็น KY-019

โมดูล IRF520/MOS ที่พบบ่อยในชุด DIY เป็น MOSFET **standard-level** (`V_GS(th)` 2–4V,
`R_DS(on)` การันตีที่ 10V) เมื่อขับเกตด้วย 3.3V จึงค้างกึ่งเปิด → พัดลมไม่หมุน/หมุนช้า
และ MOSFET ร้อนจนเสียหาย แก้ด้วย pull-up ไม่ได้เพราะในโมดูลมี R 10k จากเกตลง GND อยู่

**KY-019 (รีเลย์ 5V 1 ช่อง)** ใช้คอยล์ตัดต่อหน้าสัมผัส จึงไม่สนใจระดับแรงดันเกต
และมีไดโอดกันไฟย้อนในบอร์ดแล้ว — ใช้กับ ESP32 3.3V ได้ตรง ๆ (`S` = GPIO 25)
ราคาถูกกว่าและทนกว่าในงานนี้ ข้อแลกเปลี่ยนคือมีเสียงคลิก ไม่เหมาะกับ PWM
(งานนี้เปิด/ปิดอย่างเดียวอยู่แล้ว)
