# ai/ — บริการ vision สำหรับ M4 (closed loop)

รับภาพจาก gateway แล้วตอบว่าเจอคนไหม อยู่ตำแหน่งไหน และจำแนกเสื้อผ้าเป็นอะไร
ผล `x_norm` ถูก gateway ใช้สั่ง servo จริง

## ติดตั้ง

```bash
cp .env.example .env
pip install -r requirements.txt                # fastapi, opencv, numpy
uvicorn app:app --host 0.0.0.0 --port 8001
```

ค่าเริ่มต้น `AI_BACKEND=auto` / `AI_CLASSIFIER=auto` จะเลือกตามของที่ติดตั้งไว้:
มี `ultralytics` → **YOLOv8** ตรวจจับคน · มี `torch`+`torchvision` → **MobileNetV3 (ImageNet)**
จำแนกชนิดผ้า. ถ้าไม่ได้ติดตั้งอะไรเลย จะตกไปใช้ **OpenCV HOG + SVM** (โมเดลจริงที่มากับ
OpenCV ไม่ต้องโหลดอะไรเพิ่ม) และกฎสี HSV แทน — ดูของจริงที่ใช้อยู่ที่ `/health`

ถ้าต้องการความแม่นขึ้น เลือกติดตั้งเพิ่ม (ไม่บังคับ)

```bash
pip install ultralytics        # ตรวจจับคนด้วย YOLOv8n (ดาวน์โหลดโมเดลอัตโนมัติ)
pip install torch torchvision  # จำแนกชนิดผ้าด้วย MobileNetV3 (ImageNet)
```

แล้วตั้ง `AI_BACKEND=yolo` / `AI_CLASSIFIER=torch` หรือปล่อย `auto`
(ลำดับ auto: YOLO → HOG และ torch → color)

