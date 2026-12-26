# Thunderboard Sense 2 (BRD4166A) × Gemini Live Voice Extension

A **standalone** BLE hardware extension that turns a **Silicon Labs BRD4166A (Thunderboard Sense 2 / SLTB004A)** into a wireless microphone, 6-axis IMU gesture controller, and RGB LED status puck for the **Gemini Multimodal Live API**, using your phone as the BLE bridge.

Completely independent of `mobile-harness` — no Rust/FFI or harness dependencies.

## Layout

```text
thunderboard-gemini/
├── protocol/
│   └── thunderboard-ble-protocol.json   # Shared GATT UUIDs, IMA-ADPCM frame & IMU gesture spec
├── firmware/                            # Zephyr RTOS firmware for BRD4166A (sltb004a)
│   ├── CMakeLists.txt
│   ├── prj.conf
│   └── src/
│       ├── main.c                       # ICS-43434 I2S mic + ICM-20648 IMU + BTN0/BTN1 + LEDs
│       ├── adpcm.{h,c}                  # 16 kHz IMA-ADPCM 4:1 encoder (166 B / 20 ms)
│       ├── imu_gestures.{h,c}           # On-board 50 Hz gesture classifier
│       └── ble_voice_service.{h,c}      # BLE 5.0 2M PHY GATT service
├── phone-bridge-web/                    # Zero-install Web Bluetooth PWA (Android Chrome / iOS Bluefy)
│   ├── index.html                       # Mobile UI + Gemini tool calling + gesture simulator
│   ├── ble-bridge.js                    # Web Bluetooth GATT client
│   ├── gemini-live.js                   # Direct Gemini Live API WebSocket + 24 kHz Web Audio playback
│   ├── adpcm.js                         # IMA-ADPCM decoder + IMU parser + LED encoder
│   └── test-adpcm.mjs                   # Node.js codec & protocol unit tests
└── phone-bridge-android/                # Standalone pure-Kotlin Android BLE + Gemini Live classes
    ├── ThunderboardProtocol.kt
    └── ThunderboardGeminiBridge.kt
```

## IMU Gestures & Gemini Integration
- **Raise / tilt toward you** (`RaiseToTalk`) → opens mic stream to Gemini Live, LED cyan
- **Set flat on desk** (`LowerIdle`) → sends `audioStreamEnd`, LED amber
- **Flip face-down** (`FlipFaceDown`) → instant barge-in (cuts off Gemini audio playback + mutes mic), LED red
- **Flip face-up** (`FlipFaceUp`) → unmutes
- **Double-tap** / **`BTN0`** → toggles listening
- **Shake** → interrupts/cancels the current Gemini response
- **Gemini Function Calling** (in `phone-bridge-web`): Gemini can call `set_thunderboard_led` and `get_thunderboard_status` directly during a voice conversation.

## Quick Start

### 1. Flash BRD4166A Firmware (Zephyr `west`)
```bash
west build -b sltb004a /home/antigravity/thunderboard-gemini/firmware
west flash
# Or drag build/zephyr/zephyr.bin onto the TB004 USB drive
```

### 2. Run the Phone Bridge (Web Bluetooth)
Serve `phone-bridge-web/` over HTTPS (Web Bluetooth requires HTTPS or `localhost`):
```bash
cd phone-bridge-web
python3 -m http.server 8080
```
Open on your phone (Chrome on Android, or Bluefy on iOS), enter your Gemini API key, and tap **Pair BRD4166A (BLE)**.
