# ESP32-S3 Smart Security (Motion Cam + DoorLock)

Unified ESP32-S3 smart security system combining **live MJPEG camera streaming & Telegram alerts** ([esp32s3-motion-cam](https://github.com/Mahbodbe/esp32s3-motion-cam)) with **RFID, 4×4 keypad, NVS persistent auth, and intrusion sensors** ([esp32-doorlock](https://github.com/Mahbodbe/esp32-doorlock)) via **Git Submodules**.

![Smart Security Demo](docs/demo.gif)

## Architecture
- `modules/motion-cam` — Camera (`GC2145`), motion detection, FreeRTOS Telegram queue/task, and MJPEG stream server.
- `modules/doorlock` — MFRC522 RFID, 4×4 Keypad, NVS `Preferences` auth, PIR + Laser/LDR + Buzzer.
- `include/smart_web.h` — Dual-port web server: Port `80` serves the **Virtual 16×2 LCD** (`/status` JSON, auto-refreshing every 1s) and Port `81` serves `/stream` (auto-reconnects after ESP32 reboot).
- `src/main.cpp` — Unified state machine (`NORMAL`, `UNLOCKED`, `ADMIN`) with 3-attempt keypad lockout, 3-attempt RFID alarm, and Telegram photo alerts.

## Build & Upload
1. Clone with submodules:
   ```bash
   git clone --recursive https://github.com/Mahbodbe/esp32-smart-security.git
   ```
2. Add your WiFi & Telegram credentials in `include/config_tg.h`.
3. Build & upload with **PlatformIO** (`freenove_esp32_s3_wroom`).
