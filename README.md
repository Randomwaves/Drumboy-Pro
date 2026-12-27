# Drumboy Pro

📖 **[Developer Wiki](https://www.randomwaves.io/drumboy-pro/drumboy-pro-wiki.html)** — full hardware specs, schematics walkthrough, firmware architecture, DSP internals, and memory map.

**An open-source hardware groovebox** — sequencer, sampler, and DSP effects engine built around an STM32H723 (Cortex-M7 @ 550 MHz), with a 540×960 touch-free color display, 42 keys, 8 rotary encoders, and full MIDI/Sync I/O.

This repository holds the complete hardware design (KiCad) and firmware (STM32CubeIDE / C++) for Drumboy Pro, released by [Randomwaves](https://randomwaves.io) as an open hardware/software project.

![Drumboy Pro](<01 Hardware/Drawing/Drumboy Pro.png>)

---

## Overview

The MCU sits at the center of six subsystems: an NT35510 display driven over a 16-bit parallel GPIO bus, 16 MB of external SDRAM for sample streaming, an SGTL5000 audio codec over I2S/I2C, a microSD card for storage, a control surface fanned out over six MCP23017 I/O expanders, and external connectivity (MIDI, Sync, USB-C power).

| | |
|---|---|
| **MCU** | STM32H723ZGT6 — Cortex-M7 @ 550 MHz (VOS0), LQFP-144 |
| **Display** | NT35510, 540×960, 16-bit parallel |
| **SDRAM** | 16 MB (IS42S16800J-7TL-TR), FMC bus |
| **Audio codec** | SGTL5000 — I2S3 audio / I2C3 control |
| **Storage** | microSD (TF-01A), SDMMC2, FAT filesystem |
| **Control surface** | 42 keys, 42 LEDs, 8 rotary encoders — 6× MCP23017 over I2C |
| **Connectivity** | MIDI In/Out, Sync In/Out, USB-C power |
| **Flash** | 1024 KB, split between bootloader and application |

## Features

- **10 layers**, each a **SAMPLE** or a **SYNTH** voice (10 synth engines with AD envelope, GATE / SLIDE / ARP), switchable at any time
- **10 LFOs** (shape, invert, jitter) assignable to layer, filter, effect and synth parameters (sampled at note-trigger time)
- **Parallel per-layer sends** to FILTER 1 / 2, EFFECT 1 / 2 and REVERB, then a 6-band master EQ, pan, low-pass and a look-ahead limiter
- **Multimode filters** (6 / 12 / 24 dB, LP / HP / BP / BS) with drive, envelope and mix
- **9 effect types** per send slot: Delay, Chorus, Flanger, Phaser, Compressor, Expander, Overdrive, Distortion, Bitcrusher (oversampled drive / distortion)
- **True-stereo Freeverb-style reverb** with low cut, pre-delay and surround width
- **Sequencer** with 5 song banks per layer, 128 beats per bank, per-beat tune and synth data, and algorithmic complex-fill generation
- **GLOBAL · DSP** overview of the whole signal chain and LFOs, **GLOBAL · ABOUT** with firmware / hardware version and card usage
- **MIDI In/Out** (opto-isolated input) and **Sync In/Out** for external clock/gate sync
- **SD-card firmware updates** via a dedicated bootloader with CRC-32 verified staged writes
- 100 project and 100 drumkit slots; files from older firmware are converted at the first start (backup in `System/Backup`)
- Fully open hardware (KiCad) and firmware (C/C++ against the STM32 HAL) — no CMSIS-DSP or external DSP library, all hand-rolled biquad/delay-line DSP on the Cortex-M7 FPU

## Repository structure

```
01 Hardware/
  Main/       KiCad project — main board (Drumboy_Main)
  Top/        KiCad project — top/control-surface board (Drumboy_Top)
  Drawing/    Mechanical drawings, enclosure models, graphics, fonts

02 Software/
  Drumboy-Pro-Boot-H723/   Bootloader V2.00 — STM32CubeIDE project
  Drumboy-Pro-App-H723/    Application firmware V1.11 — STM32CubeIDE project (common/: code shared with the
                           other Randomwaves instruments: LCD, panel graphs, menu tabs)
  Firmware/                 Firmware V1.11: update file, release notes, application binary, update file builder
  Sd Card/                  Reference SD card contents (samples, presets, first 5 projects and drumkits, system images)
```

### Related repositories

Firmware is split into two independently-built projects that share one flash device — a bad application build can never brick the update path:

| Project | Responsibility |
|---|---|
| [Drumboy-Pro-Boot-H723](https://github.com/Randomwaves-Team/Drumboy-Pro-Boot-H723) | Checks the SD card for a firmware package, validates and programs it, then jumps to the application |
| [Drumboy-Pro-App-H723](https://github.com/Randomwaves-Team/Drumboy-Pro-App-H723) | The sequencer, DSP engine, UI, and all runtime behavior |

## Hardware

Designed in **KiCad 7**. Open `01 Hardware/Main/Drumboy_Main.kicad_pro` for the main board, or `01 Hardware/Top/Drumboy_Top.kicad_pro` for the control-surface board. All third-party symbols, footprints, and 3D models are vendored under each project's `Library/` folder.

Mechanical design (enclosure and 3D model) lives in `01 Hardware/Drawing/` as **Rhinoceros 8** files — `Drumboy Pro 2D.3dm` and `Drumboy Pro 3D.zip` (zipped to keep it under GitHub's file size limit; unzip to get the `.3dm`).

A full BOM is generated from KiCad at `production/bom.csv`. See the [wiki](https://www.randomwaves.io/drumboy-pro/drumboy-pro-wiki.html) for the annotated schematic walkthrough, clock tree, power-domain isolation scheme, and key component reference.

## Firmware

Current version: **firmware V1.11** ([release notes](<02 Software/Firmware/Release-Notes-V1.11.md>)) for the **Ver 09** board (hardware files in this repository). Built with
**STM32CubeIDE**, written in C/C++ against the STM32 HAL.

- Bootloader owns flash sector 0 (`0x08000000`–`0x0801FFFF`; V2.00 keeps a version record in its last 32 bytes)
- Application owns sectors 1–7 (`0x08020000`–`0x080FFFFF`), with the vector table relocated at startup

### Updating to V1.11 from the SD card

> **REV and EQ keys swapped:** on a unit with the old key legends, after the update the key printed "EQ" opens REVERB
> and the key printed "REV" opens EQ.

1. Copy `02 Software/Firmware/Drumboy_Pro_Fw_01_11.bin` to the root of the SD card.
2. Only when updating from firmware older than V1.10: replace the card's `System/Image` folder with
   `02 Software/Sd Card/System/Image`. Since V1.10 the screen images are read as `.bmp` files (the earlier `.rwi` files
   are no longer used; without the new images the device reports a system file error).
3. Switch the device on: the bootloader checks the file (header, size, CRC-32), writes it and starts V1.11. The update
   file is then moved to `System/Firmware`.

Project and drumkit files of V1.10 load as before. Files from firmware older than V1.10 are converted at the first start
("[ n FILES CONVERTED ]"); a copy of each old file is kept in `System/Backup/File` and `System/Backup/Drumkit`. Converted
files cannot be used with firmware older than V1.10 (to go back, restore the backups).

The update file works with the bootloader shipped on the devices. `Drumboy-Pro-Firmware-Builder.cpp` makes the update
file from `Drumboy-Pro-App-H723.bin` (header, version, size, CRC-32; payload padded to 32-byte flash words).

### Bootloader V2.00

The bootloader source here is **V2.00**, tested on a Ver 09 board and used on new units. Units shipped earlier keep
their bootloader, which cannot be updated from the SD card. The update file format is the same for both. New in V2.00:

- application check before the jump ("NO FIRMWARE" screen instead of a dark screen)
- an interrupted or failed update is written again at the next start with the card in; with several files, the highest version is taken
- SD card errors are retried, a card that does not answer no longer stops the start-up, and a card that is not FAT32 is reported
- an error screen after a hardware fault
- a version record for the application

To flash over SWD, wire an ST-Link V2 to the board's `SWDIO` (PA13), `SWCLK` (PA14), and `GND` pins, then build and flash from STM32CubeIDE. See the wiki's [Build, Flash & Debug](https://www.randomwaves.io/drumboy-pro/drumboy-pro-wiki.html) section for details.

## License

Released under the [MIT License](LICENSE).

## Community

- 💬 [Discord community](https://discord.gg/5atevNH6UU) — join the discussion
- 🌐 [randomwaves.io](https://www.randomwaves.io)
- ✉️ [hello@randomwaves.io](mailto:hello@randomwaves.io)
