"""วัดค่าจริงสำหรับตารางผลในเล่มรายงาน (ไม่ใส่ตัวเลขสมมติ)

วัดได้ 2 โหมด

  1) local  — ยิง cloud/AI ที่รันในเครื่องนี้จริง
       python report/measure_report.py --image report/sample/frame.jpg
     ได้: ai_ms (ฝั่งเซิร์ฟเวอร์), round trip ของ client, latency การรับแถว,
          throughput (แถว/วินาที), และตรวจว่าแถวถูกเก็บจริง

  2) field  — ดึงค่าที่วัดได้จากของจริง (ต้องมีบอร์ดออนไลน์)
       python report/measure_report.py --gateway http://192.168.1.60 \
              --cloud http://192.168.1.50:8000
     ได้: net_ms (gateway -> cloud), ai_rt_ms, ai_ms, wifi_rssi, แถว/นาที,
          อายุข้อมูลล่าสุดของแต่ละอุปกรณ์

ผลถูกเขียนทับที่ report/measurements.md (คั่นท้ายด้วยค่าที่ "ยังไม่ได้วัด")
ใช้มาตรฐาน urllib ล้วน; ใช้ cv2 ถ้ามีเพื่อย่อภาพเป็น QVGA q60 เหมือนที่ gateway ส่ง
"""
import argparse
import base64
import json
import platform
import statistics
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
DEFAULT_OUT = HERE / "measurements.md"


# ----------------------------------------------------------------- utilities

def get_json(url, token=None, timeout=10):
    req = urllib.request.Request(url)
    if token:
        req.add_header("X-Auth-Token", token)
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read().decode("utf-8"))


def post_json(url, payload, token=None, timeout=30):
    data = json.dumps(payload).encode("utf-8")
    req = urllib.request.Request(url, data=data,
                                 headers={"Content-Type": "application/json"})
    if token:
        req.add_header("X-Auth-Token", token)
    t0 = time.perf_counter()
    with urllib.request.urlopen(req, timeout=timeout) as r:
        body = json.loads(r.read().decode("utf-8"))
    return body, (time.perf_counter() - t0) * 1000.0


def pct(sorted_vals, p):
    if not sorted_vals:
        return 0.0
    k = (len(sorted_vals) - 1) * p
    lo = int(k)
    hi = min(lo + 1, len(sorted_vals) - 1)
    return sorted_vals[lo] + (sorted_vals[hi] - sorted_vals[lo]) * (k - lo)


def stats(vals):
    vals = sorted(vals)
    if not vals:
        return None
    return {
        "n": len(vals),
        "min": vals[0],
        "p50": pct(vals, 0.50),
        "mean": statistics.fmean(vals),
        "p95": pct(vals, 0.95),
        "max": vals[-1],
        "sd": statistics.pstdev(vals) if len(vals) > 1 else 0.0,
    }


def fmt(s, unit="ms", nd=1):
    if not s:
        return "—"
    f = "%." + str(nd) + "f"
    return "%s %s (n=%d, min %s, p50 %s, p95 %s, max %s, sd %s)" % (
        f % s["mean"], unit, s["n"], f % s["min"], f % s["p50"],
        f % s["p95"], f % s["max"], f % s["sd"])


def table_row(cells):
    return "| " + " | ".join(str(c) for c in cells) + " |"


def prepare_frame(path):
    """คืน (jpeg_bytes, note) — ย่อเป็น QVGA + q60 ให้ตรงกับที่ gateway ส่ง"""
    raw = Path(path).read_bytes()
    try:
        import cv2
        import numpy as np
    except Exception:
        return raw, "ส่งไฟล์เดิม (ไม่มี cv2 จึงไม่ได้ย่อเป็น QVGA)"
    img = cv2.imdecode(np.frombuffer(raw, np.uint8), cv2.IMREAD_COLOR)
    if img is None:
        return raw, "decode ไม่ได้ด้วย cv2 จึงส่งไฟล์เดิม"
    ok, buf = cv2.imencode(".jpg", cv2.resize(img, (320, 240)),
                           [int(cv2.IMWRITE_JPEG_QUALITY), 60])
    if not ok:
        return raw, "encode ไม่ได้ด้วย cv2 จึงส่งไฟล์เดิม"
    return buf.tobytes(), "ย่อเป็น 320x240 JPEG q60 (ตรงกับ AI_JPEG_QUALITY)"


