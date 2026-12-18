<div align="center">

# 🧿 Zeus Charm — ESP32-S3 voice companion for Hermes agents

[![ESP-IDF](https://img.shields.io/badge/ESP--IDF-5.5.1-red?style=flat-square&logo=espressif&logoColor=white)](https://docs.espressif.com/projects/esp-idf/en/v5.5.1/esp32s3/get-started/)
[![Python](https://img.shields.io/badge/Python-3.11+-blue?style=flat-square&logo=python&logoColor=white)](https://python.org)
[![WebSocket](https://img.shields.io/badge/Protocol-WebSocket-green?style=flat-square&logo=websocket&logoColor=white)](https://developer.mozilla.org/en-US/docs/Web/API/WebSocket)
[![Licence](https://img.shields.io/badge/Licence-TBD-lightgrey?style=flat-square)](https://github.com/themani-dev/Zeus-Charm)

**A round-screen desk companion that listens, works, and answers out loud — no keyboard, no typing.**

A round-screen desk companion for your [Hermes](https://github.com/NousResearch/hermes-agent) agents. Hold the screen and talk; the face listens, works, then answers out loud with a mouth that follows the words. It runs on a **Waveshare ESP32-S3-Touch-LCD-1.46** and talks over Wi-Fi to a small bridge service that handles speech and the Hermes API.

[**🚀 Quick Start**](#-quick-start) · [**📡 Bridge Protocol**](#-bridge-protocol) · [**⚙️ Configuration**](#️-configuration-reference-bridge)

</div>

---

```plaintext
 ┌──────────────── board (ESP-IDF, C) ────────────────┐        ┌──────────── bridge (Python) ────────────┐
 │ touch · mic · speaker · accelerometer · 412 px LCD │        │ speech-to-text  (faster-whisper)        │
 │ animation player · mouth shapes · motion           │◄──WS──►│ Hermes API  (/v1/chat/completions, SSE) │
 └────────────────────────────────────────────────────┘  Wi-Fi │ text-to-speech  (Piper + phoneme timing)│
                                                                └─────────────────────────────────────────┘
```

---

## 📋 Table of Contents

- [What it does](#-what-it-does)
- [Hardware](#-hardware)
- [Repository layout](#-repository-layout)
- [Quick start](#-quick-start)
- [Bridge protocol](#-bridge-protocol)
- [Configuration reference (bridge)](#️-configuration-reference-bridge)
- [Things worth knowing](#-things-worth-knowing)
- [Credits](#-credits)
- [Status and licence](#-status-and-licence)

---

## 🎬 What it does

| Mode | When | Shows |
|---|---|---|
| **Mode select** | Boot; swipe from idle | Still image; tap to pick an agent (one agent for now) |
| **Idle** | Nothing happening | Random shuffle of the `idle` and `wake` clips |
| **Listen** | Finger held down | `listen` clip while the mic streams to the bridge |
| **Working** | You let go, Hermes is thinking | `work` clip |
| **Speaking** | Zeus answers | `idle` face with a mouth that follows the phonemes of the reply |
| **Milestone** | The reply congratulates you ("congrat…", "well done") | `level` clip once after the speech |

No text is ever drawn on the screen.

Motion (QMI8658 accelerometer):

- **Turn the board** in your hand and the picture rotates to keep Zeus upright, degree by degree.
- **Shake** it to interrupt Zeus, or to startle him when idle.
- **Screen face-down** for 1.5 s puts the display to sleep until you pick it up.
- Touching the screen while he talks also interrupts him.

---

## 🔧 Hardware

- Waveshare **ESP32-S3-Touch-LCD-1.46** ([wiki](https://docs.waveshare.com/ESP32-S3-Touch-LCD-1.46)): ESP32-S3R8, 16 MB flash, 8 MB PSRAM, 412×412 round LCD (SPD2010, QSPI) with touch, PCM5101 speaker, I2S microphone, QMI8658 IMU.
- A computer on the **same LAN** for the bridge (it also runs, or can reach, Hermes). The ESP32 cannot join a Tailscale network, so it needs a LAN address for the bridge.

---

## 📁 Repository layout

```plaintext
zeus_fw/            ESP-IDF firmware (C)
  main/main.c         state machine: modes, motion, mouth
  main/Player/        JPEG animation player, rotation, mouth drawing
  main/Audio/         I2S speaker + mic, playback clock
  main/Net/           Wi-Fi and WebSocket client (secrets.h.example lives here)
  main/Imu/           accelerometer: rotation angle, shake, face-down
  partitions.csv      nvs + 4 MB app + 11 MB `media` partition
bridge/             voice bridge (Python)
  zeus_bridge.py      WebSocket server <-> Hermes API
  voice.py            speech-to-text, text-to-speech, phoneme -> mouth shapes
  smoke.py            end-to-end test of a running bridge
  zeus-bridge.service systemd user service template
  env.example         configuration template
tools/
  fetch_vendor.sh     copies the Waveshare board drivers into zeus_fw/main
  pack_media.py       packs your avatar clips into the `media` partition image
```

The display, touch, I2C, IO-expander, IMU and LVGL-port drivers are Waveshare's. Their example repo has no licence file, so they are **not** stored here; `tools/fetch_vendor.sh` copies them from [waveshareteam/ESP32-S3-Touch-LCD-1.46](https://github.com/waveshareteam/ESP32-S3-Touch-LCD-1.46).

---

## 🚀 Quick start

### 1. Bridge (on the machine next to Hermes)

```bash
mkdir -p ~/zeus-bridge && cd ~/zeus-bridge
cp /path/to/Zeus-Charm/bridge/{zeus_bridge.py,voice.py,smoke.py,requirements.txt} .
python3 -m venv .venv && .venv/bin/pip install -r requirements.txt

# a Piper voice (any voice works; this one is what the project was tuned with)
mkdir voices && .venv/bin/python -m piper.download_voices --data-dir voices en_US-lessac-medium
```

Copy `env.example` to `.env`, set `ZEUS_TOKEN` (any long random string), the Hermes settings and the voice path, then `chmod 600 .env`.

Hermes must expose its API server. In Hermes this turns on when `API_SERVER_KEY` (16+ characters) is set in `~/.hermes/.env`, and per-profile routing (`/p/<profile>/`) needs the same key in that profile's own `.env`. Restart the Hermes gateway afterwards. The API listens on `127.0.0.1:8642`, which is why the bridge runs on the same machine.

Run it:

```bash
set -a; . ./.env; set +a; .venv/bin/python zeus_bridge.py          # foreground
# or install bridge/zeus-bridge.service as a systemd user service
```

Open the bridge's port to your LAN (for example `sudo ufw allow from 192.168.0.0/24 to any port 8766 proto tcp`), then check it:

```bash
curl http://<bridge-host>:8766/health
Q="Zeus, say hello" .venv/bin/python smoke.py "ws://127.0.0.1:8766/ws?token=$ZEUS_TOKEN"
```

> With `ZEUS_STT`/`ZEUS_TTS` unset the bridge uses stub engines (tones instead of speech) and with `HERMES_URL` unset it echoes, which is handy for wiring tests.

### 2. Avatar media

Put your clips in `media/src/` with these names, then pack them:

| File | Used for |
|---|---|
| `mode-select.webp` | Mode-select still |
| `idle.mp4` | Idle, and the face while speaking (frontal view, mouth under the moustache) |
| `listen.mp4` | Listening (cropped to a square on the face; edit the crop in `tools/pack_media.py`) |
| `waking.mp4` | Idle shuffle partner |
| `working.mp4` | Working |
| `milestone-level-up.mp4` | Milestone |

```bash
python3 tools/pack_media.py media/media.bin      # needs ffmpeg
```

Frames are packed as 416×416 JPEG at 12 fps (a multiple of 8 for the decoder; the 412 px panel clips 2 px per side). The image must fit in the 11 MB partition.

### 3. Firmware

Install [ESP-IDF 5.5.1](https://docs.espressif.com/projects/esp-idf/en/v5.5.1/esp32s3/get-started/) and export its environment, then:

```bash
tools/fetch_vendor.sh                                    # Waveshare drivers
cp zeus_fw/main/Net/secrets.h.example zeus_fw/main/Net/secrets.h
$EDITOR zeus_fw/main/Net/secrets.h                       # Wi-Fi, bridge URL, token
cd zeus_fw && idf.py set-target esp32s3 && idf.py build
```

Flash the app and the media image (the `media` partition starts at `0x410000`):

```bash
cd build && esptool --chip esp32s3 -p <port> -b 921600 write_flash @flash_args 0x410000 ../../media/media.bin
```

> `secrets.h` is git-ignored. If the board stops responding to esptool, hold **BOOT** while plugging in USB to enter the bootloader.

---

## 📡 Bridge protocol

One WebSocket at `/ws?token=…`. Text frames are JSON; binary frames are PCM (signed 16-bit little-endian, mono, 16 kHz).

| Direction | Message |
|---|---|
| Device → bridge | `{"type":"listen"}`, then binary mic frames, then `{"type":"end"}` |
| Device → bridge | `{"type":"cancel"}` (also interrupts a reply in progress) |
| Bridge → device | `{"type":"vis","e":[[ms,shape],…]}` mouth shapes, `ms` from the first speech byte of the turn |
| Bridge → device | Binary PCM frames of the spoken reply, then `{"type":"audio_end"}` |
| Bridge → device | `{"type":"milestone"}` when the reply congratulates you |
| Bridge → device | `{"type":"error","text":"…"}` (followed by `audio_end`) |

Mouth shapes: `0` rest, `1` wide open, `2` mid, `3` wide narrow, `4` round open, `5` small round, `6` lips pressed, `7` lip-on-teeth, `8` teeth/tongue. Piper's per-phoneme durations (needs the `onnx` package) set when each shape starts; the board counts samples handed to the speaker as its clock, minus 70 ms for the speaker's DMA buffering (`AUDIO_LAG_MS` in `main.c`).

---

## ⚙️ Configuration reference (bridge)

| Variable | Meaning |
|---|---|
| `ZEUS_TOKEN` | Shared secret; unset disables auth (LAN testing only) |
| `ZEUS_PORT` | Listen port (default 8765) |
| `HERMES_URL`, `API_SERVER_KEY` | Hermes API; leave `HERMES_URL` unset for echo mode |
| `HERMES_PROFILE`, `HERMES_MODEL` | Profile routed via `/p/<profile>/`; model name (default `hermes-agent`) |
| `ZEUS_STT`, `ZEUS_TTS` | `whisper` / `piper`, or `stub` |
| `ZEUS_WHISPER_MODEL`, `ZEUS_LANG`, `ZEUS_STT_HINT` | Whisper model size (`base`), language (`en`), words to spell correctly |
| `ZEUS_PIPER_VOICE` | Path to a Piper `.onnx` voice |

Spoken turns carry a short style instruction (one to three plain sentences, no markdown). A reply counts as a milestone when it matches `congrat…` or `well done` (`_CONGRATS` in `zeus_bridge.py`).

---

## 💡 Things worth knowing

- **Why C and not MicroPython?** The first attempt used `lvgl_micropython`. Its SPD2010 display path never produced a clean image on this board (the IO-expander driver uses the wrong register layout for the TCA9554 and the display init never sends display-on), so the firmware moved to ESP-IDF.
- **Rotation calibration.** `THETA_UP` in `zeus_fw/main/Imu/imu.c` is the accelerometer angle that means "upright" on the author's board and axis orientation. If the picture is off by a quarter turn, hold the board upright, read `atan2(ax, ay)` and set it.
- **Rotation cost.** The picture is rotated in software (nearest neighbour, about 28 ms per frame) in addition to about 30 ms of JPEG decoding, which fits the 83 ms frame budget at 12 fps. Bilinear sampling would not fit.
- **Security.** The Wi-Fi password lives in `secrets.h` on your machine and in the device flash; the Hermes API key lives only on the bridge host. Use a long random `ZEUS_TOKEN`; the token travels in the WebSocket URL on your LAN in clear text. Do not expose the bridge port beyond your LAN.

---

## 🙏 Credits

[Waveshare](https://github.com/waveshareteam/ESP32-S3-Touch-LCD-1.46) board drivers · [LVGL](https://lvgl.io) 8.3 · [esp_new_jpeg](https://github.com/espressif/idf-extra-components/tree/master/esp_new_jpeg) · [esp_websocket_client](https://components.espressif.com/components/espressif/esp_websocket_client) · [faster-whisper](https://github.com/SYSTRAN/faster-whisper) · [Piper](https://github.com/OHF-voice/piper1-gpl) · [Hermes Agent](https://github.com/NousResearch/hermes-agent).

---

## 🗺 Status and licence

A working prototype.

- [ ] Wake word ("Zeus")
- [ ] Switching between several agents
- [ ] Tamagotchi-style stats

No licence has been chosen yet.

---

<div align="center">

Maintained by **themani-dev** · Hardware-specific paths and secrets stay off this repo.

</div>
