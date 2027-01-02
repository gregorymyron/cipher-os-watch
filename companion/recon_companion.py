#!/usr/bin/env python3
"""
CIPHER//OS Recon Watch v1 — Local SQLite Phone / Server Companion
Zero external dependencies (Python 3 stdlib only).

Runs on Android Termux or your home LAN server (e.g. 192.168.0.5):
  python3 recon_companion.py --watch-ip 192.168.0.223 --watch-port 8787 --web-port 8788

Features:
  - Connects to CIPHER//OS TCP :8787 Recon Pipe (auto-reconnects forever)
  - Stores every hashed event & rolling per-hash profile in local SQLite (recon_profiles.db)
  - Optional local Contacts (.vcf) & Calendar (.ics) cross-referencing (100% local)
  - Auto-pushes 1-line INTEL + [EXECUTE] button back to the watch on matches
  - Logs & handles EXEC callbacks when you tap the watch button
  - Optional receive-only NoModem USB serial ingest (--nomodem-port /dev/ttyACM0)
  - Built-in local Web UI at http://localhost:8788
"""

import argparse
import datetime
import http.server
import json
import os
import re
import socket
import sqlite3
import threading
import time
import urllib.parse

DB_PATH = "recon_profiles.db"
STATE_LOCK = threading.Lock()
WATCH_SOCK = None
WATCH_CONNECTED = False
AUTO_INTEL = True
LAST_INTEL_PUSH = {}  # hash -> epoch_sec


def init_db(path: str):
    conn = sqlite3.connect(path, check_same_thread=False)
    conn.row_factory = sqlite3.Row
    conn.executescript("""
        CREATE TABLE IF NOT EXISTS events (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            ts_ms INTEGER NOT NULL,
            type TEXT NOT NULL,
            hash TEXT NOT NULL,
            rssi INTEGER,
            confidence REAL,
            mode TEXT,
            payload_json TEXT
        );
        CREATE TABLE IF NOT EXISTS profiles (
            hash TEXT PRIMARY KEY,
            first_seen_ms INTEGER NOT NULL,
            last_seen_ms INTEGER NOT NULL,
            sightings INTEGER NOT NULL DEFAULT 1,
            types TEXT NOT NULL DEFAULT '',
            avg_rssi REAL NOT NULL DEFAULT -100,
            max_rssi INTEGER NOT NULL DEFAULT -100,
            last_payload TEXT NOT NULL DEFAULT '{}',
            tag TEXT NOT NULL DEFAULT '',
            auto_alert INTEGER NOT NULL DEFAULT 0,
            auto_cmd TEXT NOT NULL DEFAULT 'log_ack',
            notes TEXT NOT NULL DEFAULT ''
        );
        CREATE TABLE IF NOT EXISTS context_items (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            kind TEXT NOT NULL,       -- 'contact' or 'calendar'
            title TEXT NOT NULL,
            detail TEXT NOT NULL DEFAULT '',
            start_iso TEXT NOT NULL DEFAULT '',
            end_iso TEXT NOT NULL DEFAULT ''
        );
        CREATE TABLE IF NOT EXISTS executions (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            ts_ms INTEGER NOT NULL,
            cmd TEXT NOT NULL,
            source TEXT NOT NULL DEFAULT 'watch'
        );
    """)
    conn.commit()
    return conn


def import_vcf(conn, vcf_path: str) -> int:
    if not os.path.isfile(vcf_path):
        return 0
    txt = open(vcf_path, "r", encoding="utf-8", errors="ignore").read()
    cards = txt.split("BEGIN:VCARD")
    added = 0
    for c in cards[1:]:
        m = re.search(r"FN[^:]*:(.+)", c)
        if m:
            name = m.group(1).strip()
            if name:
                conn.execute("INSERT INTO context_items(kind,title,detail) VALUES('contact',?,?)",
                             (name, "Imported VCF"))
                added += 1
    conn.commit()
    return added