# ------------------------------------------------------------------ measures

def measure_ai(base, image_path, runs, token):
    health = get_json(base + "/health", token)
    jpeg, note = prepare_frame(image_path)
    b64 = base64.b64encode(jpeg).decode("ascii")
    server_ms, client_ms, found, labels, errs = [], [], 0, [], 0
    for _ in range(runs):
        payload = {"node_id": "CB302", "image_b64": b64,
                   "t_sent": time.time(), "approach": True}
        try:
            body, rtt = post_json(base + "/ai/aim", payload, token)
        except urllib.error.HTTPError as e:
            errs += 1
            print("  ai error %s: %s" % (e.code, e.read()[:200]), file=sys.stderr)
            continue
        server_ms.append(float(body.get("ai_ms") or 0.0))
        client_ms.append(rtt)
        if body.get("found"):
            found += 1
            if body.get("label"):
                labels.append(str(body["label"]))
        if runs == 1:
            print("  ai response:", json.dumps(body, ensure_ascii=False)[:300])
    return {
        "health": health,
        "frame_note": note,
        "jpeg_kb": len(jpeg) / 1024.0,
        "b64_kb": len(b64) / 1024.0,
        "server": stats(server_ms),
        "client": stats(client_ms),
        "found": found,
        "runs": runs,
        "errors": errs,
        "labels": labels,
    }


def measure_cloud(base, runs, token):
    def row(seq, extra=None):
        r = {"ts": round(time.time(), 3), "n": "NA709", "q": seq,
             "t": 27.4, "h": 58.2, "g": 310, "l": 120, "m": 8.4}
        if extra:
            r.update(extra)
        return r

    out = {}
    for name, batch in (("single", 1), ("batched", 3)):
        lat = []
        stored_total = 0
        seq = 1000 if name == "single" else 2000
        t_start = time.perf_counter()
        for i in range(runs):
            rows = [row(seq + i * batch + j) for j in range(batch)]
            payload = rows[0] if batch == 1 else {"rows": rows}
            try:
                body, rtt = post_json(base + "/cloud/rows", payload, token)
            except urllib.error.HTTPError as e:
                print("  cloud error %s: %s" % (e.code, e.read()[:200]),
                      file=sys.stderr)
                continue
            lat.append(rtt)
            stored_total += int(body.get("stored") or 0)
        wall = time.perf_counter() - t_start
        out[name] = {
            "lat": stats(lat),
            "rows": stored_total,
            "wall_s": wall,
            "rows_per_s": stored_total / wall if wall > 0 else 0.0,
            "per_req_rows": batch,
        }
    out["health"] = get_json(base + "/health", token)
    return out


def measure_field(gateway, cloud, token):
    out = {}
    if gateway:
        st = get_json(gateway.rstrip("/") + "/status", token)
        out["status"] = st
    if cloud:
        cloud = cloud.rstrip("/")
        out["cloud_health"] = get_json(cloud + "/health", token)
        try:
            rpm = get_json(cloud + "/api/rows-per-minute?minutes=30", token)
            counts = [b["count"] for b in rpm.get("buckets", [])]
            live = [c for c in counts if c > 0]
            out["rpm"] = {
                "buckets": len(counts),
                "sum": sum(counts),
                "mean_all": statistics.fmean(counts) if counts else 0.0,
                "mean_active": statistics.fmean(live) if live else 0.0,
                "max": max(counts) if counts else 0,
            }
        except Exception as e:
            out["rpm_error"] = repr(e)
        try:
            state = get_json(cloud + "/api/state", token)
            out["nodes"] = [
                {"id": n.get("id"), "online": n.get("online"),
                 "age_s": n.get("age_s")}
                for n in state.get("nodes", [])
            ]
        except Exception as e:
            out["state_error"] = repr(e)
    return out


# -------------------------------------------------------------------- report

