# WearWise — ตู้เสื้อผ้าอัจฉริยะ (ของจริง แยก 4 ชั้น)

ระบบตามโจทย์ Embedded System (CEDT) Final Project 2026 — แยกเป็น 4 ชั้นที่รันแยกกันได้
เอกสารนี้เป็น **เอกสารเดียวของ root** (รวม HOWTO และสรุปแผนงานเดิมไว้แล้ว)
รายละเอียดของแต่ละชั้นอยู่ใน README ของโฟลเดอร์นั้น

```
board/            เฟิร์มแวร์ ESP32
  sensor_node/    NA709: DHT22 + MQ-135 + BH1750 + พัดลม (KY-019) → ESP-NOW
  gateway/        CB302: ESP-NOW + HC-SR04 + OV7670 → cloud/AI
        │ HTTP (Wi-Fi)
        ├──────────────► cloud/          แถวดิบ + เหตุการณ์ + นับการหยิบ
        │                    ├── Google Sheets (Apps Script / service account)
        │                    └── SQLite (โหมดสำรอง)
        │
        └──────────────► ai/             ตรวจคน + จำแนกเสื้อผ้า → x_norm
                             ▲
                             │ อ่าน /api/state
                    web_dashboard/        แสดงผล + ปุ่มหยุดฉุกเฉิน

for_test_board/   สเก็ตช์ตรวจสาย + เช็กลิสต์ (ไม่ใช่เฟิร์มแวร์)
for_test_ai/      สคริปต์ทดสอบ AI ด้วยเว็บแคม
report/           เล่มรายงาน (docx/pdf) + ใบตรวจสาย + ตารางผลวัดจริง
docs/             ต้นฉบับรายงาน (markdown/รูป/ผัง) + สคริปต์สร้างเล่ม
```

## เอกสาร 1 ไฟล์ต่อ 1 ชั้น

| โฟลเดอร์ | เอกสารเดียวของชั้นนั้น | เนื้อหา |
|---|---|---|
| `board/` | [`board/README.md`](board/README.md) | **ผังขา final + BOM + วิธีต่อ (KY-019, MT3608) + build/แก้ปัญหา** |
| `cloud/` | [`cloud/README.md`](cloud/README.md) | ตั้งค่า Sheets/SQLite, endpoint, คิวเขียน |
| `ai/` | [`ai/README.md`](ai/README.md) | ตั้งค่า service, เปิดใช้ YOLO, ความแม่น/ข้อจำกัด |
| `web_dashboard/` | [`web_dashboard/README.md`](web_dashboard/README.md) | หน้าเว็บ, proxy, E-stop, ช่วงเวลา polling |
| `for_test_board/` | [`for_test_board/README.md`](for_test_board/README.md) | วิธี build/รันสเก็ตช์ตรวจสาย + เช็กลิสต์ก่อนปิดกล่อง |
| `for_test_ai/` | [`for_test_ai/README.md`](for_test_ai/README.md) | ทดสอบ `/ai/aim` ด้วยเว็บแคม |
| `report/` | `report/README.md` (เก็บในเครื่อง ไม่ได้ขึ้น git) | เล่มรายงาน `.docx`/`.pdf`, ใบตรวจสาย, ตารางผลวัดจริง |
| `docs/` | `docs/report.md` (เก็บในเครื่อง ไม่ได้ขึ้น git) | ต้นฉบับเล่ม + รูป/ผัง + สคริปต์ `md_to_docx.py`, `docx_to_pdf.py` |

ภาพรวมของแต่ละชั้น

| โฟลเดอร์ | ภาษา | หน้าที่ |
|---|---|---|
| `board/` | C++ (Arduino) | อ่านเซนเซอร์, ESP-NOW, ตัดสิน/ขับพัดลม, กล้อง, HC-SR04, spool ข้อมูล |
| `cloud/` | Python (FastAPI) | รับแถว/เหตุการณ์, เขียน Sheets หรือ SQLite, Discord, นับการหยิบ |
| `ai/` | Python (FastAPI + OpenCV) | ตรวจจับคน (YOLO/HOG) + จำแนกเสื้อผ้า + `x_norm` |
| `web_dashboard/` | Python + HTML/JS | dashboard อ่าน cloud, ส่ง E-stop |

## อุปกรณ์ชุดสุดท้าย (สรุป)

เซนเซอร์เหมือนเดิม: **DHT22 + MQ-135 + BH1750** (node), **OV7670 + HC-SR04** (gateway)
ส่วนที่เปลี่ยนจากชุดทดลอง:

