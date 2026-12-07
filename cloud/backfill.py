"""ส่งแถวที่ค้างอยู่ใน mirror (SQLite) ขึ้น Google Sheets

ใช้เมื่อ cloud เคยเขียนไม่ถึงชีต (เช่น ยังไม่ได้ตั้ง token หรือสคริปต์ตอบ error)
แล้วอยากซิงก์ย้อนหลัง: อ่านแถวทั้งหมดใน mirror_raw/mirror_events เทียบกับแถว
ที่อยู่ในชีตด้วย key เดียวกับ store.py (ts ปัด 3 ตำแหน่ง + node_id + seq)
แล้ว append เฉพาะแถวที่ชีตยังไม่มี — รันซ้ำได้ ไม่ทำให้เกิดแถวซ้ำ

สคริปต์เดิมรับได้ทีละแถว จึงใช้ requests.Session ต่อเดียว (keep-alive) ลดเวลา
ต่อแถวจาก ~4 วิ เหลือ ~2.5 วิ และลองซ้ำเมื่อ Windows ตัด connection (WinError 10013)

รัน (ต้องมี GOOGLE_SCRIPT_URL/TOKEN/SHEET_ID ใน cloud/.env เหมือน cloud):
    python cloud/backfill.py --dry-run          # ดูว่าจะส่งกี่แถว ไม่เขียนจริง
    python cloud/backfill.py                    # ซิงก์ทั้ง raw + events
    python cloud/backfill.py --table raw        # เฉพาะตารางเดียว
    python cloud/backfill.py --limit 50         # ทำทีละน้อย (รันซ้ำได้)
"""
import argparse
import sqlite3
import sys
import time
from collections import Counter
from contextlib import closing
from pathlib import Path

BASE = Path(__file__).resolve().parent
sys.path.insert(0, str(BASE))

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

import config  # noqa: E402
import store  # noqa: E402


def mirror_rows(name, cols):
    """แถวทั้งหมดใน mirror เรียงจากเก่าไปใหม่ (ส่งขึ้นชีตตามลำดับเวลา)"""
    with closing(sqlite3.connect(store.LOCAL_DB, timeout=10)) as con:
        con.row_factory = sqlite3.Row
        try:
            cur = con.execute("SELECT * FROM mirror_%s ORDER BY rowid" % name)
        except sqlite3.OperationalError:
            return []
        return [{c: ("" if r[c] is None else r[c]) for c in cols} for r in cur]


def missing_rows(table, cols):
    """แถวใน mirror ที่ยังไม่มีในชีต (คูณจำนวนตามจำนวนครั้งที่เกิดซ้ำ)"""
    sheet = table.remote.fetch()
    seen = Counter(table._key(row) for row in sheet)
    local = mirror_rows(table.remote.name, cols)
    missing = []
    for row in local:
        key = table._key(row)
        if seen[key] > 0:
            seen[key] -= 1  # แถวนี้อยู่ในชีตแล้ว
        else:
            missing.append(row)
    return len(sheet), len(local), missing


def send(session, table, row, cols, attempts=4):
    """ส่งหนึ่งแถวแบบมี retry/backoff (สคริปต์เดิมรองรับทีละแถว)"""
    body = table.remote._body(table=table.remote.name,
                              row={c: row.get(c, "") for c in cols})
    last = ""
    for attempt in range(attempts):
        try:
            response = session.post(table.remote.url, json=body, timeout=store.HTTP_TIMEOUT_S)
            response.raise_for_status()
            payload = response.json()
            if isinstance(payload, dict) and payload.get("ok") is False:
                raise store._ScriptError(str(payload.get("error")))
            return True, ""
        except store._ScriptError as exc:
            raise  # ตั้งค่า/token ผิด — ไม่มีประโยชน์ที่จะลองซ้ำ
        except Exception as exc:
            last = "%s: %s" % (type(exc).__name__, str(exc)[:120])
            if attempt < attempts - 1:
                time.sleep(1.5 * (attempt + 1))  # 1.5s, 3s, 4.5s
    return False, last


