"""WearWise — แผงควบคุม + แจ้งเตือน (ใช้แทนพัดลมตอนยังไม่มีรีเลย์)

หน้าต่างเดียวทำ 3 อย่าง
  1) แผงควบคุม: ปุ่มหยุดฉุกเฉิน / ปลดล็อก ส่งไป cloud ผ่าน WiFi
  2) แจ้งเตือนบนจอ: เด้งทุก --every วินาที (ค่าเริ่มต้น 60) เมื่อมีเรื่องต้องรู้
  3) ส่งต่อเข้าโทรศัพท์: Discord webhook และ/หรือ LINE Messaging API

เงื่อนไขที่แจ้งเตือน
  - ความชื้น >= hum_on หรือก๊าซ >= gas_on  → "ควรเปิดพัดลม"
  - node / gateway ขาดการติดต่อ (ข้อมูลเก่าเกิน ONLINE_WINDOW_S)
  - หยุดฉุกเฉิน (estop) ทำงานอยู่
  - ต่อ cloud ไม่ได้เลย (URL ผิด / cloud ไม่ได้รัน / คนละวง WiFi)

รัน (ในโฟลเดอร์ web_dashboard/):
    python popup_watch.py
    python popup_watch.py --cloud http://192.168.1.50:8000
    python popup_watch.py --test
    python popup_watch.py --once

ตั้ง push (ใส่ใน web_dashboard/.env หรือ environment)
    DISCORD_WEBHOOK_URL=https://discord.com/api/webhooks/...
    LINE_CHANNEL_ACCESS_TOKEN=...        # Messaging API (LINE Notify ปิดบริการแล้ว)
    LINE_TO=Uxxxxxxxxxxxxxxxx             # userId / groupId ที่จะส่งหา
    PUSH_EVERY_S=300                      # ส่งซ้ำเรื่องเดิมทุกกี่วินาที

ใช้ tkinter + urllib จาก Python มาตรฐาน — ไม่ต้องติดตั้งอะไรเพิ่ม
"""

import argparse
import json
import os
import sys
import threading
import time
import urllib.error
import urllib.request

try:  # คอนโซล Windows บางตัวพิมพ์ไทยไม่ได้ ทำให้ไม่ล้ม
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


def _num(value):
    try:
        return float(value)
    except (TypeError, ValueError):
        return None


def _age(seconds):
    if seconds is None:
        return "ไม่เคยส่งข้อมูล"
    if seconds < 120:
        return "%.0f วินาทีที่แล้ว" % seconds
    if seconds < 7200:
        return "%.0f นาทีที่แล้ว" % (seconds / 60.0)
    return "%.1f ชั่วโมงที่แล้ว" % (seconds / 3600.0)


def _request(url, data=None, headers=None, timeout=5.0, method=None):
    body = None
    hdrs = {"Content-Type": "application/json"}
    if headers:
        hdrs.update(headers)
    if data is not None:
        body = json.dumps(data).encode("utf-8")
    req = urllib.request.Request(url, data=body, headers=hdrs,
                                 method=method or ("POST" if body else "GET"))
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        raw = resp.read().decode("utf-8", errors="replace")
        return resp.status, raw


def load_state(cloud_url, timeout):
    url = cloud_url.rstrip("/") + "/api/state"
    with urllib.request.urlopen(url, timeout=timeout) as resp:
        return json.loads(resp.read().decode("utf-8"))


def send_estop(cloud_url, token, on, timeout=6.0):
    """POST /api/estop — คืนข้อความสั้น ๆ ให้แสดงบนหน้าต่าง"""
    headers = {"X-Auth-Token": token} if token else {}
    try:
        status, raw = _request(cloud_url.rstrip("/") + "/api/estop",
                               data={"on": bool(on)}, headers=headers, timeout=timeout)
        try:
            payload = json.loads(raw)
        except ValueError:
            payload = {"ok": status < 300}
        if payload.get("ok"):
            return True, ("ส่งคำสั่งแล้ว: %s"
                          % ("พัดลมถูกตัด (E-stop)" if on else "ปลดล็อก E-stop แล้ว"))
        return False, "cloud ตอบ: %s" % (payload.get("error") or raw[:120])
    except Exception as exc:
        return False, "ส่งไม่ได้: %s" % exc


