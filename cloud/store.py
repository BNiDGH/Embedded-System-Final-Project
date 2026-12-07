"""ชั้นเก็บข้อมูลดิบของ WearWise

รองรับ 3 โหมด เลือกอัตโนมัติตามค่าใน .env
  1. Google Sheets ผ่าน Apps Script Web App (GOOGLE_SCRIPT_URL;
     GOOGLE_SHEET_ID = สเปรดชีตปลายทาง ส่งไปกับทุกคำขอ)
  2. Google Sheets ผ่าน service account (GOOGLE_SHEET_ID + ไฟล์ JSON)
  3. SQLite ในเครื่อง (cloud.db) เมื่อยังไม่ตั้งค่าใด ๆ

โหมดที่ใช้ชีตจริงจะเขียนสำเนาลง SQLite ด้วย (mirror) และอ่านชีตในเธรดแยก
dashboard จึงไม่ต้องรอ Apps Script (ซึ่งใช้เวลา 2-5 วินาทีต่อครั้ง)
"""
import json
import math
import queue
import sqlite3
import threading
import time
from collections import Counter
from contextlib import closing
from datetime import datetime
from pathlib import Path

import config

RAW_COLS = ["ts", "iso", "node_id", "seq", "temp", "hum", "gas", "lux",
            "dist_cm", "person", "fan", "servo", "estop", "hop_ms", "note"]
EVENT_COLS = ["ts", "iso", "node_id", "kind", "text", "notify"]

BASE = Path(__file__).parent
# ใช้ไฟล์เดียวกับ app.py เพื่อให้ยอด uses กับแถวดิบอยู่ในฐานข้อมูลเดียวกัน
# (ตอนรันใน Docker ตั้ง WEARWISE_DB=/data/cloud.db ซึ่งเป็น volume ที่ไม่หาย)
LOCAL_DB = Path(config.env("WEARWISE_DB", str(BASE / "cloud.db")))
READ_TTL_S = float(config.env("CLOUD_READ_TTL_S", "8"))
HTTP_TIMEOUT_S = float(config.env("CLOUD_TIMEOUT_S", "20"))
SHEET_HISTORY_LIMIT = 4000  # /api/rows-per-minute ใช้สูงสุดเท่านี้


def _num(v):
    """Sheets/SQLite คืนค่ามาเป็นข้อความ แปลงกลับเป็นตัวเลข"""
    if v is None:
        return ""
    if isinstance(v, (int, float)):
        return v
    s = str(v).strip()
    if s == "":
        return ""
    try:
        return float(s) if ("." in s or "e" in s.lower()) else int(s)
    except ValueError:
        return s


def _stamp(row, cols):
    row = {c: row.get(c, "") for c in cols}
    ts = row.get("ts")
    try:
        row["ts"] = float(ts) if ts not in ("", None) else time.time()
    except (TypeError, ValueError):
        row["ts"] = time.time()
    if not math.isfinite(row["ts"]):
        row["ts"] = time.time()
    if not row.get("iso"):
        row["iso"] = datetime.fromtimestamp(row["ts"]).isoformat(timespec="seconds")
    return row


class _LocalTable:
    """โหมดสำรอง: ตาราง SQLite ที่ทำหน้าที่แทนชีต"""

    def __init__(self, name, cols):
        self.name, self.cols = name, cols
        self.detail = str(LOCAL_DB)
        with closing(sqlite3.connect(LOCAL_DB, timeout=10)) as con, con:
            con.execute("CREATE TABLE IF NOT EXISTS %s (%s)" % (
                name, ", ".join("%s NUMERIC" % c for c in cols)))

    def append(self, row):
        values = [row.get(c, "") for c in self.cols]
        with closing(sqlite3.connect(LOCAL_DB, timeout=10)) as con, con:
            con.execute("INSERT INTO %s (%s) VALUES (%s)" % (
                self.name, ", ".join(self.cols), ", ".join("?" * len(self.cols))), values)

    def rows(self, limit=50):
        with closing(sqlite3.connect(LOCAL_DB, timeout=10)) as con:
            con.row_factory = sqlite3.Row
            cur = con.execute("SELECT * FROM %s ORDER BY rowid DESC LIMIT ?" % self.name, (limit,))
            out = [{k: ("" if r[k] is None else r[k]) for k in r.keys()} for r in cur]
        out.reverse()
        return out

    def count(self):
        with closing(sqlite3.connect(LOCAL_DB, timeout=10)) as con:
            return con.execute("SELECT COUNT(*) FROM %s" % self.name).fetchone()[0]

    def count_and_unmatched(self, seen, key_for):
        if not seen:
            total = self.count()
            return total, total
        with closing(sqlite3.connect(LOCAL_DB, timeout=10)) as con:
            con.row_factory = sqlite3.Row
            total = unmatched = 0
            for row in con.execute("SELECT * FROM %s" % self.name):
                total += 1
                key = key_for(row)
                if seen[key]:
                    seen[key] -= 1
                else:
                    unmatched += 1
        return total, unmatched

    def clear(self):
        with closing(sqlite3.connect(LOCAL_DB, timeout=10)) as con, con:
            con.execute("DELETE FROM %s" % self.name)


