"""เปิด WearWise ทั้งชุดด้วยคำสั่งเดียว

เริ่มตามลำดับ: cloud (8000) -> AI (8001) -> dashboard (8080) [-> แผงแจ้งเตือน]
รอจนแต่ละชั้นตอบจริงก่อนไปต่อ แล้วพิมพ์สถานะจาก cloud ทุก 10 วินาที
กด Ctrl+C (หรือครบ --minutes) แล้วเก็บโปรเซสลูกทั้งหมดให้เอง ไม่มีพอร์ตค้าง

รัน (ใช้ python ตัวไหนก็ได้ สคริปต์จะเลือก .venv ให้เองถ้ามี):
    python run.py                  # cloud + AI + dashboard
    python run.py --open           # เปิดเบราว์เซอร์ที่ dashboard ให้ด้วย
    python run.py --panel          # เปิดแผงแจ้งเตือน/E-stop ในหน้าต่างเดียวกัน
    python run.py --status         # เปิดหน้าต่างบอกว่าบอร์ดไหนต่อ Wi-Fi อยู่
    python run.py --minutes 10     # หยุดเองหลัง 10 นาที

log ของแต่ละชั้นอยู่ที่ logs/cloud.log, logs/ai.log, logs/dashboard.log
"""
import argparse
import json
import os
import socket
import subprocess
import sys
import time
import urllib.request
import webbrowser
from pathlib import Path

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

BASE = Path(__file__).parent
LOGS = BASE / "logs"
CLOUD = "http://127.0.0.1:8000"
AI = "http://127.0.0.1:8001"
DASH = "http://127.0.0.1:8080"

READY = {"cloud": 40, "ai": 120, "dashboard": 40, "panel": 15}


def child_python():
    """ใช้ .venv ของโปรเจกต์ถ้ามี (ผู้ใช้อาจเรียกด้วย python ระบบ)"""
    venv = BASE / ".venv" / ("Scripts/python.exe" if os.name == "nt" else "bin/python")
    if venv.exists() and Path(sys.executable).resolve() != venv.resolve():
        return str(venv)
    return sys.executable


def port_free(port):
    """พอร์ตว่างจริงไหม

    เช็คสองทาง: ไม่มีใคร listen ที่ 127.0.0.1 และ Windows ยอมให้ bind บน 0.0.0.0
    ทางที่สองจับกรณีที่การเชื่อมต่อไม่บอกอะไร เช่นพอร์ตอยู่ในช่วงที่ Windows
    สงวนไว้ (netsh int ipv4 show excludedportrange) ซึ่งสตาร์ตแล้วจะได้ WinError 10013
    """
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.settimeout(0.3)
        if s.connect_ex(("127.0.0.1", port)) == 0:
            return False
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            s.bind(("0.0.0.0", port))
        except OSError:
            return False
    return True


def get_json(url, timeout=3):
    with urllib.request.urlopen(url, timeout=timeout) as r:
        return json.load(r)


def wait_http(name, url, accept, proc=None, timeout=60):
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        if proc is not None and proc.poll() is not None:
            print("  [!!] %s หยุดก่อนพร้อม (exit %s)" % (name, proc.returncode))
            return None
        try:
            data = get_json(url)
            if accept(data):
                print("  [ok] %s พร้อม" % name)
                return data
            last = data
        except Exception as e:
            last = e
        time.sleep(0.5)
    print("  [!!] %s ไม่พร้อมภายใน %d วิ (ล่าสุด: %s)" % (name, timeout, last))
    return None


def spawn(name, script, args, cwd, env):
    LOGS.mkdir(exist_ok=True)
    log = open(LOGS / ("%s.log" % name), "w", encoding="utf-8")
    print("  เริ่ม %s ..." % name)
    p = subprocess.Popen([child_python(), "-u", script] + args, cwd=str(cwd),
                         env=env, stdout=log, stderr=subprocess.STDOUT)
    return p, log


