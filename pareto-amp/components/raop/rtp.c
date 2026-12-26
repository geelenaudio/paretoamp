/*
 * HairTunes - RAOP packet handler and slave-clocked replay engine (ESP-IDF 5.x port)
 * Copyright (c) James Laird 2011
 * Modularisation: philippe_44@outlook.com, 2019
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <sys/types.h>
#include <pthread.h>
#include <math.h>
#include <errno.h>
#include <sys/stat.h>
#include <stdint.h>
#include <fcntl.h>
#include <assert.h>

#include "platform.h"
#include "rtp.h"
#include "raop_sink.h"
#define RAOP_LOG_TAG "raop-rtp"
#include "log_util.h"
#include "util.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "mbedtls/version.h"
#include "mbedtls/aes.h"
#include "alac_wrapper.h"

#define NTP2MS(ntp) ((((ntp) >> 10) * 1000L) >> 22)
#define MS2NTP(ms) (((((u64_t) (ms)) << 22) / 1000) << 10)
#define NTP2TS(ntp, rate) ((((ntp) >> 16) * (rate)) >> 16)
#define TS2NTP(ts, rate)  (((((u64_t) (ts)) << 16) / (rate)) << 16)
#define MS2TS(ms, rate) ((((u64_t) (ms)) * (rate)) / 1000)
#define TS2MS(ts, rate) NTP2MS(TS2NTP(ts,rate))

#define BUFFER_FRAMES_MAX ((RAOP_SAMPLE_RATE * 10) / 352)
#define BUFFER_FRAMES_MIN ((150 * RAOP_SAMPLE_RATE * 2) / (352 * 100))
#define MAX_PACKET        1408
#define MIN_LATENCY       11025
#define MAX_LATENCY       ((120 * RAOP_SAMPLE_RATE * 2) / 100)

#define RTP_STACK_SIZE    (6 * 1024)

#define RTP_SYNC (0x01)
#define NTP_SYNC (0x02)

#define RESEND_TO 250

enum { DATA = 0, CONTROL, TIMING };

static const u8_t silence_frame[MAX_PACKET] = {0};
static uint32_t buffer_frames = BUFFER_FRAMES_MIN;

typedef u16_t seq_t;
typedef struct __attribute__((__packed__)) audio_buffer_entry {
  u32_t rtptime, last_resend;
  s16_t *data;
  u16_t len;
  u8_t ready;
  u8_t allocated;
  u8_t missed;
} abuf_t;

typedef struct rtp_s {
  volatile bool running;
  unsigned char aesiv[16];
  mbedtls_aes_context aes;
  bool decrypt;
  u8_t *decrypt_buf;
  u32_t frame_size, frame_duration;
  u32_t in_frames, out_frames;
  struct in_addr host;
  struct sockaddr_in rtp_host;
  struct {
    unsigned short rport, lport;
    int sock;
  } rtp_sockets[3];
  struct timing_s {
    u64_t local, remote;
  } timing;
  struct {
    u32_t rtp, time;
    u8_t status;
  } synchro;
  int latency;
  u32_t resent_req, resent_rec;
  u32_t silent_frames;
  u32_t discarded;
  abuf_t audio_buffer[BUFFER_FRAMES_MAX];
  seq_t ab_read, ab_write;
  pthread_mutex_t ab_mutex;
  TaskHandle_t thread, joiner;

  struct alac_codec_s *alac_codec;
  int first_seqno;
  enum { RTP_WAIT, RTP_STREAM, RTP_PLAY } state;
  int stalled;
  raop_data_cb_t data_cb;
  raop_cmd_cb_t cmd_cb;
} rtp_t;

#define BUFIDX(seqno) ((seq_t)(seqno) % buffer_frames)
static void buffer_alloc(abuf_t *audio_buffer, int size, uint8_t *buf, size_t buf_size);
static void buffer_release(abuf_t *audio_buffer);
static void buffer_reset(abuf_t *audio_buffer);
static void buffer_push_packet(rtp_t *ctx);
static bool rtp_request_resend(rtp_t *ctx, seq_t first, seq_t last);
static bool rtp_request_timing(rtp_t *ctx);
static int seq_order(seq_t a, seq_t b);
static void rtp_thread_func(void *arg);

/*---------------------------------------------------------------------------*/
static struct alac_codec_s *alac_init(const int fmtp[12]) {
  struct alac_codec_s *alac;
  unsigned sample_rate, block_size;
  unsigned char sample_size, channels;
  struct {
    uint32_t frameLength;
    uint8_t compatibleVersion;
    uint8_t bitDepth;
    uint8_t pb;
    uint8_t mb;
    uint8_t kb;
    uint8_t numChannels;
    uint16_t maxRun;
    uint32_t maxFrameBytes;
    uint32_t avgBitRate;
    uint32_t sampleRate;
  } config;

