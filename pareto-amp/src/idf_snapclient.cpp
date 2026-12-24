// ESP-IDF Snapcast client implementation.
//
// Protocol handshake: after the TCP connect we immediately send a Hello
// (message_type::kHello = 5). The server replies with ServerSettings,
// StreamTags, CodecHeader and then starts pushing WireChunks every ~20 ms.
// Without the Hello, the server logs only "New connection from …" and the
// stream stays silent.

#include "idf_snapclient.h"

#include "snapcast_protocol.h"
#include "audio_engine.h"
#include "idf_audio_arbitrator.h"
#include "idf_voice_feedback.h"
#include "idf_identity.h"
#include "idf_config_manager.h"
#include "idf_logs.h"
#include "idf_volume.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"

#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "lwip/tcp.h"

#include "cJSON.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace geelen_idf {

static const char* TAG = "Snap";

extern "C" void on_snapcast_config_changed() __attribute__((weak));

namespace {

Snapclient* s_snap_inst = nullptr;
ConfigManager* s_snap_cfg = nullptr;

portMUX_TYPE s_vol_mux = portMUX_INITIALIZER_UNLOCKED;
uint8_t s_push_pct = 100;
bool s_push_muted = false;
uint32_t s_push_seq = 0;
int64_t s_push_due_us = 0;
int64_t s_push_guard_until_us = 0;
// 0 = idle
// 1 = silent verify connected via Client.GetStatus (reconnect if server reports absent)
// 2 = post presence after connect
// 3 = verify connected via Client.GetStatus then post/reconnect
std::atomic<uint8_t> s_presence_mode{0};

enum class ClientPresence {
  Connected,
  Absent,
  RpcUnavailable,
};
TaskHandle_t s_vol_task = nullptr;

void readStaMacStr(char out[18]) {
  uint8_t mac[6] = {0};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(out, 18, "%02x:%02x:%02x:%02x:%02x:%02x",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

bool resolveHostIPv4(const char* host, uint16_t port, sockaddr_in* out) {
  if (!host || !host[0] || !out) return false;
  memset(out, 0, sizeof(*out));
  out->sin_family = AF_INET;
  out->sin_port = htons(port);
  in_addr_t ip = inet_addr(host);
  if (ip != INADDR_NONE) {
    out->sin_addr.s_addr = ip;
    return true;
  }
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* res = nullptr;
  char port_str[8];
  snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);
  if (getaddrinfo(host, port_str, &hints, &res) == 0 && res) {
    *out = *reinterpret_cast<sockaddr_in*>(res->ai_addr);
    freeaddrinfo(res);
    return true;
  }
  if (res) freeaddrinfo(res);
  return false;
}

bool sendTcpRequest(const char* host, uint16_t port, const char* data, size_t len,
                    char* rx_buf, size_t rx_cap, size_t* out_rx_len) {
  if (out_rx_len) *out_rx_len = 0;
  sockaddr_in addr{};
  if (!resolveHostIPv4(host, port, &addr)) return false;

  const int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return false;

  timeval tv{};
  tv.tv_sec = 1;
  tv.tv_usec = 500000;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

  bool ok = false;
  if (::connect(fd, (sockaddr*)&addr, sizeof(addr)) == 0) {
    size_t sent_total = 0;
    while (sent_total < len) {
      int n = ::send(fd, data + sent_total, len - sent_total, 0);
      if (n <= 0) break;
      sent_total += (size_t)n;
    }
    if (sent_total == len) {
      if (rx_buf && rx_cap > 1) {
        size_t got = 0;
        while (got + 1 < rx_cap) {
          int n = ::recv(fd, rx_buf + got, rx_cap - 1 - got, 0);
          if (n <= 0) break;
          got += (size_t)n;
        }
        rx_buf[got] = '\0';
        if (out_rx_len) *out_rx_len = got;
        ok = (got > 0);
      } else {
        char rx[64];
        (void)::recv(fd, rx, sizeof(rx), 0);
        ok = true;
      }
    }
  }
  shutdown(fd, SHUT_RDWR);
  close(fd);
  return ok;
}

bool sendHttpJsonRpcPost(const char* host, const char* json, size_t jlen,
                         char* rx_buf, size_t rx_cap) {
  char http_req[384];
  const int hlen = snprintf(
      http_req, sizeof(http_req),
      "POST /jsonrpc HTTP/1.1\r\n"
      "Host: %s:1780\r\n"
      "Content-Type: application/json\r\n"
      "Content-Length: %u\r\n"
      "Connection: close\r\n\r\n%s",
      host, (unsigned)jlen, json);
  if (hlen <= 0 || (size_t)hlen >= sizeof(http_req)) return false;
  return sendTcpRequest(host, 1780, http_req, (size_t)hlen, rx_buf, rx_cap, nullptr);
}

ClientPresence checkClientPresenceOnServer(const char* host) {
  char mac_str[18];
  readStaMacStr(mac_str);

  char json[160];
  const int jlen = snprintf(
      json, sizeof(json),
      "{\"id\":1,\"jsonrpc\":\"2.0\",\"method\":\"Client.GetStatus\","
      "\"params\":{\"id\":\"%s\"}}",
      mac_str);
  if (jlen <= 0 || (size_t)jlen >= sizeof(json)) return ClientPresence::RpcUnavailable;

  constexpr size_t kRxCap = 1024;
  char* rx = static_cast<char*>(heap_caps_malloc(kRxCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!rx) rx = static_cast<char*>(malloc(kRxCap));
  if (!rx) return ClientPresence::RpcUnavailable;

  if (!sendHttpJsonRpcPost(host, json, (size_t)jlen, rx, kRxCap)) {
    free(rx);
    return ClientPresence::RpcUnavailable;
  }
  const char* body = strstr(rx, "\r\n\r\n");
  body = body ? (body + 4) : rx;
  cJSON* root = cJSON_Parse(body);
  free(rx);
  if (!root) return ClientPresence::RpcUnavailable;

  ClientPresence presence = ClientPresence::Absent;
  const cJSON* err = cJSON_GetObjectItemCaseSensitive(root, "error");
  if (!err) {
    const cJSON* res = cJSON_GetObjectItemCaseSensitive(root, "result");
    const cJSON* client = res ? cJSON_GetObjectItemCaseSensitive(res, "client") : nullptr;
    const cJSON* conn = client ? cJSON_GetObjectItemCaseSensitive(client, "connected") : nullptr;
    if (cJSON_IsBool(conn) && cJSON_IsTrue(conn)) {
      presence = ClientPresence::Connected;
    }
  }
  cJSON_Delete(root);
  return presence;
}

bool pushClientVolumeRpc(const char* host, uint16_t stream_port, uint8_t pct, bool muted,
                         bool prefer_http, const char* log_prefix) {
  char mac_str[18];
  readStaMacStr(mac_str);

  char json[232];
  const int jlen = snprintf(
      json, sizeof(json),
      "{\"id\":1,\"jsonrpc\":\"2.0\",\"method\":\"Client.SetVolume\","
      "\"params\":{\"id\":\"%s\",\"volume\":{\"muted\":%s,\"percent\":%u}}}",
      mac_str, muted ? "true" : "false", (unsigned)pct);
  if (jlen <= 0 || (size_t)jlen + 2 >= sizeof(json)) return false;

  const uint16_t ctrl_port = (stream_port < 65535) ? (uint16_t)(stream_port + 1) : 1705;

  auto try_tcp = [&]() -> bool {
    json[jlen] = '\r';
    json[jlen + 1] = '\n';
    const bool sent = sendTcpRequest(host, ctrl_port, json, (size_t)jlen + 2, nullptr, 0, nullptr);
    json[jlen] = '\0';
    return sent;
  };

  if (prefer_http) {
    if (sendHttpJsonRpcPost(host, json, (size_t)jlen, nullptr, 0)) {
      ESP_LOGI(TAG, "%s HTTP -> %s:1780 pct=%u muted=%d",
               log_prefix, host, (unsigned)pct, (int)muted);
      return true;
    }
    if (try_tcp()) {
      ESP_LOGI(TAG, "%s TCP -> %s:%u pct=%u muted=%d",
               log_prefix, host, (unsigned)ctrl_port, (unsigned)pct, (int)muted);
      return true;
    }
  } else {
    // 1) Try Snapserver raw TCP JSON-RPC port (stream_port + 1, default 1705).
    if (try_tcp()) {
      ESP_LOGI(TAG, "%s -> %s:%u pct=%u muted=%d",
               log_prefix, host, (unsigned)ctrl_port, (unsigned)pct, (int)muted);
      return true;
    }
    // 2) Fallback: Snapserver HTTP JSON-RPC endpoint POST :1780/jsonrpc.
    if (sendHttpJsonRpcPost(host, json, (size_t)jlen, nullptr, 0)) {
      ESP_LOGI(TAG, "%s HTTP -> %s:1780 pct=%u muted=%d",
               log_prefix, host, (unsigned)pct, (int)muted);
      return true;
    }
  }

  ESP_LOGW(TAG, "%s failed (%s:%u / :1780)", log_prefix, host, (unsigned)ctrl_port);
  return false;
}

void snapVolTask(void*) {
  uint32_t last_handled_seq = 0;
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    for (;;) {
      const uint8_t pres = s_presence_mode.exchange(0, std::memory_order_acq_rel);
      if (pres != 0 && s_snap_cfg) {
        char host[SNAPCAST_HOST_MAX] = {0};
        s_snap_cfg->getSnapcastHost(host, sizeof(host));
        const uint16_t port = s_snap_cfg->getSnapcastPort();
        if (host[0] != '\0') {
          const bool need_verify = (pres == 1 || pres == 3);
          const ClientPresence cp =
              (need_verify && s_snap_inst && s_snap_inst->isConnected())
                  ? checkClientPresenceOnServer(host)
                  : ClientPresence::Connected;
          if (need_verify && cp == ClientPresence::Absent) {
            ESP_LOGW(TAG, "Presence check: server %s reports client absent/offline; reconnecting", host);
            if (&on_snapcast_config_changed) on_snapcast_config_changed();
          } else if (pres >= 2) {
            if (pres == 2) {
              // Wait briefly after TCP Hello so initial ServerSettings settles first.
              vTaskDelay(pdMS_TO_TICKS(150));
            }
            const uint8_t cur_pct = volumeGetProtoPct(VolProto::Snapclient);
            const bool cur_muted = volumeGetProtoMuted(VolProto::Snapclient);
            (void)pushClientVolumeRpc(host, port, cur_pct, cur_muted, true, "Presence POST");
          }
        }
      }

      int64_t due = 0;
      uint8_t pct = 100;
      bool muted = false;
      uint32_t seq = 0;
      taskENTER_CRITICAL(&s_vol_mux);
      due = s_push_due_us;
      pct = s_push_pct;
      muted = s_push_muted;
      seq = s_push_seq;
      taskEXIT_CRITICAL(&s_vol_mux);

      if (seq != last_handled_seq) {
        const int64_t now = esp_timer_get_time();
        if (now < due) {
          int64_t rem_ms = (due - now + 999) / 1000;
          if (rem_ms > 90) rem_ms = 90;
          if (rem_ms < 10) rem_ms = 10;
          vTaskDelay(pdMS_TO_TICKS((uint32_t)rem_ms));
          continue;
        }
        last_handled_seq = seq;

        if (s_snap_cfg && s_snap_inst && s_snap_inst->isConnected()) {
          char host[SNAPCAST_HOST_MAX] = {0};
          s_snap_cfg->getSnapcastHost(host, sizeof(host));
          const uint16_t port = s_snap_cfg->getSnapcastPort();
          if (host[0] != '\0') {
            (void)pushClientVolumeRpc(host, port, pct, muted, false, "Client.SetVolume");
          }
        }
      }

      uint32_t cur_seq = 0;
      taskENTER_CRITICAL(&s_vol_mux);
      cur_seq = s_push_seq;
      taskEXIT_CRITICAL(&s_vol_mux);
      if (s_presence_mode.load(std::memory_order_acquire) == 0 && cur_seq == last_handled_seq) {
        break;
      }
    }
  }
}

std::atomic<bool> s_vol_creating{false};

void ensureVolTask() {
  if (!s_vol_task && !s_vol_creating.exchange(true, std::memory_order_acq_rel)) {
    // Keep stack in internal DRAM on S3 per FreeRTOS stack rule; 6144 B
    // accommodates lwIP TCP/HTTP RPC + ESP_LOG/SSE hook formatting with margin.
    const BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
        snapVolTask, "snap-vol", 6144, nullptr, 4, &s_vol_task, 0,
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
      s_vol_task = nullptr;
      s_vol_creating.store(false, std::memory_order_release);
      ESP_LOGE(TAG, "snap-vol task create failed");
      return;
    }
  }
  if (s_vol_task) xTaskNotifyGive(s_vol_task);
}

}  // namespace

