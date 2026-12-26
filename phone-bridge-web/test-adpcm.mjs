import assert from "node:assert/strict";
import fs from "node:fs";
import {
  AUDIO_FLAG_END_OF_UTTERANCE,
  AUDIO_FLAG_VOICE_ACTIVE,
  encodeAdpcmPacket,
  decodeAdpcmPacket,
  parseImuPacket,
  encodeLedCommand,
} from "./adpcm.js";

function computeSnrDb(orig, decodedPcm16Le) {
  const view = new DataView(decodedPcm16Le.buffer, decodedPcm16Le.byteOffset, decodedPcm16Le.byteLength);
  let sigPow = 0;
  let errPow = 0;
  for (let i = 0; i < orig.length; i++) {
    const s = orig[i];
    const d = view.getInt16(i * 2, true);
    sigPow += s * s;
    errPow += (s - d) * (s - d);
  }
  return 10 * Math.log10(sigPow / Math.max(errPow, 1));
}

// 1. Multi-packet IMA-ADPCM round-trip with persistent state (5 x 20 ms @ 16 kHz)
const state = { predictor: 0, index: 0 };
for (let pktIdx = 0; pktIdx < 5; pktIdx++) {
  const samples = new Int16Array(320);
  for (let i = 0; i < 320; i++) {
    const n = pktIdx * 320 + i;
    samples[i] = Math.round(Math.sin((2 * Math.PI * 440 * n) / 16000) * 12000);
  }
  const encoded = encodeAdpcmPacket(pktIdx, AUDIO_FLAG_VOICE_ACTIVE, samples, state);
  assert.equal(encoded.length, 166);

  const decoded = decodeAdpcmPacket(encoded);
  assert.equal(decoded.seq, pktIdx);
  assert.equal(decoded.voiceActive, true);
  assert.equal(decoded.endOfUtterance, false);
  assert.equal(decoded.pcm16Le.length, 640);

  const snr = computeSnrDb(samples, decoded.pcm16Le);
  const minSnr = pktIdx === 0 ? 15 : 25;
  assert.ok(snr > minSnr, `Packet ${pktIdx} ADPCM SNR too low: ${snr.toFixed(1)} dB (expected > ${minSnr})`);
}

// 2. Header-only End-of-Utterance packet (0 samples, 6 bytes)
const eouEncoded = encodeAdpcmPacket(42, AUDIO_FLAG_END_OF_UTTERANCE, new Int16Array(0), state);
assert.equal(eouEncoded.length, 6);
const eouDecoded = decodeAdpcmPacket(eouEncoded);
assert.equal(eouDecoded.seq, 42);
assert.equal(eouDecoded.endOfUtterance, true);
assert.equal(eouDecoded.voiceActive, false);
assert.equal(eouDecoded.pcm16Le.length, 0);

// 3. IMU packet parse test (FlipFaceDown, z = -1000 mg, battery = 3000 mV)
const imuBytes = new Uint8Array([3, 3, 0, 0, 0, 0, 0x18, 0xfc, 0xb8, 0x0b]);
const imu = parseImuPacket(imuBytes);
assert.equal(imu.gesture, "flip_face_down");
assert.equal(imu.posture, "face_down");
assert.equal(imu.azMg, -1000);
assert.equal(imu.batteryMv, 3000);

// 4. LED command encode tests (new mic_control mapping)
assert.deepEqual([...encodeLedCommand("idle")], [0, 16, 24, 32, 24, 0]);
assert.deepEqual([...encodeLedCommand("listening", "stream_on")], [1, 0, 220, 255, 180, 1]);
assert.deepEqual([...encodeLedCommand("muted", "mute")], [4, 255, 24, 24, 140, 2]);
assert.deepEqual([...encodeLedCommand("thinking", "stream_off")], [2, 255, 170, 0, 160, 3]);

// 5. Optional C->JS wire cross-check: pass path to binary packet dumped by test_firmware
if (process.argv[2]) {
  const cPacket = new Uint8Array(fs.readFileSync(process.argv[2]));
  assert.equal(cPacket.length, 166);
  const decoded = decodeAdpcmPacket(cPacket);
  assert.equal(decoded.seq, 1);
  assert.equal(decoded.voiceActive, true);
  assert.equal(decoded.pcm16Le.length, 640);
  const expected = new Int16Array(320);
  for (let i = 0; i < 320; i++) {
    const n = 320 + i;
    expected[i] = Math.round(Math.sin((2 * Math.PI * 440 * n) / 16000) * 12000);
  }
  const snr = computeSnrDb(expected, decoded.pcm16Le);
  assert.ok(snr > 25, `C->JS ADPCM cross-check SNR too low: ${snr.toFixed(1)} dB`);
  console.log(`C->JS ADPCM wire cross-check passed (SNR = ${snr.toFixed(1)} dB).`);
}

console.log("All thunderboard-gemini Web Bridge codec & protocol tests passed!");
