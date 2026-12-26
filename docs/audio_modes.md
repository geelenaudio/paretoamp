# Audio modes

The device runs in exactly one **audio source** at a time. The choice is
persisted in NVS (`src` key) and surfaced via the API as a string
(`bluetooth`, `snapclient`, `dlna`, `usb`, `airplay`, `spotify`,
`test_tone`). Fresh-flash default is USB on S3 and Bluetooth on WROVER.
Mode-specific tasks are
spawned at boot from `app_main`; switching modes from the Web UI persists
the new choice and **reboots** the device so the task graph is rebuilt
cleanly (see "Why mode changes reboot" below).

## The audio modes

| Mode | Enum | API string | Producer / behaviour | Auto-Switch? |
|---|---|---|---|---|
| USB *(S3 default)* | `AudioSource::Usb` | `usb` | `usb_pump` (Core 1 `prio 16`, `TinyUSB` Core 0 `prio 19`, `48 kHz` → `44.1 kHz`, prefill `62/3 ms`, target `2205` frames) | Optional (`usb_auto_sw`): Snap/AP2/Spotify/DLNA preempt USB |
| Snapcast | `AudioSource::Network` | `snapclient` | `Snapclient::tick` (TCP WireChunk → `feedPCM`, `750/150 ms`, `10 s` `kTime` heartbeat) | Yes (`auto_sw`): AP2/Spotify/DLNA preempt with `MuteWait` / idle release |
| AirPlay 2 / 1 | `AudioSource::AirPlay` | `airplay` | S3: `airplay` task prio 9, AirPlay 2 `:7000`, `240/40 ms`. WROVER: AirPlay 1 / RAOP `:5000`, prio 5 | Standalone (or via Auto-Switch) |
| Spotify Connect | `AudioSource::Spotify` | `spotify` | `cspot` (`_spotify-connect._tcp`, `/spotify_info`, `300/60 ms`) | Standalone (or via Auto-Switch) |
| DLNA only | `AudioSource::Dlna` | `dlna` | `mp3::Streamer` (`SSDP:1900`, HTTP MP3 → `feedPCM`) | Standalone (or via Auto-Switch) |
| Bluetooth | `AudioSource::Bluetooth` | `bluetooth` | `a2dp_pump` prio 12 (WROVER only; disabled on S3 `supports_bt: false`) | WROVER standalone |
| Test tone | `AudioSource::TestTone` | `test_tone` | `idf_test_tone` (sine / square / pink / log sweep) | No |

`AudioSource` is defined in `idf_config_manager.h`; mapping to API strings
lives in `idf_api.cpp`:

```241:249:pareto-amp/src/idf_api.cpp
    case AudioSource::Bluetooth: return "bluetooth";
    case AudioSource::Network:   return "snapclient";
    case AudioSource::Dlna:      return "dlna";
    case AudioSource::TestTone:  return "test_tone";
    case AudioSource::Usb:       return "usb";
  }
  return "bluetooth";
}

bool parseAudioSource(const char* s, AudioSource* out) {
  if (!s || !out) return false;
  if (!strcmp(s, "bluetooth") || !strcmp(s, "bt")) { *out = AudioSource::Bluetooth; return true; }
  if (!strcmp(s, "snapclient") || !strcmp(s, "snap") || !strcmp(s, "network")) {
    *out = AudioSource::Network; return true;
  }
  if (!strcmp(s, "dlna") || !strcmp(s, "upnp")) { *out = AudioSource::Dlna; return true; }
```

## Mode-specific behaviour

### Bluetooth

```517:528:pareto-amp/src/idf_main.cpp
  if (src == geelen_idf::AudioSource::Bluetooth) {
    geelen_idf::a2dpSetConfig(&g_cfg);
    if (!g_wifi.isApOnly()) {
      g_a2dp.begin(a2dp_name_from_cfg());
    } else {
      ESP_LOGW("geelen",
               "AP-only Wi-Fi onboarding: deferring Bluetooth ~%u s (or until STA "
               "gets an IP) to avoid Bluedroid init OOM; then A2DP starts anyway",
               (unsigned)((kBtDeferMaxPolls * kBtDeferPollMs) / 1000));
      xTaskCreate(deferred_a2dp_start_task, "bt_defer", 4096, nullptr, 5, nullptr);
    }
  }
```

- Bluedroid + A2DP sink come up immediately on boot if Wi-Fi is in STA or
  is disabled. If Wi-Fi is in AP-only onboarding mode, BT is deferred (up
  to ~3 s, or until Wi-Fi gets an IP) so the captive APSTA stack does not
  blow out the Bluedroid OSI timer pool. After the deferral, A2DP starts
  anyway so the user can pair without ever touching Wi-Fi. Discoverable
  only during the 180 s pairing window (Overview Pair reopens it).
