/*
 * (c) Philippe 2019, philippe_44@outlook.com
 *
 * This software is released under the MIT License.
 * https://opensource.org/licenses/MIT
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "platform.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_random.h"
#include "mdns.h"
#include "mbedtls/version.h"
#include "mbedtls/pk.h"
#include "mbedtls/rsa.h"

#define RAOP_LOG_TAG "raop"
#include "util.h"
#include "raop.h"
#include "rtp.h"
#include "dmap_parser.h"
#include "log_util.h"

#define RTSP_STACK_SIZE   (8 * 1024)
#define SEARCH_STACK_SIZE (3 * 1024)

typedef struct raop_ctx_s {
  struct in_addr host;
  short unsigned port;
  int sock;
  struct in_addr peer;
  volatile bool running;
  TaskHandle_t thread, joiner;
  volatile bool abort;
  unsigned char mac[6];
  int latency;
  struct {
    char *aesiv, *aeskey;
    char *fmtp;
  } rtsp;
  struct rtp_s *rtp;
  raop_cmd_cb_t cmd_cb;
  raop_data_cb_t data_cb;
  struct {
    char DACPid[32], id[32];
    struct in_addr host;
    u16_t port;
    volatile bool running;
    TaskHandle_t thread;
    SemaphoreHandle_t destroy_mutex;
  } active_remote;
} raop_ctx_t;

static void rtsp_thread(void *arg);
static void search_remote(void *args);
static void cleanup_rtsp(raop_ctx_t *ctx, bool abort);
static bool handle_rtsp(raop_ctx_t *ctx, int sock);

static char *rsa_apply(unsigned char *input, int inlen, int *outlen, int mode);
static int base64_pad(const char *src, char **padded);
static int base64_encode(const void *data, int size, char **str);
static int base64_decode(const char *str, void *data);

enum { RSA_MODE_KEY, RSA_MODE_AUTH };

static void on_dmap_string(void *ctx, const char *code, const char *name, const char *buf, size_t len);

/*----------------------------------------------------------------------------*/
static int raop_rng(void *ctx, unsigned char *output, size_t len) {
  (void)ctx;
  esp_fill_random(output, len);
  return 0;
}

/*----------------------------------------------------------------------------*/
struct raop_ctx_s *raop_create(uint32_t host, const char *name,
                               unsigned char mac[6], int latency,
                               raop_cmd_cb_t cmd_cb, raop_data_cb_t data_cb) {
  struct raop_ctx_s *ctx = calloc(1, sizeof(struct raop_ctx_s));
  struct sockaddr_in addr;
  char id[64];

  const mdns_txt_item_t txt[] = {
    {"am", "ParetoAmp"},
    {"tp", "UDP"},
    {"sm", "false"},
    {"sv", "false"},
    {"ek", "1"},
    {"et", "0,1"},
    {"md", "0,1,2"},
    {"cn", "0,1"},
    {"ch", "2"},
    {"ss", "16"},
    {"sr", "44100"},
    {"vn", "3"},
    {"txtvers", "1"},
  };

  if (!ctx) return NULL;

  ctx->host.s_addr = host;
  ctx->sock = socket(AF_INET, SOCK_STREAM, 0);
  ctx->cmd_cb = cmd_cb;
  ctx->data_cb = data_cb;
  ctx->latency = min(latency, 88200);
  if (ctx->sock < 0) {
    LOG_ERROR("Cannot create listening socket");
    free(ctx);
    return NULL;
  }

  int one = 1;
  setsockopt(ctx->sock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

  memset(&addr, 0, sizeof(addr));
  addr.sin_addr.s_addr = INADDR_ANY;
  addr.sin_family = AF_INET;
  ctx->port = 5000;
  addr.sin_port = htons(ctx->port);

  if (bind(ctx->sock, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(ctx->sock, 1)) {
    LOG_ERROR("Cannot bind or listen RTSP listener: %s", strerror(errno));
    closesocket(ctx->sock);
    free(ctx);
    return NULL;
  }

  ctx->running = true;
  memcpy(ctx->mac, mac, 6);
  snprintf(id, sizeof(id), "%02X%02X%02X%02X%02X%02X@%s",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
           (name && name[0]) ? name : "pareto-amp");

  /* Firmware mDNS already owns the hostname. RAOP only adds _raop._tcp. */
  LOG_INFO("starting mDNS _raop._tcp on port %u as %s", ctx->port, id);
  esp_err_t err = mdns_service_add(id, "_raop", "_tcp", ctx->port,
                                   (mdns_txt_item_t *)txt, sizeof(txt) / sizeof(txt[0]));
  if (err != ESP_OK) {
    LOG_WARN("mdns_service_add(_raop._tcp) returned %s", esp_err_to_name(err));
  }

  if (xTaskCreatePinnedToCore((TaskFunction_t)rtsp_thread, "raop-rtsp",
                              RTSP_STACK_SIZE, ctx, 5, &ctx->thread, 1) != pdPASS) {
    LOG_ERROR("Cannot create raop-rtsp task");
    mdns_service_remove("_raop", "_tcp");
    closesocket(ctx->sock);
    free(ctx);
    return NULL;
  }

  return ctx;
}

/*----------------------------------------------------------------------------*/
void raop_abort(struct raop_ctx_s *ctx) {
  if (!ctx) return;
  LOG_INFO("[%p]: aborting RTSP session at next select() wakeup", ctx);
  ctx->abort = true;
}

/*----------------------------------------------------------------------------*/
void raop_delete(struct raop_ctx_s *ctx) {
  if (!ctx) return;

  ctx->joiner = xTaskGetCurrentTaskHandle();
  ctx->running = false;

  shutdown(ctx->sock, SHUT_RDWR);
  closesocket(ctx->sock);
  ctx->sock = -1;

  vTaskDelay(pdMS_TO_TICKS(100));
  if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2000)) == 0) {
    LOG_WARN("[%p]: RTSP thread did not notify in time", ctx);
  }
  if (ctx->thread) {
    vTaskDelete(ctx->thread);
    ctx->thread = NULL;
  }

  cleanup_rtsp(ctx, true);

  mdns_service_remove("_raop", "_tcp");

  NFREE(ctx->rtsp.aeskey);
  NFREE(ctx->rtsp.aesiv);
  NFREE(ctx->rtsp.fmtp);

  free(ctx);
}

