# Tenchu: Stealth Assassins — static recompilation (PC and Xbox 360 RGH)

**[Leia em português](README.pt-BR.md)**

> [!IMPORTANT]
> **This project made massive use of artificial intelligence.** Most of the code, the tools, the Blender scenes, the pictures and this documentation were produced by AI coding assistants (such as Claude, by Anthropic), with one person directing and testing. Much of it has not been reviewed by a human: read it before you rely on it or reuse it.

> [!WARNING]
> **Nothing here has been verified on a physical Xbox 360.** There are no tests, photos, videos or performance numbers from a real console. All the testing and every screenshot come from the Xenia Canary emulator (and from the PC build). Treat running on real hardware as unproven.

Recompiles the PS1 game *Tenchu: Stealth Assassins* (**USA v1.1, `SLUS_007.06`**) into C++. **The main goal is the Xbox 360:** an `.xex` for RGH consoles. As a consequence, the same code also builds a native Windows executable.

**This repository contains no game files.** No disc data, recompiled code, textures, models or saves: everything is generated on your machine, from your own disc. HD mode does ship material based on the game, though: English lines and the Japanese story typed out, and pictures rendered from the stages (see **Legal**).

![Stage 1 in the port, without mods on the left and with mods on the right](media/readme/gameplay-street.jpg)

## This is not an emulator

The game's MIPS code is **translated to C++ before compiling** (static recompilation) and becomes native PC or Xbox 360 code. There is no CPU interpreter.

What the game expected from the PlayStation hardware is reimplemented by a runtime written for it: the GPU draws with the console's graphics chip, and the GTE, the SPU (sound), the MDEC (video) and the BIOS calls are redone in code. CD access was **removed**: the game reads plain files.

## Built into the port

In every build, with no mods:

- 720p rendering on Xbox 360, with precise vertices (PGXP, no polygon wobble) and a depth buffer
- Extended view distance, with fog
- Xbox button icons in place of the PlayStation ones (`--no-xbox-buttons` keeps the originals)
- "Press A to continue" on the briefing, so there is time to read it
- Memory card as `.mcr`, saved to the console's storage
- Controller vibration on Xbox 360 (turn it on in *Options > Feedback*)
- The game endings (`ENDING.EXE` is recompiled too)
- Plays from the extracted files (a `disc` folder): no `.bin` needed to run
- No drive wait: data, music, voices and videos are read from the files
- Better audio resampling for effects, music and videos (`--linear-audio` restores the old one)
- Debug menu: invincibility, one-hit kills, unlock all items (`--no-debug-menu` removes it)

## Mods

All of them are **optional, chosen at build time and off by default**. Without them the game keeps its original look.

