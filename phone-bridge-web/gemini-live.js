/**
 * Direct browser/phone WebSocket client for the Gemini Multimodal Live API.
 * Streams 16 kHz PCM from the BRD4166A mic, plays 24 kHz PCM replies via Web Audio API,
 * and exposes Thunderboard hardware tools (RGB LEDs + IMU posture) directly to Gemini.
 */
export class GeminiLiveClient {
  constructor({
    model = "gemini-2.5-flash-native-audio-preview-12-2025",
    onState,
    onTranscript,
    onToolCall,
    onError,
  }) {
    this.model = model;
    this.onState = onState || (() => {});
    this.onTranscript = onTranscript || (() => {});
    this.onToolCall = onToolCall || (async () => ({ ok: true }));
    this.onError = onError || (() => {});

    this.ws = null;
    this.setupComplete = false;
    this.audioCtx = null;
    this.nextPlayTime = 0;
    this.activeSources = new Set();
  }

  get isReady() {
    return this.ws && this.ws.readyState === WebSocket.OPEN && this.setupComplete;
  }

  connect(apiKey) {
    if (!apiKey || !apiKey.trim()) {
      this.onError("Enter your Gemini API key first.");
      return;
    }
    this.disconnect();
    this.onState("connecting");
    this.ensureAudioContext();

    const url =
      "wss://generativelanguage.googleapis.com/ws/google.ai.generativelanguage.v1beta." +
      `GenerativeService.BidiGenerateContent?key=${encodeURIComponent(apiKey.trim())}`;

    this.ws = new WebSocket(url);

    this.ws.onopen = () => {
      const setup = {
        setup: {
          model: `models/${this.model}`,
          generationConfig: {
            responseModalities: ["AUDIO"],
          },
          systemInstruction: {
            parts: [
              {
                text:
                  "You are a concise, natural voice assistant extended with a Silicon Labs " +
                  "Thunderboard Sense 2 (BRD4166A) BLE microphone and 6-axis IMU puck. " +
                  "You can inspect the board's IMU posture or set its RGB LEDs using your tools. " +
                  "Keep spoken replies brief and conversational.",
              },
            ],
          },
          tools: [
            {
              functionDeclarations: [
                {
                  name: "set_thunderboard_led",
                  description: "Set the Thunderboard Sense 2 RGB LED mode or custom RGB color.",
                  parameters: {
                    type: "OBJECT",
                    properties: {
                      mode: {
                        type: "STRING",
                        enum: ["idle", "listening", "thinking", "speaking", "muted", "alert"],
                      },
                      r: { type: "INTEGER" },
                      g: { type: "INTEGER" },
                      b: { type: "INTEGER" },
                    },
                    required: ["mode"],
                  },
                },
                {
                  name: "get_thunderboard_status",
                  description: "Read the Thunderboard Sense 2 current IMU posture, last gesture, and battery.",
                  parameters: { type: "OBJECT", properties: {} },
                },
              ],
            },
          ],
        },
      };
      this.ws.send(JSON.stringify(setup));
    };

    this.ws.onmessage = async (event) => {
      const raw = typeof event.data === "string" ? event.data : await event.data.text();
      await this.handleServerMessage(raw);
    };

    this.ws.onerror = () => {
      this.onError("Gemini Live WebSocket connection error.");
    };

    this.ws.onclose = () => {
      this.setupComplete = false;
      this.onState("disconnected");
    };
  }

  sendPcm16k(pcm16LeBytes) {
    if (!this.isReady || !pcm16LeBytes.length) return;
    let binary = "";
    for (let i = 0; i < pcm16LeBytes.length; i++) {
      binary += String.fromCharCode(pcm16LeBytes[i]);
    }
    this.ws.send(
      JSON.stringify({
        realtimeInput: {
          audio: {
            mimeType: "audio/pcm;rate=16000",
            data: btoa(binary),
          },
        },
      })
    );
  }

  sendAudioStreamEnd() {
    if (!this.isReady) return;
    this.ws.send(JSON.stringify({ realtimeInput: { audioStreamEnd: true } }));
  }

  sendImuContext(note) {
    if (!this.isReady) return;
    this.ws.send(
      JSON.stringify({
        clientContent: {
          turns: [{ role: "user", parts: [{ text: `[Thunderboard IMU] ${note}` }] }],
          turnComplete: false,
        },
      })
    );
  }

  interruptPlayback() {
    for (const src of this.activeSources) {
      try {
        src.stop();
      } catch {
        // already stopped
      }
    }
    this.activeSources.clear();
    if (this.audioCtx) {
      this.nextPlayTime = this.audioCtx.currentTime;
    }
    if (this.setupComplete) {
      this.onState("ready");
    }
  }

  disconnect() {
    this.setupComplete = false;
    this.interruptPlayback();
    if (this.ws) {
      try {
        this.ws.close(1000, "client disconnect");
      } catch {
        // ignore
      }
      this.ws = null;
    }
    this.onState("disconnected");
  }

  ensureAudioContext() {
    if (!this.audioCtx) {
      const AudioCtx = window.AudioContext || window.webkitAudioContext;
      this.audioCtx = new AudioCtx({ sampleRate: 24000 });
      this.nextPlayTime = this.audioCtx.currentTime;
    }
    if (this.audioCtx.state === "suspended") {
      this.audioCtx.resume();
    }
  }

  playPcm24kBase64(b64) {
    this.ensureAudioContext();
    const binary = atob(b64);
    const len = binary.length;
    const bytes = new Uint8Array(len);
    for (let i = 0; i < len; i++) bytes[i] = binary.charCodeAt(i);

    const view = new DataView(bytes.buffer);
    const sampleCount = Math.floor(len / 2);
    const buffer = this.audioCtx.createBuffer(1, sampleCount, 24000);
    const channel = buffer.getChannelData(0);
    for (let i = 0; i < sampleCount; i++) {
      channel[i] = view.getInt16(i * 2, true) / 32768;
    }

    const src = this.audioCtx.createBufferSource();
    src.buffer = buffer;
    src.connect(this.audioCtx.destination);
    const startAt = Math.max(this.audioCtx.currentTime, this.nextPlayTime);
    src.start(startAt);
    this.nextPlayTime = startAt + buffer.duration;
    this.activeSources.add(src);
    src.onended = () => this.activeSources.delete(src);
  }

  async handleServerMessage(raw) {
    let msg;
    try {
      msg = JSON.parse(raw);
    } catch {
      return;
    }

    if (msg.setupComplete) {
      this.setupComplete = true;
      this.onState("ready");
      return;
    }

    if (msg.toolCall && Array.isArray(msg.toolCall.functionCalls)) {
      const responses = [];
      for (const call of msg.toolCall.functionCalls) {
        const result = await this.onToolCall(call.name, call.args || {});
        responses.push({ id: call.id, name: call.name, response: result });
      }
      if (this.isReady) {
        this.ws.send(JSON.stringify({ toolResponse: { functionResponses: responses } }));
      }
      return;
    }

    const sc = msg.serverContent;
    if (!sc) return;

    if (sc.interrupted) {
      this.interruptPlayback();
      return;
    }

    const parts = sc.modelTurn?.parts || [];
    for (const part of parts) {
      if (part.text) this.onTranscript(part.text);
      if (part.inlineData?.mimeType?.startsWith("audio/pcm") && part.inlineData.data) {
        this.onState("speaking");
        this.playPcm24kBase64(part.inlineData.data);
      }
    }

    if (sc.turnComplete) {
      this.onState("ready");
    }
  }
}