  config.frameLength = htonl(fmtp[1]);
  config.compatibleVersion = (uint8_t)fmtp[2];
  config.bitDepth = (uint8_t)fmtp[3];
  config.pb = (uint8_t)fmtp[4];
  config.mb = (uint8_t)fmtp[5];
  config.kb = (uint8_t)fmtp[6];
  config.numChannels = (uint8_t)fmtp[7];
  config.maxRun = htons((uint16_t)fmtp[8]);
  config.maxFrameBytes = htonl(fmtp[9]);
  config.avgBitRate = htonl(fmtp[10]);
  config.sampleRate = htonl(fmtp[11]);

  alac = alac_create_decoder(sizeof(config), (unsigned char *)&config,
                             &sample_size, &sample_rate, &channels, &block_size);
  if (!alac) {
    LOG_ERROR("cannot create alac codec");
    return NULL;
  }

  return alac;
}

/*---------------------------------------------------------------------------*/
rtp_resp_t rtp_init(struct in_addr host, int latency, char *aeskey, char *aesiv, char *fmtpstr,
                    short unsigned pCtrlPort, short unsigned pTimingPort,
                    uint8_t *buffer, size_t size,
                    raop_cmd_cb_t cmd_cb, raop_data_cb_t data_cb) {
  int i = 0;
  char *arg;
  int fmtp[12];
  bool rc = true;
  rtp_t *ctx = (rtp_t *)heap_caps_calloc(1, sizeof(rtp_t), MALLOC_CAP_SPIRAM);
  if (!ctx) ctx = (rtp_t *)calloc(1, sizeof(rtp_t));
  rtp_resp_t resp = {0, 0, 0, NULL};

  if (!ctx) return resp;

  ctx->host = host;
  ctx->decrypt = false;
  ctx->cmd_cb = cmd_cb;
  ctx->data_cb = data_cb;
  ctx->rtp_host.sin_family = AF_INET;
  ctx->rtp_host.sin_addr.s_addr = INADDR_ANY;
  pthread_mutex_init(&ctx->ab_mutex, 0);
  ctx->first_seqno = -1;
  ctx->latency = latency;
  ctx->ab_read = ctx->ab_write;
  mbedtls_aes_init(&ctx->aes);

  ctx->rtp_sockets[CONTROL].rport = pCtrlPort;
  ctx->rtp_sockets[TIMING].rport = pTimingPort;

  if (aesiv && aeskey) {
    memcpy(ctx->aesiv, aesiv, 16);
    mbedtls_aes_setkey_dec(&ctx->aes, (unsigned char *)aeskey, 128);
    ctx->decrypt = true;
    ctx->decrypt_buf = (u8_t *)heap_caps_malloc(MAX_PACKET, MALLOC_CAP_SPIRAM);
    if (!ctx->decrypt_buf) ctx->decrypt_buf = (u8_t *)malloc(MAX_PACKET);
    rc &= ctx->decrypt_buf != NULL;
  }

  LOG_INFO("rtp_init fmtpstr=\"%s\"", fmtpstr ? fmtpstr : "<null>");
  memset(fmtp, 0, sizeof(fmtp));
  char *fmtp_dup = fmtpstr ? strdup(fmtpstr) : NULL;
  char *fmtp_cur = fmtp_dup;
  while (fmtp_cur && i < 12 && (arg = strsep(&fmtp_cur, " \t")) != NULL) {
    if (*arg) fmtp[i++] = atoi(arg);
  }
  free(fmtp_dup);

  LOG_INFO("rtp_init fmtp[%d]: %d %d %d %d %d %d %d %d %d %d %d %d", i,
           fmtp[0], fmtp[1], fmtp[2], fmtp[3], fmtp[4], fmtp[5],
           fmtp[6], fmtp[7], fmtp[8], fmtp[9], fmtp[10], fmtp[11]);

  ctx->frame_size = fmtp[1] ? (u32_t)fmtp[1] : 352;
  ctx->frame_duration = (ctx->frame_size * 1000) / RAOP_SAMPLE_RATE;

  ctx->alac_codec = alac_init(fmtp);
  rc &= ctx->alac_codec != NULL;

  buffer_alloc(ctx->audio_buffer, (int)(ctx->frame_size * 4), buffer, size);

  for (i = 0; i < 3; i++) {
    ctx->rtp_sockets[i].sock = bind_socket(&ctx->rtp_sockets[i].lport, SOCK_DGRAM);
    rc &= ctx->rtp_sockets[i].sock >= 0;
  }
  if (ctx->rtp_sockets[DATA].sock >= 0) {
    int rcvbuf = 64 * 1024;
    setsockopt(ctx->rtp_sockets[DATA].sock, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
  }

  resp.cport = ctx->rtp_sockets[CONTROL].lport;
  resp.tport = ctx->rtp_sockets[TIMING].lport;
  resp.aport = ctx->rtp_sockets[DATA].lport;

  ctx->running = true;

  if (xTaskCreatePinnedToCore((TaskFunction_t)rtp_thread_func, "raop-rtp",
                              RTP_STACK_SIZE, ctx, 5, &ctx->thread, 1) != pdPASS) {
    rc = false;
  }

  if (!rc) {
    LOG_ERROR("[%p]: cannot start RTP", ctx);
    rtp_end(ctx);
    ctx = NULL;
  }

  resp.ctx = ctx;
  return resp;
}

/*---------------------------------------------------------------------------*/
void rtp_end(rtp_t *ctx) {
  int i;

  if (!ctx) return;

  if (ctx->running && ctx->thread) {
    ctx->joiner = xTaskGetCurrentTaskHandle();
    ctx->running = false;
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
    vTaskDelete(ctx->thread);
    ctx->thread = NULL;
  }

  for (i = 0; i < 3; i++) {
    if (ctx->rtp_sockets[i].sock >= 0) {
      closesocket(ctx->rtp_sockets[i].sock);
      ctx->rtp_sockets[i].sock = -1;
    }
  }

  if (ctx->alac_codec) alac_delete_decoder(ctx->alac_codec);
  if (ctx->decrypt_buf) heap_caps_free(ctx->decrypt_buf);
  mbedtls_aes_free(&ctx->aes);

  pthread_mutex_destroy(&ctx->ab_mutex);
  buffer_release(ctx->audio_buffer);

  heap_caps_free(ctx);
}

/*---------------------------------------------------------------------------*/
bool rtp_flush(rtp_t *ctx, unsigned short seqno, unsigned int rtptime, bool exit_locked) {
  pthread_mutex_lock(&ctx->ab_mutex);

  ctx->first_seqno = seqno;
  bool flushed = false;

  if (ctx->state == RTP_PLAY) {
    buffer_reset(ctx->audio_buffer);
    ctx->state = RTP_WAIT;
    flushed = true;
    LOG_INFO("[%p]: FLUSH packets below %hu - %u", ctx, seqno, rtptime);
  }

  if (!exit_locked || !flushed) pthread_mutex_unlock(&ctx->ab_mutex);
  return flushed;
}

/*---------------------------------------------------------------------------*/
void rtp_flush_release(rtp_t *ctx) {
  pthread_mutex_unlock(&ctx->ab_mutex);
}

/*---------------------------------------------------------------------------*/
void rtp_record(rtp_t *ctx, unsigned short seqno, unsigned rtptime) {
  ctx->first_seqno = (seqno || rtptime) ? seqno : -1;
  ctx->state = RTP_WAIT;
  LOG_INFO("[%p]: record %hu - %u", ctx, seqno, rtptime);
}

/*---------------------------------------------------------------------------*/
static void buffer_alloc(abuf_t *audio_buffer, int size, uint8_t *buf, size_t buf_size) {
  for (buffer_frames = 0; buf && buf_size >= (size_t)size && buffer_frames < BUFFER_FRAMES_MAX; buffer_frames++) {
    audio_buffer[buffer_frames].data = (s16_t *)buf;
    audio_buffer[buffer_frames].allocated = 0;
    audio_buffer[buffer_frames].ready = 0;
    buf += size;
    buf_size -= (size_t)size;
  }

  LOG_INFO("allocated %lu buffers (min=%lu) from buffer of %zu bytes",
           (unsigned long)buffer_frames, (unsigned long)BUFFER_FRAMES_MIN,
           buf_size + (size_t)buffer_frames * (size_t)size);

  for (; buffer_frames < BUFFER_FRAMES_MIN; buffer_frames++) {
    audio_buffer[buffer_frames].data = (s16_t *)heap_caps_malloc((size_t)size, MALLOC_CAP_SPIRAM);
    if (!audio_buffer[buffer_frames].data) {
      audio_buffer[buffer_frames].data = (s16_t *)malloc((size_t)size);
    }
    audio_buffer[buffer_frames].allocated = 1;
    audio_buffer[buffer_frames].ready = 0;
  }
}

/*---------------------------------------------------------------------------*/
static void buffer_release(abuf_t *audio_buffer) {
  for (uint32_t i = 0; i < buffer_frames; i++) {
    if (audio_buffer[i].allocated && audio_buffer[i].data) {
      heap_caps_free(audio_buffer[i].data);
      audio_buffer[i].data = NULL;
    }
  }
}

/*---------------------------------------------------------------------------*/
static void buffer_reset(abuf_t *audio_buffer) {
  for (uint32_t i = 0; i < buffer_frames; i++) {
    audio_buffer[i].ready = 0;
  }
}

/*---------------------------------------------------------------------------*/
static int seq_order(seq_t a, seq_t b) {
  s16_t d = (s16_t)(b - a);
  return d > 0;
}

/*---------------------------------------------------------------------------*/
static u16_t alac_decode(rtp_t *ctx, s16_t *dest, char *buf, int len) {
  unsigned char iv[16];
  int aeslen;
  unsigned int frames = 0;
  if (len <= 0 || len > MAX_PACKET || !dest) return 0;

  if (ctx->decrypt) {
    aeslen = len & ~0xf;
    memcpy(iv, ctx->aesiv, sizeof(iv));
    mbedtls_aes_crypt_cbc(&ctx->aes, MBEDTLS_AES_DECRYPT, (size_t)aeslen, iv,
                          (unsigned char *)buf, ctx->decrypt_buf);
    memcpy(ctx->decrypt_buf + aeslen, buf + aeslen, (size_t)(len - aeslen));
    if (!alac_to_pcm(ctx->alac_codec, (unsigned char *)ctx->decrypt_buf, (size_t)len,
                     (unsigned char *)dest, 2, &frames)) {
      return 0;
    }
  } else {
    if (!alac_to_pcm(ctx->alac_codec, (unsigned char *)buf, (size_t)len,
                     (unsigned char *)dest, 2, &frames)) {
      return 0;
    }
  }

  return (u16_t)(frames * 4);
}

/*---------------------------------------------------------------------------*/
static void buffer_put_packet(rtp_t *ctx, seq_t seqno, unsigned rtptime, bool first, char *data, int len) {
  (void)first;
  abuf_t *abuf = NULL;

  pthread_mutex_lock(&ctx->ab_mutex);

  if (ctx->first_seqno != -1 && seq_order(seqno, (seq_t)ctx->first_seqno)) {
    pthread_mutex_unlock(&ctx->ab_mutex);
    return;
  }

  if (ctx->state == RTP_WAIT) {
    if (ctx->first_seqno == -1 || seqno == ctx->first_seqno) {
      ctx->ab_write = (seq_t)(seqno - 1);
      ctx->ab_read = seqno;
      ctx->state = (ctx->first_seqno == -1) ? RTP_STREAM : RTP_PLAY;
      ctx->first_seqno = -1;
    }
  } else if (ctx->state == RTP_STREAM && ctx->first_seqno != -1) {
    ctx->ab_read = (seq_t)ctx->first_seqno;
    ctx->first_seqno = -1;
    ctx->state = RTP_PLAY;
  }

  if (seq_order(ctx->ab_write, seqno)) {
    abuf = ctx->audio_buffer + BUFIDX(seqno);

    if (seqno == (seq_t)(ctx->ab_write + 1)) {
      LOG_SDEBUG("[%p]: packet in order seqno:%hu rtptime:%u (W:%hu R:%hu)",
                 ctx, seqno, rtptime, ctx->ab_write, ctx->ab_read);
    } else if (ctx->state != RTP_WAIT) {
      u32_t now = gettime_ms();
      for (seq_t i = (seq_t)(ctx->ab_write + 1); seq_order(i, seqno); i++) {
        ctx->audio_buffer[BUFIDX(i)].rtptime = rtptime - (u32_t)(seqno - i) * ctx->frame_size;
        ctx->audio_buffer[BUFIDX(i)].last_resend = now;
      }
      LOG_DEBUG("[%p]: packet newer seqno:%hu rtptime:%u (W:%hu R:%hu)",
                ctx, seqno, rtptime, ctx->ab_write, ctx->ab_read);
    }

    ctx->ab_write = seqno;
  } else if (seq_order(ctx->ab_read, (seq_t)(seqno + 1))) {
    abuf = ctx->audio_buffer + BUFIDX(seqno);
    ctx->resent_rec++;
    LOG_DEBUG("[%p]: packet recovered seqno:%hu rtptime:%u (W:%hu R:%hu)",
              ctx, seqno, rtptime, ctx->ab_write, ctx->ab_read);
  } else {
    abuf = ctx->audio_buffer + BUFIDX(seqno);
    if (abuf->missed) {
      LOG_INFO("[%p]: packet too late seqno:%hu rtptime:%u (W:%hu R:%hu)",
               ctx, seqno, rtptime, ctx->ab_write, ctx->ab_read);
    }
    abuf = NULL;
  }

  if (ctx->in_frames++ > 1000) {
    LOG_INFO("[%p]: fill [level:%hu rec:%lu] [W:%hu R:%hu]",
             ctx, (u16_t)(ctx->ab_write - ctx->ab_read), (unsigned long)ctx->resent_rec,
             ctx->ab_write, ctx->ab_read);
    ctx->in_frames = 0;
  }

  if (abuf) {
    abuf->len = alac_decode(ctx, abuf->data, data, len);
    abuf->ready = abuf->len ? 1 : 0;
    abuf->missed = 0;
    abuf->rtptime = rtptime;
    buffer_push_packet(ctx);
  }

  pthread_mutex_unlock(&ctx->ab_mutex);
}

/*---------------------------------------------------------------------------*/
static void buffer_push_packet(rtp_t *ctx) {
  abuf_t *curframe = NULL;
  u32_t now = 0, playtime = 0;
  u32_t hold = max((ctx->latency * 1000) / (8 * RAOP_SAMPLE_RATE), 100);

  if (ctx->state != RTP_PLAY || ctx->synchro.status != (RTP_SYNC | NTP_SYNC)) return;

  do {
    now = gettime_ms();
    curframe = ctx->audio_buffer + BUFIDX(ctx->ab_read);
    playtime = ctx->synchro.time +
               ((curframe->rtptime - ctx->synchro.rtp) * 10) / (RAOP_SAMPLE_RATE / 100);

    if ((int32_t)(now - playtime) > 0) {
      LOG_DEBUG("[%p]: discarded frame now:%lu missed by:%ld (W:%hu R:%hu)",
                ctx, (unsigned long)now, (long)(now - playtime), ctx->ab_write, ctx->ab_read);
      ctx->discarded++;
      curframe->ready = 0;
    } else if ((playtime - now) <= hold) {
      if (curframe->ready) {
        ctx->data_cb((const uint8_t *)curframe->data, curframe->len, playtime);
        curframe->ready = 0;
      } else {
        LOG_DEBUG("[%p]: created zero frame (W:%hu R:%hu)", ctx, ctx->ab_write, ctx->ab_read);
        ctx->data_cb(silence_frame, ctx->frame_size * 4, playtime);
        ctx->silent_frames++;
        curframe->missed = 1;
      }
    } else if (curframe->ready) {
      ctx->data_cb((const uint8_t *)curframe->data, curframe->len, playtime);
      curframe->ready = 0;
    } else {
      break;
    }

    ctx->ab_read++;
    ctx->out_frames++;
  } while (seq_order(ctx->ab_read, ctx->ab_write));

  if (ctx->out_frames > 1000) {
    LOG_INFO("[%p]: drain [level:%hd head:%ld ms] [W:%hu R:%hu] [req:%lu sil:%lu dis:%lu]",
             ctx, (s16_t)(ctx->ab_write - ctx->ab_read), (long)(playtime - now),
             ctx->ab_write, ctx->ab_read, (unsigned long)ctx->resent_req,
             (unsigned long)ctx->silent_frames, (unsigned long)ctx->discarded);
    ctx->out_frames = 0;
  }

  for (int step = max((int)(ctx->ab_write - ctx->ab_read + 1) / 32, 1), i = 0, first = 0;
       seq_order((seq_t)(ctx->ab_read + i), ctx->ab_write); i += step) {
    abuf_t *frame = ctx->audio_buffer + BUFIDX(ctx->ab_read + i);

    if (first && (frame->ready || now - frame->last_resend <= RESEND_TO)) {
      if (!rtp_request_resend(ctx, (seq_t)first, (seq_t)(ctx->ab_read + i - 1))) break;
      first = 0;
      i += step - 1;
    } else if (!frame->ready && now - frame->last_resend > RESEND_TO) {
      if (!first) first = (seq_t)(ctx->ab_read + i);
      frame->last_resend = now;
    }
  }
}

/*---------------------------------------------------------------------------*/
static void rtp_thread_func(void *arg) {
  fd_set fds;
  int i, sock = -1;
  int count = 0;
  bool ntp_sent = false;
  char *packet = malloc(MAX_PACKET);
  rtp_t *ctx = (rtp_t *)arg;

  for (i = 0; i < 3; i++) {
    if (ctx->rtp_sockets[i].sock > sock) sock = ctx->rtp_sockets[i].sock;
    ntp_sent = rtp_request_timing(ctx);
  }

  while (ctx->running && packet) {
    ssize_t plen;
    char type;
    socklen_t rtp_client_len = sizeof(struct sockaddr_in);
    int idx = 0;
    char *pktp = packet;
    struct timeval timeout = {0, 100 * 1000};

    FD_ZERO(&fds);
    for (i = 0; i < 3; i++) { FD_SET(ctx->rtp_sockets[i].sock, &fds); }

    if (select(sock + 1, &fds, NULL, NULL, &timeout) <= 0) {
      if (ctx->stalled++ == 30 * 10) ctx->cmd_cb(RAOP_STALLED);
      continue;
    }

    for (i = 0; i < 3; i++) {
      if (FD_ISSET(ctx->rtp_sockets[i].sock, &fds)) {
        idx = i;
        break;
      }
    }

    plen = recvfrom(ctx->rtp_sockets[idx].sock, packet, MAX_PACKET, MSG_DONTWAIT,
                    (struct sockaddr *)&ctx->rtp_host, &rtp_client_len);

    if (!ntp_sent) {
      ntp_sent = rtp_request_timing(ctx);
    }

    if (plen <= 0) continue;
    if (plen > MAX_PACKET) plen = MAX_PACKET;
    ctx->stalled = 0;

    type = packet[1] & ~0x80;
    pktp = packet;

    switch (type) {
      case 0x56:
        if (plen <= 4) break;
        pktp += 4;
        plen -= 4;
        /* fall through */

      case 0x60: {
        if (plen < 12 + 16) break;
        seq_t seqno = ntohs(*(u16_t *)(pktp + 2));
        unsigned rtptime = ntohl(*(u32_t *)(pktp + 4));

        pktp += 12;
        plen -= 12;

        if ((packet[1] & 0x80) && (type != 0x56)) {
          LOG_INFO("[%p]: 1st audio packet received", ctx);
        }

        buffer_put_packet(ctx, seqno, rtptime, (packet[1] & 0x80) != 0, pktp, (int)plen);
        break;
      }

      case 0x54: {
        if (plen < 20) break;
        u32_t rtp_now_latency = ntohl(*(u32_t *)(pktp + 4));
        u64_t remote = (((u64_t)ntohl(*(u32_t *)(pktp + 8))) << 32) + ntohl(*(u32_t *)(pktp + 12));
        u32_t rtp_now = ntohl(*(u32_t *)(pktp + 16));
        u16_t flags = ntohs(*(u16_t *)(pktp + 2));
        u32_t remote_gap = (u32_t)NTP2MS(remote - ctx->timing.remote);

        if (!count-- || !(ctx->synchro.status & NTP_SYNC)) {
          rtp_request_timing(ctx);
          count = 3;
        }

        if (remote_gap > 10000) {
          LOG_WARN("discarding remote timing information %lu", (unsigned long)remote_gap);
          break;
        }

        pthread_mutex_lock(&ctx->ab_mutex);

        ctx->latency = (int)(rtp_now - rtp_now_latency);
        if (flags == 7 || flags == 4) ctx->latency += 11025;
        if (ctx->latency < MIN_LATENCY) ctx->latency = MIN_LATENCY;
        else if (ctx->latency > MAX_LATENCY) ctx->latency = MAX_LATENCY;
        ctx->synchro.rtp = rtp_now - (u32_t)ctx->latency;
        ctx->synchro.time = (u32_t)ctx->timing.local + remote_gap;
        ctx->synchro.status |= RTP_SYNC;

        if (packet[0] & 0x10) {
          LOG_INFO("[%p]: 1st sync packet received (latency=%d)", ctx, ctx->latency);
        }

        pthread_mutex_unlock(&ctx->ab_mutex);

        if ((ctx->synchro.status & RTP_SYNC) && (ctx->synchro.status & NTP_SYNC)) {
          ctx->cmd_cb(RAOP_TIMING);
        }
        break;
      }

      case 0x53: {
        if (plen < 24) break;
        u32_t reference = ntohl(*(u32_t *)(pktp + 12));
        u64_t remote = (((u64_t)ntohl(*(u32_t *)(pktp + 16))) << 32) + ntohl(*(u32_t *)(pktp + 20));
        u32_t roundtrip = gettime_ms() - reference;

        if (roundtrip > 100) {
          if (!(ctx->synchro.status & NTP_SYNC)) rtp_request_timing(ctx);
          LOG_WARN("[%p]: discarding NTP roundtrip of %lu ms", ctx, (unsigned long)roundtrip);
          break;
        }

        ctx->timing.remote = remote;
        ctx->timing.local = reference;
        ctx->synchro.status |= NTP_SYNC;

        LOG_DEBUG("[%p]: Timing references local:%llu remote:%llx",
                  ctx, ctx->timing.local, ctx->timing.remote);
        break;
      }

      default:
        LOG_DEBUG("Unknown RTP/RTCP packet type 0x%02x", (unsigned)(unsigned char)type);
        break;
    }
  }

  free(packet);
  LOG_INFO("[%p]: RTP thread terminating", ctx);

  if (ctx->joiner) xTaskNotifyGive(ctx->joiner);
  vTaskSuspend(NULL);
}

/*---------------------------------------------------------------------------*/
static bool rtp_request_timing(rtp_t *ctx) {
  unsigned char req[32];
  u32_t now = gettime_ms();
  struct sockaddr_in host;

  memset(req, 0, sizeof(req));
  req[0] = 0x80;
  req[1] = 0x52 | 0x80;
  *(u16_t *)(req + 2) = htons(7);
  *(u32_t *)(req + 28) = htonl(now);

  if (ctx->host.s_addr != INADDR_ANY) {
    host.sin_family = AF_INET;
    host.sin_addr = ctx->host;
  } else {
    host = ctx->rtp_host;
  }

  if (host.sin_addr.s_addr == INADDR_ANY) return false;
  host.sin_port = htons(ctx->rtp_sockets[TIMING].rport);

  if (sizeof(req) != sendto(ctx->rtp_sockets[TIMING].sock, req, sizeof(req), MSG_DONTWAIT,
                            (struct sockaddr *)&host, sizeof(host))) {
    LOG_WARN("[%p]: timing SENDTO failed (%s)", ctx, strerror(errno));
  }

  return true;
}

/*---------------------------------------------------------------------------*/
static bool rtp_request_resend(rtp_t *ctx, seq_t first, seq_t last) {
  unsigned char req[8];

  if (seq_order(last, first) || (seq_t)(last - first) > buffer_frames / 2) return false;

  ctx->resent_req += (seq_t)(last - first) + 1;
  LOG_DEBUG("resend request [W:%hu R:%hu first=%hu last=%hu]",
            ctx->ab_write, ctx->ab_read, first, last);

  req[0] = 0x80;
  req[1] = 0x55 | 0x80;
  *(u16_t *)(req + 2) = htons(1);
  *(u16_t *)(req + 4) = htons(first);
  *(u16_t *)(req + 6) = htons((u16_t)(last - first + 1));

  ctx->rtp_host.sin_port = htons(ctx->rtp_sockets[CONTROL].rport);

  if (sizeof(req) != sendto(ctx->rtp_sockets[CONTROL].sock, req, sizeof(req), MSG_DONTWAIT,
                            (struct sockaddr *)&ctx->rtp_host, sizeof(ctx->rtp_host))) {
    LOG_WARN("[%p]: resend SENDTO failed (%s)", ctx, strerror(errno));
    return false;
  }

  return true;
}
