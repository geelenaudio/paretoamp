# Operating guide

A practical guide for using Pareto Amp after it is powered on. Flash a
release image with [Using the firmware](using-firmware.md). Pinouts are
under [Hardware variants](hardware/README.md). Internals:
[Architecture](architecture.md).

Fresh-flash defaults depend on the board:

| Board family | Default source | Bluetooth A2DP | USB audio |
| ------------ | -------------- | -------------- | --------- |
| WROVER (Amped 8 MB / 4 MB, Louder) | Bluetooth | yes | no |
| S3 (Amped N8R8 / N16R8, Louder-S3) | USB audio | no | yes |

The 4 MB Amped image has no voice clips. Missing prompts are silent and
do not stop playback.

## What you should hear at boot

Around 3–5 seconds after power-up, boards with voice clips speak two
short prompts:

1. **Wi-Fi connected** or **Wi-Fi not connected**.
2. The mode clip for the current source: Bluetooth, Snapcast, DLNA, or
   the USB ident on S3. Test-tone mode is silent after the Wi-Fi clip.

If voice feedback is off in the Web UI, the device starts silent.

## First-time setup

1. **Power on.** A fresh device has no Wi-Fi credentials, so it starts
   the open hotspot **Geelen-Audio**. After a later fallback, the AP SSID
   is the friendly name when that name is custom or the device has
   previously joined STA; otherwise it stays `Geelen-Audio`.
2. You should hear **Wi-Fi not connected** plus the mode clip, unless
   this is a 4 MB image without voice files.