/*----------------------------------------------------------------------------*/
bool raop_cmd(struct raop_ctx_s *ctx, raop_event_t event, void *param) {
  struct sockaddr_in addr;
  int sock;
  char *command = NULL;
  bool success = false;

  if (!ctx) return false;

  switch (event) {
    case RAOP_REW:         command = strdup("beginrew"); break;
    case RAOP_FWD:         command = strdup("beginff"); break;
    case RAOP_PREV:        command = strdup("previtem"); break;
    case RAOP_NEXT:        command = strdup("nextitem"); break;
    case RAOP_TOGGLE:      command = strdup("playpause"); break;
    case RAOP_PAUSE:       command = strdup("pause"); break;
    case RAOP_PLAY:        command = strdup("play"); break;
    case RAOP_RESUME:      command = strdup("playresume"); break;
    case RAOP_STOP:        command = strdup("stop"); break;
    case RAOP_VOLUME_UP:   command = strdup("volumeup"); break;
    case RAOP_VOLUME_DOWN: command = strdup("volumedown"); break;
    case RAOP_VOLUME: {
      float Volume = *((float *)param);
      Volume = Volume ? (Volume - 1) * 30 : -144;
      asprintf(&command, "setproperty?dmcp.device-volume=%0.4lf", (double)Volume);
      break;
    }
    default:
      break;
  }

  if (!command || !ctx->active_remote.port) {
    NFREE(command);
    return success;
  }

  sock = socket(AF_INET, SOCK_STREAM, 0);
  if (sock < 0) {
    NFREE(command);
    return false;
  }

  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = S_ADDR(ctx->active_remote.host);
  addr.sin_port = htons(ctx->active_remote.port);

  if (!connect(sock, (struct sockaddr *)&addr, sizeof(addr))) {
    char *method = NULL, *buf = NULL, resp[512] = "";
    int len;
    key_data_t headers[4] = {{NULL, NULL}};

    asprintf(&method, "GET /ctrl-int/1/%s HTTP/1.0", command);
    kd_add(headers, "Active-Remote", ctx->active_remote.id);
    kd_add(headers, "Connection", "close");

    buf = http_send(sock, method, headers);
    len = recv(sock, resp, sizeof(resp) - 1, 0);
    if (len > 0) resp[len] = '\0';
    LOG_INFO("[%p]: sending airplay remote\n%s", ctx, buf ? buf : "");

    NFREE(method);
    NFREE(buf);
    kd_free(headers);
    success = true;
  } else {
    LOG_INFO("[%p]: can't connect to remote for %s", ctx, command);
  }

  free(command);
  closesocket(sock);
  return success;
}

