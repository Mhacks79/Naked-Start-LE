# NakedStart LE

Every new game in Skyrim Legendary Edition starts with nothing to wear.

NakedStart LE is a native SKSE plugin for Skyrim LE 1.9.32.0.8 (SKSE 1.7.3). When a new game starts it takes off everything you are wearing and removes it from your inventory, and does it again whenever a start mod hands you clothes later. It stops for good when you open an inventory, a container, a shop or a gift menu. Loading a save never triggers it.

It is a port of NakedStart by Deeme (Special Edition), under the same licence.

No ESP, no Papyrus script, nothing stored in the save.

## Download

The built mod is on the mod page. This repository holds the sources only.

## Settings

`NakedStartLE.ini` (in `Data\SKSE\Plugins\`) is explained line by line in the file. The log is off unless `[Debug] EnableLog = 1`.

## Layout

| Path | What it is |
|---|---|
| `Core.cpp`, `Core.h` | The decisions: when to start, sleep, wake and stop, what to remove. Plain C++, no game header. |
| `Engine.cpp`, `Engine.h` | The game side: player, inventory, equip manager, menus. Every address was read out of the LE executable. |
| `Settings.cpp`, `Verify.cpp`, `main.cpp` | INI, start-up check of the executable, SKSE glue. |
| `tests/` | Offline bench: runs `Core.cpp` and `Engine.cpp` against a fake game laid out at the real addresses. |
| `tools/` | `gen_signatures.py` (start-up check table) and `prove_both_ways.py` (puts each rule back to nothing and requires the bench to fail). |
| `original/Plugin.cpp` | Deeme's Special Edition source, for reading side by side. |
| `FINDINGS.md` | The addresses used and how they were found. |

## Building

MSVC v143 (x86) and the SKSE Legendary Edition 1.7.3 SDK. Put this folder in the SDK as `skse_plugins\NakedStartLE`, then:

```
MSBuild NakedStartLE.vcxproj /p:Configuration=Release /p:Platform=Win32 /p:SdkTrimPrefix=<sdk root>
```

Bench: set `SKSE_SDK` (the SDK root) and `VCVARS32` (path of `vcvars32.bat`), then run `tests\build.bat` and `tests\build\harness.exe`.

## Credits

- Deeme: the original NakedStart.
- Mhacks79: the Legendary Edition port.
- The SKSE team, for SKSE.

## Licence

GPL-3.0-or-later, see `LICENSE`.

Support: https://ko-fi.com/mhacks79
