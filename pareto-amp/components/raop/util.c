/*
 * AirConnect: Chromecast & UPnP to AirPlay (ESP-IDF 5.x port)
 *
 * (c) Philippe 2016-2017, philippe_44@outlook.com
 *
 * This software is released under the MIT License.
 * https://opensource.org/licenses/MIT
 */

#include "platform.h"

#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"

#include <ctype.h>
#include <stdarg.h>

#define RAOP_LOG_TAG "raop-util"
#include "util.h"
#include "log_util.h"

#define INVALID_SOCKET (-1)

static char *ltrim(char *s);
static int read_line(int fd, char *line, int maxlen, int timeout_ms);

/*----------------------------------------------------------------------------*/
u32_t raop_gettime_ms(void) {
  return (u32_t)(esp_timer_get_time() / 1000ULL);
}

/*----------------------------------------------------------------------------*/
void get_mac(u8_t mac[]) {
  if (!mac) return;
  if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) {
    memset(mac, 0, 6);
  }
}

/*----------------------------------------------------------------------------*/
in_addr_t get_localhost(char **name) {
  esp_netif_ip_info_t ip_info = {};
  esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");

  if (netif && esp_netif_get_ip_info(netif, &ip_info) == ESP_OK &&
      ip_info.ip.addr != 0) {
    if (name) {
      const char *hostname = NULL;
      if (esp_netif_get_hostname(netif, &hostname) == ESP_OK && hostname) {
        *name = strdup(hostname);
      }
    }
    return ip_info.ip.addr;
  }

  netif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
  if (netif && esp_netif_get_ip_info(netif, &ip_info) == ESP_OK &&
      ip_info.ip.addr != 0) {
    if (name) {
      const char *hostname = NULL;
      if (esp_netif_get_hostname(netif, &hostname) == ESP_OK && hostname) {
        *name = strdup(hostname);
      }
    }
    return ip_info.ip.addr;
  }

  return INADDR_ANY;
}

/*----------------------------------------------------------------------------*/
int shutdown_socket(int sd) {
  if (sd < 0) return -1;
  shutdown(sd, SHUT_RDWR);
  LOG_DEBUG("closed socket %d", sd);
  return closesocket(sd);
}

/*----------------------------------------------------------------------------*/
int bind_socket(unsigned short *port, int mode) {
  int sock;
  socklen_t len = sizeof(struct sockaddr_in);
  struct sockaddr_in addr;

  if ((sock = socket(AF_INET, mode, 0)) < 0) {
    LOG_ERROR("cannot create socket %d (errno=%d)", sock, errno);
    return sock;
  }

  int one = 1;
  setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

  memset(&addr, 0, sizeof(addr));
  addr.sin_family      = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port        = htons(*port);

  if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
    closesocket(sock);
    LOG_ERROR("cannot bind socket %d (errno=%d)", sock, errno);
    return -1;
  }

  if (!*port) {
    getsockname(sock, (struct sockaddr *)&addr, &len);
    *port = ntohs(addr.sin_port);
  }

  LOG_DEBUG("socket binding %d on port %d", sock, *port);
  return sock;
}

/*----------------------------------------------------------------------------*/
char *strextract(char *s1, const char *beg, const char *end) {
  char *p1, *p2, *res;

  p1 = strcasestr(s1, beg);
  if (!p1) return NULL;

  p1 += strlen(beg);
  p2 = strcasestr(p1, end);
  if (!p2) return strdup(p1);

  res = malloc(p2 - p1 + 1);
  if (!res) return NULL;
  memcpy(res, p1, p2 - p1);
  res[p2 - p1] = '\0';

  return res;
}

/*----------------------------------------------------------------------------*/
static char *ltrim(char *s) {
  while (isspace((unsigned char)*s)) s++;
  return s;
}

/*----------------------------------------------------------------------------*/
bool http_parse(int sock, char *method, key_data_t *rkd, int rkd_cap, char **body, int *len) {
  char line[256], *dp;
  int i, timeout = 100;

  rkd[0].key = NULL;
  *body = NULL;
  *len = 0;

  if ((i = read_line(sock, line, sizeof(line), timeout)) <= 0) {
    if (i < 0) {
      LOG_ERROR("cannot read method");
    }
    return false;
  }

  if (sscanf(line, "%15s", method) != 1) {
    LOG_ERROR("missing method");
    return false;
  }

  i = 0;
  while (read_line(sock, line, sizeof(line), timeout) > 0) {
    LOG_SDEBUG("sock: %d, received %s", sock, line);

    if (i > 0 && rkd[i - 1].key && (line[0] == ' ' || line[0] == '\t')) {
      size_t j = 0;
      while (line[j] == ' ' || line[j] == '\t') j++;
      char *grown = realloc(rkd[i - 1].data, strlen(rkd[i - 1].data) + strlen(line + j) + 1);
      if (grown) {
        rkd[i - 1].data = grown;
        strcat(rkd[i - 1].data, line + j);
      }
      continue;
    }

    dp = strstr(line, ":");
    if (!dp) {
      LOG_ERROR("Request failed, bad header");
      kd_free(rkd);
      return false;
    }

    *dp = 0;
    if (i + 1 < rkd_cap) {
      rkd[i].key = strdup(line);
      rkd[i].data = strdup(ltrim(dp + 1));
      if (!strcasecmp(rkd[i].key, "Content-Length")) *len = atoi(rkd[i].data);
      i++;
      rkd[i].key = NULL;
    } else if (!strcasecmp(line, "Content-Length")) {
      *len = atoi(ltrim(dp + 1));
    }
  }

  if (*len > 0) {
    int size = 0;
    *body = malloc((size_t)*len + 1);
    if (!*body) {
      LOG_ERROR("content length OOM (%d bytes)", *len);
      return false;
    }
    while (size < *len) {
      int bytes = recv(sock, *body + size, *len - size, 0);
      if (bytes <= 0) break;
      size += bytes;
    }
    (*body)[size] = '\0';
    if (size != *len) {
      LOG_ERROR("content length receive error %d %d", *len, size);
    }
  }

  return true;
}

