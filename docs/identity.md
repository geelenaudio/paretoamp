# Device identity

Friendly name, DHCP/mDNS hostname, and optional Wi-Fi / Bluetooth MAC
overrides. All three are stored in NVS (`geelen` namespace) and exposed on
the SPA About page, `GET/POST /api/identity`, and `POST /api/device-name`.

## Fields

**Device name** (`dev_name`, max 31 UTF-8 bytes plus NUL). Factory default
`Pareto Amp`. Shown in the SPA, Bluetooth GAP advertising, DLNA friendly
name, and the mDNS **instance**. Changing it applies live: GAP name,
mDNS instance, and the SSE state snapshot update without a reboot. Phones
may keep the old Bluetooth name until they re-pair.

**Hostname** (`hostname`). DNS LDH label: `[a-z0-9-]{1,31}`, no leading or
trailing hyphen. Used as the STA DHCP hostname and the mDNS A record, so
the SPA is at `http://<hostname>.local/` on clients that speak mDNS.
If the NVS value is empty, firmware slugs the device name (lowercase,
spaces to `-`, other punctuation stripped). The factory name `Pareto Amp`
is a special case: it is **not** slugged to `pareto-amp`. The hostname
stays `geelen-audio` so mDNS remains `http://geelen-audio.local/`. User-
chosen names (for example `Kitchen`) still slug as today (`kitchen`).
Empty or invalid slugs also fall back to `geelen-audio`.
`POST /api/identity` with `hostname: null` or `""` clears the override
so later renames of the friendly name re-derive the slug.

**STA / BT MAC**. Optional 6-byte blobs. Absent means factory (eFuse).
Custom values must be unicast (not multicast, not all-zero / all-ones);
firmware forces the locally-administered bit (`mac[0] |= 0x02`). STA and
BT must differ. SoftAP MAC stays IDF-derived from STA. Before first Wi-Fi onboarding (`wifi_ever=false` / blank SSID), the setup SoftAP advertises `Geelen-Audio`; once onboarded (`WifiManager::resolveApSsid_`), fallback AP mode advertises the device's **Friendly name** (up to 32 bytes).

MAC changes are applied with `esp_iface_mac_addr_set` **before** Wi-Fi
and Bluetooth init, so they require a reboot. `POST /api/identity`
returns `reboot: true` and restarts. Reverting is `sta_mac` / `bt_mac`
set to JSON `null`. Factory reset clears overrides with the rest of NVS.

Changing the BT MAC (or the GAP name, for some phones) requires
re-pairing. Changing the STA MAC usually gets a new DHCP lease.

## mDNS

The vendored ESP-IDF `mdns` component acts as responder for `_http._tcp:80`
plus active protocol announcements (`_spotify-connect._tcp:80` via `cspot`,
`_airplay._tcp` / `_raop._tcp:7000` via AirPlay), started on `EV_WIFI_UP`
(STA has an IP) and stopped on Wi-Fi down or AP fallback. It does not run
on the captive onboarding AP (that would fight captive DNS). Live hostname
/ instance renames call `mdns_hostname_set` / `mdns_instance_name_set`.

A `90 s` periodic `esp_timer` (`EV_MDNS_ANNOUNCE` in `idf_mdns.cpp`) silently
re-announces `_http._tcp` and `_spotify-connect._tcp` via
`mdns_service_port_set(..., 80)` (`include_ip = true`) so Android DNS-SD /
Spotify Connect clients keep the speaker cached across ESP-IDF's `120 s`
SRV/A TTL without toggling client Wi-Fi.

Task and allocations are in PSRAM (`CONFIG_MDNS_TASK_CREATE_FROM_SPIRAM`,
`CONFIG_MDNS_MEMORY_ALLOC_SPIRAM`), priority 1, Core 0, max 10 services.
That keeps internal DRAM for Wi-Fi + audio + httpd. There is no querier and no
console CLI.

## API

- `POST /api/device-name` `{ "name": "Kitchen" }` — friendly name only, live.
- `GET /api/identity` — name, hostname, `hostname_custom`, mDNS URL, MAC
  current/factory/overridden for STA, AP, BT.
- `POST /api/identity` — any of `name`, `hostname`, `sta_mac`, `bt_mac`.
- `GET /api/state` includes `identity` without MAC fields (SSE cadence).
- `GET /api/system/identity` includes the full `identity` object plus the
  legacy `net.sta_mac` / `net.bt_mac` strings.

Invalid hostname or MAC returns 400 and does not reboot.
