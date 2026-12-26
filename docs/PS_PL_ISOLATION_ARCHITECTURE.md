# KriSTer KV260 PS/PL First-Principles Isolation Architecture

## Problem Statement & Root Cause
On AMD Kria KV260 (Zynq UltraScale+ XCK26), MiSTer FPGA cores run in the Programmable Logic (PL) and access DDR4 over `S_AXI_HP0_FPD` (DDRAM) and `S_AXI_HP1_FPD` (SDRAM). Prior to this architecture:
- The KV260 Device Tree only carved out 64 MB (`0x4000_0000–0x43FF_FFFF`), while core RTL used `SDRAM_BASE_ADDR = 0x5000_0000`, which fell directly inside live Linux `System RAM`.
- PL DMA writes overwrote dirty kernel/ext4 page-cache buffers, which flushed corrupted inodes onto the read-write SD card rootfs and took down SSH and boot.

## 5-Layer Defense-in-Depth Architecture

### Layer 1: Physical Memory Isolation (DTB + ZynqMP XMPU + RTL Clamp)
1. **DTB `no-map` Carveout (512 MB):**
   - Replaces `dirtfox_rom@40000000` (64 MB) with `krister_pl_mem@40000000 { reg = <0x00 0x40000000 0x00 0x20000000>; no-map; };` covering `0x4000_0000–0x5FFF_FFFF` in both `revA` and `revB` KV260 DTBs.
   - Reduces `linux,cma` from 768 MB (`0x30000000`) to 256 MB (`0x10000000`) and `boot.scr` `cma=256M`, keeping >700 MB lowmem + 2048 MB highmem free for Linux.
2. **ZynqMP Hardware XMPU (`krister-xmpu-lock`):**
   - Uses UG1087 `XMPU_DDR3` (`0xFD030000`), `XMPU_DDR4` (`0xFD040000`), and `XMPU_DDR5` (`0xFD050000`) with verified Xilinx PL HP SMIDs:
     - `S_AXI_HP0_FPD`: `ID=0x280, MASK=0x3C0` (`XMPU_DDR3`)
     - `S_AXI_HP1_FPD`: `ID=0x2C0, MASK=0x3C0` (`XMPU_DDR4`)
     - `S_AXI_HP2_FPD`: `ID=0x300, MASK=0x3C0` (`XMPU_DDR4`)
     - `S_AXI_HP3_FPD`: `ID=0x340, MASK=0x3C0` (`XMPU_DDR5`)
   - Leaves `CTRL.DefRdAllowed=1, DefWrAllowed=1` so PS masters (APU, GEM3 Ethernet, SDHCI, USB, DisplayPort DMA, RPU) are never blocked.
   - Programs lower-numbered Region 0 (All DDR -> DENY for PL HP SMIDs) overridden by higher-numbered Region 1 (`0x4000_0000–0x5FFF_FFFF` -> ALLOW for PL HP SMIDs).
   - Routes all register accesses safely through Linux EEMI (`/sys/firmware/zynqmp/config_reg`) rather than raw non-secure `/dev/mem`, preventing EL1 TrustZone SErrors.
3. **RTL Hardware Address Clamp (`Template_KriSTer`):**
   - `kv260_ddram_axi.sv` and `kv260_sdram_bridge.sv` hard-clamp `m_axi_awaddr` and `m_axi_araddr` via `PL_WIN_BASE | (addr_r & PL_WIN_MASK)` (`0x4000_0000..0x5FFF_FFFF`) with zero LUT and zero latency overhead.

### Layer 2: Read-Only OS Rootfs with `overlayfs`
- `boot.scr` boots with `root=${z86_root} ro rootwait ... cma=256M`.
- `/etc/inittab` no longer remounts `/` read-write; `/etc/fstab` specifies `ro,noauto`.
- `S00krister-ro-overlay` mounts RAM-backed `overlayfs` (`CONFIG_OVERLAY_FS=y`) on `/etc` and `/var` so `dropbear`, `udhcpc`, `syslogd`, and `crond` operate normally while `/`, `/usr`, `/lib`, `/sbin`, and `/boot` remain 100% read-only on SD.
- Automatically mounts a dedicated 3rd data partition (`/dev/mmcblk1p3`) on `/media/fat` when present (future release 3-partition layout: `BOOT FAT32 + RO-ROOTFS ext4 + RW-DATA exFAT`).
- `krister-rw` and `krister-ro` helpers allow intentional maintenance remounts with automatic `sync`.

### Layer 3: Unbreakable PS-Owned F12 & Gamepad HDMI Escape (`krister-hotkeyd`)
- Runs natively on the PS ARM (`S15krister-hotkeyd`), monitoring all `/dev/input/event*` devices with automatic 2-second hotplug rescan.
- **Triggers:** Keyboard `F12` (single press = clean escape; double-tap < 1s or 3s hold = hard emergency escape with `fpgautil -R`), Gamepad `BTN_MODE` (Guide), `SELECT+START` (0.5s), or `L1+R1+START`.
- **PS-Owned HDMI Recovery:** Directly resets ZynqMP DisplayPort `AV_BUF` (`0xFD4AB000`: `SRST=0x2`, `CLK_SRC=0x0` PS clock, `OUTPUT=0x11` PS graphics/fb0, `SRST=0x0`), unblanks `fb0`, restores PS AXI widths, stops any hung core, and returns to `kv260-menu`.

### Layer 4: Hardware Watchdog, Network Self-Heal & Pre-Load Memory Gate
- `S05kv260-watchdog`: Arms ZynqMP Cadence hardware watchdog (`/dev/watchdog`, `watchdog -t 5 -T 30`) and kernel panic/lockup auto-reboot sysctls.
- `S90kv260-netguard`: Monitors `dropbear` (restarts via `/etc/init.d/S50dropbear`) and default gateway reachability; on sustained failure, runs `fpgautil -R` + `krister-hotkeyd --restore-hdmi` + bounces `eth0`, and triggers a clean soft reboot if still unreachable.
- Pre-load memory-map gate in `kv260-core-run.sh` and `kv260_safe_deploy.sh`: verifies `krister-xmpu-lock --check-iomem` (confirming `0x4000_0000–0x5FFF_FFFF` is excluded from Linux `System RAM`) and runs `sync` before any bitstream load.