| Mod | Option | What it changes | Target |
|---|---|---|---|
| [HD mode](#hd-mode-optional-xbox-360-only) | `--hd-text` | High resolution text, menu backgrounds, stage scroll and introductions | Xbox 360 |
| [Texture replacement](#texture-replacement-optional-xbox-360-only) | `--texture-pack` | Captures the scenery textures and uses yours instead | Xbox 360 |
| [Experimental lighting](#experimental-lighting-optional-xbox-360-only) | `--pbr` | Normal maps, flickering lanterns and moonlight | Xbox 360 |

## Comparisons

Left: the port **without mods**. Right: **with all three**. The screenshots come from the Xenia Canary emulator, not from a console, and the left side already has the improvements above (it is not a PlayStation).

> The HD scenery textures seen in the gameplay shots **are not in the repository**, and neither are the normal maps of the pavement and street. Only the wall maps are, which are made from scratch. With no files of your own the textures stay original, with the lighting and automatically generated maps.

**Character selection**: room rebuilt in Blender, names and buttons redrawn.

![Character selection](media/readme/character.jpg)

**Stage selection**: high resolution scroll and a new stage photo. The HD map in the shot is not in the repository; to use one of your own, see [HD mode](#hd-mode-optional-xbox-360-only).

![Stage selection](media/readme/stage-select.jpg)

**Stage introduction**: a night picture rendered from the stage, in place of the original scene.

![Stage 1 introduction](media/readme/intro.jpg)

**Item selection**: new background, high resolution text.

![Item selection](media/readme/items.jpg)

**Briefing**: text redrawn with a high resolution font.

![Briefing](media/readme/briefing.jpg)

**Gameplay (stage 1)**: new textures for pavement, curb, street and wall, normal maps and lanterns.

![Start of stage 1](media/readme/gameplay-start.jpg)

![Stage 1 street](media/readme/gameplay-street.jpg)

This is a work in progress, tested mainly on Xenia Canary. Neither the port nor the mods have been verified on a console.

## HD mode (optional, Xbox 360 only)

Build with `--hd-text`. Briefings, item names and descriptions, the selection screens, the stage scroll and the titles are redrawn in high resolution; without the option the game looks like the original.

The mode reads pictures from the `mods` folder next to the `.xex`. When a file is missing the game shows its own picture.

The project ships, in `assets/hd`, night pictures of the ten stages (on the scroll and behind the introductions), the Japanese introduction text in high resolution (and as `.txt`), the item and character selection backgrounds and the scroll. With Pillow installed (`pip install pillow`), the assistant copies them to `output\xbox360\mods`. To install them by hand:

```powershell
python tools/install_pictures.py D:\output\xbox360\mods
```

To use pictures of your own instead, run the commands below, which write to `dist/xbox360/mods`:

| Replaces | Command |
|---|---|
| Item selection background | `python tools/make_background.py room.png` |
| Character selection background | `python tools/make_background.py dojo.png dist/xbox360/mods/fundo_personagem.raw` |
| Stage selection map | `python tools/make_background.py map.png dist/xbox360/mods/fundo_mapa.raw` |
| Scroll | `python tools/make_background.py scroll.png --scroll` |
| A stage's photo on the scroll | `python tools/make_background.py photo.png --fase 1` |
| The picture behind a stage introduction | `python tools/make_background.py photo.png --intro 1` |
| The Japanese introduction text | `python tools/make_intro_text.py text.txt font.ttf 1` |

`--fase` takes the stage number. `--intro` and the introduction text take the game's file number, which is not always the stage number:

| Stage | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 |
|---|---|---|---|---|---|---|---|---|---|---|
| Number | 1 | 2 | 3 | 10 | 11 | 4 | 5 | 6 | 7 | 8 |

In the text file each line is a column, the first being the rightmost. No font for it is included; a freely licensed Japanese brush font such as Yuji Syuku works well.

## Texture replacement (optional, Xbox 360 only)

Build with `--texture-pack`. The game then recognises each texture of the 3D scenery by its contents and uses your version when there is a file with its name. Menus and 2D pictures are left out (they belong to HD mode).

1. **Capture:** create the file `mods/texturas/capturar.txt` next to the `.xex` and play. Every texture seen is saved in `mods/texturas/capturadas` as TGA, and `lista.txt` gives the size and origin of each. On a console whose game folder is read-only they go to `hdd:\TenchuRecomp\texturas`. Delete `capturar.txt` afterwards.
2. **Edit:** change the picture in any editor and save it as a **32 or 24-bit TGA** in `mods/texturas`, under the same name. Width and height must be powers of two (64, 128, 256...), up to 1024; it can be much larger than the original.
3. **Play:** your file takes the place of the original.

The name has two parts, `picture_palette.tga`. The game reuses a picture with different palettes: a file named with the first part only (`picture.tga`) serves them all.

Transparency follows the PS1: alpha 0 is invisible, 128 is semi-transparent and 255 is solid.

The captured pictures belong to the game: do not distribute them.

## Experimental lighting (optional, Xbox 360 only)

Build with `--pbr` (it turns texture replacement on too). It is a **test**, not full PBR: each scenery texture gets a normal map, and three lanterns plus the moon light walls, floors and roofs, with a simple specular highlight. The light the game painted stays underneath.

- **Lanterns:** places in `mods/pbr/luzes.txt` (`x y z radius`, in game units, y pointing down). The file shipped with the project (`assets/pbr/luzes.txt`) is for **stage 1**; in other stages only the moonlight acts.
- **Tuning:** `mods/pbr/ajustes.txt` (a template is in `assets/pbr`; its comments are in Portuguese) sets ambient light, the colour and strength of lanterns and moon, and their reach, **while the game runs**; relief (`relevo`) and highlights (`brilho`) apply when the game starts.
- **Flame:** the lanterns flicker (`chama` in `ajustes.txt`; 0 keeps the light steady).
- **Normal maps:** made automatically. The material is guessed from colours and grain: stone gets deep joints, wood gets grain and seams, plaster and paper stay almost flat. To use your own, save `mods/pbr/<picture>_n.tga`, named after the first part of the captured texture.
- **Maps shipped with the project:** only those of the white wall of stage 1 (`assets/pbr/*_n.tga`), made from noise alone by `tools/make_wall_normals.py`; the assistant copies them. Maps computed from the game's textures, like those of the pavement and street in the shots, are not distributed.
- **Limits:** no shadows; scenery normals are per triangle; characters and small pieces are not lit. Not tested on a console.

## Known limitations

- The mods exist on Xbox 360 only; the PC target is a simple window without them.
- Nothing has been verified on a real console.
- The lighting is a test: lanterns are placed in stage 1 only, there are no shadows and characters are not lit.
- With the lighting on, long distant walls can show bands between polygons. The cause has not been looked into yet.
- The transcriptions of the Japanese introductions have not been checked by a Japanese reader.
- There is no translation yet.
- There is code to draw floor pickups in 3D (`TENCHU_MOD_3D_ITEMS`), but the models are not distributed, so that option does not build from the repository.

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

`--target` takes `pc`, `xbox360` or `both`. Other options: `--compiler auto|docker|wsl` (Xbox 360 compiler), `--hd-text` (see **HD mode** above), `--no-xbox-buttons`, `--no-debug-menu`, `--mingw <bin folder>`.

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

A non-commercial fan project, not affiliated with the rights holders. The pictures and texts in `assets/hd`, like the lines typed into the source, derive from the game, belong to their owners and will be removed at their request. *Tenchu* is a trademark and work of its respective owners; Xbox is a trademark of Microsoft and PlayStation of Sony. Only use copies you legally own. Third-party material is listed in [NOTICE](NOTICE).

The screenshots in `media/readme` show the game and belong, in that part, to its owners; they too will be removed at their request.

## License

The source code of this project is under the [MIT](LICENSE) license. It does not cover the game, `assets/hd` or third-party material.