class _ScriptError(Exception):
    """สคริปต์ตอบมาแบบที่ลองซ้ำไม่ได้ (ต้องแก้การตั้งค่า/โค้ดสคริปต์)"""


class _ScriptTable:
    """เรียก Apps Script Web App (apps_script.gs)

    ส่ง spreadsheet id + token ไปใน body ทุกครั้ง สคริปต์จึงไม่ต้องตั้ง
    SPREADSHEET_ID ใน Script properties ก็ได้ และอ่านผ่าน POST ได้เสมอ
    (เดิมอ่านด้วย GET เมื่อไม่มี token ซึ่งสคริปต์ตอบ error)
    """

    def __init__(self, url, name, token, spreadsheet=""):
        self.url, self.name, self.token = url, name, token
        self.spreadsheet = spreadsheet

    def _body(self, **extra):
        body = dict(extra)
        if self.token:
            body["token"] = self.token
        if self.spreadsheet:
            body["spreadsheet"] = self.spreadsheet
        return body

    def _request(self, **kwargs):
        import requests

        response = requests.request("POST", self.url, timeout=HTTP_TIMEOUT_S, **kwargs)
        response.raise_for_status()
        try:
            payload = response.json()
        except ValueError as exc:
            raise _ScriptError(
                "สคริปต์ตอบกลับไม่ใช่ JSON — ตรวจว่า Deploy เป็น Web app และ Who has access = Anyone"
            ) from exc
        if isinstance(payload, dict) and not payload.get("ok"):
            raise _ScriptError("สคริปต์ตอบ ok=false: %s" % payload.get("error"))
        return payload

    def append(self, row):
        payload = self._request(json=self._body(table=self.name, row=row))
        if not isinstance(payload, dict):
            raise _ScriptError("สคริปต์ตอบกลับการเขียนผิดรูปแบบ")

    def fetch(self):
        payload = self._request(json=self._body(
            table=self.name, action="read", limit=SHEET_HISTORY_LIMIT))
        rows = payload.get("rows") if isinstance(payload, dict) else payload
        if not isinstance(rows, list) or not all(isinstance(row, dict) for row in rows):
            raise _ScriptError("สคริปต์ตอบกลับรายการแถวผิดรูปแบบ")
        return rows


class _SheetTable:
    """แต่ละเธรดใช้ client ของตัวเอง โดยสร้างแท็บและหัวตารางเมื่อจำเป็น"""

    def __init__(self, open_sheet, name, cols):
        self.open_sheet, self.name, self.cols = open_sheet, name, cols
        self._clients = threading.local()
        self._setup_lock = threading.Lock()

    def _worksheet(self):
        import gspread

        ws = getattr(self._clients, "worksheet", None)
        if ws is None:
            sh = self.open_sheet()
            with self._setup_lock:
                try:
                    ws = sh.worksheet(self.name)
                except gspread.WorksheetNotFound:
                    ws = sh.add_worksheet(title=self.name, rows=2000, cols=max(len(self.cols), 12))
                if ws.row_values(1)[:len(self.cols)] != self.cols:
                    ws.update(values=[self.cols], range_name="A1")
            self._clients.worksheet = ws
        return ws

    def append(self, row):
        self._worksheet().append_row([row.get(c, "") for c in self.cols],
                                     value_input_option="RAW")

    def fetch(self):
        values = self._worksheet().get_all_values(value_render_option="UNFORMATTED_VALUE")
        if not values:
            return []
        return [dict(zip(values[0], row)) for row in values[1:] if any(cell != "" for cell in row)]


def _timestamp(row):
    ts = _num(row["ts"])
    return ts if isinstance(ts, (int, float)) and math.isfinite(ts) else 0