def import_ics(conn, ics_path: str) -> int:
    if not os.path.isfile(ics_path):
        return 0
    txt = open(ics_path, "r", encoding="utf-8", errors="ignore").read()
    evs = txt.split("BEGIN:VEVENT")
    added = 0
    for e in evs[1:]:
        ms = re.search(r"SUMMARY[^:]*:(.+)", e)
        md = re.search(r"DTSTART[^:]*:(\d{8}T?\d{0,6}Z?)", e)
        if ms:
            summary = ms.group(1).strip()
            dt = md.group(1).strip() if md else ""
            conn.execute("INSERT INTO context_items(kind,title,start_iso) VALUES('calendar',?,?)",
                         (summary, dt))
            added += 1
    conn.commit()
    return added


def send_to_watch(line: str) -> bool:
    global WATCH_SOCK, WATCH_CONNECTED
    with STATE_LOCK:
        if not WATCH_SOCK:
            return False
        try:
            WATCH_SOCK.sendall((line.strip() + "\n").encode("utf-8"))
            return True
        except OSError:
            WATCH_CONNECTED = False
            try:
                WATCH_SOCK.close()
            except OSError:
                pass
            WATCH_SOCK = None
            return False


def active_calendar_hint(conn) -> str:
    today_prefix = datetime.datetime.now().strftime("%Y%m%d")
    row = conn.execute(
        "SELECT title FROM context_items WHERE kind='calendar' AND start_iso LIKE ? ORDER BY id DESC LIMIT 1",
        (today_prefix + "%",)
    ).fetchone()
    return row["title"] if row else ""


def ingest_event(conn, evt: dict):
    ts = int(evt.get("timestamp", int(time.time() * 1000)))
    etype = str(evt.get("type", "unknown"))
    ehash = str(evt.get("hash", "000000000000"))
    rssi = int(evt.get("rssi", -100))
    conf = float(evt.get("confidence", 0.8))
    mode = str(evt.get("mode", "observe"))
    payload = evt.get("payload", {})
    pjson = json.dumps(payload, separators=(",", ":"))

    with STATE_LOCK:
        conn.execute(
            "INSERT INTO events(ts_ms,type,hash,rssi,confidence,mode,payload_json) VALUES(?,?,?,?,?,?,?)",
            (ts, etype, ehash, rssi, conf, mode, pjson),
        )
        cur = conn.execute("SELECT * FROM profiles WHERE hash=?", (ehash,)).fetchone()
        if cur is None:
            conn.execute(
                "INSERT INTO profiles(hash,first_seen_ms,last_seen_ms,sightings,types,avg_rssi,max_rssi,last_payload) "
                "VALUES(?,?,?,1,?,?,?,?)",
                (ehash, ts, ts, etype, float(rssi), rssi, pjson),
            )
            sightings = 1
            tag = ""
            auto_alert = 0
            auto_cmd = "log_" + ehash[:6]
        else:
            sightings = cur["sightings"] + 1
            types_set = set(t for t in cur["types"].split(",") if t)
            types_set.add(etype)
            avg_rssi = round((cur["avg_rssi"] * 0.8) + (rssi * 0.2), 1)
            max_rssi = max(cur["max_rssi"], rssi)
            conn.execute(
                "UPDATE profiles SET last_seen_ms=?, sightings=?, types=?, avg_rssi=?, max_rssi=?, last_payload=? "
                "WHERE hash=?",
                (ts, sightings, ",".join(sorted(types_set)), avg_rssi, max_rssi, pjson, ehash),
            )
            tag = cur["tag"]
            auto_alert = cur["auto_alert"]
            auto_cmd = cur["auto_cmd"] or ("log_" + ehash[:6])
        conn.commit()

    # Auto-Intel cross-reference & push back to watch (30s cooldown per hash)
    now_s = time.time()
    should_push = False
    reason = ""
    if AUTO_INTEL and (now_s - LAST_INTEL_PUSH.get(ehash, 0)) > 30:
        if auto_alert or tag:
            should_push = True
            reason = f"{tag or ehash[:6]} ({rssi}dBm #{sightings})"
        elif etype == "ble-findmy" and rssi >= -65:
            should_push = True
            reason = f"FindMy near ({rssi}dBm #{sightings})"
        elif sightings >= 3 and rssi >= -60 and conf >= 0.88:
            model = payload.get("model") or payload.get("ssid") or etype
            should_push = True
            reason = f"Repeat: {model} ({rssi}dBm x{sightings})"

    if should_push:
        cal = active_calendar_hint(conn)
        if cal:
            reason = f"{reason} | {cal[:18]}"
        LAST_INTEL_PUSH[ehash] = now_s
        intel = {
            "line": reason[:62],
            "btn": "ACK + LOG",
            "cmd": auto_cmd,
            "alert": True,
        }
        send_to_watch("INTEL:" + json.dumps(intel, separators=(",", ":")))
        print(f"[INTEL -> WATCH] {intel}")


