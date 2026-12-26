# Thunderboard Sense 2 (BRD4166A) × Gemini Live Voice Extension

A **standalone** BLE hardware extension that turns a **Silicon Labs BRD4166A (Thunderboard Sense 2 / SLTB004A)** into a wireless microphone, 6-axis IMU gesture controller, and RGB LED status puck for the **Gemini Multimodal Live API**, using your phone as the BLE bridge.

**Live Web Bridge (HTTPS / GitHub Pages):** https://saniljhaveri.github.io/thunderboard-gemini-ble/

## Layout

```text
thunderboard-gemini-ble/
├── protocol/
│   └── thunderboard-ble-protocol.json   # Shared GATT UUIDs, IMA-ADPCM frame, IMU & mic_control spec
├── firmware/                            # Zephyr RTOS firmware for BRD4166A (sltb004a)
│   ├── CMakeLists.txt
│   ├── prj.conf
│   ├── boards/sltb004a.overlay          # MIC_ENABLE (PF10) & IMU_ENABLE (PF8) power-domain GPIOs
│   └── src/
│       ├── main.c                       # Audio loop, IMU thread, ISR-safe debounced BTN0/BTN1, LEDs
│       ├── adpcm.{h,c}                  # 16 kHz IMA-ADPCM 4:1 encoder with persistent state
│       ├── imu_gestures.{h,c}           # 100 Hz jerk-based tap, edge-counted shake, posture/flip detector
│       └── ble_voice_service.{h,c}      # BLE 5.0 2M PHY GATT service with MTU-aware chunking
├── phone-bridge-web/                    # Zero-install Web Bluetooth PWA (Android Chrome / iOS Bluefy)
│   ├── index.html                       # Mobile UI, configurable model, ephemeral token auth, simulator
│   ├── ble-bridge.js                    # Serialized & deduplicated Web Bluetooth GATT client
│   ├── gemini-live.js                   # Direct Gemini Live API WebSocket + 24 kHz Web Audio playback
│   ├── adpcm.js                         # IMA-ADPCM codec + IMU parser + LED encoder
│   └── test-adpcm.mjs                   # Node.js codec & protocol tests
├── phone-bridge-android/                # Standalone pure-Kotlin Android BLE + Gemini Live classes
│   ├── ThunderboardProtocol.kt
│   └── ThunderboardGeminiBridge.kt
└── tests/host/
    └── test_firmware.c                  # Host C unit tests (ADPCM SNR + gesture detector)
```

## Hardware & Firmware Status (Important)

> **Not yet compiled with `west` or tested on physical BRD4166A hardware.** Host C tests (`adpcm.c`, `imu_gestures.c`) and JS tests pass in CI.

Upstream **Zephyr RTOS currently lacks two drivers for BRD4166A (`sltb004a`)**:
1. **ICM-20648 IMU**: Zephyr has no `invensense,icm20648` sensor driver. `imu_thread_fn` detects the missing driver and logs a warning while keeping BTN0/BTN1 active.
2. **EFR32 Series-1 USART I2S**: Zephyr does not ship an I2S driver for Series-1 USART1 (where the ICS-43434 mic sits on `PC7`/`PC8`/`PC9`), so no `i2s-rx` devicetree alias exists on `sltb004a`.

**Recommended paths to enable mic + IMU on hardware:**
- **Fastest (recommended):** Port `firmware/src/adpcm.{h,c}` and `firmware/src/imu_gestures.{h,c}` (which are pure C11 with zero Zephyr dependencies) into a **Silicon Labs Simplicity / Gecko SDK** Bluetooth project for BRD4166A, which already includes working `mic_i2s` and `icm20648` drivers.
- **Stay on Zephyr:** Add a raw SPI ICM-20648 reader (`WHO_AM_I` = `0xE0`, bank select `0x7F`, `PWR_MGMT_1` = `0x06`, `ACCEL_XOUT_H` = `0x2D`) and an EFR32 Series-1 USART1+LDMA I2S driver. `firmware/boards/sltb004a.overlay` already drives `MIC_ENABLE` (`PF10`) and `IMU_ENABLE` (`PF8`; verify against your BRD4166A revision schematic).

## IMU Gestures & Gemini Integration
- **Raise / tilt toward you** (`RaiseToTalk`) → opens mic stream to Gemini Live, LED cyan
- **Set flat on desk** (`LowerIdle`) → sends end-of-utterance + `audioStreamEnd`, LED amber
- **Flip face-down** (`FlipFaceDown`) → instant barge-in (cuts off Gemini audio playback + mutes mic), LED red
- **Flip face-up** (`FlipFaceUp`) → unmutes
- **Double-tap** / **`BTN0`** → toggles listening
- **Shake** → interrupts/cancels the current Gemini response
- **Posture change** (`OrientationSample`) → sends posture context to Gemini when connected
- **Gemini Function Calling** (in `phone-bridge-web`): Gemini can call `set_thunderboard_led` and `get_thunderboard_status` directly during a voice conversation.

## Quick Start

### 1. Run the Phone Bridge (Web Bluetooth)
Web Bluetooth requires **HTTPS** (or `http://localhost` on desktop only — a plain HTTP LAN server will not expose `navigator.bluetooth` on a phone).

- **On a phone (easiest):** Open https://saniljhaveri.github.io/thunderboard-gemini-ble/ in **Chrome on Android** or **Bluefy on iOS**.
- **Local desktop testing:**
  ```bash
  cd phone-bridge-web
  python3 -m http.server 8080
  # Open http://localhost:8080 (for phone testing over LAN, put Caddy/ngrok HTTPS in front)
  ```

**Model & Auth:**
- Defaults to `gemini-live-1` (editable in the UI).
- Supports **API Key** (`BidiGenerateContent?key=...`) for quick prototyping, or **Ephemeral Token** (`BidiGenerateContentConstrained?access_token=...`, minted server-side via `/v1beta/auth_tokens`) so your API key is not exposed in the browser.

### 2. Flash BRD4166A Firmware (Zephyr `west`)
```bash
west build -b sltb004a ./firmware
west flash
# Or drag build/zephyr/zephyr.bin onto the TB004 USB drive
```

### 3. Run Tests Locally
```bash
node phone-bridge-web/test-adpcm.mjs
gcc -std=c11 -Wall -Wextra -Werror -Ifirmware/src tests/host/test_firmware.c firmware/src/adpcm.c firmware/src/imu_gestures.c -lm -o /tmp/test_firmware && /tmp/test_firmware
```