/*----------------------------------------------------------------------------*/
static void rtsp_thread(void *arg) {
  raop_ctx_t *ctx = (raop_ctx_t *)arg;
  int sock = -1;

  while (ctx->running) {
    fd_set rfds;
    struct timeval timeout = {0, 100 * 1000};
    int n;
    bool res = false;

    if (sock == -1) {
      struct sockaddr_in peer;
      socklen_t addrlen = sizeof(struct sockaddr_in);

      FD_ZERO(&rfds);
      FD_SET(ctx->sock, &rfds);
      if (select(ctx->sock + 1, &rfds, NULL, NULL, &timeout) <= 0) {
        continue;
      }

      sock = accept(ctx->sock, (struct sockaddr *)&peer, &addrlen);
      ctx->peer.s_addr = peer.sin_addr.s_addr;
      ctx->abort = false;

      if (sock != -1 && ctx->running) {
        LOG_INFO("got RTSP connection %d", sock);
      } else {
        if (sock != -1) { closesocket(sock); sock = -1; }
        continue;
      }
    }

    FD_ZERO(&rfds);
    FD_SET(sock, &rfds);

    n = select(sock + 1, &rfds, NULL, NULL, &timeout);
    if (!n && !ctx->abort) continue;

    if (n > 0) res = handle_rtsp(ctx, sock);

    if (n < 0 || !res || ctx->abort) {
      bool had_rtp = (ctx->rtp != NULL);
      cleanup_rtsp(ctx, true);
      if (had_rtp && ctx->cmd_cb) {
        ctx->cmd_cb(RAOP_STOP);
      }
      closesocket(sock);
      LOG_INFO("RTSP close %d", sock);
      sock = -1;
    }
  }

  if (sock != -1) closesocket(sock);

  if (ctx->joiner) xTaskNotifyGive(ctx->joiner);
  vTaskSuspend(NULL);
}

