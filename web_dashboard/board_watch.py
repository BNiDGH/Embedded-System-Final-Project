"""WearWise — หน้าต่างบอกว่าตอนนี้บอร์ดไหนต่อ Wi-Fi และส่งข้อมูลเข้ามาแล้วบ้าง

อ่านจาก cloud (/api/state) ทุก 2-3 วินาที แล้วแสดง
  - บอร์ดที่ออนไลน์ (ส่งข้อมูลภายใน ONLINE_WINDOW_S ของ cloud)
  - บอร์ดที่ออฟไลน์ พร้อมเวลาที่เคยเห็นล่าสุด
ถ้ายังไม่มีบอร์ดไหนออนไลน์เลย จะเด้งป๊อปเตือน (ซ้ำได้ทุก --alert-every วินาที)

รัน (ในโฟลเดอร์ web_dashboard/):
    python board_watch.py
    python board_watch.py --cloud http://192.168.1.50:8000
    python board_watch.py --once          # พิมพ์ครั้งเดียวแล้วจบ (ไม่เปิดหน้าต่าง)
    python board_watch.py --no-popup      # ไม่เด้งกล่องเตือน แค่ตัวหนังสือแดง
    python board_watch.py --minutes 5     # ปิดเองหลัง 5 นาที

ใช้ tkinter + urllib จาก Python มาตรฐาน — ไม่ต้องติดตั้งอะไรเพิ่ม
"""

import argparse
import json
import sys
import time
import urllib.request

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

try:
    import config

    DEFAULT_CLOUD = getattr(config, "CLOUD_URL", "http://127.0.0.1:8000")
    DEFAULT_TIMEOUT = float(getattr(config, "HTTP_TIMEOUT_S", 4))
    DEFAULT_TOKEN = getattr(config, "UPLINK_TOKEN", "")
except Exception:  # รันจากที่อื่นก็ยังใช้ได้
    DEFAULT_CLOUD = "http://127.0.0.1:8000"
    DEFAULT_TIMEOUT = 4.0
    DEFAULT_TOKEN = ""


def _age(seconds):
    if seconds is None:
        return "ไม่เคยส่งข้อมูล"
    if seconds < 120:
        return "%.0f วินาทีที่แล้ว" % seconds
    if seconds < 7200:
        return "%.0f นาทีที่แล้ว" % (seconds / 60.0)
    return "%.1f ชั่วโมงที่แล้ว" % (seconds / 3600.0)


def load_state(cloud_url, timeout, token=""):
    url = cloud_url.rstrip("/") + "/api/state"
    req = urllib.request.Request(url)
    if token:
        req.add_header("X-Auth-Token", token)
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return json.loads(resp.read().decode("utf-8", errors="replace"))


def boards_from_state(state):
    """คืนรายการบอร์ดทั้งหมด (รวม gateway) จาก /api/state"""
    out = []
    for n in state.get("nodes", []):
        out.append({
            "id": str(n.get("id") or "?"),
            "role": "gateway" if n.get("role") == "gateway" else "sensor",
            "board": n.get("board") or "ESP32",
            "online": bool(n.get("online")),
            "age_s": n.get("age_s"),
            "note": ((n.get("last") or {}).get("note") or ""),
        })
    return out


def online_ids(boards):
    return [b["id"] for b in boards if b["online"]]


def headline(boards):
    live = online_ids(boards)
    if live:
        return ("ออนไลน์ %d บอร์ด: %s" % (len(live), ", ".join(live)), True)
    return ("ยังไม่มีบอร์ดใดต่อ Wi-Fi / ส่งข้อมูลเข้ามา", False)


def print_once(cloud_url, timeout, token):
    try:
        state = load_state(cloud_url, timeout, token)
    except Exception as exc:
        print("ต่อ cloud ไม่ได้: %s" % exc)
        return 1
    boards = boards_from_state(state)
    text, ok = headline(boards)
    print(text)
    for b in boards:
        print("  %-8s %-8s %-8s %s" % (
            b["id"], b["role"], b["board"],
            ("ออนไลน์" if b["online"] else "ออฟไลน์") + " — " + _age(b["age_s"])))
    return 0 if ok else 1