def push_discord(url, text):
    try:
        status, _ = _request(url, data={"content": text[:1900]}, timeout=8)
        return "sent" if status < 300 else "failed(%d)" % status
    except urllib.error.HTTPError as exc:
        return "failed(%d)" % exc.code
    except Exception:
        return "failed"


def push_line(token, to, text):
    try:
        status, _ = _request(
            "https://api.line.me/v2/bot/message/push",
            data={"to": to, "messages": [{"type": "text", "text": text[:4900]}]},
            headers={"Authorization": "Bearer %s" % token},
            timeout=8,
        )
        return "sent" if status < 300 else "failed(%d)" % status
    except urllib.error.HTTPError as exc:
        return "failed(%d)" % exc.code
    except Exception:
        return "failed"


class Notifier:
    """ส่งข้อความไปมือถือ ไม่ให้สแปม: ส่งซ้ำเรื่องเดิมทุก --notify-every วินาที"""

    def __init__(self, discord_url="", line_token="", line_to="", every=300.0):
        self.discord_url = discord_url or ""
        self.line_token = line_token or ""
        self.line_to = line_to or ""
        self.every = max(30.0, float(every))
        self.last_sig = None
        self.last_sent = 0.0

    @property
    def enabled(self):
        return bool(self.discord_url) or bool(self.line_token and self.line_to)

    def describe(self):
        parts = []
        if self.discord_url:
            parts.append("Discord")
        if self.line_token and self.line_to:
            parts.append("LINE")
        return " + ".join(parts) if parts else "ปิด"

    def maybe_send(self, alerts, summary, cloud_url, now):
        if not self.enabled or not alerts:
            return ""
        signature = "|".join(alerts)
        if signature == self.last_sig and (now - self.last_sent) < self.every:
            return ""
        text = build_message(alerts, summary, cloud_url)
        results = []
        if self.discord_url:
            results.append("discord:%s" % push_discord(self.discord_url, text))
        if self.line_token and self.line_to:
            results.append("line:%s" % push_line(self.line_token, self.line_to, text))
        self.last_sig, self.last_sent = signature, now
        return " ".join(results)


def build_message(alerts, summary, cloud_url):
    lines = ["WearWise แจ้งเตือน (%s)" % time.strftime("%d/%m %H:%M")]
    lines += ["- %s" % a for a in alerts]
    if summary:
        lines.append("")
        lines.append(summary)
    if any("cloud" in a for a in alerts):
        lines.append("")
        lines.append("ตรวจ: cloud รันอยู่ไหม / IP พอร์ต %s / ต่อ WiFi วงเดียวกัน" % cloud_url)
    return "\n".join(lines)


