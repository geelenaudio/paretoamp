# Wi-Fi onboarding

The device wants to be on the user's home Wi-Fi (STA mode). Credentials are
**validated before they are saved**. Wrong passwords never reboot and never
tear down the captive AP. The setup hotspot is **open** (no password) so
phones can join and pop a captive sheet. Fresh flash uses SSID
`Geelen-Audio`. After a later AP fallback the SSID is the friendly name
when that name is custom or the device has previously joined STA;
otherwise it stays `Geelen-Audio`.

## States

```mermaid
sequenceDiagram
  participant Phone
  participant AP as Geelen-Audio AP
  participant STA as STA iface
  Phone->>AP: POST /api/wifi/validate
  AP->>STA: probeCredentials (AP stays up)
  alt AUTH_FAIL / NO_AP_FOUND / TIMEOUT
    STA-->>AP: {ok:false, reason}
    AP-->>Phone: stay on portal, show reason
  else got IP
    STA-->>AP: {ok:true, ip}
    Phone->>AP: POST /api/wifi/commit
    AP-->>Phone: persist NVS, reboot
  end
```

```mermaid
stateDiagram-v2
  [*] --> ColdBoot
  ColdBoot --> ApFallback: no SSID or ever_connected_ok=0
  ColdBoot --> StaBootConnect: SSID saved and ever_connected_ok=1
  StaBootConnect --> StaUp: STA got IP (within 10 s)
  StaBootConnect --> ApFallback: 10 s timeout
  StaUp --> StaDisc: WIFI_EVENT_STA_DISCONNECTED
  StaDisc --> StaUp: reconnect ladder
  StaDisc --> ApFallback: ladder exhausted
  ApFallback --> Probing: POST /api/wifi/validate
  Probing --> ApFallback: fail (AP never dropped)
  Probing --> Commit: ok
  Commit --> StaBootConnect: reboot
```

## Root cause of the old cycling

`POST /api/wifi` used to persist then `scheduleRestart(800 ms)`. On boot the
device tried STA for 10 s with **no AP**. Failure flipped to APSTA, which
made Geelen-Audio disappear/reappear so the phone jumped to home Wi-Fi
instead. The reconnect ladder could still poke STA while APSTA was up.

## Validate then commit

- `POST /api/wifi/validate` `{ssid, pass}` does **not** persist. It calls
  `WifiManager::probeCredentials` (timeout **18 s**) while the AP stays up
  and records `probe_ip_` (`out->ip`) in `WifiManager`. A blank `pass`
  keeps the stored password when `ssid` matches the saved STA SSID
  (`wifi.passKeep` on the `/wifi` page). Legacy form `POST /api/wifi`
  still probes with a 12 s window.
- `POST /api/wifi/commit` accepts optional `{ hostname, device_name, snapcast_host, snapcast_port, usb_auto_switch }` (splitting optional `:port` on `snapcast_host`, setting `AudioSource::Usb` when `usb_auto_switch` is true), persists all fields + `wifi_ever_connected_ok` via `commitValidated()`, returns `{ ok, reboot, hostname, redirect_url, ip, ip_url }`, and calls `scheduleRestart(1200)`. 400 if nothing was validated.
- Legacy `POST /api/wifi` (form-encoded) now probes first and only
  persists+reboots on success, returning `{ok:false, reason, detail}` on
  failure so the captive page can show `AUTH_FAIL`. Firmware reason codes
  stay in that form on the portal and in Web UI toasts.

Reason codes: `AUTH_FAIL`, `NO_AP_FOUND`, `ASSOC_FAIL`, `TIMEOUT`, `FAIL`.

## Extended onboarding UI & OS-aware redirect

Both the inline captive portal (`SETUP_HTML` in `idf_http_server.cpp`) and `#/wifi` (`web/pages/wifi.js` + `web/api.js`) follow the saved language or the browser language on first visit, and expose:

- **Hostname** (`[a-z0-9-]`, up to 31 chars) + **Slave friendly name to hostname** toggle/slider + **Friendly name**
- **Snapserver** (`host` or `host:port`, default `1704`)
- **Keep USB soundcard active by default; mute USB when Snapcast, AirPlay 2, DLNA, or Spotify plays** (checked by default on AP onboarding when `supports_usb` is true)

