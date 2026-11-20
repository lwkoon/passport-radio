# 📻 Passport Radio

**Malaysian internet radio firmware for the [FoloToy AI Passport](https://github.com/FoloToy/ai-passport)**
(ESP32-C3, 8 MB flash, **no PSRAM**, 240×320 screen, three buttons).

Turn the badge into a pocket Wi-Fi radio: MY FM, Melody, 988, HITZ, Sinar and more.
It shows the song title (with Chinese characters), keeps buffering through Wi-Fi hiccups,
and is set up from your phone, with no app and no account.

## Features

- **18 built-in Malaysian stations**, all checked to work over plain HTTP
  - 中文: MY FM, Melody, 988 FM, AI FM, goXuan
  - English: HITZ, MIX FM, LITE FM, Fly FM, TRAXX FM, BFM 89.9
  - Melayu: Sinar, Zayan, Hot FM, Kool FM, Gegar, Klasik
  - Tamil: Raaga
- **AAC and MP3** decoding (Espressif `esp_audio_codec`), stereo downmixed to the mono speaker
- **Now playing**: ICY `StreamTitle` shown with a built-in 7,681-glyph CJK font (GB2312)
- **Phone setup portal**: hotspot (password `passport`) `PassportRadio-XXXX` with a captive page to pick Wi-Fi
  and add your own stations (`Name|http://stream-url`, one per line)
- Follows the 302 redirects and short-lived tokens used by Revma and StreamTheWorld streams
- Automatic reconnect with back-off, rebuffering on underrun, clock synced over NTP (UTC+8)
- Remembers the station, volume and play state; starts playing when powered on
- Screen dims after 20 s while playing and turns off after 60 s when stopped

## Controls

| Button | Action |
|---|---|
| ▲ / ▼ click | previous / next station |
| OK click | play / stop |
| hold ▲ / ▼ | volume +10 / −10 |
| hold OK | Wi-Fi setup (OK again to confirm) |

## Install

### Prebuilt

Download `passport-radio-merged.bin` from the
[Actions artifacts / Releases](../../actions), then:

```sh
pip install esptool
python -m esptool --chip esp32c3 -p <PORT> write-flash 0x0 passport-radio-merged.bin
```

> ⚠️ Back up your factory firmware first:
> `python -m esptool --chip esp32c3 -p <PORT> read-flash 0 0x800000 passport_factory.bin`

### Build from source

ESP-IDF **v5.5.3**, target `esp32c3`:

```sh
idf.py set-target esp32c3
idf.py build
idf.py -p <PORT> flash monitor
```

### First run

1. With no Wi-Fi saved, the badge opens a hotspot named **`PassportRadio-XXXX`** (password **`passport`**) and shows a QR code.
2. Join it from your phone; the setup page opens (or browse to **http://192.168.4.1**).
3. Choose your **2.4 GHz** Wi-Fi, enter the password, and tap **Save & restart**.

## How it works

```
Wi-Fi ─► HTTP/1.0 client (302 redirects, ICY metadata) ─► 24 KB stream buffer
        ─► esp_audio_simple_dec (AAC-LC / MP3) ─► stereo→mono ─► ES8311 ─► speaker
LVGL UI task polls player / network state (no cross-task LVGL calls)
```

| File | Role |
|---|---|
| `main/player.c` | network task (socket, redirects, ICY strip) + decode task |
| `main/wifi_setup.c` | STA connect, setup hotspot, captive DNS, web form, SNTP |
| `main/stations.c` | built-in station table + custom stations from NVS |
| `main/ui.c` | LVGL screens (now playing, equalizer, setup QR) |
| `main/app_main.c` | start-up, key handling, backlight, autoplay |
| `main/fonts/font_cjk_16.c` | generated CJK font ([`tools/gen_font.py`](tools/gen_font.py)) |
| `components/bsp` | FoloToy board support package (display, audio, buttons, battery) |

### Memory notes (no PSRAM)

The ESP32-C3 has about 230 KB of heap at boot. Wi-Fi, LVGL and the AAC decoder (~57 KB)
all share it, so the design is deliberately small:

- **Plain HTTP only.** A TLS session would cost ~40 KB, and every built-in station also serves HTTP.
- The HE-AAC streams play their **AAC-LC core** (22.05/24 kHz) with SBR disabled.
- LVGL draws through a 20-line partial buffer, and Bluetooth is disabled.
- Measured on hardware: decode ~6 % CPU, minimum free heap ~17 KB, no underruns on MY FM.

### CJK font

`lv_font_conv` produces corrupt bitmaps on current Node.js (see FoloToy's
`docs/reference/shinku-chen/lvgl-cjk-font-subsets.md`), so `tools/gen_font.py` rasterises
Noto Sans CJK SC with Pillow/FreeType. It emits LVGL 9 `FORMAT0_TINY` + `SPARSE_TINY` cmaps and
re-decodes every glyph pixel by pixel before writing the C file.

```sh
python tools/gen_font.py NotoSansCJKsc-Regular.otf 16 font_cjk_16 main/fonts/font_cjk_16.c main/fonts/inventory_16.txt
```

## Credits & licences

- Based on the [FoloToy AI Passport](https://github.com/FoloToy/ai-passport) baseline
  (upstream commit `e85197d`, MIT). FoloToy's original documentation is in
  [`docs/`](docs/README.md) (hardware guide, BSP notes, developer reference).
- Font glyphs are derived from **Noto Sans CJK SC** © Google/Adobe, under the
  [SIL Open Font License 1.1](main/fonts/OFL.txt).
- Audio decoding by Espressif [`esp_audio_codec`](https://components.espressif.com/components/espressif/esp_audio_codec).
- Station streams belong to their broadcasters (Astro Radio, Media Prima, BFM, RTM and others).
  This project only links to their public web streams for personal listening.

MIT licensed. See [LICENSE](LICENSE).
