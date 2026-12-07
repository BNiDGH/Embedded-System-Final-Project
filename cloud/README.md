# cloud/ — รับข้อมูลและเก็บลง cloud จริง

FastAPI service รับข้อมูลจาก gateway, เก็บลง Google Sheets หรือ SQLite,
ส่งแจ้งเตือน Discord และให้ dashboard อ่านสถานะ

## ติดตั้งและรัน

```bash
cp .env.example .env
pip install -r requirements.txt
uvicorn app:app --host 0.0.0.0 --port 8000
```

ตรวจ: <http://127.0.0.1:8000/health>

## ตั้ง Google Sheets (ไม่บังคับ)

เมื่อ `CLOUD_BACKEND=auto` ระบบอ่าน `cloud/.env` ตามลำดับนี้

1. มี `GOOGLE_SCRIPT_URL` → ใช้ Apps Script Web App
2. มี `GOOGLE_SHEET_ID` และไฟล์ JSON ของ service account → ใช้ Google Sheets API
3. เว้นค่าของ Google ไว้ → ใช้ `cloud.db` (SQLite) ในเครื่อง

รีสตาร์ต cloud หลังแก้ `.env` แล้วตรวจโหมดที่ `GET /health`
โดยค่า `cloud` จะเป็น `script`, `sheets` หรือ `local`

**ทางที่ง่าย: Apps Script**

1. เปิดสเปรดชีตใหม่ → Extensions → Apps Script → วาง `apps_script.gs`
2. ใน Project Settings → Script properties ใส่ `SPREADSHEET_ID` จาก URL ของชีต และ `WEARWISE_TOKEN` เป็นค่าที่สุ่มด้วย `openssl rand -hex 32`
3. Deploy → New deployment → Web app, Execute as: Me, Who has access: Anyone
4. ใส่ URL `/exec` เป็น `GOOGLE_SCRIPT_URL` และโทเคนเดียวกันเป็น `GOOGLE_SCRIPT_TOKEN` ใน `.env`
5. แก้โค้ดสคริปต์แล้วต้อง deploy เวอร์ชันใหม่ทุกครั้ง

**ทางเลือก: service account**

1. เปิด Google Sheets API, สร้าง service account + key JSON
2. เก็บเป็น `service-account.json` (gitignore) แล้วแชร์ชีตให้อีเมล service account เป็น Editor
3. ใส่ `GOOGLE_SHEET_ID` และ `GOOGLE_SERVICE_ACCOUNT_FILE`

ถ้ารันด้วย Docker ให้เมานต์ไฟล์ JSON แบบอ่านอย่างเดียว เช่นเพิ่มค่าต่อไปนี้ในไฟล์
`compose.override.yaml` ที่รากโปรเจกต์ แล้วตั้ง `GOOGLE_SERVICE_ACCOUNT_FILE=/run/secrets/service-account.json`
ใน `cloud/.env`

```yaml
services:
  cloud:
    volumes:
      - ./cloud/service-account.json:/run/secrets/service-account.json:ro
```

ทั้งสองโหมด Google Sheets บันทึกข้อมูลดิบและเหตุการณ์ลง SQLite ก่อนส่งขึ้นชีต
เธรดเบื้องหลังจะเขียนชีตตามคิวและอ่านชีตซ้ำทุก `CLOUD_READ_TTL_S` วินาที
(ค่าเริ่มต้น 8 วินาทีหลังจบการอ่านรอบก่อน) Dashboard อ่านจากแคชล่าสุดรวมกับสำเนา SQLite
จึงแสดงข้อมูลใหม่ได้ทันทีระหว่างที่รอ Google และยังแสดงสำเนาในเครื่องได้เมื่อ Google ติดต่อไม่ได้
คิวส่งอยู่ในหน่วยความจำ เมื่อรีสตาร์ตสำเนา SQLite ยังอยู่ ส่วนงานในคิวจะหมดไป

## API

| method | path | ใช้โดย | หมายเหตุ |
|---|---|---|---|
| POST | `/cloud/rows` | gateway | ทีละแถวหรือ `{"rows":[...]}`; รับ key ย่อจากเฟิร์มแวร์ (`t`=temp, `h`=hum, `n`=node_id, ...) แล้วแปลงเป็นชื่อเต็มให้ |
| POST | `/cloud/events` | gateway | ส่ง Discord ถ้า `kind` อยู่ใน `NOTIFY_KINDS` |
| POST | `/api/pick` | gateway | นับครั้งหยิบ — gateway ส่ง 1 ครั้งต่อชุดจับภาพ 20 s; cloud กันซ้ำอีกชั้นด้วย `PICK_COOLDOWN_S` และบันทึก event `kind=pick` (text = ชื่อชุด) เมื่อนับจริง |
| GET | `/api/state` | dashboard | ข้อมูลรวม + รายชื่อบอร์ด + ยอดเสื้อผ้า |
| GET | `/api/rows-per-minute` | dashboard | จำนวนแถวดิบที่รับเข้าต่อนาที (กราฟหน้า cloud) |
| POST | `/api/estop` | dashboard | ส่งต่อไปยัง `GATEWAY_URL/estop` |
| POST | `/api/reset` | dashboard | ล้างยอด; โหมด SQLite ล้างแถวด้วย |

`POST /cloud/rows`, `POST /cloud/events` และ `POST /api/pick` ตรวจ `X-Auth-Token` เมื่อตั้ง
`INGEST_TOKEN` — ส่วน `GET /api/state`, `GET /api/rows-per-minute`, `POST /api/estop`
และ `POST /api/reset` ไม่ตรวจ token (ออกแบบให้ใช้ในวง LAN เท่านั้น)

## จำนวนครั้งที่หยิบ

gateway ส่ง `/api/pick` 1 ครั้งต่อ 1 ชุดจับภาพ (กล้องรัน 20 วินาทีแล้วสรุปป้ายที่เจอบ่อยที่สุด)
หลังจากนั้นต้องพ้นระยะและเว้นอย่างน้อย 60 วินาทีจึงเริ่มชุดใหม่; cloud
ยังกันนับซ้ำอีกชั้นด้วย cooldown 5 วินาทีต่อ node ยอดเก็บในตาราง `wardrobe`
(ชื่อต้องตรงกับ `ai/garment.py` ถ้า AI คืนชื่อใหม่ cloud จะเพิ่มแถวให้เอง)

## ไฟล์

- `app.py` — HTTP API
- `store.py` — ชั้นเก็บข้อมูล (Apps Script / service account / SQLite)
- `notify.py` — Discord
- `apps_script.gs` — โค้ดฝั่ง Google Apps Script
