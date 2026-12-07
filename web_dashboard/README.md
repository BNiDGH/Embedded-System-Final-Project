# web_dashboard/ — dashboard สำหรับผู้ใช้

หน้าเว็บแสดงข้อมูลจาก cloud (UI ชุดล่าสุดจาก `main`)
เซิร์ฟเวอร์นี้ทำหน้าที่เสิร์ฟไฟล์ static และ proxy ไปยัง cloud/AI
(เบราว์เซอร์จึงไม่ต้องรู้ IP ของอุปกรณ์ในวง LAN)

> UI ปัจจุบันอ่านข้อมูลผ่าน `GET /api/summary` และ**ไม่มีปุ่มหยุดฉุกเฉินบนหน้าเว็บแล้ว**
> — ยังเรียกได้ทาง `POST /api/estop` หรือปุ่มในแผง `popup_watch.py`
> สัญญาข้อมูลที่ส่งให้ UI อยู่ใน [`static/README.md`](static/README.md)

## รัน

```bash
cp .env.example .env
pip install -r requirements.txt
uvicorn server:app --host 0.0.0.0 --port 8080
```

เปิด <http://127.0.0.1:8080>

## popup แจ้งเตือน + แผงควบคุม (ใช้ตอนยังไม่มีรีเลย์)

`popup_watch.py` ทำให้ **การแจ้งเตือนทำหน้าที่แทนการสั่งพัดลม**: ดึง `/api/state` จาก cloud
ผ่าน WiFi ทุก 10 วินาที แล้วเด้งหน้าต่างทุก **1 นาที** เมื่อมีเรื่องต้องรู้
ในหน้าต่างเดียวกันมีปุ่ม **หยุดฉุกเฉิน / ปลดล็อก** (ส่ง `POST /api/estop` ไป cloud) และ
ส่งข้อความเข้า **Discord / LINE** ด้วย เพื่อให้เห็นบนมือถือเมื่อไม่ได้อยู่หน้าเครื่อง

```bash
python popup_watch.py                 # ใช้ CLOUD_URL จาก .env
python popup_watch.py --test          # ดูหน้าตา popup
python popup_watch.py --once          # พิมพ์ผลครั้งเดียว (ไว้ตรวจสาย)
python popup_watch.py --cloud http://192.168.1.50:8000 --every 60
```

| เงื่อนไข | ข้อความ |
|---|---|
| ความชื้น ≥ `hum_on` หรือก๊าซ ≥ `gas_on` | "ถึงเกณฑ์เปิดพัดลม" (แทนการเปิดพัดลม) |
| node / gateway ข้อมูลเก่าเกิน `ONLINE_WINDOW_S` | "ขาดการติดต่อ" + อายุข้อมูล |
| `estop` = 1 | "หยุดฉุกเฉินทำงานอยู่" |
| ต่อ cloud ไม่ได้ | URL + สิ่งที่ต้องตรวจ (cloud รันอยู่ / IP / วง WiFi) |

ใช้ `tkinter` กับ `urllib` จาก Python มาตรฐาน — **ไม่ต้องติดตั้งเพิ่ม** มีปุ่ม "เงียบ 10 นาที"
กันเสียง/หน้าต่างเด้งกวนตอนเดโม และใช้หน้าต่างเดียวซ้ำ (ไม่ซ้อนกัน)

### ส่งเข้าโทรศัพท์

ใส่ค่าใน `web_dashboard/.env` (หรือส่งเป็น flag)

```bash
# Discord (ใช้ DISCORD_WEBHOOK_URL ตัวเดียวกับ cloud/)
DISCORD_WEBHOOK_URL=https://discord.com/api/webhooks/...

# LINE — ใช้ Messaging API (LINE Notify ปิดบริการแล้ว)
LINE_CHANNEL_ACCESS_TOKEN=...     # Channel access token (long-lived)
LINE_TO=Uxxxxxxxxxxxxxxxx          # userId หรือ groupId ที่ bot อยู่

# ส่งซ้ำเรื่องเดิมทุกกี่วินาที (กันสแปม) ค่าเริ่มต้น 300
PUSH_EVERY_S=300
```

```bash
python popup_watch.py --webhook https://discord.com/api/webhooks/...
python popup_watch.py --line-token ... --line-to Uxxx
python popup_watch.py --no-push          # ปิดการส่งทั้งหมด
```

