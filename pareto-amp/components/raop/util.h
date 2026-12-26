/*
 *  Misc utilities (ESP-IDF 5.x port)
 *
 *  (c) Philippe 2016-2017, philippe_44@outlook.com
 *
 *  This software is released under the MIT License.
 *  https://opensource.org/licenses/MIT
 */

#ifndef __UTIL_H
#define __UTIL_H

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "platform.h"
#include "freertos/FreeRTOS.h"
#include "freertos/timers.h"

#define NFREE(p) do { if (p) { free(p); (p) = NULL; } } while (0)

typedef struct metadata_s {
  char *artist;
  char *album;
  char *title;
  char *genre;
  char *path;
  char *artwork;
  char *remote_title;
  u32_t track;
  u32_t duration;
  u32_t track_hash;
  u32_t sample_rate;
  u8_t  sample_size;
  u8_t  channels;
} metadata_t;

void       free_metadata(struct metadata_s *metadata);
u32_t      gettime_ms(void);

char*      strextract(char *s1, const char *beg, const char *end);
in_addr_t  get_localhost(char **name);
void       get_mac(u8_t mac[]);
int        shutdown_socket(int sd);
int        bind_socket(short unsigned *port, int mode);

typedef struct {
  char *key;
  char *data;
} key_data_t;

bool       http_parse(int sock, char *method, key_data_t *rkd, int rkd_cap, char **body, int *len);
char*      http_send(int sock, const char *method, key_data_t *rkd);

char*      kd_lookup(key_data_t *kd, const char *key);
bool       kd_add(key_data_t *kd, const char *key, const char *value);
char*      kd_dump(key_data_t *kd);
void       kd_free(key_data_t *kd);

#endif
