# CIPHER//OS Phone & Local SQLite Companion

Two ways to run the **Phone Contract** side of Recon Watch v1 (zero cloud storage, watch never stores profiles):

## 1. Installable Phone PWA (Android Chrome — Zero Install!)
1. Open **https://gregorymyron.github.io/cipher-os-watch/deck.html** in **Chrome** on your Android phone.
2. Tap **⋮ → Install app** (or **Add to Home screen**).
3. Tap **CONNECT TO CIPHER-WATCH VIA BLUETOOTH**.
4. Scroll to **Section 5 (Recon Pipe & Local Profile DB)** to:
   - Automatically build rolling per-hash device profiles in your phone's local IndexedDB
   - Import local `.vcf` contacts or `.ics` calendar files for on-device cross-referencing
   - Tag hashes (`My AirPods`, `Watchlist`, etc.) and auto-push 1-line `INTEL` + `[EXECUTE]` cards to your wrist
   - Log every `EXEC` command tapped on the watch

## 2. 24/7 Local SQLite Daemon (Android Termux or Home Server `192.168.0.5`)
Zero external Python packages required (uses Python 3 standard library `sqlite3` + `socket` + `http.server`):

```bash
python3 recon_companion.py --watch-ip 192.168.0.223 --watch-port 8787 --web-port 8788
```

Optional flags:
- `--vcf contacts.vcf` — import local contacts into SQLite
- `--ics calendar.ics` — import local calendar events into SQLite
- `--nomodem-port /dev/ttyACM0` — ingest live receive-only `NoModem` 4G/5G cell scans over USB serial into the same SQLite DB

Open **http://localhost:8788** (or `http://192.168.0.5:8788`) to browse rolling SQLite profiles, tag hashes, push 1-line Intel cards to the watch, and inspect `EXEC` logs.
