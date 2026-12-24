/*
 *  This software is released under the MIT License.
 *  https://opensource.org/licenses/MIT
 */

#include <inttypes.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "ApResolve.h"
#include "BellLogger.h"
#include "BellTask.h"
#include "CSpotContext.h"
#include "CentralAudioBuffer.h"
#include "Logger.h"
#include "LoginBlob.h"
#include "MDNSService.h"
#include "PlainConnection.h"
#include "Session.h"
#include "SpircHandler.h"
#include "TrackPlayer.h"
#include "Utils.h"
#include "cJSON.h"
#include "cspot_private.h"
#include "cspot_sink.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#if !defined(CLIENT_ID) || !defined(CLIENT_SECRET)
#if __has_include("client_info.h")
#include "client_info.h"
#else
#warning "missing Spotify CLIENT_ID/CLIENT_SECRET; using placeholder"
#define CLIENT_ID "<your client id>"
#define CLIENT_SECRET "<your client secret>"
#endif
#endif

static const char* TAG = "cspot_shim";

static struct {
  const char* ns = "spotify";
  const char* credentials = "credentials";
} spotify_ns;

static void url_decode_inplace(char* str) {
  if (!str) return;
  char* src = str;
  char* dst = str;
  while (*src) {
    if (src[0] == '%' && src[1] && src[2]) {
      char hex[3] = {src[1], src[2], '\0'};
      char* end = nullptr;
      long val = strtol(hex, &end, 16);
      if (end == hex + 2) {
        *dst++ = (char)val;
        src += 3;
        continue;
      }
    } else if (*src == '+') {
      *dst++ = ' ';
      src++;
      continue;
    }
    *dst++ = *src++;
  }
  *dst = '\0';
}

// Called from caller's internal-DRAM stack before starting BellTask.
static std::string load_credentials_nvs() {
  nvs_handle_t h = 0;
  if (nvs_open(spotify_ns.ns, NVS_READONLY, &h) != ESP_OK) {
    return {};
  }
  size_t required = 0;
  std::string out;
  if (nvs_get_str(h, spotify_ns.credentials, nullptr, &required) == ESP_OK &&
      required > 1) {
    out.resize(required - 1);
    if (nvs_get_str(h, spotify_ns.credentials, out.data(), &required) != ESP_OK) {
      out.clear();
    }
  }
  nvs_close(h);
  return out;
}

static void save_credentials_task(void* arg) {
  char* creds = static_cast<char*>(arg);
  if (creds) {
    nvs_handle_t h = 0;
    if (nvs_open(spotify_ns.ns, NVS_READWRITE, &h) == ESP_OK) {
      if (nvs_set_str(h, spotify_ns.credentials, creds) == ESP_OK) {
        nvs_commit(h);
      }
      nvs_close(h);
    }
    free(creds);
  }
  vTaskDelete(nullptr);
}

// NVS flash writes must run on an internal-DRAM stack, never on BellTask's PSRAM stack.
static void save_credentials_async(const std::string& creds) {
  char* copy = strdup(creds.c_str());
  if (!copy) return;
  if (xTaskCreate(save_credentials_task, "sp-nvs", 3072, copy, 2, nullptr) != pdPASS) {
    free(copy);
  }
}

class cspotPlayer;
static cspotPlayer* s_player = nullptr;
static std::mutex s_player_mutex;

class cspotPlayer : public bell::Task {
 private:
  std::string name;
  bell::WrappedSemaphore clientConnected;
  std::atomic<bool> isPaused{false};
  enum states { ABORT, LINKED, DISCO };
  std::atomic<states> state{DISCO};
  std::atomic<bool> enabled{true};
  std::string credentials;
  bool zeroConf = true;
  std::atomic<bool> flushed{false};
  std::atomic<bool> notify{true};
  std::atomic<bool> nextPending{false};

  int startOffset = 0;
  int volume = 32768;
  int bitrate = 160;
  int serverPort = 80;
  cspot_cmd_cb_t cmdHandler = nullptr;
  cspot_data_cb_t dataHandler = nullptr;

  std::string streamTrackId;
  std::string playTrackId;
  std::mutex trackMutex;
  std::mutex mdnsMutex;
  cspot::TrackInfo trackInfo;