3. **Connect your phone or laptop** to the setup hotspot (`Geelen-Audio`
   on a fresh flash, or the friendly-name SSID after a later fallback).
   Most systems pop a captive sheet. If yours does not, open
   [http://192.168.4.1/](http://192.168.4.1/).
4. On the setup sheet, pick the home 2.4 GHz SSID, enter the password,
   optionally set hostname / friendly name / Snapserver, and tap
   **Validate & save**. Credentials are probed without dropping the
   hotspot. Wrong passwords stay on the portal.
5. On success the device reboots onto the LAN. Open
   `http://geelen-audio.local/` or the DHCP IP. Rename the hostname on
   **About → Identity** — see [identity.md](identity.md).

Windows with Ethernet plugged in may skip the captive redirect. Open
`http://192.168.4.1/` directly.

## Modes and Auto-Switch

The **Mode** page selects one source. Changing source persists NVS and
**reboots**. The **Test** page runs the on-device generator and meters.
The **Wi-Fi** page validates credentials, power-save, and AP auto-reconnect.
Details: [audio_modes.md](audio_modes.md), [wifi_onboarding.md](wifi_onboarding.md).

| Mode | Who plays | Boards |
| ---- | --------- | ------ |
| Bluetooth | One phone over A2DP | WROVER only |
| USB audio | Computer / phone as a 48 kHz UAC speaker | S3 only |
| Snapcast | Snapserver on the LAN (`:1704`) | all |
| AirPlay | AirPlay 2 on S3, AirPlay 1 / RAOP on WROVER | all |
| Spotify Connect | Spotify app, on-device `cspot` (not every account) | all |
| DLNA | UPnP controller | all |
| Test tone | On-device generator | all |

**Auto-Switch** lets AirPlay, Spotify, or DLNA take over Snapcast in
place. Snapcast then returns after the session ends, the AirPlay idle
timer, or the mute wait. Fresh firmware uses a **4 s** mute / stop grace
and a **120 s** AirPlay idle disconnect. On S3, **USB + Auto-Switch**
keeps the USB sound card as the idle source. Timers live on the
**Audio** page. Encoder details:
[encoder_steering.md](encoder_steering.md).

The Web UI and the captive setup portal offer English, Polish, Japanese, German, French, Spanish, Italian, Dutch, and Chinese. On first visit they follow the browser language; a later choice in the language menu is remembered.

## Encoder

The knob is present only when the board header sets `HAL_HAS_ENCODER=1`:
Louder-WROVER, Amped 4 MB, and Amped-S3 N16R8. Pin maps:
[hal.md](hal.md). Amped-WROVER 8 MB has no encoder because GPIO 13 is
amp enable.

Typical gestures: rotate changes volume, short click mutes, double click
skips on Spotify or USB, hold opens Bluetooth pairing on WROVER or
toggles Master / Active App steering.

## Status LED

WS2812 is optional and pin-mapped per board. Amped 4 MB leaves it off.
N16R8 uses the onboard LED on GPIO 48. Other boards use Sonocotta
`RGB OUT`. Overview → Status LED appears only when the image has a
strip.

## Pairing Bluetooth

WROVER only. The stack stays **one phone**. It is inquiry-visible during
a **3-minute pairing window** after A2DP starts, after the phone
disconnects, or when you tap **Pair new device** on Overview.

1. Put the device in Bluetooth mode. It advertises as the friendly name
   (default `Pareto Amp`).
2. During the pairing window, choose it from the phone.
   - Modern phones often use SSP and never ask for a PIN.
   - Legacy PIN_REQ uses **About → Identity** (default `1234`).
3. On connect you hear **Bluetooth connected**. Music starts after that
   prompt.
4. Phone volume keys move the same 0–100% level as the Web UI.

The last paired phone can reconnect after the window closes.

## Snapcast

1. Run snapserver on the LAN.
2. Set Mode to Snapcast and enter host / port. Default port is `1704`.
3. Saving host/port reconnects without a reboot.

On-device Spotify Connect does not need librespot. Snapcast + librespot
remains available if you prefer that path. Both paths use the same
older Spotify playback method, so an account that cannot play on the
device usually cannot play through librespot either.

## AirPlay and Spotify Connect

Both appear as receivers on the LAN after Wi-Fi is up. Pick the matching
Mode, or leave Auto-Switch on so they can preempt Snapcast or USB.

S3 boards run **AirPlay 2** on port 7000, with PTP grouping and HAP
pairing. Classic RAOP clients can still connect. Regular ESP32 / WROVER
boards run **AirPlay 1 / RAOP** on port 5000. AirPlay 2 stays off those
chips because HAP, PTP, FairPlay, and the buffered receiver are too
heavy for that CPU and RAM budget. The Web UI reads `airplay_version`
from `/api/state` and labels the board accordingly.

On-device Spotify Connect does **not** work with every Spotify account.
Discovery and login can succeed even when playback cannot. Spotify is
phasing out the older audio-key method this receiver uses. Accounts that
still receive those keys can play. Newer accounts, and some accounts
that have not used a compatible device recently, typically connect and
then skip every track. The serial log then shows `Failed to get audio
key`. There is no firmware setting that restores playback for a blocked
account. Use an older account that still plays, or play Spotify on a
phone or computer and send that audio over AirPlay, USB, Bluetooth, or
Snapcast.

## DLNA / UPnP

Dedicated DLNA mode starts the renderer even when background
advertisement (`dlna_on`) is off. The Mode page toggle keeps DLNA
visible while another source is selected. Test-tone mode leaves the
renderer stopped. Choose the device in a controller app and press Play.
A Play that arrives during the boot clip waits for the prompt to finish.

## Troubleshooting

### No boot prompts

- Voice feedback may be off.
- The 4 MB image ships without voice MP3s.
- Check the serial log for `voice-fb` or `voice-cache` warnings.

### Bluetooth connects but there is no music

- Confirm you heard **Bluetooth connected**.
- Check the serial log for `A2DP Audio state: 1`.
- Wait for the boot pair to finish.

### `192.168.4.1` does not load

- Confirm the phone is on the setup hotspot (`Geelen-Audio` or the
  friendly-name SSID), not home Wi-Fi. Turn cellular data off during setup.
- Open `http://192.168.4.1/` directly if the captive sheet does not
  appear.

### Wi-Fi keeps falling back to the AP

- Re-enter the password on the setup page.
- ESP32 is 2.4 GHz only.
- Prefer AP channels 1 / 6 / 11 if the ESP32 region is locked to 1–11.

### Sound is glitchy

- Snapcast jitter is usually the network. Wired backhaul helps.
- Bluetooth pulsing is often Wi-Fi coexistence. Move the device or
  change the AP channel.

### Mode change did not take effect

Mode changes reboot the device. Wait about **15 seconds** and reload the
Web UI.

### Spotify Connect appears, but tracks skip

- The speaker can show up in the Spotify app even when this account
  cannot play on the device.
- Check the serial log for `Failed to get audio key` after
  `Received packet, command: 14`. That is Spotify refusing the track
  key, not a Wi-Fi or volume problem.
- Try an older Spotify account. If that account plays, the firmware is
  fine and the first account is blocked from this playback method.
- Play Spotify on a phone or computer and send the audio over AirPlay,
  USB, Bluetooth, or Snapcast.
