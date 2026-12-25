// HTTP + MP3 → AudioEngine pipeline used by the native DLNA renderer.
//
// Usage (from the DLNA SOAP layer):
//
//   auto* s = geelen_idf::mp3::streamer();
//   s->setEngine(&g_engine);
//   s->play("http://10.0.0.5:8200/MediaItems/42.mp3");
//   ...
//   s->pause();   // halts HTTP reads + decode, keeps position cached
//   s->resume();  // re-opens the HTTP connection with a Range header
//   s->stop();    // closes connection and drops the URI
//
// The decoder uses `libhelix-mp3` (chmorgan/esp-libhelix-mp3). Helix
// decodes one MPEG frame per call, giving us predictable 50–70 ms worst
// case stack usage per invocation.
//
// Runtime task graph:
//
//   mp3_task (prio 5, core 1):
//     open TCP socket -> fetch bytes -> ring buffer -> MP3Decode loop
//       -> resample (if ≠ 44.1 kHz) -> AudioEngine::feedPCM -> repeat
//
// Resampling is a tiny fixed-ratio linear interpolator for 48 k and
// 32 k sources (the two common DLNA server outputs besides 44.1). For
// anything else we log a warning and play at 44.1 regardless (slight
// pitch shift but never silence).
//
// The streamer intentionally does not care about DLNA semantics: it
// only knows how to play/pause/stop a URI. DLNA-specific state (track
// metadata, seek timeline, UPnP event vars) lives in idf_dlna.

#pragma once

#include <cstdint>

namespace geelen { class AudioEngine; }

namespace geelen_idf {
namespace mp3 {

class Streamer {
 public:
  void setEngine(geelen::AudioEngine* engine);

  /** Spawn the fetch/decode task immediately. Otherwise the task is
   *  created lazily on the first `play()`/`playFile()`, which on Core 1
   *  has to share CPU with `audio_task` (prio 20) and means the decoder
   *  init + first SPIFFS read happen during 10 ms vTaskDelay yields.
   *  Calling this at boot — *before* `audio_task` is created — gets the
   *  decoder buffers and task primed during low-contention startup so the
   *  first voice prompt is actually audible. Idempotent. */
  void ensureTaskNow();

  // Kick off playback of `url`. Spawns the fetch/decode task on first
  // call; subsequent calls swap the URL atomically. `url` must be
  // `http://...` or an absolute VFS path (`/spiffs/...`).
  bool play(const char* url);

  /** SPIFFS / local file (path must start with `/`). */
  bool playFile(const char* path);

  // Pause/resume. Pause closes the socket but keeps `url_`, the byte
  // offset, and the playback position so resume can reopen at the
  // cached offset via a Range: header. Not all DLNA servers honour
  // Range, in which case resume discards `offset` bytes from a 200
  // response so playback still continues from the paused point.
  void pause();
  void resume();

  /** Seek to `ms` from the start of the current URI. Maps time to a
   *  byte offset using duration + Content-Length, then reopens with
   *  HTTP Range (or fseek for a local file). Returns false if nothing
   *  is loaded or duration/length are unknown. */
  bool seekMs(uint32_t ms);

  /** Drop any PCM already queued in the engine ring. Used by DLNA Play
   *  so a new URI does not start behind the previous track's tail. */
  void flushEngine();

  // Cancel current playback. Drops URL + closes socket + kills the
  // decoder state. The task stays alive, waiting for the next play().
  void stop();

  bool isPlaying() const;
  uint32_t positionMs() const;
  uint32_t durationMs() const;
  void setDurationMs(uint32_t ms);
  void setArbitratorHooks(bool (*can_feed_cb)(), void (*on_ended_cb)());
};

// Lazy-initialised process-wide singleton. Safe to call before WiFi.
Streamer* streamer();

}  // namespace mp3
}  // namespace geelen_idf