- On `ESP_A2D_CONNECTION_STATE_CONNECTED`, the A2DP callback enqueues the
  `BluetoothConnected.mp3` voice prompt. Music PCM is gated behind the
  voice owner refcount, so the prompt finishes (including the 340 ms tail
  drain) before the first SBC sample is admitted to the engine ring.

### Snapcast (Network)

```332:395:pareto-amp/src/idf_main.cpp
  } else if (src == geelen_idf::AudioSource::Network) {
    ...
    g_snap.setEngine(&g_engine);
    ...
    xTaskCreatePinnedToCore(
        [](void*) {
          char h[geelen_idf::SNAPCAST_HOST_MAX];
          while (true) {
            if (!g_snap.isConnected()) {
              g_cfg.getSnapcastHost(h, sizeof(h));
              if (h[0] == '\0') {
                vTaskDelay(pdMS_TO_TICKS(1000));
                continue;
              }
              const uint16_t p = g_cfg.getSnapcastPort();
              if (!g_snap.connect(h, p)) {
                ...
                continue;
              }
            }
            g_snap.tick();
          }
        },
        "snap", 4096, nullptr, 5, nullptr, 1);
  }
```

- The `"snap"` task is created inside `app_main` and never exits. It re-reads
  host/port from NVS on every reconnect, so editing the host in the Web UI
  takes effect immediately without a reboot.
- Keepalive & liveness: `Snapclient::connect()` configures fast TCP keepalives
  (`TCP_KEEPIDLE=10 s`, `TCP_KEEPINTVL=5 s`, `TCP_KEEPCNT=3`), `Snapclient::tick()`
  sends a 34-byte `SNAPCAST_MSG_TIME` (`kTime`) heartbeat every `10 s` on `:1704`,
  and `"snap"` triggers a silent `60 s` HTTP `Client.GetStatus` check
  (`snapclientRequestPresenceVerify()` -> `"snap-vol"` `6144 B` stack) so a
  restarted Snapserver or dropped client entry automatically triggers a fresh
  `:1704` `Hello` reconnect.
- The data callback inside `tick()` enforces 4-byte stereo alignment (`feedStereoAligned`)
  and gates on `voiceFeedbackActive()`.

### DLNA

```539:543:pareto-amp/src/idf_main.cpp
  if ((src == geelen_idf::AudioSource::Dlna ||
       (!arb_mode && g_cfg.getDlnaEnabled()) || auto_dlna) &&
      src != geelen_idf::AudioSource::TestTone) {
    geelen_idf::dlna::start((httpd_handle_t)g_http.nativeHandle(), &g_cfg);
  }
```

DLNA is two things:

1. **The renderer (SSDP + SOAP)** — starts in dedicated DLNA mode even
   when `dlna_on` is false. `dlna_on` is the "advertise while in other
   modes" switch, except in test-tone mode. Snap/USB auto-switch can
   also start the renderer when the mixer includes DLNA. A casting app
   can then wake the device by sending `Play`. SOAP against a stopped
   renderer returns a fault instead of blocking HTTP.
2. **The dedicated DLNA-only mode** — pure renderer, no Snap or BT producer.

The SOAP `Play` handler waits for the boot pair to drain (15 s hard cap)
before it kicks off the streamer, so a casting app cannot preempt the
mode clip:

```280:291:pareto-amp/src/idf_dlna.cpp
  if (strcmp(action, "Play") == 0) {
    // A casting app issuing Play during the boot mode clip would have the
    // streamer abort the prompt and start music. Gate on the boot pair (15 s
    // hard cap so the SOAP request never hangs forever).
    voiceFeedbackWaitForBootDone(pdMS_TO_TICKS(15000));
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_current_uri[0]) {
      s_state = TransportState::Playing;
      mp3::streamer()->play(s_current_uri);
    }
    xSemaphoreGive(s_mutex);
    return send_soap_response(req, AVT_URN, "Play", "");
  }
```

### USB (S3 default, `AudioSource::Usb`)

`HAL_HAS_USB_AUDIO` is `1` on Amped-S3 and Louder-S3 (native USB PHY on GPIO 19/20), and `AudioSource::Usb` is the fresh-flash default on S3 (`supports_usb: true`, `usb_auto_switch: true`).