def collect_alerts(state, cloud_url):
    """คืน (รายการแจ้งเตือน, บรรทัดสรุปค่าเซนเซอร์) — ถ้าไม่มีอะไรผิดปกติคืน ([], ...)"""
    if state is None:
        return ([
            "ต่อ cloud ไม่ได้: %s" % cloud_url,
            "เช็กว่า cloud รันอยู่ (uvicorn app:app --port 8000) และ IP/พอร์ตตรงกัน",
            "ถ้าอยู่ต่างเครื่อง ต้องเปิด firewall และต่อ WiFi วงเดียวกัน",
        ], "")

    th = state.get("thresholds") or {}
    hum_on = _num(th.get("hum_on")) or 75.0
    gas_on = _num(th.get("gas_on")) or 450.0

    alerts = []
    summary = []
    nodes = state.get("nodes") or []
    gateway = state.get("gateway") or {}

    for node in nodes:
        nid = str(node.get("id") or "?")
        last = node.get("last") or {}
        if not node.get("online"):
            if last or node.get("age_s") is not None:
                alerts.append("node %s ขาดการติดต่อ (ข้อมูลล่าสุด %s)"
                              % (nid, _age(_num(node.get("age_s")))))
            continue

        hum, gas, temp = _num(last.get("hum")), _num(last.get("gas")), _num(last.get("temp"))
        if hum is None and gas is None:
            continue
        summary.append("%s: ความชื้น %s%% · ก๊าซ %s · อุณหภูมิ %s °C"
                       % (nid,
                          "%.0f" % hum if hum is not None else "-",
                          "%.0f" % gas if gas is not None else "-",
                          "%.1f" % temp if temp is not None else "-"))
        if hum is not None and hum >= hum_on:
            alerts.append("ความชื้น %.0f%% ถึงเกณฑ์เปิดพัดลม (>= %.0f%%)" % (hum, hum_on))
        if gas is not None and gas >= gas_on:
            alerts.append("ค่าก๊าซ %.0f ถึงเกณฑ์เปิดพัดลม (>= %.0f)" % (gas, gas_on))

    if gateway and not gateway.get("online"):
        alerts.append("gateway ขาดการติดต่อ (ข้อมูลล่าสุด %s)"
                      % _age(_num(gateway.get("age_s"))))

    last_gw = gateway.get("last") or {}
    if _num(last_gw.get("estop")) == 1:
        alerts.append("หยุดฉุกเฉิน (E-stop) ทำงานอยู่ — พัดลมถูกตัด")

    if not nodes and not gateway:
        alerts.append("ยังไม่มีข้อมูลจากบอร์ดเลย (gateway ยังไม่ส่งแถวแรกขึ้น cloud)")

    return alerts, " · ".join(summary)


