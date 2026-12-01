#define _XOPEN_SOURCE 500
#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MSR_HWCR        0xC0010015
#define MSR_PSTATE_CTL  0xC0010062
#define MSR_PSTATE_STAT 0xC0010063
#define MSR_PSTATE_BASE 0xC0010064
#define MAX_PSTATES     8

/* Tabel CpuVid khusus AMD A4-9125 (P0..P7) */
static const uint8_t VID_STOCK[MAX_PSTATES]   = { 48, 56, 70, 82, 96, 104, 112, 116 };
static const uint8_t VID_SAFE[MAX_PSTATES]    = { 52, 60, 74, 86, 100, 107, 114, 116 };
static const uint8_t VID_OPTIMAL[MAX_PSTATES] = { 56, 64, 78, 90, 102, 110, 116, 118 };

static int get_cpu_count(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return (n > 0) ? (int)n : 2;
}

static int read_msr(int cpu, uint32_t reg, uint64_t *val) {
    char path[32];
    snprintf(path, sizeof(path), "/dev/cpu/%d/msr", cpu);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t r = pread(fd, val, sizeof(*val), reg);
    close(fd);
    return (r == sizeof(*val)) ? 0 : -1;
}

static int write_msr(int cpu, uint32_t reg, uint64_t val) {
    char path[32];
    snprintf(path, sizeof(path), "/dev/cpu/%d/msr", cpu);
    int fd = open(path, O_WRONLY);
    if (fd < 0) return -1;
    ssize_t r = pwrite(fd, &val, sizeof(val), reg);
    close(fd);
    return (r == sizeof(val)) ? 0 : -1;
}

static int write_sysfs(const char *path, const char *str) {
    int fd = open(path, O_WRONLY);
    if (fd < 0) return -1;
    ssize_t len = (ssize_t)strlen(str);
    ssize_t r = write(fd, str, len);
    close(fd);
    return (r == len) ? 0 : -1;
}

static int read_sysfs(const char *path, char *buf, size_t sz) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t r = read(fd, buf, sz - 1);
    close(fd);
    if (r <= 0) return -1;
    buf[r] = '\0';
    char *nl = strchr(buf, '\n');
    if (nl) *nl = '\0';
    return 0;
}

static int find_amdgpu_dir(char *out, size_t sz) {
    DIR *d = opendir("/sys/class/drm");
    if (!d) return -1;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strncmp(ent->d_name, "card", 4) == 0 && !strchr(ent->d_name, '-')) {
            char test[128];
            snprintf(test, sizeof(test), "/sys/class/drm/%s/device/power_dpm_state", ent->d_name);
            if (access(test, F_OK) == 0) {
                snprintf(out, sz, "/sys/class/drm/%s/device", ent->d_name);
                closedir(d);
                return 0;
            }
        }
    }
    closedir(d);
    return -1;
}

static void read_sensors(double *temp_c, double *watt) {
    *temp_c = -1.0;
    *watt = -1.0;
    DIR *d = opendir("/sys/class/hwmon");
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strncmp(ent->d_name, "hwmon", 5) != 0) continue;
        char p_name[128], p_val[128], name[64], val[64];
        snprintf(p_name, sizeof(p_name), "/sys/class/hwmon/%s/name", ent->d_name);
        if (read_sysfs(p_name, name, sizeof(name)) < 0) continue;
        if (strcmp(name, "k10temp") == 0) {
            snprintf(p_val, sizeof(p_val), "/sys/class/hwmon/%s/temp1_input", ent->d_name);
            if (read_sysfs(p_val, val, sizeof(val)) == 0) *temp_c = atof(val) / 1000.0;
        } else if (strcmp(name, "fam15h_power") == 0) {
            snprintf(p_val, sizeof(p_val), "/sys/class/hwmon/%s/power1_input", ent->d_name);
            if (read_sysfs(p_val, val, sizeof(val)) == 0) *watt = atof(val) / 1000000.0;
        }
    }
    closedir(d);
}

static int set_cpu_vid(int pstate, uint8_t new_vid, int allow_stock_restore) {
    if (pstate < 0 || pstate >= MAX_PSTATES || new_vid >= 0xF8) return -1;
    if (!allow_stock_restore && new_vid < VID_STOCK[pstate]) {
        fprintf(stderr, "Ditolak: P%d CpuVid %u < bawaan pabrik (%u) -> mencegah overvolt.\n",
                pstate, new_vid, VID_STOCK[pstate]);
        return -1;
    }
    int cpus = get_cpu_count();
    for (int c = 0; c < cpus; c++) {
        uint64_t val = 0, stat = 0;
        if (read_msr(c, MSR_PSTATE_BASE + pstate, &val) < 0) return -1;
        if (!((val >> 63) & 1)) continue;
        val = (val & ~(0xFFULL << 9)) | ((uint64_t)new_vid << 9);
        if (write_msr(c, MSR_PSTATE_BASE + pstate, val) < 0) return -1;
        if (read_msr(c, MSR_PSTATE_STAT, &stat) == 0) {
            uint64_t cur = stat & 0x7;
            uint64_t tmp = (cur == 0) ? 1 : 0;
            write_msr(c, MSR_PSTATE_CTL, tmp);
            write_msr(c, MSR_PSTATE_CTL, cur);
        }
    }
    return 0;
}

static void set_governor_all(const char *gov) {
    int cpus = get_cpu_count();
    char path[128];
    for (int c = 0; c < cpus; c++) {
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_governor", c);
        write_sysfs(path, gov);
    }
}