/*----------------------------------------------------------------------------*/
static bool handle_rtsp(raop_ctx_t *ctx, int sock) {
  char *buf = NULL, *body = NULL, method[16] = "";
  key_data_t headers[16] = {{NULL, NULL}};
  key_data_t resp[8] = {{NULL, NULL}};
  int len = 0;
  bool success = true;

  if (!http_parse(sock, method, headers, 16, &body, &len)) {
    NFREE(body);
    kd_free(headers);
    return false;
  }

  if (strcmp(method, "OPTIONS")) {
    LOG_INFO("[%p]: received %s", ctx, method);
  }

  if ((buf = kd_lookup(headers, "Apple-Challenge")) != NULL) {
    int n = 0;
    char *buf_pad = NULL, *p = NULL, *data_b64 = NULL;
    char data[32];

    LOG_INFO("[%p]: challenge %s", ctx, buf);

    if (S_ADDR(ctx->host) == INADDR_ANY) {
      S_ADDR(ctx->host) = get_localhost(NULL);
      LOG_INFO("[%p]: re-acquired IP %s", ctx, inet_ntoa(ctx->host));
    }

    base64_pad(buf, &buf_pad);
    int dec_len = base64_decode(buf_pad, data);
    if (dec_len < 0) dec_len = 0;
    p = data + min(dec_len, 32 - 10);
    p = (char *)memcpy(p, &S_ADDR(ctx->host), 4) + 4;
    p = (char *)memcpy(p, ctx->mac, 6) + 6;
    memset(p, 0, 32 - (p - data));
    p = rsa_apply((unsigned char *)data, 32, &n, RSA_MODE_AUTH);
    if (p && n > 0) {
      n = base64_encode(p, n, &data_b64);
      if (data_b64) {
        for (n = (int)strlen(data_b64) - 1; n > 0 && data_b64[n] == '='; data_b64[n--] = '\0');
        kd_add(resp, "Apple-Response", data_b64);
      }
    }

    NFREE(p);
    NFREE(buf_pad);
    NFREE(data_b64);
  }

  if (!strcmp(method, "OPTIONS")) {
    kd_add(resp, "Public", "ANNOUNCE, SETUP, RECORD, PAUSE, FLUSH, TEARDOWN, OPTIONS, GET_PARAMETER, SET_PARAMETER");
  } else if (!strcmp(method, "ANNOUNCE")) {
    char *padded = NULL, *p = NULL;

    NFREE(ctx->rtsp.aeskey);
    NFREE(ctx->rtsp.aesiv);
    NFREE(ctx->rtsp.fmtp);

    if (body && (p = strcasestr(body, "rsaaeskey")) != NULL) {
      unsigned char *aeskey;
      int dlen, outlen = 0;

      p = strextract(p, ":", "\r\n");
      if (p) {
        base64_pad(p, &padded);
        aeskey = malloc(strlen(padded) + 1);
        if (aeskey) {
          dlen = base64_decode(padded, aeskey);
          if (dlen > 0) {
            ctx->rtsp.aeskey = rsa_apply(aeskey, dlen, &outlen, RSA_MODE_KEY);
          }
          free(aeskey);
        }
        NFREE(p);
        NFREE(padded);
      }
    }

    if (body && (p = strcasestr(body, "aesiv")) != NULL) {
      p = strextract(p, ":", "\r\n");
      if (p) {
        base64_pad(p, &padded);
        ctx->rtsp.aesiv = malloc(strlen(padded) + 1);
        if (ctx->rtsp.aesiv) {
          base64_decode(padded, ctx->rtsp.aesiv);
        }
        NFREE(p);
        NFREE(padded);
      }
    }

    if (body && (p = strcasestr(body, "fmtp")) != NULL) {
      p = strextract(p, ":", "\r\n");
      if (p) {
        ctx->rtsp.fmtp = strdup(p);
        LOG_INFO("[%p]: ANNOUNCE fmtp=\"%s\"", ctx, ctx->rtsp.fmtp);
        NFREE(p);
      }
    } else {
      LOG_WARN("[%p]: ANNOUNCE missing fmtp (body_len=%d)", ctx, len);
    }

    if ((buf = kd_lookup(headers, "DACP-ID")) != NULL) {
      strlcpy(ctx->active_remote.DACPid, buf, sizeof(ctx->active_remote.DACPid));
    }
    if ((buf = kd_lookup(headers, "Active-Remote")) != NULL) {
      strlcpy(ctx->active_remote.id, buf, sizeof(ctx->active_remote.id));
    }

    if (ctx->active_remote.DACPid[0] && !ctx->active_remote.running) {
      ctx->active_remote.running = true;
      ctx->active_remote.destroy_mutex = xSemaphoreCreateBinary();
      if (xTaskCreatePinnedToCore((TaskFunction_t)search_remote, "raop-dacp",
                                  SEARCH_STACK_SIZE, ctx, 4,
                                  &ctx->active_remote.thread, 1) != pdPASS) {
        ctx->active_remote.running = false;
        if (ctx->active_remote.destroy_mutex) {
          vSemaphoreDelete(ctx->active_remote.destroy_mutex);
          ctx->active_remote.destroy_mutex = NULL;
        }
      }
    }
  } else if (!strcmp(method, "SETUP") && ((buf = kd_lookup(headers, "Transport")) != NULL)) {
    char *p;
    rtp_resp_t rtp = {0};
    short unsigned tport = 0, cport = 0;
    uint8_t *buffer = NULL;
    size_t size = 0;

    success = ctx->cmd_cb(RAOP_SETUP, &buffer, &size);

    if ((p = strcasestr(buf, "timing_port")) != NULL) sscanf(p, "%*[^=]=%hu", &tport);
    if ((p = strcasestr(buf, "control_port")) != NULL) sscanf(p, "%*[^=]=%hu", &cport);

    rtp = rtp_init(ctx->peer, ctx->latency, ctx->rtsp.aeskey, ctx->rtsp.aesiv,
                   ctx->rtsp.fmtp, cport, tport, buffer, size, ctx->cmd_cb, ctx->data_cb);

    ctx->rtp = rtp.ctx;

    if ((cport * tport * rtp.cport * rtp.tport * rtp.aport) != 0 && rtp.ctx) {
      char *transport = NULL;
      asprintf(&transport, "RTP/AVP/UDP;unicast;mode=record;control_port=%u;timing_port=%u;server_port=%u",
               rtp.cport, rtp.tport, rtp.aport);
      LOG_DEBUG("[%p]: audio=(0:%hu), timing=(%hu:%hu), control=(%hu:%hu)",
                ctx, rtp.aport, tport, rtp.tport, cport, rtp.cport);
      if (transport) {
        kd_add(resp, "Transport", transport);
        free(transport);
      }
      kd_add(resp, "Session", "DEADBEEF");
    } else {
      success = false;
      LOG_INFO("[%p]: cannot start session, missing ports", ctx);
    }
  } else if (!strcmp(method, "RECORD")) {
    unsigned short seqno = 0;
    unsigned rtptime = 0;
    char *p;

    if (ctx->latency) {
      char latency[12];
      snprintf(latency, sizeof(latency), "%d", ctx->latency);
      kd_add(resp, "Audio-Latency", latency);
    }

    buf = kd_lookup(headers, "RTP-Info");
    if (buf && (p = strcasestr(buf, "seq")) != NULL) sscanf(p, "%*[^=]=%hu", &seqno);
    if (buf && (p = strcasestr(buf, "rtptime")) != NULL) sscanf(p, "%*[^=]=%u", &rtptime);

    if (ctx->rtp) rtp_record(ctx->rtp, seqno, rtptime);

    success = ctx->cmd_cb(RAOP_STREAM);
  } else if (!strcmp(method, "FLUSH")) {
    unsigned short seqno = 0;
    unsigned rtptime = 0;
    char *p;

    buf = kd_lookup(headers, "RTP-Info");
    if (buf && (p = strcasestr(buf, "seq")) != NULL) sscanf(p, "%*[^=]=%hu", &seqno);
    if (buf && (p = strcasestr(buf, "rtptime")) != NULL) sscanf(p, "%*[^=]=%u", &rtptime);

    if (ctx->rtp && rtp_flush(ctx->rtp, seqno, rtptime, true)) {
      success = ctx->cmd_cb(RAOP_FLUSH);
      rtp_flush_release(ctx->rtp);
    }
  } else if (!strcmp(method, "TEARDOWN")) {
    cleanup_rtsp(ctx, false);
    success = ctx->cmd_cb(RAOP_STOP);
  } else if (!strcmp(method, "SET_PARAMETER")) {
    char *p;

    if (body && (p = strcasestr(body, "volume")) != NULL) {
      float db = 0.0f;
      if (sscanf(p, "%*[^:]:%f", &db) == 1) {
        LOG_INFO("[%p]: SET PARAMETER volume %.2f dB", ctx, db);
        success = ctx->cmd_cb(RAOP_VOLUME, (double)db);
      }
    } else if (body && (p = strcasestr(body, "progress")) != NULL) {
      unsigned int start = 0, current = 0, stop = 0;
      sscanf(p, "%*[^:]:%u/%u/%u", &start, &current, &stop);
      int cur_ms = (int)(((int64_t)current - (int64_t)start) * 1000LL / 44100LL);
      int stop_ms = stop ? (int)(((int64_t)stop - (int64_t)start) * 1000LL / 44100LL) : 0;
      LOG_DEBUG("[%p]: SET PARAMETER progress %d/%d", ctx, cur_ms, stop_ms);
      success = ctx->cmd_cb(RAOP_PROGRESS, max(cur_ms, 0), max(stop_ms, 0));
    } else if (body && ((p = kd_lookup(headers, "Content-Type")) != NULL) &&
               !strcasecmp(p, "application/x-dmap-tagged")) {
      struct metadata_s metadata;
      dmap_settings settings = {
        NULL, NULL, NULL, NULL, NULL, NULL, NULL, on_dmap_string, NULL, NULL
      };

      settings.ctx = &metadata;
      memset(&metadata, 0, sizeof(struct metadata_s));
      if (!dmap_parse(&settings, body, (size_t)len)) {
        uint32_t timestamp = 0;
        if ((p = kd_lookup(headers, "RTP-Info")) != NULL) sscanf(p, "%*[^=]=%u", &timestamp);
        LOG_INFO("[%p]: metadata artist=\"%s\" album=\"%s\" title=\"%s\"",
                 ctx,
                 metadata.artist ? metadata.artist : "",
                 metadata.album ? metadata.album : "",
                 metadata.title ? metadata.title : "");
        success = ctx->cmd_cb(RAOP_METADATA, metadata.artist, metadata.album, metadata.title, timestamp);
        free_metadata(&metadata);
      }
    } else if (body && ((p = kd_lookup(headers, "Content-Type")) != NULL) &&
               strcasestr(p, "image/jpeg")) {
      uint32_t timestamp = 0;
      if ((p = kd_lookup(headers, "RTP-Info")) != NULL) sscanf(p, "%*[^=]=%u", &timestamp);
      LOG_DEBUG("[%p]: received JPEG image of %d bytes (ts:%u)", ctx, len, timestamp);
      ctx->cmd_cb(RAOP_ARTWORK, body, len, timestamp);
    }
  }

  kd_add(resp, "Audio-Jack-Status", "connected; type=analog");
  kd_add(resp, "CSeq", kd_lookup(headers, "CSeq"));

  if (success) {
    buf = http_send(sock, "RTSP/1.0 200 OK", resp);
  } else {
    buf = http_send(sock, "RTSP/1.0 503 ERROR", NULL);
    closesocket(sock);
  }

  NFREE(body);
  NFREE(buf);
  kd_free(resp);
  kd_free(headers);

  return true;
}

