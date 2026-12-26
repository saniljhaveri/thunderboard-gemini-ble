import assert from "node:assert/strict";
import {
  AUDIO_FLAG_VOICE_ACTIVE,
  encodeAdpcmPacket,
  decodeAdpcmPacket,
  parseImuPacket,
  encodeLedCommand,
} from "./adpcm.js";

// 1. IMA-ADPCM round-trip test (320 samples = 20 ms @ 16 kHz)
const samples = new Int16Array(320);
for (let i = 0; i < 320; i++) {
  samples[i] = Math.round(Math.sin((2 * Math.PI * 440 * i) / 16000) * 12000);
}
const encoded = encodeAdpcmPacket(7, AUDIO_FLAG_VOICE_ACTIVE, samples);
assert.equal(encoded.length, 166);

const decoded = decodeAdpcmPacket(encoded);
assert.equal(decoded.seq, 7);
assert.equal(decoded.voiceActive, true);
assert.equal(decoded.endOfUtterance, false);
assert.equal(decoded.pcm16Le.length, 640);

const view = new DataView(decoded.pcm16Le.buffer);
let absErr = 0;
for (let i = 0; i < 320; i++) {
  absErr += Math.abs(samples[i] - view.getInt16(i * 2, true));
}
assert.ok(absErr / 320 < 600, `ADPCM mean error too high: ${absErr / 320}`);

// 2. IMU packet parse test (FlipFaceDown, z = -1000 mg, battery = 3000 mV)
const imuBytes = new Uint8Array([3, 3, 0, 0, 0, 0, 0x18, 0xfc, 0xb8, 0x0b]);
const imu = parseImuPacket(imuBytes);
assert.equal(imu.gesture, "flip_face_down");
assert.equal(imu.posture, "face_down");
assert.equal(imu.azMg, -1000);
assert.equal(imu.batteryMv, 3000);

// 3. LED command encode test
const led = encodeLedCommand("muted", "force_mute");
assert.deepEqual([...led], [4, 255, 24, 24, 140, 2]);

console.log("All thunderboard-gemini Web Bridge codec & protocol tests passed!");