def watch_tcp_loop(conn, host: str, port: int):
    global WATCH_SOCK, WATCH_CONNECTED
    while True:
        try:
            print(f"[TCP] Connecting to watch {host}:{port} ...")
            s = socket.create_connection((host, port), timeout=10)
            s.settimeout(None)
            with STATE_LOCK:
                WATCH_SOCK = s
                WATCH_CONNECTED = True
            print(f"[TCP] Connected to CIPHER-WATCH at {host}:{port}")
            buf = ""
            while True:
                chunk = s.recv(4096)
                if not chunk:
                    raise ConnectionError("EOF")
                buf += chunk.decode("utf-8", errors="ignore")
                while "\n" in buf:
                    line, buf = buf.split("\n", 1)
                    line = line.strip()
                    if not line:
                        continue
                    if line.startswith("EVT:"):
                        try:
                            evt = json.loads(line[4:])
                            print(f"[EVT] {evt.get('type')} #{evt.get('hash','')[:6]} {evt.get('rssi')}dBm {evt.get('payload')}")
                            ingest_event(conn, evt)
                        except json.JSONDecodeError:
                            pass
                    elif line.startswith("EXEC:"):
                        try:
                            ex = json.loads(line[5:])
                            cmd = str(ex.get("cmd", "unknown"))
                            ts = int(ex.get("timestamp", int(time.time() * 1000)))
                            with STATE_LOCK:
                                conn.execute("INSERT INTO executions(ts_ms,cmd) VALUES(?,?)", (ts, cmd))
                                conn.commit()
                            print(f"[EXEC <- WATCH] Executed command: {cmd}")
                        except json.JSONDecodeError:
                            pass
                    elif line.startswith("HELLO:"):
                        print(f"[WATCH] {line}")
        except Exception as e:
            print(f"[TCP] Disconnected ({e}); retrying in 4s...")
            with STATE_LOCK:
                WATCH_CONNECTED = False
                if WATCH_SOCK:
                    try:
                        WATCH_SOCK.close()
                    except OSError:
                        pass
                    WATCH_SOCK = None
            time.sleep(4)


def nomodem_serial_loop(conn, port_path: str):
    """Optional bridge for unmodified AGPL NoModem receive-only cell_scan over USB serial."""
    # Matches rows like: 2140.0  1  37  FDD  10 MHz  2  -47.8  9.6  PLMN 001/01 ...
    row_re = re.compile(r"^\s*(\d+\.\d+)\s+(\d+)\s+(\d+)\s+(FDD|TDD|NR)\s+.*?(-?\d+\.\d+)\s+(-?\d+\.\d+)\s*(.*)$")
    while True:
        try:
            with open(port_path, "r", encoding="utf-8", errors="ignore") as f:
                print(f"[NoModem] Listening receive-only cell_scan on {port_path}")
                for line in f:
                    m = row_re.match(line)
                    if not m:
                        continue
                    freq, band, pci, ctype, sig, snr, details = m.groups()
                    etype = "cell-5g" if ctype == "NR" else "cell-lte"
                    evt = {
                        "timestamp": int(time.time() * 1000),
                        "type": etype,
                        "hash": f"c{band}p{pci}".ljust(12, "0")[:12],
                        "rssi": int(float(sig)),
                        "confidence": 0.92 if float(snr) > 3.0 else 0.75,
                        "mode": "active",
                        "payload": {
                            "band": int(band),
                            "freq_mhz": float(freq),
                            "pci": int(pci),
                            "snr_db": float(snr),
                            "details": details.strip()[:60],
                            "rx_only": True,
                        },
                    }
                    ingest_event(conn, evt)
        except Exception as e:
            print(f"[NoModem] Waiting for {port_path} ({e})...")
            time.sleep(5)


