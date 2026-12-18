# TCGLense printer firmware (M5Stack ATOM Printer)

Firmware that turns an M5Stack **ATOM Printer** kit (SKU K118) into a network
printer for [TCGLense](https://github.com/PNRxA/tcglense), the self-hostable
trading-card app. The printer pairs with your TCGLense account using a code it
prints itself, then waits for print jobs forever and prints them as 384-dot,
1-bit images on 58 mm thermal paper.

> [!WARNING]
> **This firmware has not been tested on real hardware yet.** It compiles, its
> logic is covered by host-side unit tests, and the protocol has been run end
> to end with the included simulator, but nobody has flashed it onto an ATOM
> Printer — and `scripts/flash.sh` has only been exercised in `--dry-run`
> mode, never against a real device. Work through the
> [first power-on checklist](#first-power-on-checklist) before trusting it,
> and expect to adjust pins, baud rate or pacing.

## What you need

| Part | Notes |
|---|---|
| M5Stack ATOM Printer kit (K118) | ATOM Lite (ESP32-PICO-D4, 4 MB flash) + thermal printer module. |
| 12 V DC power supply, **≥ 2.5 A** | Not in the box. 5.5 mm barrel plug; very likely 5.5 × 2.1 mm, centre-positive — M5Stack's page only says "5.5 mm", so check the polarity marking on your kit before plugging in. Thermal printing draws its peak current on dark images; a weak supply gives faint or skipped lines. |
| 58 mm thermal paper | ≤ 40 mm roll diameter (the cavity is ~37 mm), print side up. |
| USB-C cable | For flashing and the serial log only. |
| 2.4 GHz Wi-Fi | The ESP32 has no 5 GHz radio. |
| A TCGLense server with `PRINTERS_ENABLED=true` | `https://tcglense.com` by default, or your own instance. |

## How it works

1. **First boot:** no Wi-Fi saved, so the printer opens its own hotspot
   `TCGLense-Printer-XXXX` (WPA2, random password generated on first boot) and
   prints a **Wi-Fi setup slip**: a QR code that joins the hotspot, the
   network name and password, and instructions.
2. **Setup page:** joining the hotspot opens a captive portal (or browse to
   `http://192.168.4.1`). Pick your Wi-Fi, enter its password, check the
   **TCGLense server URL** field, and save. Everything is stored in flash.
3. **Pairing:** once online the printer calls the server's pairing endpoint
   and prints a **pairing slip**: an 8-character code (`ABCD-EFGH`) in large
   letters and a QR code linking to `…/printers/pair?code=ABCD-EFGH`.
4. **Approve:** scan the QR (or open **Printers** in TCGLense and type the
   code), name the printer and approve. The printer prints "Paired!".
5. **Print:** use the print button on a card in TCGLense. The printer
   long-polls the server, downloads each job completely, prints it and
   reports back.

The protocol is specified in TCGLense's
[docs/api-contracts.md](https://github.com/PNRxA/tcglense/blob/main/docs/api-contracts.md#thermal-printer-device-protocol)
— see the thermal-printer device protocol section (`/api/printers/device/…`).
In short:

| Call | Purpose |
|---|---|
| `POST /api/printers/device/pair` | get a `device_secret`, `user_code`, `verification_url` |
| `POST /api/printers/device/token` | poll every `interval` s: `pending` → `approved` + `tcgp_…` token (once) |
| `GET /api/printers/device/jobs/next?wait=25` | long-poll; returns `{job: null}` or a claimed job |
| `GET /api/printers/device/jobs/{id}/raster?offset=&limit=` | the raster, in ≤ 16 KiB chunks |
| `POST /api/printers/device/jobs/{id}/ack` | `printed` or `failed` + detail |

### Behaviour worth knowing

- **All or nothing:** a job is downloaded completely into RAM (≤ 1600 rows ×
  48 bytes = 76,800 bytes) and validated (`width == 384`,
  `size == 48 × height`, `1 ≤ height ≤ 1600`, `1 ≤ copies ≤ 10`) before
  anything is printed. A failed download or a bad job is acked `failed` with
  a short reason and **nothing is printed**. A job the server deleted mid-way
  (404) is dropped silently.
- **Pairing expiry is the server's call:** a code lives 10 minutes, but the
  printer keeps polling `/token` past its own countdown and only starts a new
  pairing when the server answers **401** (the pairing is dead). Approving a
  code re-arms its expiry on the server, so an approval that lands near the
  end of the window — or a poll held back by Wi-Fi trouble or backoff — still
  pairs. The local countdown only decides whether the printed code is still
  shown as live (blue LED) and what a button press does.
- **Paper policy for pairing codes:** the first code after boot (or after
  being unpaired) prints by itself; when the server ends it the printer
  silently starts a new pairing **without printing** — press the button to
  print the current code (or abandon it for a fresh one if < 2 min of its
  10 minutes is left by the printer's count). An unattended unpaired printer
  never feeds paper in a loop. (`PAIR_AUTO_PRINTS` sets how many codes may
  print unprompted; default 1.)
- **Credential loss:** any 401 on a job route (printer removed in TCGLense,
  password reset) wipes the stored token and goes back to pairing.
- **Retries:** network/5xx errors back off exponentially with jitter (2 s →
  5 min cap); 429 waits for `Retry-After`. The HTTPS connection is kept alive
  between requests.
- **HTTPS is verified** against an embedded Mozilla CA bundle
  (`data/cert/`). There is no "insecure" mode. A plain `http://` server URL
  is accepted for a self-hosted instance on your LAN or for development —
  traffic, including the printer's token, is then unencrypted.
- **Server URL changes:** the token is remembered together with the server it
  belongs to; pointing the printer at another server means pairing again.

## Build and flash

**Unplug the 12 V supply while flashing** — connect USB-C only
([Switch Science's guide](https://www.switch-science.com/blogs/magazine/atom-printer-howto)
says the same). Reconnect 12 V afterwards; the printer module needs it.

### Flashing a release

Each [GitHub release](https://github.com/PNRxA/tcglense-printer-firmware/releases)
carries these files (`<v>` = the tag without its `v`):

| File | What it is | Flash at |
|---|---|---|
| `tcglense-printer-<v>-atom-full.bin` | bootloader + partition table + `boot_app0` + app in one image: **use this one** | `0x0` |
| `tcglense-printer-<v>-atom-app.bin` | the app alone, for updating a printer already running this firmware | `0x10000` |
| `…-atom-bootloader.bin`, `…-atom-partitions.bin`, `…-atom-boot_app0.bin` | the separate parts, for flashing by hand | `0x1000`, `0x8000`, `0xe000` |
| `SHA256SUMS` | checksums of all of the above | |

All images are for `--chip esp32 --flash_mode dio --flash_freq 40m --flash_size 4MB`.

`scripts/flash.sh` (Linux/macOS, needs `esptool`: `pip install esptool`, or
PlatformIO's bundled copy is found automatically) downloads, verifies and
flashes:

```sh
scripts/flash.sh                          # latest release, full image
scripts/flash.sh --version v0.2.0         # a given release
scripts/flash.sh --file ~/Downloads/tcglense-printer-0.2.0-atom-full.bin
scripts/flash.sh --app-only               # update, keeping Wi-Fi and pairing
scripts/flash.sh --build                  # build from source and upload with PlatformIO
scripts/flash.sh --dry-run …              # print the esptool command, flash nothing
```

It verifies the image against `SHA256SUMS` before writing (with `--file`,
when a `SHA256SUMS` sits next to the file or is given with `--sums`), picks the
serial port itself when exactly one USB serial device is plugged in (else pass
`--port /dev/ttyUSB0` / `/dev/cu.usbserial-…`), reminds you to unplug 12 V and
asks before writing (`--yes` skips the question). `--monitor` opens the serial
log afterwards. The default upload speed is 460800 baud; if esptool can't
connect or the write fails, retry with `--baud 115200`. Downloads use the
GitHub CLI (`gh auth login`) when it is installed — required while this
repository is private — and fall back to plain `curl` otherwise.

**What a flash keeps.** Wi-Fi credentials, the server URL and the pairing
token live in the `nvs` partition (`0x9000`–`0xDFFF`, `min_spiffs.csv`):

- **Full image** (the default): it spans `0x0` to the end of the app with the
  gaps filled with `0xFF`, so it **overwrites NVS** — the printer forgets
  Wi-Fi and pairing and starts its setup hotspot again.
- **`--app-only`**: writes only `0x10000`; settings and pairing survive. Only
  for a printer that already runs this firmware (same partition table).
- **`--build`** / `pio run -t upload`: writes the four parts separately, so
  NVS survives.
- **`--erase`**: erases the whole flash first; everything is wiped.

**Windows:** run the script under WSL (with the USB device passed through via
`usbipd`), or run the esptool command it prints with `--dry-run` directly
(`py -m esptool --chip esp32 --port COM5 --baud 460800 write_flash -z
--flash_mode dio --flash_freq 40m --flash_size 4MB 0x0 tcglense-printer-<v>-atom-full.bin`),
or use the browser flasher at <https://espressif.github.io/esptool-js/> with
the `-atom-full.bin` at offset `0x0`. Check the file against `SHA256SUMS`
first (`certutil -hashfile <file> SHA256`).

### Building from source

```sh
pip install platformio==6.2.0          # or the PlatformIO IDE for VS Code
pio run -e atom                         # build
pio run -e atom -t upload               # flash over USB-C (or: scripts/flash.sh --build)
pio run -e atom -t merged               # also write .pio/build/atom/firmware-merged.bin (flash at 0x0)
pio device monitor                      # serial log, 115200 baud
```

The serial log (info level) shows state changes, the hotspot name and
password, heap figures and every HTTP failure — keep it open the first time.

The firmware version (reported to the server and in the User-Agent) is
`0.1.0` from `platformio.ini`; `TCGP_FIRMWARE_VERSION=1.2.3 pio run -e atom`
overrides it without editing anything (`scripts/pio_version.py`).

### Cutting a release

Create a GitHub release with a new tag like `v1.2.3` (or `v1.2.3-rc.1`).
Publishing it runs `.github/workflows/release.yml`, which runs the host
tests, builds env `atom` with the version taken from the tag, and attaches the
files above plus `SHA256SUMS` to the release. To rebuild the files of an
existing release, run the workflow by hand ("Run workflow") with its tag.
Only `atom` is released; `atom-experimental` stays a build-it-yourself env.

### Build flags

Set in `platformio.ini` → `build_flags` (see `src/config.h` for all of them):

| Flag | Default | Meaning |
|---|---|---|
| `TCGP_DEFAULT_SERVER` | `"https://tcglense.com"` | Server URL until the setup page stores another. |
| `PRINTER_FAST_BAUD` | off | e.g. `115200`: switch the module from 9600 at boot. **Untested**, see below. |
| `PRINTER_USE_CTS` | off | `1`: UART hardware flow control on the module's CTS line (GPIO19). **Untested.** |
| `PRINTER_BAND_ROWS` | `16` | Rows per `GS v 0` command (768 bytes). |
| `PRINTER_PRINT_ROWS_PER_SEC` | `240` | Assumed head speed for pacing (half the rated 60 mm/s). |
| `PRINTER_BAND_MARGIN_MS` | `20` | Extra wait per band. |
| `PRINTER_FEED_LINES` | `4` | Line feeds after each copy. |
| `PRINTER_HEAT_DOTS/_TIME/_INTERVAL` | unset | Send `ESC 7 n1 n2 n3` (heat settings) at boot. Not in M5Stack's command table: experiment only. |
| `PAIR_AUTO_PRINTS` | `1` | Pairing slips printed without a button press. |

`pio run -e atom-experimental` builds with all the experimental flags on (CI
builds it so those paths keep compiling). Flash it only while testing them.

## Using it

### Button

| Action | When | Result |
|---|---|---|
| Short press | setup hotspot open | reprint the Wi-Fi setup slip |
| Short press | saved Wi-Fi not reachable | open the setup hotspot now |
| Short press | unpaired / pairing | print the pairing code (a fresh one if < 2 min left) |
| Short press | paired | print a status slip (server, Wi-Fi, IP, heap, job counts). It prints when the current long-poll returns — up to ~25 s. |
| Hold **5 s** | any time | **factory reset**: forget Wi-Fi, server URL and pairing, then reboot |
| Hold while powering on | — | UART recovery: tell a module stuck at 115200 to go back to 9600 (see below) |

### LED

| Colour | Meaning |
|---|---|
| Cyan, steady | booting |
| Purple, slow blink | setup hotspot open — join it from your phone |
| Yellow, fast blink | connecting to Wi-Fi, or the server is unreachable (retrying) |
| Orange, blink | unpaired and no valid printed code — press the button |
| Blue, slow blink | a printed pairing code is valid — approve it in TCGLense |
| Green, steady | paired, waiting for jobs |
| White, steady | downloading / printing (also: button pressed) |
| Red, fast blink (3 s) | a job failed; nothing was printed |
| Red, steady | button held ≥ 1.5 s — keep holding to factory-reset |
| Red, rapid flash | factory reset in progress, rebooting |
| Magenta, steady at power-on | button held at boot (UART recovery); release it |

## Development without hardware

Everything that isn't hardware glue lives in `lib/tcgp_core` as plain C++ and
is unit-tested on the host:

```sh
pio test -e native                      # Unity tests: protocol, state machine, raster, ESC/POS, pacing
TCGP_DUMP_DIR=/tmp/slips pio test -e native   # also writes the slips as PBM images
python3 -m unittest tools/test_tools.py -v    # simulator vs mock server, end to end
python3 -m unittest tools/test_flash.py -v    # scripts/flash.sh in --dry-run: checksums, ports, args
```

### Device simulator

`tools/simulator.py` (Python 3, stdlib only) is the firmware's protocol in a
script. Point it at a TCGLense API to prove the server side end to end:

```sh
python3 tools/simulator.py --server http://localhost:8080 --dump-dir out/
```

It prints the user code and verification URL, polls `/token`, stores the token
in `.printer-sim.json` (mode 0600, reused next run), then long-polls jobs,
downloads each raster in chunks, writes `out/job-<id>.pbm` and `.png`, and acks.
Output is one stable line per event, easy to diff:

```
PAIR code=ABCD-EFGH url=http://localhost:5173/printers/pair?code=ABCD-EFGH expires_in=600 interval=5
APPROVED printer_id=1 name="Desk printer"
JOB id=7 width=384 height=620 size=29760 copies=1 sha256=… file=out/job-7.pbm
ACK id=7 status=printed http=204
```

Useful flags: `--fail-ack {none,all,odd,even}` + `--fail-detail TEXT`
(simulate failed prints), `--corrupt` (every job fails validation),
`--no-ack` (a device that dies after claiming), `--chunk N`,
`--max-jobs N`, `--exit-when-idle`, `--repair`, `--no-repair` (exit 3 on a
401), `--state-file`, `--wait`. `--help` lists everything.

### Mock server

`tools/mock_server.py` implements the device side of the contract (plus
`/mock/*` admin routes standing in for the signed-in user) for working on the
firmware or simulator without a TCGLense instance:

```sh
python3 tools/mock_server.py --port 8080 --auto-approve 3 --demo-jobs 2
python3 tools/simulator.py --server http://localhost:8080 --dump-dir out/
curl -X POST localhost:8080/mock/jobs -d '{"height": 400, "copies": 2}'
```

To point real hardware at it, run it with
`--host 0.0.0.0 --public-url http://<your-pc-ip>:8080` and enter
`http://<your-pc-ip>:8080` as the server URL on the setup page.

### Repository layout

```
src/                 Arduino glue: main loop, Wi-Fi portal, HTTPS client, UART, NVS
lib/tcgp_core/       pure C++ (no Arduino): protocol, state machine, backoff,
                     ESC/POS + pacing maths, raster canvas, font, slips
lib/qrcodegen/       Project Nayuki's QR Code generator (C), vendored, MIT
test/test_core/      Unity tests for lib/tcgp_core (pio test -e native)
tools/               simulator.py, mock_server.py, test_tools.py,
                     test_flash.py (flash.sh dry-run tests)
scripts/             flash.sh (flashing), gen_crt_bundle.py (CA bundle),
                     gen_font.py (5x8 font), pio_version.py + pio_merged.py
                     (PlatformIO hooks), package_release.py (release assets)
data/cert/           Mozilla CA list (from certifi 2026.11.20) + generated bundle
```

To refresh the CA bundle: replace `data/cert/cacert.pem` with a current
Mozilla bundle (e.g. certifi's `cacert.pem`) and run
`python3 scripts/gen_crt_bundle.py`. CI fails if the two drift apart.

## Hardware notes and assumptions

Verified against M5Stack's documentation / library source:

- ATOM Lite: button on **GPIO39**, SK6812 RGB LED on **GPIO27**
  ([ATOM Lite docs](https://docs.m5stack.com/en/core/ATOM%20Lite)).
- Printer UART: ESP32 **TX = GPIO23, RX = GPIO33**, 9600 baud 8N1 by default;
  the pin map also lists **CTS = GPIO19**
  ([ATOM Printer docs](https://docs.m5stack.com/en/atom/atom_printer),
  [library](https://github.com/m5stack/ATOM-PRINTER) `begin(&Serial2, 9600, 33, 23)`).
- Print head: 384 dots/line, 203 dpi (8 dots/mm), 58 mm paper, 60 mm/s.
- Commands: `ESC @` init; `GS v 0 m xL xH yL yH` raster (the library sends
  the `m` byte, the docs' table omits it — we follow the library and standard
  ESC/POS); `ESC # # S B D R` + 4-byte LE baud to change the rate (9600 and
  115200 are documented); `LF` to feed.
- The library's `printBMP` takes its sizes as `uint8_t` (≤ 255 px) and
  writes its header into the caller's image buffer; we don't use it.

Still assumptions (check them — see the checklist):

- **Baud rate:** we stay at **9600** unless built with `PRINTER_FAST_BAUD`.
  Whether the module keeps a changed rate across power cycles is
  undocumented. The fast build therefore sends the switch at 9600 on *every*
  boot (works if the module forgets), switches back on factory reset, and a
  button held at power-on sends "go to 9600" at 115200 (recovers a module
  that remembered). If the module remembered 115200 and you flash a 9600
  build, use that recovery.
- **Flow control / buffer:** the module's receive-buffer size and whether it
  prints while a `GS v 0` image is still arriving are undocumented, as is the
  CTS line's polarity. We send bands of 16 rows (776 bytes), wait for the
  UART to drain, then wait for the head to print the band (16 rows at an
  assumed 240 rows/s = 67 ms, + 20 ms) before the next band, so the module
  never holds more than one band. At 9600 baud that is ~0.9 s per band —
  a 620-row card takes ~35 s, the 1600-row maximum ~90 s. At 115200 a card
  takes ~6 s. `PRINTER_USE_CTS` adds hardware flow control on GPIO19, but if
  the line's polarity is the opposite of what the ESP32 expects, the UART
  stalls (the watchdog then reboots the device); hence opt-in.
- **Status/paper-out:** the module's status replies are undocumented; we
  can't detect an empty roll, so a job printed into thin air is still acked
  `printed`.
- **Power:** barrel polarity (see above).

## First power-on checklist

Do these in order with `pio device monitor` open.

1. **Power:** confirm the barrel polarity marking, then 12 V ≥ 2.5 A.
   Flash with 12 V unplugged; replug 12 V; the LED should go cyan.
2. **Heap:** the log's `raster buffer ok; heap free …, largest block …` line
   must say `ok`. Then, once paired and idle, press the button for a status
   slip: "Heap … kB free, … kB largest" with a TLS connection open should
   leave comfortably > 30 kB free.
3. **UART pins and baud:** the very first thing printed is the Wi-Fi setup
   slip. If nothing prints, or garbage prints, the pins/baud are wrong — check
   GPIO23/33 and 9600, and try UART recovery (hold the button while powering
   on, release when the LED turns magenta).
4. **Raster command at 384 wide:** the setup slip is a `GS v 0` raster. It
   should be 48 mm wide, centred, undistorted, with a scannable QR. If it is
   squashed or doubled, the module may want `GS v 0` without the `m` byte
   (`escRasterHeader` in `lib/tcgp_core/src/escpos.cpp`).
5. **Pacing / dropped rows:** print a tall job (mock server:
   `/mock/jobs {"height": 1600}`). The test pattern has a border and a
   diagonal: any gap, shift or missing band means the module's buffer
   overran — increase `PRINTER_BAND_MARGIN_MS` or lower
   `PRINTER_PRINT_ROWS_PER_SEC` / `PRINTER_BAND_ROWS`. If it is clean, the
   pacing can be tightened.
6. **Heat / density:** large black areas should be solid black without
   smearing; if faint, check the supply first, then experiment with the
   `PRINTER_HEAT_*` flags.
7. **Button and LED GPIOs:** short press → white LED + a slip; hold 5 s →
   red flashing and a factory reset. LED colours should match the table.
8. **Captive portal on phones:** joining the hotspot from iOS and Android
   should pop up the setup page; if not, `http://192.168.4.1` must work.
   The Wi-Fi QR on the slip should join the hotspot directly.
9. **QR scannability:** the pairing QR is drawn at 6 dots per module (0.75 mm),
   the Wi-Fi QR at 5; both with a 4-module quiet zone. Scan both with a
   couple of phones; if they struggle, raise the module size in
   `lib/tcgp_core/src/raster.cpp` (`pairingSlip` / `wifiSetupSlip`).
10. **HTTPS:** pair against `https://tcglense.com` (or your HTTPS instance)
    and confirm the log shows no certificate errors.
11. **115200 (optional):** build `atom-experimental` (or only
    `-DPRINTER_FAST_BAUD=115200`), check the slip still prints, then
    power-cycle (12 V off/on) and check it *still* prints — that tells you
    whether the module persists the rate. Repeat step 5 at the faster rate.
12. **CTS (optional):** with `-DPRINTER_USE_CTS=1`, print the 1600-row job.
    If the device freezes (watchdog reboot after 90 s), the polarity is wrong.

Please report what you find (and fix `README.md` + `src/config.h`), so the
"assumptions" above can become facts.

## Troubleshooting

| Symptom | Things to check |
|---|---|
| Nothing prints, LED is purple | Setup hotspot is open; press the button to reprint the Wi-Fi slip. If even that prints nothing: UART (checklist 3), paper orientation, 12 V. |
| LED yellow forever | Wrong Wi-Fi password, 5 GHz-only network, or the server is unreachable. After 3 min of failing Wi-Fi the hotspot opens again. Check the serial log. |
| LED orange | Unpaired: press the button for a code. |
| "Server URL not saved" slip | The URL must start with `https://` or `http://` and have no spaces, `?`, `#` or `@`. |
| Pairing code rejected in TCGLense | Codes expire after 10 minutes — press the button for a fresh one. The server needs `PRINTERS_ENABLED=true`. |
| Paired, but jobs never print | Status slip: is the server right? Is the printer still listed under **Printers**? A removed printer re-pairs by itself (orange LED). |
| TLS errors in the log | A self-hosted HTTPS server needs a certificate from a public CA (Let's Encrypt is fine). Private CAs are not supported; use `http://` on the LAN instead. |
| Faint or missing lines | Power supply below 2.5 A, or pacing too tight (checklist 5). |
| Want to start over | Hold the button 5 s. |

## Licence

MIT — see [LICENSE](LICENSE). `lib/qrcodegen` is Project Nayuki's QR Code
generator (MIT); `data/cert/cacert.pem` is Mozilla's CA list (MPL 2.0, via
certifi).
