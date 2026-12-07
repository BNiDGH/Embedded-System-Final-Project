# for_test_ai/ — สคริปต์ทดสอบ AI service ด้วยเว็บแคม

ทดสอบบริการ `../ai/` (`POST /ai/aim`) โดยไม่ต้องมี OV7670/gateway:
อ่านภาพจากเว็บแคมในเครื่อง ย่อเป็น QVGA ส่งเข้า service แล้วพิมพ์ผล
พร้อมวาดเส้น `x_norm` ทับภาพให้เห็นว่าคุม servo ไปทางไหน

## เตรียม

```bash
cd ai
cp .env.example .env
pip install -r requirements.txt          # fastapi, opencv, numpy
uvicorn app:app --host 0.0.0.0 --port 8001
```

ตรวจว่า AI พร้อม: <http://127.0.0.1:8001/health>

## รัน

```bash
cd for_test_ai
python webcam_test.py --no-show                     # ไม่เปิดหน้าต่าง (ใช้กับ opencv-headless)
python webcam_test.py                               # เปิดหน้าต่าง กด q เพื่อออก
python webcam_test.py --cam 1 --interval 0.5        # กล้องตัวที่ 2 ยิงทุก 0.5 s
python webcam_test.py --url http://192.168.1.50:8001 --token xxxx
```

## สิ่งที่ควรเห็น

```
found x_norm=0.62 servo=107° เสื้อยืดสีขาว (เสื้อ) conf=0.71 ai=96ms net=140ms [hog]
ไม่พบคน -> servo กลับมุมปลอดภัย 90°  (ai=45ms)
```

## หมายเหตุ

- ค่าเริ่มต้นยิงภาพทุก 1 s ที่ขนาด `320x240` (จำลอง QVGA ของ OV7670) ด้วย JPEG quality 80
  — ตรงกับที่เฟิร์มแวร์ส่งจริง (`AI_INTERVAL_MS` 5 s, `AI_JPEG_QUALITY` 60)
  ถ้าอยากเลียนแบบให้กด `--interval 5`
- `requirements.txt` ของ `ai/` ใช้ `opencv-python-headless` ซึ่งไม่มี `cv2.imshow`
  ถ้าจะดูหน้าต่างให้ลง `opencv-python` ทับ หรือใช้ `--no-show`
- ค่าที่ใช้ทดสอบไม่ได้ผ่าน spool/cloud — เป็นการยิงตรงเข้า AI service เท่านั้น
