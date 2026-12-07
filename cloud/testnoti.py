"""ยิงข้อความทดสอบจริงเข้า Discord 1 ครั้ง ผ่าน POST /cloud/events (kind=gas)

รันในโฟลเดอร์ cloud/:
    python testnoti.py
    python testnoti.py --webhook https://discord.com/api/webhooks/...
    python testnoti.py --cloud http://127.0.0.1:8000 --keep

ต้องมี DISCORD_WEBHOOK_URL (ใน cloud/.env หรือส่งมาทาง --webhook) ไม่งั้น cloud
จะตอบ notify="mock" และไม่มีอะไรเด้งใน Discord

ถ้า cloud ยังไม่รัน สคริปต์นี้จะเปิด cloud ให้ชั่วคราวแล้วปิดให้เองตอนจบ
(ถ้า cloud รันอยู่แล้วก็ใช้ตัวที่รันอยู่ ไม่ไปยุ่งด้วย)

หลังยิงเสร็จจะลบ event ทดสอบออกจาก cloud.db ไม่ให้ปนกับข้อมูลจริง
ถ้าอยากเก็บไว้ดูใน dashboard ให้ใส่ --keep
"""
import argparse
import json
import os
import sqlite3
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

try:  # คอนโซล Windows เป็น cp874 พิมพ์ไทย/อักขระพิเศษไม่ได้
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

BASE = Path(__file__).parent
sys.path.insert(0, str(BASE))
import config  # noqa: E402

TEXT = "ทดสอบแจ้งเตือน WearWise — ค่าก๊าซ 520 เกินเกณฑ์ (ข้อความทดสอบ)"


def _get(url, timeout=3):
    with urllib.request.urlopen(url, timeout=timeout) as resp:
        return resp.status, resp.read().decode("utf-8", "replace")


def _post(url, payload, timeout=20):
    req = urllib.request.Request(url, data=json.dumps(payload).encode("utf-8"),
                                 headers={"Content-Type": "application/json"},
                                 method="POST")
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return resp.status, resp.read().decode("utf-8", "replace")


def _mask(url):
    if not url:
        return "(ไม่ได้ตั้ง)"
    if "/webhooks/" not in url:
        return url
    head, tail = url.split("/webhooks/", 1)
    return head + "/webhooks/" + tail.split("/")[0] + "/…"


def _cloud_ready(cloud):
    try:
        status, _ = _get(cloud.rstrip("/") + "/health")
        return status < 500
    except Exception:
        return False


def _drop_event(db_path, text):
    """ลบ event ทดสอบออกจากสำเนาในเครื่อง (mirror_events/event)"""
    if not db_path.exists():
        return 0
    removed = 0
    con = sqlite3.connect(str(db_path), timeout=10)
    with con:
        for table in ("mirror_events", "event"):
            try:
                removed += con.execute(
                    "DELETE FROM %s WHERE text = ?" % table, (text,)).rowcount
            except sqlite3.OperationalError:
                pass
    con.close()
    return removed


def main():
    ap = argparse.ArgumentParser(description="ยิงข้อความทดสอบจริงเข้า Discord ผ่าน cloud")
    ap.add_argument("--cloud", default=config.env("CLOUD_URL", "http://127.0.0.1:8000"))
    ap.add_argument("--webhook", default=config.env("DISCORD_WEBHOOK_URL") or "",
                    help="Discord webhook URL (ถ้าไม่ใส่จะใช้จาก .env)")
    ap.add_argument("--keep", action="store_true", help="เก็บ event ทดสอบไว้ใน cloud.db")
    args = ap.parse_args()

    cloud = args.cloud.rstrip("/")
    if not args.webhook:
        print("ยังไม่ได้ตั้ง DISCORD_WEBHOOK_URL")
        print("  - สร้าง webhook ใน Discord (Edit Channel > Integrations > Webhooks) แล้วใส่ใน cloud/.env")
        print("    DISCORD_WEBHOOK_URL=https://discord.com/api/webhooks/<id>/<token>")
        print("  - หรือรัน:  python testnoti.py --webhook https://discord.com/api/webhooks/...")
        return 1

    # ให้ cloud ที่อาจถูกเปิดโดยสคริปต์นี้เห็น webhook ด้วย
    os.environ["DISCORD_WEBHOOK_URL"] = args.webhook
    print("cloud:", cloud)
    print("webhook:", _mask(args.webhook))

    proc = None
    if not _cloud_ready(cloud):
        print("cloud ยังไม่รัน — เปิดให้ชั่วคราว…")
        proc = subprocess.Popen([sys.executable, "app.py"], cwd=str(BASE),
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for _ in range(40):
            if _cloud_ready(cloud):
                break
            time.sleep(0.5)
        else:
            proc.terminate()
            print("cloud ไม่ขึ้นภายใน 20 วินาที (ลองรัน python app.py ดู error)")
            return 1

    try:
        status, raw = _post(cloud + "/cloud/events", {
            "kind": "gas", "text": TEXT, "node_id": "NA709"})
        try:
            payload = json.loads(raw)
        except ValueError:
            payload = {"ok": False, "notify": "", "raw": raw[:200]}
        result = payload.get("notify") or ""
        if result == "sent" and status < 300:
            print("ส่งเข้า Discord แล้ว (notify=sent) — เช็กข้อความในช่องนั้นได้เลย")
            code = 0
        elif result == "mock":
            print("cloud ตอบ notify=mock: cloud ไม่เห็น DISCORD_WEBHOOK_URL")
            print("  ถ้า cloud รันค้างอยู่จากที่อื่น ให้รีสตาร์ต cloud หลังใส่ .env แล้วลองใหม่")
            code = 1
        else:
            print("ส่งไม่สำเร็จ: HTTP %s · notify=%r" % (status, result))
            code = 1
        print("cloud ตอบ:", json.dumps(payload, ensure_ascii=False)[:300])
    except urllib.error.HTTPError as exc:
        print("cloud ปฏิเสธ: HTTP %s %s" % (exc.code, exc.read().decode("utf-8", "replace")[:200]))
        code = 1
    except Exception as exc:
        print("ยิงไม่สำเร็จ: %s" % exc)
        code = 1
    finally:
        if proc is not None:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()

    if args.keep:
        print("เก็บ event ทดสอบไว้ใน cloud.db (--keep)")
    else:
        removed = _drop_event(BASE / "cloud.db", TEXT)
        print("ลบ event ทดสอบออกจาก cloud.db แล้ว %d แถว" % removed)
    return code


if __name__ == "__main__":
    raise SystemExit(main())
