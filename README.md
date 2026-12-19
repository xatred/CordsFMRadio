# CordsFMRadio — станция `cordsFM` в колесе радио GTA 6 (VODKA)

Теперь прямо в **игровом колесе радио GTA 6** у тебя будет **две отдельные радиостанции**:

1. **`cordsFM`** — наш мод `CordsFMRadio.asi` (онлайн-поток `cordsfm.pages.dev`, добавляется отдельным слотом прямо в колесо радио `audRadioAudioEntity` с переименованием через `DictLookup` hook).
2. **`Custom Radio`** — готовый мод [`kunaiss/GTA-6-Custom-Radio-Station`](https://github.com/kunaiss/GTA-6-Custom-Radio-Station) для твоих локальных **MP3 / FLAC / WAV / OGG** (с настоящим игровым 3D-звуком из машины, паузой и настройками).

Оба мода не конфликтуют:
- У `Custom Radio` хэш `0xF60CF1EA` (`VIP_RADIO_CUSTOM`).
- У `cordsFM` свой хэш `joaat("VIP_RADIO_CORDSFM")` и своё имя `joaat("CORDSFM_STATION_NAME")`.
- Наш text hook (`0x4FFE10`) **автоматически цепочится** поверх хука `GTA-6-Custom-Radio-Station`, если тот уже установлен — поэтому на колесе видны оба названия.

---

## Шаг 1 — Поставить `Custom Radio` (для MP3)
1. Скачай [`Install-GTA6-Custom-Radio.cmd`](https://github.com/kunaiss/GTA-6-Custom-Radio-Station/releases/latest) из релиза `kunaiss/GTA-6-Custom-Radio-Station`.
2. Запусти и выбери **[1] Install / Update** → укажи папку раннера VODKA.
3. Положи свои MP3 в папку `music`, которую откроет **Pause → Custom Radio Settings → Sources → Local Files → Open Music Folder**.
4. В колесе радио появится станция **`Custom`**.

---

## Шаг 2 — Собрать и поставить `cordsFM` (для `cordsfm.pages.dev`)
1. Запушь обновлённый проект на GitHub:
   ```bash
   cd /home/julliete/.gemini/antigravity/scratch/CordsFMRadio
   git add .
   git commit -m "Add cordsFM radio wheel station"
   git push
   ```
2. Во вкладке **Actions** дождись зелёной галочки у `Build CordsFMRadio.asi` и скачай `CordsFMRadio-win64`.
3. Скопируй **`CordsFMRadio.asi`** и **`CordsFMRadio.ini`** в папку `mods/` в VODKA (**MODS → Open mods folder**).
4. Включи **Native mods** → **Refresh** → **PLAY**.

В машине открой колесо радио — там будут **обе станции**:
- **`Custom`** → твои локальные MP3
- **`cordsFM`** → твой поток `https://cordsfm.pages.dev/` (запускается автоматически при выборе `cordsFM` и останавливается при переключении на любую другую станцию!)

### Настройки в `CordsFMRadio.ini`
- `StationName=cordsFM` — название станции в колесе
- `WheelMode=1` — добавлять `cordsFM` прямо в колесо радио (поставь `0`, если нужны только хоткеи)
- `IconSlot=0` — иконка в колесе (`0` = стандартная, `1..22` = копия иконки слота N)
- `StreamUrl=https://cordsfm.pages.dev/` — URL потока / плейлиста / JSON

### Запасные горячие клавиши
- `F7` — вкл/выкл вручную
- `F8` — переключить `Stream` ↔ `Local MP3`
- `F9` — перезагрузить `.ini`
- `Num+` / `Num-` — громкость ±5%
