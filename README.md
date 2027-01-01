# Main_KriSTer — AMD Kria KV260 Linux Platform, Daemons & Core Porting Suite

ARM/Linux platform software, core launcher, HPS I/O daemon, WebUI, SD image builder, and MiSTer-to-KV260 porting toolchain for the [`KriSTer-devel`](https://github.com/KriSTer-devel) organization.

## Organization Layout

- **[Template_KriSTer](https://github.com/KriSTer-devel/Template_KriSTer)** — Shared KV260 FPGA `/sys` RTL framework, AXI-Lite/DDR4/URAM288 bridges, DisplayPort video/audio pipeline, and Vivado templates.
- **[Main_KriSTer](https://github.com/KriSTer-devel/Main_KriSTer)** *(this repo)* — KV260 ARM/Linux userland (`kv260-menu`, `kv260-hps-daemon`, `kv260-webui`, `kv260-lanlink`), SD card tooling, `port_mister_core.py`, and `sync_krister_core_repo.py`.
- **`<Core>_KriSTer`** — One source-only repository per ported core (strictly ZERO ROMs, BIOSes, bitstreams, or screenshots).

## Core Status Table

| Core | Category | Repository | KV260 Verification Status |
|------|----------|------------|---------------------------|
| Dirt Fox (Namco System 2) | Arcade (Flagship) | [Arcade-DirtFox_KriSTer](https://github.com/KriSTer-devel/Arcade-DirtFox_KriSTer) | Flagship custom KV260 core (1P/2P dual + 3P LAN) |
| Dig Dug | Arcade | [Arcade-DigDug_KriSTer](https://github.com/KriSTer-devel/Arcade-DigDug_KriSTer) | VERIFIED LIVE HDMI PASS (288x224 @ 60.61 Hz, AXI_ERR=0) |
| Pac-Man | Arcade | [Arcade-Pacman_KriSTer](https://github.com/KriSTer-devel/Arcade-Pacman_KriSTer) | VERIFIED LIVE HDMI PASS (288x224 @ 60.61 Hz, AXI_ERR=0) |
| Defender | Arcade | [Arcade-Defender_KriSTer](https://github.com/KriSTer-devel/Arcade-Defender_KriSTer) | VERIFIED LIVE HDMI PASS (292x240 @ 60.09 Hz, AXI_ERR=0) |
| Centipede | Arcade | [Arcade-Centipede_KriSTer](https://github.com/KriSTer-devel/Arcade-Centipede_KriSTer) | VERIFIED LIVE HDMI PASS (256x240 @ 60.00 Hz, AXI_ERR=0) |
| Donkey Kong | Arcade | [Arcade-DonkeyKong_KriSTer](https://github.com/KriSTer-devel/Arcade-DonkeyKong_KriSTer) | VERIFIED LIVE HDMI PASS (256x224 @ 60.61 Hz, AXI_ERR=0) |
| Robotron: 2084 | Arcade | [Arcade-Robotron_KriSTer](https://github.com/KriSTer-devel/Arcade-Robotron_KriSTer) | VERIFIED LIVE HDMI PASS (292x240 @ 60.09 Hz, AXI_ERR=0) |
| Space Invaders | Arcade | [Arcade-SpaceInvaders_KriSTer](https://github.com/KriSTer-devel/Arcade-SpaceInvaders_KriSTer) | VERIFIED LIVE HDMI PASS (256x224 @ 59.54 Hz, AXI_ERR=0) |
| Frogger | Arcade | [Arcade-Frogger_KriSTer](https://github.com/KriSTer-devel/Arcade-Frogger_KriSTer) | VERIFIED LIVE HDMI PASS (256x224 @ 60.61 Hz, AXI_ERR=0) |
| Galaga | Arcade | [Arcade-Galaga_KriSTer](https://github.com/KriSTer-devel/Arcade-Galaga_KriSTer) | VERIFIED LIVE HDMI PASS (288x224 @ 60.61 Hz, AXI_ERR=0) |
| 1942 | Arcade | [Arcade-1942_KriSTer](https://github.com/KriSTer-devel/Arcade-1942_KriSTer) | VERIFIED LIVE HDMI PASS (256x224 @ 59.64 Hz (upright --rotate 3), AXI_ERR=0) |
| Sega Master System / Game Gear | Console | [SMS_KriSTer](https://github.com/KriSTer-devel/SMS_KriSTer) | VERIFIED LIVE HDMI PASS (256x192 @ 59.92 Hz, AXI_ERR=0) |
| Nintendo Entertainment System (NES) | Console | [NES_KriSTer](https://github.com/KriSTer-devel/NES_KriSTer) | VERIFIED LIVE HDMI PASS (256x240 @ 60.10 Hz, AXI_ERR=0) |
| Game Boy / Game Boy Color | Console | [Gameboy_KriSTer](https://github.com/KriSTer-devel/Gameboy_KriSTer) | VERIFIED LIVE HDMI PASS (160x144 @ 59.73 Hz, AXI_ERR=0) |
| TurboGrafx-16 / PC Engine | Console | [TurboGrafx16_KriSTer](https://github.com/KriSTer-devel/TurboGrafx16_KriSTer) | VERIFIED LIVE HDMI PASS (256x224 @ 59.82 Hz, AXI_ERR=0) |
| Super Nintendo Entertainment System (SNES) | Console | [SNES_KriSTer](https://github.com/KriSTer-devel/SNES_KriSTer) | VERIFIED LIVE HDMI PASS (512x224 @ 60.10 Hz, AXI_ERR=0) |
| Sega Genesis / Mega Drive | Console | [Genesis_KriSTer](https://github.com/KriSTer-devel/Genesis_KriSTer) | VERIFIED LIVE HDMI PASS (320x225 @ 59.92 Hz, AXI_ERR=0) |
| SNK Neo Geo AES/MVS | Console | [NeoGeo_KriSTer](https://github.com/KriSTer-devel/NeoGeo_KriSTer) | BUILT — VIDEO TIMING LOCKED (AWAITING .neo CART TEST) (320x224 @ 59.60 Hz, AXI_ERR=0 (BIOS loaded, awaiting .neo cart ROM)) |
| Pentium-PC (Pentium MMX + 3dfx Voodoo1) | Computer | [Pentium-PC_KriSTer](https://github.com/KriSTer-devel/Pentium-PC_KriSTer) | VERIFIED LIVE DP/HDMI + AUDIO PASS (187.512 MHz, WNS=+0.020 ns, 7/7 3dfx games, Quake demo1 18.5 FPS) |
| Apple II+ | Computer | [Apple-II_KriSTer](https://github.com/KriSTer-devel/Apple-II_KriSTer) | VERIFIED LIVE HDMI PASS (560x192 @ 59.94 Hz, AXI_ERR=0) |
| Amstrad CPC | Computer | [Amstrad_KriSTer](https://github.com/KriSTer-devel/Amstrad_KriSTer) | WIP — BITSTREAM BUILT & DEPLOYED (SDRAM BANK/CAS BRINGUP) (WIP — forward-declaration wire-hoister fix applied; boot.rom streams cleanly) |
| Sinclair ZX Spectrum | Computer | [ZX-Spectrum_KriSTer](https://github.com/KriSTer-devel/ZX-Spectrum_KriSTer) | WIP — REBUILDING WITH WIRE-HOISTER FIX (WIP — Vivado implicit-wire truncation fix applied) |
| Commodore 64 | Computer | [C64_KriSTer](https://github.com/KriSTer-devel/C64_KriSTer) | WIP — VIVADO IMPLEMENTATION IN PROGRESS (WIP — opl3_mem DRC MDRV-1 fix applied) |
| Game Boy Advance | Console | [GBA_KriSTer](https://github.com/KriSTer-devel/GBA_KriSTer) | WIP — VIVADO IMPLEMENTATION IN PROGRESS (WIP — synthesis passed; impl_1 running) |
| Atari 7800 | Console | [Atari7800_KriSTer](https://github.com/KriSTer-devel/Atari7800_KriSTer) | WIP — RTL PATCHED (cache_ram.v) (WIP — queued for Vivado build) |
| TRS-80 Color Computer 3 | Computer | [CoCo3_KriSTer](https://github.com/KriSTer-devel/CoCo3_KriSTer) | WIP — RTL PATCHED (VDNUM > 4 bridge width check) (WIP — queued for Vivado build) |

## Syncing Core Iterations

```bash
python3 scripts/sync_krister_core_repo.py --core snes --message "Update SNES KV260 RTL"
```
