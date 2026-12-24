# 2.4 GHz Wi-Fi Tuning for ESP32-S3 Audio (OpenWrt)

Optional AP notes from N16R8 Snapcast measurements. Hostnames and COM
ports below are lab labels from that session. The firmware default
Wi-Fi power-save is already `WIFI_PS_NONE`.

Quick setup guide for keeping ESP32-S3 receivers glitch-free on 2.4 GHz
Snapcast streaming while keeping 802.11ax (`AX`) range on phones.

## Recommended AP Settings (`radio0` / 2.4 GHz)

| Setting | Recommended Value | Why |
| --- | --- | --- |
| **Channel width (`htmode`)** | **`HE20` (or `HT20`) — 20 MHz** | Keeps 802.11ax (`AX`) range/efficiency for phones without `HT40` overlapping neighboring 2.4 GHz channels. ESP32-S3 only supports 20 MHz (`802.11b/g/n`). |
| **Channel** | **`1`, `6`, or `11`** (pick lowest `busy` %) | Check `iw dev phy0-ap0 survey dump`. In our test, **ch. 6** beat ch. 11 (`32.0%` busy) and ch. 13 (`14.3%` busy, but hit `100–261 ms` 1400 B spikes). |
| **WMM / WME** | **Enabled** | Required for 802.11n/ax rates and QoS. |
| **Multicast to Unicast (`multicast_to_unicast_all`)** | **`0` (Off)** | **Biggest win.** With `'1'`, OpenWrt duplicates every mDNS/SSDP/IGMP/broadcast packet as unicast TX to *every* 2.4 GHz station (~12k–13.5k extra TX packets per idle IoT plug per 30 min, up to `69%` retries on weak plugs). Disabling it cut Snapcast overflows by **`98–100%`**. |
| **TX power (`txpower`)** | **Keep default `26 dBm`** (or test `20+` only if station stays at `MCS 7`) | Dropping from `26 dBm` → `20 dBm` hurt the AP → ESP32 direction badly (`MCS 7` → `MCS 3`, retries `13.8%` → `22.5%`). Restoring `26 dBm` immediately brought both boards back to `65.0 / 72.2 Mbps MCS 7` and **`6.5–6.9%` retries**. |
| **GTK rekey (`wpa_group_rekey`)** | **`86400`** | Avoids periodic key-renegotiation micro-stalls. |
| **DTIM interval** | **`2`** | Standard balanced default. |
| **Wi-Fi power save (on ESP32-S3)** | **`NONE`** (`WIFI_PS_NONE`) | Default in Pareto Amp firmware — prevents sleep-induced jitter. |

## OpenWrt Commands (Safe Rollback Included)

```sh
# 1. Back up current wireless config first
TS=$(date +%Y%m%d-%H%M%S)
cp /etc/config/wireless /etc/config/wireless.bak.$TS

# 2. Apply recommended 2.4 GHz settings (keeps your existing country & 5 GHz radio untouched)
uci set wireless.radio0.htmode='HE20'
uci set wireless.radio0.channel='6'
uci set wireless.default_radio0.multicast_to_unicast_all='0'
uci delete wireless.radio0.txpower 2>/dev/null || true   # keep default full power (e.g. 26 dBm on PA)
uci set wireless.default_radio0.wpa_group_rekey='86400'
uci commit wireless
wifi reload radio0

# Rollback anytime:
# cp /etc/config/wireless.bak.$TS /etc/config/wireless && wifi reload radio0
```

> **Note:** Verify mDNS / AirPlay / Spotify Connect discovery still works across 2.4 GHz and 5 GHz after setting `multicast_to_unicast_all='0'`. On 5 GHz (`radio1`), you can leave `multicast_to_unicast_all` enabled if needed.

## OpenWrt LuCI (Web UI) Setup

Equivalent steps in LuCI without SSH:

1. **Back up first:** **System → Backup / Flash Firmware → Generate archive** (saves `/etc/config/wireless` and full router config).
2. Open **Network → Wireless**.
3. On the **2.4 GHz radio (`radio0`)**, click **Edit**:
   - **Device Configuration → General Setup:**
     - **Operating frequency:** Mode = **`AX`** (keeps 802.11ax range for phones), Channel = **`6`** *(or `1` / `11` — whichever has lowest busy %)*, Width = **`20 MHz`** (`HE20`).
     - **Maximum transmit power:** **`auto` / driver default** *(e.g. `26 dBm` on `PA` — do **not** drop to `20 dBm` if ESP32-S3 TX rate falls below `MCS 7`)*.
   - **Device Configuration → Advanced Settings:**
     - Keep your existing **Country Code** (e.g. `PA`).
     - **Cell density:** **`Disabled` / `0`** (keeps legacy IoT smart plugs connected; only raise after confirming all plugs reconnect).
   - **Interface Configuration → General Setup:**
     - Keep your SSID / Network (`lan`) as is.
   - **Interface Configuration → Wireless Security:**
     - **Time interval for rekeying GTK:** **`86400`**.
   - **Interface Configuration → Advanced Settings:**
     - **WMM Mode:** **Checked (Enabled)**.
     - **Multicast to unicast:** **Unchecked (Disabled)** — *critical fix* (stops duplicating mDNS/SSDP/broadcast frames as unicast to every idle IoT plug).
     - **DTIM Interval:** **`2`**.
