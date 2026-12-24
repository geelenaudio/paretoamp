# Architecture

The firmware splits cleanly into two planes:

- the **audio path** — a tight producer → PSRAM ring → I2S loop pinned
  to Core 1, where every microsecond of jitter shows up as a glitch in
  the speaker, and
- the **control plane** — a dedicated `esp_event` bus (Core 1, prio 8),
  a supervisor task, the Mode Manager FSM, and the voice-prompt cache
  that decides *when* the audio path runs and *which* producer is
  authoritative.

This document covers the audio path. The control plane is its own
document — see [control_plane.md](control_plane.md) — because once you
understand the ring + I2S loop, every cross-cutting concern (Wi-Fi
reconnects, voice callouts, mode changes, push-based SPA state) lives
on the bus instead of being tangled into the producer code.

## Task graph

```mermaid
flowchart LR
  subgraph Core0["Core 0 (Wi-Fi / Networking / Protocol Stacks)"]
    WIFI["Wi-Fi driver"]
    TCPIP["tcpip_task (LwIP)"]
    DLNA_TX["dlna-ssdp (prio 5, 8 KiB)"]
    CSPOT["cspot player / mercury (Spotify Connect)"]
    USB_PHY["TinyUSB UAC2 Task (prio 19)<br/>(48 kHz 16-bit Adaptive UAC2)"]
    LED["led (prio 3)<br/>WS2812 animator, PSRAM stack"]
  end

  subgraph Core1["Core 1 (Audio Path + Control Plane)"]
    AUDIO["audio_task (prio 20)<br/>SPSC ring -> 10-band O2 PEQ -> I2S"]
    PUMP["usb_pump (prio 16)<br/>48->44.1 kHz Q16.16 + PI drift"]
    HTTP["esp_http_server (httpd, prio 10)<br/>SPA + REST + /spotify_info + DLNA SOAP"]
    ARB["AudioArbitrator<br/>(Usb / Snapclient / AirPlay2 / Spotify / DLNA / MuteWait)"]
    SUP["supervisor (prio 8)<br/>geelen_event loop + O(1) cpu-sampler"]
    STATE["state-bc (prio 6)<br/>SSE /api/state/stream"]
    SNAP["snap (prio 5)<br/>Snapcast TCP (:1704 + 10s kTime) -> feedPCM"]
    AP1["airplay (S3 prio 9 / WROVER prio 5)<br/>AirPlay 2 :7000 or RAOP :5000 -> feedPCM"]
    MP3["dlna-mp3 (prio 5)<br/>Helix MP3 -> feedPCM"]
    VOICE["voice (prio 11)<br/>4096-frame prime -> feedPCM"]
    TT["test-tone (prio 4)"]
  end

  RING[(PSRAM SPSC ring<br/>88,200 frames, ~2 s)]

  USB_PHY -->|"24 KiB StreamBuffer"| PUMP
  PUMP --> ARB
  SNAP --> ARB
  AP1 --> ARB
  CSPOT --> ARB
  MP3 --> ARB
  ARB -- feedPCM --> RING
  VOICE -- feedPCM --> RING
  TT -- feedPCM --> RING
  RING --> AUDIO
  AUDIO --> I2S[(I2S0 -> DAC / TAS)]
```

Source-of-truth references:

```51:59:pareto-amp/src/idf_main.cpp
static geelen::AudioEngine g_engine;
static i2s_chan_handle_t g_i2s_tx = nullptr;
static geelen_idf::ConfigManager g_cfg;
static geelen_idf::WifiManager g_wifi;
static geelen_idf::HttpServer g_http;
static geelen_idf::Snapclient g_snap;
#if CONFIG_BT_ENABLED
static geelen_idf::A2dpSink g_a2dp;
#endif
```

The audio task is pinned to Core 1 at priority 20 to outrank everything that
might preempt it. `usb_pump` sits at prio 16 — well above httpd at 10 — so SPA
SSE accept/prune/JSON cannot stall PCM drainage; `TinyUSB` sits at prio 19 on Core 0
(above `tiT` LwIP at 18 and `cspot`), keeping USB ISO RX uncontended even under Wi-Fi load.
Other producers (Snapcast, WROVER AirPlay 1, MP3 streamer, voice) sit at
prio 3–5 on Core 1 so they can never starve I2S. S3 AirPlay 2 runs at
prio 9. Wi-Fi / TinyUSB / LwIP / Spotify run on Core 0. Note that periodic CPU sampling (`idf_cpu_sampler.cpp`) uses O(1)
`ulTaskGetIdleRunTimeCounterForCore()` + `portGET_RUN_TIME_COUNTER_VALUE()`
instead of `uxTaskGetSystemState()` so scheduler stalls never drop USB ISO packets.