  std::shared_ptr<cspot::LoginBlob> blob;
  std::unique_ptr<cspot::SpircHandler> spirc;
  std::unique_ptr<bell::MDNSService> mdnsService;

  void eventHandler(std::unique_ptr<cspot::SpircHandler::Event> event);
  void trackHandler();
  size_t pcmWrite(uint8_t* pcm, size_t bytes, std::string_view trackId);
  void runTask() override;

 public:
  typedef enum { TRACK_INIT, TRACK_NOTIFY, TRACK_STREAM, TRACK_END } TrackStatus;
  std::atomic<TrackStatus> trackStatus{TRACK_INIT};

  cspotPlayer(const cspot_config_t* cfg, std::string savedCreds);
  esp_err_t handleGET(httpd_req_t* request);
  esp_err_t handlePOST(httpd_req_t* request);
  void command(cspot_event_t event);
  void setEnabled(bool en);
  void setMdnsEnabled(bool en);
  void stopSession();
  void setDeviceName(const char* newName);
  void setVolume(int vol16) {
    if (vol16 < 0) vol16 = 0;
    if (vol16 > UINT16_MAX) vol16 = UINT16_MAX;
    volume = vol16;
    if (spirc) spirc->setRemoteVolume(vol16);
  }
};

cspotPlayer::cspotPlayer(const cspot_config_t* cfg, std::string savedCreds)
    : bell::Task("playerInstance", 32 * 1024, 0, 0),
      name((cfg && cfg->device_name && cfg->device_name[0]) ? cfg->device_name : "ParetoAmp"),
      credentials(std::move(savedCreds)),
      zeroConf(cfg ? cfg->zeroconf : true),
      volume(cfg ? cfg->initial_volume : 32768),
      bitrate(cfg ? cfg->bitrate : 160),
      serverPort((cfg && cfg->http_port > 0) ? cfg->http_port : 80),
      cmdHandler(cfg ? cfg->cmd_cb : nullptr),
      dataHandler(cfg ? cfg->data_cb : nullptr) {
  if (bitrate != 96 && bitrate != 160 && bitrate != 320) bitrate = 160;
  if (volume < 0) volume = 0;
  if (volume > UINT16_MAX) volume = UINT16_MAX;
  blob = std::make_shared<cspot::LoginBlob>(name);
}

void cspotPlayer::setMdnsEnabled(bool en) {
  std::lock_guard<std::mutex> lock(mdnsMutex);
  if (mdnsService) {
    mdnsService->unregisterService();
    mdnsService.reset();
  }
  if (en && enabled.load(std::memory_order_acquire) && blob) {
    mdnsService = bell::MDNSService::registerService(
        blob->getDeviceName(), "_spotify-connect", "_tcp", "", serverPort,
        {{"VERSION", "1.0"}, {"CPath", "/spotify_info"}, {"Stack", "SP"}});
    CSPOT_LOG(info, "mDNS registered _spotify-connect._tcp (%s) on port %d",
              blob->getDeviceName().c_str(), serverPort);
  }
}

void cspotPlayer::setEnabled(bool en) {
  enabled.store(en, std::memory_order_release);
  if (!en) {
    stopSession();
  }
}

void cspotPlayer::stopSession() {
  if (state.load(std::memory_order_acquire) == LINKED) {
    state.store(ABORT, std::memory_order_release);
  }
}

void cspotPlayer::setDeviceName(const char* newName) {
  if (!newName || !newName[0]) return;
  bool mdnsActive = false;
  {
    std::lock_guard<std::mutex> lock(mdnsMutex);
    name = newName;
    blob = std::make_shared<cspot::LoginBlob>(name);
    mdnsActive = (mdnsService != nullptr);
  }
  if (mdnsActive) {
    setMdnsEnabled(true);
  }
}

size_t cspotPlayer::pcmWrite(uint8_t* pcm, size_t bytes, std::string_view trackId) {
  if (streamTrackId != trackId) {
    CSPOT_LOG(info, "new track started <%s> => <%s>", streamTrackId.c_str(), trackId.data());
    {
      std::unique_lock<std::mutex> lock(trackMutex);
      if (this->playTrackId != trackId && this->playTrackId != this->streamTrackId) {
        return 0;
      }
      this->streamTrackId = std::string(trackId);
    }
    trackHandler();
  }
  return dataHandler ? dataHandler(pcm, bytes) : bytes;
}

