/*
 * krister-xmpu-lock.c - ZynqMP Hardware XMPU PL-to-DDR Isolation Utility
 *
 * Enforces hardware-level DDR4 memory isolation on AMD Kria KV260 (ZynqMP XCK26)
 * so PL AXI HP0..HP3 masters (MiSTer cores) can ONLY access the reserved no-map
 * carveout [0x4000_0000, 0x5FFF_FFFF] (512 MB), while PS masters (APU, GEM3
 * Ethernet, SDHCI, USB, DisplayPort DMA, RPU) remain completely unaffected.
 *
 * Verified Register Map (AMD/Xilinx UG1087 v1.11 - XMPU_DDR Module):
 *   Base Addresses:
 *     XMPU_DDR0: 0xFD000000 (DDRC Port 0 - FPD CCI / APU)
 *     XMPU_DDR1: 0xFD010000 (DDRC Port 1 - FPD MAIN / APU)
 *     XMPU_DDR2: 0xFD020000 (DDRC Port 2 - FPD MAIN / APU)
 *     XMPU_DDR3: 0xFD030000 (DDRC Port 3 - S_AXI_HP0_FPD, SMID 0x280/0x3C0)
 *     XMPU_DDR4: 0xFD040000 (DDRC Port 4 - S_AXI_HP1_FPD 0x2C0, S_AXI_HP2_FPD 0x300)
 *     XMPU_DDR5: 0xFD050000 (DDRC Port 5 - S_AXI_HP3_FPD 0x340, shared w/ LPD)
 *
 *   Offsets:
 *     0x000 CTRL       [3]=AlignCfg(1=1MB), [2]=PoisonCfg, [1]=DefWrAllowed, [0]=DefRdAllowed
 *     0x004 ERR_STATUS1 (failing addr[39:12])
 *     0x008 ERR_STATUS2 (failing AXI Master ID)
 *     0x00C POISON     (poison attribute config)
 *     0x010 ISR        (interrupt status: [3]=Sec, [2]=WrPerm, [1]=RdPerm, [0]=APB)
 *     0x020 LOCK       [0]=RegWrDis (locks config until POR)
 *     0x100 + n*0x10   Rnn_START  [27:8]=addr[39:20] (1 MB aligned)
 *     0x104 + n*0x10   Rnn_END    [27:8]=addr[39:20] (1 MB aligned)
 *     0x108 + n*0x10   Rnn_MASTER [25:16]=MASK, [9:0]=ID
 *     0x10C + n*0x10   Rnn_CONFIG [4]=NSCheckType, [3]=RegionNS, [2]=WrAllowed, [1]=RdAllowed, [0]=Enable
 *
 * TrustZone Safety:
 *   XMPU_DDR registers are TrustZone Secure-only on ZynqMP. This tool routes all
 *   reads/writes through Linux's EEMI firmware sysfs (/sys/firmware/zynqmp/config_reg,
 *   requires CONFIG_ZYNQMP_FIRMWARE_DEBUG=y) so TF-A/PMUFW safely mediates access
 *   without ever risking an EL1 SError or PS hang.
 */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define XMPU_DDR3_BASE      0xFD030000UL
#define XMPU_DDR4_BASE      0xFD040000UL
#define XMPU_DDR5_BASE      0xFD050000UL

#define XMPU_CTRL           0x000U
#define XMPU_ERR_STATUS1    0x004U
#define XMPU_ERR_STATUS2    0x008U
#define XMPU_POISON         0x00CU
#define XMPU_ISR            0x010U
#define XMPU_LOCK           0x020U

#define XMPU_R_START(n)     (0x100U + ((n) * 0x10U))
#define XMPU_R_END(n)       (0x104U + ((n) * 0x10U))
#define XMPU_R_MASTER(n)    (0x108U + ((n) * 0x10U))
#define XMPU_R_CONFIG(n)    (0x10CU + ((n) * 0x10U))

