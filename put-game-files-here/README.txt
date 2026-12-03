DOOM Eternal Mobile - put your game files here
==============================================

Put these three things into this folder (any file names are fine):

  1. DOOM Eternal base game        title 0100B1A00D8CE000         NSP, NSZ, XCI or XCZ
  2. DOOM Eternal update v983040   title 0100B1A00D8CE800         NSP, NSZ, XCI or XCZ
                                   (an XCI that already contains this update counts as both 1 and 2)
  3. prod.keys                     the keys of YOUR OWN console (dumped with Lockpick_RCM)

DLC (The Ancient Gods 1 / 2 and the rest) is not needed: its content is already part of update v983040; DLC files
here are simply ignored. Split dumps from a FAT32 SD card work too: the folder with 00, 01, ... parts, or name.xc0 +
name.xc1 ...

Then run setup:
  Windows:        double-click setup.bat (one folder up)
  Linux / macOS:  ./setup.sh  (one folder up)

Your files are only read; nothing is copied, changed or uploaded. Everything in this folder except this README is
ignored by Git. Dump the game and the keys from a Switch you own: they are never shared by this project.
Step-by-step guide: docs/INSTALL.md (one folder up; Russian: docs/INSTALL.ru.md).

----------------------------------------------------------------------------------------------------------------

DOOM Eternal Mobile - положите сюда файлы игры
==============================================

Положите в эту папку три вещи (имена файлов любые):

  1. Базовая игра DOOM Eternal   title 0100B1A00D8CE000        NSP, NSZ, XCI или XCZ
  2. Обновление v983040          title 0100B1A00D8CE800        NSP, NSZ, XCI или XCZ
                                 (XCI, в котором уже есть это обновление, считается сразу за 1 и 2)
  3. prod.keys                   ключи ВАШЕЙ консоли (снятые через Lockpick_RCM)

DLC (The Ancient Gods 1 / 2 и прочие) не нужны: их содержимое уже входит в обновление v983040; файлы DLC здесь
просто пропускаются. Подходят и разбитые дампы с карты FAT32: папка с частями 00, 01, ... или name.xc0 + name.xc1 ...

Затем запустите установку:
  Windows:        двойной щелчок по setup.bat (на уровень выше)
  Linux / macOS:  ./setup.sh  (на уровень выше)

Файлы только читаются: ничего не копируется, не меняется и не отправляется. Пошаговая инструкция: docs/INSTALL.ru.md (на уровень выше).