esp_err_t cspotPlayer::handleGET(httpd_req_t* request) {
  std::string body;
  {
    std::lock_guard<std::mutex> lock(mdnsMutex);
    if (blob) body = blob->buildZeroconfInfo();
  }
  if (body.empty()) {
    CSPOT_LOG(info, "cspot empty blob body on GET");
    httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "No Zeroconf info");
    return ESP_FAIL;
  }
  httpd_resp_set_type(request, "application/json");
  CSPOT_LOG(info, "Zeroconf GET info (len=%u)", (unsigned)body.size());
  httpd_resp_send(request, body.c_str(), body.size());
  return ESP_OK;
}

esp_err_t cspotPlayer::handlePOST(httpd_req_t* request) {
  cJSON* response = cJSON_CreateObject();
  const bool busy_ok = enabled.load(std::memory_order_acquire) &&
                       (!cmdHandler || cmdHandler(CSPOT_BUSY));

  if (busy_ok) {
    cJSON_AddNumberToObject(response, "status", 101);
    cJSON_AddStringToObject(response, "statusString", "OK");
    cJSON_AddNumberToObject(response, "spotifyError", 0);

    if (request->content_len > 0 && request->content_len < 4096) {
      char* body = static_cast<char*>(calloc(1, request->content_len + 1));
      if (body) {
        int total = 0;
        while (total < request->content_len) {
          int r = httpd_req_recv(request, body + total, request->content_len - total);
          if (r <= 0) break;
          total += r;
        }
        body[total] = '\0';

        std::map<std::string, std::string> queryMap;
        char* saveptr = nullptr;
        char* key = strtok_r(body, "&", &saveptr);
        while (key) {
          char* value = strchr(key, '=');
          if (value) {
            *value++ = '\0';
            url_decode_inplace(key);
            url_decode_inplace(value);
            queryMap[key] = value;
          }
          key = strtok_r(nullptr, "&", &saveptr);
        }
        free(body);

        if (!queryMap.empty()) {
          CSPOT_LOG(info, "Zeroconf POST: user='%s' tokenType='%s' blobLen=%u keyLen=%u",
                    queryMap.count("userName") ? queryMap["userName"].c_str() : "",
                    queryMap.count("tokenType") ? queryMap["tokenType"].c_str() : "",
                    queryMap.count("blob") ? (unsigned)queryMap["blob"].size() : 0U,
                    queryMap.count("clientKey") ? (unsigned)queryMap["clientKey"].size() : 0U);
          if (state.load(std::memory_order_acquire) == LINKED) {
            state.store(ABORT, std::memory_order_release);
          }
          {
            std::lock_guard<std::mutex> lock(mdnsMutex);
            if (blob) blob->loadZeroconfQuery(queryMap);
          }
          clientConnected.give();
        } else {
          CSPOT_LOG(error, "Zeroconf POST empty queryMap (content_len=%d total=%d)",
                    (int)request->content_len, total);
        }
      }
    } else {
      CSPOT_LOG(error, "Zeroconf POST invalid content_len=%d", (int)request->content_len);
    }
  } else {
    cJSON_AddNumberToObject(response, "status", 202);
    cJSON_AddStringToObject(response, "statusString", "ERROR-LOGIN-FAILED");
    cJSON_AddNumberToObject(response, "spotifyError", 0);
    CSPOT_LOG(info, "sink is disabled or busy, rejecting Spotify Connect POST");
  }

  char* responseStr = cJSON_PrintUnformatted(response);
  cJSON_Delete(response);
  httpd_resp_set_type(request, "application/json");
  esp_err_t rc = httpd_resp_send(request, responseStr ? responseStr : "{}", HTTPD_RESP_USE_STRLEN);
  free(responseStr);
  return rc;
}