DASHBOARD_HTML = """<!doctype html>
<html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>CIPHER//OS Local SQLite Companion</title>
<style>
body{background:#05080f;color:#e8f4ff;font-family:ui-monospace,monospace;max-width:920px;margin:auto;padding:16px}
h1{color:#00f0ff;margin:4px 0 8px} .card{background:#0c1320;border:1px solid #1d2d44;border-radius:10px;padding:14px;margin-bottom:14px}
button{background:#00f0ff;color:#000;border:0;border-radius:6px;padding:8px 12px;font-weight:700;cursor:pointer;margin:4px 4px 4px 0}
input{background:#070b12;color:#e8f4ff;border:1px solid #1d2d44;border-radius:6px;padding:8px;margin:3px}
table{width:100%;border-collapse:collapse;font-size:12px} td,th{padding:6px;border-bottom:1px solid #1a283d;text-align:left}
.ok{color:#00ff88} .warn{color:#ffb000}
</style></head><body>
<h1>CIPHER//OS SQLITE COMPANION</h1>
<div id="st" style="margin-bottom:10px">Loading...</div>
<div class="card">
  <b>PUSH 1-LINE INTEL TO WATCH</b><br>
  <input id="line" size="38" value="Tagged device nearby (-52 dBm)">
  <input id="btn" size="12" value="ACK + LOG">
  <input id="cmd" size="14" value="ack_01">
  <button onclick="pushIntel()">Push to Watch</button>
  <button onclick="sendRaw('TEST')">Trigger 5 Test Events</button>
</div>
<div class="card"><b>ROLLING PER-HASH PROFILES (SQLITE)</b><div id="profs"></div></div>
<div class="card"><b>WATCH EXEC LOG</b><div id="execs"></div></div>
<div class="card"><b>RECENT EVENTS</b><div id="evts"></div></div>
<script>
async function refresh(){
  const d = await (await fetch('/api/state')).json();
  document.getElementById('st').innerHTML =
    `Watch TCP: <b class="${d.connected?'ok':'warn'}">${d.connected?'CONNECTED':'RECONNECTING'}</b> | ` +
    `Profiles: <b>${d.profiles.length}</b> | Events: <b>${d.event_count}</b> | Context items: <b>${d.context_count}</b>`;
  document.getElementById('profs').innerHTML = '<table><tr><th>Hash</th><th>Tag</th><th>Types</th><th>Seen</th><th>Max dBm</th><th>Action</th></tr>' +
    d.profiles.map(p => `<tr><td><code>${p.hash}</code></td><td>${p.tag||'-'}</td><td>${p.types}</td><td>${p.sightings}</td><td>${p.max_rssi}</td>` +
    `<td><button onclick="tag('${p.hash}')">Tag</button></td></tr>`).join('') + '</table>';
  document.getElementById('execs').innerHTML = d.executions.map(x => `<div><code>${new Date(x.ts_ms).toLocaleTimeString()}</code> -> <b>${x.cmd}</b></div>`).join('') || 'None yet.';
  document.getElementById('evts').innerHTML = d.events.map(e => `<div><b>[${e.type}]</b> #${e.hash.slice(0,6)} ${e.rssi}dBm <code>${e.payload_json}</code></div>`).join('') || 'None yet.';
}
async function pushIntel(){
  await fetch('/api/intel',{method:'POST',body:JSON.stringify({line:line.value,btn:btn.value,cmd:cmd.value,alert:true})});
  refresh();
}
async function sendRaw(cmd){ await fetch('/api/raw',{method:'POST',body:cmd}); setTimeout(refresh,500); }
async function tag(h){
  const t = prompt('Tag name for #' + h + ' (enables auto-alert on watch):');
  if(t !== null){ await fetch('/api/tag',{method:'POST',body:JSON.stringify({hash:h,tag:t,auto_alert:t.length>0})}); refresh(); }
}
refresh(); setInterval(refresh, 2500);
</script></body></html>"""


