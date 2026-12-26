// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors
//
// ESP-IDF HTTP server implementation (esp_http_server)
//
// Layout:
//   - Static assets in /spiffs/web/...       (served by handle_static)
//   - REST API at /api/*                     (Phase 1 collapses these)
//
// Static assets are pre-gzipped at build time by scripts/build_web.py, so the
// handler serves `<path>.gz` with `Content-Encoding: gzip` whenever the
// gzipped variant exists; it falls back to the plain file otherwise. This
// keeps both the SPIFFS footprint small and the transport wire-efficient.

#include "idf_http_server.h"
#include "idf_airplay.h"
#include "idf_spotify.h"
#include "idf_api.h"
#include "idf_config_manager.h"
#include "idf_dlna.h"
#include "idf_logs.h"
#include "idf_state_stream.h"
#include "idf_wifi_manager.h"
#include "hal/hal_board.h"

#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "cJSON.h"

#include <atomic>
#include <cstring>
#include <strings.h>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

namespace geelen_idf {

static const char* TAG = "HTTP";

// Singleton pointer set in HttpServer::begin so static URI handlers (which
// only get user_ctx = ConfigManager*) can also see the Wi-Fi state. It is
// only used for read-only `isApOnly()` probing — never owned here.
static WifiManager* s_wifi = nullptr;

// Schedule a graceful restart (no-op if already scheduled). Lives here rather
// than in idf_api.cpp so both the legacy handlers and the new JSON handlers
// call into the same implementation. Declared non-static so idf_api.cpp can
// forward-declare and reach it.
void scheduleRestart(unsigned delay_ms);

// Fallback HTML shown when /spiffs/web/index.html(.gz) is missing — e.g. a
// freshly flashed device that hasn't had `pio run -t uploadfs` yet. Kept
// intentionally tiny (<1 KB) so it fits inside a single TCP segment.
static const char FALLBACK_INDEX_HTML[] = R"raw(<!DOCTYPE html><html><head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Pareto Amp (bootstrap)</title>
<style>body{font:14px/1.5 system-ui;background:#16181A;color:#FFFCF2;margin:0;padding:2rem;}
a{color:#8aa890}code{background:#24282c;padding:2px 6px;border-radius:4px;font-family:ui-monospace,monospace}</style>
</head><body>
<h1>Pareto Amp — SPIFFS not loaded</h1>
<p>The firmware is running but the SPA assets are missing from SPIFFS. Upload them with:</p>
<p><code>pio run -t uploadfs -e amped-esp32-idf</code></p>
<p>Legacy API probes: <a href="/api/status">/api/status</a></p>
</body></html>)raw";

// Wi‑Fi onboarding portal shown on OS captive-portal probe URLs while the
// device runs the AP fallback. `/` itself serves the full SPA. Self-contained
// so it works even when SPIFFS is empty / not yet uploaded. Posts form-encoded
// creds to `POST /api/wifi`, reads nearby SSIDs from `GET /api/wifi/scan`.
// UI copy follows the saved `ga-lang` choice or the browser language; firmware
// reason codes such as AUTH_FAIL are shown as received.
static const char SETUP_HTML[] = R"raw(<!DOCTYPE html><html lang="en"><head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Pareto Amp — Wi-Fi setup</title>
<style>
:root{color-scheme:dark}
*{box-sizing:border-box}
body{margin:0;padding:0;background:#16181A;color:#FFFCF2;font:15px/1.45 system-ui,-apple-system,Segoe UI,Roboto,sans-serif}
main{max-width:480px;margin:0 auto;padding:24px;visibility:hidden}
main.ready{visibility:visible}
h1{font-size:22px;margin:0 0 4px;letter-spacing:.2px}
.sub{color:#DEDCD4;margin:0 0 20px;font-size:14px}
.card{background:#1c1f22;border:1px solid #32383e;border-radius:10px;padding:18px;margin-bottom:14px}
label{display:block;font-size:13px;color:#DEDCD4;margin:14px 0 6px}
label:first-child{margin-top:0}
input,select{width:100%;padding:11px 12px;border-radius:8px;border:1px solid #434a52;background:#24282c;color:#FFFCF2;font:inherit}
input:focus,select:focus{outline:none;border-color:#8aa890}
button{width:100%;padding:12px 14px;border-radius:8px;border:none;background:#8aa890;color:#FFFCF2;font:inherit;font-weight:600;cursor:pointer;margin-top:18px}
button[disabled]{opacity:.55;cursor:default}
.row{display:flex;gap:8px;align-items:center}
.row button{margin:0;flex:0 0 auto;background:#24282c;color:#FFFCF2;width:auto;padding:11px 14px}
.langrow{display:flex;align-items:center;justify-content:flex-end;gap:8px;margin:0 0 14px}
.langrow label{margin:0;white-space:nowrap}
.langrow select{width:auto;min-width:9.5em;padding:8px 10px}
.bar{display:inline-block;width:36px;height:6px;background:#24282c;border-radius:3px;vertical-align:middle;margin-left:6px;overflow:hidden}
.bar i{display:block;height:100%;background:#8aa890}
.muted{color:#DEDCD4;font-size:13px}
.err{color:#ef9a9a;font-size:13px;margin-top:6px;min-height:1.2em}
.busy{display:none;text-align:center;padding:20px}
.busy.show{display:block}
.spinner{width:28px;height:28px;border:3px solid #32383e;border-top-color:#8aa890;border-radius:50%;animation:spin 1s linear infinite;margin:0 auto 10px}
@keyframes spin{to{transform:rotate(360deg)}}
.lock{color:#DEDCD4;margin-left:6px}
.swrow{display:flex;align-items:center;gap:10px;margin:14px 0 4px;cursor:pointer;font-size:13px;color:#FFFCF2}
.sw{position:relative;display:inline-block;width:40px;height:22px;flex:0 0 auto}
.sw input{opacity:0;width:0;height:0;position:absolute}
.sw i{position:absolute;inset:0;background:#32383e;border-radius:999px;transition:.15s}
.sw i:before{content:"";position:absolute;left:3px;top:3px;width:16px;height:16px;border-radius:50%;background:#FFFCF2;transition:.15s}
.sw input:checked+i{background:#8aa890}
.sw input:checked+i:before{transform:translateX(18px)}
input[readonly]{opacity:.7}
</style></head><body>
<main id="page">
  <div class="langrow">
    <label for="lang" data-i18n="lang">Language</label>
    <select id="lang" aria-label="Language"><option value="en">English</option><option value="pl">Polski</option><option value="ja">日本語</option><option value="de">Deutsch</option><option value="fr">Français</option><option value="es">Español</option><option value="it">Italiano</option><option value="nl">Nederlands</option><option value="zh">中文</option></select>
  </div>
  <h1 data-i18n="h1">Wi-Fi &amp; Device Setup</h1>
  <p class="sub" data-i18n="sub">Connect to Wi-Fi, set the amplifier name / <code>.local</code> address, and configure Snapserver &amp; USB Auto-Switch.</p>
  <form id="f" class="card" autocomplete="off">
    <label for="ssid"><span data-i18n="network">Network</span> <span id="status" class="muted"></span></label>
    <div class="row">
      <select id="ssid" name="ssid"><option value="">Scanning…</option></select>
      <button type="button" id="rescan" title="Rescan">↻</button>
      <button type="button" id="manual" title="Type SSID manually">A</button>
    </div>
    <input id="ssid_text" name="ssid_text" placeholder="Network name" style="display:none;margin-top:8px" />
    <label for="pass" data-i18n="pass">Password</label>
    <input id="pass" name="pass" type="password" autocomplete="new-password" />
    <label for="host"><span data-i18n="host">Hostname</span> <span class="muted" id="hosthint"></span></label>
    <input id="host" name="host" maxlength="31" placeholder="e.g. living-room" />
    <label class="swrow">
      <span class="sw"><input type="checkbox" id="slave" checked /><i></i></span>
      <span data-i18n="slave">Slave friendly name to hostname</span>
    </label>
    <label for="dname" data-i18n="dname">Friendly name</label>
    <input id="dname" name="dname" maxlength="31" placeholder="Pareto Amp" readonly />
    <label for="snap"><span data-i18n="snap">Snapserver</span> <span class="muted" data-i18n="snapOpt">(optional, host or host:port)</span></label>
    <input id="snap" name="snap" maxlength="63" placeholder="192.168.0.152" />
    <label class="swrow" id="usb_asw_row">
      <span class="sw"><input type="checkbox" id="usb_asw" checked /><i></i></span>
      <span data-i18n="usb">Keep USB soundcard active by default; mute USB when Snapcast, AirPlay 2, DLNA, or Spotify plays</span>
    </label>
    <div id="err" class="err"></div>
    <button id="save" type="submit" data-i18n="save">Validate &amp; save</button>
  </form>
  <div id="busy" class="card busy">
    <div class="spinner"></div>
    <div id="busymsg">Checking credentials…</div>
    <p class="muted" id="reconnect"></p>
    <p id="altwrap" class="muted" style="display:none;margin-top:6px"></p>
    <button type="button" id="copybtn" style="margin-top:12px;background:#24282c;border:1px solid #434a52">Copy address</button>
    <p id="cna_hint" class="muted" style="display:none;margin-top:10px;font-size:12px"></p>
  </div>
  <p id="foot" class="muted" style="margin-top:16px"></p>
</main>
<script>
(function(){
  var LANGS=[{"id":"en","native":"English"},{"id":"pl","native":"Polski"},{"id":"ja","native":"日本語"},{"id":"de","native":"Deutsch"},{"id":"fr","native":"Français"},{"id":"es","native":"Español"},{"id":"it","native":"Italiano"},{"id":"nl","native":"Nederlands"},{"id":"zh","native":"中文"}];
  var I18N={"en":{"lang":"Language","network":"Network","scanning":"Scanning…","rescan":"Rescan","manual":"Type SSID manually","ssidPh":"Network name (SSID)","pass":"Password","host":"Hostname","hostPh":"e.g. living-room","slave":"Slave friendly name to hostname","dname":"Friendly name","snapOpt":"(optional, host or host:port)","usb":"Keep USB soundcard active by default; mute USB when Snapcast, AirPlay 2, DLNA, or Spotify plays","save":"Validate & save","noNets":"No networks found","pickErr":"Pick or type a network name first.","hostErr":"Hostname must be 1–31 chars [a-z0-9-], no leading/trailing hyphen.","valOk":"Credentials validated. Saving and rebooting…","valFail":"Validate failed: {msg}","title":"Pareto Amp — Wi-Fi setup","h1":"Wi-Fi & Device Setup","sub":"Connect to Wi-Fi, set the amplifier name / .local address, and configure Snapserver & USB Auto-Switch.","snap":"Snapserver","checking":"Checking credentials…","reconnect":"Reconnecting to {ssid} — opening {url} in {n} s.","yourNet":"your network","device":"device","alsoAt":"Also at: {url}","copy":"Copy address","copied":"Copied: {url}","cna":"On Android/iOS, hold-to-copy or tap {copy}, then open it in Chrome/Safari if this Wi-Fi popup closes.","openFull":"Open full controls","foot":"{full} — volume, EQ, audio routing, and the rest of the amp UI at 192.168.4.1.","scanFail":"Scan failed","nearby":"{n} nearby"},"pl":{"lang":"Język","network":"Sieć","scanning":"Skanowanie…","rescan":"Skanuj ponownie","manual":"Wpisz SSID ręcznie","ssidPh":"Nazwa sieci (SSID)","pass":"Hasło","host":"Nazwa hosta","hostPh":"np. salon","slave":"Powiąż przyjazną nazwę z nazwą hosta","dname":"Przyjazna nazwa","snapOpt":"(opcjonalne, host lub host:port)","usb":"Domyślnie utrzymuj kartę USB aktywną; wycisz USB, gdy gra Snapcast, AirPlay 2, DLNA lub Spotify","save":"Sprawdź i zapisz","noNets":"Nie znaleziono sieci","pickErr":"Najpierw wybierz lub wpisz nazwę sieci.","hostErr":"Nazwa hosta musi mieć 1–31 znaków [a-z0-9-] bez myślnika na początku/końcu.","valOk":"Dane poprawne. Zapisywanie i restart…","valFail":"Błąd weryfikacji: {msg}","title":"Pareto Amp — konfiguracja Wi-Fi","h1":"Konfiguracja Wi-Fi i urządzenia","sub":"Połącz z Wi-Fi, ustaw nazwę wzmacniacza / adres .local oraz skonfiguruj Snapserver i automatyczne przełączanie USB.","snap":"Snapserver","checking":"Sprawdzanie danych logowania…","reconnect":"Ponowne łączenie z {ssid} — otwieranie {url} za {n} s.","yourNet":"Twoją sieć","device":"urządzenie","alsoAt":"Także pod adresem: {url}","copy":"Kopiuj adres","copied":"Skopiowano: {url}","cna":"Na Androidzie/iOS przytrzymaj, aby skopiować, lub stuknij {copy}, a potem otwórz adres w Chrome/Safari, jeśli to okno Wi-Fi się zamknie.","openFull":"Otwórz pełne sterowanie","foot":"{full} — głośność, EQ, routing audio i reszta interfejsu wzmacniacza pod adresem 192.168.4.1.","scanFail":"Skanowanie nie powiodło się","nearby":"{n} w pobliżu"},"ja":{"lang":"言語","network":"ネットワーク","scanning":"スキャン中…","rescan":"再スキャン","manual":"SSID を手入力","ssidPh":"ネットワーク名（SSID）","pass":"パスワード","host":"ホスト名","hostPh":"例: living-room","slave":"デバイス名をホスト名にする","dname":"表示名","snapOpt":"（任意、host または host:port）","usb":"既定で USB サウンドカードを有効のままにし、Snapcast、AirPlay 2、DLNA、Spotify の再生時は USB をミュートする","save":"検証して保存","noNets":"ネットワークが見つかりません","pickErr":"先にネットワーク名を選ぶか入力してください。","hostErr":"ホスト名は 1–31 文字 [a-z0-9-] で、先頭/末尾のハイフンは不可です。","valOk":"認証情報を検証しました。保存して再起動します…","valFail":"検証に失敗: {msg}","title":"Pareto Amp — Wi-Fi 設定","h1":"Wi-Fi と機器の設定","sub":"Wi-Fi に接続し、アンプ名 / .local アドレスを設定して、Snapserver と USB 自動切替を構成します。","snap":"Snapserver","checking":"認証情報を確認しています…","reconnect":"{ssid} に再接続しています。{n} 秒後に {url} を開きます。","yourNet":"ご利用のネットワーク","device":"機器","alsoAt":"別のアドレス: {url}","copy":"アドレスをコピー","copied":"コピーしました: {url}","cna":"Android/iOS では長押しでコピーするか {copy} をタップし、この Wi-Fi ポップアップが閉じたら Chrome/Safari で開いてください。","openFull":"すべての操作を開く","foot":"{full} — 音量、EQ、音声ルーティングなど、アンプ UI の残りは 192.168.4.1 にあります。","scanFail":"スキャンに失敗しました","nearby":"近くに {n} 件"},"de":{"lang":"Sprache","network":"Netz","scanning":"Suche…","rescan":"Erneut suchen","manual":"SSID manuell eingeben","ssidPh":"Netzname (SSID)","pass":"Passwort","host":"Hostname","hostPh":"z. B. living-room","slave":"Anzeigename als Hostname verwenden","dname":"Anzeigename","snapOpt":"(optional, Host oder Host:Port)","usb":"USB-Soundkarte standardmäßig aktiv lassen; USB stummschalten, wenn Snapcast, AirPlay 2, DLNA oder Spotify spielt","save":"Prüfen und speichern","noNets":"Keine Netze gefunden","pickErr":"Wählen oder geben Sie zuerst einen Netznamen ein.","hostErr":"Hostname muss 1–31 Zeichen [a-z0-9-] sein, ohne führenden/abschließenden Bindestrich.","valOk":"Zugangsdaten geprüft. Speichern und Neustart…","valFail":"Prüfung fehlgeschlagen: {msg}","title":"Pareto Amp — WLAN-Einrichtung","h1":"WLAN- und Geräteeinrichtung","sub":"Mit dem WLAN verbinden, Verstärkername / .local-Adresse setzen und Snapserver sowie USB-Auto-Switch einrichten.","snap":"Snapserver","checking":"Zugangsdaten werden geprüft…","reconnect":"Erneute Verbindung mit {ssid} — {url} wird in {n} s geöffnet.","yourNet":"Ihr Netz","device":"Gerät","alsoAt":"Auch unter: {url}","copy":"Adresse kopieren","copied":"Kopiert: {url}","cna":"Auf Android/iOS lange drücken zum Kopieren oder {copy} tippen und die Adresse in Chrome/Safari öffnen, falls dieses WLAN-Fenster schließt.","openFull":"Vollständige Steuerung öffnen","foot":"{full} — Lautstärke, EQ, Audio-Routing und die übrige Verstärker-UI unter 192.168.4.1.","scanFail":"Suche fehlgeschlagen","nearby":"{n} in der Nähe"},"fr":{"lang":"Langue","network":"Réseau","scanning":"Recherche…","rescan":"Relancer la recherche","manual":"Saisir le SSID manuellement","ssidPh":"Nom du réseau (SSID)","pass":"Mot de passe","host":"Nom d’hôte","hostPh":"ex. living-room","slave":"Utiliser le nom de l’appareil comme nom d’hôte","dname":"Nom convivial","snapOpt":"(optionnel, hôte ou hôte:port)","usb":"Garder la carte son USB active par défaut ; couper l’USB lorsque Snapcast, AirPlay 2, DLNA ou Spotify joue","save":"Valider et enregistrer","noNets":"Aucun réseau trouvé","pickErr":"Choisissez ou saisissez d’abord un nom de réseau.","hostErr":"Le nom d’hôte doit faire 1–31 caractères [a-z0-9-], sans tiret initial/final.","valOk":"Identifiants validés. Enregistrement et redémarrage…","valFail":"Échec de la validation : {msg}","title":"Pareto Amp — configuration Wi-Fi","h1":"Configuration Wi-Fi et appareil","sub":"Connectez-vous au Wi-Fi, définissez le nom de l’ampli / l’adresse .local, et configurez Snapserver et le basculement USB.","snap":"Snapserver","checking":"Vérification des identifiants…","reconnect":"Reconnexion à {ssid} — ouverture de {url} dans {n} s.","yourNet":"votre réseau","device":"appareil","alsoAt":"Aussi à : {url}","copy":"Copier l’adresse","copied":"Copié : {url}","cna":"Sur Android/iOS, maintenez pour copier ou touchez {copy}, puis ouvrez l’adresse dans Chrome/Safari si cette fenêtre Wi-Fi se ferme.","openFull":"Ouvrir les commandes complètes","foot":"{full} — volume, EQ, routage audio et le reste de l’interface de l’ampli sur 192.168.4.1.","scanFail":"Échec de la recherche","nearby":"{n} à proximité"},"es":{"lang":"Idioma","network":"Red","scanning":"Explorando…","rescan":"Volver a explorar","manual":"Escribir SSID manualmente","ssidPh":"Nombre de red (SSID)","pass":"Contraseña","host":"Nombre de host","hostPh":"p. ej. living-room","slave":"Usar el nombre del dispositivo como nombre de host","dname":"Nombre descriptivo","snapOpt":"(opcional, host o host:puerto)","usb":"Mantener la tarjeta USB activa por defecto; silenciar USB cuando suene Snapcast, AirPlay 2, DLNA o Spotify","save":"Validar y guardar","noNets":"No se encontraron redes","pickErr":"Elija o escriba primero un nombre de red.","hostErr":"El nombre de host debe tener 1–31 caracteres [a-z0-9-], sin guion inicial/final.","valOk":"Credenciales validadas. Guardando y reiniciando…","valFail":"Validación fallida: {msg}","title":"Pareto Amp — configuración Wi-Fi","h1":"Configuración de Wi-Fi y dispositivo","sub":"Conéctese al Wi-Fi, defina el nombre del amplificador / la dirección .local y configure Snapserver y el cambio automático USB.","snap":"Snapserver","checking":"Comprobando credenciales…","reconnect":"Reconectando a {ssid}: se abrirá {url} en {n} s.","yourNet":"su red","device":"dispositivo","alsoAt":"También en: {url}","copy":"Copiar dirección","copied":"Copiado: {url}","cna":"En Android/iOS, mantenga pulsado para copiar o toque {copy} y ábrala en Chrome/Safari si se cierra esta ventana de Wi-Fi.","openFull":"Abrir controles completos","foot":"{full}: volumen, EQ, enrutado de audio y el resto de la interfaz del amplificador en 192.168.4.1.","scanFail":"Error al explorar","nearby":"{n} cercanas"},"it":{"lang":"Lingua","network":"Rete","scanning":"Scansione…","rescan":"Riesegui scansione","manual":"Digita SSID manualmente","ssidPh":"Nome rete (SSID)","pass":"Password","host":"Hostname","hostPh":"es. living-room","slave":"Usa il nome del dispositivo come hostname","dname":"Nome descrittivo","snapOpt":"(opzionale, host o host:porta)","usb":"Mantieni la scheda USB attiva per impostazione predefinita; silenzia USB quando suona Snapcast, AirPlay 2, DLNA o Spotify","save":"Convalida e salva","noNets":"Nessuna rete trovata","pickErr":"Scegli o digita prima un nome di rete.","hostErr":"L’hostname deve essere di 1–31 caratteri [a-z0-9-], senza trattino iniziale/finale.","valOk":"Credenziali convalidate. Salvataggio e riavvio…","valFail":"Convalida non riuscita: {msg}","title":"Pareto Amp — configurazione Wi-Fi","h1":"Configurazione Wi-Fi e dispositivo","sub":"Collegati al Wi-Fi, imposta il nome dell’amplificatore / l’indirizzo .local e configura Snapserver e lo switch automatico USB.","snap":"Snapserver","checking":"Verifica delle credenziali…","reconnect":"Riconnessione a {ssid}: apertura di {url} tra {n} s.","yourNet":"la tua rete","device":"dispositivo","alsoAt":"Anche su: {url}","copy":"Copia indirizzo","copied":"Copiato: {url}","cna":"Su Android/iOS tieni premuto per copiare o tocca {copy}, poi aprilo in Chrome/Safari se questa finestra Wi-Fi si chiude.","openFull":"Apri i controlli completi","foot":"{full}: volume, EQ, instradamento audio e il resto dell’interfaccia dell’amplificatore su 192.168.4.1.","scanFail":"Scansione non riuscita","nearby":"{n} nelle vicinanze"},"nl":{"lang":"Taal","network":"Netwerk","scanning":"Scannen…","rescan":"Opnieuw scannen","manual":"SSID handmatig typen","ssidPh":"Netwerknaam (SSID)","pass":"Wachtwoord","host":"Hostnaam","hostPh":"bijv. living-room","slave":"Apparaatnaam als hostnaam gebruiken","dname":"Weergavenaam","snapOpt":"(optioneel, host of host:poort)","usb":"USB-geluidskaart standaard actief houden; USB dempen wanneer Snapcast, AirPlay 2, DLNA of Spotify speelt","save":"Valideren en opslaan","noNets":"Geen netwerken gevonden","pickErr":"Kies of typ eerst een netwerknaam.","hostErr":"Hostnaam moet 1–31 tekens [a-z0-9-] zijn, zonder koppelteken aan begin/einde.","valOk":"Inloggegevens gevalideerd. Opslaan en opnieuw starten…","valFail":"Validatie mislukt: {msg}","title":"Pareto Amp — wifi-installatie","h1":"Wifi- en apparaatinstallatie","sub":"Verbind met wifi, stel de versterkernaam / het .local-adres in en configureer Snapserver en USB Auto-Switch.","snap":"Snapserver","checking":"Inloggegevens controleren…","reconnect":"Opnieuw verbinden met {ssid} — {url} wordt over {n} s geopend.","yourNet":"uw netwerk","device":"apparaat","alsoAt":"Ook op: {url}","copy":"Adres kopiëren","copied":"Gekopieerd: {url}","cna":"Op Android/iOS houdt u ingedrukt om te kopiëren of tikt u op {copy}, en opent u het adres in Chrome/Safari als dit wifi-venster sluit.","openFull":"Volledige bediening openen","foot":"{full} — volume, EQ, audiorouting en de rest van de versterker-UI op 192.168.4.1.","scanFail":"Scannen mislukt","nearby":"{n} in de buurt"},"zh":{"lang":"语言","network":"网络","scanning":"正在扫描…","rescan":"重新扫描","manual":"手动输入 SSID","ssidPh":"网络名称（SSID）","pass":"密码","host":"主机名","hostPh":"例如 living-room","slave":"将设备名称用作主机名","dname":"显示名称","snapOpt":"（可选，主机或 主机:端口）","usb":"默认保持 USB 声卡启用；当 Snapcast、AirPlay 2、DLNA 或 Spotify 播放时将 USB 静音","save":"验证并保存","noNets":"未找到网络","pickErr":"请先选择或输入网络名称。","hostErr":"主机名须为 1–31 个字符 [a-z0-9-]，且不能以连字符开头或结尾。","valOk":"凭据已验证。正在保存并重启…","valFail":"验证失败：{msg}","title":"Pareto Amp — Wi-Fi 设置","h1":"Wi-Fi 与设备设置","sub":"连接 Wi-Fi，设置功放名称 / .local 地址，并配置 Snapserver 与 USB 自动切换。","snap":"Snapserver","checking":"正在检查凭据…","reconnect":"正在重新连接到 {ssid} — {n} 秒后打开 {url}。","yourNet":"您的网络","device":"设备","alsoAt":"也可访问：{url}","copy":"复制地址","copied":"已复制：{url}","cna":"在 Android/iOS 上，长按复制或点按 {copy}；如果此 Wi-Fi 弹窗关闭，请在 Chrome/Safari 中打开。","openFull":"打开完整控制","foot":"{full} — 音量、EQ、音频路由以及功放界面的其余功能位于 192.168.4.1。","scanFail":"扫描失败","nearby":"附近 {n} 个"}};
  var LANG_IDS={};
  LANGS.forEach(function(item){LANG_IDS[item.id]=1});
  var lang='en';
  var lastScan=null;
  var lastNearby=0;
  var scanState='idle';
  var copyUrl='';
  var copyTimer=null;
  var currentSsid='';
  var currentUrl='';
  var currentAlt='';
  var countdown=8;
  function norm(tag){
    if(!tag)return '';
    var t=String(tag).toLowerCase().replace(/_/g,'-');
    if(LANG_IDS[t])return t;
    var base=t.split('-')[0];
    if(base==='zh')return 'zh';
    return LANG_IDS[base]?base:'';
  }
  function detect(){
    try{
      var saved=localStorage.getItem('ga-lang');
      if(LANG_IDS[saved])return saved;
    }catch(e){}
    var list=(navigator.languages&&navigator.languages.length)?navigator.languages:[navigator.language];
    for(var i=0;i<list.length;i++){
      var hit=norm(list[i]);
      if(hit)return hit;
    }
    return 'en';
  }
  function t(key,vars){
    var pack=I18N[lang]||I18N.en;
    var str=(pack&&pack[key])||(I18N.en&&I18N.en[key])||key;
    if(vars)str=str.replace(/\{(\w+)\}/g,function(_,k){return vars[k]!=null?String(vars[k]):''});
    return str;
  }
  function fill(el,key,nodes){
    if(!el)return;
    var str=t(key);
    el.textContent='';
    var re=/\{(\w+)\}/g,last=0,m;
    while((m=re.exec(str))){
      if(m.index>last)el.appendChild(document.createTextNode(str.slice(last,m.index)));
      var n=nodes?nodes[m[1]]:'';
      if(typeof n==='string'||typeof n==='number')el.appendChild(document.createTextNode(String(n)));
      else if(n)el.appendChild(n);
      last=m.index+m[0].length;
    }
    if(last<str.length)el.appendChild(document.createTextNode(str.slice(last)));
  }
  var sel=document.getElementById('ssid'),text=document.getElementById('ssid_text'),
      pass=document.getElementById('pass'),err=document.getElementById('err'),
      st=document.getElementById('status'),f=document.getElementById('f'),
      busy=document.getElementById('busy'),save=document.getElementById('save'),
      rescan=document.getElementById('rescan'),manual=document.getElementById('manual'),
      host=document.getElementById('host'),hosthint=document.getElementById('hosthint'),
      slave=document.getElementById('slave'),dname=document.getElementById('dname'),
      snap=document.getElementById('snap'),usbAsw=document.getElementById('usb_asw'),
      usbRow=document.getElementById('usb_asw_row'),
      langSel=document.getElementById('lang'),page=document.getElementById('page'),
      busymsg=document.getElementById('busymsg'),reconnect=document.getElementById('reconnect'),
      altwrap=document.getElementById('altwrap'),copyBtn=document.getElementById('copybtn'),
      cnaHint=document.getElementById('cna_hint'),foot=document.getElementById('foot'),
      manualOn=false;
  function applyStatic(){
    document.documentElement.lang=lang;
    document.title=t('title');
    langSel.value=lang;
    langSel.setAttribute('aria-label',t('lang'));
    document.querySelectorAll('[data-i18n]').forEach(function(el){
      el.textContent=t(el.getAttribute('data-i18n'));
    });
    rescan.title=t('rescan');
    manual.title=t('manual');
    text.placeholder=t('ssidPh');
    host.placeholder=t('hostPh');
    copyBtn.textContent=t('copy');
    renderScan();
    renderBusyCopy();
    renderFoot();
  }
  function setLang(next,persist){
    lang=LANG_IDS[next]?next:'en';
    if(persist){try{localStorage.setItem('ga-lang',lang)}catch(e){}}
    applyStatic();
  }
  langSel.onchange=function(){setLang(langSel.value,true)};
  function renderScan(){
    if(scanState==='scanning'){
      st.textContent=t('scanning');
      if(!sel.options.length||!sel.value)sel.innerHTML='<option value="">'+t('scanning')+'</option>';
      return;
    }
    if(scanState==='empty'){
      sel.innerHTML='<option value="">'+t('noNets')+'</option>';
      st.textContent='';
      return;
    }
    if(scanState==='fail'){
      sel.innerHTML='<option value="">'+t('scanFail')+'</option>';
      st.textContent='';
      return;
    }
    if(scanState==='ok'&&lastScan){
      var keep=sel.value;
      sel.innerHTML=lastScan.map(function(n){
        return '<option value="'+(n.ssid||'').replace(/"/g,'&quot;')+'">'+
          (n.ssid||'').replace(/</g,'&lt;')+' ('+n.rssi+' dBm'+lockIcon(n.auth)+')</option>'
      }).join('');
      if(keep)sel.value=keep;
      st.textContent=t('nearby',{n:lastNearby});
    }
  }
  function renderBusyCopy(){
    if(!busy.classList.contains('show')){
      busymsg.textContent=t('checking');
      return;
    }
    var urlLink=document.createElement('a');
    urlLink.id='redir';
    urlLink.href=currentUrl||'/';
    urlLink.style.cssText='color:#8aa890;word-break:break-all;font-weight:600';
    urlLink.textContent=currentUrl||t('device');
    fill(reconnect,'reconnect',{
      ssid:currentSsid||t('yourNet'),
      url:urlLink,
      n:String(Math.max(0,countdown))
    });
    if(currentAlt&&currentAlt!==currentUrl){
      var altLink=document.createElement('a');
      altLink.id='redir_alt';
      altLink.href=currentAlt;
      altLink.style.cssText='color:#8aa890;word-break:break-all';
      altLink.textContent=currentAlt;
      fill(altwrap,'alsoAt',{url:altLink});
      altwrap.style.display='';
    }else{
      altwrap.textContent='';
      altwrap.style.display='none';
    }
    var copyStrong=document.createElement('strong');
    copyStrong.textContent=t('copy');
    fill(cnaHint,'cna',{copy:copyStrong});
  }
  function renderFoot(){
    var full=document.createElement('a');
    full.href='/index.html#/overview';
    full.style.color='#8aa890';
    full.textContent=t('openFull');
    fill(foot,'foot',{full:full});
  }
  function normHost(v){return (v||'').toLowerCase().replace(/[^a-z0-9-]/g,'').slice(0,31)}
  function validHost(v){return /^[a-z0-9](?:[a-z0-9-]{0,29}[a-z0-9])?$/.test(v)}
  function syncSlave(){
    if(slave.checked){
      dname.readOnly=true;
      dname.value=host.value||'geelen-audio';
    }else{
      dname.readOnly=false;
    }
    var h=host.value||'geelen-audio';
    hosthint.textContent=h?'('+h+'.local/)':'';
  }
  host.oninput=function(){
    var c=normHost(host.value);
    if(host.value!==c)host.value=c;
    syncSlave();
  };
  slave.onchange=syncSlave;
  fetch('/api/wifi/state').then(function(r){return r.json()}).then(function(j){
    if(!j)return;
    var hn=normHost(j.hostname||'geelen-audio')||'geelen-audio';
    host.value=hn;
    var dn=(j.device_name||'').trim();
    if(j.hostname_custom && dn && dn.toLowerCase()!==hn){
      slave.checked=false;
      dname.value=dn;
    }else{
      slave.checked=true;
    }
    if(j.snapcast_host){
      snap.value=j.snapcast_host+(j.snapcast_port&&j.snapcast_port!==1704?':'+j.snapcast_port:'');
    }
    if(j.supports_usb===false){usbRow.style.display='none';usbAsw.checked=false}
    else{usbAsw.checked=(j.usb_auto_switch!==undefined && !j.ap_only)?!!j.usb_auto_switch:true}
    syncSlave();
  }).catch(function(){syncSlave()});
  syncSlave();
  function setManual(on){
    manualOn=on;
    sel.style.display=on?'none':'';
    text.style.display=on?'':'none';
    if(on)text.focus();
  }
  manual.onclick=function(){setManual(!manualOn)};
  function lockIcon(auth){return auth>0?' \u{1F512}':''}
  function refresh(){
    scanState='scanning';
    renderScan();
    fetch('/api/wifi/scan').then(function(r){return r.json()}).then(function(j){
      var nets=(j&&j.networks)||[];
      if(!nets.length){scanState='empty';lastScan=[];renderScan();setManual(true);return}
      lastScan=nets;lastNearby=nets.length;scanState='ok';
      renderScan();
    }).catch(function(){
      scanState='fail';lastScan=[];
      renderScan();
      setManual(true);
    });
  }
  rescan.onclick=function(e){e.preventDefault();refresh()};
  function copyText(txt){
    if(navigator.clipboard&&navigator.clipboard.writeText){
      navigator.clipboard.writeText(txt).catch(function(){});
    }
    var ta=document.createElement('textarea');
    ta.value=txt;ta.setAttribute('readonly','');
    ta.style.position='fixed';ta.style.opacity='0';
    document.body.appendChild(ta);ta.select();
    try{document.execCommand('copy')}catch(_e){}
    document.body.removeChild(ta);
  }
  copyBtn.onclick=function(){
    if(!copyUrl)return;
    copyText(copyUrl);
    copyBtn.textContent=t('copied',{url:copyUrl});
    if(copyTimer)clearTimeout(copyTimer);
    copyTimer=setTimeout(function(){copyBtn.textContent=t('copy')},2000);
  };
  f.onsubmit=function(e){
    e.preventDefault();
    var ssid=manualOn?text.value.trim():sel.value;
    if(!ssid){err.textContent=t('pickErr');return}
    var hVal=normHost(host.value);
    if(!validHost(hVal)){err.textContent=t('hostErr');return}
    var nVal=slave.checked?hVal:(dname.value.trim()||hVal);
    err.textContent='';
    save.disabled=true;
    busymsg.textContent=t('checking');
    fetch('/api/wifi/validate',{method:'POST',headers:{'Content-Type':'application/json'},
      body:JSON.stringify({ssid:ssid,pass:pass.value})})
      .then(function(r){return r.json().then(function(j){return {ok:r.ok,j:j}})})
      .then(function(x){
        if(!x.j || !x.j.ok){
          var reason=(x.j&&x.j.reason)||'FAIL';
          var detail=(x.j&&x.j.detail)||'';
          err.textContent=reason+(detail?' — '+detail:'');
          save.disabled=false;
          return;
        }
        busymsg.textContent=t('valOk');
        var isWin=/Windows/i.test(navigator.userAgent||'');
        var mdnsUrl='http://'+hVal+'.local/';
        var ipUrl=(x.j&&x.j.ip)?('http://'+x.j.ip+'/'):'';
        currentUrl=(!isWin&&ipUrl)?ipUrl:mdnsUrl;
        currentAlt=(!isWin&&ipUrl)?mdnsUrl:ipUrl;
        currentSsid=ssid;
        copyUrl=currentUrl;
        countdown=8;
        function setUrls(u,a){
          currentUrl=u;currentAlt=a||'';copyUrl=u;
          renderBusyCopy();
        }
        setUrls(currentUrl,currentAlt);
        if(!isWin)cnaHint.style.display='';
        foot.style.display='none';
        f.style.display='none';busy.classList.add('show');
        renderBusyCopy();
        var payload={hostname:hVal,device_name:nVal,snapcast_host:snap.value.trim()};
        if(usbRow.style.display!=='none')payload.usb_auto_switch=!!usbAsw.checked;
        return fetch('/api/wifi/commit',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(payload)})
          .then(function(r2){return r2.json().catch(function(){return {}}).then(function(c){return {ok:r2.ok,c:c}})})
          .then(function(x){
            var c=x&&x.c;
            if(!x||!x.ok||!c||c.ok!==true){
              busy.classList.remove('show');
              f.style.display='';
              foot.style.display='';
              save.disabled=false;
              var msg=(c&&(c.error||c.detail||c.reason))||'commit failed';
              err.textContent=t('valFail',{msg:String(msg)});
              return;
            }
            if(c.redirect_url)mdnsUrl=c.redirect_url;
            if(c.ip_url)ipUrl=c.ip_url;
            setUrls((!isWin&&ipUrl)?ipUrl:mdnsUrl,(!isWin&&ipUrl)?mdnsUrl:ipUrl);
            var n=8,done=false;countdown=n;
            function go(){if(done)return;done=true;window.location.href=currentUrl}
            function probeOne(u){
              var ctrl=(typeof AbortController!=='undefined')?new AbortController():null;
              var to=ctrl?setTimeout(function(){ctrl.abort()},900):null;
              return fetch(u+'api/status',{mode:'no-cors',cache:'no-store',signal:ctrl?ctrl.signal:undefined})
                .then(function(){if(to)clearTimeout(to);clearInterval(tm);currentUrl=u;copyUrl=u;go()})
                .catch(function(){if(to)clearTimeout(to)});
            }
            var tm=setInterval(function(){
              n--;countdown=Math.max(0,n);
              renderBusyCopy();
              if(n<=4&&n>0)probeOne(currentUrl);
              if(n<=0){clearInterval(tm);go()}
            },1000);
          });
      })
      .catch(function(e2){
        busy.classList.remove('show');
        f.style.display='';
        foot.style.display='';
        err.textContent=t('valFail',{msg:String(e2)});
        save.disabled=false;
      });
  };
  setLang(detect(),false);
  page.classList.add('ready');
  refresh();
})();
</script>
</body></html>)raw";

void scheduleRestart(unsigned delay_ms) {
  const BaseType_t ok = xTaskCreate(
    [](void* arg) {
      unsigned ms = (unsigned)(uintptr_t)arg;
      vTaskDelay(pdMS_TO_TICKS(ms));
      esp_restart();
    },
    "restart",
    2048,
    (void*)(uintptr_t)delay_ms,
    1,
    nullptr
  );
  if (ok != pdPASS) {
    ESP_LOGE(TAG, "restart task create failed; restarting immediately");
    esp_restart();
  }
}

// ---- Static asset serving --------------------------------------------------

static const char* mime_for(const char* path) {
  // Look at the extension (before any optional `.gz`).
  const char* dot = strrchr(path, '.');
  if (!dot) return "application/octet-stream";
  // If the file ends with `.gz`, step back to the real extension.
  if (strcmp(dot, ".gz") == 0) {
    const char* gz = dot;
    for (const char* p = gz - 1; p >= path; --p) {
      if (*p == '.') { dot = p; break; }
      if (*p == '/') { dot = gz; break; }
    }
  }
  if (!strcmp(dot, ".html")) return "text/html; charset=utf-8";
  if (!strcmp(dot, ".css"))  return "text/css; charset=utf-8";
  if (!strcmp(dot, ".js") || !strcmp(dot, ".mjs")) return "text/javascript; charset=utf-8";
  if (!strcmp(dot, ".json")) return "application/json; charset=utf-8";
  if (!strcmp(dot, ".svg"))  return "image/svg+xml";
  if (!strcmp(dot, ".png"))  return "image/png";
  if (!strcmp(dot, ".ico"))  return "image/x-icon";
  if (!strcmp(dot, ".woff2")) return "font/woff2";
  if (!strcmp(dot, ".yaml") || !strcmp(dot, ".yml")) return "application/yaml; charset=utf-8";
  if (!strcmp(dot, ".xml"))  return "application/xml; charset=utf-8";
  if (!strcmp(dot, ".txt"))  return "text/plain; charset=utf-8";
  if (!strcmp(dot, ".map"))  return "application/json; charset=utf-8";
  return "application/octet-stream";
}

// ---- Async streaming for large static files -------------------------------
//
// Why this exists: ESP-IDF's `esp_http_server` uses ONE worker thread that
// processes requests sequentially. While that thread is mid-`send` on a
// large response, every other client (SSE, /api/state polls, page asset
// loads) waits until it's done. The Swagger UI bundle (`/docs/ui.js`,
// ~400 KiB gzipped) made this very visible: a single request could occupy
// the worker for tens of seconds, occasionally getting truncated when TCP
// backpressure (5 s send_wait_timeout) tripped. Concurrent navigation to
// other pages (e.g. /dsp) timed out because the worker was still busy.
//
// Fix: for any file ≥ kAsyncThreshold we detach the request to a worker
// task (PSRAM-backed stack) using `httpd_req_async_handler_begin` — exactly
// the same pattern the SSE handlers use. The httpd worker returns to its
// accept loop within microseconds and other requests proceed in parallel.
// The detached worker streams the file at its own pace with periodic yields
// so lwip's TX path drains between chunks.
//
// Cap: at most kAsyncMaxWorkers concurrent async sends. 2 is enough for
// one browser tab refreshing the Swagger page while the SPA is also
// loading. Threshold is 32 KiB so SPA fonts (~13–24 KiB) and the
// per-language catalogs (~11–13 KiB gzipped) stay on the yielded inline
// path and do not occupy both async slots. /docs/ui.js (~400 KiB) still
// takes the async path.
//
// If both slots stay busy, wait briefly for one to free. SPA assets under
// kInlineFallbackMax then fall back to the yielded inline send so a busy
// pool cannot 503 the control panel. Only huge files such as /docs/ui.js
// still answer 503 + Retry-After; the docs page already retries from CDN.
static constexpr size_t kAsyncThreshold = 32 * 1024;
static constexpr size_t kAsyncMaxWorkers = 2;
static constexpr size_t kInlineFallbackMax = 128 * 1024;
static constexpr uint32_t kAsyncSlotWaitMs = 1500;
static constexpr size_t kFileChunkBytes = 1024;
static std::atomic<size_t> s_async_workers{0};

struct AsyncFileSendArgs {
  httpd_req_t* req;     // detached request handle (owns its own copy)
  int fd;               // open fd; worker takes ownership and closes it
  size_t total_bytes;   // for logging
};

// Drain `fd` to `req` in 1 KiB chunks. Yield every chunk so lwip / IoT
// Wi-Fi can recycle pbufs; retry send_chunk on the 5 s send_wait_timeout
// instead of aborting (a truncated chunked body hangs the browser).
// Headers must already have been written before `async_handler_begin`.
// A short or failed read after any payload must NOT send the terminating
// empty chunk — that would complete the response as success.
static void async_file_send_task(void* arg) {
  auto* a = static_cast<AsyncFileSendArgs*>(arg);
  httpd_req_t* req = a->req;
  int fd = a->fd;
  const size_t total = a->total_bytes;
  delete a;

  char buf[kFileChunkBytes];
  size_t sent = 0;
  ssize_t r = 0;
  bool ok = true;
  while ((r = read(fd, buf, sizeof(buf))) > 0) {
    esp_err_t rc = ESP_FAIL;
    for (int try_n = 0; try_n < 8; ++try_n) {
      rc = httpd_resp_send_chunk(req, buf, r);
      if (rc == ESP_OK) break;
      vTaskDelay(pdMS_TO_TICKS(40));
    }
    if (rc != ESP_OK) {
      ESP_LOGW(TAG, "async send_chunk failed after %u/%u B (rc=0x%x)",
               (unsigned)sent, (unsigned)total, rc);
      ok = false;
      break;
    }
    sent += (size_t)r;
    vTaskDelay(1);
  }

  if (ok && r < 0) {
    ESP_LOGW(TAG, "async send: read failed after %u/%u B",
             (unsigned)sent, (unsigned)total);
    ok = false;
  }
  if (ok && sent != total) {
    ESP_LOGW(TAG, "async send: short read %u/%u B",
             (unsigned)sent, (unsigned)total);
    ok = false;
  }
  if (ok) {
    httpd_resp_send_chunk(req, nullptr, 0);
  }

  close(fd);
  httpd_req_async_handler_complete(req);
  s_async_workers.fetch_sub(1, std::memory_order_relaxed);
  vTaskDelete(nullptr);
}

// Hand off `fd` (already-opened, headers already set on `req`) to a detached
// worker. Returns ESP_OK if the worker is running (httpd thread should also
// return ESP_OK so it stops touching `req`); on failure caller is responsible
// for closing fd / returning an error to the client.
static esp_err_t start_async_file_send(httpd_req_t* req, int fd, size_t total_bytes) {
  // Bound concurrency so a request flood can't spawn unbounded workers.
  size_t cur = s_async_workers.load(std::memory_order_relaxed);
  if (cur >= kAsyncMaxWorkers) {
    return ESP_ERR_NO_MEM;
  }
  if (!s_async_workers.compare_exchange_strong(cur, cur + 1)) {
    // Someone raced us to a slot — refuse rather than overshoot.
    return ESP_ERR_NO_MEM;
  }

  httpd_req_t* detached = nullptr;
  esp_err_t rc = httpd_req_async_handler_begin(req, &detached);
  if (rc != ESP_OK || !detached) {
    s_async_workers.fetch_sub(1, std::memory_order_relaxed);
    return rc != ESP_OK ? rc : ESP_FAIL;
  }

  auto* args = new (std::nothrow) AsyncFileSendArgs{detached, fd, total_bytes};
  if (!args) {
    httpd_req_async_handler_complete(detached);
    s_async_workers.fetch_sub(1, std::memory_order_relaxed);
    return ESP_ERR_NO_MEM;
  }

  // Stack on internal DRAM (default for `xTaskCreatePinnedToCore` — see
  // idf_logs.cpp's `sse_stream_task` for the same pattern). 8 KiB
  // accommodates the 4 KiB on-stack chunk buffer plus lwip/httpd/file IO
  // call frames with margin. PSRAM stacks tested unstable here (long
  // chunked writes hit PSRAM-cache flush windows in lwip), so we accept
  // the internal-DRAM cost — capped at 16 KiB total via kAsyncMaxWorkers.
  // Pin to Core 1 to mirror the httpd worker (Core 0 is full of Wi-Fi /
  // BT / lwip; see HttpServer::begin for the rationale).
  // Priority 8: below httpd (10) so /api/state JSON polls take priority,
  // above the old prio-4 which lost the Core 1 slice to audio too often.
  BaseType_t ok = xTaskCreatePinnedToCore(
      async_file_send_task, "http-bigsend", /*stack*/ 8192, args,
      /*prio*/ 8, nullptr, /*core*/ 1);
  if (ok != pdPASS) {
    delete args;
    httpd_req_async_handler_complete(detached);
    s_async_workers.fetch_sub(1, std::memory_order_relaxed);
    return ESP_ERR_NO_MEM;
  }

  return ESP_OK;
}

static bool wait_for_async_slot(uint32_t timeout_ms) {
  const TickType_t start = xTaskGetTickCount();
  const TickType_t limit = pdMS_TO_TICKS(timeout_ms);
  while (s_async_workers.load(std::memory_order_relaxed) >= kAsyncMaxWorkers) {
    if ((xTaskGetTickCount() - start) >= limit) return false;
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  return true;
}

static esp_err_t send_busy(httpd_req_t* req) {
  httpd_resp_set_status(req, "503 Service Unavailable");
  httpd_resp_set_hdr(req, "Retry-After", "1");
  httpd_resp_set_hdr(req, "Content-Encoding", "identity");
  httpd_resp_set_type(req, "text/plain; charset=utf-8");
  return httpd_resp_send(req, "busy", HTTPD_RESP_USE_STRLEN);
}

// Inline streaming — used for small files only. Large files stay on the
// async worker so the httpd thread is not blocked. 1 KiB chunks with a
// yield keep even a near-threshold asset from stalling IoT Wi-Fi.
static esp_err_t inline_file_send(httpd_req_t* req, int fd, size_t total_bytes) {
  char buf[kFileChunkBytes];
  size_t sent = 0;
  ssize_t r = 0;
  int chunks = 0;
  while ((r = read(fd, buf, sizeof(buf))) > 0) {
    if (httpd_resp_send_chunk(req, buf, r) != ESP_OK) {
      close(fd);
      return ESP_FAIL;
    }
    sent += (size_t)r;
    if ((++chunks & 1) == 0) vTaskDelay(1);
  }
  close(fd);
  if (r < 0 || sent != total_bytes) {
    ESP_LOGW(TAG, "inline send: short/failed read %u/%u B",
             (unsigned)sent, (unsigned)total_bytes);
    return ESP_FAIL;
  }
  httpd_resp_send_chunk(req, nullptr, 0);
  return ESP_OK;
}

// Serve `/spiffs/<abs_path>`. Tries `<path>.gz` first (sets Content-Encoding:
// gzip) and falls back to the plain file. Returns ESP_OK on success, a
// non-OK httpd result (already sent via send_err) otherwise.
static esp_err_t serve_file(httpd_req_t* req, const char* fs_path_no_gz,
                            const char* mime) {
  char path[160];
  struct stat st{};

  // Prefer the gzipped variant. Clamp so a long fs_path cannot overflow
  // the `.gz` suffix into a truncated / wrong SPIFFS lookup.
  const size_t base_len = fs_path_no_gz ? std::strlen(fs_path_no_gz) : 0;
  bool gz = false;
  if (base_len > 0 && base_len + 3 < sizeof(path)) {
    std::memcpy(path, fs_path_no_gz, base_len);
    path[base_len] = '.';
    path[base_len + 1] = 'g';
    path[base_len + 2] = 'z';
    path[base_len + 3] = '\0';
    gz = (stat(path, &st) == 0 && S_ISREG(st.st_mode));
  }
  if (!gz) {
    if (base_len == 0 || base_len >= sizeof(path)) return ESP_FAIL;
    std::memcpy(path, fs_path_no_gz, base_len + 1);
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
      return ESP_FAIL;
    }
  }

  // Build a weak ETag from (size << 32 | mtime). Two different builds produce
  // distinct ETags; unchanged files re-use the same one so the client keeps
  // its cached copy. Prefix `W/` marks it weak — we don't promise byte-exact
  // equality, only semantic equivalence (good enough for gzip wrappers).
  char etag[40];
  snprintf(etag, sizeof(etag), "W/\"%lx-%lx\"",
           (unsigned long)st.st_size, (unsigned long)st.st_mtime);

  // If the client has a matching ETag, we're done — reply 304 with no body.
  // This is the fast path for unchanged assets (typical page revisit).
  char inm[48];
  if (httpd_req_get_hdr_value_str(req, "If-None-Match", inm, sizeof(inm)) == ESP_OK
      && strcmp(inm, etag) == 0) {
    httpd_resp_set_status(req, "304 Not Modified");
    httpd_resp_set_hdr(req, "ETag", etag);
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache, must-revalidate");
    httpd_resp_send(req, nullptr, 0);
    return ESP_OK;
  }

  const size_t file_bytes = (size_t)st.st_size;
  const bool large = file_bytes >= kAsyncThreshold;
  if (large) {
    // Give an in-flight Swagger or leftover transfer a moment to finish
    // before we decide how to send this body.
    (void)wait_for_async_slot(kAsyncSlotWaitMs);
  }

  int fd = open(path, O_RDONLY);
  if (fd < 0) return ESP_FAIL;

  // Huge files that still cannot get a worker must 503 before gzip headers
  // so "busy" is not advertised as a compressed asset body.
  if (large && file_bytes >= kInlineFallbackMax &&
      s_async_workers.load(std::memory_order_relaxed) >= kAsyncMaxWorkers) {
    close(fd);
    return send_busy(req);
  }

  httpd_resp_set_type(req, mime);
  if (gz) httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
  // Revalidate every load: the browser keeps a copy, sends If-None-Match, and
  // we answer 304 (above) when the file hasn't changed. This is the only way
  // to get "new flash -> fresh UI" without a 24 h stale window or the user
  // having to hard-reload. The overhead per asset is a single round-trip
  // with an empty body — negligible on LAN.
  httpd_resp_set_hdr(req, "Cache-Control", "no-cache, must-revalidate");
  httpd_resp_set_hdr(req, "ETag", etag);

  // Detach large files to a worker task so the single httpd thread isn't
  // monopolised. Without this, a Swagger-UI page load (`/docs/ui.js` ≈
  // 400 KiB) blocks /api/state, /pages/dsp.js, etc., for the duration of
  // the transfer — which manifests as "EQ page won't load" if the user
  // has a docs tab open. Async path also handles TCP backpressure more
  // gracefully (yields between chunks instead of hot-spinning send_chunk).
  if (large) {
    esp_err_t rc = start_async_file_send(req, fd, file_bytes);
    if (rc == ESP_OK) {
      // Worker owns fd + req from here. Returning ESP_OK frees the httpd
      // thread immediately to accept the next request.
      return ESP_OK;
    }
    ESP_LOGW(TAG, "async spawn failed for %s (%u B)",
             path, (unsigned)file_bytes);
    // Headers already promise the real asset, so finish the send on the
    // httpd thread. A 503 here would advertise "busy" as a gzip body.
    return inline_file_send(req, fd, file_bytes);
  }

  return inline_file_send(req, fd, file_bytes);
}

// Send the inline Wi-Fi setup page. Used both for the captive `/` redirect
// and for OS captive-portal probe URLs (Android `/generate_204`, iOS
// `/hotspot-detect.html`, Windows `/connecttest.txt`, Firefox `/canonical.html`,
// GNOME `/check_network_status.txt`, RFC 8908 `/.well-known/captive-portal/*`).
// Ubuntu NetworkManager uses `http://connectivity-check.ubuntu.com/` (path `/`,
// host resolved by our captive DNS) — that is already covered by `/` in AP-only
// mode; the extra paths catch Linux stacks that probe CAPPORT / GNOME first.
// Returning a 200 + non-trivial HTML on those probes is what makes the OS
// pop its built-in captive sheet automatically.
static esp_err_t send_setup_page(httpd_req_t* req) {
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, SETUP_HTML, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t send_redirect(httpd_req_t* req, const char* location,
                               const char* html_body = nullptr) {
  httpd_resp_set_status(req, "302 Found");
  httpd_resp_set_hdr(req, "Location", location);
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  if (html_body) return httpd_resp_send(req, html_body, HTTPD_RESP_USE_STRLEN);
  return httpd_resp_send(req, nullptr, 0);
}

static esp_err_t send_capport_json(httpd_req_t* req, bool ap_only) {
  httpd_resp_set_type(req, "application/captive+json");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  if (ap_only) {
    return httpd_resp_send(
        req, "{\"captive\":true,\"user-portal-url\":\"http://192.168.4.1/setup\"}",
        HTTPD_RESP_USE_STRLEN);
  }
  return httpd_resp_send(req, "{\"captive\":false}", HTTPD_RESP_USE_STRLEN);
}

static bool host_is_device(httpd_req_t* req) {
  char host[96] = {0};
  if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK || !host[0]) {
    return true;
  }
  char* colon = strchr(host, ':');
  if (colon) *colon = '\0';
  if (strcmp(host, "192.168.4.1") == 0 || strcasecmp(host, "localhost") == 0 ||
      strcmp(host, "127.0.0.1") == 0) {
    return true;
  }
  size_t len = strlen(host);
  return len > 6 && strcasecmp(host + len - 6, ".local") == 0;
}

static esp_err_t handle_captive_probe(httpd_req_t* req, const char* path) {
  // In AP-only mode, surface the onboarding setup page or redirect Windows'
  // `/redirect` landing URL straight onto `http://192.168.4.1/setup` so the
  // browser leaves external domains (which may carry HSTS / HTTPS-First / DoH
  // baggage). In STA mode return canonical "no captive" responses.
  const bool ap_only = s_wifi && s_wifi->isApOnly();
  if (strcmp(path, "/.well-known/captive-portal") == 0 ||
      strncmp(path, "/.well-known/captive-portal/", 28) == 0) {
    return send_capport_json(req, ap_only);
  }

  if (ap_only) {
    if (strcmp(path, "/redirect") == 0 || strcmp(path, "/fwlink") == 0 ||
        strcmp(path, "/fwlink/") == 0) {
      static const char kRedirectHtml[] =
          "<!doctype html><meta http-equiv=\"refresh\" content=\"0;url=http://192.168.4.1/setup\">"
          "<a href=\"http://192.168.4.1/setup\">Open Wi-Fi Setup</a>";
      return send_redirect(req, "http://192.168.4.1/setup", kRedirectHtml);
    }
    return send_setup_page(req);
  }

  if (strcmp(path, "/generate_204") == 0 || strcmp(path, "/gen_204") == 0) {
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, nullptr, 0);
  }
  if (strcmp(path, "/connecttest.txt") == 0) {
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, "Microsoft Connect Test", HTTPD_RESP_USE_STRLEN);
  }
  if (strcmp(path, "/ncsi.txt") == 0) {
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, "Microsoft NCSI", HTTPD_RESP_USE_STRLEN);
  }
  if (strcmp(path, "/success.txt") == 0) {
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, "success\n", HTTPD_RESP_USE_STRLEN);
  }
  // iOS / macOS / Firefox `/canonical.html` success body.
  static const char kIosSuccess[] =
      "<HTML><HEAD><TITLE>Success</TITLE></HEAD><BODY>Success</BODY></HTML>";
  httpd_resp_set_type(req, "text/html");
  return httpd_resp_send(req, kIosSuccess, HTTPD_RESP_USE_STRLEN);
}

static int hex_nibble_(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// Decode one application/x-www-form-urlencoded or percent-encoded URI pass.
// `plus_as_space` is true for form bodies. Returns false on truncated %XX
// or embedded NUL.
static bool url_decode_once_(const char* in, char* out, size_t out_sz, bool plus_as_space) {
  if (!in || !out || out_sz == 0) return false;
  size_t o = 0;
  for (size_t i = 0; in[i]; ++i) {
    char c = in[i];
    if (plus_as_space && c == '+') {
      c = ' ';
    } else if (c == '%') {
      int hi = hex_nibble_(in[i + 1]);
      int lo = (hi >= 0) ? hex_nibble_(in[i + 2]) : -1;
      if (hi < 0 || lo < 0) return false;
      c = (char)((hi << 4) | lo);
      i += 2;
      if (c == '\0') return false;
    }
    if (o + 1 >= out_sz) return false;
    out[o++] = c;
  }
  out[o] = '\0';
  return true;
}

static bool path_has_dotdot_(const char* path) {
  if (!path) return true;
  if (std::strstr(path, "..")) return true;
  if (std::strchr(path, '\\')) return true;
  return false;
}

// Copy `uri` (query stripped), percent-decode up to two passes, and reject
// `..` / encoded `..` / backslash so `/spiffs/web` cannot be escaped.
static bool normalize_static_path_(const char* uri, char* out, size_t out_sz) {
  if (!uri || !out || out_sz < 2) return false;
  char raw[128];
  size_t i = 0;
  for (; uri[i] && uri[i] != '?' && i < sizeof(raw) - 1; ++i) raw[i] = uri[i];
  raw[i] = '\0';
  if (uri[i] && uri[i] != '?') return false;

  char pass1[128];
  if (!url_decode_once_(raw, pass1, sizeof(pass1), false)) return false;
  if (!url_decode_once_(pass1, out, out_sz, false)) return false;
  if (path_has_dotdot_(raw) || path_has_dotdot_(pass1) || path_has_dotdot_(out)) {
    return false;
  }
  return true;
}

static bool path_is_captive_probe(const char* path) {
  static const char* const kProbes[] = {
      "/hotspot-detect.html",     // iOS / macOS
      "/library/test/success.html",
      "/generate_204",             // Android / ChromeOS
      "/gen_204",
      "/connecttest.txt",          // Windows NCSI
      "/ncsi.txt",
      "/redirect",                 // Windows "Open browser and connect"
      "/fwlink",                   // Legacy Windows NCSI
      "/fwlink/",
      "/canonical.html",           // Firefox
      "/success.txt",              // Firefox detectportal
      "/check_network_status.txt", // GNOME / nmcheck.gnome.org (many Linux desktops)
      // RFC 8908 CAPPORT + common variants (systemd, NetworkManager builds, phones).
      "/.well-known/captive-portal",
      "/.well-known/captive-portal/",
  };
  for (const char* p : kProbes) {
    if (strcmp(path, p) == 0) return true;
  }
  // Subpaths under CAPPORT, e.g. `/.well-known/captive-portal/api` or `.../status`.
  if (!strncmp(path, "/.well-known/captive-portal/", 28)) return true;
  return false;
}

static esp_err_t handle_static(httpd_req_t* req) {
  // `req->uri` includes query string. Strip it, percent-decode, and reject
  // `..` including encoded forms (`%2e%2e`, `%2e.`, `.%2e`).
  char path[128];
  if (!normalize_static_path_(req->uri, path, sizeof(path))) {
    return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "nope");
  }

  const bool ap_only = s_wifi && s_wifi->isApOnly();

  // Captive OS probes share this catch-all so we do not spend extra URI slots.
  if (path_is_captive_probe(path)) {
    return handle_captive_probe(req, path);
  }

  if (strcmp(path, "/setup") == 0) {
    if (ap_only) return send_setup_page(req);
    return send_redirect(req, "/#/wifi");
  }

  // While onboarding in AP-only mode, bounce any external domain request
  // (e.g. Windows opening an arbitrary HTTP site or favicon on another host)
  // to the dedicated plain-IP setup portal, and serve SETUP_HTML at `/`.
  if (ap_only && !host_is_device(req)) {
    static const char kPortalBounce[] =
        "<!doctype html><meta http-equiv=\"refresh\" content=\"0;url=http://192.168.4.1/setup\">"
        "<a href=\"http://192.168.4.1/setup\">Open Wi-Fi Setup</a>";
    return send_redirect(req, "http://192.168.4.1/setup", kPortalBounce);
  }
  if (ap_only && (path[0] == '\0' || strcmp(path, "/") == 0)) {
    return send_setup_page(req);
  }

  // Route rewrites for non-file URLs that should still map to static assets:
  //   /                -> /spiffs/web/index.html           (SPA shell)
  //   /docs or /docs/  -> /spiffs/web/docs/index.html      (Swagger UI)
  //   /openapi.yaml    -> /spiffs/web/api/openapi.yaml     (API spec)
  //   /COPYING         -> /spiffs/web/COPYING.txt          (GPL-3.0 licence)
  //   anything else    -> /spiffs/web<path>
  char fs_path[160];
  if (path[0] == '\0' || strcmp(path, "/") == 0) {
    snprintf(fs_path, sizeof(fs_path), "/spiffs/web/index.html");
  } else if (strcmp(path, "/docs") == 0 || strcmp(path, "/docs/") == 0) {
    snprintf(fs_path, sizeof(fs_path), "/spiffs/web/docs/index.html");
  } else if (strcmp(path, "/openapi.yaml") == 0) {
    snprintf(fs_path, sizeof(fs_path), "/spiffs/web/api/openapi.yaml");
  } else if (strcmp(path, "/COPYING") == 0) {
    // "Appropriate Legal Notices" surface required by GPL §5(d) — the SPA
    // links here from the About screen (`web/pages/system.js`).
    snprintf(fs_path, sizeof(fs_path), "/spiffs/web/COPYING.txt");
  } else {
    snprintf(fs_path, sizeof(fs_path), "/spiffs/web%s", path);
  }

  esp_err_t r = serve_file(req, fs_path, mime_for(fs_path));
  if (r == ESP_OK) return ESP_OK;

  // For SPA deep-links (`/mode`, `/dsp`, …) we use the History API in the
  // client, so the browser sends GET /mode on reload or bookmark. Serve
  // index.html and let the router take over after JS boots. Only do this
  // if the path has no extension (i.e. it's a "page", not a missing asset
  // like `/foo.js.gz`) AND isn't an `/api/...` miss (which should 404 so
  // the SPA's fetch() rejects visibly).
  const bool looks_like_page =
      !strchr(path, '.') && strncmp(path, "/api/", 5) != 0;
  if (looks_like_page) {
    if (serve_file(req, "/spiffs/web/index.html", "text/html; charset=utf-8") == ESP_OK) {
      return ESP_OK;
    }
    // If even index.html isn't on SPIFFS, surface the bootstrap page.
    if (strcmp(path, "/") == 0 || path[0] == '\0') {
      httpd_resp_set_type(req, "text/html; charset=utf-8");
      return httpd_resp_send(req, FALLBACK_INDEX_HTML, HTTPD_RESP_USE_STRLEN);
    }
  }

  return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "not found");
}

// ---- Legacy REST API (Phase 1 consolidates this) ---------------------------

static esp_err_t handle_status(httpd_req_t* req) {
  auto* cfg = (ConfigManager*)req->user_ctx;
  if (!cfg) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no cfg");

  char host[SNAPCAST_HOST_MAX] = {0};
  cfg->getSnapcastHost(host, sizeof(host));

  cJSON* root = cJSON_CreateObject();
  if (!root) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
  cJSON_AddNumberToObject(root, "volume", cfg->getVolume());
  cJSON_AddNumberToObject(root, "source", (double)cfg->getAudioSource());
  cJSON_AddNumberToObject(root, "preset", cfg->getPresetId());
  cJSON_AddStringToObject(root, "snap_host", host);
  cJSON_AddNumberToObject(root, "snap_port", cfg->getSnapcastPort());
  char* out = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (!out) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
  httpd_resp_set_type(req, "application/json");
  esp_err_t rc = httpd_resp_send(req, out, HTTPD_RESP_USE_STRLEN);
  free(out);
  return rc;
}

static esp_err_t handle_source(httpd_req_t* req) {
  auto* cfg = (ConfigManager*)req->user_ctx;
  if (!cfg) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no cfg");

  AudioSource prev = cfg->getAudioSource();
  char query[64];
  int s = 0;
  if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
    char sbuf[16];
    if (httpd_query_key_value(query, "s", sbuf, sizeof(sbuf)) == ESP_OK) {
      s = atoi(sbuf);
    }
  }
  if (s < 0) s = 0;
  if (s > 6) s = 6;
#if HAL_HAS_USB_AUDIO
  constexpr int kFallbackSrc = (int)AudioSource::Usb;
#elif CONFIG_BT_ENABLED
  constexpr int kFallbackSrc = (int)AudioSource::Bluetooth;
#else
  constexpr int kFallbackSrc = (int)AudioSource::Network;
#endif
#if !CONFIG_BT_ENABLED
  if (s == (int)AudioSource::Bluetooth) s = kFallbackSrc;
#endif
  if (s == (int)AudioSource::Usb && !HAL_HAS_USB_AUDIO) s = kFallbackSrc;
  if (s == (int)AudioSource::AirPlay && !HAL_HAS_AIRPLAY) s = kFallbackSrc;
  if (s == (int)AudioSource::Spotify && !HAL_HAS_SPOTIFY) s = kFallbackSrc;
  cfg->setAudioSource((AudioSource)s);
  cfg->save();

  unsigned pu = (unsigned)prev;
  unsigned nu = (unsigned)cfg->getAudioSource();
  const bool reboot = (pu != nu);
  if (reboot) {
    ESP_LOGI(TAG, "Audio source %u -> %u: rebooting to reconfigure", pu, nu);
    scheduleRestart(500);
  }

  char out[96];
  int n = snprintf(out, sizeof(out),
                   "{\"source\":%u,\"reboot\":%s}",
                   (unsigned)cfg->getAudioSource(),
                   reboot ? "true" : "false");
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_send(req, out, n);
}

static esp_err_t send_wifi_json_(httpd_req_t* req, bool ok, const char* reason,
                               const char* detail, bool bad_request) {
  cJSON* root = cJSON_CreateObject();
  if (!root) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
  cJSON_AddBoolToObject(root, "ok", ok);
  if (!ok) {
    cJSON_AddStringToObject(root, "reason", reason && reason[0] ? reason : "FAIL");
    cJSON_AddStringToObject(root, "detail", detail && detail[0] ? detail : "failed");
  }
  char* out = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (!out) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
  httpd_resp_set_type(req, "application/json");
  if (bad_request) httpd_resp_set_status(req, "400 Bad Request");
  esp_err_t rc = httpd_resp_send(req, out, HTTPD_RESP_USE_STRLEN);
  free(out);
  return rc;
}

static bool form_field_(const char* body, const char* key, char* out, size_t out_sz) {
  if (!body || !key || !out || out_sz == 0) return false;
  out[0] = '\0';
  const size_t klen = std::strlen(key);
  const char* p = body;
  while (p && *p) {
    if ((p == body || p[-1] == '&') && std::strncmp(p, key, klen) == 0) {
      p += klen;
      const char* end = std::strchr(p, '&');
      size_t len = end ? (size_t)(end - p) : std::strlen(p);
      char raw[WIFI_PASS_MAX * 3 + 4];
      if (len >= sizeof(raw)) len = sizeof(raw) - 1;
      std::memcpy(raw, p, len);
      raw[len] = '\0';
      if (!url_decode_once_(raw, out, out_sz, true)) {
        out[0] = '\0';
        return false;
      }
      return true;
    }
    p = std::strchr(p, '&');
    if (p) ++p;
  }
  return true;
}

static esp_err_t handle_wifi(httpd_req_t* req) {
  auto* cfg = (ConfigManager*)req->user_ctx;
  if (!cfg) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no cfg");

  const int total = req->content_len;
  if (total <= 0 || total > 512) {
    return send_wifi_json_(req, false, "FAIL", "invalid Content-Length", true);
  }
  char body[513];
  int got = 0;
  int timeouts = 0;
  while (got < total) {
    int r = httpd_req_recv(req, body + got, total - got);
    if (r == HTTPD_SOCK_ERR_TIMEOUT) {
      if (++timeouts > 3) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "recv");
      }
      continue;
    }
    if (r <= 0) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "recv");
    timeouts = 0;
    got += r;
  }
  body[got] = '\0';

  char ssid[WIFI_SSID_MAX];
  char pass[WIFI_PASS_MAX];
  if (!form_field_(body, "ssid=", ssid, sizeof(ssid)) ||
      !form_field_(body, "pass=", pass, sizeof(pass))) {
    return send_wifi_json_(req, false, "FAIL", "invalid form encoding", true);
  }

  if (ssid[0] == '\0') {
    return send_wifi_json_(req, false, "FAIL", "missing ssid", false);
  }
  if (!s_wifi) {
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no wifi");
  }

  WifiProbeResult pr{};
  bool ok = s_wifi->probeCredentials(ssid, pass, 12000, &pr);
  if (!ok) {
    return send_wifi_json_(req, false,
                           pr.reason[0] ? pr.reason : "FAIL",
                           pr.detail[0] ? pr.detail : "probe failed",
                           false);
  }
  if (!s_wifi->commitValidated()) {
    return send_wifi_json_(req, false, "FAIL", "commit failed", false);
  }
  ESP_LOGI(TAG, "WiFi credentials validated and saved; rebooting.");
  scheduleRestart(800);
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_send(req, "{\"ok\":true}", HTTPD_RESP_USE_STRLEN);
}

bool HttpServer::begin(ConfigManager* cfg, WifiManager* wifi) {
  cfg_ = cfg;
  wifi_ = wifi;
  s_wifi = wifi;  // expose to static handlers
  apiSetWifiManager(wifi);
  if (!cfg_) return false;
  if (server_) return true;

  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.server_port = 80;
  config.lru_purge_enable = true;
  // Phase 1+ registers many /api/* handlers + legacy + 11 captive probes +
  // 2 SSE + static /*. Bluetooth GET/POST added two more (~49 without DLNA).
  // DLNA adds 8. 48 overflowed: `/*` never registered, so `/pages/*.js` 404'd.
  config.max_uri_handlers = 64;
  // Enable wildcard matching so `/*` actually fires for /foo.js.gz, /vendor/…,
  // /pages/…. Without this the catch-all only matches the literal string `/*`.
  config.uri_match_fn = httpd_uri_match_wildcard;
  // Modern browsers open up to 6 parallel connections per host for assets,
  // plus we keep one long-lived detached socket for the SSE log stream
  // (see idf_logs.cpp). The default (7) leaves exactly zero headroom, so
  // the SSE plus a page reload would lock other requests out until LRU
  // purge kicked in. Keep below CONFIG_LWIP_MAX_SOCKETS (see sdkconfig.defaults);
  // httpd also reserves a few FDs internally — values above the cap can misbehave.
  // NOTE: 10 is intentional. Bumping past this caused Bluedroid `hci_hal_env_init`
  // to fail at `xQueueCreate` because httpd's session table grew the internal-DRAM
  // working set just enough to starve the (small but cap-restricted) BT init heap.
  config.max_open_sockets = 10;
  config.backlog_conn = 8;
  // Tighter timeouts so a half-closed peer frees its socket sooner rather
  // than sitting in the LRU list. 5 s is plenty for any legitimate LAN
  // request but short enough that dead idle connections don't linger.
  config.recv_wait_timeout = 5;
  config.send_wait_timeout = 5;
  // The static + API handlers allocate a few KiB of locals on the stack
  // (json assembly, 1 KiB file-serving buffer). Default of 4 KiB is tight
  // with FP prints in cJSON.
  // Large JSON handlers (e.g. GET /api/state) need comfortable headroom.
  config.stack_size = 8 * 1024;
  // Run httpd on Core 1, NOT Core 0. Counter-intuitive — earlier code pinned
  // it to Core 0 to "stay near lwip/Wi-Fi/BT" — but during BT music playback
  // Core 0 is already saturated by:
  //   - Wi-Fi task              (prio 23)
  //   - BT controller           (prio 23)
  //   - lwip TCPIP              (prio 18)
  //   - Bluedroid (BTC/BTA)     (prio 12–13)
  //   - …everything else        (≤ 5)
  // …leaving the default-priority httpd task (prio 5) effectively starved.
  // Symptom: `/api/state` polls take seconds, the SPA UI freezes, browser
  // retries fire `httpd_accept_conn errno 113` bursts (client gives up before
  // accept() runs).
  //
  // Core 1 hosts `audio_task` at prio 20, but that task spends ~75% of every
  // second blocked in `i2s_channel_write` (DMA-paced — see [Audio] dma_wait
  // stats). httpd at prio 10 runs uninterrupted in that 75% window and
  // immediately yields the 25% busy slice to audio. Lwip socket calls go
  // through the TCPIP thread message queue regardless of caller core, so
  // there is no extra IPC penalty for serving requests from Core 1.
  //
  // Priority 10 chosen so:
  //   - `audio_task` (20) preempts httpd unconditionally → audio is uncontended
  //   - httpd preempts `dlna-mp3` (5), `voice` (3), idle (0) on Core 1
  //   - httpd stays below lwip TCPIP (18) so the network stack can drain
  //     packets while httpd is parsing one.
  config.core_id = 1;
  config.task_priority = 10;

  httpd_handle_t h = nullptr;
  if (httpd_start(&h, &config) != ESP_OK) return false;
  server_ = (void*)h;

  // Legacy compat endpoints. The SPA prefers the richer JSON endpoints in
  // idf_api.cpp, but these are retained so existing tools/probes keep
  // working:
  //   GET  /api/status        — scalar snapshot (Phase 1 ships GET /api/state)
  //   GET  /api/volume?v=N    — registered in idf_api.cpp (JSON l/r + legacy scalar)
  //   POST /api/source?s=N    — old Bluetooth/Network toggle
  //   POST /api/wifi          — form-encoded creds (also driven by the new
  //                             /wifi SPA page and the inline AP-mode portal)
  auto fail_begin = [&](const char* why) -> bool {
    ESP_LOGE(TAG, "HTTP begin failed: %s", why ? why : "unknown");
    httpd_stop(h);
    server_ = nullptr;
    s_wifi = nullptr;
    return false;
  };

  httpd_uri_t status_uri{ .uri="/api/status",   .method=HTTP_GET,  .handler=handle_status,   .user_ctx=cfg_ };
  httpd_uri_t src_uri{    .uri="/api/source",   .method=HTTP_POST, .handler=handle_source,   .user_ctx=cfg_ };
  httpd_uri_t wifi_uri{   .uri="/api/wifi",     .method=HTTP_POST, .handler=handle_wifi,     .user_ctx=cfg_ };
  if (httpd_register_uri_handler(h, &status_uri) != ESP_OK) return fail_begin("/api/status");
  if (httpd_register_uri_handler(h, &src_uri) != ESP_OK) return fail_begin("/api/source");
  if (httpd_register_uri_handler(h, &wifi_uri) != ESP_OK) return fail_begin("/api/wifi");

  // Phase 1 JSON API (POST /api/state, POST /api/volume JSON, /api/mode,
  // /api/channels, /api/eq, /api/reset, …). Lives in idf_api.cpp.
  registerApiHandlers(h, cfg_);

  // SSE endpoint for the Logs page. Registered before the catch-all so
  // /api/logs/stream wins over the static handler's /* pattern.
  geelen_idf::logsRegisterStream(h);

  // SSE endpoint for the SPA's push-based device state. Same registration
  // ordering rationale as the logs stream — must be ahead of `/*`.
  geelen_idf::stateStreamRegister(h);

  // DLNA GET /dlna/desc.xml (etc.) must be registered *before* the SPA
  // catch-all. esp_http_server uses first-match; `/*` would 404 the
  // descriptor and control points would never list the renderer.
  geelen_idf::dlna::registerHttpHandlers(h);

  // Spotify Connect Zeroconf endpoint (GET/POST /spotify_info), must also
  // precede the /* static catch-all.
  geelen_idf::spotifyRegisterHttpHandlers(h);

  // Catch-all static handler, registered last so the /api/* URIs win by
  // prefix-specificity above it. Captive probes are handled inside
  // handle_static (no extra URI slots). A missing `/*` leaves the SPA
  // and captive portal unreachable, so treat it as fatal.
  httpd_uri_t static_uri{ .uri="/*", .method=HTTP_GET, .handler=handle_static, .user_ctx=cfg_ };
  if (httpd_register_uri_handler(h, &static_uri) != ESP_OK) {
    return fail_begin("static /* — raise max_uri_handlers");
  }

  ESP_LOGI(TAG, "HTTP server started (static from /spiffs/web/, JSON API on /api/*)");
  return true;
}

}  // namespace geelen_idf