After `commit`, an **8-second** countdown runs (`900 ms` `AbortController` reachability probes starting at `n <= 4`) plus a 1-tap **Copy address** button (`execCommand('copy')` + Clipboard API fallback):
- **Windows (`/Windows/i`):** redirects to `http://<hostname>.local/` (`redirect_url`), displaying `http://<ip>/` as alternate link.
- **Non-Windows (Android, iOS, macOS, Linux):** targets the probed router IP `http://<ip>/` (`ip_url`, avoiding mobile `.local` mDNS issues), displaying `http://<hostname>.local/` as alternate link. *(Note: Android `CaptivePortalLogin` WebView is OS-sandboxed and closes once `Geelen-Audio` drops on reboot — open `http://192.168.4.1/` or `"Open in browser"` in Chrome before saving for seamless in-browser handoff, or use **Copy address** / hold-to-copy.)*

## Cold boot

If an SSID is saved **and** `wifi_ever_connected_ok` is explicitly 0, STA
is skipped and the device goes straight to AP. A missing flag (upgrade
from older firmware) still tries STA once; GOT_IP then sets the flag.

Cold boot waits up to **10 s** for STA GOT_IP, then starts AP fallback.
After STA is up, runtime disconnects use the exponential reconnect ladder
(500 ms … 30 s, six attempts, about 50 s) before AP fallback. Those two
timers are separate.

The exponential reconnect ladder still runs in STA-only mode. It does
**not** run while `ap_running` or while a probe is in progress.

While the fallback AP is up, `ap_auto_reconnect` (default true, NVS
`wifi_ap_rec`, `POST /api/wifi/auto-reconnect`) retries stored STA every
**60 s** when no clients are attached to the AP.

`/api/state.wifi.state` is `idle` | `probing` | `ok` | `failed`.

## STA-mode validate

Calling `POST /api/wifi/validate` from a browser that is already on the
device's STA address will drop that TCP connection: the STA interface
must leave the current AP to try the candidate credentials. Onboarding
through the captive AP is unaffected (the phone stays on Geelen-Audio).
After a failed probe the previous STA config is restored automatically.

## Captive portal (Windows, Android, iOS & Linux) & full UI access

- **DNS responder (`WifiManager::dnsTask_`):** Answers `A` (`1`) / `IN` queries with `192.168.4.1` and returns clean `NOERROR` empty answers (`ANCOUNT=0`) for `AAAA` (`28`) and `HTTPS` (`65`) queries so Windows/Edge/Chrome resolvers do not stall on mismatched records.
- **RFC 8910 DHCP Option 114:** SoftAP advertises `http://192.168.4.1/.well-known/captive-portal`, which serves RFC 8908 `application/captive+json` (`{"captive":true,"user-portal-url":"http://192.168.4.1/setup"}` in AP-only mode, `{"captive":false}` on STA).
- **HTTP captive routing (`idf_http_server.cpp`):**
  - `GET /redirect` & `/fwlink` return `302 Found` → `http://192.168.4.1/setup` in AP-only mode (`CONFIG_HTTPD_MAX_REQ_HDR_LEN=2048`).
  - OS probes (`/generate_204`, `/hotspot-detect.html`, `/connecttest.txt`, `/ncsi.txt`, `/canonical.html`, `/success.txt`, `/check_network_status.txt`) serve `SETUP_HTML` in AP-only mode and canonical "no captive" responses in STA mode.
  - External `Host:` requests in AP-only mode redirect to `http://192.168.4.1/setup`; `GET /` serves `SETUP_HTML` (`Open full controls` links to `/index.html#/overview`, serving the full SPIFFS SPA).

While `Geelen-Audio` is up, the device has no route to the home LAN:

- Snapcast to a snapserver on home Wi-Fi
- mDNS `*.local` (STA-only; use `192.168.4.1`)
- DLNA from a phone that is still on home Wi-Fi

After STA has an IP the firmware runs STA-only and `STA_GOT_IP` stops the
AP. Fallback / onboarding uses **APSTA** (not pure AP) so
`esp_wifi_scan_start` works while the portal is up. The credential probe
also keeps APSTA so the phone stays on the setup SSID.