ขั้นตอนเปิดใช้ YOLO แบบละเอียด (ติดตั้ง ตั้งค่า ทดสอบ แก้ปัญหา) อยู่ที่หัวข้อ
[เปิดใช้ YOLO](#เปิดใช้-yolo-ตรวจจับคน) ด้านล่าง

ตรวจว่ากำลังใช้อะไร: <http://127.0.0.1:8001/health>

## API

```http
POST /ai/aim
{"node_id":"CB302","image_b64":"<JPEG base64>","t_sent":1767000000.0,"approach":true}
```

```json
{"ok":true,"found":true,"label":"เสื้อยืดสีขาว","category":"เสื้อ",
 "confidence":0.71,"x_norm":0.62,"detector_conf":0.93,
 "ai_ms":96.2,"net_ms":140.0,"detector":"hog"}
```

- `found=false` → gateway หมุน servo กลับมุมปลอดภัย
- `x_norm` = จุดกลางแนวนอนของคนในภาพ (0 = ซ้าย, 1 = ขวา)

## หลักการทำงาน

1. `detector.py` หาคนที่ใหญ่ที่สุดในภาพ (ใกล้ที่สุด)
2. `garment.py` ครอปครึ่งบน/ครึ่งล่างของคนนั้น
   - ชนิดผ้า: MobileNetV3 (ImageNet) แมปคลาส jersey/skirt/jean/... เป็นคำไทย
   - สี: ช่วง HSV ที่กำหนดใน `COLOR_RANGES`
   - ไม่มี torch → ใช้กฎสี+ตำแหน่ง และรายงาน `classifier: "color"` ตามจริง
3. `app.py` รวมผลเป็น `label`, `category`, `confidence`, `x_norm` และวัด `ai_ms`

## วัดความแม่น (ใช้ในเล่ม)

เตรียมโฟลเดอร์ภาพทดสอบแยกตามชื่อจริง เช่น `testdata/เสื้อยืดสีขาว/*.jpg`
แล้วยิงเข้าบริการทีละภาพ เทียบ `label` กับชื่อโฟลเดอร์ คำนวณ precision/recall
รายงานจำนวนภาพและค่าที่วัดได้จริง (ห้ามใส่ตัวเลขสมมติ)

## ข้อจำกัดที่ควรเขียนในเล่ม

- ภาพจาก OV7670 ความละเอียด QVGA แสงน้อยอาจทำให้ HOG ตรวจคนพลาด
- ชนิดผ้าจาก MobileNet เป็น pretrained บน ImageNet ไม่ได้เทรนกับตู้จริง
  จึงควรวัด accuracy กับภาพชุดทดสอบของกลุ่มเอง
- การนับ "หยิบ" เกิดจาก edge detection + cooldown ไม่ใช่การติดตามมือ

---

# เปิดใช้ YOLO (ตรวจจับคน)

`detector.py` รองรับ YOLO ผ่าน `ultralytics` — YOLO ทำหน้าที่เดียวคือหาคนในภาพ
แล้วคืนกรอบ + ความมั่นใจ จากนั้น `app.py` แปลงเป็น `x_norm` ให้ gateway หมุน servo
(YOLO ไม่ได้จำแนกชนิดเสื้อผ้า — ส่วนนั้นเป็นงานของ `garment.py`)

## backend ที่โค้ดเลือก

| `AI_BACKEND` | พฤติกรรม |
|---|---|
| `auto` (ค่าเริ่มต้น) | ลอง YOLO ก่อน ถ้า import ไม่ได้จึงตกไปใช้ OpenCV HOG |
| `yolo` | บังคับ YOLO — โหลดไม่ได้ `/health` จะรายงาน error (ไม่เงียบ) |
| `hog` | บังคับ HOG ไม่ต้องติดตั้งอะไรเพิ่ม |

ดูตัวที่ใช้จริง: `GET http://127.0.0.1:8001/health` → ฟิลด์ `backend`

## ติดตั้ง

`ultralytics` จะดึง `torch` + `torchvision` (หลายร้อย MB) — ลงใน `.venv` ของโปรเจกต์

```bash
# จากโฟลเดอร์ wearwise/
.venv/Scripts/python.exe -m pip install -r ai/requirements.txt
.venv/Scripts/python.exe -m pip install "ultralytics>=8.2"
.venv/Scripts/python.exe -c "from ultralytics import YOLO; print('ultralytics ok')"
```

## ตั้งค่า `ai/.env`

```ini
AI_BACKEND=yolo           # auto = ลอง YOLO ก่อน / yolo = บังคับ
AI_MODEL=yolov8n.pt       # ชื่อโมเดล หรือ path ไปยังไฟล์ .pt/.onnx
AI_CONF=0.35              # เกณฑ์ความมั่นใจขั้นต่ำ (0-1)
AI_DEVICE=cpu             # cpu หรือ 0 (GPU ตัวแรก) ถ้ามี CUDA
```

ครั้งแรกที่รัน โมเดลจะถูกดาวน์โหลดมาไว้ที่ `ai/yolov8n.pt` (เครื่องออฟไลน์: คัดลอกไฟล์
`.pt` มาจากเครื่องอื่นแล้วตั้ง `AI_MODEL` เป็น path ของไฟล์นั้น)

## ตรวจว่า YOLO ทำงานจริง

```bash
cd ai && ../.venv/Scripts/python.exe app.py     # หรือ uvicorn app:app --port 8001
curl -s http://127.0.0.1:8001/health
```

ต้องเห็น `"backend":"yolo"` และชื่อโมเดลใน `model` ถ้าเห็น `hog` = ยัง import ไม่ได้

ทดสอบด้วยภาพนิ่งหรือเว็บแคมได้ที่ [`../for_test_ai/`](../for_test_ai/README.md)

## เลือกโมเดลให้พอดีกับเครื่อง

| โมเดล | ขนาด | CPU (ประมาณ) | เหมาะกับ |
|---|---|---|---|
| `yolov8n.pt` / `yolo11n.pt` | ~6 MB | เร็วที่สุด | ค่าเริ่มต้นของโปรเจกต์นี้ |
| `yolov8s.pt` / `yolo11s.pt` | ~22 MB | ช้ากว่า n ≈ 2–3 เท่า | มี GPU หรือภาพยาก |
| `yolov8m.pt` ขึ้นไป | 50 MB+ | ช้ามากบน CPU | ไม่แนะนำ (เกิน timeout ของ gateway) |

**ข้อจำกัดเวลาสำคัญ:** gateway ใช้ `HTTP_TIMEOUT_MS` = 5000 ms และยิงทุก
`AI_INTERVAL_MS` = 5000 ms (JPEG คุณภาพ 60 ผ่าน connection เดิม) ถ้าโมเดลใช้เวลาเกิน ~5 วิ
gateway จะตัดทิ้งและขึ้น "เรียก AI ไม่สำเร็จ" — บน CPU ให้ใช้รุ่น `n` เท่านั้น

## แก้ปัญหาที่เจอบ่อย

| อาการ | สาเหตุ / วิธีแก้ |
|---|---|
| `/health` ขึ้น `"backend":"hog"` | ยังไม่ลง ultralytics หรือลงคนละ Python |
| `/health` ขึ้น `"backend":"none"` + error | ตั้ง `AI_BACKEND=yolo` แต่โหลดโมเดลไม่ได้ — ดูข้อความใน `error` |
| `ModuleNotFoundError: ultralytics` | ลงผิด env (ระบบ vs `.venv`) |
| ค้างนานครั้งแรก | ปกติ: ดาวน์โหลด/โหลดโมเดล + warm-up ครั้งแรกช้ากว่าปกติ |
| โหลดโมเดลไม่ได้ (ออฟไลน์) | คัดลอก `.pt` มาวางใน `ai/` แล้วตั้ง `AI_MODEL=ai/yolov8n.pt` |
| `found:false` ตลอด | ภาพมืด/เบลอ, `AI_CONF` สูงเกิน (ลอง 0.25), คนอยู่นอกกรอบ |
| `CUDA error` | ตั้ง `AI_DEVICE=cpu` หรือติดตั้ง torch เวอร์ชัน CUDA ให้ตรงการ์ด |
| ช้าเกิน 5 วิ | ใช้รุ่น `n`, ลด imgsz, หรือ export เป็น ONNX |

## เร่งความเร็ว

- **ONNX:** `yolo export model=yolov8n.pt format=onnx imgsz=320` แล้วตั้ง `AI_MODEL=yolov8n.onnx`
- **imgsz:** เพิ่ม `imgsz=320` ใน `self._yolo.predict(...)` ของ `detector.py`
  (ช่วยบน CPU แต่คนไกลอาจตรวจไม่เจอ)
- **GPU:** ติดตั้ง torch แบบ CUDA แล้วตั้ง `AI_DEVICE=0`

## เทรนโมเดลเอง (ถ้าต้องการความแม่นกับหน้างานจริง)

ไม่จำเป็นสำหรับเดโม (COCO มีคลาส `person` แล้ว) แต่ถ้าจะเทรนกับภาพจากตู้จริง:

1. ติดป้ายกรอบคนด้วย Roboflow / LabelImg (ฟอร์แมต YOLO: `class cx cy w h`)
2. จัดโฟลเดอร์ `dataset/images/{train,val}` และ `dataset/labels/{train,val}`
3. สร้าง `data.yaml` ที่มี `names: [person]`
4. `yolo train model=yolov8n.pt data=data.yaml epochs=50 imgsz=320`
5. เอา `runs/detect/train/weights/best.pt` มาวางใน `ai/` แล้วตั้ง `AI_MODEL`

> ถ้าเทรนใหม่ให้เหลือคลาสเดียว ต้องแก้ `classes=[0]` ใน `_detect_yolo` ให้ตรงกับ index
> ของคลาส person ในโมเดลใหม่

## เชื่อมกับ gateway

- `board/gateway/config.h` → `AI_URL` ชี้ IP:พอร์ตของเครื่องที่รัน AI (เช่น `http://192.168.1.50:8001`)
- gateway ส่ง `POST /ai/aim` ทุก 5 วิเมื่อมีคนใกล้ (< `PERSON_CM` 80 ซม.) ต่อเนื่อง
  `AI_SESSION_MS` 20 วิต่อชุด แล้วสรุปเป็น 1 ครั้งหยิบ (ต้องพ้นระยะ + เว้น 60 วิ)
- `found=false` → servo กลับ `SERVO_SAFE` 90°; `found=true` → `20° + x_norm × 140°`
- แนบ `X-Auth-Token` ถ้าตั้ง `API_TOKEN` (ต้องตรงกับ `INGEST_TOKEN` ใน `ai/.env`)
