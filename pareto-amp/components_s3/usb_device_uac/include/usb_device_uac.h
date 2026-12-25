/*
 * SPDX-FileCopyrightText: 2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef esp_err_t (*uac_output_cb_t)(uint8_t *buf, size_t len, void *cb_ctx);
typedef esp_err_t (*uac_input_cb_t)(uint8_t *buf, size_t len, size_t *bytes_read, void *cb_ctx);
typedef void (*uac_set_mute_cb_t)(uint32_t mute, void *cb_ctx);
typedef void (*uac_set_volume_cb_t)(uint32_t volume, void *cb_ctx);

/**
 * @brief USB UAC Device Config
 *
 */
typedef struct  {
    bool skip_tinyusb_init;                      /*!< if true, the Tinyusb and usb phy will not be initialized */
    uac_output_cb_t output_cb;                   /*!< callback function for UAC data output, if NULL, output will be disabled */
    uac_input_cb_t input_cb;                     /*!< callback function for UAC data input, if NULL, input will be disabled */
    uac_set_mute_cb_t set_mute_cb;               /*!< callback function for set mute, if NULL, the set mute request will be ignored */
    uac_set_volume_cb_t set_volume_cb;           /*!< callback function for set volume, if NULL, the set volume request will be ignored */
    void *cb_ctx;                                /*!< callback context, for user specific usage */
#if CONFIG_USB_DEVICE_UAC_AS_PART
    int spk_itf_num;                             /*!< If CONFIG_USB_DEVICE_UAC_AS_PART is enabled, you need to provide the speaker interface number */
    int mic_itf_num;                             /*!< If CONFIG_USB_DEVICE_UAC_AS_PART is enabled, you need to provide the mic interface number */
#endif
} uac_device_config_t;

/**
 * @brief Initialize the USB Audio Class (UAC) device.
 *
 * @param config Pointer to the UAC device configuration structure.
 * @return
 *       - ESP_OK on success
 *       - ESP_FAIL on failure
 */
esp_err_t uac_device_init(uac_device_config_t *config);

/**
 * @brief Disconnect TinyUSB, delete the OTG PHY, and free UAC state.
 * Safe to call if init never succeeded. After this, USB-Serial-JTAG may
 * reclaim the internal PHY.
 */
esp_err_t uac_device_deinit(void);

typedef void (*uac_device_mount_cb_t)(bool mounted);

/** Host enumeration callback. `mounted` is true from tud_mount_cb. */
void uac_device_set_mount_cb(uac_device_mount_cb_t cb);

/** True after the host has configured the device (tud_mounted). */
bool uac_device_mounted(void);

/**
 * @brief Override USB string descriptors (product/interface name and serial) before uac_device_init().
 */
void uac_device_set_identity(const char *product_name, const char *serial_num);

/**
 * @brief Adjust USB async feedback endpoint frequency by ppm around nominal sample rate.
 */
void uac_device_set_feedback_ppm(int32_t ppm);

/**
 * @brief Send a 16-bit USB HID Consumer Control usage report (0 to release).
 * @return true if report queued, false if HID endpoint is not ready.
 */
bool uac_device_hid_consumer_report(uint16_t usage_code);

/**
 * @brief Enable or disable per-tick UAC volume/mute INFO logs inside TinyUSB task.
 * Disabled by default to avoid blocking ISO OUT packets on USB knob turns.
 */
void uac_device_set_knob_logs_enabled(bool enabled);

#ifdef __cplusplus
}
#endif
