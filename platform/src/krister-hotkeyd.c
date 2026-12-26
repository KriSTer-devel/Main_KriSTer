/*
 * krister-hotkeyd.c - Unbreakable PS-Owned F12 & Gamepad Escape Daemon for KriSTer KV260
 *
 * Runs purely on the ZynqMP PS ARM (Linux), completely independent of any PL core.
 * Even if a PL core hangs, stops its pixel clock, or crashes its loader:
 *   - Keyboard F12 (single press): clean escape back to KriSTer menu + PS HDMI restore
 *   - Keyboard F12 (double-tap < 1.0s OR 3.0s hold): hard emergency escape
 *     (fpgautil -R bitstream unload + SIGKILL hung core + PS DP restore + relaunch menu)
 *   - Gamepad Guide button (BTN_MODE) OR SELECT+START (0.5s hold) OR L1+R1+START:
 *     escape back to KriSTer menu + PS HDMI restore
 *
 * Verified ZynqMP DisplayPort & PS AXI Registers (UG1087 & dirtfox_kv260_loader.c):
 *   AV_BUF_PHYS      = 0xFD4AB000
 *     0x070 AV_BUF_OUTPUT   : 0x11 = PS Non-Live Graphics (fb0) + PS Audio
 *     0x120 AV_BUF_CLK_SRC  : 0x00 = PS internal video clock (independent of PL!)
 *     0x124 AV_BUF_SRST_REG : 0x02 = assert video reset, 0x00 = release
 *   LPD_SLCR.AFI_FS  = 0xFF419000 (0x200)
 *   AFIFM2..5 (HP0..3) = 0xFD380000..0xFD3B0000 (+0x00 RDCTRL, +0x14 WRCTRL = 0x3b0)
 */

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define AV_BUF_PHYS         0xFD4AB000UL
#define AV_BUF_OUTPUT_OFF   0x070U
#define AV_BUF_CLK_SRC_OFF  0x120U
#define AV_BUF_SRST_OFF     0x124U

#define LPD_AFI_FS_PHYS     0xFF419000UL
#define AFIFM_HP0_PHYS      0xFD380000UL

#define MAX_DEVS            32
#define RESCAN_INTERVAL_MS  2000

struct evdev_slot {
    int fd;
    char path[280];
    int btn_select;
    int btn_start;
    int btn_tl;
    int btn_tr;
    int key_f12;
    uint64_t f12_down_ms;
    uint64_t chord_down_ms;
    int chord_fired;
    int f12_hold_fired;
};

static volatile sig_atomic_t g_stop = 0;
static struct evdev_slot g_devs[MAX_DEVS];
static int g_ndevs = 0;
static uint64_t g_last_f12_ms = 0;
static uint64_t g_last_escape_ms = 0;

static void on_sig(int sig) {
    (void)sig;
    g_stop = 1;
}

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static int mmio_write32(int memfd, uint64_t phys, uint32_t val) {
    long page = sysconf(_SC_PAGESIZE);
    uint64_t base = phys & ~((uint64_t)page - 1ULL);
    uint64_t off  = phys - base;
    void *m = mmap(NULL, (size_t)page, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, (off_t)base);
    if (m == MAP_FAILED) return -1;
    volatile uint32_t *reg = (volatile uint32_t *)((uint8_t *)m + off);
    *reg = val;
    __sync_synchronize();
    munmap(m, (size_t)page);
    return 0;
}

/*
 * Force ZynqMP DisplayPort back from PL Live Video to PS Graphics Plane (fb0)
 * and restore PS AXI port widths. Safe to call even if PL has no clock or is unloaded.
 */
static void restore_ps_hdmi_and_axi(void) {
    int memfd = open("/dev/mem", O_RDWR | O_SYNC);
    if (memfd >= 0) {
        /* Switch DP AV_BUF to PS internal clock + PS non-live video (fb0) */
        mmio_write32(memfd, AV_BUF_PHYS + AV_BUF_SRST_OFF,    0x00000002U);
        mmio_write32(memfd, AV_BUF_PHYS + AV_BUF_CLK_SRC_OFF, 0x00000000U);
        mmio_write32(memfd, AV_BUF_PHYS + AV_BUF_OUTPUT_OFF,  0x00000011U);
        usleep(5000);
        mmio_write32(memfd, AV_BUF_PHYS + AV_BUF_SRST_OFF,    0x00000000U);

        /* Restore PS AXI HP0..HP3 widths to 128-bit default */
        mmio_write32(memfd, LPD_AFI_FS_PHYS, 0x00000200U);
        for (uint64_t p = 0; p < 4; p++) {
            uint64_t b = AFIFM_HP0_PHYS + p * 0x10000UL;
            mmio_write32(memfd, b + 0x00U, 0x000003B0U);
            mmio_write32(memfd, b + 0x14U, 0x000003B0U);
        }
        close(memfd);
    }

    /* Unblank Linux framebuffer fb0 so kv260-menu is guaranteed visible */
    int fbfd = open("/sys/class/graphics/fb0/blank", O_WRONLY);
    if (fbfd >= 0) {
        ssize_t r = write(fbfd, "0", 1);
        (void)r;
        close(fbfd);
    }
}

static void run_cmd(const char *cmd) {
    int rc = system(cmd);
    (void)rc;
}