- **พัดลมใช้รีเลย์ KY-019 (5V 1 ช่อง) บน node GPIO 25** — ไม่ใช้โมดูล MOS/IRF520
- **ไฟ 5V มาจากแบต 18650 ผ่าน MT3608** (บูสต์เป็น 5.0V) แทนบอร์ดพาวเวอร์แบงก์
- ชุดที่ส่งไม่มี servo — กล้องยึดนิ่ง (โค้ดยังรองรับ servo ที่ GPIO 40 แต่ปล่อยว่าง)

ตาราง BOM ละเอียด ผังขา และ netlist อยู่ใน [`board/README.md`](board/README.md)

## วิธีรันทั้งระบบ

### 1. เตรียมเครื่องที่รัน cloud + AI + dashboard

```bash
cd cloud           && cp .env.example .env      # ไม่ตั้ง Google ก็ใช้ SQLite ได้
pip install -r requirements.txt
cd ../ai           && cp .env.example .env
pip install -r requirements.txt                 # ตัวเลือกโมเดลจริงดู ai/README.md
cd ../web_dashboard && cp .env.example .env
pip install -r requirements.txt
```

### 2. เปิด 3 บริการ (คนละเทอร์มินัล)

```bash
cd cloud           && uvicorn app:app --host 0.0.0.0 --port 8000
cd ai              && uvicorn app:app --host 0.0.0.0 --port 8001
cd web_dashboard   && uvicorn server:app --host 0.0.0.0 --port 8080
```

เปิด dashboard ที่ <http://127.0.0.1:8080>

### ทางเลือก: Docker คำสั่งเดียวจบ

```bash
docker compose up -d --build     # build ครั้งแรก ~1-3 นาที
# เปิด http://127.0.0.1:8080
docker compose logs -f cloud
docker compose down              # หยุด (ข้อมูลใน volume ยังอยู่)
docker compose down -v           # หยุด + ล้าง SQLite
```

- แต่ละ service build จาก `Dockerfile` เดียวกัน โดยส่ง `SERVICE=` เป็น build arg
- `.env` ของแต่ละโฟลเดอร์ถูกอ่านอัตโนมัติ (ถ้ามี) และ `environment:` ใน compose ชนะ `.env`
- SQLite อยู่ที่ volume `wearwise_cloud-data` → `/data/cloud.db`
- dashboard คุยกับ cloud/AI ผ่านชื่อ service (`http://cloud:8000`, `http://ai:8001`)
- `GATEWAY_URL` ยังต้องเป็น IP ของ ESP32 ในวง LAN
- image ยังไม่มี `torch`/`ultralytics` — AI จะรายงาน `backend:"hog"`

### 3. ตั้งค่าบอร์ดและอัปโหลด

1. `board/gateway/secrets.h.example` → `secrets.h` ใส่ Wi-Fi และ IP เครื่องที่รัน cloud/AI
   (ต้องเป็น IP ในวง LAN เช่น `192.168.1.50` ไม่ใช่ `127.0.0.1`)
2. ตั้ง `FAN_ON_NODE 1` ทั้ง `board/sensor_node/config.h` และ `board/gateway/config.h`
3. อัปโหลด gateway → จดช่อง Wi-Fi ที่ Serial ปริ๊นต์
4. ตั้ง `NODE_CHANNEL` ใน `board/sensor_node/config.h` ให้ตรงช่องนั้น (หรือใช้ `NODE_UPLOAD 1`)
5. อัปโหลด node

ไม่ต้องใช้ Arduino IDE ก็ได้: `pio run -c board/pio-gateway.ini` / `pio-node.ini`
(รายละเอียดใน [`board/README.md`](board/README.md))

### 4. ตรวจว่าไหลครบ

- dashboard ขึ้น "gateway ออนไลน์" และมีแถวใหม่เมื่อค่าเปลี่ยน หรืออย่างน้อยทุก 30 วินาที (deadband)
- เดินผ่านหน้า HC-SR04 → AI ตรวจจับคนแล้วนับการหยิบ และมี event `ai → pick`
- ความชื้น ≥75% หรือก๊าซ ≥450 → พัดลมเปิด + event `พัดลม`
- กดหยุดฉุกเฉิน → gateway ปิดพัดลมทันที

## เปิดอะไร ที่พอร์ตไหน

