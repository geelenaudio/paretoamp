# Web UI

Source tree for the SPA served from SPIFFS. No build step; the assets here are
the assets that run, only gzipped on the way into the SPIFFS image.

## Layout

```
web/
├── index.html       — shell page, loaded once
├── app.css          — design tokens + base styles
├── app.js           — SPA bootstrap (mounts router + page switcher)
├── router.js        — History API router (`/mode`, `/dsp`, …)
├── api.js           — thin fetch wrappers with legacy fallbacks
├── i18n.js          — language runtime; loads one `/locales/<lang>.js`
├── locales/         — per-language UI catalogs
├── vendor/
│   └── htm-preact.mjs   — Preact + HTM standalone bundle (~13 kB / ~6 kB gz)
├── pages/
│   ├── overview.js
│   ├── mode.js
│   ├── audio.js
│   ├── dsp.js
│   ├── test.js
│   ├── wifi.js
│   ├── reset.js
│   ├── logs.js
│   └── about.js
├── components/      — shared UI bits (populated in later phases)
├── api/             — OpenAPI spec (added in Phase 1b)
└── docs/            — Swagger UI bundle (added in Phase 1b)
```

Each page is a Preact component default-exported from its file. The shell
dynamic-`import()`s the page on navigation, so the first paint only pulls
`index.html`, `app.css`, `app.js`, `router.js`, `api.js`, `i18n.js`,
the active `/locales/<lang>.js` catalog, and `vendor/htm-preact.mjs`.
Clicking a nav item streams in that page's module. Catalogs are split
so a language pack stays small enough for the device to send inline.

## Building & flashing

The firmware looks for assets at `/spiffs/web/<path>.gz` (and falls back to the
plain file if a `.gz` isn't present). `scripts/build_web.py` is wired into
`platformio.ini` as a pre-build hook and:

1. Walks `web/**`
2. Gzip-level-9 compresses each text asset into `data/web/<same-path>.gz`
3. Copies binary assets verbatim
4. Prunes orphaned files in `data/web/` whose source has been removed

After the hook runs, build and flash the filesystem:

```
pio run -t buildfs -e amped-esp32-idf     # produce the SPIFFS image
pio run -t uploadfs -e amped-esp32-idf    # flash SPIFFS only (keeps app)
```

If you change SPA code, run `uploadfs` again — the SPIFFS partition and the
app partition are independent, so you don't need to reflash firmware just to
iterate on the UI.

## Local preview

The SPA talks to `/api/*` on the device. For standalone UI work, run the
mock device. It serves `web/` and a mutable in-memory API, including the
state and log SSE streams:

```
python3 scripts/mock_device.py
# browse http://127.0.0.1:8080
```

The mock presents an S3-class device (USB, AirPlay 2, Spotify, no Bluetooth)
with sample Wi-Fi, EQ, presets, meters, and logs. Mode changes apply
immediately so pages can be exercised without a reboot. Pass
`--airplay-version 1` to preview the WROVER AirPlay 1 labels. The captive
setup page is at `http://127.0.0.1:8080/setup`.

A plain `python3 -m http.server` in `web/` still renders the shell, but
API calls 404 and pages stay on their loading state.