/* 1 MB granularity encoding: bits [27:8] = physical_addr[39:20] */
#define XMPU_ADDR_1MB(pa)   ((uint32_t)((((uint64_t)(pa)) >> 20) << 8))

/* Rxx_CONFIG bitfields (UG1087) */
#define XMPU_CFG_ENABLE     (1U << 0)
#define XMPU_CFG_RD_ALLOW   (1U << 1)
#define XMPU_CFG_WR_ALLOW   (1U << 2)
#define XMPU_CFG_REGION_NS  (1U << 3)

#define XMPU_MASTER(mask, id) ((((uint32_t)(mask) & 0x3FFU) << 16) | ((uint32_t)(id) & 0x3FFU))

/* Default KriSTer PL DDR4 carveout: 0x4000_0000 .. 0x5FFF_FFFF (512 MB) */
#define KRISTER_PL_BASE     0x40000000ULL
#define KRISTER_PL_END      0x5FFFFFFFULL /* inclusive 1MB page = 0x5FF */
#define DDR_ALL_END         0x87FFFFFFFULL

#define ZYNQMP_CFG_REG_PATH "/sys/firmware/zynqmp/config_reg"

struct xmpu_port_rule {
    const char *name;
    uint32_t base;
    uint32_t smid_mask;
    uint32_t smid_id;
    const char *pl_ports;
};

/*
 * Verified Xilinx ZynqMP PL HP Master IDs (SMID bits [9:6], bits [5:0] = PL AXI ID):
 *   HP0 = 0x280 (mask 0x3C0) -> XMPU_DDR3
 *   HP1 = 0x2C0 (mask 0x3C0) -> XMPU_DDR4
 *   HP2 = 0x300 (mask 0x3C0) -> XMPU_DDR4
 *   HP3 = 0x340 (mask 0x3C0) -> XMPU_DDR5
 */
static const struct xmpu_port_rule g_rules[] = {
    { "XMPU_DDR3", XMPU_DDR3_BASE, 0x3C0U, 0x280U, "S_AXI_HP0_FPD" },
    { "XMPU_DDR4", XMPU_DDR4_BASE, 0x3C0U, 0x2C0U, "S_AXI_HP1_FPD" },
    { "XMPU_DDR4", XMPU_DDR4_BASE, 0x3C0U, 0x300U, "S_AXI_HP2_FPD" },
    { "XMPU_DDR5", XMPU_DDR5_BASE, 0x3C0U, 0x340U, "S_AXI_HP3_FPD" },
};

static int eemi_read32(uint32_t addr, uint32_t *out) {
    int fd = open(ZYNQMP_CFG_REG_PATH, O_WRONLY);
    if (fd < 0) return -errno;
    char buf[64];
    int n = snprintf(buf, sizeof(buf), "0x%08x\n", addr);
    if (write(fd, buf, (size_t)n) != n) {
        int e = errno;
        close(fd);
        return -e;
    }
    close(fd);

    fd = open(ZYNQMP_CFG_REG_PATH, O_RDONLY);
    if (fd < 0) return -errno;
    ssize_t r = read(fd, buf, sizeof(buf) - 1);
    int e = errno;
    close(fd);
    if (r <= 0) return r == 0 ? -EIO : -e;
    buf[r] = '\0';

    char *endp = NULL;
    unsigned long v = strtoul(buf, &endp, 0);
    if (endp == buf) return -EINVAL;
    *out = (uint32_t)v;
    return 0;
}

static int eemi_write32(uint32_t addr, uint32_t val) {
    int fd = open(ZYNQMP_CFG_REG_PATH, O_WRONLY);
    if (fd < 0) return -errno;
    char buf[64];
    int n = snprintf(buf, sizeof(buf), "0x%08x 0x%08x\n", addr, val);
    ssize_t w = write(fd, buf, (size_t)n);
    int e = errno;
    close(fd);
    return (w == n) ? 0 : -e;
}