```265:278:pareto-amp/src/idf_main.cpp
static void audio_task(void*) {
  // … yield one tick only on prefill / rebuffer / empty-ring …
  for (;;) {
    if (!g_engine.process()) {
      vTaskDelay(1);
    }
  }
}
```

## Ring buffer, I2S DMA & prefill / low-water

`AudioEngine` owns a PSRAM ring sized for ~2 s of stereo s16 at 44.1 kHz (`88,200` frames):

- **Snapclient / default (`AUDIO_PREFILL_MS = 750`, `AUDIO_LOW_WATER_MS = 150`):** `16 × 512` frame I2S DMA (`~185.8 ms`) absorbs network jitter cleanly.
- **USB mode (`AudioSource::Usb`, `~34.4 ms` total latency):** `init_i2s()` selects `6 × 128 = 768` frames (`~17.4 ms` DMA queue), and `AudioEngine` uses `kUsbPrefillMs = 35`, `kUsbLowWaterMs = 5`, steady-state `kUsbTargetFrames = 750` (`~17.0 ms` ring with software PI clock-drift compensation inside `±250` frames, `192 B` `StreamBuffer` trigger, `16`-packet TinyUSB OUT FIFO, `CONFIG_UAC_SPK_INTERVAL_MS=6`), and `AudioEngine::setDmaLatencyMs()` so AirPlay playtime sync remains accurate under USB + Auto-Switch preemption.
- **AirPlay 2/1 & Spotify (`AudioArbitrator` live tuning):** `kAirplayPrefillMs = 240` / `kAirplayLowWaterMs = 40` and `kSpotifyPrefillMs = 300` / `kSpotifyLowWaterMs = 60`, with `AudioArbitrator` managing epoch-guarded `flush()` handoffs (`MuteWait` `1 s – 20 m` default `4 s`, plus per-protocol `Stop track to disconnect` timers). See [encoder_steering.md](encoder_steering.md) for volume/knob steering.

`feedPCM` serializes multiple producers (`usb_pump`, `Snapclient`, `airplay`, `cspot`, `dlna-mp3`, `voice`) against each other with `producer_mutex_`, while `audio_task` reads atomics `ring_head_` / `ring_tail_` lock-free (SPSC). EQ + limiter + volume run inside `process()` on the consumer side.

## MP3 streamer command queue

There is exactly one `geelen_idf::mp3::Streamer` in the process. It runs a
single decode task (`dlna-mp3`) on Core 1 and accepts commands via a
mutex-guarded single-slot mailbox:

```52:56:pareto-amp/src/idf_mp3_streamer.cpp
struct Command {
  enum class Kind { None, Play, Pause, Resume, Stop };
  Kind kind{Kind::None};
  char url[256]{};
};
```

Both DLNA SOAP `Play` and the voice serializer go through `playFile(...)` /
`play(http://…)`. Per-clip back-pressure inside `pumpOnce()` keeps the
decoder roughly real-time so it doesn't race ahead and overflow the engine
ring (which would silently drop the tail of every short SPIFFS clip):

```264:284:pareto-amp/src/idf_mp3_streamer.cpp
  bool pumpOnce() {
    // Back-pressure: Helix decode runs several × realtime, so for short SPIFFS
    // clips the producer would race ahead and `feedPCM` would silently drop
    // samples once the engine ring fills (audible as the tail of a clip
    // being cut off — e.g. "Bluetooth" without "mode"). Pace the decoder
    // to roughly realtime by waiting whenever the engine has a healthy
    // buffer ahead.
```

## Voice prompts (cached PCM)

Voice prompts used to live as MP3 files decoded on demand through the
shared MP3 streamer; that coupled the boot sequence to Helix init,
streamer command-mailbox availability, and a 3.5 s "boot settle"
ladder. Phase 2 replaced that with `idf_voice_cache.{h,cpp}`, which
decodes every prompt into raw PCM in PSRAM at boot and turns the voice
serializer into a tiny memcpy-paced feeder.