void cspotPlayer::eventHandler(std::unique_ptr<cspot::SpircHandler::Event> event) {
  switch (event->eventType) {
    case cspot::SpircHandler::EventType::PLAYBACK_START: {
      {
        std::unique_lock<std::mutex> lock(trackMutex);
        playTrackId.clear();
        streamTrackId.clear();
      }
      trackStatus = TRACK_INIT;
      startOffset = std::get<int>(event->data);
      notify = !flushed.load();
      flushed = false;
      if (cmdHandler) {
        cmdHandler(CSPOT_START, 44100);
        cmdHandler(CSPOT_VOLUME, volume);
      }
      spirc->setRemoteVolume(volume);
      CSPOT_LOG(info, "(re)start playing at %d", startOffset);
      break;
    }
    case cspot::SpircHandler::EventType::PLAY_PAUSE: {
      isPaused = std::get<bool>(event->data);
      if (cmdHandler) cmdHandler(isPaused ? CSPOT_PAUSE : CSPOT_PLAY);
      break;
    }
    case cspot::SpircHandler::EventType::TRACK_INFO: {
      trackInfo = std::get<cspot::TrackInfo>(event->data);
      break;
    }
    case cspot::SpircHandler::EventType::FLUSH:
      flushed = true;
      __attribute__((fallthrough));
    case cspot::SpircHandler::EventType::NEXT:
    case cspot::SpircHandler::EventType::PREV: {
      if (cmdHandler) cmdHandler(CSPOT_FLUSH);
      break;
    }
    case cspot::SpircHandler::EventType::DISC:
      if (cmdHandler) cmdHandler(CSPOT_DISC);
      state = DISCO;
      break;
    case cspot::SpircHandler::EventType::SEEK: {
      if (cmdHandler) cmdHandler(CSPOT_SEEK, std::get<int>(event->data));
      break;
    }
    case cspot::SpircHandler::EventType::DEPLETED:
      trackStatus = TRACK_END;
      CSPOT_LOG(info, "playlist ended, no track left to play");
      break;
    case cspot::SpircHandler::EventType::VOLUME:
      volume = std::get<int>(event->data);
      if (cmdHandler) cmdHandler(CSPOT_VOLUME, volume);
      break;
    default:
      break;
  }
}

void cspotPlayer::trackHandler() {
  uint32_t remains = 0;
  if (cmdHandler) cmdHandler(CSPOT_QUERY_REMAINING, &remains);
  CSPOT_LOG(info, "next track will play in %lu ms", (unsigned long)remains);
  trackStatus = TRACK_NOTIFY;
  if (cmdHandler) cmdHandler(CSPOT_TRACK_MARK);
}

void cspotPlayer::command(cspot_event_t event) {
  if (!spirc) return;
  switch (event) {
    case CSPOT_PREV:
      spirc->previousSong();
      break;
    case CSPOT_NEXT:
      nextPending.store(true, std::memory_order_release);
      break;
    case CSPOT_TOGGLE:
      isPaused = !isPaused;
      spirc->setPause(isPaused);
      break;
    case CSPOT_STOP:
    case CSPOT_PAUSE:
      spirc->setPause(true);
      break;
    case CSPOT_PLAY:
      spirc->setPause(false);
      break;
    case CSPOT_DISC:
      state = ABORT;
      break;
    case CSPOT_VOLUME_UP:
      volume = std::min(volume + (UINT16_MAX / 50), UINT16_MAX);
      if (cmdHandler) cmdHandler(CSPOT_VOLUME, volume);
      spirc->setRemoteVolume(volume);
      break;
    case CSPOT_VOLUME_DOWN:
      volume = std::max(volume - (UINT16_MAX / 50), 0);
      if (cmdHandler) cmdHandler(CSPOT_VOLUME, volume);
      spirc->setRemoteVolume(volume);
      break;
    default:
      break;
  }
}