void Snapclient::setEngine(geelen::AudioEngine* eng) {
  engine_ = eng;
  s_snap_inst = this;
}

void Snapclient::setConfig(ConfigManager* cfg) {
  cfg_ = cfg;
  s_snap_cfg = cfg;
}

bool snapclientIsConnected() {
  return s_snap_inst && s_snap_inst->isConnected();
}

void snapclientSetRemoteVolumePct(uint8_t pct, bool muted) {
  if (!s_snap_cfg || !s_snap_inst || !s_snap_inst->isConnected()) return;
  if (pct > 100) pct = 100;
  const int64_t now = esp_timer_get_time();
  taskENTER_CRITICAL(&s_vol_mux);
  s_push_pct = pct;
  s_push_muted = muted;
  s_push_seq++;
  s_push_due_us = now + 90000;
  s_push_guard_until_us = now + 500000;
  taskEXIT_CRITICAL(&s_vol_mux);

  ensureVolTask();
}

void snapclientRequestPresencePost(bool verify_connected) {
  if (!s_snap_cfg) return;
  const uint8_t want = verify_connected ? 3 : 2;
  uint8_t cur = s_presence_mode.load(std::memory_order_acquire);
  while (cur < want && !s_presence_mode.compare_exchange_weak(cur, want, std::memory_order_acq_rel)) {
  }
  ensureVolTask();
}

