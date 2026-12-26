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
 * Works in Chrome on Android and Bluefy on iOS over HTTPS.
 */
export class ThunderboardBleBridge {
  constructor({ onStatus, onAudioPcm16k, onImuEvent, onLog }) {
    this.onStatus = onStatus || (() => {});
    this.onAudioPcm16k = onAudioPcm16k || (() => {});
    this.onImuEvent = onImuEvent || (() => {});
    this.onLog = onLog || (() => {});

    this.device = null;
    this.ledChar = null;
    this._writeQueue = Promise.resolve();
    this._lastLedKey = null;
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
      this._lastLedKey = null;
      this.state = { ...this.state, connected: false, listening: false };
      this.onStatus(this.state);
      this.onLog("Thunderboard disconnected.");
    });

    const server = await this.device.gatt.connect();
    const service = await server.getPrimaryService(THUNDERBOARD_SERVICE_UUID);

    const audioChar = await service.getCharacteristic(THUNDERBOARD_AUDIO_CHAR_UUID);
    const imuChar = await service.getCharacteristic(THUNDERBOARD_IMU_CHAR_UUID);
    this.ledChar = await service.getCharacteristic(THUNDERBOARD_LED_CHAR_UUID);
    this._lastLedKey = null;

    audioChar.addEventListener("characteristicvaluechanged", (e) => {
      if (this.state.muted) return;
      try {
        const decoded = decodeAdpcmPacket(e.target.value);
        this.onAudioPcm16k(decoded);
      } catch (err) {
        this.onLog(`Malformed audio packet: ${err.message}`);
      }
    });
    await audioChar.startNotifications();

    imuChar.addEventListener("characteristicvaluechanged", (e) => {
      try {
        const evt = parseImuPacket(e.target.value);
        // Firmware may update its own LEDs on local gestures/buttons; invalidate cache.
        this._lastLedKey = null;
        this.state = {
          ...this.state,
          posture: evt.posture,
          lastGesture: evt.gesture,
          batteryMv: evt.batteryMv,
        };
        this.onStatus(this.state);
        this.onImuEvent(evt);
      } catch (err) {
        this.onLog(`Malformed IMU packet: ${err.message}`);
      }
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

  /**
   * Serializes LED/mic control GATT writes and deduplicates redundant LED-only updates
   * so rapid state callbacks never trigger Web Bluetooth "GATT operation already in progress".
   */
  writeLed(modeName, micControlName = "no_change", rgbOverride = null) {
    if (!this.ledChar) return Promise.resolve();
    const payload = encodeLedCommand(modeName, micControlName, rgbOverride);
    const key = payload.join(",");
    if (micControlName === "no_change" && key === this._lastLedKey) {
      return Promise.resolve();
    }
    this._lastLedKey = key;

    const charRef = this.ledChar;
    const task = async () => {
      if (this.ledChar !== charRef || !this.device?.gatt?.connected) return;
      if (charRef.writeValueWithoutResponse) {
        await charRef.writeValueWithoutResponse(payload);
      } else {
        await charRef.writeValue(payload);
      }
    };

    this._writeQueue = this._writeQueue.then(task, task).catch((err) => {
      this._lastLedKey = null;
      this.onLog(`BLE LED write failed: ${err.message}`);
    });
    return this._writeQueue;
  }

  disconnect() {
    this._lastLedKey = null;
    if (this.device?.gatt?.connected) {
      this.device.gatt.disconnect();
    }
  }
}