| ที่อยู่ | คืออะไร |
|---|---|
| <http://127.0.0.1:8080> | dashboard (เปิดอันนี้) |
| <http://127.0.0.1:8000/health> | cloud |
| <http://127.0.0.1:8000/api/state> | JSON รวมสำหรับ dashboard |
| <http://127.0.0.1:8001/health> | AI (บอก backend ที่ใช้) |
| `http://<IP-ESP32>/status` | สถานะ gateway (WebServer พอร์ต 80) |
| `http://<IP-ESP32>/estop` | ยิงหยุดฉุกเฉินตรงที่บอร์ด |

ลำดับที่ควรเปิด (ไม่ใช้ Docker): cloud → ai → web_dashboard → gateway → node

## เปิดไฟล์ด้วยอะไร / แก้ตรงไหน

| ไฟล์ | เปิดด้วย | หมายเหตุ |
|---|---|---|
| `.py`, `.js`, `.html`, `.css`, `.md`, `.yml`, `.env` | VS Code | — |
| `.ino`, `.h` | Arduino IDE 2.x | ต้องเปิดผ่าน **โฟลเดอร์ sketch** ไม่ใช่ไฟล์เดี่ยว |
| `.gs` | เบราว์เซอร์ → Google Sheets → Extensions → Apps Script | — |
| dashboard | เบราว์เซอร์ที่ `http://127.0.0.1:8080` | ห้ามดับเบิลคลิก `index.html` |
| `board/*/config.h` | Arduino IDE (แท็บ) | ขา, เกณฑ์, จังหวะส่ง, `FAN_ON_NODE` |
| `board/gateway/secrets.h` | VS Code | ไฟล์ลับ (gitignore) ใส่ Wi-Fi/URL/token |
| `board/common/wearwise_protocol.h` | Arduino IDE (แท็บ) | โครงแพ็กเก็ต ESP-NOW — แก้ต้องแก้ทั้งสองบอร์ด |
| `cloud/config.py`, `cloud/notify.py` | VS Code | `WARDROBE` ต้องตรงกับ `ai/garment.py`, Discord webhook |
| `cloud/apps_script.gs` | Apps Script (เบราว์เซอร์) | Deploy เป็น Web app แล้วเอา URL `/exec` ใส่ `.env` |
| `ai/detector.py`, `ai/garment.py` | VS Code | โมเดล/YOLO, กฎสี, รายการเสื้อผ้า |
| `web_dashboard/static/*` | VS Code | หน้าเว็บ, การวาดข้อมูล, poll ทุก 2 วินาที |

ไฟล์ที่ **ห้าม commit**: `.env`, `board/gateway/secrets.h`, `cloud/service-account.json`, `*.db`

## สัญญาข้อมูลระหว่างชั้น

**node → gateway (ESP-NOW, `board/common/wearwise_protocol.h`)**

```c
SensorPacket { magic, type, node_id[12], seq, uptime_ms,
               temp, hum, gas, lux, rtt_ms, retries }
AckPacket    { magic, type, node_id[12], ack_seq, fan, estop }
```

**gateway → cloud** (key ย่อ: `n/q/t/h/g/l/m/d/p/f/v/e` = `node_id/seq/temp/hum/gas/lux/hop_ms/dist_cm/person/fan/servo/estop`)

```json
POST /cloud/rows
{"ts":1767000000.5,"n":"NA709","q":12,"t":27.4,"h":58.2,"g":310,"l":120,"m":8.4}

POST /cloud/rows        (แถวของ gateway: เฉพาะค่าที่ gateway วัดเอง)
{"ts":1767000030.1,"n":"CB302","q":31,"d":48.0,"p":1,"f":1,"v":112,"e":0,"note":"..."}

POST /cloud/events
{"ts":1767000002,"node_id":"CB302","kind":"fan","text":"พัดลมเปิด: ..."}
```

**gateway → AI**

```json
POST /ai/aim
{"node_id":"CB302","image_b64":"<JPEG base64>","t_sent":1767000000.0,"approach":true}
→ {"found":true,"label":"เสื้อยืดสีขาว","confidence":0.71,"x_norm":0.62,"ai_ms":96.2}
```

gateway คำนวณมุมแนะนำจาก `x_norm` (`20 + x_norm × 140` จำกัด 20°–160°) — ชุดที่ส่งไม่มี servo จึงเก็บเป็นค่าประกอบ

**dashboard → cloud**: `GET /api/state`, `POST /api/estop`, `POST /api/reset`

## ความปลอดภัยและการตั้งค่า