ส่งเมื่อ **รายการแจ้งเตือนเปลี่ยน** หรือ **ครบ `PUSH_EVERY_S`** เท่านั้น (ไม่ยิงทุกนาทีซ้ำ ๆ)
— หมายเหตุ: ถ้าอยากให้แจ้งเตือนถึงมือถือแม้ **ปิดคอม** ใช้ทางของ cloud:
gateway ส่ง `POST /cloud/events` → `cloud/notify.py` ยิง Discord ตาม `NOTIFY_KINDS`

## ดูว่าบอร์ดไหนต่อ Wi-Fi อยู่ (`board_watch.py`)

หน้าต่างเล็ก ๆ ที่บอกว่ามีบอร์ดไหนส่งข้อมูลเข้ามาแล้วบ้าง (node + gateway)
ถ้ายังไม่มีบอร์ดไหนออนไลน์ จะเด้งป๊อปเตือนพร้อมเสียง และบอกว่าบอร์ดไหนเงียบไปนานเท่าไร

```bash
python board_watch.py                 # หน้าต่างอัปเดตทุก 3 วิ
python board_watch.py --once          # พิมพ์ครั้งเดียว (exit 1 ถ้าไม่มีบอร์ดออนไลน์)
python board_watch.py --no-popup      # ไม่เด้งกล่อง แค่หัวเรื่องสีแดง
python board_watch.py --always-on-top --alert-every 30
```

เปิดพร้อมทั้งระบบได้ด้วย `python run.py --status` (มี `--panel` เพิ่มแผง E-stop)

## ค่าที่ตั้งได้

| ตัวแปร | ค่าเริ่มต้น | ความหมาย |
|---|---|---|
| `CLOUD_URL` | `http://127.0.0.1:8000` | cloud API |
| `AI_URL` | `http://127.0.0.1:8001` | ใช้อ่าน `/health` มาแสดงว่าใช้โมเดลอะไร |
| `DASHBOARD_TIMEOUT_S` | `5` | เวลารอ cloud ต่อคำขอ |
| `INGEST_TOKEN` | ว่าง | แนบ `X-Auth-Token` เวลาเรียก `/api/estop` และ `/api/reset` |

## หน้าจอ

มี 6 หน้า สลับด้วยเมนูในหน้าเดียว (sidebar) — จำสถานะไว้ในหน่วยความจำ ไม่ใช้ hash ของ URL

1. **Overview** — ชุดในตู้, จำนวนครั้งที่หยิบ, จำนวน node, alerts + การ์ดเซนเซอร์
   ค่าล่าสุด (อุณหภูมิ/ความชื้น/แสง/ก๊าซ/ระยะ), กราฟใช้ต่อหมวด, การตรวจจับล่าสุด
2. **Wardrobe** — ค้นหาชื่อชุด + กรองตามหมวด (การ์ดพร้อมจำนวนครั้ง)
3. **Outfits** — จับคู่เสื้อ/กางเกง-กระโปรงเองจากรายการในตู้ (ไม่มี AI แนะนำ)
4. **Usage** — แท่งรวมต่อหมวด + ประวัติการตรวจจับ (บันทึกเป็น event ฝั่ง cloud)
5. **Sensors** — เลือก node แล้วดูการ์ดค่าและตารางแถวดิบ 15 แถวล่าสุด
6. **Alerts** — รายการแจ้งเตือนจาก event ชนิด `estop`/`gas`/`humidity`

หน้าดึง `GET /api/summary` ทุก 15 วินาที (มีปุ่ม Refresh) — ถ้า cloud ไม่ตอบ endpoint
จะคืน HTTP 502 แล้วหน้าเว็บขึ้น "Fetch failed; showing previous dataset" พร้อมคงข้อมูลเดิม

## endpoint ที่ server เปิด

| method | path | ใช้โดย | หมายเหตุ |
|---|---|---|---|
| GET | `/api/summary` | UI ใหม่ | แปลง `/api/state` ของ cloud เป็น `{items, events, sensors, alerts}` |
| GET | `/api/state` | popup/board watch, debug | ข้อมูล cloud ตรง ๆ + `ai`/`latency_ms` |
| GET | `/api/activity` | ไม่มีใน UI ใหม่ | proxy ไป cloud `/api/rows-per-minute` (กราฟ) |
| POST | `/api/estop` | เรียกตรง/แผง popup | ส่งต่อไป cloud `/api/estop` |
| POST | `/api/reset` | เรียกตรง | ส่งต่อไป cloud `/api/reset` |
| GET | `/health` | ตรวจสถานะ | `CLOUD_URL` / `AI_URL` ที่ใช้อยู่ |
