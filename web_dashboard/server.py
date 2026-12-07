"""WearWise dashboard server

dashboard เป็นชั้นอ่านข้อมูลเท่านั้น: ดึง /api/state จาก cloud แล้วแสดงผล
คำสั่งหยุดฉุกเฉินถูกส่งต่อไป cloud ซึ่งส่งต่อไป gateway อีกทอด

รัน:  uvicorn server:app --host 0.0.0.0 --port 8080
แล้วเปิด http://127.0.0.1:8080
"""
import time
from datetime import datetime, timezone
from pathlib import Path

import requests
import uvicorn
from fastapi import FastAPI, HTTPException
from fastapi.responses import FileResponse
from fastapi.staticfiles import StaticFiles
from pydantic import BaseModel

import config

BASE = Path(__file__).parent
STATIC = BASE / "static"

app = FastAPI(title="WearWise dashboard")
app.mount("/static", StaticFiles(directory=STATIC), name="static")


class Estop(BaseModel):
    on: bool = True


def _headers():
    return {"X-Auth-Token": config.UPLINK_TOKEN} if config.UPLINK_TOKEN else {}


@app.get("/")
def index():
    return FileResponse(STATIC / "index.html")


@app.get("/api/state")
def state():
    """ข้อมูลจาก cloud + สถานะ AI (ถ้า AI ไม่ตอบ ยังแสดง dashboard ได้)"""
    try:
        t0 = time.perf_counter()
        r = requests.get("%s/api/state" % config.CLOUD_URL, timeout=config.HTTP_TIMEOUT_S)
        r.raise_for_status()
        data = r.json()
        latency_ms = round((time.perf_counter() - t0) * 1000)
    except Exception as e:
        return {"ok": False, "error": "cloud ตอบไม่ได้: %s" % e,
                "cloud_url": config.CLOUD_URL, "ai_url": config.AI_URL}

    try:
        ai = requests.get("%s/health" % config.AI_URL, timeout=1.5).json()
    except Exception:
        ai = {"ok": False, "error": "AI service ไม่ตอบ"}

    data["ok"] = True
    data["ai"] = ai
    # ใช้ในหน้า "คลาวด์" ของ dashboard: วัดเวลาที่ cloud ตอบ + ที่อยู่ที่ยิงไป
    data["latency_ms"] = latency_ms
    data["cloud_url"] = config.CLOUD_URL
    data["ai_url"] = config.AI_URL
    return data


# --------------------------------------------------------------- adapter
# หน้า static/ (UI ชุดใหม่จาก main) ใช้สัญญา {items, events, sensors, alerts}
# คนละแบบกับ /api/state ของ cloud จึงแปลงให้ที่นี่ที่เดียว

EVENT_KINDS = {"fan": "Fan", "ai": "AI", "pick": "Pick", "estop": "E-stop",
               "humidity": "Humidity", "gas": "Gas", "boot": "Boot"}
ALERT_KINDS = {"estop", "gas", "humidity"}
# ชื่อในสัญญา dashboard -> ชื่อคอลัมน์ที่ cloud ส่งมา
SENSOR_FIELDS = {"temperature": "temp", "humidity": "hum", "light": "lux",
                 "gas_raw": "gas", "distance": "dist_cm"}


def _iso(ts):
    """epoch วินาที -> ISO 8601 (UI ใช้ Date.parse) ; ค่าเสียหายคืน None"""
    try:
        return datetime.fromtimestamp(float(ts), timezone.utc).isoformat(timespec="seconds")
    except (TypeError, ValueError):
        return None


@app.get("/api/summary")
def summary():
    """ข้อมูลจริงจาก cloud ในรูปที่หน้า static/app.js อ่าน"""
    st = state()
    if not st.get("ok"):
        raise HTTPException(status_code=502,
                            detail=st.get("error") or "cloud ตอบไม่ได้")

    # ตู้เสื้อผ้า: cloud เก็บเป็น name/category/uses — id ใช้ชื่อได้เพราะ UNIQUE
    wardrobe = [w for w in (st.get("wardrobe") or []) if w.get("name")]
    items = [{"id": w.get("name"), "name": w.get("name"),
              "category": w.get("category") or "อื่น ๆ"} for w in wardrobe]
    category_of = {w.get("name"): (w.get("category") or "อื่น ๆ") for w in wardrobe}

    def event_category(e):
        """kind -> label; event 'pick' แปลงชื่อชุดเป็นหมวด เพื่อให้หน้า Usage รวมยอดตามหมวด"""
        kind = str(e.get("kind") or "")
        if kind == "pick" and e.get("text"):
            return category_of.get(e["text"]) or "อื่น ๆ"
        return EVENT_KINDS.get(kind, kind or "—")

    # ประวัติการใช้งาน: cloud เก็บเป็นเหตุการณ์ kind/text/ts
    cloud_events = st.get("events") or []
    events = [{"id": "%s-%d" % (e.get("kind") or "ev", i),
               "category": event_category(e),
               "timestamp": _iso(e.get("ts"))}
              for i, e in enumerate(cloud_events)]

    # แถวดิบ -> การอ่านเซนเซอร์ (gateway ไม่มีค่า temp/hum/gas/lux จึงเป็น None)
    sensors = []
    for r in st.get("rows") or []:
        row = {"node_id": r.get("node_id"), "timestamp": _iso(r.get("ts"))}
        for out, src in SENSOR_FIELDS.items():
            # cloud ส่งช่องที่ไม่มีค่าเป็น "" — ให้ UI แสดง — แทน " cm"
            v = r.get(src)
            row[out] = None if v in ("", None) else v
        sensors.append(row)

    alerts = [{"message": e.get("text") or EVENT_KINDS.get(str(e.get("kind")), "—"),
               "timestamp": _iso(e.get("ts"))}
              for e in cloud_events if str(e.get("kind")) in ALERT_KINDS]

    return {"ok": True, "items": items, "events": events, "sensors": sensors,
            "alerts": alerts, "latency_ms": st.get("latency_ms"),
            "cloud": (st.get("cloud") or {}).get("backend")}


@app.post("/api/estop")
def estop(e: Estop):
    try:
        r = requests.post("%s/api/estop" % config.CLOUD_URL, json={"on": e.on},
                          headers=_headers(), timeout=config.HTTP_TIMEOUT_S)
        r.raise_for_status()
        return r.json()
    except Exception as ex:
        return {"ok": False, "error": str(ex)}


@app.post("/api/reset")
def reset():
    try:
        r = requests.post("%s/api/reset" % config.CLOUD_URL,
                          headers=_headers(), timeout=config.HTTP_TIMEOUT_S)
        r.raise_for_status()
        return r.json()
    except Exception as ex:
        return {"ok": False, "error": str(ex)}


@app.get("/api/activity")
def activity(minutes: int = 30):
    """กราฟแถวต่อนาที: proxy ไป cloud /api/rows-per-minute"""
    try:
        r = requests.get("%s/api/rows-per-minute" % config.CLOUD_URL,
                         params={"minutes": max(1, min(180, minutes))},
                         timeout=config.HTTP_TIMEOUT_S)
        r.raise_for_status()
        return r.json()
    except Exception as ex:
        return {"ok": False, "error": "cloud ตอบไม่ได้: %s" % ex}


@app.get("/health")
def health():
    return {"ok": True, "cloud": config.CLOUD_URL, "ai": config.AI_URL}


if __name__ == "__main__":
    uvicorn.run(app, host="0.0.0.0", port=8080, log_level="warning")
