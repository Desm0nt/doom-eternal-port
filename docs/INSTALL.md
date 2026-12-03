# Installing DOOM Eternal Mobile — step by step

Русская версия: [INSTALL.ru.md](INSTALL.ru.md).

DOOM Eternal Mobile runs **your own copy** of DOOM Eternal for Nintendo Switch on an Android phone. This project contains no
game files and never shares game files or console keys: you dump them from a Switch you own. A setup program on your PC turns
your dump into a game folder (~34 GB), you copy that folder to the phone and install the app.

Plan for about an hour: most of it is setup unpacking 33 GB of game data and copying the folder to the phone.

> [!WARNING]
> The game is heavy. Tested on Snapdragon 8 Gen 3 (Adreno 750); on phones weaker than a Snapdragon 8 Gen 2 it will most likely
> not be fun. Realistically only Adreno and Huawei Maleoon GPUs: Mali, PowerVR and Xclipse are not promised to work at all. Read *What to expect* in the [README](../README.md)
> before you spend an hour on this.

## What you need

**From your Switch** (see step 1):

| What | Details |
|---|---|
| DOOM Eternal base game | title id `0100B1A00D8CE000`, from your cartridge or eShop copy |
| Update **v983040** | title id `0100B1A00D8CE800`. Only this exact update works (the port is made for its code). Dump tools usually put it in the file name, e.g. `...[0100B1A00D8CE800][v983040].nsp` |
| `prod.keys` | the keys of **your own** console |

No DLC files are needed: the content of The Ancient Gods 1 / 2 is already part of update v983040 (DLC files in the folder are
simply skipped).

The game and the update can be **NSP, NSZ, XCI or XCZ**, in any combination. Split dumps from a FAT32 SD card work too (a folder
with parts `00`, `01`, … or `name.xc0`, `name.xc1`, …). File names do not matter: setup recognises the files by their content.

**A PC** with Windows 10/11 (64-bit), Linux or macOS on x86-64:

- about **70 GB of free disk space** while preparing from NSZ / XCZ (less from NSP / XCI); **~34 GB** stays at the end;
- internet on the first run: setup downloads a few helper tools (Python packages, Microsoft .NET 10 SDK, the NuGet packages of
  the shader translator, and Python itself on Windows if you have none). It asks before it downloads and puts everything only
  inside its own folder (`tools/.runtime`). Later runs work offline.
- Linux / macOS: a C++ compiler (g++ or clang) once, for the Kraken decoder setup builds; ARM Macs only through Rosetta.

**A phone:**

- Android 12 or newer, 64-bit, Vulkan 1.1;
- a Snapdragon 8 Gen 2 class phone or stronger (Adreno; Huawei Maleoon is expected to work too);
- 12 GB of RAM or more recommended;
- about **37 GB free** in internal storage;
- a USB cable (or another way to copy the folder to the phone).

## Step 1. Get the game files and keys from your Switch

This needs a Switch that can run homebrew (how to get there is not covered here).

