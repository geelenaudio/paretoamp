# Instrukcja aktualizacji firmware `v0.2.8.1` (z pełnym czyszczeniem NVS)

Poniższa instrukcja przeprowadzi Cię krok po kroku przez aktualizację repozytorium do aktualnej gałęzi **`main`** oraz wgranie nowego firmware fabrycznego **`v0.2.8.1`** (z wyczyszczeniem starej pamięci NVS).

> **Uwaga:** Ta procedura kasuje wszystkie zapisane ustawienia w płytce (Wi-Fi, nazwę urządzenia, Snapserver, presety EQ). Po wgraniu płytka uruchomi się z nowymi, gotowymi ustawieniami domyślnymi i poprosi o ponowne podanie Wi-Fi.

---

## 1. Otwórz terminal w folderze repozytorium

1. Otwórz folder z projektem `paretoamp-S3N16R8` w **Eksploratorze plików** Windows.
2. Kliknij **prawym przyciskiem myszy na pustym miejscu** wewnątrz tego folderu.
3. Wybierz **Otwórz w terminalu** (*Open in Terminal*).

---

## 2. Zaktualizuj repozytorium do samej gałęzi `main`

Najpierw sprawdź nazwę zdalnego repozytorium (`origin` albo np. `fork`):

```powershell
git remote -v
```

*(W poniższych komendach używamy `origin` — jeśli u Ciebie zdalne repo nazywa się inaczej, np. `fork`, podmień słowo `origin` na tę nazwę.)*

Następnie pobierz najnowszy kod, przełącz się na `main`, zrównaj go z wersją z GitHuba i usuń stare lokalne gałęzie:

```powershell
git fetch origin --prune --tags
git checkout -B main origin/main
git reset --hard origin/main
git branch | Where-Object { $_.Trim() -ne "* main" } | ForEach-Object { git branch -D ($_.Trim()) }
git status
```

Sprawdź, czy widzisz plik z nowym firmware:

```powershell
dir firmware\S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.1.bin
```

---

## 3. Podłącz płytkę i sprawdź port `COM`

1. Podłącz płytkę kablem USB do portu **UART (CH343)** *(zwykle port z opisem USB-Enhanced-SERIAL / CH343 — nie wymaga wciskania przycisków)*.
2. Sprawdź numer portu `COM` w terminalu:

```powershell
[System.IO.Ports.SerialPort]::GetPortNames()
```

Zapamiętaj numer swojego portu (np. `COM5`, `COM6`, `COM8` — w przykładach poniżej używamy **`COM8`**, podmień go na swój).

> **Jeśli używasz natywnego portu USB-C na ESP32-S3 zamiast portu UART:** przytrzymaj przycisk **BOOT**, kliknij krótko **RESET**, a potem puść **BOOT** — dopiero wtedy pojawi się port do wgrywania.

---

## 4. Sprawdź (lub zainstaluj) `esptool`

```powershell
esptool version
```

Jeśli komenda nie działa, zainstaluj `esptool`:

```powershell
pip install esptool
```

---

## 5. Wyczyść całą pamięć (`erase-flash` + NVS) i wgraj firmware `v0.2.8.1`

Upewnij się, że nie masz otwartego monitora portu szeregowego, i wykonaj dwie komendy (podmieniając `COM8` na swój port):

```powershell
esptool --chip esp32s3 --port COM8 --baud 460800 erase-flash
esptool --chip esp32s3 --port COM8 --baud 460800 write-flash 0x0 firmware\S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.1.bin
```

*(Jeśli wgrywanie nie chce się połączyć, zmniejsz prędkość z `460800` na `115200`. Na końcu powinno pojawić się `Hash of data verified.`.)*

> **Opcjonalnie — weryfikacja sumy kontrolnej pliku przed wgraniem:**
> ```powershell
> Get-FileHash firmware\S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.1.bin -Algorithm SHA256
> ```
> Oczekiwany SHA-256 znajdziesz w pliku `firmware\SHA256SUMS.txt`.

---

## 6. Pierwsze uruchomienie i konfiguracja Wi-Fi

1. Po zakończeniu wgrywania płytka uruchomi się automatycznie (w razie potrzeby naciśnij **RESET**).
2. Usłyszysz komunikaty głosowe **Wi-Fi not connected** oraz **USB mode**.
3. Połącz komputer lub telefon z otwartą siecią Wi-Fi **`Geelen-Audio`** (bez hasła).
4. Otwórz w przeglądarce stronę **`http://192.168.4.1/`** *(na Windows może otworzyć się automatycznie)*.
5. Uzupełnij:
   - nazwę i hasło domowego Wi-Fi,
   - **Hostname** / **Nazwę przyjazną** (np. `audio-s3-pokoj`),
   - opcjonalnie adres **Snapserver** (jeśli używasz Snapcasta),
   - kliknij **Validate & save**.
6. Po restarcie (~5 s) panel Web UI będzie dostępny pod `http://<hostname>.local/` lub adresem IP przydzielonym przez router.

---

## 7. Co jest już ustawione domyślnie w `v0.2.8.1`

Po czystym wgraniu nie musisz ręcznie przeklikiwać podstawowych ustawień — masz już gotowe:
- **Tryb:** `USB` z włączonym **USB Auto-Switch** dla wszystkich protokołów (`Spotify`, `AirPlay`, `DLNA`, `Snapclient`).
- **LED WS2812:** tryb **Protocol / Static**, jasność `31%`, nowe kolory domyślne: Spotify `#2B9800`, AirPlay `#004BBE`, DLNA `#6300C6`, Snapclient `#C55000`, USB `#C09800`, Mute `#C40000`.
- **Głośność / enkoder:** Master `100%` (`Software`), startowe głośności: Snapclient `20%`, AirPlay `20%`, Spotify `20%`, DLNA `50%`, USB sterowane przez host; kroki enkodera: Master `10%`, USB `10%`, pozostałe protokoły `5%`; `Hold = 200 ms`, `Double-click = 400 ms`; `At 0% = Mute` dla Spotify i USB.
- **EQ:** włączone, płaskie pasma (`0 dB`), **Headroom = Auto**.
- **Logi:** wszystkie wyłączone (`audio_stats_log`, `uart_logs`, `knob_logs` = `Off`) — zielona dioda TX nie mruga bez potrzeby.

*(Jeśli używasz OpenWrt na 2.4 GHz i słyszysz okazjonalne przycięcia na Snapcast, zajrzyj do `docs/wifi_24ghz_tuning.md` — wyłączenie `Multicast to unicast` i ustawienie `HE20` rozwiązuje problem.)*
