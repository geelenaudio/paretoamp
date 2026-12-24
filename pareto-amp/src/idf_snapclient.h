// ESP-IDF Snapcast client (TCP) feeding PCM into AudioEngine.

#pragma once

#include <atomic>
#include <cstdint>
#include <cstddef>

namespace geelen {
class AudioEngine;
}

namespace geelen_idf {

class ConfigManager;

class Snapclient {
 public:
  Snapclient() = default;
  void setEngine(geelen::AudioEngine* eng);
  void setConfig(ConfigManager* cfg);
  void setSilenceArbitration(bool on) { silence_arb_ = on; }

  // Open a TCP connection to the snapserver STREAM port (default 1704) and
  // send a Hello frame. Without the Hello, the server never sends
  // ServerSettings / CodecHeader / WireChunks and the stream stays silent.
  bool connect(const char* host, uint16_t port);
  void disconnect();
  void requestDisconnect();
  void tick();
  bool isConnected() const { return connected_.load(std::memory_order_acquire); }

 private:
  // Send a Snapcast Hello (message_type::kHello = 5). Called once per
  // successful connect() so the server registers us as a client.
  bool sendHello();
  bool sendTimeHeartbeat();

  // Apply a ServerSettings (message_type::kServerSettings = 3) JSON payload.
  // Extracts `volume` (0..100) and `muted` (bool) and pushes them into the
  // AudioEngine so snapweb's per-client volume slider actually does something.
  // Silently ignores malformed JSON / unknown fields.
  void applyServerSettings(const char* json, size_t len);

  std::atomic<bool> connected_{false};
  std::atomic<int> sock_{-1};
  geelen::AudioEngine* engine_{nullptr};
  ConfigManager* cfg_{nullptr};

  // Cached volume so muted->unmuted restores the slider value without needing
  // another ServerSettings message.
  uint8_t last_volume_{100};
  bool last_muted_{false};
  bool have_server_volume_{false};

  // Silence/activity arbitration used when USB Soundcard is the default owner
  // and Snapclient stays connected continuously in the background.
  void checkSilenceRelease(int64_t now_ms);
  void applyCachedVolume();
  void feedStereoAligned(const uint8_t* data, size_t len);
  void resampleAndFeed(const uint8_t* data, size_t aligned_bytes);
  void resetResampler();
  bool silence_arb_{false};
  bool was_arb_feeding_{false};
  bool resamp_active_{false};
  bool resamp_have_carry_{false};
  uint32_t resamp_pos_q16_{0};
  int16_t resamp_carry_[2]{0, 0};
  uint32_t resamp_step_q16_{65536u};
  uint8_t active_chunk_streak_{0};
  int64_t last_nonzero_ms_{0};
  uint16_t time_seq_{0};
  int64_t last_time_tx_us_{0};
  uint8_t pcm_carry_[4]{};
  size_t pcm_carry_len_{0};

  static constexpr size_t READ_BUF_SIZE = 2048;
  uint8_t buf_[READ_BUF_SIZE]{};
};

bool snapclientIsConnected();
void snapclientSetRemoteVolumePct(uint8_t pct, bool muted);
void snapclientRequestPresencePost(bool verify_connected);
void snapclientRequestPresenceVerify();

}  // namespace geelen_idf