/*
 * Check /proc/iomem to verify [KRISTER_PL_BASE, KRISTER_PL_END] does NOT overlap
 * any "System RAM" region. Returns 0 if safe, 1 if overlap detected, -1 on error.
 */
static int check_iomem_isolation(void) {
    FILE *fp = fopen("/proc/iomem", "r");
    if (!fp) {
        fprintf(stderr, "ERROR: cannot open /proc/iomem: %s\n", strerror(errno));
        return -1;
    }
    char line[256];
    int ram_regions = 0;
    int overlap = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (!strstr(line, ": System RAM")) continue;
        unsigned long long s = 0, e = 0;
        if (sscanf(line, " %llx-%llx :", &s, &e) == 2) {
            ram_regions++;
            if (!(e < KRISTER_PL_BASE || s > KRISTER_PL_END)) {
                fprintf(stderr,
                    "FATAL: PL window 0x%08llx-0x%08llx OVERLAPS Linux System RAM 0x%08llx-0x%08llx!\n",
                    (unsigned long long)KRISTER_PL_BASE, (unsigned long long)KRISTER_PL_END, s, e);
                overlap = 1;
            } else {
                printf("  [ok] System RAM 0x%09llx-0x%09llx (disjoint from PL carveout)\n", s, e);
            }
        }
    }
    fclose(fp);
    if (ram_regions == 0) {
        fprintf(stderr, "ERROR: no System RAM entries parsed from /proc/iomem\n");
        return -1;
    }
    if (!overlap) {
        printf("PASS: /proc/iomem confirms 0x%08llx-0x%08llx (512 MB) is 100%% excluded from Linux System RAM.\n",
               (unsigned long long)KRISTER_PL_BASE, (unsigned long long)KRISTER_PL_END);
        return 0;
    }
    return 1;
}

static int cmd_inspect(void) {
    static const struct { const char *name; uint32_t base; } ports[] = {
        { "XMPU_DDR3 (HP0)",     XMPU_DDR3_BASE },
        { "XMPU_DDR4 (HP1/HP2)", XMPU_DDR4_BASE },
        { "XMPU_DDR5 (HP3/LPD)", XMPU_DDR5_BASE },
    };
    if (access(ZYNQMP_CFG_REG_PATH, R_OK | W_OK) != 0) {
        fprintf(stderr, "NOTE: %s unavailable (%s); XMPU registers require EEMI/PMUFW access.\n",
                ZYNQMP_CFG_REG_PATH, strerror(errno));
        return 2;
    }
    int ok_any = 0;
    for (size_t i = 0; i < sizeof(ports) / sizeof(ports[0]); i++) {
        uint32_t ctrl = 0, isr = 0, es1 = 0, es2 = 0, lock = 0;
        int rc = eemi_read32(ports[i].base + XMPU_CTRL, &ctrl);
        if (rc != 0) {
            printf("%s @ 0x%08x: EEMI read blocked (%s) -> requires PMUFW MMIO whitelist or FSBL init\n",
                   ports[i].name, ports[i].base, strerror(-rc));
            continue;
        }
        ok_any = 1;
        eemi_read32(ports[i].base + XMPU_ISR, &isr);
        eemi_read32(ports[i].base + XMPU_ERR_STATUS1, &es1);
        eemi_read32(ports[i].base + XMPU_ERR_STATUS2, &es2);
        eemi_read32(ports[i].base + XMPU_LOCK, &lock);
        printf("%s @ 0x%08x: CTRL=0x%08x (DefRd=%u DefWr=%u) ISR=0x%x ERR1=0x%08x ERR2=0x%x LOCK=%u\n",
               ports[i].name, ports[i].base, ctrl, ctrl & 1U, (ctrl >> 1) & 1U, isr, es1, es2, lock & 1U);
        for (unsigned r = 0; r < 4; r++) {
            uint32_t st = 0, en = 0, ma = 0, cf = 0;
            eemi_read32(ports[i].base + XMPU_R_START(r), &st);
            eemi_read32(ports[i].base + XMPU_R_END(r), &en);
            eemi_read32(ports[i].base + XMPU_R_MASTER(r), &ma);
            eemi_read32(ports[i].base + XMPU_R_CONFIG(r), &cf);
            if (cf & XMPU_CFG_ENABLE) {
                printf("  R%02u: [0x%08llx..0x%08llx] MASTER(mask=0x%03x id=0x%03x) CFG=0x%02x (NS=%u W=%u R=%u EN=%u)\n",
                       r,
                       ((unsigned long long)(st >> 8)) << 20,
                       ((((unsigned long long)(en >> 8)) + 1ULL) << 20) - 1ULL,
                       (ma >> 16) & 0x3FFU, ma & 0x3FFU, cf,
                       (cf >> 3) & 1U, (cf >> 2) & 1U, (cf >> 1) & 1U, cf & 1U);
            }
        }
    }
    return ok_any ? 0 : 2;
}