def make_handler(conn):
    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            pass

        def _json(self, obj, code=200):
            data = json.dumps(obj).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def do_GET(self):
            if self.path == "/" or self.path.startswith("/?"):
                data = DASHBOARD_HTML.encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
            elif self.path == "/api/state":
                with STATE_LOCK:
                    profs = [dict(r) for r in conn.execute("SELECT * FROM profiles ORDER BY last_seen_ms DESC LIMIT 40")]
                    evts = [dict(r) for r in conn.execute("SELECT * FROM events ORDER BY id DESC LIMIT 25")]
                    execs = [dict(r) for r in conn.execute("SELECT * FROM executions ORDER BY id DESC LIMIT 15")]
                    ec = conn.execute("SELECT COUNT(*) FROM events").fetchone()[0]
                    cc = conn.execute("SELECT COUNT(*) FROM context_items").fetchone()[0]
                self._json({
                    "connected": WATCH_CONNECTED,
                    "profiles": profs,
                    "events": evts,
                    "executions": execs,
                    "event_count": ec,
                    "context_count": cc,
                })
            else:
                self.send_error(404)

        def do_POST(self):
            ln = int(self.headers.get("Content-Length", "0"))
            body = self.rfile.read(ln).decode("utf-8", errors="ignore")
            if self.path == "/api/intel":
                ok = send_to_watch("INTEL:" + body.strip())
                self._json({"ok": ok})
            elif self.path == "/api/raw":
                ok = send_to_watch(body.strip())
                self._json({"ok": ok})
            elif self.path == "/api/tag":
                d = json.loads(body)
                with STATE_LOCK:
                    conn.execute("UPDATE profiles SET tag=?, auto_alert=? WHERE hash=?",
                                 (d.get("tag", ""), 1 if d.get("auto_alert") else 0, d["hash"]))
                    conn.commit()
                self._json({"ok": True})
            else:
                self.send_error(404)

    return Handler


def main():
    ap = argparse.ArgumentParser(description="CIPHER//OS Recon Watch Local SQLite Companion")
    ap.add_argument("--watch-ip", default="192.168.0.223", help="Watch Home LAN IP")
    ap.add_argument("--watch-port", type=int, default=8787, help="Watch Recon TCP port")
    ap.add_argument("--web-port", type=int, default=8788, help="Local companion web UI port")
    ap.add_argument("--db", default=DB_PATH, help="SQLite DB path")
    ap.add_argument("--vcf", default="", help="Optional local contacts .vcf to import")
    ap.add_argument("--ics", default="", help="Optional local calendar .ics to import")
    ap.add_argument("--nomodem-port", default="", help="Optional NoModem cell_scan USB serial port")
    args = ap.parse_args()

    conn = init_db(args.db)
    if args.vcf:
        print(f"[IMPORT] Imported {import_vcf(conn, args.vcf)} contacts from {args.vcf}")
    if args.ics:
        print(f"[IMPORT] Imported {import_ics(conn, args.ics)} calendar events from {args.ics}")

    threading.Thread(target=watch_tcp_loop, args=(conn, args.watch_ip, args.watch_port), daemon=True).start()
    if args.nomodem_port:
        threading.Thread(target=nomodem_serial_loop, args=(conn, args.nomodem_port), daemon=True).start()

    srv = http.server.ThreadingHTTPServer(("0.0.0.0", args.web_port), make_handler(conn))
    print(f"[WEB] SQLite Companion UI running at http://localhost:{args.web_port}")
    srv.serve_forever()


if __name__ == "__main__":
    main()