/*----------------------------------------------------------------------------*/
static void cleanup_rtsp(raop_ctx_t *ctx, bool abort) {
  if (ctx->rtp) {
    rtp_end(ctx->rtp);
    ctx->rtp = NULL;
    if (abort) LOG_INFO("[%p]: RTP thread stopped", ctx);
  }

  if (ctx->active_remote.running || ctx->active_remote.thread) {
    ctx->active_remote.running = false;
    if (ctx->active_remote.destroy_mutex) {
      xSemaphoreTake(ctx->active_remote.destroy_mutex, pdMS_TO_TICKS(4000));
      vSemaphoreDelete(ctx->active_remote.destroy_mutex);
      ctx->active_remote.destroy_mutex = NULL;
    }
    if (ctx->active_remote.thread) {
      vTaskDelete(ctx->active_remote.thread);
      ctx->active_remote.thread = NULL;
    }
    memset(&ctx->active_remote, 0, sizeof(ctx->active_remote));
    LOG_DEBUG("[%p]: Remote search thread stopped", ctx);
  }

  NFREE(ctx->rtsp.aeskey);
  NFREE(ctx->rtsp.aesiv);
  NFREE(ctx->rtsp.fmtp);
}

/*----------------------------------------------------------------------------*/
static void search_remote(void *args) {
  raop_ctx_t *ctx = (raop_ctx_t *)args;
  bool found = false;

  LOG_DEBUG("starting DACP remote search");

  while (ctx->active_remote.running && !found) {
    mdns_result_t *results = NULL;
    mdns_result_t *r;
    mdns_ip_addr_t *a;

    if (mdns_query_ptr("_dacp", "_tcp", 3000, 16, &results) != ESP_OK) {
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }

    for (r = results; r && (!r->instance_name || !strcasestr(r->instance_name, ctx->active_remote.DACPid)); r = r->next);
    if (r) {
      for (a = r->addr; a && a->addr.type != IPADDR_TYPE_V4; a = a->next);
      if (a) {
        found = true;
        ctx->active_remote.host.s_addr = a->addr.u_addr.ip4.addr;
        ctx->active_remote.port = r->port;
        LOG_INFO("found DACP remote %s %s:%hu",
                 r->instance_name, inet_ntoa(ctx->active_remote.host), ctx->active_remote.port);
      }
    }

    mdns_query_results_free(results);
    if (!found && ctx->active_remote.running) {
      vTaskDelay(pdMS_TO_TICKS(500));
    }
  }

  if (ctx->active_remote.destroy_mutex) {
    xSemaphoreGive(ctx->active_remote.destroy_mutex);
  }
  vTaskSuspend(NULL);
}