class Panel:
    """หน้าต่างเดียว: สถานะ + รายการแจ้งเตือน + ปุ่มหยุดฉุกเฉิน"""

    MUTE_SECONDS = 600

    def __init__(self, cloud_url, token, notifier):
        import tkinter as tk
        from tkinter import messagebox

        self.tk = tk
        self.messagebox = messagebox
        self.cloud_url = cloud_url
        self.token = token
        self.notifier = notifier
        self.busy = False
        self.snooze_until = 0.0

        self.root = tk.Tk()
        self.root.title("WearWise — แผงควบคุม + แจ้งเตือน")
        self.root.geometry("580x470")
        self.root.minsize(460, 360)

        head = tk.Frame(self.root)
        head.pack(fill="x", padx=14, pady=(12, 0))
        tk.Label(head, text="WearWise", font=("Segoe UI", 16, "bold")).pack(side="left")
        self.when = tk.Label(head, text="", font=("Segoe UI", 9), fg="#666")
        self.when.pack(side="right")

        self.status = tk.Label(self.root, text="กำลังเชื่อมต่อ cloud…",
                               font=("Segoe UI", 12, "bold"), anchor="w", fg="#2f7d32")
        self.status.pack(fill="x", padx=14, pady=(4, 0))

        self.summary = tk.Label(self.root, text="", font=("Segoe UI", 9), fg="#555",
                                anchor="w", justify="left", wraplength=540)
        self.summary.pack(fill="x", padx=14)

        self.body = tk.Text(self.root, height=11, wrap="word", relief="flat",
                            font=("Segoe UI", 11), background="#f7f7f7")
        self.body.pack(fill="both", expand=True, padx=14, pady=8)
        self.body.configure(state="disabled")

        self.note = tk.Label(self.root, text="", font=("Segoe UI", 9), fg="#666",
                             anchor="w", justify="left", wraplength=540)
        self.note.pack(fill="x", padx=14)

        bar = tk.Frame(self.root)
        bar.pack(fill="x", padx=14, pady=(6, 12))
        self.estop_btn = tk.Button(bar, text="หยุดฉุกเฉิน", width=16,
                                   font=("Segoe UI", 10, "bold"),
                                   bg="#b3261e", fg="white",
                                   activebackground="#8c1d18", activeforeground="white",
                                   command=lambda: self.ask_estop(True))
        self.estop_btn.pack(side="left")
        self.release_btn = tk.Button(bar, text="ปลดล็อก", width=12,
                                     command=lambda: self.ask_estop(False))
        self.release_btn.pack(side="left", padx=(8, 0))
        tk.Button(bar, text="เงียบ 10 นาที", width=14,
                  command=self.snooze).pack(side="right")
        self.cloud_lbl = tk.Label(self.root, text="cloud: %s · push: %s"
                                  % (cloud_url, notifier.describe()),
                                  font=("Segoe UI", 8), fg="#888", anchor="w")
        self.cloud_lbl.pack(fill="x", padx=14, pady=(0, 8))

    # ---------- การแสดงผล ----------

    def show_alerts(self, alerts, summary):
        text = "\n\n".join("• " + a for a in alerts) if alerts else \
            "ปกติ — ไม่มีอะไรต้องแจ้งเตือน"
        self.body.configure(state="normal")
        self.body.delete("1.0", "end")
        self.body.insert("1.0", text)
        self.body.configure(state="disabled")
        self.summary.configure(text=summary)
        self.when.configure(text=time.strftime("%H:%M:%S"))
        if alerts:
            self.status.configure(text="มี %d รายการต้องดู" % len(alerts), fg="#b3261e")
        else:
            self.status.configure(text="ปกติ", fg="#2f7d32")

    def set_estop_state(self, estop_on):
        if estop_on:
            self.estop_btn.configure(state="disabled", bg="#c9b8b6")
            self.release_btn.configure(state="normal")
        else:
            self.estop_btn.configure(state="normal", bg="#b3261e")
            self.release_btn.configure(state="disabled")

    def raise_window(self):
        try:
            self.root.deiconify()
            self.root.lift()
            self.root.focus_force()
        except Exception:
            pass

    def snooze(self):
        self.snooze_until = time.time() + self.MUTE_SECONDS
        self.note.configure(text="เงียบการเด้งหน้าต่างถึง %s (push ยังส่งตามปกติ)"
                            % time.strftime("%H:%M", time.localtime(self.snooze_until)))

    # ---------- ปุ่มหยุดฉุกเฉิน ----------

    def ask_estop(self, on):
        if self.busy:
            return
        if on and not self.messagebox.askyesno(
                "หยุดฉุกเฉิน", "ส่งคำสั่งตัดพัดลมทันที?", parent=self.root):
            return
        self.busy = True
        self.note.configure(text="กำลังส่งคำสั่ง…")
        self.estop_btn.configure(state="disabled")
        self.release_btn.configure(state="disabled")

        def work():
            ok, msg = send_estop(self.cloud_url, self.token, on)

            def done():
                self.busy = False
                self.note.configure(text=("✔ " if ok else "✘ ") + msg)
                self.set_estop_state(on if ok else False)

            self.root.after(0, done)

        threading.Thread(target=work, daemon=True).start()