class BoardWindow:
    def __init__(self, args):
        import tkinter as tk
        from tkinter import ttk

        self.tk = tk
        self.args = args
        self.root = tk.Tk()
        self.root.title("WearWise — บอร์ดที่ต่อ Wi-Fi")
        self.root.geometry("640x330")
        self.root.minsize(520, 260)
        if args.always_on_top:
            self.root.attributes("-topmost", True)

        self.head = tk.Label(self.root, text="กำลังอ่านข้อมูล ...", font=("Segoe UI", 13, "bold"),
                             anchor="w", padx=12, pady=10)
        self.head.pack(fill="x")

        cols = ("id", "role", "board", "state", "note")
        self.tree = ttk.Treeview(self.root, columns=cols, show="headings", height=8)
        for key, label, width in (("id", "บอร์ด", 90), ("role", "บทบาท", 80),
                                  ("board", "ฮาร์ดแวร์", 90), ("state", "สถานะ", 200),
                                  ("note", "หมายเหตุ", 160)):
            self.tree.heading(key, text=label)
            self.tree.column(key, width=width, anchor="w")
        self.tree.pack(fill="both", expand=True, padx=12)

        self.foot = tk.Label(self.root, text="", anchor="w", padx=12, fg="#666")
        self.foot.pack(fill="x", pady=(4, 8))

        self.alerted_at = 0.0
        self.closed = False
        self.root.protocol("WM_DELETE_WINDOW", self.close)
        if args.minutes > 0:
            self.root.after(int(args.minutes * 60000), self.close)
        self.refresh()

    def close(self):
        self.closed = True
        self.root.destroy()

    def refresh(self):
        if self.closed:
            return
        try:
            state = load_state(self.args.cloud, self.args.timeout, self.args.token)
        except Exception as exc:
            self.head.config(text="ต่อ cloud ไม่ได้: %s" % exc, fg="#b00020")
            self.foot.config(text="ตรวจว่า cloud รันอยู่และ IP ถูก: %s" % self.args.cloud)
            self.root.after(int(self.args.poll * 1000), self.refresh)
            return

        boards = boards_from_state(state)
        text, ok = headline(boards)
        self.head.config(text=text, fg="#0a7a2f" if ok else "#b00020")

        self.tree.delete(*self.tree.get_children())
        for b in boards:
            state_txt = ("ออนไลน์" if b["online"] else "ออฟไลน์") + " — " + _age(b["age_s"])
            self.tree.insert("", "end", values=(b["id"], b["role"], b["board"],
                                                state_txt, b["note"]))
        self.foot.config(text="cloud %s · อัปเดต %s · เช็คทุก %.0f วิ" % (
            self.args.cloud, time.strftime("%H:%M:%S"), self.args.poll))

        if not ok:
            self.alert(boards)
        else:
            self.alerted_at = 0.0  # กลับมาออนไลน์แล้ว ให้เด้งใหม่ได้ถ้าหลุดอีก
        self.root.after(int(self.args.poll * 1000), self.refresh)

    def alert(self, boards):
        now = time.time()
        if self.args.no_popup or not self.args.alert_every:
            return
        if self.alerted_at and now - self.alerted_at < self.args.alert_every:
            return
        self.alerted_at = now
        try:
            import winsound
            winsound.MessageBeep(winsound.MB_ICONWARNING)
        except Exception:
            self.root.bell()
        from tkinter import messagebox
        last = []
        for b in boards:
            last.append("%s — %s" % (b["id"], _age(b["age_s"])))
        detail = ("\n".join(last) if last else "cloud ยังไม่รู้จักบอร์ดใดเลย")
        messagebox.showwarning(
            "WearWise: ยังไม่มีบอร์ดต่อ Wi-Fi",
            "ยังไม่มีบอร์ดใดส่งข้อมูลเข้ามาในช่วงเวลาที่ cloud ถือว่าออนไลน์\n\n"
            + detail +
            "\n\nถ้าบอร์ดเพิ่งเปิด รอ 10-20 วินาที\n"
            "ถ้ายังเงียบ: ดูช่อง Wi-Fi/NODE_CHANNEL หรือใช้ NODE_UPLOAD 1\n"
            "(รายละเอียดใน board/README.md หัวข้อ \"ถ้า node ไม่ส่งข้อมูล\")",
            parent=self.root)

    def run(self):
        self.root.mainloop()


def main():
    ap = argparse.ArgumentParser(description="บอกว่าบอร์ดไหนต่อ Wi-Fi/ส่งข้อมูลอยู่ (cloud /api/state)")
    ap.add_argument("--cloud", default=DEFAULT_CLOUD, help="base URL ของ cloud API")
    ap.add_argument("--token", default=DEFAULT_TOKEN, help="X-Auth-Token ถ้า cloud เปิดตรวจ")
    ap.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT)
    ap.add_argument("--poll", type=float, default=3, help="ดึงข้อมูลทุกกี่วินาที")
    ap.add_argument("--alert-every", type=float, default=60,
                    help="เด้งป๊อปเตือนซ้ำทุกกี่วินาที (0 = เด้งครั้งเดียว)")
    ap.add_argument("--no-popup", action="store_true", help="ไม่ต้องเด้งกล่องเตือน")
    ap.add_argument("--always-on-top", action="store_true", help="ให้หน้าต่างอยู่บนสุด")
    ap.add_argument("--minutes", type=float, default=0, help="ปิดเองหลัง N นาที (0 = จนกดปิด)")
    ap.add_argument("--once", action="store_true", help="พิมพ์ผลครั้งเดียวแล้วจบ")
    args = ap.parse_args()

    if args.once:
        return print_once(args.cloud, args.timeout, args.token)

    BoardWindow(args).run()
    return 0


if __name__ == "__main__":
    sys.exit(main())