def kill_tree(proc):
    if proc is None or proc.poll() is not None:
        return
    if os.name == "nt":
        subprocess.run(["taskkill", "/F", "/T", "/PID", str(proc.pid)],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    else:
        proc.terminate()
    try:
        proc.wait(timeout=5)
    except Exception:
        proc.kill()


def _age(v):
    try:
        return float(v)
    except (TypeError, ValueError):
        return None


def age_text(sec):
    """อายุข้อมูลเป็นข้อความสั้นอ่านง่าย ("?" = cloud ไม่ได้บอกอายุ)"""
    sec = _age(sec)
    if sec is None:
        return "?"
    if sec < 120:
        return "%.0f วิ" % sec
    if sec < 5400:
        return "%.1f นาที" % (sec / 60)
    if sec < 172800:
        return "%.1f ชม." % (sec / 3600)
    return "%.1f วัน" % (sec / 86400)


def status_line(s):
    """บรรทัดสถานะ: บอกอายุแถวล่าสุดของแต่ละชั้น ไม่ใช่แค่ออนไลน์/ออฟไลน์

    cloud นับ "ออนไลน์" จากความสดของแถวล่าสุด (ONLINE_WINDOW_S) — การบอกอายุ
    ตรง ๆ ทำให้เห็นทันทีว่าปัญหาคือ Wi-Fi หลุด (อายุไม่โต) หรือข้อมูลไม่ขึ้นเลย
    """
    nodes = s.get("nodes") or []
    online = [n for n in nodes if n.get("online")]
    if online:
        node_txt = ", ".join("%s %s" % (n.get("id"), age_text(n.get("age_s")))
                             for n in online)
    else:
        known = [n for n in nodes if _age(n.get("age_s")) is not None]
        if known:
            last = min(known, key=lambda n: _age(n.get("age_s")))
            node_txt = "- (แถวล่าสุด %s %sก่อน)" % (last.get("id"),
                                                  age_text(last.get("age_s")))
        else:
            node_txt = "- (ยังไม่มีแถวเลย)"

    gw = s.get("gateway") or {}
    if gw.get("online"):
        gw_txt = "online (%s)" % age_text(gw.get("age_s"))
    elif _age(gw.get("age_s")) is not None:
        gw_txt = "offline (แถวล่าสุด %sก่อน)" % age_text(gw.get("age_s"))
    else:
        gw_txt = "offline (ยังไม่มีแถวเลย)"

    return "%s | node: %s | gateway: %s | แถว: %d | เหตุการณ์: %d" % (
        time.strftime("%H:%M:%S"), node_txt, gw_txt,
        len(s.get("rows") or []), len(s.get("events") or []))


def cloud_error(s):
    """ข้อความ error ฝั่งเก็บข้อมูลของ cloud ('' = ไม่มีปัญหา)"""
    return str((s.get("cloud") or {}).get("error") or "")


def tail(path, lines=8):
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return "".join(f.readlines()[-lines:]).rstrip()
    except OSError:
        return ""


def main():
    ap = argparse.ArgumentParser(description="เปิด WearWise: cloud + AI + dashboard (+ แผงแจ้งเตือน)")
    ap.add_argument("--open", action="store_true", help="เปิด dashboard ในเบราว์เซอร์เมื่อพร้อม")
    ap.add_argument("--panel", action="store_true", help="เปิด popup_watch.py (แผงแจ้งเตือน + E-stop)")
    ap.add_argument("--minutes", type=float, default=0, help="หยุดเองหลัง N นาที (0 = จนกด Ctrl+C)")
    ap.add_argument("--status", action="store_true",
                    help="เปิด board_watch.py: หน้าต่างบอกว่าบอร์ดไหนต่อ Wi-Fi อยู่")
    ap.add_argument("--no-dashboard", action="store_true", help="ไม่เปิด dashboard (เฉพาะ cloud + AI)")
    a = ap.parse_args()

    print("ตรวจพอร์ต ...")
    busy = [p for p in (8000, 8001, 8080) if not port_free(p)]
    if busy:
        print("  [!!] พอร์ต %s ถูกใช้อยู่ — ปิดตัวที่รันค้างก่อน (หรือดู logs/)" %
              ", ".join(str(p) for p in busy))
        return 1
    print("  [ok] 8000, 8001, 8080 ว่าง")

    env = dict(os.environ)
    procs, logs = [], []  # procs: (ชื่อ, Popen) เพื่อจับคู่ log ได้ถูกตัว
    try:
        p, lg = spawn("cloud", "app.py", [], BASE / "cloud", env)
        procs.append(("cloud", p)); logs.append(lg)
        if not wait_http("cloud", CLOUD + "/health", lambda d: d.get("ok"), p, READY["cloud"]):
            print(tail(LOGS / "cloud.log"))
            return 1

        p, lg = spawn("ai", "app.py", [], BASE / "ai", env)
        procs.append(("ai", p)); logs.append(lg)
        info = wait_http("ai", AI + "/health", lambda d: "backend" in d, p, READY["ai"])
        if not info:
            print(tail(LOGS / "ai.log"))
            return 1
        print("      AI backend: %s" % info.get("backend"))

        if not a.no_dashboard:
            p, lg = spawn("dashboard", "server.py", [], BASE / "web_dashboard", env)
            procs.append(("dashboard", p)); logs.append(lg)
            if not wait_http("dashboard", DASH + "/api/state", lambda d: isinstance(d, dict), p,
                             READY["dashboard"]):
                print(tail(LOGS / "dashboard.log"))
                return 1

        if a.panel:
            # แผงแจ้งเตือนเป็น GUI: เปิดหลัง cloud พร้อมแล้วเท่านั้น
            p, lg = spawn("panel", "popup_watch.py", ["--cloud", CLOUD], BASE / "web_dashboard", env)
            procs.append(("panel", p)); logs.append(lg)
            time.sleep(2)
            if p.poll() is not None:
                print("  [!!] แผงแจ้งเตือนปิดเอง (exit %s) — ดู logs/panel.log" % p.returncode)
                return 1
            print("  [ok] แผงแจ้งเตือนเปิดอยู่")

        if a.status:
            # หน้าต่างบอกบอร์ดที่ต่อ Wi-Fi (เด้งป๊อปเตือนเมื่อยังไม่มีบอร์ดไหนออนไลน์)
            p, lg = spawn("status", "board_watch.py", ["--cloud", CLOUD],
                          BASE / "web_dashboard", env)
            procs.append(("status", p)); logs.append(lg)
            time.sleep(2)
            if p.poll() is not None:
                print("  [!!] หน้าต่างสถานะบอร์ดปิดเอง (exit %s) — ดู logs/status.log" % p.returncode)
                return 1
            print("  [ok] หน้าต่างสถานะบอร์ดเปิดอยู่")

        print("\ncloud     : %s" % CLOUD)
        print("AI        : %s/health" % AI)
        if not a.no_dashboard:
            print("dashboard : %s" % DASH)
        if a.open and not a.no_dashboard:
            webbrowser.open(DASH)
        print("\nกำลังรัน — หยุดด้วย Ctrl+C%s\n" % (
            " หรือครบ %.1f นาที" % a.minutes if a.minutes else ""))

        started = time.time()
        last_cloud_error = ""
        while True:
            time.sleep(5)
            for name, proc in procs:
                if proc.poll() is not None:
                    if name in ("panel", "status"):  # GUI: ผู้ใช้อาจปิดเองได้
                        continue
                    print("\n[!!] %s หยุดเอง (exit %s) — log ล่าสุด:" % (name, proc.returncode))
                    print(tail(LOGS / ("%s.log" % name)))
                    return 1
            if a.minutes and (time.time() - started) >= a.minutes * 60:
                print("\nครบเวลา %.1f นาที — ปิดทั้งหมด" % a.minutes)
                return 0

            try:
                s = get_json(CLOUD + "/api/state")
            except Exception as e:
                print("[!] อ่าน state จาก cloud ไม่ได้: %s" % e)
                continue

            print(status_line(s))

            # บอกเหตุผลฝั่ง cloud เฉพาะตอนที่เปลี่ยน เพื่อไม่ให้จอท่วมทุก 5 วินาที
            err = cloud_error(s)
            if err and err != last_cloud_error:
                print("           [!] cloud: %s" % err)
            last_cloud_error = err
    except KeyboardInterrupt:
        print("\nกด Ctrl+C — ปิดทั้งหมด")
        return 0
    finally:
        for _, p in reversed(procs):
            kill_tree(p)
        for lg in logs:
            lg.close()
        print("เก็บโปรเซสเรียบร้อย (log: logs/)")


if __name__ == "__main__":
    sys.exit(main())