/*----------------------------------------------------------------------------*/
static char *rsa_apply(unsigned char *input, int inlen, int *outlen, int mode) {
  static const char super_secret_key[] =
    "-----BEGIN RSA PRIVATE KEY-----\n"
    "MIIEpQIBAAKCAQEA59dE8qLieItsH1WgjrcFRKj6eUWqi+bGLOX1HL3U3GhC/j0Qg90u3sG/1CUt\n"
    "wC5vOYvfDmFI6oSFXi5ELabWJmT2dKHzBJKa3k9ok+8t9ucRqMd6DZHJ2YCCLlDRKSKv6kDqnw4U\n"
    "wPdpOMXziC/AMj3Z/lUVX1G7WSHCAWKf1zNS1eLvqr+boEjXuBOitnZ/bDzPHrTOZz0Dew0uowxf\n"
    "/+sG+NCK3eQJVxqcaJ/vEHKIVd2M+5qL71yJQ+87X6oV3eaYvt3zWZYD6z5vYTcrtij2VZ9Zmni/\n"
    "UAaHqn9JdsBWLUEpVviYnhimNVvYFZeCXg/IdTQ+x4IRdiXNv5hEewIDAQABAoIBAQDl8Axy9XfW\n"
    "BLmkzkEiqoSwF0PsmVrPzH9KsnwLGH+QZlvjWd8SWYGN7u1507HvhF5N3drJoVU3O14nDY4TFQAa\n"
    "LlJ9VM35AApXaLyY1ERrN7u9ALKd2LUwYhM7Km539O4yUFYikE2nIPscEsA5ltpxOgUGCY7b7ez5\n"
    "NtD6nL1ZKauw7aNXmVAvmJTcuPxWmoktF3gDJKK2wxZuNGcJE0uFQEG4Z3BrWP7yoNuSK3dii2jm\n"
    "lpPHr0O/KnPQtzI3eguhe0TwUem/eYSdyzMyVx/YpwkzwtYL3sR5k0o9rKQLtvLzfAqdBxBurciz\n"
    "aaA/L0HIgAmOit1GJA2saMxTVPNhAoGBAPfgv1oeZxgxmotiCcMXFEQEWflzhWYTsXrhUIuz5jFu\n"
    "a39GLS99ZEErhLdrwj8rDDViRVJ5skOp9zFvlYAHs0xh92ji1E7V/ysnKBfsMrPkk5KSKPrnjndM\n"
    "oPdevWnVkgJ5jxFuNgxkOLMuG9i53B4yMvDTCRiIPMQ++N2iLDaRAoGBAO9v//mU8eVkQaoANf0Z\n"
    "oMjW8CN4xwWA2cSEIHkd9AfFkftuv8oyLDCG3ZAf0vrhrrtkrfa7ef+AUb69DNggq4mHQAYBp7L+\n"
    "k5DKzJrKuO0r+R0YbY9pZD1+/g9dVt91d6LQNepUE/yY2PP5CNoFmjedpLHMOPFdVgqDzDFxU8hL\n"
    "AoGBANDrr7xAJbqBjHVwIzQ4To9pb4BNeqDndk5Qe7fT3+/H1njGaC0/rXE0Qb7q5ySgnsCb3DvA\n"
    "cJyRM9SJ7OKlGt0FMSdJD5KG0XPIpAVNwgpXXH5MDJg09KHeh0kXo+QA6viFBi21y340NonnEfdf\n"
    "54PX4ZGS/Xac1UK+pLkBB+zRAoGAf0AY3H3qKS2lMEI4bzEFoHeK3G895pDaK3TFBVmD7fV0Zhov\n"
    "17fegFPMwOII8MisYm9ZfT2Z0s5Ro3s5rkt+nvLAdfC/PYPKzTLalpGSwomSNYJcB9HNMlmhkGzc\n"
    "1JnLYT4iyUyx6pcZBmCd8bD0iwY/FzcgNDaUmbX9+XDvRA0CgYEAkE7pIPlE71qvfJQgoA9em0gI\n"
    "LAuE4Pu13aKiJnfft7hIjbK+5kyb3TysZvoyDnb3HOKvInK7vXbKuU4ISgxB2bB3HcYzQMGsz1qJ\n"
    "2gG0N5hvJpzwwhbhXqFKA4zaaSrw622wDniAK5MlIE0tIAKKP4yxNGjoD2QYjhBGuhvkWKY=\n"
    "-----END RSA PRIVATE KEY-----";

  mbedtls_pk_context pkctx;
  mbedtls_rsa_context *trsa;
  size_t olen = 0;

  mbedtls_pk_init(&pkctx);
  int ret = mbedtls_pk_parse_key(&pkctx, (const unsigned char *)super_secret_key,
                                 sizeof(super_secret_key), NULL, 0, raop_rng, NULL);
  if (ret != 0) {
    LOG_ERROR("mbedtls_pk_parse_key failed: -0x%04x", -ret);
    mbedtls_pk_free(&pkctx);
    *outlen = 0;
    return NULL;
  }

  uint8_t *outbuf = NULL;
  trsa = mbedtls_pk_rsa(pkctx);
  size_t rsa_len = mbedtls_rsa_get_len(trsa);

  switch (mode) {
    case RSA_MODE_AUTH:
      mbedtls_rsa_set_padding(trsa, MBEDTLS_RSA_PKCS_V15, MBEDTLS_MD_NONE);
      outbuf = malloc(rsa_len);
      if (outbuf) {
        ret = mbedtls_rsa_pkcs1_sign(trsa, raop_rng, NULL, MBEDTLS_MD_NONE,
                                     (unsigned int)inlen, input, outbuf);
        if (ret != 0) LOG_ERROR("mbedtls_rsa_pkcs1_sign failed: -0x%04x", -ret);
        *outlen = (ret == 0) ? (int)rsa_len : 0;
      }
      break;
    case RSA_MODE_KEY:
      mbedtls_rsa_set_padding(trsa, MBEDTLS_RSA_PKCS_V21, MBEDTLS_MD_SHA1);
      outbuf = malloc(rsa_len);
      if (outbuf) {
        ret = mbedtls_rsa_pkcs1_decrypt(trsa, raop_rng, NULL, &olen,
                                        input, outbuf, rsa_len);
        if (ret != 0) LOG_ERROR("mbedtls_rsa_pkcs1_decrypt failed: -0x%04x", -ret);
        *outlen = (ret == 0) ? (int)olen : 0;
      }
      break;
  }

  mbedtls_pk_free(&pkctx);
  return (char *)outbuf;
}

