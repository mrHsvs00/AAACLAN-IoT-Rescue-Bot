# AAACLAN — IoT Rescue Bot

ESP32 rescue rover with a servo arm and gripper, heat-point detection and live video, built for **GARUDA Operation: IoT Rescue Bot Challenge** (Internet of Things course).

Team AAACLAN · Team No. 27 · Play Order No. 16

## Features

- Remote control from a phone web dashboard through **Firebase Realtime Database** (no direct phone-to-ESP32 link)
- Real-time telemetry every 1 s: temperature, clock, SD status, servo position, activity log
- Heat-point checkpoint: when MLX90614 reads **≥ 45°C**, the robot sends `{"hotspot":true,"suhu":...}` to the committee database (`missions/team16`) and retries every 3 s until it succeeds
- Data logger on microSD (activity log + temperature CSV) with DS3231 RTC timestamps
- Live video from ESP32-CAM directly to the phone, no server
- WiFiManager on both boards: the hotspot can be changed without editing the code

## Architecture

```
Control phone (dashboard) ⇄ Team Firebase (/kontrol, /status) ⇄ ESP32 robot
ESP32 robot ──(≥ 45°C only)──> Committee Firebase (missions/team16)
ESP32-CAM ──(hotspot WiFi, no server)──> Camera phone
```

## Folder structure

```
firmware/AAACLAN/AAACLAN.ino          Robot firmware (ESP32 DevKit)
firmware/AAACLAN_CAM/AAACLAN_CAM.ino  Camera firmware (ESP32-CAM AI Thinker)
dashboard/dashboard_AAACLAN.html      Web dashboard (open in a phone browser)
```

## Hardware and pins (robot)

| Part | Pins |
|---|---|
| Motor driver | ENA 12, IN1 33, IN2 14, IN3 25, IN4 26, ENB 27 |
| Servo arm / gripper | 32 / 4 |
| MLX90614 | SDA 16, SCL 17 |
| DS3231 RTC | SDA 21, SCL 22 |
| microSD | CS 15 |

## How to run

1. **Firebase:** create a Realtime Database and allow read/write on `/kontrol` and `/status`. Replace `YOUR-PROJECT` with your database name in `AAACLAN.ino` (`fbHost`) and in `dashboard_AAACLAN.html` (`FB`).
2. **Arduino IDE:** install ESP32 board core 3.x and the libraries WiFiManager (tzapu), ESP32Servo, RTClib, Adafruit MLX90614.
3. **Upload robot:** board *ESP32 Dev Module*, Partition Scheme *Huge APP*.
4. **Upload camera:** board *AI Thinker ESP32-CAM*, PSRAM *Enabled*, Partition Scheme *Huge APP*.
5. **WiFi setup:** on first start, connect to `AAACLAN-SETUP` (robot) or `AAACAM-SETUP` (camera), choose the hotspot and enter its password.
6. **Use:** open `dashboard_AAACLAN.html` on the control phone. Open the camera's IP address (`.201` on the hotspot) on the camera phone.

## Demo video

*(YouTube link)*