```mermaid
stateDiagram-v2
  [*] --> Idle
  Idle --> Boot: voiceFeedbackScheduleBoot<br/>owners += N (synchronous)
  Idle --> Runtime: voiceFeedbackEnqueueClip<br/>owners += 1 (synchronous)
  Boot --> Boot: next boot clip (FIFO)
  Boot --> Runtime: queue drains in order
  Boot --> Idle: last clip + 400 ms silence<br/>+ ring < 340 ms<br/>posts EV_VOICE_BOOT_DONE
  Runtime --> Idle: last clip + 400 ms silence<br/>+ ring < 340 ms<br/>posts EV_VOICE_PROMPT_FINISHED
  Runtime --> Runtime: more prompts queued
```

The producer-side gate (`voiceFeedbackActive()`) is a refcount bumped
SYNCHRONOUSLY on enqueue and dropped only AFTER the clip's PCM has been
fed AND the engine ring has drained back below the rebuffer threshold.
The last clip in the queue also feeds ~400 ms of silence before that
drain, so the engine's low-water rebuffer (which abandons the remaining
~300 ms) drops zeros rather than speech. Mid-sequence clips skip the
pad — the next clip tops the ring up and their tails play in full.
As long as the count is > 0, A2DP / Snapcast / DLNA producers refuse to
feed the ring.

The two prompt-finished events (`EV_VOICE_PROMPT_FINISHED`,
`EV_VOICE_BOOT_DONE`) are how DLNA's SOAP `Play` handler waits for the
boot pair to drain instead of polling a semaphore — see
[control_plane.md](control_plane.md).

Three properties this design gives us for free:

1. **No boot pre-roll gap.** `voiceFeedbackScheduleBoot` bumps owners
   BEFORE returning, so by the time `g_a2dp.begin()` / the snap task is
   created, A2DP/Snap PCM is already gated. The clip cache is already
   resident in PSRAM, so the first prompt plays immediately — no
   "settle" ladder.
2. **No stop/play race on `BluetoothConnected`.** The A2DP CONNECTED
   callback posts `EV_A2DP_CONNECTED`; the supervisor enqueues the
   clip. Because the queue is FIFO, the connected clip plays AFTER any
   in-flight boot mode clip — no abort, no command-mailbox stomp.
3. **Single source of truth.** Producers all gate on
   `voiceFeedbackActive()`, so adding a new producer (or a new prompt)
   does not require touching the gate-check pattern in three places.

## Producer gates

```127:135:pareto-amp/src/idf_a2dp_sink.cpp
void A2dpSink::a2dpDataCb_(const uint8_t* data, uint32_t len) {
  if (!engine_ || !data || len == 0) return;
  // Voice prompts share the engine ring via `feedPCM`. While any prompt is in
  // flight (including its tail-drain margin) the voice owner refcount is up;
  // SBC PCM mixed in here would splice over the clip and we'd lose tails like
  // "… Mode" or skip "Bluetooth connected" entirely. Single source of truth.
  if (geelen_idf::voiceFeedbackActive()) {
    return;
  }
```

```269:274:pareto-amp/src/idf_snapclient.cpp
    // Single source of truth for "voice prompt owns the ring": gate on it so
    // WireChunks don't splice into the middle of "Snapcast mode" / mode-clip.
    if (!geelen_idf::voiceFeedbackActive()) {
      engine_->feedPCM(buf_ + off, (size_t)n - off);
    }
```

DLNA's SOAP `Play` handler additionally waits for the boot pair to drain
before it hands the URI to the streamer — see [audio_modes.md](audio_modes.md).

## Where to go next

- [control_plane.md](control_plane.md) — event bus, supervisor + watchdog,
  Mode Manager FSM, voice cache lifecycle, Wi-Fi reconnect ladder, and
  the SSE state stream that replaces SPA polling.
- [audio_modes.md](audio_modes.md) — what each `AudioSource` does,
  why mode changes still reboot today (and which ones are about to
  hot-swap).
- [voice_prompts.md](voice_prompts.md) — every clip in the cache, when
  each fires, FIFO ordering guarantees.
- [eq.md](eq.md) — single-layer PEQ, software vs TAS5825M hardware backends.
- [board_variants.md](board_variants.md) — six PlatformIO envs and HAL pins.
- [wifi_onboarding.md](wifi_onboarding.md) — validate-then-commit, AP
  fallback, reconnect ladder, captive HTML, `/wifi` SPA page.
