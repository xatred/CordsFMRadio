# CordsFMRadio — кастомное радио для VODKA v0.8.1 (Windows + Linux)

Кастомное радио с поддержкой **потока `cordsfm.pages.dev`** и **локальных MP3/FLAC/OGG/WAV/M4A**:

- **Windows 10/11 и Wine/Proton (`.asi` мод):** использует **`miniaudio`** (чистый C-декодер MP3/WAV/FLAC без проблемного `mfplay.dll`) + `WinHTTP` для потоков.
- **Linux (сразу без сборки):** готовый компаньон [linux/run.sh](linux/run.sh) на базе `ffplay` / `mpv`, который использует тот же `config/CordsFMRadio.ini` и ту же папку с музыкой.

---

## Вариант 1 — Linux (работает сразу, без сборки)

Нужен `ffplay` (из пакета `ffmpeg`) или `mpv`.

```bash
cd /home/julliete/.gemini/antigravity/scratch/CordsFMRadio
./linux/run.sh --play
```

Или сразу в режиме локальных MP3:
```bash
./linux/run.sh --mode mp3 --music ~/Music --play
```

Управление в терминале:
- `p` / `Space` — вкл/выкл радио
- `m` — переключить `stream` ↔ `mp3`
- `n` / `b` — следующий / предыдущий трек
- `+` / `-` — громкость ±5%
- `r` — перезагрузить `CordsFMRadio.ini` и папку `music/`
- `q` — выход

---

## Вариант 2 — Windows и Wine/Proton (`.asi` мод в `mods/`)

### Сборка `.asi`
1. **Локально на Windows:** установите Visual Studio 2022 (Desktop development with C++ + CMake) и запустите `build.bat` (CMake сам подтянет `miniaudio`).
2. **Через GitHub Actions:** запушьте папку в GitHub — `.github/workflows/build.yml` соберёт `CordsFMRadio.asi` и `CordsFMRadio.ini` в **Actions → Artifacts**.

### Установка в VODKA v0.8.1
1. Откройте вкладку **MODS → Open mods folder**.
2. Скопируйте в папку `mods/`:
   - `CordsFMRadio.asi`
   - `CordsFMRadio.ini`
   - папку `CordsFMRadio/music/` (сюда кладите свои `.mp3`/`.wav`/`.flac`)
3. Включите **Native mods** и нажмите **Refresh**.

### Горячие клавиши в игре (меняются в `CordsFMRadio.ini`)

| Клавиша | Действие |
|---|---|
| `F7` | Включить / выключить радио |
| `F8` | Переключить `Stream (cordsfm.pages.dev)` ↔ `Local MP3` |
| `F9` | Перезагрузить `CordsFMRadio.ini` и папку `music/` |
| `PageDown` / `PageUp` | Следующий / предыдущий трек (MP3) |
| `Num +` / `Num -` | Громкость ±5% |

Лог пишется в `mods/CordsFMRadio.log`.

---

## Настройка `cordsfm.pages.dev`

В `CordsFMRadio.ini`:
```ini
Mode=stream
StreamUrl=https://cordsfm.pages.dev/
```
Если на сайте поток отдаётся через JS/WebAudio (без прямой ссылки в HTML), укажите прямой URL аудиопотока (`.mp3` / `.aac` / `.ogg` / `.m3u8` / `.m3u`) в `StreamUrl=`.

> **Адаптер «только в машине»:** `src/game_hook.cpp` оставлен безопасным без захардкоженных офсетов памяти (чтобы VODKA не крашился). При желании туда подключаются обёртки `ViceHook` / `gta6-modding-sdk`.
