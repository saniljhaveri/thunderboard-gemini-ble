import {
  THUNDERBOARD_SERVICE_UUID,
  THUNDERBOARD_AUDIO_CHAR_UUID,
  THUNDERBOARD_IMU_CHAR_UUID,
  THUNDERBOARD_LED_CHAR_UUID,
  decodeAdpcmPacket,
  parseImuPacket,
  encodeLedCommand,
} from "./adpcm.js";

/**
 * Web Bluetooth central bridge for the Silicon Labs BRD4166A (Thunderboard Sense 2).
 * Works in Chrome on Android and Bluefy on iOS.
 */
export class ThunderboardBleBridge {
  constructor({ onStatus, onAudioPcm16k, onImuEvent, onLog }) {
    this.onStatus = onStatus || (() => {});
    this.onAudioPcm16k = onAudioPcm16k || (() => {});
    this.onImuEvent = onImuEvent || (() => {});
    this.onLog = onLog || (() => {});

    this.device = null;
    this.ledChar = null;
    this.state = {
      connected: false,
      deviceName: null,
      posture: "unknown",
      lastGesture: null,
      batteryMv: 0,
      listening: false,
      muted: false,
    };
  }

  async connect() {
    if (!navigator.bluetooth) {
      throw new Error("Web Bluetooth is not supported in this browser. Use Chrome on Android or Bluefy on iOS.");
    }

    this.onLog("Scanning for Thunderboard-Gemini (BRD4166A)...");
    this.device = await navigator.bluetooth.requestDevice({
      filters: [{ services: [THUNDERBOARD_SERVICE_UUID] }],
    });

    this.device.addEventListener("gattserverdisconnected", () => {
      this.ledChar = null;
      this.state = { ...this.state, connected: false, listening: false };
      this.onStatus(this.state);
      this.onLog("Thunderboard disconnected.");
    });

    const server = await this.device.gatt.connect();
    const service = await server.getPrimaryService(THUNDERBOARD_SERVICE_UUID);

    const audioChar = await service.getCharacteristic(THUNDERBOARD_AUDIO_CHAR_UUID);
    const imuChar = await service.getCharacteristic(THUNDERBOARD_IMU_CHAR_UUID);
    this.ledChar = await service.getCharacteristic(THUNDERBOARD_LED_CHAR_UUID);

    audioChar.addEventListener("characteristicvaluechanged", (e) => {
      if (this.state.muted) return;
      const decoded = decodeAdpcmPacket(e.target.value);
      this.onAudioPcm16k(decoded);
    });
    await audioChar.startNotifications();

    imuChar.addEventListener("characteristicvaluechanged", (e) => {
      const evt = parseImuPacket(e.target.value);
      this.state = {
        ...this.state,
        posture: evt.posture,
        lastGesture: evt.gesture,
        batteryMv: evt.batteryMv,
      };
      this.onStatus(this.state);
      this.onImuEvent(evt);
    });
    await imuChar.startNotifications();

    this.state = {
      ...this.state,
      connected: true,
      deviceName: this.device.name || "Thunderboard-Gemini",
    };
    this.onStatus(this.state);
    this.onLog(`Connected to ${this.state.deviceName}.`);
  }

  async writeLed(modeName, micControlName = "auto_imu", rgbOverride = null) {
    if (!this.ledChar) return;
    const payload = encodeLedCommand(modeName, micControlName, rgbOverride);
    if (this.ledChar.writeValueWithoutResponse) {
      await this.ledChar.writeValueWithoutResponse(payload);
    } else {
      await this.ledChar.writeValue(payload);
    }
  }

  disconnect() {
    if (this.device?.gatt?.connected) {
      this.device.gatt.disconnect();
    }
  }
}
