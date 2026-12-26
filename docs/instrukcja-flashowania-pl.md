# Instrukcja flashowania

Ta strona opisuje wgranie obrazu fabrycznego Pareto Amp. Zapis pod
offsetem `0x0` **kasuje NVS**: Wi-Fi, EQ, presety i nazwę urządzenia.

Pełna wersja angielska: [Using the firmware](using-firmware.md).
Instalator w przeglądarce:
[geelenaudio.github.io/flasher](https://geelenaudio.github.io/flasher/).
Własne piny: [Custom firmware with Docker](custom-firmware.md)
(`ghcr.io/geelenaudio/paretoamp-builder:vX.Y.Z`).

## 1. Wybierz plik dla swojej płytki

Pobierz obraz z
[GitHub Releases](https://github.com/geelenaudio/paretoamp/releases).

| Płytka | Plik | `--chip` |
| ------ | ---- | -------- |
| Amped-ESP32 (WROVER 8 MB) | `pareto-amp-amped-esp32-vX.Y.Z.bin` | `esp32` |
| Amped-ESP32 (WROVER 4 MB) | `pareto-amp-amped-esp32-4mb-vX.Y.Z.bin` | `esp32` |
| Louder-ESP32 / Plus | `pareto-amp-louder-esp32-vX.Y.Z.bin` | `esp32` |
| Amped-ESP32-S3 (N8R8) | `pareto-amp-amped-esp32s3-vX.Y.Z.bin` | `esp32s3` |
| Amped-ESP32-S3 (N16R8) | `pareto-amp-amped-esp32s3-n16r8-vX.Y.Z.bin` | `esp32s3` |
| Louder-ESP32-S3 | `pareto-amp-louder-esp32s3-vX.Y.Z.bin` | `esp32s3` |

`X.Y.Z` to tag wydania bez litery `v`. Obraz Amped nie obsługuje TAS,
więc na płytce Louder EQ zostanie programowe. Obraz 8 MB nie pasuje do
modułu 4 MB. Obraz N16R8 nie pasuje do N8R8.

Piny: [hardware/README.md](hardware/README.md).

## 2. Zainstaluj esptool

```sh
pip install esptool
esptool version
```

Potrzebny jest kabel USB z danymi i port szeregowy: zwykle
`/dev/ttyUSB0` (WROVER), `/dev/ttyACM0` (S3) albo `COMx` w Windows.

## 3. Wgraj pod `0x0`

Na S3, jeśli port się nie pojawia: przytrzymaj **BOOT**, naciśnij
**RESET**, puść **BOOT**.

```sh
esptool --chip esp32 --port /dev/ttyUSB0 write-flash 0x0 pareto-amp-amped-esp32-vX.Y.Z.bin
esptool --chip esp32s3 --port /dev/ttyACM0 write-flash 0x0 pareto-amp-amped-esp32s3-n16r8-vX.Y.Z.bin
```

Podmień nazwę pliku na obraz swojej płytki. Po zakończeniu naciśnij
RESET.

Aktualizacja bez kasowania NVS: sklonuj tag i uruchom `task fw:flash`
([Development](development.md)).

## 4. Pierwsze uruchomienie

1. Dołącz do otwartej sieci **Geelen-Audio**.
2. Otwórz [http://192.168.4.1/](http://192.168.4.1/).
3. Zapisz domowe Wi-Fi.

Dalsza obsługa: [Operating guide](operating_guide.md).