void cspotPlayer::runTask() {
  bool useZeroConf = zeroConf;

  CSPOT_LOG(info, "CSpot instance service name %s (id %s)",
            blob->getDeviceName().c_str(), blob->getDeviceId().c_str());

  if (!zeroConf && !credentials.empty()) {
    blob->loadJson(credentials);
    CSPOT_LOG(info, "Reusable credentials mode");
  } else {
    useZeroConf = true;
    CSPOT_LOG(info, "ZeroConf mode (HTTP port %d)", serverPort);
  }

  while (true) {
    int attempts = 5;

    if (useZeroConf) clientConnected.wait();
    if (!enabled.load(std::memory_order_acquire)) {
      ESP_LOGW(TAG, "Ignoring Zeroconf wakeup while Spotify Connect is disabled");
      useZeroConf = true;
      continue;
    }

    std::shared_ptr<cspot::LoginBlob> activeBlob;
    {
      std::lock_guard<std::mutex> lock(mdnsMutex);
      activeBlob = blob;
    }

    CSPOT_LOG(info, "Spotify client launched for %s", name.c_str());

    auto ctx = cspot::Context::createFromBlob(activeBlob);
    if (bitrate == 320) ctx->config.audioFormat = AudioFormat_OGG_VORBIS_320;
    else if (bitrate == 96) ctx->config.audioFormat = AudioFormat_OGG_VORBIS_96;
    else ctx->config.audioFormat = AudioFormat_OGG_VORBIS_160;

    while (attempts && enabled.load(std::memory_order_acquire)) {
      try {
        ctx->session->connectWithRandomAp();
        break;
      } catch (const std::exception& e) {
        CSPOT_LOG(error, "Connection failed: %s (%d)", e.what(), attempts);
        if (--attempts) BELL_SLEEP_MS(1000);
      }
    }

    if (!attempts || !enabled.load(std::memory_order_acquire)) {
      ctx.reset();
      useZeroConf = true;
      continue;
    }

    try {
      ctx->config.authData = ctx->session->authenticate(activeBlob);
      ctx->config.username = activeBlob->getUserName();
      ctx->config.deviceId = activeBlob->getDeviceId();
    } catch (const std::exception& e) {
      CSPOT_LOG(error, "Authenticate threw: %s", e.what());
      ctx->config.authData.clear();
    }
    ctx->config.clientId = CLIENT_ID;
    ctx->config.clientSecret = CLIENT_SECRET;

    if (!ctx->config.authData.empty()) {
      if (!zeroConf) {
        useZeroConf = false;
        save_credentials_async(ctx->getCredentialsJson());
      }

      spirc = std::make_unique<cspot::SpircHandler>(ctx);
      state = LINKED;
      nextPending.store(false, std::memory_order_release);

      spirc->getTrackPlayer()->setDataCallback(
          [this](uint8_t* data, size_t bytes, std::string_view trackId) {
            return pcmWrite(data, bytes, trackId);
          });

      spirc->setEventHandler(
          [this](std::unique_ptr<cspot::SpircHandler::Event> event) {
            eventHandler(std::move(event));
          });

      ctx->session->startTask();
      if (cmdHandler) cmdHandler(CSPOT_VOLUME, volume);

      while (state == LINKED) {
        ctx->session->handlePacket();

        if (nextPending.exchange(false, std::memory_order_acq_rel) && spirc) {
          if (spirc->nextSong() && cmdHandler) {
            cmdHandler(CSPOT_FLUSH);
          }
        }

        if (trackStatus == TRACK_NOTIFY) {
          uint32_t started = 0;
          if (cmdHandler) cmdHandler(CSPOT_QUERY_STARTED, &started);
          if (started) {
            CSPOT_LOG(info, "next track's audio has reached DAC (offset %d)", startOffset);
            {
              std::unique_lock<std::mutex> lock(trackMutex);
              playTrackId = streamTrackId;
              if (notify) spirc->notifyAudioReachedPlayback(playTrackId);
              else notify = true;
            }
            if (cmdHandler) {
              cmdHandler(CSPOT_TRACK_INFO, trackInfo.duration, startOffset,
                         trackInfo.artist.c_str(), trackInfo.album.c_str(),
                         trackInfo.name.c_str(), trackInfo.imageUrl.c_str());
            }
            spirc->updatePositionMs(startOffset);
            startOffset = 0;
            trackStatus = TRACK_STREAM;
          }
        } else if (trackStatus == TRACK_END) {
          uint32_t remains = 0;
          if (cmdHandler) cmdHandler(CSPOT_QUERY_REMAINING, &remains);
          if (!remains) {
            CSPOT_LOG(info, "last track finished");
            trackStatus = TRACK_INIT;
            if (cmdHandler) cmdHandler(CSPOT_STOP);
            spirc->notifyAudioEnded();
          }
        }

        if (state == DISCO) {
          if (!zeroConf) state = LINKED;
          else break;
        }
      }

      spirc->disconnect();
      spirc.reset();
      CSPOT_LOG(info, "disconnecting player %s", name.c_str());
    } else {
      CSPOT_LOG(error, "failed authentication, forcing ZeroConf");
      useZeroConf = true;
    }

    ctx.reset();
  }
}

