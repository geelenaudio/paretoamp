# Post-refactor roadmap

Deferred items after the 1-layer PEQ / six-board HAL / Wi-Fi / threading
work. None of these block the current firmware.

Identity (name / hostname / STA mDNS / MAC override) and the WS2812
LED path (`POST /api/led`, Amped default 12/10, RMT 512 on ESP32)
already shipped.

## EQ / DSP

- [x] Per-channel (L/R) EQ: expose `eq.channel_mode` and store two 15-band curves (Louder HW only; Amped stays ganged).
- Amped software Unlink is **out of scope**. The ganged 10-band stereo cascade already saturates Core 1 on Amped-WROVER (`dma_wait` ~12–20% with A2DP+STA). A second curve is not 2× MACs, but there is no slack for extra coeff loads or 24 dB/oct on both sides. Independent L/R belongs on Louder TAS. See [eq.md](eq.md).
- [ ] TAS5825M DRC: `GET/POST /api/drc` wrapping sonocotta DRC registers.
- [ ] ISO 226 loudness contour toggle on top of the user PEQ.
- [ ] Hardware EQ magnitude readback so the SPA shows the as-applied curve.
- [ ] Documented procedure to bump the pinned sonocotta commit.

## Board / HAL

- [x] USB Audio Class playback (`AudioSource::Usb`, `48 kHz` UAC2 stereo speaker, `~22–26 ms` low-latency pipeline) on Amped-S3 / Louder-S3, with `AudioSource::Usb` as fresh-flash default and `USB + Auto-Switch` arbitrage. WROVER cannot enumerate UAC (UART bridge).
- [x] On-device soak of Amped-S3 USB + 10-band software PEQ (`gaps=0`, `underruns=0`, O(1) CPU sampler).
- [x] On-device validation of Amped-ESP32-S3-N16R8 and Amped-ESP32-WROVER
  4 MB in the community ports. Both are now first-class envs in this tree.
- [x] 16 MB S3 partition/OTA layout (`pareto-amp/partitions_s3_16mb.csv`, 4 MiB `ota_0`/`ota_1`, 3 MiB `spiffs`).
- [x] AirPlay 2 on S3 and AirPlay 1 / RAOP on WROVER, Spotify Connect (`cspot` + `bell`), and live in-place `AudioArbitrator` (`Snapclient` / `Usb` take AirPlay / Spotify / DLNA, then return after the 4 s grace).
- [ ] On-device validation of Louder-WROVER and Louder-S3.
- [ ] Periodic `TAS5825M_ADDR_FAULT` poll surfaced as `state.dac.fault`.
- [ ] Shared `i2c_master_bus_handle_t` lock if a second I2C device is added.
- [ ] Amped Speakers / Headphones / Both routing — stock boards share one
  analog path and one mute GPIO; no independent mux.

## Wi-Fi

- [ ] STA-mode `/api/wifi/validate` drops the HTTP client (STA must leave the AP to probe). Return 202 + poll `/api/wifi/state`. After a probe, large `/api/state` bodies can stall until reboot; small endpoints keep working.
- [ ] Finer WPA3-SAE reason codes (today they collapse to `AUTH_FAIL`).
- [ ] Concurrent captive DNS + mDNS on the AP. STA mDNS (`_http._tcp`
  after got-IP) shipped; AP remains DNS-captive only.

## Multithreading / perf

- [x] Nav-induced SSE teardown starved `a2dp_pump` (httpd prio 10 > pump
  prio 6 → StreamBuffer full / `BT_APPL: Pkt dropped`). Fixed: SPA defers
  EventSource close ~2 s across route changes; pump is prio 12.
- [ ] Central `src/task_map.h` with boot-time core/priority assertions.
- [ ] Revisit httpd stack in internal RAM vs PSRAM under contention.
- [ ] Snapclient buffer slider in the SPA.
- [ ] `WIFI_PS_MIN_MODEM` only while the onboarding AP is up.
- [ ] Host-side sanitizer stress test for the SPSC ring.

## Testing / CI

- [ ] Native unit tests for the Wi-Fi validate/commit FSM (mock `esp_wifi_*`).
- [ ] `pio check` / clang-tidy in Taskfile.
- [ ] Hardware-in-the-loop harness for [manual-test-matrix.md](manual-test-matrix.md).
- [ ] Optional PR job that compiles all six PIO envs (release CI already
      builds them when semantic-release publishes).

## SPA / UX

- [ ] Undo/redo for EQ edits.
- [x] Copy-to-other-channel once per-channel EQ exists.
- [ ] Global on-device preset library (not only NVS slot + localStorage).
- [ ] Keyboard / screen-reader pass on the SVG curve.

## Housekeeping

- [ ] Keep [licensing.md](licensing.md) third-party inventory current.
- [ ] Semver policy for the firmware vs SPA now that `/api/eq` is a breaking shape.