#define DECODE_ERROR 0xffffffff

static const char base64_chars[] =
  "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/*----------------------------------------------------------------------------*/
static int base64_pad(const char *src, char **padded) {
  size_t slen = strlen(src);
  size_t rem = slen % 4;
  size_t pad = rem ? (4 - rem) : 0;
  size_t n = slen + pad;

  *padded = malloc(n + 1);
  if (!*padded) return 0;
  memset(*padded, '=', n);
  memcpy(*padded, src, slen);
  (*padded)[n] = '\0';

  return (int)n;
}

/*----------------------------------------------------------------------------*/
static int pos(char c) {
  const char *p;
  for (p = base64_chars; *p; p++) {
    if (*p == c) return (int)(p - base64_chars);
  }
  return -1;
}

/*----------------------------------------------------------------------------*/
static int base64_encode(const void *data, int size, char **str) {
  char *s, *p;
  int i, c;
  const unsigned char *q;

  p = s = (char *)malloc((size_t)size * 4 / 3 + 4);
  if (p == NULL) return -1;
  q = (const unsigned char *)data;
  for (i = 0; i < size;) {
    c = q[i++];
    c *= 256;
    if (i < size) c += q[i];
    i++;
    c *= 256;
    if (i < size) c += q[i];
    i++;
    p[0] = base64_chars[(c & 0x00fc0000) >> 18];
    p[1] = base64_chars[(c & 0x0003f000) >> 12];
    p[2] = base64_chars[(c & 0x00000fc0) >> 6];
    p[3] = base64_chars[(c & 0x0000003f) >> 0];
    if (i > size) p[3] = '=';
    if (i > size + 1) p[2] = '=';
    p += 4;
  }
  *p = 0;
  *str = s;
  return (int)strlen(s);
}