def main():
    ap = argparse.ArgumentParser(description="WearWise แผงควบคุม + popup แจ้งเตือน")
    ap.add_argument("--cloud", default=DEFAULT_CLOUD, help="base URL ของ cloud API")
    ap.add_argument("--token", default=DEFAULT_TOKEN, help="X-Auth-Token ถ้า cloud เปิดตรวจ")
    ap.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT)
    ap.add_argument("--poll", type=float, default=10, help="ดึงข้อมูลทุกกี่วินาที")
    ap.add_argument("--every", type=float, default=60, help="เด้งหน้าต่างทุกกี่วินาที")
    ap.add_argument("--webhook", default=os.environ.get("DISCORD_WEBHOOK_URL", ""),
                    help="Discord webhook URL (หรือ env DISCORD_WEBHOOK_URL)")
    ap.add_argument("--line-token", default=os.environ.get("LINE_CHANNEL_ACCESS_TOKEN", ""))
    ap.add_argument("--line-to", default=os.environ.get("LINE_TO", ""))
    ap.add_argument("--notify-every", type=float,
                    default=float(os.environ.get("PUSH_EVERY_S", "300")),
                    help="ส่งซ้ำเรื่องเดิมทุกกี่วินาที (กันสแปม)")
    ap.add_argument("--no-push", action="store_true", help="ไม่ต้องส่งเข้า Discord/LINE")
    ap.add_argument("--once", action="store_true", help="พิมพ์ผลครั้งเดียวแล้วจบ")
    ap.add_argument("--test", action="store_true", help="เด้งหน้าต่างตัวอย่างทันที")
    args = ap.parse_args()

    notifier = Notifier("" if args.no_push else args.webhook,
                        "" if args.no_push else args.line_token,
                        "" if args.no_push else args.line_to,
                        args.notify_every)

    if args.once:
        try:
            state = load_state(args.cloud, args.timeout)
            alerts, summary = collect_alerts(state, args.cloud)
        except Exception as exc:
            alerts, summary = collect_alerts(None, args.cloud)
            print("ERROR: %s" % exc)
        for alert in alerts:
            print("- %s" % alert)
        if not alerts:
            print("ปกติ: ไม่มีอะไรต้องแจ้งเตือน")
        if summary:
            print(summary)
        if alerts and notifier.enabled:
            print("push -> %s" % notifier.maybe_send(alerts, summary, args.cloud, time.time()))
        return 0

    panel = Panel(args.cloud, args.token, notifier)

    if args.test:
        panel.show_alerts(["ความชื้น 82% ถึงเกณฑ์เปิดพัดลม (>= 75%)",
                           "ตัวอย่างการแจ้งเตือน — ยังไม่มีรีเลย์ จึงแจ้งเตือนแทน"],
                          "ทดสอบ: WearWise panel")
        panel.root.mainloop()
        return 0

    shared = {"state": None, "error": None}

    def poller():
        while True:
            try:
                state = load_state(args.cloud, args.timeout)
                shared["state"], shared["error"] = state, None
            except Exception as exc:
                shared["state"], shared["error"] = None, str(exc)
            time.sleep(max(1.0, args.poll))

    threading.Thread(target=poller, daemon=True).start()

    next_at = [time.time() + 5]  # ให้เวลาดึงข้อมูลรอบแรกก่อน

    def tick():
        now = time.time()
        state = shared["state"]
        alerts, summary = collect_alerts(state, args.cloud)
        if shared["error"]:
            summary = "ข้อผิดพลาด: %s" % shared["error"]

        panel.show_alerts(alerts, summary)
        gateway = (state or {}).get("gateway") or {}
        panel.set_estop_state(bool(gateway.get("last")
                                   and _num((gateway.get("last") or {}).get("estop")) == 1))

        if alerts and now >= next_at[0]:
            if now >= panel.snooze_until:
                panel.raise_window()
            print("[%s] แจ้งเตือน %d รายการ" % (time.strftime("%H:%M:%S"), len(alerts)),
                  flush=True)
            result = notifier.maybe_send(alerts, summary, args.cloud, now)
            if result:
                print("[%s] push %s" % (time.strftime("%H:%M:%S"), result), flush=True)
            next_at[0] = now + max(5.0, args.every)

        panel.root.after(1000, tick)

    print("cloud %s · ดึงทุก %.0f วิ · เด้งทุก %.0f วิ · push: %s"
          % (args.cloud, args.poll, args.every, notifier.describe()), flush=True)
    tick()
    panel.root.mainloop()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