/*----------------------------------------------------------------------------*/
static int read_line(int fd, char *line, int maxlen, int timeout_ms) {
  int i, rval;
  int count = 0;
  char ch;

  *line = 0;
  for (i = 0; i < maxlen; i++) {
    fd_set rfds;
    struct timeval tv;
    FD_ZERO(&rfds);
    FD_SET(fd, &rfds);
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;

    int sel = select(fd + 1, &rfds, NULL, NULL, &tv);
    if (sel > 0) {
      rval = recv(fd, &ch, 1, 0);
    } else if (sel == 0) {
      return 0;
    } else {
      if (errno == EINTR) continue;
      return -1;
    }

    if (rval == -1) {
      if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
      LOG_ERROR("fd: %d read error: %s", fd, strerror(errno));
      return -1;
    }

    if (rval == 0) {
      LOG_INFO("disconnected on the other end %d", fd);
      return 0;
    }

    if (ch == '\n') {
      *line = 0;
      return count;
    }

    if (ch == '\r') continue;

    *line++ = ch;
    count++;
    if (count >= maxlen - 1) break;
  }

  *line = 0;
  return count;
}

/*----------------------------------------------------------------------------*/
char *http_send(int sock, const char *method, key_data_t *rkd) {
  int sent, len;
  char *resp = kd_dump(rkd);
  if (!resp) return NULL;

  size_t cap = strlen(method) + 2 + strlen(resp) + 2 + 1;
  char *data = malloc(cap);
  if (!data) {
    free(resp);
    return NULL;
  }

  len = sprintf(data, "%s\r\n%s\r\n", method, resp);
  NFREE(resp);

  sent = send(sock, data, (size_t)len, 0);
  if (sent != len) {
    LOG_ERROR("HTTP send() error: sent=%d len=%d", sent, len);
    NFREE(data);
  }

  return data;
}

/*----------------------------------------------------------------------------*/
char *kd_lookup(key_data_t *kd, const char *key) {
  int i = 0;
  while (kd && kd[i].key) {
    if (!strcasecmp(kd[i].key, key)) return kd[i].data;
    i++;
  }
  return NULL;
}

/*----------------------------------------------------------------------------*/
bool kd_add(key_data_t *kd, const char *key, const char *data) {
  if (!kd || !key || !data) return false;
  int i = 0;
  while (kd[i].key) i++;

  kd[i].key = strdup(key);
  kd[i].data = strdup(data);
  kd[i + 1].key = NULL;
  return true;
}

/*----------------------------------------------------------------------------*/
void kd_free(key_data_t *kd) {
  int i = 0;
  while (kd && kd[i].key) {
    free(kd[i].key);
    if (kd[i].data) free(kd[i].data);
    i++;
  }
  if (kd) kd[0].key = NULL;
}

/*----------------------------------------------------------------------------*/
char *kd_dump(key_data_t *kd) {
  int i = 0;
  int pos = 0, size = 0;
  char *str = NULL;

  if (!kd || !kd[0].key) return strdup("\r\n");

  while (kd[i].key) {
    char *buf = NULL;
    int len = asprintf(&buf, "%s: %s\r\n", kd[i].key, kd[i].data ? kd[i].data : "");
    if (len < 0 || !buf) {
      free(str);
      return NULL;
    }

    while (pos + len >= size) {
      char *p = realloc(str, (size_t)size + 1024);
      size += 1024;
      if (!p) {
        free(buf);
        free(str);
        return NULL;
      }
      str = p;
    }

    memcpy(str + pos, buf, (size_t)len);
    pos += len;
    free(buf);
    i++;
  }

  if (str) str[pos] = '\0';
  return str;
}

/*----------------------------------------------------------------------------*/
void free_metadata(struct metadata_s *metadata) {
  if (!metadata) return;
  NFREE(metadata->artist);
  NFREE(metadata->album);
  NFREE(metadata->title);
  NFREE(metadata->genre);
  NFREE(metadata->path);
  NFREE(metadata->artwork);
  NFREE(metadata->remote_title);
}
