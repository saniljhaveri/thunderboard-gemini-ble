export const THUNDERBOARD_SERVICE_UUID = "7e570001-b4d4-4166-a000-000000000001";
export const THUNDERBOARD_AUDIO_CHAR_UUID = "7e570002-b4d4-4166-a000-000000000001";
export const THUNDERBOARD_IMU_CHAR_UUID = "7e570003-b4d4-4166-a000-000000000001";
export const THUNDERBOARD_LED_CHAR_UUID = "7e570004-b4d4-4166-a000-000000000001";

export const AUDIO_FLAG_END_OF_UTTERANCE = 1 << 0;
export const AUDIO_FLAG_VOICE_ACTIVE = 1 << 1;

const IMA_INDEX_TABLE = [-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8];
const IMA_STEP_TABLE = [
  7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
  34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
  157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658,
  724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024,
  3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
  15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
];

export const GESTURE_NAMES = {
  1: "raise_to_talk",
  2: "lower_idle",
  3: "flip_face_down",
  4: "flip_face_up",
  5: "double_tap",
  6: "shake",
  7: "button0_press",
  8: "button1_press",
  9: "orientation_sample",
};

export const POSTURE_NAMES = {
  0: "unknown",
  1: "on_desk",
  2: "in_hand",
  3: "face_down",
  4: "moving",
};

export const LED_MODES = {
  idle: { code: 0, rgb: [16, 24, 32], brightness: 24 },
  listening: { code: 1, rgb: [0, 220, 255], brightness: 180 },
  thinking: { code: 2, rgb: [255, 170, 0], brightness: 160 },
  speaking: { code: 3, rgb: [40, 120, 255], brightness: 200 },
  muted: { code: 4, rgb: [255, 24, 24], brightness: 140 },
  alert: { code: 5, rgb: [220, 40, 255], brightness: 200 },
  error: { code: 6, rgb: [255, 0, 0], brightness: 255 },
};

export const MIC_CONTROL = {
  no_change: 0,
  stream_on: 1,
  mute: 2,
  stream_off: 3,
};

function clamp(v, lo, hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

/** Decodes a BLE IMA-ADPCM packet (Uint8Array / DataView) into 16 kHz / 16-bit LE mono PCM. */
export function decodeAdpcmPacket(bytes) {
  const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  if (u8.length < 6) {
    throw new Error(`Audio packet too short: ${u8.length} bytes`);
  }
  const view = new DataView(u8.buffer, u8.byteOffset, u8.byteLength);
  const seq = view.getUint16(0, true);
  let predictor = view.getInt16(2, true);
  let index = clamp(u8[4], 0, 88);
  const flags = u8[5];

  const payloadLen = u8.length - 6;
  const pcm16Le = new Uint8Array(payloadLen * 4);
  const outView = new DataView(pcm16Le.buffer);
  let outOffset = 0;

  for (let i = 6; i < u8.length; i++) {
    const byte = u8[i];
    for (let shift = 0; shift <= 4; shift += 4) {
      const nibble = (byte >> shift) & 0x0f;
      const step = IMA_STEP_TABLE[index];
      let diff = step >> 3;
      if (nibble & 1) diff += step >> 2;
      if (nibble & 2) diff += step >> 1;
      if (nibble & 4) diff += step;
      predictor = clamp((nibble & 8) ? predictor - diff : predictor + diff, -32768, 32767);
      index = clamp(index + IMA_INDEX_TABLE[nibble], 0, 88);
      outView.setInt16(outOffset, predictor, true);
      outOffset += 2;
    }
  }

  return {
    seq,
    flags,
    endOfUtterance: (flags & AUDIO_FLAG_END_OF_UTTERANCE) !== 0,
    voiceActive: (flags & AUDIO_FLAG_VOICE_ACTIVE) !== 0,
    pcm16Le,
  };
}

/**
 * Encodes Int16Array mono PCM into a wire-format BLE IMA-ADPCM packet (for tests / simulator).
 * Pass an optional `state = { predictor: 0, index: 0 }` object to carry encoder state across
 * packets (matching the C firmware).
 */
export function encodeAdpcmPacket(seq, flags, samples, state = null) {
  let predictor = state ? clamp(state.predictor, -32768, 32767) : (samples.length > 0 ? samples[0] : 0);
  let index = state ? clamp(state.index, 0, 88) : 0;
  const out = new Uint8Array(6 + Math.ceil(samples.length / 2));
  const view = new DataView(out.buffer);
  view.setUint16(0, seq, true);
  view.setInt16(2, predictor, true);
  out[4] = index;
  out[5] = flags;

  const encodeNibble = (sample) => {
    const step = IMA_STEP_TABLE[index];
    let diff = sample - predictor;
    let nibble = 0;
    if (diff < 0) {
      nibble = 8;
      diff = -diff;
    }
    let vpdiff = step >> 3;
    if (diff >= step) {
      nibble |= 4;
      diff -= step;
      vpdiff += step;
    }
    if (diff >= step >> 1) {
      nibble |= 2;
      diff -= step >> 1;
      vpdiff += step >> 1;
    }
    if (diff >= step >> 2) {
      nibble |= 1;
      vpdiff += step >> 2;
    }
    predictor = clamp((nibble & 8) ? predictor - vpdiff : predictor + vpdiff, -32768, 32767);
    index = clamp(index + IMA_INDEX_TABLE[nibble], 0, 88);
    return nibble;
  };

  let pos = 6;
  for (let i = 0; i < samples.length; i += 2) {
    const lo = encodeNibble(samples[i]);
    const hi = i + 1 < samples.length ? encodeNibble(samples[i + 1]) : 0;
    out[pos++] = lo | (hi << 4);
  }
  if (state) {
    state.predictor = predictor;
    state.index = index;
  }
  return out;
}

/** Parses a 10-byte IMU/button BLE notification packet. */
export function parseImuPacket(bytes) {
  const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  if (u8.length < 10) {
    throw new Error(`IMU packet too short: ${u8.length} bytes`);
  }
  const view = new DataView(u8.buffer, u8.byteOffset, u8.byteLength);
  return {
    gestureCode: u8[0],
    gesture: GESTURE_NAMES[u8[0]] || "unknown",
    posture: POSTURE_NAMES[u8[1]] || "unknown",
    axMg: view.getInt16(2, true),
    ayMg: view.getInt16(4, true),
    azMg: view.getInt16(6, true),
    batteryMv: view.getUint16(8, true),
  };
}

/** Encodes a 6-byte RGB LED + mic control command for THUNDERBOARD_LED_CHAR_UUID. */
export function encodeLedCommand(modeName, micControlName = "no_change", rgbOverride = null) {
  const preset = LED_MODES[modeName] || LED_MODES.idle;
  const [r, g, b] = rgbOverride || preset.rgb;
  const mic = MIC_CONTROL[micControlName] ?? MIC_CONTROL.no_change;
  return new Uint8Array([preset.code, r & 0xff, g & 0xff, b & 0xff, preset.brightness & 0xff, mic]);
}
