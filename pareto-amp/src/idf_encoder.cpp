// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors
//
// Polls a Bourns PEC11R (or compatible) on Core 0. One detent is ±3% volume
// (2% aligned when steering USB Software volume). Switch release under 0.7 s
// toggles mute on the active target (double click < 400 ms default while Spotify
// or USB audio is active skips to next track); hold >= 401 ms default opens BT pairing
// (when BT enabled) or temporarily switches to the opposite encoder mode
// (Hardware Master <-> Active App Software, blinking Green UART TX LED while
// held) and restores the configured mode on release.

#include "idf_encoder.h"

#include "hal/hal_board.h"

#if HAL_HAS_ENCODER

#include "idf_a2dp_sink.h"
#include "idf_config_manager.h"
#include "idf_led.h"
#include "idf_logs.h"
#include "idf_spotify.h"
#include "idf_usb_audio.h"
#include "idf_volume.h"

#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

#include <cstdint>
#include <atomic>

namespace geelen_idf {

namespace {

constexpr const char* TAG = "encoder";
constexpr int64_t kPersistUs = 250000;
constexpr int64_t kPairHoldUs = 401000;
constexpr int64_t kDoubleClickUs = 400000;
constexpr int64_t kHoldBlinkUs = 250000;
constexpr int64_t kBtnDebounceUs = 20000;   // 20 ms mechanical switch debounce
constexpr int64_t kBtnStopHoldUs = 700000;  // 700 ms hold on Pause/Play button -> Stop
// CONFIG_FREERTOS_HZ=100, so pdMS_TO_TICKS(2)==0. vTaskDelay(0) never
// runs IDLE0 and trips the task WDT. Wake from a 2 ms esp_timer instead.
constexpr uint64_t kPollUs = 2000;
constexpr int kDetentVolumeStepPct = 3;
constexpr int kUsbSoftwareDetentStepPct = 2;

// 4 Gray-code edges per mechanical detent (PEC11R 24 PPR).
constexpr int8_t kQuadTable[16] = {
    0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0};

ConfigManager* s_cfg = nullptr;
TaskHandle_t s_task = nullptr;
esp_timer_handle_t s_poll_timer = nullptr;
std::atomic<bool> s_have_timer{false};

void poll_timer_cb(void*) {
  if (s_task) xTaskNotifyGive(s_task);
}

uint8_t read_ab() {
  const uint8_t a = gpio_get_level(HAL_PIN_ENC_A) ? 1 : 0;
  const uint8_t b = gpio_get_level(HAL_PIN_ENC_B) ? 1 : 0;
  return (uint8_t)((a << 1) | b);
}

bool switch_down() { return gpio_get_level(HAL_PIN_ENC_SW) == 0; }

uint8_t ganged_pct_from_cfg() {
  const uint8_t l = s_cfg->getVolumeL();
  const uint8_t r = s_cfg->getVolumeR();
  return l > r ? l : r;
}

void persist_now(uint8_t pct, bool muted, bool hw_target, VolProto proto, bool push_remote = true) {
  if (!s_cfg) return;
  if (hw_target) {
    volumeCommitMasterGanged(pct, muted);
  } else {
    volumeCommitProto(proto, pct, muted, push_remote);
  }
}

void load_target_state(bool hw_target, VolProto proto, uint8_t* out_pct, bool* out_muted) {
  if (hw_target || !s_cfg) {
    *out_pct = s_cfg ? ganged_pct_from_cfg() : 0;
    *out_muted = s_cfg && s_cfg->isMuted();
  } else {
    *out_pct = volumeGetProtoPct(proto);
    *out_muted = volumeGetProtoMuted(proto);
  }
}

void log_hold_blink(bool hw_target, VolProto proto, uint8_t pct) {
  // ~90 B line fits in the 128 B UART0 TX FIFO cleanly (non-blocking) and drives
  // an ~8 ms burst on U0TXD so the onboard Green TX LED visibly blinks while held.
  if (hw_target) {
    ESP_LOGI(TAG, "Hold override [Hardware Master=%u%%] -- rotate knob for Master, release to restore",
             (unsigned)pct);
  } else {
    ESP_LOGI(TAG, "Hold override [Software %s=%u%%] -- rotate knob for app vol, release to restore",
             volProtoName(proto), (unsigned)pct);
  }
}

void encoder_task(void*) {
  const auto target_is_hw = [](bool alt) -> bool {
    const bool base_hw = s_cfg && (s_cfg->getVolumeMode() == VolumeMode::Hardware);
    return alt ? !base_hw : base_hw;
  };

  VolProto active_proto = volumeActiveProto();
  uint8_t live_pct = 0;
  bool live_muted = false;
  load_target_state(target_is_hw(false), active_proto, &live_pct, &live_muted);
  uint8_t prev_ab = read_ab();
  int8_t accum = 0;
  bool sw_was_down = switch_down();
  int64_t press_start_us = 0;
  bool pairing_fired = sw_was_down;
  bool hold_alt = false;
#if defined(HAL_HAS_MEDIA_BTNS) && HAL_HAS_MEDIA_BTNS
  struct MediaBtnState {
    gpio_num_t pin;
    bool raw_down;
    bool stable_down;
    bool hold_fired;
    int64_t last_change_us;
    int64_t press_us;
    MediaAction press_action;
    MediaAction hold_action;
  };
  MediaBtnState btns[3] = {
      {HAL_PIN_BTN_PREV,  false, false, false, 0, 0, MediaAction::Prev,  MediaAction::Off},
      {HAL_PIN_BTN_PAUSE, false, false, false, 0, 0, MediaAction::Pause, MediaAction::Stop},
      {HAL_PIN_BTN_NEXT,  false, false, false, 0, 0, MediaAction::Next,  MediaAction::Off},
  };
  for (auto& b : btns) {
    const bool down = (gpio_get_level(b.pin) == 0);
    b.raw_down = down;
    b.stable_down = down;
    b.hold_fired = down;
    b.last_change_us = esp_timer_get_time();
  }
#endif
  int64_t last_blink_us = 0;
  uint8_t pending_taps = 0;
  int64_t tap_deadline_us = 0;
  bool dirty = false;
  bool dirty_hw_target = false;
  VolProto dirty_proto = active_proto;
  int64_t persist_at_us = 0;

  const auto do_mute_toggle = [&](bool hw_target) {
    live_muted = !live_muted;
    bool skip_usb_mute_toggle = false;
    if (!hw_target && !live_muted && live_pct == 0 && volumeGetProtoZeroIsMute(active_proto)) {
      live_pct = volumeGetProtoPreZeroPct(active_proto);
      if (active_proto == VolProto::Usb && !usbAudioIsHostMuted()) {
        usbAudioSetHostVolumePct(live_pct, false);
        skip_usb_mute_toggle = true;
      }
    }
    if (hw_target) {
      volumeOnEncoderMasterLive(live_pct, live_muted);
    } else {
      volumeOnEncoderProtoLive(active_proto, live_pct, live_muted);
      if (active_proto == VolProto::Usb && !skip_usb_mute_toggle) {
        usbAudioToggleHidMute();
      }
    }
    persist_now(live_pct, live_muted, hw_target, active_proto,
                hw_target || active_proto != VolProto::Usb);
    dirty = false;
  };

  const auto fire_taps = [&](uint8_t taps, bool hw_target) {
    if (taps == 1) {
      do_mute_toggle(hw_target);
    } else if (taps >= 2 && taps <= 4 && s_cfg) {
      (void)encoderRunMediaAction(s_cfg->getEncTapAction(taps));
    }
  };

  for (;;) {
    const int64_t now = esp_timer_get_time();
    active_proto = volumeActiveProto();
    const bool hw_target = target_is_hw(hold_alt);

    if (!dirty && s_cfg) {
      load_target_state(hw_target, active_proto, &live_pct, &live_muted);
    }

    const uint8_t ab = read_ab();
    if (ab != prev_ab) {
      const int8_t step = kQuadTable[(prev_ab << 2) | ab];
      prev_ab = ab;
      accum = (int8_t)(accum + step);
      int8_t detents = 0;
      while (accum >= 4) {
        accum = (int8_t)(accum - 4);
        detents++;
      }
      while (accum <= -4) {
        accum = (int8_t)(accum + 4);
        detents--;
      }
      if (detents != 0) {
        const bool usb_sw = (!hw_target && active_proto == VolProto::Usb);
        int step_pct = usb_sw ? kUsbSoftwareDetentStepPct : kDetentVolumeStepPct;
        if (s_cfg) {
          if (hw_target) {
            step_pct = (int)s_cfg->getEncStepMaster();
          } else {
            switch (active_proto) {
              case VolProto::Snapclient: step_pct = (int)s_cfg->getEncStepSnap(); break;
              case VolProto::AirPlay:    step_pct = (int)s_cfg->getEncStepAirPlay(); break;
              case VolProto::Spotify:    step_pct = (int)s_cfg->getEncStepSpotify(); break;
              case VolProto::DLNA:       step_pct = (int)s_cfg->getEncStepDlna(); break;
              case VolProto::Usb:        step_pct = (int)s_cfg->getEncStepUsb(); break;
              default:                   step_pct = (int)s_cfg->getEncStepMaster(); break;
            }
          }
        }
        int v = 0;
        if (usb_sw) {
          // Match Windows' native 2% HID volume step and align onto even steps.
          const int aligned = (detents > 0) ? ((int)live_pct & ~1) : (((int)live_pct + 1) & ~1);
          v = aligned + (int)detents * step_pct;
        } else {
          v = (int)live_pct + (int)detents * step_pct;
        }
        if (v < 0) v = 0;
        if (v > 100) v = 100;
        live_pct = (uint8_t)v;
        if (!hw_target) {
          if (live_muted && detents > 0 &&
              (active_proto == VolProto::Usb || volumeIsZeroAutoMuted(active_proto))) {
            live_muted = false;
          }
          if (live_pct == 0 && !live_muted && volumeGetProtoZeroIsMute(active_proto)) {
            live_muted = true;
          }
        }
        if (hw_target) {
          volumeOnEncoderMasterLive(live_pct, live_muted);
        } else {
          volumeOnEncoderProtoLive(active_proto, live_pct, live_muted);
          if (active_proto == VolProto::Usb) {
            usbAudioStepHidVolume((int)detents * ((step_pct + 1) / 2));
          }
        }
        dirty = true;
        dirty_hw_target = hw_target;
        dirty_proto = active_proto;
        persist_at_us = now + kPersistUs;
        pending_taps = 0;
        tap_deadline_us = 0;
      }
    }

    const int64_t hold_us = s_cfg ? ((int64_t)s_cfg->getEncHoldMs() * 1000LL) : kPairHoldUs;
    const int64_t dbl_us = s_cfg ? ((int64_t)s_cfg->getEncDoubleClickMs() * 1000LL) : kDoubleClickUs;

    const bool sw_down = switch_down();
    if (sw_down && !sw_was_down) {
      press_start_us = now;
      pairing_fired = false;
      hold_alt = false;
    }
    if (sw_down && !pairing_fired && (now - press_start_us) >= hold_us) {
      pairing_fired = true;
      pending_taps = 0;
      tap_deadline_us = 0;
#if CONFIG_BT_ENABLED
      if (a2dpForcePairingWindow()) {
        ESP_LOGI(TAG, "long-press pairing window");
      } else {
        ESP_LOGW(TAG, "long-press pairing failed");
      }
#else
      if (dirty) {
        persist_now(live_pct, live_muted, dirty_hw_target, dirty_proto,
                    dirty_hw_target || dirty_proto != VolProto::Usb);
        dirty = false;
      }
      hold_alt = true;
      volumeSetHoldAltActive(true);
      const bool alt_hw = target_is_hw(true);
      load_target_state(alt_hw, active_proto, &live_pct, &live_muted);
      log_hold_blink(alt_hw, active_proto, live_pct);
      last_blink_us = now;
#endif
    }
    if (sw_down && hold_alt && (now - last_blink_us) >= kHoldBlinkUs) {
      log_hold_blink(target_is_hw(true), active_proto, live_pct);
      last_blink_us = now;
    }
    if (!sw_down && sw_was_down) {
      if (hold_alt) {
        if (dirty) {
          persist_now(live_pct, live_muted, dirty_hw_target, dirty_proto,
                      dirty_hw_target || dirty_proto != VolProto::Usb);
          dirty = false;
        }
        hold_alt = false;
        volumeSetHoldAltActive(false);
        const bool rest_hw = target_is_hw(false);
        load_target_state(rest_hw, active_proto, &live_pct, &live_muted);
        if (logsGetKnobEnabled()) {
          ESP_LOGI(TAG, "Hold released -> %s (%u%%)",
                   rest_hw ? "Hardware Master" : volProtoName(active_proto),
                   (unsigned)live_pct);
        }
      } else if (!pairing_fired) {
        const bool has2 = s_cfg && (s_cfg->getEncTapAction(2) != MediaAction::Off);
        const bool has3 = s_cfg && (s_cfg->getEncTapAction(3) != MediaAction::Off);
        const bool has4 = s_cfg && (s_cfg->getEncTapAction(4) != MediaAction::Off);
        if (!has2 && !has3 && !has4) {
          pending_taps = 0;
          tap_deadline_us = 0;
          do_mute_toggle(hw_target);
        } else {
          if (pending_taps < 4) pending_taps++;
          const bool can_more =
              (pending_taps == 1 && (has2 || has3 || has4)) ||
              (pending_taps == 2 && (has3 || has4)) ||
              (pending_taps == 3 && has4);
          if (!can_more) {
            const uint8_t taps = pending_taps;
            pending_taps = 0;
            tap_deadline_us = 0;
            fire_taps(taps, hw_target);
          } else {
            tap_deadline_us = now + dbl_us;
          }
        }
      }
    }
    sw_was_down = sw_down;

    if (!sw_down && pending_taps > 0 && tap_deadline_us != 0 && now >= tap_deadline_us) {
      const uint8_t taps = pending_taps;
      pending_taps = 0;
      tap_deadline_us = 0;
      fire_taps(taps, hw_target);
    }

    if (dirty && now >= persist_at_us) {
      persist_now(live_pct, live_muted, dirty_hw_target, dirty_proto,
                  dirty_hw_target || dirty_proto != VolProto::Usb);
      dirty = false;
    }

#if defined(HAL_HAS_MEDIA_BTNS) && HAL_HAS_MEDIA_BTNS
    for (auto& b : btns) {
      const bool raw = (gpio_get_level(b.pin) == 0);
      if (raw != b.raw_down) {
        b.raw_down = raw;
        b.last_change_us = now;
      }
      if (raw != b.stable_down && (now - b.last_change_us) >= kBtnDebounceUs) {
        b.stable_down = raw;
        if (b.stable_down) {
          b.press_us = now;
          b.hold_fired = false;
          if (b.hold_action == MediaAction::Off) {
            // Instant trigger on press for buttons without a hold action.
            (void)encoderRunMediaAction(b.press_action);
          }
        } else if (b.hold_action != MediaAction::Off && !b.hold_fired) {
          // Short release fires Pause/Play when Stop wasn't triggered by hold.
          (void)encoderRunMediaAction(b.press_action);
        }
      }
      if (b.stable_down && b.hold_action != MediaAction::Off && !b.hold_fired &&
          (now - b.press_us) >= kBtnStopHoldUs) {
        b.hold_fired = true;
        (void)encoderRunMediaAction(b.hold_action);
      }
    }
#endif

    if (s_have_timer.load(std::memory_order_relaxed)) {
      ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    } else {
      vTaskDelay(1);
    }
  }
}

}  // namespace

bool encoderRunMediaAction(MediaAction action) {
  switch (action) {
    case MediaAction::Pause:
      if (spotifyIsActive()) return spotifyPlayPause();
      if (usbAudioIsActive()) return usbAudioPlayPause();
      return false;
    case MediaAction::Next:
      if (spotifyIsActive()) return spotifyNextTrack();
      if (usbAudioIsActive()) return usbAudioNextTrack();
      return false;
    case MediaAction::Prev:
      if (spotifyIsActive()) return spotifyPrevTrack();
      if (usbAudioIsActive()) return usbAudioPrevTrack();
      return false;
    case MediaAction::Stop:
      if (spotifyIsActive()) return spotifyStopPlayback();
      if (usbAudioIsActive()) return usbAudioStop();
      return false;
    case MediaAction::Off:
    default:
      return false;
  }
}

void encoderBegin(ConfigManager* cfg) {
  s_cfg = cfg;
  gpio_reset_pin(HAL_PIN_ENC_A);
  gpio_reset_pin(HAL_PIN_ENC_B);
  gpio_reset_pin(HAL_PIN_ENC_SW);

#if defined(HAL_HAS_MEDIA_BTNS) && HAL_HAS_MEDIA_BTNS
  gpio_reset_pin(HAL_PIN_BTN_PREV);
  gpio_reset_pin(HAL_PIN_BTN_PAUSE);
  gpio_reset_pin(HAL_PIN_BTN_NEXT);
#endif

  auto configure_input = [](gpio_num_t pin, bool pull_up) -> esp_err_t {
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << (unsigned)pin;
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = pull_up ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.intr_type = GPIO_INTR_DISABLE;
    return gpio_config(&io);
  };
  auto input_only_no_pull = [](gpio_num_t pin) -> bool {
#if CONFIG_IDF_TARGET_ESP32
    const int n = (int)pin;
    return n >= 34 && n <= 39;
#else
    (void)pin;
    return false;
#endif
  };

  const gpio_num_t encoder_pins[] = {HAL_PIN_ENC_A, HAL_PIN_ENC_B, HAL_PIN_ENC_SW};
  for (gpio_num_t pin : encoder_pins) {
    const bool pull_up = !input_only_no_pull(pin);
    if (!pull_up) {
      ESP_LOGW(TAG, "GPIO %d is input-only; use an external pull-up", (int)pin);
    }
    esp_err_t err = configure_input(pin, pull_up);
    if (err != ESP_OK) {
      ESP_LOGE(TAG, "gpio_config GPIO %d failed: %s", (int)pin, esp_err_to_name(err));
      return;
    }
  }
#if defined(HAL_HAS_MEDIA_BTNS) && HAL_HAS_MEDIA_BTNS
  const gpio_num_t button_pins[] = {HAL_PIN_BTN_PREV, HAL_PIN_BTN_PAUSE, HAL_PIN_BTN_NEXT};
  for (gpio_num_t pin : button_pins) {
    esp_err_t err = configure_input(pin, !input_only_no_pull(pin));
    if (err != ESP_OK) {
      ESP_LOGE(TAG, "gpio_config GPIO %d failed: %s", (int)pin, esp_err_to_name(err));
      return;
    }
  }
#endif

  BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
      &encoder_task, "encoder", 4096, nullptr, 4, &s_task, 0,
      MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (ok != pdPASS) {
    ESP_LOGE(TAG, "task create failed");
    s_task = nullptr;
    return;
  }

  esp_timer_create_args_t args{};
  args.callback = &poll_timer_cb;
  args.dispatch_method = ESP_TIMER_TASK;
  args.name = "enc_poll";
  if (esp_timer_create(&args, &s_poll_timer) == ESP_OK &&
      esp_timer_start_periodic(s_poll_timer, kPollUs) == ESP_OK) {
    s_have_timer.store(true, std::memory_order_relaxed);
  } else {
    ESP_LOGW(TAG, "poll timer failed; 10 ms vTaskDelay fallback");
    s_have_timer.store(false, std::memory_order_relaxed);
  }

  ESP_LOGI(TAG, "up (A=%d B=%d SW=%d"
#if defined(HAL_HAS_MEDIA_BTNS) && HAL_HAS_MEDIA_BTNS
           " btns=%d/%d/%d"
#endif
           ", core 0, prio 4, poll=%s)",
           (int)HAL_PIN_ENC_A, (int)HAL_PIN_ENC_B, (int)HAL_PIN_ENC_SW,
#if defined(HAL_HAS_MEDIA_BTNS) && HAL_HAS_MEDIA_BTNS
           (int)HAL_PIN_BTN_PREV, (int)HAL_PIN_BTN_PAUSE, (int)HAL_PIN_BTN_NEXT,
#endif
           s_have_timer.load(std::memory_order_relaxed) ? "2ms timer" : "1 tick");
}

}  // namespace geelen_idf

#else  // !HAL_HAS_ENCODER

namespace geelen_idf {

void encoderBegin(ConfigManager*) {}
bool encoderRunMediaAction(MediaAction) { return false; }

}  // namespace geelen_idf

#endif