def render(local, field, args):
    env = "Python %s · %s · %s" % (platform.python_version(),
                                   platform.system(), platform.machine())
    L = []
    L.append("# ผลวัดจริง (สร้างอัตโนมัติ)")
    L.append("")
    L.append("ไฟล์นี้สร้างโดย `report/measure_report.py` เมื่อ %s — **ห้ามแก้มือ**"
             % time.strftime("%Y-%m-%d %H:%M:%S"))
    L.append("")
    L.append("- สภาพแวดล้อม: %s" % env)
    L.append("- cloud: `%s` · AI: `%s`" % (args.cloud, args.ai))
    if args.gateway:
        L.append("- gateway (ของจริง): `%s`" % args.gateway)
    L.append("- จำนวนรอบ: AI %d ครั้ง, cloud %d คำขอ/โหมด" % (args.runs, args.runs))
    L.append("")

    if local and "ai" in local:
        ai = local["ai"]
        backend = ai["health"].get("backend", "?")
        det = ai["health"].get("detector") or {}
        L.append("## 1. AI (`POST /ai/aim`)")
        L.append("")
        L.append("backend = **%s**, model = `%s`, ภาพทดสอบ %s (%.1f KB → base64 %.1f KB)"
                 % (backend, det.get("model", "-"), ai["frame_note"],
                    ai["jpeg_kb"], ai["b64_kb"]))
        L.append("")
        L.append(table_row(["ตัวชี้วัด", "ค่าที่วัดได้"]))
        L.append(table_row(["---", "---"]))
        L.append(table_row(["`ai_ms` (ประมวลผลฝั่ง AI)", fmt(ai["server"])]))
        L.append(table_row(["round trip client→AI→client", fmt(ai["client"])]))
        L.append(table_row(["ตรวจพบคน", "%d/%d ครั้ง" % (ai["found"], ai["runs"])]))
        L.append(table_row(["ป้ายที่ได้", ", ".join(sorted(set(ai["labels"]))) or "—"]))
        L.append(table_row(["ข้อผิดพลาด", ai["errors"]]))
        L.append("")

    if local and "cloud" in local:
        c = local["cloud"]
        L.append("## 2. Cloud (`POST /cloud/rows`)")
        L.append("")
        L.append("store = **%s**, จำนวนแถวต่อคำขอ: 1 (node) และ 3 (gateway batch)"
                 % c["health"].get("cloud", "?"))
        L.append("")
        L.append(table_row(["โหมด", "latency (ms)", "แถวที่เก็บได้", "แถว/วินาที"]))
        L.append(table_row(["---", "---", "---", "---"]))
        for key, label in (("single", "ทีละแถว"), ("batched", "batch 3 แถว")):
            d = c[key]
            L.append(table_row([label, fmt(d["lat"]), d["rows"],
                                "%.1f" % d["rows_per_s"]]))
        L.append("")
        need = 3.0 / 60.0  # heartbeat node 1/นาที + gateway 1/30 วิ
        best = max(c["single"]["rows_per_s"], c["batched"]["rows_per_s"])
        if best > 0:
            L.append("อัตราที่ระบบต้องใช้จริง (heartbeat node 60 วิ + gateway 30 วิ) "
                     "≈ %.2f แถว/วินาที → capacity ที่วัดได้สูงกว่านี้ %.0f เท่า"
                     % (need, best / need))
            L.append("")

    if field:
        st = field.get("status") or {}
        L.append("## 3. ค่าจากบอร์ดจริง (`GET /status`)")
        L.append("")
        if st:
            L.append(table_row(["ตัวชี้วัด", "ค่า"]))
            L.append(table_row(["---", "---"]))
            for k, label in (("net_ms", "`net_ms` gateway→cloud (round trip)"),
                             ("ai_rt_ms", "`ai_rt_ms` gateway→AI (round trip)"),
                             ("ai_ms", "`ai_ms` ฝั่ง AI"),
                             ("wifi_rssi", "RSSI (dBm)"),
                             ("queued_jobs", "งานค้างใน spool"),
                             ("wifi_channel", "Wi-Fi channel"),
                             ("fan", "พัดลม"), ("estop", "E-stop")):
                if k in st:
                    L.append(table_row([label, st[k]]))
            L.append("")
        if "rpm" in field:
            r = field["rpm"]
            L.append("แถว/นาทีที่ cloud รับเข้า (30 นาทีล่าสุด): รวม %d แถว, "
                     "เฉลี่ยทุกนาที %.1f, เฉลี่ยเฉพาะนาทีที่มีข้อมูล %.1f, สูงสุด %d"
                     % (r["sum"], r["mean_all"], r["mean_active"], r["max"]))
            L.append("")
        if field.get("nodes"):
            L.append(table_row(["อุปกรณ์", "online", "อายุข้อมูล (s)"]))
            L.append(table_row(["---", "---", "---"]))
            for n in field["nodes"]:
                L.append(table_row([n.get("id"), n.get("online"), n.get("age_s")]))
            L.append("")

    L.append("## 4. ค่าที่ยังไม่ได้วัด (ต้องทำกับบอร์ด/หน้างาน)")
    L.append("")
    L.append(table_row(["ตัวชี้วัด", "วิธีเก็บค่าจริง"]))
    L.append(table_row(["---", "---"]))
    L.append(table_row([
        "`hop_ms` node→gateway (ESP-NOW)",
        "อ่านคอลัมน์ `hop_ms` ใน `GET /api/state` (ฟิลด์ `m` ในแถวดิบ) หรือ log "
        "`[rx]` บน gateway"]))
    L.append(table_row([
        "อัตราแพ็กเก็ตตกของ ESP-NOW",
        "`seq` ในแถวดิบขาดช่วง: `POST /api/state` → `last.seq` เทียบจำนวนแถว"]))
    L.append(table_row([
        "`net_ms`/`ai_rt_ms` บน Wi-Fi จริง",
        "`curl http://<IP-ESP32>/status` แล้วอ่าน `net_ms`, `ai_rt_ms` "
        "(ฟิลด์นี้เพิ่งเพิ่ม; ต้องแฟลชเฟิร์มแวร์ล่าสุด)"]))
    L.append(table_row([
        "แถว/นาทีขณะใช้งานจริง",
        "`curl http://<cloud>:8000/api/rows-per-minute?minutes=30` หรือโหมด `--cloud`"]))
    L.append(table_row([
        "เวลาทำงานต่อเนื่อง (spool/backoff)",
        "ถอด Wi-Fi 5 นาที → ดู `queued_jobs` โต → ต่อกลับ → ต้องลดลงจน 0"]))
    L.append("")
    return "\n".join(L) + "\n"