1. Install the game and update v983040 on the Switch.
2. Dump them with [nxdumptool](https://github.com/DarkMatterCore/nxdumptool): installed or eShop copy → *NSP*; cartridge →
   *XCI* (the installed update is dumped separately as NSP). For NSP dumps turn on **"remove console specific data"** —
   otherwise the update cannot be read on a PC.
3. Dump the console keys with [Lockpick_RCM](https://github.com/shchmue/Lockpick_RCM). You get `prod.keys` on the SD card in
   `switch/`.
4. Copy the files to your PC.

Do not download game files or keys from the internet, and do not share yours.

## Step 2. Get DOOM Eternal Mobile setup

Download this repository as a ZIP (green **Code** button → **Download ZIP**) or clone it, and extract it to a disk with enough
free space, into a short path such as `D:\DOOM-Eternal-setup`. You get a folder with `setup.bat`, `setup.sh` and a folder
`put-game-files-here`.

## Step 3. Put your files into `put-game-files-here`

```
<setup folder>/
├── setup.bat
├── setup.sh
└── put-game-files-here/
    ├── DOOM Eternal [0100B1A00D8CE000][v0].nsz          (or .nsp / .xci / .xcz — the base game)
    ├── DOOM Eternal [0100B1A00D8CE800][v983040].nsz     (the update)
    └── prod.keys
```

Your files are only read: setup never changes, copies elsewhere or uploads them.

## Step 4. Run setup

### Windows

Double-click `setup.bat`. The first time it asks whether it may download what is missing (answer **Y**): its own Python if you
have none, the Python packages, the .NET 10 SDK. Then it goes through six stages and prints each one with its usual time:

1. finding and checking your game files (title ids, update version, keys);
2. checking the tools and the free space;
3. extracting the game program (ExeFS) and checking its build id and SHA-256;
4. patching the program for Android (2–6 min);
5. extracting the game data (RomFS, 33 GB, 642 files; 30–90 min, longest with NSZ / XCZ) and checking every file's SHA-256;
6. translating the game's shaders to Vulkan (15–40 min; the first run also downloads build packages).

Usually ~20 minutes on a fast PC with an SSD, up to 1–2 hours on a slow disk. When it is done it says
**"Done. The game folder is ready"** and shows the next steps. If a phone with USB debugging is connected, it offers to copy the
folder for you.

### Linux / macOS

```sh
./setup.sh
```

(or `bash setup.sh`; double-click works in most file managers). It uses the system Python 3.10+ with a private virtual
environment in `tools/.runtime`, the rest is the same as on Windows.

### Interrupted, or not sure what is missing?

Run setup again: every finished stage is skipped, so it continues where it stopped. `setup.bat check` (or `./setup.sh check`)
changes nothing and shows what is installed, found and prepared, and what to do next. The work folder can be on another disk:
`setup.bat --work E:\eternal-work`.

## Step 5. Copy the game folder to the phone

Setup made `work/DOOM Eternal Mobile` in the setup folder. Copy the whole folder into the phone's **Download** folder
(internal storage), so that the phone has:

```
Download/DOOM Eternal Mobile/romfs/        (33.2 GB, the game data)
Download/DOOM Eternal Mobile/dm/out/       (the patched program, ~160 MB)
Download/DOOM Eternal Mobile/dm/shaders/   (the translated shaders, ~0.35 GB)
```

A USB cable and Windows Explorer / a file manager are fine (MTP is slow for 33 GB: expect 20–60 minutes). With USB debugging
on, `setup.bat push` (or `./setup.sh push`) copies only the files that are missing or of another size, and can be resumed.

## Step 6. Install the app

Download `DOOM-Eternal-Mobile-v<version>-arm64.apk` from the [Releases page](../../../releases/latest) and install it on the
phone (allow installing from this source when Android asks). Check the SHA-256 against `SHA256SUMS.txt` if you like.

## Step 7. First launch

Start **DOOM Eternal Mobile** and allow **All files access** when it asks (the app reads the game folder in `Download`). The
start checks the files on the phone: if some are missing or were cut short while copying, it names them; copy them again.

The first start of each level builds the graphics pipelines and takes longer; later starts reuse them. The settings are behind
the gear button (⚙) and in the pause menu; the README lists them.

## Troubleshooting / FAQ

**"your DOOM Eternal update is vNNN; only v983040 is supported"** — dump update v983040.

**"the DOOM Eternal base game / the update … is not among the files"** — setup lists every file it found with its title id and
version; check that you copied the right files into `put-game-files-here`.

**"prod.keys not found" / "your prod.keys has no …" / "does not decrypt with this prod.keys"** — use the keys of the console
you dumped from, made with an up-to-date Lockpick_RCM. `title.keys` is a different file.

**"the extracted RomFS differs from the supported version"** — the dump is damaged or of another version;
`work/romfs-check.json` lists the files that differ. Dump again.

**"not enough free space"** — free some space, or put the work folder on another disk (`--work`, see Step 4).

**The game says files or shaders are missing** — check the folder names on the phone (`Download/DOOM Eternal Mobile/romfs`,
`.../dm/out`, `.../dm/shaders`, not one level deeper) and that "All files access" is allowed for the app. Run `setup.bat check`
on the PC, then copy the files the message names (or the whole folder) again.

**Black screen or the app closes** — open the gear dialog → *Vulkan driver* → try *System* (or, on Adreno, the bundled
`turnip27-occ3` if you changed it), restart the app; *Safe graphics mode* in the same dialog is the next thing to try. Then open
an issue on this repository with the phone model, GPU, Android version and what happened, and attach the log
`Android/data/org.doometernal.port/files/dm/boot.log` from the phone's internal storage (copy it to a PC over USB, where that
folder is usually visible, or `adb pull /sdcard/Android/data/org.doometernal.port/files/dm/boot.log`). For setup problems
attach the text setup printed.

**Can I make it run faster by lowering the resolution?** — barely: the game is limited by the amount of geometry, not by the pixels
(it issues 9 000–13 000 draw calls per frame). A frame rate limit (30 / 45) gives a steadier picture and a cooler phone.

**Black bars at the sides** — the picture is 16:9 by default (fewer pixels, more FPS). For the full width: gear ⚙ →
*Aspect ratio* → *Auto*, then restart the game (wider view, more to draw, lower FPS).

**Small things pop in and out, a fine ripple of squares on some surfaces** — known side effects of the port's optimisations
(see *What to expect* in the README), not a problem with your files.