/*----------------------------------------------------------------------------*/
static unsigned int token_decode(const char *token) {
  int i;
  unsigned int val = 0;
  int marker = 0;
  if (strlen(token) < 4) return DECODE_ERROR;
  for (i = 0; i < 4; i++) {
    val *= 64;
    if (token[i] == '=') {
      marker++;
    } else if (marker > 0) {
      return DECODE_ERROR;
    } else {
      int p = pos(token[i]);
      if (p < 0) return DECODE_ERROR;
      val += (unsigned int)p;
    }
  }
  if (marker > 2) return DECODE_ERROR;
  return ((unsigned int)marker << 24) | val;
}

/*----------------------------------------------------------------------------*/
static int base64_decode(const char *str, void *data) {
  const char *p;
  unsigned char *q = (unsigned char *)data;

  for (p = str; *p && (*p == '=' || strchr(base64_chars, *p)); p += 4) {
    unsigned int val = token_decode(p);
    unsigned int marker = (val >> 24) & 0xff;
    if (val == DECODE_ERROR) return -1;
    *q++ = (val >> 16) & 0xff;
    if (marker < 2) *q++ = (val >> 8) & 0xff;
    if (marker < 1) *q++ = val & 0xff;
  }
  return (int)(q - (unsigned char *)data);
}

/*----------------------------------------------------------------------------*/
static void on_dmap_string(void *ctx, const char *code, const char *name, const char *buf, size_t len) {
  (void)name;
  struct metadata_s *metadata = (struct metadata_s *)ctx;
  if (!strcasecmp(code, "asar")) metadata->artist = strndup(buf, len);
  else if (!strcasecmp(code, "asal")) metadata->album = strndup(buf, len);
  else if (!strcasecmp(code, "minm")) metadata->title = strndup(buf, len);
}