- รหัส Wi-Fi อยู่ที่ `board/gateway/secrets.h` (gitignore) ไม่ฝังในโค้ดที่ commit
- `INGEST_TOKEN` ต้องตรงกัน 3 ที่: `board/gateway/secrets.h`, `cloud/.env`, `ai/.env`
- ไฟพัดลมมาจาก 5V rail (18650 → MT3608) ผ่านรีเลย์ KY-019 เท่านั้น — ไม่มีไฟบ้านในวงจร
- มี E-stop (dashboard/HTTP + ack ไปยัง node), `FAN_MAX_ON_MS` 180 s, `NODE_TIMEOUT_MS` 15 s
- ห้าม commit `.env`, `secrets.h`, `service-account.json`, `*.db`

## ลำดับงานประกอบ/ทดสอบ (สรุปแผนเดิม)

เฟส A — node
- [ ] อัปโหลด blink ผ่าน (ESP32 Dev Module)
- [ ] ตั้งราง 3V3 / GND บน breadboard วัดได้ ~3.3V
- [ ] ต่อ DHT22 + BH1750 → Serial แสดงค่าครบและนิ่ง
- [ ] ต่อ MQ-135 (VCC 5V, AO ผ่าน divider) → อุ่น 3 นาที ค่าเปลี่ยนเมื่อมีแอลกอฮอล์
- [ ] คาลิเบรต `MQ135_R0_KOHM` ในอากาศสะอาด

เฟส B — gateway + พัดลม
- [ ] อัปโหลด blink ผ่าน (ESP32S3 Dev Module, OPI PSRAM, USB CDC On Boot)
- [ ] ต่อ HC-SR04 (VCC 5V, ECHO ผ่าน divider) วัดระยะได้จริง
- [ ] ต่อ KY-019 + พัดลม (ตัดฝั่งลบ) ตามเช็กลิสต์ใน `for_test_board/README.md`
- [ ] ต่อ OV7670 แล้วรันสเก็ตช์ตรวจสาย: กล้องได้ PID/เฟรม, Wi-Fi, ESP-NOW ผ่าน
- [ ] ตั้ง MT3608 = 5.0V ก่อนต่อโหลด แล้ววัดซ้ำขณะพัดลมหมุน (≥4.8V)

เฟส C — cloud / AI / dashboard
- [ ] `GET /health` ของ cloud/AI ตอบปกติ, dashboard ขึ้นข้อมูล
- [ ] ตั้ง Discord webhook (ถ้าต้องการแจ้งเตือน)
- [ ] เปิด YOLO (ถ้าต้องการความแม่น) ตาม `ai/README.md`

เฟส D — ทดสอบและวัดผล
- [ ] เก็บ `ai_ms`/`net_ms`, อัตราแถวขึ้น cloud, พฤติกรรมตอนเน็ตหลุด (spool/backoff)
- [ ] วัดความแม่น AI กับภาพชุดทดสอบของกลุ่ม (รายงานค่าจริง ไม่ใส่ตัวเลขสมมติ)

เฟส E — ปิดงาน
- [ ] เช็กลิสต์ก่อนปิดกล่องครบ, เก็บ log/ภาพประกอบ, ซ้อมเดโม

## ตรวจรับตามเกณฑ์

| ข้อ | หลักฐานในโค้ด |
|---|---|
| M1 | `board/README.md` ผังขา: node 3 ชนิด, gateway 2 ชนิด |
| M2 | พัดลม 5V ผ่านรีเลย์ KY-019 (node GPIO 25) |
| M3 | ESP-NOW ระหว่าง node กับ gateway |
| M4 | OV7670 → `/ai/aim` → ผล AI ตัดสินการนับหยิบ |
| M5 | ทุกแถวขึ้น `/cloud/rows` → Sheets/SQLite + dashboard |
| M6 | cloud ส่ง Discord ตาม `NOTIFY_KINDS` |
| M7 | E-stop, fan max-on, node timeout, ไม่มีไฟบ้าน |
| M8 | แยกโฟลเดอร์ชัด + เอกสาร 1 ไฟล์ต่อชั้น |
| E1 | FreeRTOS 3 task (node) / 5 task (gateway: rx, control, ai, net, compact) |
| E2 | ISR ของ HC-SR04 แล้วประมวลผลใน task |
| E4 | ack/retry + LittleFS spool + batch + backoff |
| E5 | token ระหว่าง gateway ↔ cloud/AI, ไม่มี secret ใน Git |

## ล้างข้อมูล

```bash
curl -X POST 127.0.0.1:8000/api/reset
```

โหมด SQLite จะลบแถวใน `cloud/cloud.db` ด้วย ถ้าใช้ Google Sheets จริงให้ลบแถวเอง
