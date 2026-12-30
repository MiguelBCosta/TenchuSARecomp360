# Tenchu: Stealth Assassins — static recompilation (PC and Xbox 360 RGH)

**[Leia em português](README.md)**

> [!IMPORTANT]
> **Most of this project was developed by artificial intelligence** (coding assistants such as Claude, by Anthropic), with a person directing and testing it. Not all of the code has been reviewed by a human: read it before you rely on it or reuse it.

Recompiles the PS1 game *Tenchu: Stealth Assassins* (**USA v1.1, `SLUS_007.06`**) into C++ and builds a native Windows executable or an Xbox 360 RGH `.xex`.

**This repository contains nothing from the game.** No disc data, recompiled code, textures, models or saves: everything is generated on your machine, from your own disc.

## Features

- 720p rendering on Xbox 360, with precise vertices (PGXP) and a depth buffer
- Extended view distance, with fog
- Xbox button icons in place of the PlayStation ones (optional)
- Memory card as `.mcr`, saved to the console's storage
- Controller vibration on Xbox 360 (turn it on in *Options > Feedback*)
- Plays from the extracted files (a `disc` folder): no `.bin` needed to run
- **No CD-ROM emulation:** data, music, voices and videos are read straight from the files, with no drive wait
- Higher quality audio resampling for effects, music and videos (`--linear-audio` restores the old one)
- Debug menu (optional): invincibility, one-hit kills, unlock all items

This is a work in progress, tested mainly on Mission 1 and on the Xenia Canary emulator.

## Requirements

| For | Install |
|---|---|
| Any target | [Python 3](https://www.python.org/) and your disc as `.bin/.cue` |
| PC | [CMake](https://cmake.org/) and [MinGW-w64](https://www.mingw-w64.org/) (Ninja recommended) |
| Xbox 360 | [Docker Desktop](https://www.docker.com/) **or** [WSL](https://learn.microsoft.com/windows/wsl/install) with Debian 13 (`wsl --install -d Debian`) |

## Building

Double-click `compilar.bat`, choose the **game folder** and the **output folder**, pick a target and click *Compilar* (the window is in Portuguese).

Or from the command line:

```powershell
python tools/build.py --game "D:\my-tenchu" --out "D:\output" --target pc
```

`--target` takes `pc`, `xbox360` or `both`. Other options: `--compiler auto|docker|wsl` (Xbox 360 compiler), `--hd-text` (high resolution briefing and item text, Xbox 360 only; takes your own item, character and stage selection backgrounds, see `tools/make_background.py`), `--no-xbox-buttons`, `--no-debug-menu`, `--mingw <bin folder>`.

The first Xbox 360 build creates the compiler, which takes a long time. Later builds are fast. With `auto`, the assistant uses whatever is already set up.

For WSL, open the distribution once beforehand to create your user. The assistant installs any missing packages as root (`build-essential`, `cmake`, `ninja-build` and others) and keeps the compiler in `~/xsdk-gcc`, inside the distribution.

## Playing

- **PC:** `output\pc\jogar.bat`. The game data is in `output\pc\disc`.
- **Xbox 360 / Xenia:** copy the `output\xbox360` folder (the `.xex` and the `disc` folder) and run `tenchu360.xex`.

Debug menu: hold **LB + RB + Back** (on PC, **Q + E + Space**).

## Layout

| Folder | Contents |
|---|---|
| `runtime/` | PS1 runtime (CPU, GPU, GTE, SPU, BIOS), disc reading, replacements for game routines and the PC and Xbox 360 platforms |
| `tools/` | MIPS → C++ recompiler, disc extraction and build assistant |
| `tests/` | Unit tests (`test_runtime` and `test_runtime_be`) |
| `docker/` | Xbox 360 compiler environment, based on [xsdk](https://github.com/xenosworks/xsdk) |

## Legal

A non-commercial fan project, not affiliated with the rights holders. *Tenchu* is a trademark and work of its respective owners; Xbox is a trademark of Microsoft and PlayStation of Sony. Only use copies you legally own. Third-party material is listed in [NOTICE](NOTICE).

## License

The source code of this project is under the [MIT](LICENSE) license. It does not cover the game or third-party material.