void snapclientRequestPresenceVerify() {
  if (!s_snap_cfg || !s_snap_inst || !s_snap_inst->isConnected()) return;
  uint8_t cur = s_presence_mode.load(std::memory_order_acquire);
  while (cur < 1 && !s_presence_mode.compare_exchange_weak(cur, 1, std::memory_order_acq_rel)) {
  }
  ensureVolTask();
}

bool Snapclient::connect(const char* host, uint16_t port) {
  disconnect();
  if (!host || host[0] == '\0') return false;

  sockaddr_in addr{};
  if (!resolveHostIPv4(host, port, &addr)) {
    ESP_LOGE(TAG, "Bad/unresolvable host: %s", host);
    return false;
  }

  const int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return false;
  sock_.store(fd, std::memory_order_release);

  // Larger receive buffer = can absorb a WiFi retransmit burst (~100 ms) without
  // the TCP window closing. LwIP's compile-time default `tcp rx win: 5760` is
  // only ~33 ms of 44.1 kHz stereo S16 audio; 32 KiB gives us ~186 ms of
  // slack, which matches the I2S DMA queue (16 × 512 frames = 185 ms).
  int rcvbuf = 32 * 1024;
  setsockopt(sock_, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
  // Nagle off: snapserver pushes 20 ms WireChunks at wall-clock cadence;
  // batching them delays each chunk by up to 200 ms which shows up as ring
  // buffer undershoot on the ESP32 side.
  int one = 1;
  setsockopt(sock_, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  setsockopt(sock_, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
#ifdef TCP_KEEPIDLE
  int keepidle = 10;
  int keepintvl = 5;
  int keepcnt = 3;
  setsockopt(sock_, IPPROTO_TCP, TCP_KEEPIDLE, &keepidle, sizeof(keepidle));
  setsockopt(sock_, IPPROTO_TCP, TCP_KEEPINTVL, &keepintvl, sizeof(keepintvl));
  setsockopt(sock_, IPPROTO_TCP, TCP_KEEPCNT, &keepcnt, sizeof(keepcnt));
#endif

  // tick() uses BLOCKING recv() so the task sleeps between frames and LwIP
  // wakes it the instant bytes arrive (no 10 ms polling latency). The timeout
  // is just a safety net so the outer loop can notice an external
  // g_snap.disconnect() within ~1 s even if the server went radio-silent.
  timeval tv{};
  tv.tv_sec = 1;
  tv.tv_usec = 0;
  setsockopt(sock_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  tv.tv_sec = 5;
  setsockopt(sock_, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

  if (::connect(sock_, (sockaddr*)&addr, sizeof(addr)) != 0) {
    ESP_LOGW(TAG, "Connect failed");
    disconnect();
    return false;
  }

  if (!sendHello()) {
    ESP_LOGW(TAG, "Hello send failed; dropping connection");
    disconnect();
    return false;
  }

  connected_ = true;
  last_time_tx_us_ = esp_timer_get_time();
  ESP_LOGI(TAG, "Connected to snapserver %s:%u (Hello sent)", host,
           (unsigned)port);
  return true;
}

bool Snapclient::sendTimeHeartbeat() {
  const int fd = sock_.load(std::memory_order_acquire);
  if (fd < 0) return false;
  const int64_t now_us = esp_timer_get_time();
  const int32_t sec = static_cast<int32_t>(now_us / 1000000LL);
  const int32_t usec = static_cast<int32_t>(now_us % 1000000LL);
  uint8_t frame[geelen::SNAPCAST_TIME_FRAME_SIZE];
  const size_t n = geelen::buildSnapcastTimeFrame(frame, sizeof(frame), ++time_seq_, sec, usec);
  if (n == 0) return false;

  size_t sent_total = 0;
  int eagain_retries = 0;
  while (sent_total < n) {
    const int sent = ::send(fd, frame + sent_total, n - sent_total, 0);
    if (sent == 0) return false;
    if (sent < 0) {
      if ((errno == EAGAIN || errno == EWOULDBLOCK) && ++eagain_retries <= 3) continue;
      ESP_LOGW(TAG, "Time heartbeat send errno=%d", errno);
      return false;
    }
    eagain_retries = 0;
    sent_total += (size_t)sent;
  }
  last_time_tx_us_ = now_us;
  return true;
}

bool Snapclient::sendHello() {
  uint8_t mac[6] = {0};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  char mac_str[18];
  std::snprintf(mac_str, sizeof(mac_str),
                "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2],
                mac[3], mac[4], mac[5]);

  char hostname[geelen_idf::HOSTNAME_MAX];
  if (!geelen_idf::identityCopyHostname(hostname, sizeof(hostname)) || !hostname[0]) {
    std::snprintf(hostname, sizeof(hostname), "geelen-audio");
  }

  uint8_t frame[384];
  const size_t n = geelen::buildSnapcastHelloFrame(
      frame, sizeof(frame),
      mac_str,
      hostname,      // HostName (snapweb display + identity)
      "Snapclient",  // ClientName (snapweb filters controls per client name)
      "0.1.0",       // Version
      "ESP-IDF",     // OS
      "xtensa",      // Arch
      1u);           // Instance
  if (n == 0) {
    ESP_LOGE(TAG, "buildSnapcastHelloFrame: scratch buffer too small");
    return false;
  }

  size_t sent_total = 0;
  while (sent_total < n) {
    const int sent = ::send(sock_, frame + sent_total, n - sent_total, 0);
    if (sent <= 0) {
      ESP_LOGW(TAG, "Hello send: errno=%d after %u/%u bytes", errno,
               (unsigned)sent_total, (unsigned)n);
      return false;
    }
    sent_total += (size_t)sent;
  }
  return true;
}

void Snapclient::disconnect() {
  const int fd = sock_.exchange(-1, std::memory_order_acq_rel);
  if (fd >= 0) {
    shutdown(fd, SHUT_RDWR);
    close(fd);
  }
  connected_.store(false, std::memory_order_release);
  was_arb_feeding_ = false;
  active_chunk_streak_ = 0;
  last_nonzero_ms_ = 0;
  pcm_carry_len_ = 0;
  resetResampler();
  if (silence_arb_ && arbitrator().isActive() && arbitrator().canFeed(ArbOwner::Snapclient)) {
    arbitrator().releaseOwnership(ArbOwner::Snapclient);
  }
}

void Snapclient::requestDisconnect() {
  connected_.store(false, std::memory_order_release);
  const int fd = sock_.load(std::memory_order_acquire);
  if (fd >= 0) {
    shutdown(fd, SHUT_RDWR);
  }
}

void Snapclient::applyCachedVolume() {
  if (!engine_) return;
  if (have_server_volume_) {
    volumeOnProtocolRemote(VolProto::Snapclient, last_volume_, last_muted_, true);
  } else {
    volumeOnProtocolSessionStart(VolProto::Snapclient, true);
  }
}

void Snapclient::checkSilenceRelease(int64_t now_ms) {
  if (!silence_arb_ || !arbitrator().isActive()) return;
  if (!arbitrator().canFeed(ArbOwner::Snapclient)) return;
  const uint16_t idle_s = cfg_ ? cfg_->getSnapIdleSec() : 1;
  if (idle_s == 0) return;
  const int64_t idle_ms = (int64_t)idle_s * 1000LL;
  if (last_nonzero_ms_ > 0 && (now_ms - last_nonzero_ms_) >= idle_ms) {
    active_chunk_streak_ = 0;
    arbitrator().releaseOwnership(ArbOwner::Snapclient);
  }
}

// Parse a ServerSettings JSON payload and push volume/mute into the engine.
// Payload shape (from badaix/snapcast common/message/server_settings.hpp):
//   {"bufferMs":<int>,"latency":<int>,"muted":<bool>,"volume":<0..100>}
// `latency` and `bufferMs` are for the server's own lip-sync / drift-
// correction code path — we don't have a TimeProvider so we ignore them.
void Snapclient::applyServerSettings(const char* json, size_t len) {
  if (!engine_ || !json || len == 0) return;

  cJSON* root = cJSON_ParseWithLength(json, len);
  if (!root) {
    ESP_LOGW(TAG, "ServerSettings: JSON parse failed (len=%u)", (unsigned)len);
    return;
  }

  const cJSON* vol = cJSON_GetObjectItemCaseSensitive(root, "volume");
  const cJSON* mut = cJSON_GetObjectItemCaseSensitive(root, "muted");

  if (cJSON_IsNumber(vol)) {
    int v = vol->valueint;
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    last_volume_ = (uint8_t)v;
  }
  const bool prev_muted = last_muted_;
  if (cJSON_IsBool(mut)) {
    last_muted_ = cJSON_IsTrue(mut);
  }
  have_server_volume_ = true;

  const int64_t now = esp_timer_get_time();
  bool echo_suppressed = false;
  taskENTER_CRITICAL(&s_vol_mux);
  if (now < s_push_guard_until_us && (last_volume_ != s_push_pct || last_muted_ != s_push_muted)) {
    echo_suppressed = true;
  }
  taskEXIT_CRITICAL(&s_vol_mux);
  if (echo_suppressed) {
    cJSON_Delete(root);
    return;
  }

  if (prev_muted && !last_muted_) {
    // Reset silence deadline on unmute so stale pre-mute timestamps do not
    // immediately trigger stop-track release before fresh audio arrives.
    last_nonzero_ms_ = now / 1000LL;
  }

  const uint8_t effective = last_muted_ ? 0 : last_volume_;
  const bool in_mute_grace = silence_arb_ && arbitrator().isActive() && arbitrator().isInMuteGrace(ArbOwner::Snapclient);
  const bool is_active = (!silence_arb_ || !arbitrator().isActive() ||
                          arbitrator().canFeed(ArbOwner::Snapclient) || in_mute_grace);
  volumeOnProtocolRemote(VolProto::Snapclient, last_volume_, last_muted_, is_active);
  if (logsGetKnobEnabled()) {
    if (is_active) {
      ESP_LOGI(TAG, "ServerSettings applied: volume=%u muted=%d (effective=%u)",
               (unsigned)last_volume_, (int)last_muted_, (unsigned)effective);
    } else {
      ESP_LOGI(TAG, "ServerSettings cached while background: volume=%u muted=%d",
               (unsigned)last_volume_, (int)last_muted_);
    }
  }

  cJSON_Delete(root);
}

// Drain one Snapcast frame from the socket per call:
//  1. Block on recv() for up to 26 bytes of base header. BLOCKING is the
//     point — at WiFi/LwIP level the socket is woken the moment bytes
//     arrive, so we never lag behind WireChunk delivery. If SO_RCVTIMEO
//     fires (server radio-silent), we return empty-handed and the caller
//     loops back.
//  2. Based on `type`, consume the payload:
//       - WireChunk (2)       → stream through feedPCM with TS prefix skip.
//       - ServerSettings (3)  → read full JSON payload, extract volume /
//                               muted, push to the AudioEngine.
//       - anything else       → drain the bytes and discard, so the stream
//                               stays framed (CodecHeader, StreamTags, Time,
//                               etc. — we'll wire them up later if needed).
//  3. For WireChunk, strip the 8-byte tv timestamp at the start of the
//     payload and feed the rest to the audio engine. We track `ts_consumed`
//     across recvs so a TCP-split frame is still fed correctly.
namespace {
constexpr size_t kSnapResampInMaxFrames = 128;
constexpr size_t kSnapResampStartFrames = 57330u;   // 1.30 s: engage trim
constexpr size_t kSnapResampStopFrames  = 35280u;   // 0.80 s: disengage trim
constexpr size_t kSnapSilentDropFrames  = 52920u;   // 1.20 s: drop silent slices
constexpr size_t kSnapResampMidFrames   = 74970u;   // 1.70 s: +4000 ppm
constexpr size_t kSnapResampHighFrames  = 81585u;   // 1.85 s: +8000 ppm

constexpr uint32_t kSnapStepLowQ16  = 65667u;       // +2000 ppm (~88 frames/s)
constexpr uint32_t kSnapStepMidQ16  = 65798u;       // +4000 ppm (~176 frames/s)
constexpr uint32_t kSnapStepHighQ16 = 66060u;       // +8000 ppm (~353 frames/s)

// Static .bss scratch buffers to keep the 4096 B snap task stack safe.
int16_t s_snap_resamp_win[(kSnapResampInMaxFrames + 1) * 2];
int16_t s_snap_resamp_out[(kSnapResampInMaxFrames + 2) * 2];
}  // namespace

void Snapclient::resetResampler() {
  resamp_active_ = false;
  resamp_have_carry_ = false;
  resamp_pos_q16_ = 0;
  resamp_carry_[0] = 0;
  resamp_carry_[1] = 0;
  resamp_step_q16_ = 65536u;
}

void Snapclient::resampleAndFeed(const uint8_t* data, size_t aligned_bytes) {
  if (!engine_ || !data || aligned_bytes < 4) return;
  if (!resamp_active_) {
    engine_->feedPCM(data, aligned_bytes);
    return;
  }

  size_t frames_left = aligned_bytes / 4u;
  const uint8_t* in = data;
  while (frames_left > 0) {
    const size_t n = frames_left > kSnapResampInMaxFrames ? kSnapResampInMaxFrames : frames_left;
    size_t total = 0;
    if (resamp_have_carry_) {
      s_snap_resamp_win[0] = resamp_carry_[0];
      s_snap_resamp_win[1] = resamp_carry_[1];
      std::memcpy(s_snap_resamp_win + 2, in, n * 4u);
      total = n + 1u;
    } else {
      std::memcpy(s_snap_resamp_win, in, n * 4u);
      total = n;
    }

    if (total < 2u) {
      resamp_carry_[0] = s_snap_resamp_win[0];
      resamp_carry_[1] = s_snap_resamp_win[1];
      resamp_have_carry_ = true;
      break;
    }

    const uint32_t limit_q16 = static_cast<uint32_t>(total - 1u) << 16;
    size_t out_frames = 0;
    while (resamp_pos_q16_ < limit_q16) {
      const size_t idx = resamp_pos_q16_ >> 16;
      const int32_t frac = static_cast<int32_t>(resamp_pos_q16_ & 0xFFFFu);
      const int32_t inv = 65536 - frac;
      const int16_t* f0 = s_snap_resamp_win + idx * 2u;
      const int16_t* f1 = f0 + 2u;
      s_snap_resamp_out[out_frames * 2u] =
          static_cast<int16_t>((static_cast<int32_t>(f0[0]) * inv + static_cast<int32_t>(f1[0]) * frac) >> 16);
      s_snap_resamp_out[out_frames * 2u + 1u] =
          static_cast<int16_t>((static_cast<int32_t>(f0[1]) * inv + static_cast<int32_t>(f1[1]) * frac) >> 16);
      out_frames++;
      resamp_pos_q16_ += resamp_step_q16_;
    }

    resamp_pos_q16_ -= limit_q16;
    resamp_carry_[0] = s_snap_resamp_win[(total - 1u) * 2u];
    resamp_carry_[1] = s_snap_resamp_win[(total - 1u) * 2u + 1u];
    resamp_have_carry_ = true;

    if (out_frames > 0) {
      engine_->feedPCM(reinterpret_cast<const uint8_t*>(s_snap_resamp_out), out_frames * 4u);
    }

    in += n * 4u;
    frames_left -= n;
  }
}

void Snapclient::feedStereoAligned(const uint8_t* data, size_t len) {
  if (!engine_ || !data || len == 0) return;
  size_t off = 0;
  if (pcm_carry_len_ > 0) {
    const size_t need = 4 - pcm_carry_len_;
    const size_t take = len < need ? len : need;
    std::memcpy(pcm_carry_ + pcm_carry_len_, data, take);
    pcm_carry_len_ += take;
    off += take;
    if (pcm_carry_len_ == 4) {
      resampleAndFeed(pcm_carry_, 4);
      pcm_carry_len_ = 0;
    }
  }
  const size_t rem = len - off;
  const size_t aligned = rem & ~(size_t)3;
  if (aligned > 0) {
    resampleAndFeed(data + off, aligned);
  }
  const size_t tail = rem - aligned;
  if (tail > 0) {
    std::memcpy(pcm_carry_, data + off + aligned, tail);
    pcm_carry_len_ = tail;
  }
}

void Snapclient::tick() {
  if (!connected_ || sock_ < 0) return;
  if (!engine_) return;

  constexpr int64_t kTimeHeartbeatUs = 10000000LL;  // 10 s TCP/Snapcast liveness probe
  if (esp_timer_get_time() - last_time_tx_us_ >= kTimeHeartbeatUs) {
    if (!sendTimeHeartbeat()) {
      ESP_LOGW(TAG, "Snapcast Time heartbeat failed; reconnecting");
      disconnect();
      return;
    }
  }

  if (silence_arb_ && arbitrator().isActive()) {
    const bool feeding = arbitrator().canFeed(ArbOwner::Snapclient);
    if (feeding && !was_arb_feeding_) {
      last_nonzero_ms_ = esp_timer_get_time() / 1000LL;
      resetResampler();
    }
    was_arb_feeding_ = feeding;
  }

  uint8_t hdr[geelen::SNAPCAST_BASE_HEADER_SIZE];
  size_t have = 0;
  while (have < sizeof(hdr)) {
    const int n = recv(sock_, hdr + have, sizeof(hdr) - have, 0);
    if (n == 0) {
      ESP_LOGW(TAG, "Snapserver closed connection (hdr have=%u)", (unsigned)have);
      disconnect();
      return;
    }  // peer closed
    if (n < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        if (!connected_.load(std::memory_order_acquire)) {
          disconnect();
          return;
        }
        // SO_RCVTIMEO fired mid-header. If we already have some bytes, stay
        // put and keep reading — otherwise return so the outer loop can
        // notice disconnect() requests from the UI/config path.
        if (have == 0) {
          checkSilenceRelease(esp_timer_get_time() / 1000LL);
          return;
        }
        continue;
      }
      // EBADF / ECONNRESET / ... — the caller disconnected us, or the peer
      // reset the connection. Tear down cleanly.
      ESP_LOGW(TAG, "Snapserver hdr recv errno=%d (have=%u)", errno, (unsigned)have);
      disconnect();
      return;
    }
    have += (size_t)n;
  }

  uint16_t type = 0;
  uint32_t payload_size = 0;
  if (!geelen::parseSnapcastBaseHeader(hdr, sizeof(hdr), type, payload_size)) {
    ESP_LOGW(TAG, "Bad base header; dropping connection");
    disconnect();
    return;
  }

  // ServerSettings gets the full payload accumulated in buf_ so cJSON has a
  // contiguous blob to parse. Typical size is <200 bytes (one recv). If it
  // ever exceeds our 2 KiB buffer, we fall through to drain-and-discard
  // instead of half-parsing it.
  if (type == geelen::SNAPCAST_MSG_SERVER_SETTINGS &&
      payload_size >= 4u &&
      payload_size <= (uint32_t)READ_BUF_SIZE) {
    size_t got = 0;
    int eagain_retries = 0;
    while (got < payload_size) {
      const int n = recv(sock_, buf_ + got, payload_size - got, 0);
      if (n == 0) {
        ESP_LOGW(TAG, "Snapserver closed connection (ServerSettings got=%u/%u)",
                 (unsigned)got, (unsigned)payload_size);
        disconnect();
        return;
      }
      if (n < 0) {
        if ((errno == EAGAIN || errno == EWOULDBLOCK) &&
            connected_.load(std::memory_order_acquire) && ++eagain_retries <= 5) {
          continue;
        }
        ESP_LOGW(TAG, "Snapserver ServerSettings recv errno=%d (got=%u/%u)",
                 errno, (unsigned)got, (unsigned)payload_size);
        disconnect();
        return;
      }
      eagain_retries = 0;
      got += (size_t)n;
    }
    // JsonMessage payload layout: u32 json_len (LE) + json_len bytes.
    const uint32_t json_len = (uint32_t)buf_[0] |
                              ((uint32_t)buf_[1] << 8) |
                              ((uint32_t)buf_[2] << 16) |
                              ((uint32_t)buf_[3] << 24);
    if (json_len + 4u <= got) {
      applyServerSettings(reinterpret_cast<const char*>(buf_ + 4),
                          (size_t)json_len);
    }
    return;
  }

  uint32_t remaining = payload_size;
  size_t ts_consumed = 0;  // only meaningful for WireChunk
  bool chunk_has_audio = false;
  pcm_carry_len_ = 0;
  size_t chunk_fill_frames = 0;
  if (type == geelen::SNAPCAST_MSG_WIRE_CHUNK && engine_) {
    chunk_fill_frames = engine_->bufferedFrames();
    if (!resamp_active_ && chunk_fill_frames > kSnapResampStartFrames) {
      resamp_active_ = true;
      resamp_have_carry_ = false;
      resamp_pos_q16_ = 0;
    } else if (resamp_active_ && chunk_fill_frames < kSnapResampStopFrames) {
      resetResampler();
    }
    if (resamp_active_) {
      if (chunk_fill_frames > kSnapResampHighFrames) {
        resamp_step_q16_ = kSnapStepHighQ16;
      } else if (chunk_fill_frames > kSnapResampMidFrames) {
        resamp_step_q16_ = kSnapStepMidQ16;
      } else {
        resamp_step_q16_ = kSnapStepLowQ16;
      }
    }
  }
  int payload_eagain_retries = 0;
  while (remaining > 0) {
    const size_t want = remaining > READ_BUF_SIZE ? READ_BUF_SIZE : remaining;
    const int n = recv(sock_, buf_, want, 0);
    if (n == 0) {
      ESP_LOGW(TAG, "Snapserver closed connection (type=%u rem=%u/%u)",
               (unsigned)type, (unsigned)remaining, (unsigned)payload_size);
      disconnect();
      return;
    }
    if (n < 0) {
      if ((errno == EAGAIN || errno == EWOULDBLOCK) &&
          connected_.load(std::memory_order_acquire) && ++payload_eagain_retries <= 5) {
        continue;
      }
      ESP_LOGW(TAG, "Snapserver payload recv errno=%d (type=%u rem=%u/%u retries=%d)",
               errno, (unsigned)type, (unsigned)remaining, (unsigned)payload_size,
               payload_eagain_retries);
      disconnect();
      return;
    }
    payload_eagain_retries = 0;
    remaining -= (uint32_t)n;

    if (type != geelen::SNAPCAST_MSG_WIRE_CHUNK) continue;

    // Skip past the 12/8-byte tv prefix that heads every WireChunk payload.
    size_t off = 0;
    if (ts_consumed < geelen::SNAPCAST_WIRE_CHUNK_TS_SIZE) {
      const size_t ts_left =
          geelen::SNAPCAST_WIRE_CHUNK_TS_SIZE - ts_consumed;
      if ((size_t)n <= ts_left) {
        ts_consumed += (size_t)n;
        continue;
      }
      off = ts_left;
      ts_consumed = geelen::SNAPCAST_WIRE_CHUNK_TS_SIZE;
    }

    const size_t pcm_len = (size_t)n - off;
    bool slice_has_audio = false;
    if (silence_arb_ && pcm_len >= 2) {
      const uint8_t* p = buf_ + off;
      for (size_t i = 0; i + 1 < pcm_len; i += 2) {
        int16_t s = 0;
        std::memcpy(&s, p + i, sizeof(s));
        if (s > 16 || s < -16) {
          slice_has_audio = true;
          chunk_has_audio = true;
          break;
        }
      }
    }

    const bool snap_muted = last_muted_ || volumeGetProtoMuted(VolProto::Snapclient);
    const bool drop_silent_slice =
        silence_arb_ && !slice_has_audio && chunk_fill_frames > kSnapSilentDropFrames &&
        pcm_carry_len_ == 0 && (pcm_len & 3u) == 0u;
    if (!geelen_idf::voiceFeedbackActive() && pcm_len > 0) {
      if (arbitrator().canFeed(ArbOwner::Snapclient)) {
        if (drop_silent_slice) {
          resetResampler();
        } else {
          feedStereoAligned(buf_ + off, pcm_len);
        }
      } else if (!snap_muted && silence_arb_ && chunk_has_audio && active_chunk_streak_ >= 2) {
        // Preemption on the final slice of a streak so audio starts immediately.
        if (arbitrator().requestOwnership(ArbOwner::Snapclient)) {
          last_nonzero_ms_ = esp_timer_get_time() / 1000LL;
          resetResampler();
          applyCachedVolume();
          feedStereoAligned(buf_ + off, pcm_len);
        }
      }
    }
  }

  if (silence_arb_ && type == geelen::SNAPCAST_MSG_WIRE_CHUNK) {
    const int64_t now_ms = esp_timer_get_time() / 1000LL;
    const bool snap_muted = last_muted_ || volumeGetProtoMuted(VolProto::Snapclient);
    if (chunk_has_audio && !snap_muted) {
      last_nonzero_ms_ = now_ms;
      if (active_chunk_streak_ < 255) active_chunk_streak_++;
      if (!arbitrator().canFeed(ArbOwner::Snapclient) && active_chunk_streak_ >= 3) {
        if (arbitrator().requestOwnership(ArbOwner::Snapclient)) {
          applyCachedVolume();
        }
      }
    } else {
      active_chunk_streak_ = 0;
      checkSilenceRelease(now_ms);
    }
  }
}

}  // namespace geelen_idf
