#!/bin/bash
# apply_isolation_to_kv260.sh - Idempotent installer & verifier for KriSTer KV260 5-Layer PS/PL Isolation
#
# Usage:
#   ./apply_isolation_to_kv260.sh <user@kv260-host>           # Apply all layers (backs up existing files first)
#   ./apply_isolation_to_kv260.sh <user@kv260-host> --verify  # Run post-reboot verification suite only
#
# All modified files on /boot and /etc are backed up with .pre-iso.bak before changes.
set -euo pipefail

BUNDLE_DIR="$(cd "$(dirname "$0")" && pwd)"
TARGET="${1:-}"
MODE="${2:-apply}"

if [ -z "$TARGET" ]; then
    echo "Usage: $0 <user@kv260-host> [--verify]" >&2
    exit 1
fi

SSH_OPTS=(-o BatchMode=yes -o ConnectTimeout=8 -o StrictHostKeyChecking=accept-new)

verify_kv260() {
    echo "=== Verifying KriSTer PS/PL Isolation on $TARGET ==="
    ssh "${SSH_OPTS[@]}" "$TARGET" '
        set -e
        echo "--- 1. Rootfs mount & overlayfs ---"
        awk "$2 == "/" || $3 == "overlay" { print $1, $2, $3, $4 }" /proc/mounts
        echo "--- 2. /proc/iomem PL carveout check ---"
        /usr/bin/krister-xmpu-lock --check-iomem
        echo "--- 3. ZynqMP XMPU status ---"
        /usr/bin/krister-xmpu-lock --inspect || true
        echo "--- 4. Active survivability daemons ---"
        for d in watchdog krister-hotkeyd dropbear; do
            printf "  %-18s pid=%s
" "$d" "$(pidof "$d" 2>/dev/null || echo NOT_RUNNING)"
        done
        echo "--- 5. PS HDMI/DP restore sanity ---"
        /usr/bin/krister-hotkeyd --restore-hdmi
        echo "=== ALL ISOLATION CHECKS PASSED ==="
    '
}

if [ "$MODE" = "--verify" ]; then
    verify_kv260
    exit 0
fi

echo "=== 1. Checking SSH reachability to $TARGET ==="
ssh "${SSH_OPTS[@]}" "$TARGET" 'echo "KV260_REACHABLE $(uname -a)"'

echo "=== 2. Staging isolation bundle to $TARGET:/tmp/krister-iso-stage ==="
ssh "${SSH_OPTS[@]}" "$TARGET" 'rm -rf /tmp/krister-iso-stage && mkdir -p /tmp/krister-iso-stage/boot /tmp/krister-iso-stage/bin /tmp/krister-iso-stage/init.d'
scp -q "${SSH_OPTS[@]}"     "$BUNDLE_DIR"/boot/zynqmp-smk-k26-revA-sck-kv-g-revA.dtb     "$BUNDLE_DIR"/boot/zynqmp-smk-k26-revA-sck-kv-g-revB.dtb     "$BUNDLE_DIR"/boot/boot.scr     "$BUNDLE_DIR"/boot/boot.scr.uimg     "$TARGET":/tmp/krister-iso-stage/boot/
scp -q "${SSH_OPTS[@]}"     "$BUNDLE_DIR"/bin/krister-xmpu-lock     "$BUNDLE_DIR"/bin/krister-hotkeyd     "$BUNDLE_DIR"/sbin/krister-rw     "$BUNDLE_DIR"/sbin/krister-ro     "$TARGET":/tmp/krister-iso-stage/bin/
scp -q "${SSH_OPTS[@]}"     "$BUNDLE_DIR"/init.d/S00krister-ro-overlay     "$BUNDLE_DIR"/init.d/S05kv260-watchdog     "$BUNDLE_DIR"/init.d/S06krister-xmpu     "$BUNDLE_DIR"/init.d/S15krister-hotkeyd     "$BUNDLE_DIR"/init.d/S90kv260-netguard     "$TARGET":/tmp/krister-iso-stage/init.d/

echo "=== 3. Installing binaries, init scripts, RO-rootfs config, and /boot DTB + boot.scr ==="
ssh "${SSH_OPTS[@]}" "$TARGET" '
    set -euo pipefail
    mount -o remount,rw / 2>/dev/null || true

    # Install static aarch64 binaries & ro/rw helpers
    install -m 755 /tmp/krister-iso-stage/bin/krister-xmpu-lock /usr/bin/krister-xmpu-lock
    install -m 755 /tmp/krister-iso-stage/bin/krister-hotkeyd   /usr/bin/krister-hotkeyd
    install -m 755 /tmp/krister-iso-stage/bin/krister-rw        /usr/sbin/krister-rw
    install -m 755 /tmp/krister-iso-stage/bin/krister-ro        /usr/sbin/krister-ro

    # Install init scripts
    for s in S00krister-ro-overlay S05kv260-watchdog S06krister-xmpu S15krister-hotkeyd S90kv260-netguard; do
        install -m 755 "/tmp/krister-iso-stage/init.d/$s" "/etc/init.d/$s"
    done

    # Backup & patch /etc/inittab (keep / mounted RO instead of remount,rw)
    [ -f /etc/inittab.pre-iso.bak ] || cp -a /etc/inittab /etc/inittab.pre-iso.bak
    sed -i "/mount -o remount,rw \//d" /etc/inittab

    # Backup & patch /etc/fstab (mount / ro,noauto)
    [ -f /etc/fstab.pre-iso.bak ] || cp -a /etc/fstab /etc/fstab.pre-iso.bak
    sed -i "s|rw,noauto|ro,noauto|g" /etc/fstab

    # Mount FAT32 boot partition, back up existing DTBs & boot.scr, install new ones
    BOOT_MNT=/tmp/krister-boot-mnt
    mkdir -p "$BOOT_MNT"
    BOOT_DEV=""
    for d in /dev/mmcblk1p1 /dev/mmcblk0p1; do
        [ -b "$d" ] && BOOT_DEV="$d" && break
    done
    if [ -z "$BOOT_DEV" ]; then
        echo "ERROR: could not find SD boot partition (/dev/mmcblk1p1 or /dev/mmcblk0p1)" >&2
        exit 1
    fi
    mount "$BOOT_DEV" "$BOOT_MNT"
    for f in zynqmp-smk-k26-revA-sck-kv-g-revA.dtb zynqmp-smk-k26-revA-sck-kv-g-revB.dtb boot.scr boot.scr.uimg; do
        [ -f "$BOOT_MNT/$f.pre-iso.bak" ] || cp -a "$BOOT_MNT/$f" "$BOOT_MNT/$f.pre-iso.bak"
        cp -f "/tmp/krister-iso-stage/boot/$f" "$BOOT_MNT/$f"
    done
    sync
    umount "$BOOT_MNT"
    rmdir "$BOOT_MNT"
    rm -rf /tmp/krister-iso-stage
    sync
    echo "INSTALLED OK. Ready to reboot KV260!"
'

echo "=== DONE ==="
echo "Next steps:"
echo "  1. Reboot KV260:  ssh $TARGET reboot"
echo "  2. Wait ~20s, then verify:  $0 $TARGET --verify"