# ---------------------------------------------------------------------- main

def main():
    ap = argparse.ArgumentParser(description="วัดค่าจริงสำหรับเล่มรายงาน")
    ap.add_argument("--cloud", default="http://127.0.0.1:8000")
    ap.add_argument("--ai", default="http://127.0.0.1:8001")
    ap.add_argument("--gateway", default="", help="เช่น http://192.168.1.60")
    ap.add_argument("--token", default="", help="X-Auth-Token ถ้าตั้ง INGEST_TOKEN")
    ap.add_argument("--image", default=str(HERE / "sample" / "frame.jpg"))
    ap.add_argument("--runs", type=int, default=20)
    ap.add_argument("--out", default=str(DEFAULT_OUT))
    ap.add_argument("--local", action="store_true",
                    help="บังคับวัดกับ cloud/AI ในเครื่อง (ค่าเริ่มต้น: วัดถ้า /health ตอบ)")
    args = ap.parse_args()

    local, field = {}, {}
    img = Path(args.image)
    if img.exists():
        print("วัด AI (%d รอบ) ..." % args.runs)
        try:
            local["ai"] = measure_ai(args.ai.rstrip("/"), img, args.runs, args.token)
        except Exception as e:
            print("  ข้าม AI: %r" % e, file=sys.stderr)
    else:
        print("ไม่พบภาพทดสอบ %s — ข้ามการวัด AI "
              "(วาง JPEG ไว้ที่ report/sample/frame.jpg)" % img, file=sys.stderr)

    print("วัด cloud (%d คำขอ/โหมด) ..." % args.runs)
    try:
        local["cloud"] = measure_cloud(args.cloud.rstrip("/"), args.runs, args.token)
    except Exception as e:
        print("  ข้าม cloud: %r" % e, file=sys.stderr)

    if args.gateway:
        print("อ่านค่าจากบอร์ดจริง %s ..." % args.gateway)
        try:
            field = measure_field(args.gateway, args.cloud, args.token)
        except Exception as e:
            print("  ข้าม field: %r" % e, file=sys.stderr)

    text = render(local, field, args)
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(text, encoding="utf-8")
    print("เขียนผลที่ %s" % out)

    if local.get("ai", {}).get("server"):
        print(fmt(local["ai"]["server"]))
    if local.get("cloud", {}).get("batched", {}).get("lat"):
        print("cloud batch:", fmt(local["cloud"]["batched"]["lat"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