class EspBellLogger : public bell::AbstractLogger {
 public:
  void debug(std::string filename, int line, std::string submodule,
             const char* format, ...) override {
    char buf[256];
    va_list args;
    va_start(args, format);
    vsnprintf(buf, sizeof(buf), format, args);
    va_end(args);
    ESP_LOGD("cspot", "[%s:%d] %s", submodule.c_str(), line, buf);
  }
  void error(std::string filename, int line, std::string submodule,
             const char* format, ...) override {
    char buf[256];
    va_list args;
    va_start(args, format);
    vsnprintf(buf, sizeof(buf), format, args);
    va_end(args);
    ESP_LOGE("cspot", "[%s:%d] %s", submodule.c_str(), line, buf);
  }
  void info(std::string filename, int line, std::string submodule,
            const char* format, ...) override {
    char buf[256];
    va_list args;
    va_start(args, format);
    vsnprintf(buf, sizeof(buf), format, args);
    va_end(args);
    ESP_LOGI("cspot", "[%s:%d] %s", submodule.c_str(), line, buf);
  }
};

static EspBellLogger s_esp_bell_logger;

struct cspot_s* cspot_create(const cspot_config_t* cfg) {
  std::lock_guard<std::mutex> lock(s_player_mutex);
  if (s_player) return reinterpret_cast<cspot_s*>(s_player);

  bell::bellGlobalLogger = &s_esp_bell_logger;

  // Anchor Bell's complete Tremor vorbisfile object from Shim.cpp.o so it
  // resolves before esp_audio_codec's partial Tremor archive (which defines
  // ov_clear/ov_read without ov_time_seek). Inline asm prevents -Os pruning.
  asm volatile("" : : "r"(&ov_time_seek));

  std::string savedCreds;
  if (cfg && !cfg->zeroconf) {
    savedCreds = load_credentials_nvs();
  }

  s_player = new cspotPlayer(cfg, std::move(savedCreds));
  s_player->startTask();
  return reinterpret_cast<cspot_s*>(s_player);
}

bool cspot_cmd(struct cspot_s* ctx, cspot_event_t event, void* param) {
  (void)param;
  cspotPlayer* p = ctx ? reinterpret_cast<cspotPlayer*>(ctx) : s_player;
  if (!p) return false;
  p->command(event);
  return true;
}

void cspot_set_enabled(struct cspot_s* ctx, bool enabled) {
  cspotPlayer* p = ctx ? reinterpret_cast<cspotPlayer*>(ctx) : s_player;
  if (p) p->setEnabled(enabled);
}

void cspot_set_mdns_enabled(struct cspot_s* ctx, bool enabled) {
  cspotPlayer* p = ctx ? reinterpret_cast<cspotPlayer*>(ctx) : s_player;
  if (p) p->setMdnsEnabled(enabled);
}

void cspot_stop_session(struct cspot_s* ctx) {
  cspotPlayer* p = ctx ? reinterpret_cast<cspotPlayer*>(ctx) : s_player;
  if (p) p->stopSession();
}

void cspot_set_device_name(struct cspot_s* ctx, const char* name) {
  cspotPlayer* p = ctx ? reinterpret_cast<cspotPlayer*>(ctx) : s_player;
  if (p) p->setDeviceName(name);
}

void cspot_set_volume(struct cspot_s* ctx, int vol16) {
  cspotPlayer* p = ctx ? reinterpret_cast<cspotPlayer*>(ctx) : s_player;
  if (p) p->setVolume(vol16);
}

esp_err_t cspot_handle_http_get(httpd_req_t* request) {
  cspotPlayer* p = s_player;
  if (!p) {
    httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Spotify not initialized");
    return ESP_FAIL;
  }
  return p->handleGET(request);
}

esp_err_t cspot_handle_http_post(httpd_req_t* request) {
  cspotPlayer* p = s_player;
  if (!p) {
    httpd_resp_set_type(request, "application/json");
    httpd_resp_send_500(request);
    return ESP_FAIL;
  }
  return p->handlePOST(request);
}
