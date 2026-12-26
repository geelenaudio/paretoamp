/*
 *  logging utility (ESP-IDF esp_log adapter for RAOP)
 */

#ifndef __LOG_UTIL_H
#define __LOG_UTIL_H

#include "platform.h"
#include "esp_log.h"

#ifndef RAOP_LOG_TAG
#define RAOP_LOG_TAG "raop"
#endif

#define LOG_ERROR(fmt, ...)  ESP_LOGE(RAOP_LOG_TAG, fmt, ##__VA_ARGS__)
#define LOG_WARN(fmt, ...)   ESP_LOGW(RAOP_LOG_TAG, fmt, ##__VA_ARGS__)
#define LOG_INFO(fmt, ...)   ESP_LOGI(RAOP_LOG_TAG, fmt, ##__VA_ARGS__)
#define LOG_DEBUG(fmt, ...)  ESP_LOGD(RAOP_LOG_TAG, fmt, ##__VA_ARGS__)
#define LOG_SDEBUG(fmt, ...) ESP_LOGV(RAOP_LOG_TAG, fmt, ##__VA_ARGS__)

#endif