USB enumerates as a **UAC2 + HID Consumer Control speaker** (`CONFIG_UAC_MIC_CHANNEL_NUM=0`, `CFG_TUD_AUDIO_ENABLE_FEEDBACK_EP=0`, `TUSB_ISO_EP_ATT_ADAPTIVE`, self-powered `2 mA`, `48 kHz` 16-bit stereo with `.bcdDevice = 0x0103`, linear Windows taper `bRes = 32`, and custom **Friendly name** + MAC serial string descriptors) compatible with **Windows**, **macOS**, **iOS**, and **Android**. `init_i2s()` selects `6 × 128` DMA (`~17.4 ms`) and `AudioEngine` keeps prefill at **`62/3 ms`** (`setPrefillConfig(62, 3)`, `kUsbTargetFrames = 2205`, ~67 ms total with DMA, `16`-packet OUT FIFO, `usb_pump` PI clock-drift tracker pinned to Core 1 `prio 16`, `TinyUSB` on Core 0 `prio 19`). When **USB Auto-Switch** (`usb_auto_sw`) is ON, `AudioArbitrator` keeps enabled protocols (`Snapclient`, `AirPlay`, `Spotify Connect`, `DLNA`) armed in-place, decoupling **Encoder mute to disconnect** (`MuteWait`, `1 s – 20 m`, default `4 s`) from per-protocol **Stop track to disconnect** (`Snapclient` `1 s – 10 m`, `Spotify` `1 s – 10 m`, `AirPlay` `Off` or `30 s – 60 m`, default `120 s`, none for DLNA), with a per-protocol **At 0% volume** (`Keep unmuted` / `Mute`) flag at the bottom of each protocol block. See [encoder_steering.md](encoder_steering.md).

### AirPlay

S3 boards run AirPlay 2 on `:7000` (`supports_airplay`, `airplay_version: 2`). Regular ESP32 / WROVER run AirPlay 1 / RAOP on `:5000` (`airplay_version: 1`). Dedicated AirPlay mode starts the receiver at boot. With Auto-Switch, AirPlay can preempt Snapcast or USB without a reboot; idle disconnect defaults to `120 s`.

### Spotify Connect

On-device `cspot` advertises `_spotify-connect._tcp` and serves `/spotify_info`. Dedicated Spotify mode starts the stack at boot. With Auto-Switch, Spotify can preempt Snapcast or USB; idle disconnect defaults to `5 s`.

Playback is account-dependent. `cspot` uses Spotify’s older Mercury audio-key path. Spotify is phasing that path out, so some accounts (especially newer ones) can discover the speaker and start a session, then fail with `Failed to get audio key` and skip tracks. See [Operating guide — Spotify Connect](operating_guide.md#airplay-and-spotify-connect).

### Test tone

The test-tone task is spawned only after the voice boot pair drains, so
the user actually hears the boot Wi-Fi clip even when the device boots
into the test-tone page:

```188:193:pareto-amp/src/idf_main.cpp
/** Test tone shares the engine ring with voice prompts; start it only after boot clips finish. */
static void test_tone_after_voice_task(void*) {
  geelen_idf::voiceFeedbackWaitForBootDone(portMAX_DELAY);
  geelen_idf::testToneStart(&g_engine, &g_cfg);
  vTaskDelete(nullptr);
}
```

In test-tone mode there is no spoken "TestToneMode" clip — the boot
sequence plays only the Wi-Fi clip and then idle until the user starts a
waveform from the Web UI.

## Why mode changes reboot

`POST /api/mode` persists the new source, then hands prev/next to
`modeManager().requestChange(...)`. Today `decideTransition` returns
`RebootRequired` for every real change (Bluetooth or USB on either side,
and Snap ↔ DLNA ↔ AirPlay ↔ Spotify ↔ TestTone until `IProducer` hot-swap
lands). The API handler then `scheduleRestart(500)`. The NVS write happens
before the restart so `app_main` boots straight into the new mode.

Tasks created in `app_main` are pinned for the lifetime of the firmware:
the snap task is in an infinite loop, the BT controller / Bluedroid stack
allocates substantial RAM that is hard to release cleanly, USB TinyUSB
cannot share the PHY with USB-Serial-JTAG, and the test
tone has its own producer thread. A teardown path that handles every
combination is much riskier than a brief restart.

The boot sequence (Wi-Fi clip + new mode clip) gives the user audible
confirmation that the mode change took effect.

## Mode hooks

- `ModeManager::requestChange` — fired by `POST /api/mode` after the new
  mode is persisted; posts `EV_MODE_CHANGE_REQUESTED` and returns
  `RebootRequired` so the API handler schedules the reboot.
- `extern "C" void on_snapcast_config_changed()` — fired after a host/port
  edit; calls `g_snap.disconnect()` so the snap task picks up the new
  config on its next iteration. No reboot needed.
- `extern "C" void on_volume_changed()` / `on_channels_changed()` /
  `on_eq_changed()` — apply state to the live engine without reboot.
