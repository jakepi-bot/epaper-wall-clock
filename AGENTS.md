# AGENTS.md — epaper-wall-clock

Wi-Fi e-paper wall clock: 7.5-inch 800×480 e-paper panel, ESP32-S3 (AtomS3
Lite), 3D-printed case, and a small Home Assistant feed server. Wakes every
minute for a partial refresh; syncs Wi-Fi hourly; runs on 3 AA cells.

**Repo class: Public.** Firmware: Arduino (arduino-cli / ESP32 Arduino core
4.0.0, GxEPD2 1.6.9, Adafruit GFX). Server: Python 3 stdlib (Linux,
systemd). Branch `main`.

## Commands

```bash
# Firmware (arduino-cli)
arduino-cli core install esp32:esp32
arduino-cli lib install "GxEPD2" "Adafruit GFX Library"
cd firmware
cp clock/secrets.h.example clock/secrets.h      # fill Wi-Fi + feed host/port — never commit
arduino-cli compile --fqbn "esp32:esp32:esp32s3:CDCOnBoot=cdc,FlashSize=8M,PSRAM=disabled,PartitionScheme=default_8MB" --output-dir ../build clock
arduino-cli upload -p /dev/ttyACM0 --fqbn "esp32:esp32:esp32s3:CDCOnBoot=cdc,FlashSize=8M,PSRAM=disabled,PartitionScheme=default_8MB" clock

# Feed server (on an always-on Linux host on the same LAN)
sudo install -m 755 server/clockfeed.py /opt/clockfeed/clockfeed.py
sudo install -m 644 server/clockfeed.env.example /etc/clockfeed.env
sudo chmod 600 /etc/clockfeed.env                # edit HA_URL, HA_TOKEN, entity ids
sudo install -m 644 server/clockfeed.service /etc/systemd/system/clockfeed.service
sudo systemctl enable --now clockfeed
curl -s http://localhost:8099/clock

# Regenerate glyph tables after editing gen_glyphs.py (needs Pillow)
(cd firmware/clock && python3 gen_glyphs.py)
```

## Project structure

- `firmware/clock/clock.ino` — clock logic, minute loop, Wi-Fi sync, DST helper (`centralOffset()`), drawing
- `firmware/clock/glyphs.h` + `gen_glyphs.py` — checked-in glyph tables + generator
- `firmware/clock/secrets.h.example` — Wi-Fi/feed placeholders (copy to git-ignored `secrets.h`)
- `server/clockfeed.py` — `GET /clock` JSON feed from Home Assistant; `clockfeed.env.example`, `clockfeed.service`
- `hardware/` — 3MF/STL case parts and README/wiring maps
- `build/` — compile output (git-ignored)

## Testing

- No automated test suite. Validation is an error-free `arduino-cli compile`
  plus on-device checks: minute partial refresh, hourly Wi-Fi/feed sync,
  battery wake, no ghosting (full refresh every 60th partial).
- Server: hit `curl http://localhost:8099/clock` and check JSON fields (`v`, `ts`,
  `dow`, `date`, `indoor`, `outdoor`, `event_*`, `sync_min`, `refresh_min`).
- Hardware 3D prints are in `hardware/` (Bambu Studio v17 3MF / STLs).

## Conventions

- **Do not call `display.hibernate()` between minute partials** — the UC8179
  loses the old-data plane; leaving the panel controller powered across deep
  sleep is what makes partial updates work. `CLOCK_DEBUG` defaults to `0`;
  keep it off for battery operation.
- `localTime()` uses a hard-coded US Central DST helper (`centralOffset()`); if
  making timezone behaviour configurable, keep the default working and document it.
- Glyph tables are indexed by character position — keep character-set order
  intact if regenerating.
- Never commit `secrets.h`, `clockfeed.env`, HA tokens, Wi-Fi credentials,
  personal hostnames/IPs or install-specific entity ids.
- Release: tag `vX.Y.Z` + GitHub release (source); no prebuilt firmware asset
  unless clearly labelled and built from the tagged source.

## Git workflow

- `main` is the source of truth; check `git status --short` and
  `git log @{u}..HEAD`; no force-push. Release identity:
  `jakepi-bot <jakepi-bot@users.noreply.github.com>`.

## Boundaries

- ✅ Always: compile after firmware edits; keep `secrets.h.example` and
  `clockfeed.env.example` free of real values; update README for wiring/pin or
  feed-contract changes; keep `hardware/` README consistent with file names.
- ⚠️ Ask first: changing the `/clock` JSON contract, pin map, display refresh
  strategy, sleep/power schedule, or case geometry.
- 🚫 Never: commit secrets/tokens/SSIDs/personal IPs or `build/` output; never
  add third-party code/assets without updates to README/licence notes.

## Gotchas

- A cold clock has no RTC chip; it relies on the stored epoch + hourly sync. A
  dead/blank face after deep sleep often means the feed host or Wi-Fi changed.
- Hold the Atom's button while plugging USB to enter download mode if upload
  fails; `arduino-cli` needs the exact FQBN above (8 MB flash, PSRAM disabled).
- `sync_min`/`refresh_min` in the `/clock` response tune the clock without a reflash.
