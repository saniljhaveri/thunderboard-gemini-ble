/**
 * Direct browser/phone WebSocket client for the Gemini Multimodal Live API.
 * Streams 16 kHz PCM from the BRD4166A mic, plays 24 kHz PCM replies via Web Audio API,
 * and exposes Thunderboard hardware tools (RGB LEDs + IMU posture) directly to Gemini.
 */
export const DEFAULT_GEMINI_LIVE_MODEL = "gemini-live-1";

export class GeminiLiveClient {
  constructor({
    model = DEFAULT_GEMINI_LIVE_MODEL,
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
    this.currentState = "disconnected";
    this.audioCtx = null;
    this.nextPlayTime = 0;
    this.activeSources = new Set();
  }

  get isReady() {
    return this.ws && this.ws.readyState === WebSocket.OPEN && this.setupComplete;
  }

  _emitState(nextState) {
    if (this.currentState === nextState) return;
    this.currentState = nextState;
    this.onState(nextState);
  }

  /**
   * Connects to Gemini Live API using either:
   * - authMode === "api_key": BidiGenerateContent?key=<apiKey> (quick local prototyping)
   * - authMode === "ephemeral_token": BidiGenerateContentConstrained?access_token=<token>
   *   (recommended for browser clients; mint tokens server-side via /v1beta/auth_tokens)
   */
  connect(credential, { authMode = "api_key", model } = {}) {
    const trimmed = (credential || "").trim();
    if (!trimmed) {
      this.onError(
        authMode === "ephemeral_token"
          ? "Enter a Gemini ephemeral token first."
          : "Enter your Gemini API key first."
      );
      return;
    }
    if (model && model.trim()) {
      this.model = model.trim();
    }

    this.disconnect();
    this._emitState("connecting");
    this.ensureAudioContext();

    const base =
      "wss://generativelanguage.googleapis.com/ws/google.ai.generativelanguage.v1beta.GenerativeService";
    const url =
      authMode === "ephemeral_token"
        ? `${base}.BidiGenerateContentConstrained?access_token=${encodeURIComponent(trimmed)}`
        : `${base}.BidiGenerateContent?key=${encodeURIComponent(trimmed)}`;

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
      try {
        const raw = typeof event.data === "string" ? event.data : await event.data.text();
        await this.handleServerMessage(raw);
      } catch (err) {
        this.onError(`Message handling error: ${err.message}`);
      }
    };

    this.ws.onerror = () => {
      this.onError("Gemini Live WebSocket connection error.");
    };

    this.ws.onclose = (ev) => {
      this.setupComplete = false;
      if (ev.code !== 1000 && ev.reason) {
        this.onError(`Gemini Live closed (${ev.code}): ${ev.reason}`);
      }
      this._emitState("disconnected");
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
      this._emitState("ready");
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
    this._emitState("disconnected");
  }

  /**
   * Call synchronously inside a user-gesture handler (e.g. button click) before any `await`
   * so mobile Safari / Bluefy allows audio playback.
   */
  ensureAudioContext() {
    if (!this.audioCtx) {
      const AudioCtx = window.AudioContext || window.webkitAudioContext;
      this.audioCtx = new AudioCtx({ sampleRate: 24000 });
      this.nextPlayTime = this.audioCtx.currentTime;
    }
    if (this.audioCtx.state === "suspended") {
      this.audioCtx.resume().catch(() => {});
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
    if (sampleCount === 0) return;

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
      this._emitState("ready");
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
        this._emitState("speaking");
        this.playPcm24kBase64(part.inlineData.data);
      }
    }

    if (sc.turnComplete) {
      this._emitState("ready");
    }
  }
}