def main():
    ap = argparse.ArgumentParser(description="ซิงก์แถวที่ค้างใน mirror ขึ้น Google Sheets")
    ap.add_argument("--dry-run", action="store_true", help="ไม่เขียนจริง แค่รายงานจำนวน")
    ap.add_argument("--table", choices=["raw", "events"], help="ทำเฉพาะตารางที่เลือก")
    ap.add_argument("--delay", type=float, default=0.0, help="หน่วงเพิ่มระหว่างแถว (วินาที)")
    ap.add_argument("--limit", type=int, default=0, help="ส่งสูงสุดกี่แถว (0 = ทั้งหมด)")
    a = ap.parse_args()

    st = store.Store()
    if st.kind != "script":
        print("โหมดปัจจุบันคือ %r — ต้องเป็น script (Apps Script) ก่อนจึงจะซิงก์ได้" % st.kind)
        return 1
    print("ปลายทาง: %s" % st.detail)
    print("mirror : %s" % store.LOCAL_DB, flush=True)

    targets = [("raw", st.raw, store.RAW_COLS), ("events", st.events, store.EVENT_COLS)]
    if a.table:
        targets = [t for t in targets if t[0] == a.table]

    import requests  # ใช้ session เดียวทั้งรอบ ลด handshake และอาการ WinError 10013
    session = requests.Session()

    total_sent = total_fail = 0
    for name, table, cols in targets:
        sheet_n, local_n, todo = missing_rows(table, cols)
        print("\n[%s] ในชีต %d แถว · ใน mirror %d แถว · ต้องส่งเพิ่ม %d แถว"
              % (name, sheet_n, local_n, len(todo)), flush=True)
        if a.limit:
            todo = todo[:a.limit]
            print("      จำกัดที่ %d แถวรอบนี้" % len(todo), flush=True)
        if a.dry_run or not todo:
            continue

        sent = fail = streak = 0
        started = time.time()
        for i, row in enumerate(todo, 1):
            ok, why = send(session, table, row, cols)
            if ok:
                sent += 1
                streak = 0
            else:
                fail += 1
                streak += 1
                print("  [!!] แถว %d (node_id=%s seq=%s) พลาด: %s"
                      % (i, row.get("node_id", ""), row.get("seq", ""), why), flush=True)
                if streak >= 8:  # connection ถูกตัดเป็นชุด — พักแล้วไปต่อ
                    print("  พัก 30 วิ หลังพลาดติดกัน %d แถว" % streak, flush=True)
                    time.sleep(30)
                    streak = 0
                    session = requests.Session()
                if fail > 50:
                    print("  หยุด: พลาดเกิน 50 แถว — ตรวจการตั้งค่าก่อน", flush=True)
                    break
            if i % 20 == 0 or i == len(todo):
                rate = i / max(0.001, time.time() - started)
                left = (len(todo) - i) / max(0.001, rate)
                print("  ... %d/%d · ส่งแล้ว %d พลาด %d · %.2f แถว/วิ · เหลือ ~%.0f นาที"
                      % (i, len(todo), sent, fail, rate, left / 60), flush=True)
            if a.delay:
                time.sleep(a.delay)
        total_sent += sent
        total_fail += fail
        print("  สรุป [%s]: ส่ง %d แถว · พลาด %d แถว · ใช้เวลา %.0f วิ"
              % (name, sent, fail, time.time() - started), flush=True)

    print("\nรวม: ส่ง %d แถว · พลาด %d แถว" % (total_sent, total_fail), flush=True)
    if total_sent and not a.dry_run:
        for name, table, cols in targets:
            sheet_n, local_n, todo = missing_rows(table, cols)
            print("ตรวจซ้ำ [%s]: ชีต %d แถว · mirror %d · ยังขาด %d"
                  % (name, sheet_n, local_n, len(todo)), flush=True)
    return 0 if total_fail == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