class _MirroredTable:
    """เก็บแถวรับเข้าใน SQLite และแยกงานอ่านกับเขียนชีตออกจาก HTTP handler"""

    def __init__(self, remote, name, cols):
        self.remote = remote
        self.cols = cols
        self.mirror = _LocalTable("mirror_" + name, cols)
        self._key_cols = ("node_id", "seq") if name == "raw" else ("node_id", "kind", "text", "notify")
        self.sent = 0
        self.failures = 0
        self.pending = 0
        self.last_error = ""
        self.read_error = ""
        self._cache = []
        self._cached_count = 0
        self._counted_local = 0
        self._generation = 0
        self._lock = threading.Lock()
        self._queue = queue.Queue()
        threading.Thread(target=self._worker, daemon=True).start()
        threading.Thread(target=self._refresh, daemon=True).start()

    def append(self, row):
        self.mirror.append(row)
        with self._lock:
            self.pending += 1
            self._queue.put(row)

    def _worker(self):
        while True:
            row = self._queue.get()
            error = ""
            for attempt in range(3):
                try:
                    self.remote.append(row)
                    error = ""
                    break
                except _ScriptError as exc:
                    error = str(exc)
                    break
                except Exception as exc:
                    error = type(exc).__name__
                    if attempt < 2:
                        time.sleep(1.5)
            with self._lock:
                self.pending -= 1
                if error:
                    self.failures += 1
                    self.last_error = error
                else:
                    self.sent += 1

    def _refresh(self):
        while True:
            with self._lock:
                generation = self._generation
            try:
                fetched = [{c: _num(row.get(c)) for c in self.cols} for row in self.remote.fetch()]
                fetched.sort(key=_timestamp)
                seen = Counter(self._key(row) for row in fetched)
                local_count, unmatched = self.mirror.count_and_unmatched(seen, self._key)
            except Exception as exc:
                with self._lock:
                    self.read_error = str(exc) if isinstance(exc, _ScriptError) else type(exc).__name__
            else:
                with self._lock:
                    if generation == self._generation:
                        self._cache = fetched
                        self._cached_count = len(fetched) + unmatched
                        self._counted_local = local_count
                        self.read_error = ""
            time.sleep(READ_TTL_S)

    def _key(self, row):
        # Google Sheets can round sub-millisecond precision in Unix timestamps.
        return (round(_timestamp(row), 3), *(_num(row[c]) for c in self._key_cols))

    def rows(self, limit=50):
        if limit <= 0:
            return []
        with self._lock:
            # ชีตอ่านไม่ได้ = ใช้สำเนาในเครื่อง (cloud.db) ล้วน ไม่ผสมแคชเก่า
            sheet = [] if self.read_error else self._cache[-limit:]
        local = self.mirror.rows(limit)
        # Match one local copy per sheet row so repeated events keep their multiplicity.
        seen = Counter(self._key(row) for row in sheet)
        merged = sheet.copy()
        for row in local:
            key = self._key(row)
            if seen[key]:
                seen[key] -= 1
            else:
                merged.append(row)
        merged.sort(key=_timestamp)
        return merged[-limit:]

    def count(self):
        with self._lock:
            if self.read_error:
                # ชีตล่ม: นับจากสำเนาในเครื่องเท่านั้น (ยอดไม่หายและไม่ซ้ำ)
                return self.mirror.count()
            # Rows added since the refresh are already in SQLite.
            return self._cached_count + self.mirror.count() - self._counted_local

    def clear(self):
        with self._lock:
            self.mirror.clear()
            self._generation += 1
            self._cached_count = len(self._cache)
            self._counted_local = 0


