# WearWise dashboard — หน้า static

UI ชุดนี้เป็นของเดิมจาก branch `main` (หน้า Overview / Wardrobe / Outfits / Usage / Sensors / Alerts)
ตอนนี้ต่อข้อมูลจริงแล้ว โดย `app.js` ยิง `API_URL = '/api/summary'` ซึ่งเป็น endpoint ของ
`web_dashboard/server.py` (ตัว server ดึง `/api/state` จาก cloud อีกทอด)

ไม่ต้องมี build step หรือ npm — เปิดผ่าน dashboard server เท่านั้น:

```bash
cd web_dashboard
python server.py        # หรือ uvicorn server:app --port 8080
# เปิด http://127.0.0.1:8080
```

## สัญญาข้อมูลของ `/api/summary`

`server.py` แปลง `GET {CLOUD_URL}/api/state` ให้เป็นรูปนี้ (timestamp เป็น ISO 8601 UTC):

```json
{"items":[{"id":"เสื้อยืดสีขาว","name":"เสื้อยืดสีขาว","category":"เสื้อ"}],
 "events":[{"id":"ai-0","category":"AI","timestamp":"2026-11-30T10:00:00+00:00"}],
 "sensors":[{"node_id":"NA709","timestamp":"2026-11-30T10:00:00+00:00",
             "temperature":"28.4","humidity":"58","light":"320",
             "gas_raw":"410","distance":null}],
 "alerts":[{"message":"ความชื้นเกินเกณฑ์","timestamp":"2026-11-30T10:00:00+00:00"}]}
```

ที่มาแต่ละช่อง:

| ช่อง | มาจาก cloud | หมายเหตุ |
|---|---|---|
| `items` | ตาราง `wardrobe` | `id` = ชื่อชุด (UNIQUE) · ไม่มีข้อมูลสี จึงแสดง `—` |
| `events` | `/api/state` → `events` | `kind` แปลงเป็น label · event `pick` แปลงชื่อชุดเป็นหมวดเสื้อผ้า |
| `sensors` | `/api/state` → `rows` (15 แถวล่าสุด) | gateway ไม่มี temp/hum/gas/lux ค่าจึงเป็น `null` |
| `alerts` | `events` ที่ kind เป็น `estop`/`gas`/`humidity` | |

หน้า Usage / Recent detections นับ "ครั้งต่อหมวด" ได้จริงแล้ว: ทุกครั้งที่ `POST /api/pick`
ถูกนับ (ผ่าน cooldown `PICK_COOLDOWN_S`) cloud จะบันทึก event `kind=pick` ที่ `text` =
ชื่อชุด แล้ว `/api/summary` แปลงชื่อชุดเป็นหมวด (`เสื้อ` / `กางเกง` / `กระโปรง`) ให้
ยอด `uses` ในตาราง `wardrobe` กับกราฟจึงมาจากการนับครั้งเดียวกัน

ข้อจำกัดที่เหลือ: `sensors` เป็นหน้าต่าง 15 แถวล่าสุดที่ cloud ส่งมา และแถวของ gateway
(CB302) ไม่มีค่า temp/hum/gas/lux จึงเห็นเป็น `—` ในช่องนั้น

ถ้า cloud ไม่ตอบ `/api/summary` จะคืน HTTP 502 และหน้าเว็บจะขึ้น
"Fetch failed; showing previous dataset" พร้อมคงข้อมูลเดิมไว้
