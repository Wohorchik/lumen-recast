# Lumen Recast

**English** | [Русский](README.ru.md) | [Русский ниже](#lumen-recast-1)

A PC port of *Pokémon Legends: Z-A* (Nintendo Switch, version 2.0.2). The game's ARM64 code is statically recompiled to a native Windows x86-64 program, and its NVN graphics calls run on Vulkan. The port grows out of totk-pc-recomp and uses code and design from the LAS Recomp, MacNativeGames and other projects listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

[![CI](https://github.com/wohorchik/lumen-recast/actions/workflows/ci.yml/badge.svg)](https://github.com/wohorchik/lumen-recast/actions/workflows/ci.yml)

**Windows only. Linux is not supported and has not been tested.**

**Status: Preview, in development. Unofficial project, not affiliated with Nintendo, Game Freak or The Pokémon Company.** This repository holds the sources. The launcher and setup (`LumenRecast.exe`, no game files in it) is built from these sources by `tools/make_release.py`; the Preview is on the [Releases](https://github.com/wohorchik/lumen-recast/releases) page as `v0.3.13-preview` (`LumenRecast-Preview.zip`, marked as a pre-release).

## Features

- **60 fps.** The game's own 30 fps mode is raised to 60 (`fps_limit` 30 or 60, switchable while the game runs).
- **DLAA and DLSS.** DLAA anti-aliasing is on by default when `nvngx_dlss.dll` is present (it is not shipped, see below); DLSS Quality, Balanced and Performance draw a smaller 3D scene and are new and lightly tested.
- **Mouse and keyboard.** Mouse camera with adjustable sensitivity, keyboard bindings, remapping, plus gamepad support with Nintendo or Xbox button layouts and PC or PlayStation button prompts ([docs/controls.md](docs/controls.md)).
- **Russian language.** `ru-patcher/` builds a Russian mod from your own RomFS, with Cyrillic menu fonts.
- **Mods.** Replacement-file (RomFS) mods for Switch emulators are loaded from the `mods` folder, and the menu can switch them on and off and set their order. Mods that change the same archived files get one merged file index ([docs/mods.md](docs/mods.md)). Mods that patch code do not work.
- **Save slots.** The launcher keeps several save slots and can export a slot's save to a folder or import one from a folder (a backup is made first; the game must be closed).

## Compatibility

**Tested on one PC only:** NVIDIA GeForce RTX 5060 Ti, AMD Ryzen 7, Windows 11, game version 2.0.2.

**Not tested:** AMD and Intel graphics, Intel processors, Windows 10, long play sessions, battles in depth, a full
playthrough, the DLC.

**Known limits:**

- 60 frames per second by default (30 or 60). Above 60 is experimental: `za_highfps = 1` in `lumen.ini` lets `fps_limit` go to 90, 120 or 144 (checked up to 144; some scenes are not tested above 60, see `docs/za-frame-timing.md`).
- AMD and Intel graphics are untested; the port is only known to run on NVIDIA.
- DLSS Quality, Balanced and Performance (a smaller 3D scene) are new and lightly tested; DLAA is recommended.
- Mods that patch the game's code do not work.
- Windows only.

**Needed:** a processor with AVX2 (x86-64-v3), a graphics card with a current Vulkan driver, and about 20 GB of free
space for the setup.

## What this repository does not contain

- **No game files.** No base game, updates, DLC, RomFS, ExeFS, keys, firmware, or game fonts. (The bundled Roboto font is a third-party font; see THIRD_PARTY_NOTICES.md.) You need your own legally obtained copy of the game and your own keys.
- **No message files from the game and no third-party translation packs.** `ru-patcher/` builds the Russian language mod on your PC from your own RomFS. It does carry a Russian translation of the game's text (some names and codes in it stay in Latin letters), built on the Russian machine translation by Larich_D (reworked and extended in this project), font skeletons with our own Cyrillic glyphs, Cyrillic outlines of Roboto Condensed (Apache-2.0) that are added to your own copy of the game's menu fonts, and two button pictures; the Latin glyphs are taken from your game's fonts. A third-party pack of translated menu pictures is optional and is not included (its licence is unknown).
- **No generated code.** `generated/` holds C that the recompiler lifts from the game's code. It is produced on your machine from your files and is never published.
- **No shader caches, no texture packs, no captured saves, profiles, logs or input recordings.** The only shader data is in `shader-prep/`: a list of shader code hashes with their bind state, and a starter set of pipeline keys (pipeline states and shader ids). That is metadata, no game code (`tools/check_content.py` accepts only those two shapes); the port uses them to prepare shaders and pipelines from your own files.
- **No NVIDIA DLSS runtime** (`nvngx_dlss.dll`). The DLAA code declares NVIDIA's NGX interface (`runtime/vk_dlaa.c`), but the DLL is not shipped. It has to come from NVIDIA separately.

## Layout

| Folder | Contents |
|---|---|
| `recomp/` | The recompiler: reads the game's ExeFS and writes C code (`gen.py`, lifter, SIMD lowering, layout). |
| `runtime/` | The host runtime: Horizon OS services, NVN to Vulkan renderer, audio, input, the in-game menu, and the upscaling passes. |
| `launcher-lumen/` | Lumen Recast launcher, `LumenRecast.exe` (Dear ImGui, DirectX 11): settings screen and start. Writes `lumen.ini` and starts the game. |
| `installer/` | The setup screen of `LumenRecast.exe` (or `--prepare`): checks the game version, builds the game from your files. |
| `ru-patcher/` | Builds the Russian mod from your own RomFS (`make-russian.bat`). |
| `tools/` | Extraction, build and check scripts. `tools/vendor/` holds unmodified upstream code (MacNativeGames, Ryujinx), see its licence files. `tools/xlate/` is the shader translator. |
| `games/za/` | The game profile (ids and version values, no game data). |
| `tests/` | Tests for the recompiler, the runtime helpers and the extraction tools. |
| `docs/` | Build, architecture and user notes. |

## Building

The steps are in [docs/building.md](docs/building.md). In short:

1. Install MSYS2 UCRT64 (or use the llvm-mingw toolchain the scripts fetch).
2. Create the Python environments that `docs/building.md` describes.
3. Point `config.local.toml` (copy `config.example.toml`) at your own game files and keys. This file is ignored by git.
4. Run the extraction and recompile steps. They write everything under `build/` and `generated/`.

This README has not been verified as a complete build from a clean clone. The steps above are the ones `docs/building.md` describes; check them against that file before you rely on them.

## Licence

Code written for this project and the upstream code it builds on are under the MIT licence (see [LICENSE](LICENSE)). Third-party components keep their own licences and copyright notices, listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Issues and contributions

Never attach game files, keys (`prod.keys`, `title.keys`), dumps, RomFS or ExeFS contents, shader or driver caches, or generated code to issues or pull requests. Logs are fine; read them first and remove personal paths. `python tools/check_content.py` flags such files; run it before a commit. You must own a legal copy of the game; this project does not help to obtain one.

## Disclaimer

Lumen Recast is an unofficial fan project. It is not made, endorsed or supported by Nintendo, Game Freak, The Pokémon Company or Creatures Inc. *Pokémon* and *Pokémon Legends: Z-A* are trademarks of their owners. You must own a legal copy of the game to use this software with it. The game, keys and firmware are not included.

## Moving saves to a new version

Saves live in `build\lumen-prepare\profile` inside the Lumen Recast folder (other slots in `build\lumen-prepare\saves`). Unpacking a new version over the old folder keeps them. If you unpack it into a new folder:

1. Install the game in the new version, close the game.
2. In the launcher's settings, find the save slots. If the list is empty, type a name and press «Новый слот», then «Сделать активным».
3. Press «Импорт из папки» twice and pick `build\lumen-prepare\profile` of the old folder. Repeat into another slot for each further slot.
4. Press «Сохранить и назад».

Do not delete the old folder until you have seen your save in the new one. Before a new build first starts, the launcher also copies the saves to `profile\backups`; these copies are listed under «Копии» and can be restored there.

## Updating from an older build

Settings written by an older build still work: `lumen.ini` is copied from `totk.ini` once, `LUMEN_*` environment variables are aliases of the old `TOTK_*` ones.

---

# Lumen Recast 

Порт *Pokémon Legends: Z-A* (Nintendo Switch, версия 2.0.2) на ПК. ARM64-код игры статически перекомпилируется в нативную программу для Windows x86-64, а графические вызовы NVN выполняются через Vulkan. Порт вырос из totk-pc-recomp и использует код и решения из LAS Recomp, MacNativeGames и других проектов, перечисленных в [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

[![CI](https://github.com/wohorchik/lumen-recast/actions/workflows/ci.yml/badge.svg)](https://github.com/wohorchik/lumen-recast/actions/workflows/ci.yml)

**Только Windows. Linux не поддерживается и не проверялся.**

**Статус: Preview, в разработке. Неофициальный проект, не связан с Nintendo, Game Freak и The Pokémon Company.** В этом репозитории лежат исходники. Лаунчер и установщик (`LumenRecast.exe`, без файлов игры) собирается из них скриптом `tools/make_release.py`; готовые архивы появятся в разделе Releases, когда будут опубликованы.

## Возможности

- **60 кадров в секунду.** Родной режим игры в 30 кадров/с поднят до 60 (`fps_limit` 30 или 60, переключается во время игры).
- **DLAA и DLSS.** Сглаживание DLAA включено по умолчанию, если рядом лежит `nvngx_dlss.dll` (она не поставляется, см. ниже); DLSS «Качество», «Баланс» и «Производительность» рисуют 3D-сцену меньше, они новые и проверены мало.
- **Мышь и клавиатура.** Камера мышью с настройкой чувствительности, клавиатурные назначения и переназначение, а также геймпад с раскладкой Nintendo или Xbox и подсказками кнопок для ПК или PlayStation ([docs/controls.md](docs/controls.md)).
- **Русский язык.** `ru-patcher/` собирает русский мод из вашего RomFS, с кириллическими шрифтами меню.
- **Моды.** Моды-замены файлов (RomFS) для эмуляторов Switch загружаются из папки `mods`; меню включает и выключает их и задаёт порядок. Для модов, меняющих одни и те же файлы в архиве, строится один общий индекс файлов ([docs/mods.md](docs/mods.md)). Моды, патчащие код, не работают.
- **Слоты сохранений.** Лаунчер ведёт несколько слотов сохранений и умеет экспортировать сохранение слота в папку и импортировать из папки (сначала делается резервная копия; игра должна быть закрыта).

## Совместимость

**Проверено только на одном ПК:** NVIDIA GeForce RTX 5060 Ti, AMD Ryzen 7, Windows 11, версия игры 2.0.2.

**Не проверялось:** видеокарты AMD и Intel, процессоры Intel, Windows 10, долгие игровые сессии, бои вглубь,
прохождение целиком, DLC.

**Известные ограничения:**

- По умолчанию до 60 кадров в секунду (30 или 60). Выше 60 экспериментально: `za_highfps = 1` в `lumen.ini` разрешает `fps_limit` 90, 120 или 144 (проверено до 144; часть сцен выше 60 не проверена, см. `docs/za-frame-timing.md`).
- Видеокарты AMD и Intel не проверялись; работа подтверждена только на NVIDIA.
- DLSS «Качество», «Баланс» и «Производительность» (3D-сцена меньше) новые и проверены мало; советуем DLAA.
- Моды, меняющие код игры, не работают.
- Только Windows.

**Нужно:** процессор с AVX2 (x86-64-v3), видеокарта со свежим драйвером Vulkan и около 20 ГБ свободного места для
установки.

## Чего в репозитории нет

- **Нет файлов игры.** Ни самой игры, ни обновлений, DLC, RomFS, ExeFS, ключей, прошивки, ни шрифтов игры. (Шрифт Roboto в составе проекта сторонний, см. THIRD_PARTY_NOTICES.md.) Нужна собственная, легально полученная копия игры и свои ключи.
- **Нет файлов с текстом из игры и сторонних пакетов перевода.** `ru-patcher/` собирает русский языковой мод на вашем ПК из вашего же RomFS. При этом в нём лежит русский перевод текста игры (часть имён и кодов в нём осталась латиницей), созданный на основе машинного перевода Larich_D (переработан и дополнен в этом проекте), заготовки шрифтов с нашей кириллицей, кириллица Roboto Condensed (Apache-2.0), которая добавляется в вашу копию шрифтов меню игры, и две картинки кнопок; латинские буквы берутся из шрифтов вашей игры. Сторонний пакет переведённых картинок меню необязателен и не включён (лицензия неизвестна).
- **Нет сгенерированного кода.** В `generated/` лежит C-код, который рекомпилятор получает из кода игры. Он создаётся на вашей машине из ваших файлов и никогда не публикуется.
- **Нет кэшей шейдеров, наборов текстур, чужих сохранений, профилей, логов и записей ввода.** Из шейдерных данных есть только `shader-prep/`: список хэшей кода шейдеров с их состоянием привязок и стартовый набор ключей конвейеров (состояния конвейеров и идентификаторы шейдеров). Это метаданные без кода игры (`tools/check_content.py` пропускает только эти два формата); порт по ним готовит шейдеры и конвейеры из ваших файлов.
- **Нет среды выполнения NVIDIA DLSS** (`nvngx_dlss.dll`). Код DLAA объявляет интерфейс NGX от NVIDIA (`runtime/vk_dlaa.c`), но сама DLL не поставляется. Её нужно взять у NVIDIA отдельно.

## Структура

| Папка | Содержимое |
|---|---|
| `recomp/` | Рекомпилятор: читает ExeFS игры и пишет C-код (`gen.py`, лифтер, SIMD, раскладка). |
| `runtime/` | Среда выполнения: службы Horizon OS, рендерер NVN на Vulkan, звук, ввод, внутриигровое меню и проходы апскейла. |
| `launcher-lumen/` | Лаунчер Lumen Recast, `LumenRecast.exe` (Dear ImGui, DirectX 11): экран настроек и запуск. Пишет `lumen.ini` и запускает игру. |
| `installer/` | Окно установки в `LumenRecast.exe` (или `--prepare`): проверяет версию игры и собирает игру из ваших файлов. |
| `ru-patcher/` | Собирает русский мод из вашего RomFS (`make-russian.bat`). |
| `tools/` | Скрипты извлечения, сборки и проверки. В `tools/vendor/` лежит неизменённый код других проектов (MacNativeGames, Ryujinx), см. их файлы лицензий. `tools/xlate/` это транслятор шейдеров. |
| `games/za/` | Профиль игры (идентификаторы и значения версий, без данных игры). |
| `tests/` | Тесты рекомпилятора, вспомогательного кода среды выполнения и инструментов распаковки. |
| `docs/` | Заметки по сборке, архитектуре и для пользователей. |

## Сборка

Шаги описаны в [docs/building.md](docs/building.md). Коротко:

1. Установите MSYS2 UCRT64 (или используйте набор llvm-mingw, который скачивают скрипты).
2. Создайте окружения Python, описанные в `docs/building.md`.
3. Укажите в `config.local.toml` (копия `config.example.toml`) ваши файлы игры и ключи. Этот файл git игнорирует.
4. Запустите шаги извлечения и рекомпиляции. Всё записывается в `build/` и `generated/`.

Полная сборка с чистого клона по этому README не проверялась. Шаги выше взяты из `docs/building.md`; сверьтесь с этим файлом, прежде чем на них полагаться.

## Лицензия

Код, написанный для этого проекта, и код других проектов, на котором он основан, распространяются по лицензии MIT (см. [LICENSE](LICENSE)). Сторонние компоненты сохраняют свои лицензии и уведомления об авторских правах, они перечислены в [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Баг-репорты и вклад

Не прикладывайте к issues и pull request'ам файлы игры, ключи (`prod.keys`, `title.keys`), дампы, содержимое RomFS и ExeFS, кэши шейдеров и драйвера и сгенерированный код. Логи можно, но сначала прочитайте их и уберите личные пути. `python tools/check_content.py` находит такие файлы; запускайте перед коммитом. У вас должна быть законная копия игры; проект не помогает её получить.

## Отказ от ответственности

Lumen Recast это неофициальный фанатский проект. Он не создан, не одобрен и не поддерживается Nintendo, Game Freak, The Pokémon Company и Creatures Inc. *Pokémon* и *Pokémon Legends: Z-A* являются товарными знаками их владельцев. Чтобы использовать это программное обеспечение с игрой, у вас должна быть законная копия игры. Игра, ключи и прошивка в проект не входят.

## Перенос сохранения в новую версию

Сохранения лежат в `build\lumen-prepare\profile` внутри папки Lumen Recast (остальные слоты в `build\lumen-prepare\saves`). Если распаковать новую версию поверх старой папки, они останутся на месте. Если распаковать в новую папку:

1. Установите игру в новой версии и закройте её.
2. В настройках лаунчера найдите слоты сохранений. Если список пуст, введите название, нажмите «Новый слот», затем «Сделать активным».
3. Дважды нажмите «Импорт из папки» и выберите `build\lumen-prepare\profile` из старой папки. Остальные слоты переносите так же, каждый в свой слот.
4. Нажмите «Сохранить и назад».

Не удаляйте старую папку, пока не увидите своё сохранение в новой. Перед первым запуском новой сборки лаунчер также копирует сохранения в `profile\backups`; эти копии видны в списке «Копии», и их можно восстановить оттуда.

## Обновление со старой сборки

Настройки, записанные старой сборкой, продолжают работать: `lumen.ini` один раз копируется из `totk.ini`, переменные окружения `LUMEN_*` являются псевдонимами прежних `TOTK_*`.