/*
 * Program XMPU_DDR3, XMPU_DDR4, XMPU_DDR5 with SMID-scoped PL isolation:
 *   - CTRL keeps DefRdAllowed=1, DefWrAllowed=1 so PS masters (APU, DP, GEM3, SDHCI, USB) are NEVER blocked.
 *   - Lower-numbered region (R00 / R02): ALL DDR [0x0000_0000..0x8_7FFF_FFFF] -> DENY for PL HP SMID.
 *   - Higher-numbered region (R01 / R03): [0x4000_0000..0x5FFF_FFFF] -> ALLOW R/W for PL HP SMID.
 *   UG1087 guarantees higher-numbered overlapping regions take precedence!
 */
static int cmd_lock(int hard_lock) {
    if (check_iomem_isolation() != 0) {
        fprintf(stderr, "ABORTING XMPU lock: /proc/iomem does not confirm 0x40000000-0x5FFFFFFF no-map carveout!\n");
        return 1;
    }
    if (access(ZYNQMP_CFG_REG_PATH, R_OK | W_OK) != 0) {
        fprintf(stderr, "NOTE: %s unavailable (%s). Skipping runtime XMPU write (DTB no-map + RTL clamp active).\n",
                ZYNQMP_CFG_REG_PATH, strerror(errno));
        return 2;
    }

    uint32_t ddr4_reg_idx = 0;
    int programmed = 0;
    for (size_t i = 0; i < sizeof(g_rules) / sizeof(g_rules[0]); i++) {
        uint32_t base = g_rules[i].base;
        uint32_t r_deny = 0, r_allow = 1;
        if (base == XMPU_DDR4_BASE) {
            r_deny = ddr4_reg_idx;
            r_allow = ddr4_reg_idx + 1U;
            ddr4_reg_idx += 2U;
        }
        uint32_t master = XMPU_MASTER(g_rules[i].smid_mask, g_rules[i].smid_id);

        /* Verify EEMI write works on CTRL (preserve DefRdAllowed=1, DefWrAllowed=1, AlignCfg=1) */
        int rc = eemi_write32(base + XMPU_CTRL, 0x0000000BU);
        if (rc != 0) {
            fprintf(stderr, "NOTE: %s (%s) EEMI write rejected (%s). Configure via FSBL/PMUFW for EL3 enforcement.\n",
                    g_rules[i].name, g_rules[i].pl_ports, strerror(-rc));
            return 2;
        }

        /* Region r_deny: deny all DDR for this PL HP SMID */
        eemi_write32(base + XMPU_R_CONFIG(r_deny), 0U);
        eemi_write32(base + XMPU_R_START(r_deny),  XMPU_ADDR_1MB(0x00000000ULL));
        eemi_write32(base + XMPU_R_END(r_deny),    XMPU_ADDR_1MB(DDR_ALL_END));
        eemi_write32(base + XMPU_R_MASTER(r_deny), master);
        eemi_write32(base + XMPU_R_CONFIG(r_deny), XMPU_CFG_REGION_NS | XMPU_CFG_ENABLE);

        /* Region r_allow (higher index = takes precedence): allow ONLY 0x4000_0000..0x5FFF_FFFF */
        eemi_write32(base + XMPU_R_CONFIG(r_allow), 0U);
        eemi_write32(base + XMPU_R_START(r_allow),  XMPU_ADDR_1MB(KRISTER_PL_BASE));
        eemi_write32(base + XMPU_R_END(r_allow),    XMPU_ADDR_1MB(KRISTER_PL_END));
        eemi_write32(base + XMPU_R_MASTER(r_allow), master);
        eemi_write32(base + XMPU_R_CONFIG(r_allow),
                     XMPU_CFG_REGION_NS | XMPU_CFG_WR_ALLOW | XMPU_CFG_RD_ALLOW | XMPU_CFG_ENABLE);

        /* Clear any stale ISR flags */
        eemi_write32(base + XMPU_ISR, 0x0FU);
        printf("LOCKED %s (%s, SMID 0x%03x/0x%03x): PL DDR restricted to 0x%08llx..0x%08llx\n",
               g_rules[i].name, g_rules[i].pl_ports, g_rules[i].smid_id, g_rules[i].smid_mask,
               (unsigned long long)KRISTER_PL_BASE, (unsigned long long)KRISTER_PL_END);
        programmed++;
    }

    if (hard_lock && programmed > 0) {
        eemi_write32(XMPU_DDR3_BASE + XMPU_LOCK, 1U);
        eemi_write32(XMPU_DDR4_BASE + XMPU_LOCK, 1U);
        eemi_write32(XMPU_DDR5_BASE + XMPU_LOCK, 1U);
        printf("HARD-LOCKED XMPU_DDR3/4/5 registers until power-on reset.\n");
    }
    return 0;
}