static void trigger_escape(int hard, const char *reason) {
    uint64_t t = now_ms();
    if (!hard && (t - g_last_escape_ms) < 800ULL) return;
    g_last_escape_ms = t;

    fprintf(stderr, "[krister-hotkeyd] %s escape triggered (%s)\n",
            hard ? "HARD EMERGENCY" : "CLEAN", reason);
    fflush(stderr);

    /* 1. Immediately guarantee PS HDMI/DP output is visible (works even if PL is dead) */
    restore_ps_hdmi_and_axi();

    /* 2. Stop active core runner/loader cleanly first */
    run_cmd("pkill -TERM -f 'kv260-core-run|dirtfox_kv260_loader|z86-run|kv260-hps-daemon' 2>/dev/null || true");

    if (hard) {
        usleep(500000);
        run_cmd("pkill -KILL -f 'kv260-core-run|dirtfox_kv260_loader|z86-run|kv260-hps-daemon' 2>/dev/null || true");
        /* Unload PL bitstream completely so any wedged core is powered down */
        run_cmd("fpgautil -R >/dev/null 2>&1 || true");
        /* Re-restore PS HDMI after bitstream unload */
        restore_ps_hdmi_and_axi();
    }

    /* 3. Signal / refresh menu on tty1 (BusyBox inittab respawns kv260-menu automatically if exited) */
    run_cmd("kill -HUP $(pidof kv260-menu 2>/dev/null) 2>/dev/null || true");
}

static int is_already_open(const char *path) {
    for (int i = 0; i < g_ndevs; i++) {
        if (strcmp(g_devs[i].path, path) == 0) return 1;
    }
    return 0;
}

static void close_slot(int idx) {
    if (idx < 0 || idx >= g_ndevs) return;
    close(g_devs[idx].fd);
    g_devs[idx] = g_devs[g_ndevs - 1];
    g_ndevs--;
}

static void scan_evdev(void) {
    DIR *d = opendir("/dev/input");
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && g_ndevs < MAX_DEVS) {
        if (strncmp(ent->d_name, "event", 5) != 0) continue;
        char path[280];
        snprintf(path, sizeof(path), "/dev/input/%s", ent->d_name);
        if (is_already_open(path)) continue;
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        struct evdev_slot *s = &g_devs[g_ndevs++];
        memset(s, 0, sizeof(*s));
        s->fd = fd;
        snprintf(s->path, sizeof(s->path), "%s", path);
    }
    closedir(d);
}

static void handle_event(struct evdev_slot *s, const struct input_event *ev) {
    if (ev->type != EV_KEY) return;
    uint64_t t = now_ms();

    switch (ev->code) {
    case KEY_F12:
        if (ev->value == 1) {
            s->key_f12 = 1;
            s->f12_down_ms = t;
            s->f12_hold_fired = 0;
            if (g_last_f12_ms > 0 && (t - g_last_f12_ms) < 1000ULL) {
                g_last_f12_ms = 0;
                trigger_escape(1, "F12 double-tap");
            } else {
                g_last_f12_ms = t;
                trigger_escape(0, "F12");
            }
        } else if (ev->value == 0) {
            s->key_f12 = 0;
        }
        break;

    case BTN_MODE:
        if (ev->value == 1) {
            trigger_escape(0, "Gamepad Guide/Mode");
        }
        break;

    case BTN_SELECT:
        s->btn_select = (ev->value != 0);
        break;
    case BTN_START:
        s->btn_start = (ev->value != 0);
        break;
    case BTN_TL:
        s->btn_tl = (ev->value != 0);
        break;
    case BTN_TR:
        s->btn_tr = (ev->value != 0);
        break;
    default:
        break;
    }

    int chord_active = (s->btn_select && s->btn_start) || (s->btn_tl && s->btn_tr && s->btn_start);
    if (chord_active) {
        if (s->chord_down_ms == 0) {
            s->chord_down_ms = t;
            s->chord_fired = 0;
        }
    } else {
        s->chord_down_ms = 0;
        s->chord_fired = 0;
    }
}

static void check_holds(void) {
    uint64_t t = now_ms();
    for (int i = 0; i < g_ndevs; i++) {
        struct evdev_slot *s = &g_devs[i];
        if (s->key_f12 && !s->f12_hold_fired && (t - s->f12_down_ms) >= 3000ULL) {
            s->f12_hold_fired = 1;
            trigger_escape(1, "F12 3s hold");
        }
        if (s->chord_down_ms > 0 && !s->chord_fired && (t - s->chord_down_ms) >= 500ULL) {
            s->chord_fired = 1;
            trigger_escape(0, "Gamepad menu chord");
        }
    }
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--restore-hdmi") == 0) {
        restore_ps_hdmi_and_axi();
        printf("PS HDMI/DP (AV_BUF=0x11, fb0 unblank) and AXI widths restored.\n");
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "--hard-escape") == 0) {
        trigger_escape(1, "CLI --hard-escape");
        return 0;
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    scan_evdev();
    uint64_t last_scan = now_ms();

    while (!g_stop) {
        struct pollfd pfds[MAX_DEVS];
        for (int i = 0; i < g_ndevs; i++) {
            pfds[i].fd = g_devs[i].fd;
            pfds[i].events = POLLIN;
            pfds[i].revents = 0;
        }

        int rc = poll(pfds, (nfds_t)g_ndevs, 200);
        if (rc > 0) {
            for (int i = g_ndevs - 1; i >= 0; i--) {
                if (pfds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                    close_slot(i);
                    continue;
                }
                if (pfds[i].revents & POLLIN) {
                    struct input_event ev;
                    ssize_t n;
                    while ((n = read(g_devs[i].fd, &ev, sizeof(ev))) == (ssize_t)sizeof(ev)) {
                        handle_event(&g_devs[i], &ev);
                    }
                    if (n < 0 && errno != EAGAIN && errno != EINTR) {
                        close_slot(i);
                    }
                }
            }
        }

        check_holds();

        uint64_t t = now_ms();
        if ((t - last_scan) >= RESCAN_INTERVAL_MS) {
            scan_evdev();
            last_scan = t;
        }
    }

    for (int i = 0; i < g_ndevs; i++) close(g_devs[i].fd);
    return 0;
}