static int tune_gpu(const char *state, const char *level, const char *sclk_mask, const char *mclk_mask) {
    char dir[128], path[192];
    if (find_amdgpu_dir(dir, sizeof(dir)) < 0) {
        fprintf(stderr, "Perangkat amdgpu DPM tidak ditemukan.\n");
        return -1;
    }
    snprintf(path, sizeof(path), "%s/power_dpm_state", dir);
    if (write_sysfs(path, state) < 0) return -1;

    snprintf(path, sizeof(path), "%s/power_dpm_force_performance_level", dir);
    if (write_sysfs(path, level) < 0) return -1;

    if (strcmp(level, "manual") == 0) {
        if (sclk_mask) {
            snprintf(path, sizeof(path), "%s/pp_dpm_sclk", dir);
            write_sysfs(path, sclk_mask);
        }
        if (mclk_mask) {
            snprintf(path, sizeof(path), "%s/pp_dpm_mclk", dir);
            write_sysfs(path, mclk_mask);
        }
    }
    return 0;
}

static void show_status(void) {
    double temp_c, watt;
    char gov[64] = "?", boost[8] = "?", gpu_dir[128], dpm_state[32] = "?", dpm_lvl[32] = "?";
    read_sensors(&temp_c, &watt);
    read_sysfs("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", gov, sizeof(gov));
    read_sysfs("/sys/devices/system/cpu/cpufreq/boost", boost, sizeof(boost));

    printf("=== VoidX-Tune Hardware Status ===\n");
    printf("CPU Temp : %.1f C | Pkg Power: %.2f W | Gov: %s | Boost: %s\n",
           temp_c, watt, gov, boost);

    if (find_amdgpu_dir(gpu_dir, sizeof(gpu_dir)) == 0) {
        char p1[192], p2[192];
        snprintf(p1, sizeof(p1), "%s/power_dpm_state", gpu_dir);
        snprintf(p2, sizeof(p2), "%s/power_dpm_force_performance_level", gpu_dir);
        read_sysfs(p1, dpm_state, sizeof(dpm_state));
        read_sysfs(p2, dpm_lvl, sizeof(dpm_lvl));
        printf("GPU DPM  : state=%s | level=%s (%s)\n", dpm_state, dpm_lvl, gpu_dir);
    }

    printf("\nP-State | Freq (MHz) | CpuVid | Volt (mV) | Delta (mV)\n");
    printf("--------+------------+--------+-----------+-----------\n");
    for (int p = 0; p < MAX_PSTATES; p++) {
        uint64_t val = 0;
        if (read_msr(0, MSR_PSTATE_BASE + p, &val) < 0) break;
        if (!((val >> 63) & 1)) continue;
        int fid = val & 0x3F;
        int did = (val >> 6) & 7;
        int vid = (val >> 9) & 0xFF;
        double freq = (100.0 * (fid + 16)) / (1 << did);
        double mv = 1550.0 - 6.25 * vid;
        double stock_mv = 1550.0 - 6.25 * VID_STOCK[p];
        printf("  P%-4d | %10.1f | %6d | %9.2f | %+9.2f\n",
               p, freq, vid, mv, mv - stock_mv);
    }
}

int main(int argc, char **argv) {
    if (argc < 2 || strcmp(argv[1], "status") == 0) {
        show_status();
        return 0;
    }
    if (strcmp(argv[1], "apply") == 0 && argc == 3) {
        const uint8_t *tbl = NULL;
        if (strcmp(argv[2], "stock") == 0) {
            tbl = VID_STOCK;
            set_governor_all("schedutil");
            write_sysfs("/sys/devices/system/cpu/cpufreq/boost", "1");
            tune_gpu("balanced", "auto", NULL, NULL);
        } else if (strcmp(argv[2], "safe") == 0) {
            tbl = VID_SAFE;
            set_governor_all("conservative");
            write_sysfs("/sys/devices/system/cpu/cpufreq/boost", "1");
            tune_gpu("battery", "auto", NULL, NULL);
        } else if (strcmp(argv[2], "optimal") == 0) {
            tbl = VID_OPTIMAL;
            set_governor_all("conservative");
            write_sysfs("/sys/devices/system/cpu/cpufreq/boost", "1");
            tune_gpu("battery", "manual", "0 1 2 3 4 5", "0 1");
        } else {
            fprintf(stderr, "Profil tidak dikenal. Gunakan: stock | safe | optimal\n");
            return 1;
        }
        for (int p = 0; p < MAX_PSTATES; p++) {
            if (set_cpu_vid(p, tbl[p], 1) < 0) {
                perror("Gagal menulis MSR");
                return 1;
            }
        }
        show_status();
        return 0;
    }
    if (strcmp(argv[1], "cpu") == 0 && argc == 4) {
        if (set_cpu_vid(atoi(argv[2]), (uint8_t)atoi(argv[3]), 0) < 0) return 1;
        show_status();
        return 0;
    }
    if (strcmp(argv[1], "gpu") == 0 && argc >= 3) {
        const char *mask = (argc >= 4) ? argv[3] : NULL;
        if (tune_gpu(argv[2], mask ? "manual" : "auto", mask, NULL) < 0) return 1;
        show_status();
        return 0;
    }
    fprintf(stderr,
            "Penggunaan:\n"
            "  %s status                        # Cek CPU P-State, suhu, watt, & GPU DPM\n"
            "  %s apply <stock|safe|optimal>    # Terapkan profil CPU + GPU terpadu\n"
            "  %s cpu <pstate> <vid>            # Custom CpuVid (anti-overvolt aktif)\n"
            "  %s gpu <state> [sclk_mask]       # Contoh: %s gpu battery \"0 1 2 3 4\"\n",
            argv[0], argv[0], argv[0], argv[0], argv[0]);
    return 1;
}