class Store:
    def __init__(self):
        # Let HTTP handlers write while the background reader reconciles the mirror.
        with closing(sqlite3.connect(LOCAL_DB, timeout=10)) as con:
            con.execute("PRAGMA journal_mode=WAL")

        self.kind, self.detail, self.error = "local", str(LOCAL_DB), ""
        choice = config.env("CLOUD_BACKEND", "auto").lower()
        script_url = config.env("GOOGLE_SCRIPT_URL") or config.env("GOOGLE_SHEETS_WEBAPP_URL")

        if choice in ("auto", "script") and script_url:
            token = config.env("GOOGLE_SCRIPT_TOKEN")
            # GOOGLE_SHEET_ID ในโหมด script = ชี้ไปยังสเปรดชีตปลายทาง
            sheet_id = config.env("GOOGLE_SHEET_ID", "")
            self.raw = _MirroredTable(_ScriptTable(script_url, "raw", token, sheet_id),
                                      "raw", RAW_COLS)
            self.events = _MirroredTable(_ScriptTable(script_url, "events", token, sheet_id),
                                         "events", EVENT_COLS)
            self.kind = "script"
            self.detail = "Google Sheets ผ่าน Apps Script" + (" · %s" % sheet_id if sheet_id else "")
            return
        if choice == "script":
            raise RuntimeError("CLOUD_BACKEND=script แต่ยังไม่ได้ตั้ง GOOGLE_SCRIPT_URL")

        if choice in ("auto", "sheets"):
            # ไม่พยายามต่อ service account เลยถ้ายังไม่ได้ตั้งค่า (กัน error รบกวน dashboard)
            configured = bool(config.env("GOOGLE_SHEET_ID") or
                              config.env("GOOGLE_SERVICE_ACCOUNT_JSON"))
            if choice == "sheets" or configured:
                try:
                    self._use_service_account()
                    self.kind = "sheets"
                    return
                except Exception as e:
                    self.error = "%s: %s" % (type(e).__name__, e)
                    if choice == "sheets":
                        raise

        self.raw = _LocalTable("raw", RAW_COLS)
        self.events = _LocalTable("event", EVENT_COLS)
        self.detail = self.raw.detail

    def _use_service_account(self):
        import gspread
        from google.oauth2.service_account import Credentials

        sheet_id = config.env("GOOGLE_SHEET_ID")
        if not sheet_id:
            raise RuntimeError("ยังไม่ได้ตั้ง GOOGLE_SHEET_ID ใน .env")

        raw_json = config.env("GOOGLE_SERVICE_ACCOUNT_JSON")
        if raw_json:
            info = json.loads(raw_json)
        else:
            path = Path(config.env("GOOGLE_SERVICE_ACCOUNT_FILE", "service-account.json"))
            if not path.is_absolute():
                path = BASE / path
            if not path.exists():
                raise FileNotFoundError(str(path))
            info = json.loads(path.read_text(encoding="utf-8"))

        scopes = ["https://www.googleapis.com/auth/spreadsheets"]
        Credentials.from_service_account_info(info, scopes=scopes)

        def open_sheet():
            creds = Credentials.from_service_account_info(info, scopes=scopes)
            client = gspread.authorize(creds)
            client.set_timeout(HTTP_TIMEOUT_S)
            return client.open_by_key(sheet_id)

        raw_tab = config.env("GOOGLE_SHEET_TAB", "raw")
        events_tab = config.env("GOOGLE_SHEET_EVENTS_TAB", "events")
        self.raw = _MirroredTable(_SheetTable(open_sheet, raw_tab, RAW_COLS), "raw", RAW_COLS)
        self.events = _MirroredTable(_SheetTable(open_sheet, events_tab, EVENT_COLS), "events", EVENT_COLS)
        self.detail = sheet_id

    def append_row(self, row):
        self.raw.append(_stamp(row, RAW_COLS))

    def append_event(self, row):
        self.events.append(_stamp(row, EVENT_COLS))

    def info(self):
        backend = {"script": "Google Sheets (Apps Script)",
                   "sheets": "Google Sheets (service account)"}.get(
                       self.kind, "SQLite (สำรองในเครื่อง)")
        errors = [self.error] if self.error else []
        if self.kind != "local":
            for name, table in (("raw", self.raw), ("events", self.events)):
                read_error, write_error = table.read_error, table.last_error
                if read_error:
                    errors.append("อ่าน Google Sheets (%s) ไม่สำเร็จ: %s — ใช้สำเนาในเครื่อง (cloud.db) แทน" %
                                  (name, read_error))
                if write_error:
                    errors.append("เขียน Google Sheets (%s) ไม่สำเร็จ %d ครั้ง: %s" %
                                  (name, table.failures, write_error))
        return {"backend": backend, "detail": self.detail, "error": " · ".join(errors),
                "rows": self.raw.count(),
                "pending": getattr(self.raw, "pending", 0),
                "sent": getattr(self.raw, "sent", 0)}

    def reset(self):
        """ล้างข้อมูลได้เฉพาะโหมดสำรอง (ชีตจริงต้องลบแถวเองใน Google Sheets)"""
        if self.kind in ("local", "script"):
            self.raw.clear()
            self.events.clear()
            return self.kind == "local"
        return False