4. Leave the **5 GHz radio (`radio1`)** unchanged.
5. Click **Save**, then **Save & Apply** (only `radio0` reloads).

> **Tip:** If you have trouble finding the **Multicast to unicast** checkbox on newer LuCI versions, check **Interface Configuration → Advanced Settings → Isolate Clients / Multicast to Unicast** — or verify with `uci show wireless.default_radio0` that `multicast_to_unicast_all='0'` is set.

## How to Diagnose Audio Stutter vs. Network

### 1. Test with 1400-byte pings (not default 32-byte pings!)
Small 32 B pings can look fine (`2–4 ms`) while full-size Snapcast TCP segments stall badly:

```powershell
ping -n 10 -l 1400 <board-ip>
```

- Healthy: **`2–10 ms`**, `0%` loss
- Problematic: spikes of **`80–260 ms`** (causes ring underruns → TCP catch-up bursts → ring overflows)

### 2. Check OpenWrt station counters & channel busy time
```sh
iw dev phy0-ap0 info | grep -E "channel|txpower"
iw dev phy0-ap0 survey dump | grep -A 6 "in use"
iw dev phy0-ap0 station get <board-mac>
```

Watch:
- `tx bitrate` / `rx bitrate` (should be **`65.0 / 72.2 Mbps MCS 7`**; if TX drops to `MCS 3/4`, TX power is too low or interference is too high)
- `tx retries / tx packets` (good: **`< 8%`**; bad: **`> 12–20%`**)
- `rx drop misc / rx packets` (idle IoT plugs normally show `0–4`; high counts on audio boards indicate ACK loss / duplicate frames)
- Weak distant IoT stations (e.g. `-73 dBm`, `MCS 0`, `69%` retries) burning airtime

### 3. Check `Audio` stats on the device
Enable **Audio stats log** on the Logs page (or `/api/logs/stream`):
- `buf=.../88200` steady around `~33,000` (`0.75 s`) with `-60 frames/s` natural drift (and `-148 / -236 / -410 frames/s` when the `c2c8fce` Q16.16 resampler drains a burst above `1.30 s`).
- Sudden drops (`33k → 6.5k` = `rebuffer` / `underruns++`) followed by instant jumps to `87k+` (`overflows++`) indicate stalled TCP delivery followed by a catch-up burst — **not** an I2S/DAC clock error (`i2s_err=0`).

## Measured Results (`2026-12-21`)

- **Switching channel 13 → 11 → 6 (20 MHz):** `COM8` 1400 B RTT dropped from `9–261 ms` (avg `105–155 ms`) → `3–21 ms` (avg `8 ms`), `COM6` from `2–87 ms` → `3–23 ms`.
- **Setting `multicast_to_unicast_all='0'` while keeping `txpower='26 dBm'` (37 min window):**
  - `COM8` (`audio-oskar`): `tx retries` dropped from `13.8%` (`22.5%` at `20 dBm`) → **`6.9%`**, overflows dropped from `+95k / 3 min` → **`0` new in 37 min** (with optional LwIP tuning below).
  - `COM6` (`audio-s3-lazienka`): `tx retries` dropped from `8.5%` → **`6.5%`**, overflows dropped from `+75k / 3 min` → **`0` new in 44 min** (`+1` underrun on plain `c2c8fce`).

## Optional Firmware Follow-Up (LwIP TCP Recovery)

When testing on `COM8` only (not yet committed to
`sdkconfig.amped-esp32s3-n16r8-idf`), these settings kept `audio-oskar`
at **`0` underruns / `0` overflows for 37 straight minutes** even with
`15%` AP `rx drop misc`:

```ini
CONFIG_LWIP_TCP_SACK_OUT=y
CONFIG_LWIP_TCP_OOSEQ_MAX_PBUFS=12   # Kconfig max (default 4 ≈ 32 ms)
CONFIG_LWIP_TCP_RTO_TIME=500         # default 1500 ms
```

Also, consider raising Snapclient `idle_disconnect_s` above `1 s` in the Web UI if brief silence/stalls cause unwanted `Snapclient → Usb → Snapclient` transitions.
