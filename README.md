# DOOM Eternal Mobile

**DOOM Eternal Mobile is an as-native-as-it-gets Android port of DOOM Eternal for Nintendo Switch.** The game's original
AArch64 code runs on the phone's CPU (no emulator, no JIT); a small host stands in for the Switch system services, and the
engine draws through the port's **own Vulkan renderer**: no NVN, no Switch graphics API, no translation layer at run time.
Built on [d2r-mobile](https://github.com/jhaizhou-ops/d2r-mobile) (MIT) and my other ports (DOOM 2016, Diablo III,
Torchlight II, Pillars of Eternity, Divinity: Original Sin 2): the native host comes from the DOOM 2016 port, the Vulkan
renderer grew out of the DOS2 one, and the front end, drivers and setup are shared with them.

**The game is not in this repository.** You need your own copy of DOOM Eternal for Switch (base game + **update v983040**)
and your own keys.

Русский: [ниже](#по-русски).

**Install:** step-by-step guide — [docs/INSTALL.md](docs/INSTALL.md) (English) · [docs/INSTALL.ru.md](docs/INSTALL.ru.md)
(по-русски). In short: dump your own game + update v983040 and `prod.keys`, put them into `put-game-files-here/`,
double-click `setup.bat` (or `./setup.sh`), copy `work/DOOM Eternal Mobile` to the phone's `Download` folder and install
the APK from the [Releases page](../../releases/latest) (or build it with `build.bat`, see *Building*).

> [!WARNING]
> **Let me be honest right away: this is not a good port.** It is a moderately crippled one, at a "playable" level, and the
> game is heavy and will stay heavy. On my **Snapdragon 8 Gen 3 / Adreno 750 (Xiaomi 14 Ultra)** it runs at **38–58 FPS**,
> on a Snapdragon 8 Gen 2 at about 26–45 FPS, and the frame rate jumps around a lot. On anything weaker than a
> **Snapdragon 8 Gen 2** it most likely will not be fun. Realistically only **Adreno** and **Maleoon** (Huawei) GPUs.
> It may crash or hang in places I could not check. Read *What to expect* below.

## Screenshots

Captured on the phone (Xiaomi 14 Ultra, Adreno 750, Mesa Turnip), 16:9 with bars on a 20:9 screen. The counter in the
top-left corner is the port's own FPS / frame time overlay (it can be turned off). Game text in Russian.

| | |
|---|---|
| ![Main menu](docs/images/main_menu.jpg) | ![Fight in the ruined city](docs/images/city_fight.jpg) |
| ![Explosion](docs/images/explosion.jpg) | ![Glory kill](docs/images/glory_kill_zombie.jpg) |
| ![Glory kill on a demon](docs/images/glory_kill_demon.jpg) | ![Shooting in the ruins](docs/images/ruins_fight.jpg) |
| ![Close fight](docs/images/close_fight.jpg) | ![Objective and the portal](docs/images/portal.jpg) |

## What to expect

- **DOOM Eternal is a much heavier game than DOOM 2016.** An average DOOM 2016 scene issues about 2 400–3 000 draw calls
  per frame; an average DOOM Eternal scene **9 000–13 000**, even with a limited draw distance. So the game is about four
  times heavier.
- **What was done to make it run at all:** the whole renderer rewritten as native Vulkan instead of translating the Switch's
  graphics API, every render pass that could be merged merged, culling of objects that are not visible before they are
  drawn, cheaper shadows, caching, simpler vertex work for the shading passes, and the work spread across the CPU cores.
  That is where the remaining speed came from.
- **Lowering the resolution barely helps:** the limit is the amount of geometry, not the pixels. The Switch's *Handheld*
  mode gives +1 FPS at best. The picture is kept at the Switch's docked quality on purpose.
- **Small things (pebbles, decals, debris) may pop in and out right in front of you.** That is the price of the port's own
  fast culling of "invisible" objects.
- **Sometimes a fine ripple of little squares shows on some surfaces.** It is a side effect of a combination of the
  optimisations and cannot be fixed without giving them up.
- **Bugs will be fixed where possible. More performance without worse detail or picture quality won't be possible.**
- **The game will heat your phone.** It runs all CPU cores and the GPU flat out. When the phone overheats, Android lowers the
  clocks and the frame rate drops with them; nothing the port can do about that.

### GPUs

| GPU | Status |
|---|---|
| **Adreno** (Snapdragon) | expected to work; tested on Adreno 750. The APK carries its own Mesa Turnip driver build and uses it by default ([drivers/README.md](drivers/README.md)) |
| **Maleoon** (Huawei) | expected to work |
| **Mali**, **PowerVR**, **Xclipse** (Samsung) | **not promised.** Getting the game even barely playable took a lot of optimisation tricks that lean on the GPU and its driver forgiving everything; Adreno and Maleoon do, these are much pickier. Expect artifacts, crashes or no start at all. Of course, I tried to add fixes for the known problem areas, but the optimizations most likely created many new ones. |

If something does not work, [open an issue](../../issues) and attach the log (see *Logs* below), your phone model,
GPU and Android version, and where it happens. You are my only testers.

## What it is, and what it is not

**It is:**

- The original game code, **executing natively** on the phone. Switch and Android phones share the AArch64 instruction set;
  an offline rewriter (`dm/tools/patch_nso.py`, run by setup on your PC) changes only the few instructions that cannot run
  unchanged on Linux (x18 use, TLS reads, system calls, counter reads) into calls to the host.
- An HLE host for the Horizon OS services the game uses (file system, audio, input, account, save data…) and a
  **Vulkan renderer of its own** that receives the engine's render work directly. The game's shaders are translated to
  SPIR-V once, offline, on your PC by setup.
- A phone port with an on-screen gamepad (layout editor, skins), game controllers, a settings gear (⚙) and a pause menu.

**It is not:**

- An emulator, cloud gaming or streaming.
- **A source of game content.** There is no game program, data, shader, text, art or key in this repository, and the APK
  contains none of them. You dump the game from a Switch you own and convert it on your PC. What the repository knows about
  the game (patch addresses, file lists and hashes, structure offsets…) is listed in [docs/DERIVED.md](docs/DERIVED.md).
- Online. The port plays the campaign offline with local saves; online features (Battlemode, Bethesda.net) are not
  available.
- Affiliated with id Software, Bethesda, ZeniMax, Panic Button or Nintendo.

## Requirements

| | |
|---|---|
| Game | your own dump of **DOOM Eternal** (Switch): base game `0100B1A00D8CE000` + **update v983040** `0100B1A00D8CE800` (NSP / NSZ / XCI / XCZ). DLC files are not needed: The Ancient Gods 1 / 2 are already inside the update |
| Keys | `prod.keys` of **your own** console (Lockpick_RCM) |
| PC (for setup) | Windows 10/11, Linux or macOS on x86-64; **~70 GB free** while preparing (NSZ input), **~34 GB** stays; internet the first time (Python packages, .NET 10 SDK, NuGet packages — all go into `tools/.runtime`) |
| Phone | **Android 12+**, arm64, Vulkan 1.1; Adreno or Maleoon GPU; a **Snapdragon 8 Gen 2 class** phone or stronger; 12 GB RAM or more recommended; **~37 GB free** in internal storage |

## Installing

The full step-by-step guide with a FAQ: [docs/INSTALL.md](docs/INSTALL.md).

1. Put the base game, the update v983040 and `prod.keys` into `put-game-files-here/` (any file names).
2. Run setup: **Windows** — double-click `setup.bat`; **Linux / macOS** — `./setup.sh`. It asks before it downloads
   anything (a private Python if none is installed, the Python packages, the .NET 10 SDK). It then checks the files (title
   ids, update version, keys, the program's build id and SHA-256), extracts the game program and patches it for Android,
   extracts the game data (33.2 GB, 642 files) and checks every file against the expected SHA-256 list, and translates the
   game's shaders to Vulkan (3758 bundles, ~0.35 GB). Each step is skipped when its output is already complete, so an
   interrupted setup just continues. Usually ~20 minutes on a fast PC with an SSD, up to 1–2 hours on a slow disk.
   `setup.bat check` shows what is done and what is next.
3. Copy the folder `work/DOOM Eternal Mobile` into the phone's **Download** folder, so that the phone has
   `Download/DOOM Eternal Mobile/romfs` and `Download/DOOM Eternal Mobile/dm`. A USB cable and a file manager are fine;
   with USB debugging on, `setup.bat push` (or `./setup.sh push`) copies only what is missing and can be resumed.
4. Install the APK from the [Releases page](../../releases/latest), start **DOOM Eternal Mobile** and allow
   **All files access**.

The first start of each level builds the graphics pipelines and takes longer; later starts reuse them.

## Settings (gear button ⚙)

Dynamic resolution and its target, frame rate limit (none by default; 30 / 45 / 60 / 90), 3D resolution, aspect ratio
(16:9 with bars by default; *Auto* for the full width of the screen, or 4:3), sharpening, Vulkan driver, safe graphics mode, game language (all ten of the game: English, Russian, French, German, Italian, Spanish, Latin American
Spanish, Brazilian Portuguese, Polish, Japanese), menu language, aim assist,
vibration, Switch mode (docked = full quality by default / handheld), look sensitivity, dead zone, FPS counter and the
on-screen controls (opacity, size, the full layout editor). The pause menu opens the same settings, the gamepad settings
and the layout editor.

## Logs

The game writes its log to `Android/data/org.doometernal.port/files/dm/boot.log` in the phone's internal storage. Copy it
to a PC over USB (the `Android/data` folder is usually visible from a PC), or with USB debugging on:
`adb pull /sdcard/Android/data/org.doometernal.port/files/dm/boot.log`. For a bug report attach that file (and, if setup
failed, the text setup printed), your phone model, GPU and Android version.

## Building

Requirements: Android SDK with NDK r29 (29.0.14206865), CMake ≥ 3.22 and Ninja, JDK 17+ and Gradle, Python 3. Clone with
submodules:

```sh
git clone --recursive <this repository>
# or, in an existing clone:
git submodule update --init --recursive
```

Then build, sign and (optionally) install the APK — `build.bat` on Windows (wraps the PowerShell script), `pwsh`
elsewhere:

```sh
build.bat [-Install <adb serial>] [-DriverApk <released APK>]                 # Windows
pwsh tools/build_apk.ps1 [-Install <adb serial>] [-DriverApk <released APK>]  # Linux / macOS with PowerShell
```

The first run configures the native tree `work/build-android` (Release, `-DDM_GAME=eternal`, Android API 31; the equivalent
by hand: `cmake -S dm/android -B work/build-android -G Ninja -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake
-DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-31 -DCMAKE_BUILD_TYPE=Release -DDM_GAME=eternal -DDM_OPT=-O2
-DDM_WITH_TRANSLATOR=OFF -DDM_WITH_HLE_NVN=OFF`). The script reads every tool path from the environment (`ANDROID_HOME`,
`JAVA_HOME`, `GRADLE`, `PYTHON`) and signs with `DM_KEYSTORE` (default: the Android debug keystore in `~/.android`).
Output: `dist/DOOM-Eternal-Mobile-v<version>-arm64.apk` + `dist/SHA256SUMS.txt`; app id `org.doometernal.port`, version from
`dm/android/eternal/VERSION`. The bundled Turnip driver is not stored here: `-DriverApk` copies it out of a released APK,
or build it yourself ([drivers/README.md](drivers/README.md)); without it the APK uses the system driver. `work/` and
`dist/` are git-ignored; `work/` holds every build output and every game-derived file.

## Repository layout

| Path | What |
|---|---|
| `dm/` | the port: loader and NSO rewriter (`dm/tools`), HLE host (`dm/host`), Vulkan renderer (`dm/gfx`), Android app (`dm/android`), shader translator sources (`dm/gfx/tools`, `dm/third_party/ryujinx`) |
| `tools/` | setup (`setup_eternal.py` and its readers), the APK build script, the Kraken decoder sources (`tools/ooz`) and its Windows build (`tools/ooz_dll/ooz.dll`) |
| `setup.bat`, `setup.sh` | setup for players (Windows / Linux, macOS) |
| `build.bat` | APK build (Windows) |
| `put-game-files-here/` | where your game files and keys go (ignored by Git) |
| `drivers/` | the bundled Turnip driver: its patch, recipe and package description |
| `third_party/libadrenotools` | git submodule (BSD-2-Clause) |
| `docs/` | install guide, third-party code, game-derived records |

## Credits

DOOM Eternal Mobile stands on the work of others — thank you:

- **[d2r-mobile](https://github.com/jhaizhou-ops/d2r-mobile)** by jhaizhou (MIT) — the base of this port: native NSO
  loader and rewriter, HLE host, Vulkan engine, shader translation chain and Android app. Its contributors are credited in
  [docs/upstream/README-d2r-mobile.md](docs/upstream/README-d2r-mobile.md).
- **[nxnative](https://github.com/seedds/nxnative)** by seedds (MIT) and **[nx2android](https://github.com/shirai91/nx2android)**
  (MIT) — host, patcher and translator pieces, Android haptics / ADPF / gamepad code, the gamepad themes.
- **peanuts-native** by igawa6 (GPL-3.0-or-later) — the GPU clock floor, display-rate vote and frame counter heat dot ideas.
- **[GameNative](https://github.com/GameNative/mesa)** (MIT) — the BC → ASTC texture encoder for GPUs without BC textures.
- **[Granite](https://github.com/Themaister/Granite)** by Hans-Kristian Arntzen (MIT) — GPU BC6H / BC7 decode.
- **[BOTWRecompAndroid](https://github.com/mamcjr/BOTWRecompAndroid)** (MIT) — the adrenotools driver loading approach.
- **[libadrenotools](https://github.com/bylaws/libadrenotools)** by Billy Laws (BSD-2-Clause).
- **Ryujinx** shader translator (Ryujinx Team and Contributors, MIT), vendored in `dm/third_party/ryujinx`.
- **[Mesa](https://mesa3d.org) Turnip** (MIT) — the bundled Vulkan driver, built with the recipe of
  **[The412Banner](https://github.com/The412Banner/Banners-Turnip)** plus this port's patch.
- **[ooz](https://github.com/powzix/ooz)** by Powzix (GPL-3.0-or-later) — the Kraken decoder setup uses to read the game's
  shaders.
- bcdec, libdeflate, zlib-ng and the other libraries in `dm/third_party`.

Details per file: [docs/THIRD_PARTY.md](docs/THIRD_PARTY.md).

DOOM © id Software LLC, a ZeniMax Media company. DOOM, id, id Software and id Tech are trademarks of ZeniMax Media Inc.;
the Switch version was developed with Panic Button. Nintendo Switch and NVN are trademarks of Nintendo. This is an
unofficial, non-commercial fan project with no affiliation to any of them. Play it with a copy you own.

## License

GNU General Public License, version 3 or (at your option) any later version — [LICENSE](LICENSE). Parts of this project
come from MIT-licensed projects (mainly d2r-mobile); their MIT notice is kept in [LICENSE-MIT](LICENSE-MIT), and those parts
may still be used under it.

---

## По-русски

Скриншоты — [выше](#screenshots).

**DOOM Eternal Mobile — порт DOOM Eternal для Nintendo Switch на Android, настолько родной, насколько это возможно.**
Программа игры (AArch64) исполняется прямо на процессоре телефона (без эмулятора и JIT), небольшой хост заменяет ей
системные службы Switch, а рисует игра через **собственный Vulkan-рендер** порта: без NVN, без графического API Switch и без
перевода на лету. Основа — [d2r-mobile](https://github.com/jhaizhou-ops/d2r-mobile) (MIT) и мои другие порты (DOOM 2016,
Diablo III, Torchlight II, Pillars of Eternity, Divinity: Original Sin 2): родной хост — из порта DOOM 2016,
Vulkan-рендер вырос из рендера DOS2, а оболочка, драйверы и установка у них общие.

**Игры в репозитории нет.** Нужна своя копия DOOM Eternal для Switch (базовая игра + **обновление v983040**) и свои ключи.
Игра идёт офлайн (кампания, локальные сохранения); сетевые режимы (Battlemode, Bethesda.net) недоступны.

**Установка:** пошаговая инструкция — [docs/INSTALL.ru.md](docs/INSTALL.ru.md). Коротко: снимите свой дамп игры,
обновление v983040 и `prod.keys`, положите их в `put-game-files-here/`, запустите `setup.bat` (или `./setup.sh`),
скопируйте `work/DOOM Eternal Mobile` в папку `Download` телефона и установите APK со [страницы выпусков](../../releases/latest).

> [!WARNING]
> **Скажу честно сразу: порт не хороший.** Он в меру ущербный, на уровне «играть можно», а игра тяжёлая и тяжёлой
> останется. На моём **Snapdragon 8 Gen 3 / Adreno 750 (Xiaomi 14 Ultra)** — **38–58 к/с**, на Snapdragon 8 Gen 2 — около
> 26–45 к/с, и частота кадров сильно скачет. На всём, что слабее **Snapdragon 8 Gen 2**, скорее всего, играть будет не в
> радость. Реально — только видеокарты **Adreno** и **Maleoon** (Huawei). Может падать или зависать там, где я не успел
> проверить.

### Чего ожидать

- **DOOM Eternal намного тяжелее DOOM 2016.** В средней сцене DOOM 2016 около 2 400–3 000 вызовов отрисовки на кадр, в
  средней сцене DOOM Eternal — **9 000–13 000**, и это при ограниченной дальности прорисовки. То есть игра примерно в четыре
  раза тяжелее.
- **Что сделано, чтобы оно вообще шло:** весь рендер переписан на родной Vulkan вместо перевода графического API Switch,
  слиты все проходы отрисовки, какие можно, невидимые объекты отсекаются до отрисовки, тени удешевлены, многое кэшируется,
  вершинная работа проходов освещения упрощена, работа разнесена по ядрам процессора. Оттуда и вся оставшаяся скорость.
- **Снижение разрешения почти не помогает:** упирается всё в количество геометрии, а не в пиксели. Портативный режим Switch
  даёт в лучшем случае +1 к/с. Картинка намеренно держится на уровне Switch в доке.
- **Мелочь (камушки, декали, обломки) может появляться и пропадать прямо перед вами.** Это цена собственного быстрого
  отсечения «невидимых» объектов.
- **Иногда на некоторых поверхностях проступает мелкая рябь квадратиками.** Это побочный эффект сочетания оптимизаций, и
  без отказа от них его не убрать.
- **Ошибки буду исправлять, где получится. А большей скорости без ухудшения детализации и качества картинки не получится.**
- **Телефон будет греться.** Игра нагружает все ядра и видеокарту. При перегреве Android снижает частоты, и кадры падают
  вместе с ними; порт тут ничего не сделает.

### Видеокарты

| GPU | Состояние |
|---|---|
| **Adreno** (Snapdragon) | должно работать; проверено на Adreno 750. В APK свой драйвер Mesa Turnip, он включён по умолчанию ([drivers/README.md](drivers/README.md)) |
| **Maleoon** (Huawei) | должно работать |
| **Mali**, **PowerVR**, **Xclipse** (Samsung) | **не обещаю.** Чтобы игра хоть как-то шла, понадобилось много оптимизационного шаманства, которое опирается на всеядность видеокарты и драйвера: Adreno и Maleoon прощают всё, эти — гораздо привередливее. Ждите артефактов, падений или того, что игра не запустится вовсе. Конечно, я постарался добавить исправления для известных проблемных мест, но оптимизации, скорее всего, создали много новых. |

Если что-то не работает — [откройте issue](../../issues) и приложите лог
(`Android/data/org.doometernal.port/files/dm/boot.log` во внутренней памяти телефона; с ПК по USB эта папка обычно видна,
или `adb pull /sdcard/Android/data/org.doometernal.port/files/dm/boot.log`), модель телефона, GPU, версию Android и где это
случается. Вы — мои единственные тестировщики.

### Что нужно

| | |
|---|---|
| Игра | свой дамп **DOOM Eternal** (Switch): базовая игра `0100B1A00D8CE000` + **обновление v983040** `0100B1A00D8CE800` (NSP / NSZ / XCI / XCZ). DLC не нужны: The Ancient Gods 1 / 2 уже внутри обновления |
| Ключи | `prod.keys` **своей** консоли (Lockpick_RCM) |
| ПК (для установки) | Windows 10/11, Linux или macOS на x86-64; **~70 ГБ свободно** на время подготовки (из NSZ), в конце остаётся **~34 ГБ**; интернет в первый раз (пакеты Python, .NET 10 SDK, пакеты NuGet — всё ложится в `tools/.runtime`) |
| Телефон | **Android 12+**, arm64, Vulkan 1.1; видеокарта Adreno или Maleoon; уровень **Snapdragon 8 Gen 2** или выше; рекомендуется от 12 ГБ ОЗУ; **~37 ГБ свободно** во внутренней памяти |

### Установка

1. Положите базовую игру, обновление v983040 и `prod.keys` в `put-game-files-here/` (имена файлов любые).
2. Запустите установку: **Windows** — двойной щелчок по `setup.bat`; **Linux / macOS** — `./setup.sh`. Перед любой загрузкой
   она спрашивает (свой Python, если его нет; пакеты Python; .NET 10 SDK). Дальше она проверяет файлы, извлекает и готовит
   программу игры, извлекает данные игры (33,2 ГБ, 642 файла) и сверяет каждый файл со списком SHA-256, переводит шейдеры
   игры в Vulkan (3758 пакетов, ~0,35 ГБ). Готовые шаги пропускаются, так что прерванная установка просто продолжается.
   Обычно минут 20 на быстром ПК с SSD, до 1–2 часов на медленном диске. `setup.bat check` покажет, что сделано и что дальше.
3. Скопируйте папку `work/DOOM Eternal Mobile` в папку **Download** телефона, чтобы на телефоне были
   `Download/DOOM Eternal Mobile/romfs` и `Download/DOOM Eternal Mobile/dm`. Подойдут кабель и файловый менеджер; при
   включённой отладке по USB `setup.bat push` (или `./setup.sh push`) докачивает только недостающее.
4. Установите APK со [страницы выпусков](../../releases/latest), запустите **DOOM Eternal Mobile** и разрешите
   **доступ ко всем файлам**.

Первый запуск каждого уровня дольше: собираются графические конвейеры; дальше они берутся готовыми.

### Настройки (шестерёнка ⚙)

Динамическое разрешение и его цель, ограничение кадров (по умолчанию без ограничения; 30 / 45 / 60 / 90), 3D-разрешение,
соотношение сторон (по умолчанию 16:9 с полосами; *Авто* — на всю ширину экрана, или 4:3), резкость, драйвер Vulkan, безопасный режим графики, язык игры (все десять языков игры: английский, русский, французский, немецкий,
итальянский, испанский, латиноамериканский испанский, бразильский португальский, польский, японский), язык меню,
помощь в прицеливании, вибрация, режим Switch (док = полное качество по умолчанию / портативный), чувствительность обзора,
мёртвая зона, счётчик кадров и экранное управление (прозрачность, размер, полный редактор раскладки). Из меню паузы
открываются те же настройки, настройки геймпада и редактор раскладки.

### Сборка, сторонний код, лицензия

Сборка APK — раздел *Building* выше (`build.bat`). Благодарности и сторонний код — *Credits* и
[docs/THIRD_PARTY.md](docs/THIRD_PARTY.md). Лицензия — GPL-3.0-or-later ([LICENSE](LICENSE)); части из проектов под MIT
можно по-прежнему брать по MIT ([LICENSE-MIT](LICENSE-MIT)).

DOOM © id Software LLC, компания ZeniMax Media. Это неофициальный некоммерческий фанатский проект, не связанный с
id Software, Bethesda, ZeniMax, Panic Button или Nintendo. Играйте со своей копией игры.