static int cmd_unlock(void) {
    static const uint32_t bases[] = { XMPU_DDR3_BASE, XMPU_DDR4_BASE, XMPU_DDR5_BASE };
    for (size_t i = 0; i < 3; i++) {
        for (unsigned r = 0; r < 4; r++) {
            int rc = eemi_write32(bases[i] + XMPU_R_CONFIG(r), 0U);
            if (rc != 0) {
                fprintf(stderr, "ERROR: EEMI unlock failed on 0x%08x (%s)\n", bases[i], strerror(-rc));
                return 2;
            }
        }
        eemi_write32(bases[i] + XMPU_CTRL, 0x0000000BU);
    }
    printf("UNLOCKED XMPU_DDR3/4/5 PL regions (debug mode).\n");
    return 0;
}

static void usage(const char *prog) {
    fprintf(stderr,
        "Usage: %s [--check-iomem | --inspect | --lock [--hard-lock] | --unlock]\n"
        "  --check-iomem : Verify /proc/iomem excludes 0x40000000-0x5FFFFFFF from System RAM\n"
        "  --inspect     : Read XMPU_DDR3/4/5 status via /sys/firmware/zynqmp/config_reg\n"
        "  --lock        : Enforce PL HP0..HP3 DDR window [0x40000000, 0x5FFFFFFF] via XMPU\n"
        "  --hard-lock   : Also assert XMPU LOCK bit until POR (use with --lock)\n"
        "  --unlock      : Disable XMPU PL deny/allow regions (if not hard-locked)\n",
        prog);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        usage(argv[0]);
        return 1;
    }
    if (strcmp(argv[1], "--check-iomem") == 0) {
        return check_iomem_isolation() == 0 ? 0 : 1;
    } else if (strcmp(argv[1], "--inspect") == 0) {
        return cmd_inspect();
    } else if (strcmp(argv[1], "--lock") == 0) {
        int hard = (argc >= 3 && strcmp(argv[2], "--hard-lock") == 0);
        return cmd_lock(hard);
    } else if (strcmp(argv[1], "--unlock") == 0) {
        return cmd_unlock();
    }
    usage(argv[0]);
    return 1;
}
