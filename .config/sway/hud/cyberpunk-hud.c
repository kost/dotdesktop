#define _GNU_SOURCE
#include <arpa/inet.h>
#include <cairo/cairo.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <math.h>
#include <net/if.h>
#include <netinet/in.h>
#include <pango/pangocairo.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#define MAX_OUTPUTS     8
#define MAX_CORES       32
#define HIST_LEN        60
#define MAX_IFACES      8
#define MAX_PROCS       5
#define MAX_CONNS       6
#define MAX_LISTEN      8
#define LOG_RING_SIZE   140
#define LOG_LINE_MAX    512

/* ---------- Signal flags ---------- */
static volatile sig_atomic_t g_running = 1;
static volatile sig_atomic_t g_toggle_vis = 0;
static volatile sig_atomic_t g_cycle_filter = 0;

static void on_term(int sig) { (void)sig; g_running = 0; }
static void on_usr1(int sig) { (void)sig; g_toggle_vis = 1; }
static void on_usr2(int sig) { (void)sig; g_cycle_filter = 1; }

/* ---------- Log ring buffer ---------- */
typedef struct {
    char ts[16];
    char unit[40];
    char msg[384];
    int  severity; /* 0=normal, 1=warn, 2=err, 3=sec/auth, 4=kern, 5=net/ok */
    bool is_sec;
    bool is_err;
} LogEntry;

typedef struct {
    LogEntry entries[LOG_RING_SIZE];
    int head;
    int count;
    int filter_mode; /* 0=ALL, 1=SEC, 2=ERR */
    pid_t child_pid;
    int fd;
    char partial[LOG_LINE_MAX];
    size_t partial_len;
} LogTail;

/* ---------- System telemetry ---------- */
typedef struct {
    uint64_t idle;
    uint64_t total;
} CpuSample;

typedef struct {
    char name[32];
    char ip[48];
    char ssid[48];
    int  signal_pct;
    bool is_wifi;
    bool is_vpn;
    uint64_t rx_bytes;
    uint64_t tx_bytes;
    double rx_rate;
    double tx_rate;
} IfaceStat;

typedef struct {
    int pid;
    char name[32];
    double cpu_pct;
    double mem_pct;
} ProcStat;

typedef struct {
    char local_addr[48];
    int  local_port;
    char remote_addr[48];
    int  remote_port;
} ConnStat;

typedef struct {
    char hostname[64];
    char kernel[64];
    char machine[32];
    char cpu_model[64];
    double uptime_sec;
    double load1, load5, load15;
    int procs_total, procs_running;

    int num_cores;
    double cpu_total;
    double cpu_cores[MAX_CORES];
    double cpu_freq_ghz;
    double cpu_temp;
    double nvme_temp;
    double wifi_temp;
    double cpu_hist[HIST_LEN];

    double mem_used_gb;
    double mem_total_gb;
    double mem_pct;
    double swap_used_gb;
    double swap_total_gb;
    double swap_pct;

    double disk_used_gb;
    double disk_total_gb;
    double disk_free_gb;
    double disk_pct;

    IfaceStat ifaces[MAX_IFACES];
    int iface_count;
    double rx_hist[HIST_LEN];
    double tx_hist[HIST_LEN];

    bool has_bat;
    char bat_status[24];
    int  bat_pct;
    double bat_watts;
    char bat_eta[24];
    char power_profile[24];

    ProcStat top_cpu[MAX_PROCS];
    int top_cpu_count;
    ProcStat top_mem[MAX_PROCS];
    int top_mem_count;

    int tcp_listen_total;
    int tcp_estab_total;
    int tcp_tw_total;
    int listen_ports[MAX_LISTEN];
    int listen_count;
    ConnStat estab[MAX_CONNS];
    int estab_count;

    /* Previous samples */
    CpuSample prev_total;
    CpuSample prev_cores[MAX_CORES];
    bool has_prev_cpu;

    struct {
        char name[32];
        uint64_t rx, tx;
    } prev_net[16];
    int prev_net_count;
    double prev_net_time;

    struct {
        int pid;
        uint64_t cpu_ticks;
    } prev_procs[1024];
    int prev_proc_count;
    double prev_proc_time;

    double last_wifi_poll;
    char cached_wifi_dev[32];
    char cached_wifi_ssid[48];
    int  cached_wifi_sig;

    double last_prof_poll;
    uint64_t tick_count;
} SysStats;

/* ---------- Wayland layer pane (independent right HUD & left log surfaces) ---------- */
typedef struct LayerPane {
    struct OutputState *owner;
    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surface;
    int32_t width;
    int32_t height;
    bool configured;
    bool dirty;
    bool is_log;

    /* SHM double buffer */
    struct wl_buffer *buffers[2];
    void *shm_data[2];
    size_t shm_size[2];
    int buf_w[2];
    int buf_h[2];
    bool buf_busy[2];
} LayerPane;

typedef struct OutputState {
    struct wl_output *wl_output;
    uint32_t wl_name;
    int32_t scale;
    int32_t mode_w;
    int32_t mode_h;
    bool panes_created;
    LayerPane hud;
    LayerPane log;
} OutputState;

typedef struct {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct zwlr_layer_shell_v1 *layer_shell;

    OutputState outputs[MAX_OUTPUTS];
    int output_count;

    bool visible;
    SysStats stats;
    LogTail logs;
} App;

/* ---------- Utilities ---------- */
static double now_mono(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static bool read_file_str(const char *path, char *buf, size_t sz) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    size_t n = fread(buf, 1, sz - 1, f);
    fclose(f);
    buf[n] = '\0';
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' '))
        buf[--n] = '\0';
    return n > 0;
}

static long long read_file_ll(const char *path, long long def) {
    char buf[64];
    if (!read_file_str(path, buf, sizeof(buf))) return def;
    return strtoll(buf, NULL, 10);
}

static void fmt_bytes_rate(double bps, char *out, size_t sz) {
    if (bps < 1024.0) snprintf(out, sz, "%.0f B/s", bps);
    else if (bps < 1024.0 * 1024.0) snprintf(out, sz, "%.1f K/s", bps / 1024.0);
    else if (bps < 1024.0 * 1024.0 * 1024.0) snprintf(out, sz, "%.2f M/s", bps / (1024.0 * 1024.0));
    else snprintf(out, sz, "%.2f G/s", bps / (1024.0 * 1024.0 * 1024.0));
}

static void fmt_bytes_total(uint64_t b, char *out, size_t sz) {
    double v = (double)b;
    if (v < 1024.0) snprintf(out, sz, "%.0fB", v);
    else if (v < 1024.0 * 1024.0) snprintf(out, sz, "%.1fK", v / 1024.0);
    else if (v < 1024.0 * 1024.0 * 1024.0) snprintf(out, sz, "%.1fM", v / (1024.0 * 1024.0));
    else snprintf(out, sz, "%.2fG", v / (1024.0 * 1024.0 * 1024.0));
}

static bool contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !*needle) return false;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == nlen) return true;
    }
    return false;
}

static void push_hist(double *arr, double val) {
    memmove(arr, arr + 1, sizeof(double) * (HIST_LEN - 1));
    arr[HIST_LEN - 1] = val;
}

/* ---------- Log tail (journalctl -f) ---------- */
static void log_tail_start(LogTail *lt) {
    memset(lt, 0, sizeof(*lt));
    lt->fd = -1;
    lt->child_pid = -1;

    int pipefd[2];
    if (pipe(pipefd) != 0) return;

    pid_t pid = fork();
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        close(pipefd[1]);
        execlp("journalctl", "journalctl", "-f", "-n", "200", "-o", "short-iso", "--no-pager", (char *)NULL);
        execlp("tail", "tail", "-n", "50", "-F", "/var/log/syslog", "/var/log/auth.log", "/var/log/kern.log", (char *)NULL);
        _exit(127);
    } else if (pid > 0) {
        close(pipefd[1]);
        int flags = fcntl(pipefd[0], F_GETFL, 0);
        fcntl(pipefd[0], F_SETFL, flags | O_NONBLOCK);
        lt->fd = pipefd[0];
        lt->child_pid = pid;
    } else {
        close(pipefd[0]);
        close(pipefd[1]);
    }
}

static void log_tail_stop(LogTail *lt) {
    if (lt->fd >= 0) {
        close(lt->fd);
        lt->fd = -1;
    }
    if (lt->child_pid > 0) {
        kill(lt->child_pid, SIGTERM);
        waitpid(lt->child_pid, NULL, WNOHANG);
        lt->child_pid = -1;
    }
}

static void log_tail_push_line(LogTail *lt, const char *line) {
    if (!line || !*line || line[0] == '-' || strncmp(line, "==>", 3) == 0)
        return;
    /* Skip repetitive XWayland xkbcomp keysym noise so real system/security logs stay visible */
    if (strstr(line, "Could not resolve keysym XF86") ||
        strstr(line, "X11 cannot support keycodes above 255") ||
        strstr(line, "Unsupported maximum keycode 708") ||
        strstr(line, "The XKEYBOARD keymap compiler (xkbcomp) reports:") ||
        strstr(line, "Errors from xkbcomp are not fatal"))
        return;

    LogEntry e;
    memset(&e, 0, sizeof(e));

    /* Parse short-iso: 2026-11-28T10:04:55+0100 host unit[pid]: message */
    const char *p = line;
    const char *tpos = strchr(p, 'T');
    if (tpos && (tpos - p) == 10 && strlen(tpos) >= 9) {
        snprintf(e.ts, sizeof(e.ts), "%.8s", tpos + 1);
        const char *sp1 = strchr(tpos, ' ');
        if (sp1) {
            while (*sp1 == ' ') sp1++;
            /* Skip hostname */
            const char *sp2 = strchr(sp1, ' ');
            if (sp2) {
                while (*sp2 == ' ') sp2++;
                const char *colon = strchr(sp2, ':');
                if (colon && (colon - sp2) < 96) {
                    const char *ustart = sp2;
                    const char *uend = colon;
                    const char *br = memchr(ustart, '[', (size_t)(uend - ustart));
                    if (br) uend = br;
                    /* If unit is a full path like /usr/libexec/foo, take basename */
                    const char *slash = NULL;
                    for (const char *q = ustart; q < uend; q++) {
                        if (*q == '/') slash = q;
                    }
                    if (slash && slash + 1 < uend) ustart = slash + 1;
                    size_t ulen = (size_t)(uend - ustart);
                    if (ulen >= sizeof(e.unit)) ulen = sizeof(e.unit) - 1;
                    memcpy(e.unit, ustart, ulen);
                    e.unit[ulen] = '\0';
                    const char *m = colon + 1;
                    while (*m == ' ') m++;
                    snprintf(e.msg, sizeof(e.msg), "%s", m);
                } else {
                    snprintf(e.unit, sizeof(e.unit), "sys");
                    snprintf(e.msg, sizeof(e.msg), "%s", sp2);
                }
            }
        }
    }
    if (!e.ts[0]) {
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        strftime(e.ts, sizeof(e.ts), "%H:%M:%S", &tm);
        snprintf(e.unit, sizeof(e.unit), "log");
        snprintf(e.msg, sizeof(e.msg), "%s", line);
    }

    /* Strip control chars */
    for (char *c = e.msg; *c; c++) {
        if ((unsigned char)*c < 32) *c = ' ';
    }

    /* Classify severity & tags */
    bool is_auth = contains_ci(e.unit, "ssh") || contains_ci(e.unit, "sudo") ||
                   contains_ci(e.unit, "auth") || contains_ci(e.unit, "pam") ||
                   contains_ci(e.unit, "polkit") || contains_ci(e.unit, "login") ||
                   contains_ci(e.msg, "pam_unix") || contains_ci(e.msg, "audit") ||
                   contains_ci(e.msg, "apparmor");
    bool is_kern = strcmp(e.unit, "kernel") == 0;
    bool is_err  = contains_ci(e.msg, "error") || contains_ci(e.msg, "fail") ||
                   contains_ci(e.msg, "denied") || contains_ci(e.msg, "crit") ||
                   contains_ci(e.msg, "segfault") || contains_ci(e.msg, "refused") ||
                   contains_ci(e.msg, "invalid");
    bool is_warn = contains_ci(e.msg, "warn") || contains_ci(e.msg, "timeout") ||
                   contains_ci(e.msg, "suppressed") || contains_ci(e.msg, "too long") ||
                   contains_ci(e.msg, "reducing");
    bool is_net  = contains_ci(e.unit, "network") || contains_ci(e.unit, "wpa") ||
                   contains_ci(e.unit, "dhcp") || contains_ci(e.unit, "docker") ||
                   contains_ci(e.unit, "wireguard") || contains_ci(e.unit, "vpn");

    e.is_sec = is_auth || is_kern || is_net;
    e.is_err = is_err || is_warn;

    if (is_err) e.severity = 2;
    else if (is_auth) e.severity = 3;
    else if (is_warn) e.severity = 1;
    else if (is_kern) e.severity = 4;
    else if (is_net) e.severity = 5;
    else e.severity = 0;

    /* Collapse consecutive identical lines (e.g. rtkit-daemon spam) */
    if (lt->count > 0) {
        int prev_idx = (lt->head - 1 + LOG_RING_SIZE) % LOG_RING_SIZE;
        LogEntry *prev = &lt->entries[prev_idx];
        if (strcmp(prev->unit, e.unit) == 0 && strncmp(prev->msg, e.msg, strlen(e.msg)) == 0 &&
            (prev->msg[strlen(e.msg)] == '\0' || strncmp(prev->msg + strlen(e.msg), "  [x", 4) == 0)) {
            int cnt = 2;
            const char *tag = strstr(prev->msg, "  [x");
            if (tag) cnt = atoi(tag + 4) + 1;
            snprintf(prev->ts, sizeof(prev->ts), "%s", e.ts);
            char base[340];
            snprintf(base, sizeof(base), "%.330s", e.msg);
            snprintf(prev->msg, sizeof(prev->msg), "%s  [x%d]", base, cnt);
            return;
        }
    }

    lt->entries[lt->head] = e;
    lt->head = (lt->head + 1) % LOG_RING_SIZE;
    if (lt->count < LOG_RING_SIZE) lt->count++;
}

static bool log_tail_read(LogTail *lt) {
    if (lt->fd < 0) return false;
    char buf[4096];
    bool got_any = false;
    for (;;) {
        ssize_t n = read(lt->fd, buf, sizeof(buf));
        if (n <= 0) break;
        got_any = true;
        for (ssize_t i = 0; i < n; i++) {
            char c = buf[i];
            if (c == '\n') {
                lt->partial[lt->partial_len] = '\0';
                log_tail_push_line(lt, lt->partial);
                lt->partial_len = 0;
            } else if (lt->partial_len < sizeof(lt->partial) - 1) {
                lt->partial[lt->partial_len++] = c;
            }
        }
    }
    return got_any;
}

/* ---------- Telemetry collection ---------- */
static void stats_init(SysStats *s) {
    memset(s, 0, sizeof(*s));
    struct utsname u;
    if (uname(&u) == 0) {
        snprintf(s->hostname, sizeof(s->hostname), "%s", u.nodename);
        snprintf(s->kernel, sizeof(s->kernel), "%s", u.release);
        snprintf(s->machine, sizeof(s->machine), "%s", u.machine);
    }
    /* Read CPU model name */
    FILE *f = fopen("/proc/cpuinfo", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            if (strncmp(line, "model name", 10) == 0) {
                char *col = strchr(line, ':');
                if (col) {
                    col++;
                    while (*col == ' ' || *col == '\t') col++;
                    /* Compact Intel/AMD boilerplate */
                    char *nl = strchr(col, '\n');
                    if (nl) *nl = '\0';
                    snprintf(s->cpu_model, sizeof(s->cpu_model), "%s", col);
                    break;
                }
            }
        }
        fclose(f);
    }
    if (!s->cpu_model[0]) snprintf(s->cpu_model, sizeof(s->cpu_model), "Linux x86_64 CPU");
    snprintf(s->power_profile, sizeof(s->power_profile), "balanced");
}

static void collect_cpu(SysStats *s) {
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return;
    char line[256];
    int core_idx = 0;
    CpuSample cur_total = {0, 0};
    CpuSample cur_cores[MAX_CORES];
    memset(cur_cores, 0, sizeof(cur_cores));

    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "cpu ", 4) == 0) {
            uint64_t u=0, n=0, sy=0, id=0, io=0, irq=0, sirq=0, st=0;
            sscanf(line + 4, "%lu %lu %lu %lu %lu %lu %lu %lu",
                   &u, &n, &sy, &id, &io, &irq, &sirq, &st);
            cur_total.idle = id + io;
            cur_total.total = u + n + sy + id + io + irq + sirq + st;
        } else if (strncmp(line, "cpu", 3) == 0 && isdigit((unsigned char)line[3])) {
            if (core_idx < MAX_CORES) {
                uint64_t u=0, n=0, sy=0, id=0, io=0, irq=0, sirq=0, st=0;
                char *sp = strchr(line, ' ');
                if (sp) {
                    sscanf(sp + 1, "%lu %lu %lu %lu %lu %lu %lu %lu",
                           &u, &n, &sy, &id, &io, &irq, &sirq, &st);
                    cur_cores[core_idx].idle = id + io;
                    cur_cores[core_idx].total = u + n + sy + id + io + irq + sirq + st;
                    core_idx++;
                }
            }
        } else if (strncmp(line, "procs_running", 13) == 0) {
            sscanf(line + 13, "%d", &s->procs_running);
        }
    }
    fclose(f);

    s->num_cores = core_idx;
    if (s->has_prev_cpu) {
        uint64_t dt = cur_total.total - s->prev_total.total;
        uint64_t di = cur_total.idle - s->prev_total.idle;
        s->cpu_total = dt > 0 ? fmax(0.0, fmin(100.0, 100.0 * (1.0 - (double)di / (double)dt))) : 0.0;
        for (int i = 0; i < core_idx; i++) {
            uint64_t cdt = cur_cores[i].total - s->prev_cores[i].total;
            uint64_t cdi = cur_cores[i].idle - s->prev_cores[i].idle;
            s->cpu_cores[i] = cdt > 0 ? fmax(0.0, fmin(100.0, 100.0 * (1.0 - (double)cdi / (double)cdt))) : 0.0;
        }
        push_hist(s->cpu_hist, s->cpu_total);
    }
    s->prev_total = cur_total;
    memcpy(s->prev_cores, cur_cores, sizeof(cur_cores));
    s->has_prev_cpu = true;

    /* CPU frequency average */
    double fsum = 0.0;
    int fcnt = 0;
    for (int i = 0; i < core_idx && i < MAX_CORES; i++) {
        char p[128];
        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", i);
        long long khz = read_file_ll(p, 0);
        if (khz > 0) { fsum += khz / 1e6; fcnt++; }
    }
    if (fcnt > 0) s->cpu_freq_ghz = fsum / fcnt;

    /* Uptime & loadavg */
    char buf[128];
    if (read_file_str("/proc/uptime", buf, sizeof(buf))) {
        sscanf(buf, "%lf", &s->uptime_sec);
    }
    if (read_file_str("/proc/loadavg", buf, sizeof(buf))) {
        int run = 0, tot = 0;
        sscanf(buf, "%lf %lf %lf %d/%d", &s->load1, &s->load5, &s->load15, &run, &tot);
        s->procs_running = run;
        s->procs_total = tot;
    }

    /* Thermals */
    s->cpu_temp = 0;
    s->wifi_temp = 0;
    s->nvme_temp = 0;
    DIR *td = opendir("/sys/class/thermal");
    if (td) {
        struct dirent *de;
        while ((de = readdir(td))) {
            if (strncmp(de->d_name, "thermal_zone", 12) != 0) continue;
            char tp[128], vp[128], zt[64];
            snprintf(tp, sizeof(tp), "/sys/class/thermal/%s/type", de->d_name);
            snprintf(vp, sizeof(vp), "/sys/class/thermal/%s/temp", de->d_name);
            if (!read_file_str(tp, zt, sizeof(zt))) continue;
            long long mc = read_file_ll(vp, 0);
            if (strcmp(zt, "x86_pkg_temp") == 0) s->cpu_temp = mc / 1000.0;
            else if (strcmp(zt, "TCPU") == 0 && s->cpu_temp <= 0) s->cpu_temp = mc / 1000.0;
            else if (strncmp(zt, "iwlwifi", 7) == 0) s->wifi_temp = mc / 1000.0;
        }
        closedir(td);
    }
    DIR *hd = opendir("/sys/class/hwmon");
    if (hd) {
        struct dirent *de;
        while ((de = readdir(hd))) {
            if (strncmp(de->d_name, "hwmon", 5) != 0) continue;
            char np[128], vp[128], hn[64];
            snprintf(np, sizeof(np), "/sys/class/hwmon/%s/name", de->d_name);
            if (!read_file_str(np, hn, sizeof(hn))) continue;
            if (strcmp(hn, "nvme") == 0) {
                snprintf(vp, sizeof(vp), "/sys/class/hwmon/%s/temp1_input", de->d_name);
                long long mc = read_file_ll(vp, 0);
                if (mc > 0) s->nvme_temp = mc / 1000.0;
            }
        }
        closedir(hd);
    }
}

static void collect_mem_disk(SysStats *s) {
    FILE *f = fopen("/proc/meminfo", "r");
    if (f) {
        uint64_t mtotal=0, mavail=0, stotal=0, sfree=0;
        char line[128];
        while (fgets(line, sizeof(line), f)) {
            uint64_t val = 0;
            if (sscanf(line, "MemTotal: %lu kB", &val) == 1) mtotal = val;
            else if (sscanf(line, "MemAvailable: %lu kB", &val) == 1) mavail = val;
            else if (sscanf(line, "SwapTotal: %lu kB", &val) == 1) stotal = val;
            else if (sscanf(line, "SwapFree: %lu kB", &val) == 1) sfree = val;
        }
        fclose(f);
        if (mtotal > 0) {
            uint64_t used = mtotal > mavail ? mtotal - mavail : 0;
            s->mem_total_gb = mtotal / (1024.0 * 1024.0);
            s->mem_used_gb  = used / (1024.0 * 1024.0);
            s->mem_pct      = 100.0 * (double)used / (double)mtotal;
        }
        if (stotal > 0) {
            uint64_t sused = stotal > sfree ? stotal - sfree : 0;
            s->swap_total_gb = stotal / (1024.0 * 1024.0);
            s->swap_used_gb  = sused / (1024.0 * 1024.0);
            s->swap_pct      = 100.0 * (double)sused / (double)stotal;
        }
    }

    struct statvfs vfs;
    if (statvfs("/", &vfs) == 0 && vfs.f_blocks > 0) {
        double total = (double)vfs.f_blocks * vfs.f_frsize;
        double free_b = (double)vfs.f_bavail * vfs.f_frsize;
        double used = total - (double)vfs.f_bfree * vfs.f_frsize;
        s->disk_total_gb = total / (1024.0 * 1024.0 * 1024.0);
        s->disk_used_gb  = used / (1024.0 * 1024.0 * 1024.0);
        s->disk_free_gb  = free_b / (1024.0 * 1024.0 * 1024.0);
        s->disk_pct      = 100.0 * used / total;
    }
}

static void refresh_wifi_cache(SysStats *s) {
    double t = now_mono();
    if (s->last_wifi_poll > 0.0 && t - s->last_wifi_poll < 30.0) return;
    s->last_wifi_poll = t;
    FILE *p = popen("nmcli -t -f active,ssid,signal,device dev wifi list --rescan no 2>/dev/null", "r");
    if (!p) return;
    char line[256];
    s->cached_wifi_dev[0] = '\0';
    s->cached_wifi_ssid[0] = '\0';
    s->cached_wifi_sig = 0;
    while (fgets(line, sizeof(line), p)) {
        if (strncmp(line, "yes:", 4) != 0) continue;
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        /* Split from the right: ...:signal:device */
        char *last_col = strrchr(line, ':');
        if (!last_col) continue;
        snprintf(s->cached_wifi_dev, sizeof(s->cached_wifi_dev), "%s", last_col + 1);
        *last_col = '\0';
        char *sig_col = strrchr(line, ':');
        if (!sig_col) continue;
        s->cached_wifi_sig = atoi(sig_col + 1);
        *sig_col = '\0';
        snprintf(s->cached_wifi_ssid, sizeof(s->cached_wifi_ssid), "%s", line + 4);
        break;
    }
    pclose(p);
}

static void collect_net(SysStats *s) {
    refresh_wifi_cache(s);
    double t = now_mono();
    double dt = s->prev_net_time > 0 ? fmax(0.2, t - s->prev_net_time) : 1.0;

    /* Map IPv4 addresses via getifaddrs */
    struct ifaddrs *ifa = NULL;
    getifaddrs(&ifa);

    s->iface_count = 0;
    double total_rx_rate = 0.0, total_tx_rate = 0.0;

    DIR *nd = opendir("/sys/class/net");
    if (nd) {
        struct dirent *de;
        while ((de = readdir(nd)) && s->iface_count < MAX_IFACES) {
            const char *name = de->d_name;
            if (name[0] == '.' || strcmp(name, "lo") == 0) continue;
            if (strncmp(name, "veth", 4) == 0 || strncmp(name, "br-", 3) == 0 ||
                strncmp(name, "docker", 6) == 0 || strncmp(name, "virbr", 5) == 0)
                continue;

            char op_path[128], op[32] = "";
            snprintf(op_path, sizeof(op_path), "/sys/class/net/%s/operstate", name);
            read_file_str(op_path, op, sizeof(op));

            bool is_vpn = strncmp(name, "tun", 3) == 0 || strncmp(name, "wg", 2) == 0 ||
                          strncmp(name, "tap", 3) == 0 || strncmp(name, "tailscale", 9) == 0 ||
                          strncmp(name, "ppp", 3) == 0 || strncmp(name, "vpn", 3) == 0 ||
                          strncmp(name, "cscotun", 7) == 0 || strncmp(name, "ipsec", 5) == 0;
            if (!is_vpn) {
                char tfp[160], uep[160], tp[160], uebuf[256] = "";
                struct stat tsb;
                snprintf(tfp, sizeof(tfp), "/sys/class/net/%s/tun_flags", name);
                snprintf(uep, sizeof(uep), "/sys/class/net/%s/uevent", name);
                snprintf(tp, sizeof(tp), "/sys/class/net/%s/type", name);
                long long arphrd = read_file_ll(tp, 0);
                if (stat(tfp, &tsb) == 0 || arphrd == 512 || arphrd == 65534) {
                    is_vpn = true;
                } else if (read_file_str(uep, uebuf, sizeof(uebuf)) &&
                           (strstr(uebuf, "DEVTYPE=wireguard") || strstr(uebuf, "DEVTYPE=ppp") ||
                            strstr(uebuf, "DEVTYPE=xfrm"))) {
                    is_vpn = true;
                }
            }

            char ip[48] = "";
            for (struct ifaddrs *cur = ifa; cur; cur = cur->ifa_next) {
                if (cur->ifa_addr && cur->ifa_addr->sa_family == AF_INET &&
                    strcmp(cur->ifa_name, name) == 0) {
                    struct sockaddr_in *sin = (struct sockaddr_in *)cur->ifa_addr;
                    inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip));
                    break;
                }
            }

            if (strcmp(op, "up") != 0 && !(is_vpn && ip[0])) continue;

            char rxp[128], txp[128], wp[128];
            snprintf(rxp, sizeof(rxp), "/sys/class/net/%s/statistics/rx_bytes", name);
            snprintf(txp, sizeof(txp), "/sys/class/net/%s/statistics/tx_bytes", name);
            snprintf(wp, sizeof(wp), "/sys/class/net/%s/wireless", name);

            uint64_t rx = (uint64_t)read_file_ll(rxp, 0);
            uint64_t tx = (uint64_t)read_file_ll(txp, 0);

            double rxr = 0.0, txr = 0.0;
            for (int i = 0; i < s->prev_net_count; i++) {
                if (strcmp(s->prev_net[i].name, name) == 0 && s->prev_net_time > 0) {
                    if (rx >= s->prev_net[i].rx) rxr = (rx - s->prev_net[i].rx) / dt;
                    if (tx >= s->prev_net[i].tx) txr = (tx - s->prev_net[i].tx) / dt;
                    break;
                }
            }

            IfaceStat *st = &s->ifaces[s->iface_count++];
            memset(st, 0, sizeof(*st));
            snprintf(st->name, sizeof(st->name), "%s", name);
            snprintf(st->ip, sizeof(st->ip), "%s", ip[0] ? ip : "no-ip");
            struct stat sb;
            st->is_wifi = (stat(wp, &sb) == 0);
            st->is_vpn = is_vpn;
            st->rx_bytes = rx;
            st->tx_bytes = tx;
            st->rx_rate = rxr;
            st->tx_rate = txr;
            if (st->is_wifi && strcmp(s->cached_wifi_dev, name) == 0) {
                snprintf(st->ssid, sizeof(st->ssid), "%s", s->cached_wifi_ssid);
                st->signal_pct = s->cached_wifi_sig;
            }
            total_rx_rate += rxr;
            total_tx_rate += txr;
        }
        closedir(nd);
    }
    if (ifa) freeifaddrs(ifa);

    s->prev_net_count = 0;
    for (int i = 0; i < s->iface_count && i < 16; i++) {
        snprintf(s->prev_net[i].name, sizeof(s->prev_net[i].name), "%s", s->ifaces[i].name);
        s->prev_net[i].rx = s->ifaces[i].rx_bytes;
        s->prev_net[i].tx = s->ifaces[i].tx_bytes;
        s->prev_net_count++;
    }
    if (s->prev_net_time > 0) {
        push_hist(s->rx_hist, total_rx_rate);
        push_hist(s->tx_hist, total_tx_rate);
    }
    s->prev_net_time = t;
}

static void collect_battery(SysStats *s) {
    char base[128] = "";
    DIR *pd = opendir("/sys/class/power_supply");
    if (pd) {
        struct dirent *de;
        while ((de = readdir(pd))) {
            if (strncmp(de->d_name, "BAT", 3) == 0) {
                snprintf(base, sizeof(base), "/sys/class/power_supply/%s", de->d_name);
                break;
            }
        }
        closedir(pd);
    }
    if (!base[0]) { s->has_bat = false; return; }
    s->has_bat = true;

    char p[192];
    snprintf(p, sizeof(p), "%s/status", base);
    if (!read_file_str(p, s->bat_status, sizeof(s->bat_status)))
        snprintf(s->bat_status, sizeof(s->bat_status), "Unknown");
    snprintf(p, sizeof(p), "%s/capacity", base);
    s->bat_pct = (int)read_file_ll(p, 0);
    snprintf(p, sizeof(p), "%s/energy_now", base);
    long long enow = read_file_ll(p, 0);
    snprintf(p, sizeof(p), "%s/energy_full", base);
    long long efull = read_file_ll(p, 0);
    snprintf(p, sizeof(p), "%s/power_now", base);
    long long pnow = read_file_ll(p, 0);

    s->bat_watts = pnow > 0 ? pnow / 1e6 : 0.0;
    s->bat_eta[0] = '\0';
    if (pnow > 100000) {
        double hrs = 0.0;
        if (strcmp(s->bat_status, "Discharging") == 0) {
            hrs = (double)enow / (double)pnow;
            int h = (int)hrs, m = (int)((hrs - h) * 60.0);
            snprintf(s->bat_eta, sizeof(s->bat_eta), "%dh%02dm left", h, m);
        } else if (strcmp(s->bat_status, "Charging") == 0 && efull > enow) {
            hrs = (double)(efull - enow) / (double)pnow;
            int h = (int)hrs, m = (int)((hrs - h) * 60.0);
            snprintf(s->bat_eta, sizeof(s->bat_eta), "%dh%02dm to full", h, m);
        }
    }

    double t = now_mono();
    if (s->last_prof_poll == 0.0 || t - s->last_prof_poll >= 30.0) {
        s->last_prof_poll = t;
        FILE *fp = popen("powerprofilesctl get 2>/dev/null", "r");
        if (fp) {
            char buf[32];
            if (fgets(buf, sizeof(buf), fp)) {
                char *nl = strchr(buf, '\n');
                if (nl) *nl = '\0';
                if (buf[0]) snprintf(s->power_profile, sizeof(s->power_profile), "%s", buf);
            }
            pclose(fp);
        }
    }
}

static int cmp_proc_cpu(const void *a, const void *b) {
    double d = ((const ProcStat *)b)->cpu_pct - ((const ProcStat *)a)->cpu_pct;
    return (d > 0) - (d < 0);
}

static int cmp_proc_mem(const void *a, const void *b) {
    double d = ((const ProcStat *)b)->mem_pct - ((const ProcStat *)a)->mem_pct;
    return (d > 0) - (d < 0);
}

static void collect_procs(SysStats *s) {
    double t = now_mono();
    double dt = s->prev_proc_time > 0 ? fmax(0.2, t - s->prev_proc_time) : 1.0;
    long clk = sysconf(_SC_CLK_TCK);
    if (clk <= 0) clk = 100;
    long page_kb = sysconf(_SC_PAGESIZE) / 1024;
    double mem_total_kb = s->mem_total_gb * 1024.0 * 1024.0;
    if (mem_total_kb < 1.0) mem_total_kb = 1.0;

    ProcStat all[1024];
    int all_n = 0;

    struct { int pid; uint64_t ticks; } next_prev[1024];
    int next_prev_n = 0;

    DIR *pd = opendir("/proc");
    if (!pd) return;
    struct dirent *de;
    while ((de = readdir(pd)) && all_n < 1024) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        int pid = atoi(de->d_name);
        char path[64], buf[512];
        snprintf(path, sizeof(path), "/proc/%d/stat", pid);
        if (!read_file_str(path, buf, sizeof(buf))) continue;

        char *lp = strchr(buf, '(');
        char *rp = strrchr(buf, ')');
        if (!lp || !rp || rp <= lp) continue;

        char comm[32];
        size_t clen = (size_t)(rp - lp - 1);
        if (clen >= sizeof(comm)) clen = sizeof(comm) - 1;
        memcpy(comm, lp + 1, clen);
        comm[clen] = '\0';

        /* Fields after ") ": state(3), ppid(4)... utime(14), stime(15)... rss(24) */
        unsigned long utime = 0, stime = 0;
        long rss = 0;
        char *p = rp + 2;
        int field = 3;
        while (*p && field <= 24) {
            if (field == 14) utime = strtoul(p, &p, 10);
            else if (field == 15) stime = strtoul(p, &p, 10);
            else if (field == 24) { rss = strtol(p, &p, 10); break; }
            else {
                while (*p && *p != ' ') p++;
            }
            while (*p == ' ') p++;
            field++;
        }

        uint64_t ticks = utime + stime;
        double cpu_pct = 0.0;
        if (s->prev_proc_time > 0) {
            for (int i = 0; i < s->prev_proc_count; i++) {
                if (s->prev_procs[i].pid == pid) {
                    if (ticks >= s->prev_procs[i].cpu_ticks) {
                        cpu_pct = 100.0 * (double)(ticks - s->prev_procs[i].cpu_ticks) / ((double)clk * dt);
                    }
                    break;
                }
            }
        }
        double mem_pct = 100.0 * ((double)rss * (double)page_kb) / mem_total_kb;

        if (next_prev_n < 1024) {
            next_prev[next_prev_n].pid = pid;
            next_prev[next_prev_n].ticks = ticks;
            next_prev_n++;
        }

        all[all_n].pid = pid;
        snprintf(all[all_n].name, sizeof(all[all_n].name), "%s", comm);
        all[all_n].cpu_pct = cpu_pct;
        all[all_n].mem_pct = mem_pct;
        all_n++;
    }
    closedir(pd);

    s->prev_proc_count = next_prev_n;
    for (int i = 0; i < next_prev_n; i++) {
        s->prev_procs[i].pid = next_prev[i].pid;
        s->prev_procs[i].cpu_ticks = next_prev[i].ticks;
    }
    s->prev_proc_time = t;

    qsort(all, all_n, sizeof(ProcStat), cmp_proc_cpu);
    s->top_cpu_count = all_n < MAX_PROCS ? all_n : MAX_PROCS;
    for (int i = 0; i < s->top_cpu_count; i++) s->top_cpu[i] = all[i];

    qsort(all, all_n, sizeof(ProcStat), cmp_proc_mem);
    s->top_mem_count = all_n < MAX_PROCS ? all_n : MAX_PROCS;
    for (int i = 0; i < s->top_mem_count; i++) s->top_mem[i] = all[i];
}

static void collect_tcp(SysStats *s) {
    s->tcp_listen_total = 0;
    s->tcp_estab_total = 0;
    s->tcp_tw_total = 0;
    s->listen_count = 0;
    s->estab_count = 0;

    FILE *f = fopen("/proc/net/tcp", "r");
    if (!f) return;
    char line[512];
    if (!fgets(line, sizeof(line), f)) { fclose(f); return; } /* header */

    while (fgets(line, sizeof(line), f)) {
        unsigned int sl, lip, lport, rip, rport, state;
        if (sscanf(line, " %u: %X:%X %X:%X %X", &sl, &lip, &lport, &rip, &rport, &state) != 6)
            continue;
        if (state == 0x0A) { /* LISTEN */
            s->tcp_listen_total++;
            bool dup = false;
            for (int i = 0; i < s->listen_count; i++)
                if (s->listen_ports[i] == (int)lport) dup = true;
            if (!dup && s->listen_count < MAX_LISTEN)
                s->listen_ports[s->listen_count++] = (int)lport;
        } else if (state == 0x01) { /* ESTABLISHED */
            s->tcp_estab_total++;
            if (s->estab_count < MAX_CONNS) {
                ConnStat *c = &s->estab[s->estab_count++];
                struct in_addr la = { .s_addr = lip };
                struct in_addr ra = { .s_addr = rip };
                inet_ntop(AF_INET, &la, c->local_addr, sizeof(c->local_addr));
                inet_ntop(AF_INET, &ra, c->remote_addr, sizeof(c->remote_addr));
                c->local_port = (int)lport;
                c->remote_port = (int)rport;
            }
        } else if (state == 0x06) { /* TIME_WAIT */
            s->tcp_tw_total++;
        }
    }
    fclose(f);
}

static void stats_update(SysStats *s, bool full) {
    collect_cpu(s);
    collect_mem_disk(s);
    collect_net(s);
    collect_battery(s);
    if (full || (s->tick_count % 2 == 0)) {
        collect_procs(s);
    }
    collect_tcp(s);
    s->tick_count++;
}

/* ---------- Cairo drawing helpers ---------- */
static void rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r) {
    double deg = M_PI / 180.0;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -90 * deg, 0 * deg);
    cairo_arc(cr, x + w - r, y + h - r, r, 0 * deg, 90 * deg);
    cairo_arc(cr, x + r, y + h - r, r, 90 * deg, 180 * deg);
    cairo_arc(cr, x + r, y + r, r, 180 * deg, 270 * deg);
    cairo_close_path(cr);
}

static void draw_text(cairo_t *cr, PangoLayout *lay, PangoFontDescription *fd,
                      double x, double y, double max_w,
                      double r, double g, double b, double a,
                      const char *txt, PangoAlignment align) {
    pango_layout_set_font_description(lay, fd);
    pango_layout_set_text(lay, txt, -1);
    pango_layout_set_width(lay, max_w > 0 ? (int)(max_w * PANGO_SCALE) : -1);
    pango_layout_set_ellipsize(lay, max_w > 0 ? PANGO_ELLIPSIZE_END : PANGO_ELLIPSIZE_NONE);
    pango_layout_set_alignment(lay, align);
    cairo_set_source_rgba(cr, r, g, b, a);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, lay);
}

static void draw_bar(cairo_t *cr, double x, double y, double w, double h,
                     double pct, double r, double g, double b) {
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    /* Track */
    rounded_rect(cr, x, y, w, h, h / 2.0);
    cairo_set_source_rgba(cr, 0.12, 0.18, 0.28, 0.90);
    cairo_fill(cr);
    /* Fill */
    double fw = w * (pct / 100.0);
    if (fw > 1.5) {
        rounded_rect(cr, x, y, fw, h, h / 2.0);
        cairo_set_source_rgba(cr, r, g, b, 0.92);
        cairo_fill(cr);
    }
}

static void draw_sparkline(cairo_t *cr, double x, double y, double w, double h,
                           const double *hist, double max_val,
                           double r, double g, double b) {
    /* Subtle grid frame */
    rounded_rect(cr, x, y, w, h, 4.0);
    cairo_set_source_rgba(cr, 0.04, 0.07, 0.12, 0.72);
    cairo_fill(cr);
    rounded_rect(cr, x, y, w, h, 4.0);
    cairo_set_source_rgba(cr, r, g, b, 0.25);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    /* Horizontal guide lines */
    cairo_set_source_rgba(cr, 0.35, 0.50, 0.68, 0.14);
    cairo_set_line_width(cr, 0.75);
    for (int i = 1; i <= 2; i++) {
        double gy = y + h * (i / 3.0);
        cairo_move_to(cr, x + 2, gy);
        cairo_line_to(cr, x + w - 2, gy);
        cairo_stroke(cr);
    }

    if (max_val <= 1e-6) {
        max_val = 1.0;
        for (int i = 0; i < HIST_LEN; i++)
            if (hist[i] > max_val) max_val = hist[i];
        max_val *= 1.15;
    }

    double dx = (w - 4.0) / (HIST_LEN - 1);

    /* Filled gradient area */
    cairo_new_path(cr);
    cairo_move_to(cr, x + 2.0, y + h - 2.0);
    for (int i = 0; i < HIST_LEN; i++) {
        double v = hist[i] / max_val;
        if (v > 1.0) v = 1.0;
        if (v < 0.0) v = 0.0;
        double px = x + 2.0 + i * dx;
        double py = y + h - 2.0 - v * (h - 5.0);
        cairo_line_to(cr, px, py);
    }
    cairo_line_to(cr, x + w - 2.0, y + h - 2.0);
    cairo_close_path(cr);
    cairo_pattern_t *pat = cairo_pattern_create_linear(0, y, 0, y + h);
    cairo_pattern_add_color_stop_rgba(pat, 0.0, r, g, b, 0.42);
    cairo_pattern_add_color_stop_rgba(pat, 1.0, r, g, b, 0.03);
    cairo_set_source(cr, pat);
    cairo_fill(cr);
    cairo_pattern_destroy(pat);

    /* Stroke line */
    cairo_new_path(cr);
    for (int i = 0; i < HIST_LEN; i++) {
        double v = hist[i] / max_val;
        if (v > 1.0) v = 1.0;
        if (v < 0.0) v = 0.0;
        double px = x + 2.0 + i * dx;
        double py = y + h - 2.0 - v * (h - 5.0);
        if (i == 0) cairo_move_to(cr, px, py);
        else cairo_line_to(cr, px, py);
    }
    cairo_set_source_rgba(cr, r, g, b, 0.95);
    cairo_set_line_width(cr, 1.5);
    cairo_stroke(cr);
}

static void draw_section_hdr(cairo_t *cr, PangoLayout *lay, PangoFontDescription *fd_hdr,
                             double x, double y, double w, const char *title) {
    /* Little cyan accent square + title + fading rule */
    cairo_set_source_rgba(cr, 0.0, 0.90, 1.0, 0.95);
    cairo_rectangle(cr, x, y + 3, 4, 9);
    cairo_fill(cr);
    draw_text(cr, lay, fd_hdr, x + 9, y, w - 12, 0.0, 0.90, 1.0, 0.95, title, PANGO_ALIGN_LEFT);

    cairo_pattern_t *pat = cairo_pattern_create_linear(x, 0, x + w, 0);
    cairo_pattern_add_color_stop_rgba(pat, 0.0, 0.0, 0.90, 1.0, 0.45);
    cairo_pattern_add_color_stop_rgba(pat, 0.65, 0.22, 0.74, 0.97, 0.18);
    cairo_pattern_add_color_stop_rgba(pat, 1.0, 0.0, 0.0, 0.0, 0.0);
    cairo_set_source(cr, pat);
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, x, y + 15);
    cairo_line_to(cr, x + w, y + 15);
    cairo_stroke(cr);
    cairo_pattern_destroy(pat);
}

/* ---------- Cached Pango fonts ---------- */
static PangoFontDescription *g_fd_title, *g_fd_clock, *g_fd_hdr, *g_fd_body, *g_fd_bold, *g_fd_small, *g_fd_log;

static void fonts_init(void) {
    if (g_fd_title) return;
    g_fd_title = pango_font_description_from_string("Ubuntu Sans Mono Bold 11");
    g_fd_clock = pango_font_description_from_string("Ubuntu Sans Mono Bold 15");
    g_fd_hdr   = pango_font_description_from_string("Ubuntu Sans Mono Bold 8.5");
    g_fd_body  = pango_font_description_from_string("Ubuntu Sans Mono 8");
    g_fd_bold  = pango_font_description_from_string("Ubuntu Sans Mono Bold 8");
    g_fd_small = pango_font_description_from_string("Ubuntu Sans Mono 7.5");
    g_fd_log   = pango_font_description_from_string("Ubuntu Sans Mono 8.2");
}

static void fonts_free(void) {
    if (!g_fd_title) return;
    pango_font_description_free(g_fd_title); g_fd_title = NULL;
    pango_font_description_free(g_fd_clock); g_fd_clock = NULL;
    pango_font_description_free(g_fd_hdr);   g_fd_hdr   = NULL;
    pango_font_description_free(g_fd_body);  g_fd_body  = NULL;
    pango_font_description_free(g_fd_bold);  g_fd_bold  = NULL;
    pango_font_description_free(g_fd_small); g_fd_small = NULL;
    pango_font_description_free(g_fd_log);   g_fd_log   = NULL;
}

static double calc_ui_scale(const OutputState *out) {
    int lw = (out->mode_w > 0 && out->scale > 0) ? (out->mode_w / out->scale) : 1440;
    if (lw >= 2500 && out->scale == 1) return 1.5;
    if (lw >= 1900 && out->scale == 1) return 1.12;
    return 1.0;
}

/* ---------- Right Panel: Cyberpunk Conky Telemetry HUD ---------- */
static void render_right_hud(App *app, cairo_t *cr, double W, double H, int scale, double ui_scale) {
    if (!app->visible) return;
    fonts_init();

    cairo_save(cr);
    cairo_scale(cr, scale * ui_scale, scale * ui_scale);

    PangoLayout *lay = pango_cairo_create_layout(cr);
    PangoFontDescription *fd_title = g_fd_title;
    PangoFontDescription *fd_clock = g_fd_clock;
    PangoFontDescription *fd_hdr   = g_fd_hdr;
    PangoFontDescription *fd_body  = g_fd_body;
    PangoFontDescription *fd_bold  = g_fd_bold;
    PangoFontDescription *fd_small = g_fd_small;

    double margin = 14.0;
    double hud_w = W - margin * 2.0;
    if (hud_w > 374.0) hud_w = 374.0;
    double hud_x = W - hud_w - margin;
    double hud_y = margin;
    double hud_h = H - margin * 2.0;

    /* Glassmorphic obsidian backdrop */
    rounded_rect(cr, hud_x, hud_y, hud_w, hud_h, 8.0);
    cairo_set_source_rgba(cr, 0.043, 0.059, 0.090, 0.78);
    cairo_fill(cr);

    /* Crisp cyan outline */
    rounded_rect(cr, hud_x, hud_y, hud_w, hud_h, 8.0);
    cairo_set_source_rgba(cr, 0.0, 0.85, 1.0, 0.30);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    /* Cyber corner brackets */
    cairo_set_source_rgba(cr, 0.0, 0.90, 1.0, 0.90);
    cairo_set_line_width(cr, 2.0);
    double cl = 14.0;
    /* TL */
    cairo_move_to(cr, hud_x, hud_y + cl); cairo_line_to(cr, hud_x, hud_y); cairo_line_to(cr, hud_x + cl, hud_y); cairo_stroke(cr);
    /* TR */
    cairo_move_to(cr, hud_x + hud_w - cl, hud_y); cairo_line_to(cr, hud_x + hud_w, hud_y); cairo_line_to(cr, hud_x + hud_w, hud_y + cl); cairo_stroke(cr);
    /* BL */
    cairo_move_to(cr, hud_x, hud_y + hud_h - cl); cairo_line_to(cr, hud_x, hud_y + hud_h); cairo_line_to(cr, hud_x + cl, hud_y + hud_h); cairo_stroke(cr);
    /* BR */
    cairo_move_to(cr, hud_x + hud_w - cl, hud_y + hud_h); cairo_line_to(cr, hud_x + hud_w, hud_y + hud_h); cairo_line_to(cr, hud_x + hud_w, hud_y + hud_h - cl); cairo_stroke(cr);

    double px = hud_x + 12.0;
    double pw = hud_w - 24.0;
    double y  = hud_y + 10.0;
    SysStats *s = &app->stats;
    char buf[256];

    /* 1. HEADER & CLOCK */
    time_t now_t = time(NULL);
    struct tm tm;
    localtime_r(&now_t, &tm);
    char clk[32], dat[48];
    strftime(clk, sizeof(clk), "%H:%M:%S", &tm);
    strftime(dat, sizeof(dat), "%a %d %b %Y", &tm);

    snprintf(buf, sizeof(buf), "%s", s->hostname);
    draw_text(cr, lay, fd_title, px, y, pw * 0.62, 0.0, 0.90, 1.0, 0.98, buf, PANGO_ALIGN_LEFT);
    draw_text(cr, lay, fd_clock, px, y - 2, pw, 0.90, 0.95, 1.0, 0.98, clk, PANGO_ALIGN_RIGHT);
    y += 17;

    int up_d = (int)(s->uptime_sec / 86400);
    int up_h = ((int)s->uptime_sec % 86400) / 3600;
    int up_m = ((int)s->uptime_sec % 3600) / 60;
    snprintf(buf, sizeof(buf), "Linux %s (%s)", s->kernel, s->machine);
    draw_text(cr, lay, fd_small, px, y, pw * 0.68, 0.58, 0.66, 0.76, 0.92, buf, PANGO_ALIGN_LEFT);
    draw_text(cr, lay, fd_small, px, y, pw, 0.22, 0.74, 0.97, 0.92, dat, PANGO_ALIGN_RIGHT);
    y += 13;

    snprintf(buf, sizeof(buf), "UP %dd %02dh%02dm   LOAD %.2f %.2f %.2f   PROC %d/%d",
             up_d, up_h, up_m, s->load1, s->load5, s->load15, s->procs_running, s->procs_total);
    draw_text(cr, lay, fd_small, px, y, pw, 0.75, 0.82, 0.90, 0.90, buf, PANGO_ALIGN_LEFT);
    y += 17;

    /* 2. CPU & THERMALS */
    draw_section_hdr(cr, lay, fd_hdr, px, y, pw, "CPU & THERMALS");
    y += 19;

    snprintf(buf, sizeof(buf), "%.38s", s->cpu_model);
    draw_text(cr, lay, fd_small, px, y, pw * 0.70, 0.65, 0.75, 0.85, 0.90, buf, PANGO_ALIGN_LEFT);
    snprintf(buf, sizeof(buf), "%.1f%% @ %.2fGHz", s->cpu_total, s->cpu_freq_ghz);
    double cr_c = s->cpu_total >= 80 ? 1.0 : (s->cpu_total >= 50 ? 1.0 : 0.0);
    double cg_c = s->cpu_total >= 80 ? 0.16 : (s->cpu_total >= 50 ? 0.62 : 0.90);
    double cb_c = s->cpu_total >= 80 ? 0.33 : (s->cpu_total >= 50 ? 0.11 : 1.0);
    draw_text(cr, lay, fd_bold, px, y, pw, cr_c, cg_c, cb_c, 0.98, buf, PANGO_ALIGN_RIGHT);
    y += 14;

    draw_sparkline(cr, px, y, pw, 36, s->cpu_hist, 100.0, 0.0, 0.90, 1.0);
    y += 40;

    /* Per-core bars (2 rows x 4 cols) */
    int cols = 4;
    int show_cores = s->num_cores > 8 ? 8 : s->num_cores;
    double col_w = (pw - (cols - 1) * 8.0) / cols;
    for (int i = 0; i < show_cores; i++) {
        int r_i = i / cols, c_i = i % cols;
        double cx = px + c_i * (col_w + 8.0);
        double cy = y + r_i * 15.0;
        double pct = s->cpu_cores[i];
        snprintf(buf, sizeof(buf), "C%d %2.0f%%", i, pct);
        draw_text(cr, lay, fd_small, cx, cy, col_w, 0.72, 0.80, 0.88, 0.90, buf, PANGO_ALIGN_LEFT);
        double br = pct >= 80 ? 1.0 : (pct >= 50 ? 1.0 : 0.0);
        double bg = pct >= 80 ? 0.16 : (pct >= 50 ? 0.62 : 0.92);
        double bb = pct >= 80 ? 0.33 : (pct >= 50 ? 0.11 : 0.68);
        draw_bar(cr, cx, cy + 11, col_w, 3.0, pct, br, bg, bb);
    }
    y += ((show_cores + cols - 1) / cols) * 15.0 + 4.0;

    snprintf(buf, sizeof(buf), "TEMP  CPU: %.0f°C   NVMe: %.0f°C   WiFi: %.0f°C",
             s->cpu_temp, s->nvme_temp, s->wifi_temp);
    draw_text(cr, lay, fd_small, px, y, pw, 0.95, 0.65, 0.20, 0.92, buf, PANGO_ALIGN_LEFT);
    y += 16;

    /* 3. MEMORY & STORAGE */
    draw_section_hdr(cr, lay, fd_hdr, px, y, pw, "MEMORY & STORAGE");
    y += 19;

    snprintf(buf, sizeof(buf), "RAM   %.2f / %.1f GiB", s->mem_used_gb, s->mem_total_gb);
    draw_text(cr, lay, fd_body, px, y, pw * 0.72, 0.85, 0.90, 0.96, 0.95, buf, PANGO_ALIGN_LEFT);
    snprintf(buf, sizeof(buf), "%.1f%%", s->mem_pct);
    draw_text(cr, lay, fd_bold, px, y, pw, 0.22, 0.74, 0.97, 0.95, buf, PANGO_ALIGN_RIGHT);
    y += 13;
    draw_bar(cr, px, y, pw, 5.0, s->mem_pct, 0.22, 0.74, 0.97);
    y += 9;

    snprintf(buf, sizeof(buf), "SWAP  %.2f / %.1f GiB", s->swap_used_gb, s->swap_total_gb);
    draw_text(cr, lay, fd_small, px, y, pw * 0.72, 0.62, 0.70, 0.80, 0.90, buf, PANGO_ALIGN_LEFT);
    snprintf(buf, sizeof(buf), "%.0f%%", s->swap_pct);
    draw_text(cr, lay, fd_small, px, y, pw, 0.62, 0.70, 0.80, 0.90, buf, PANGO_ALIGN_RIGHT);
    y += 13;

    snprintf(buf, sizeof(buf), "DISK /  %.0f / %.0f GiB  (%.0fG free)", s->disk_used_gb, s->disk_total_gb, s->disk_free_gb);
    draw_text(cr, lay, fd_body, px, y, pw * 0.82, 0.85, 0.90, 0.96, 0.95, buf, PANGO_ALIGN_LEFT);
    snprintf(buf, sizeof(buf), "%.0f%%", s->disk_pct);
    draw_text(cr, lay, fd_bold, px, y, pw, 0.0, 0.96, 0.62, 0.95, buf, PANGO_ALIGN_RIGHT);
    y += 13;
    draw_bar(cr, px, y, pw, 5.0, s->disk_pct, 0.0, 0.96, 0.62);
    y += 11;

    /* 4. ACTIVE NETWORK INTERFACES & TRAFFIC */
    draw_section_hdr(cr, lay, fd_hdr, px, y, pw, "NETWORK INTERFACES");
    y += 19;

    if (s->iface_count == 0) {
        draw_text(cr, lay, fd_bold, px, y, pw, 1.0, 0.16, 0.33, 0.95, "NO ACTIVE INTERFACE (OFFLINE)", PANGO_ALIGN_LEFT);
        y += 15;
    } else {
        int show_if = s->iface_count > 5 ? 5 : s->iface_count;
        /* Show physical interfaces first, then VPNs alphabetically */
        int order[MAX_IFACES];
        for (int i = 0; i < s->iface_count; i++) order[i] = i;
        for (int i = 0; i < s->iface_count; i++) {
            for (int j = i + 1; j < s->iface_count; j++) {
                IfaceStat *a = &s->ifaces[order[i]], *b = &s->ifaces[order[j]];
                if ((a->is_vpn && !b->is_vpn) ||
                    (a->is_vpn == b->is_vpn && strcmp(a->name, b->name) > 0)) {
                    int tmp = order[i]; order[i] = order[j]; order[j] = tmp;
                }
            }
        }
        for (int idx = 0; idx < show_if; idx++) {
            IfaceStat *in = &s->ifaces[order[idx]];
            if (in->is_wifi && in->ssid[0]) {
                snprintf(buf, sizeof(buf), "%s  %s (%d%%)", in->name, in->ssid, in->signal_pct);
            } else if (in->is_vpn) {
                snprintf(buf, sizeof(buf), "%s  [VPN]", in->name);
            } else {
                snprintf(buf, sizeof(buf), "%s", in->name);
            }
            draw_text(cr, lay, fd_bold, px, y, pw * 0.62,
                      in->is_vpn ? 0.0 : 0.0, in->is_vpn ? 0.96 : 0.90, in->is_vpn ? 0.62 : 1.0, 0.96,
                      buf, PANGO_ALIGN_LEFT);
            draw_text(cr, lay, fd_body, px, y, pw, 0.85, 0.90, 0.96, 0.95, in->ip, PANGO_ALIGN_RIGHT);
            y += 13;

            char rxr[24], txr[24], rxt[24], txt[24];
            fmt_bytes_rate(in->rx_rate, rxr, sizeof(rxr));
            fmt_bytes_rate(in->tx_rate, txr, sizeof(txr));
            fmt_bytes_total(in->rx_bytes, rxt, sizeof(rxt));
            fmt_bytes_total(in->tx_bytes, txt, sizeof(txt));
            snprintf(buf, sizeof(buf), "▼ %s (%s)", rxr, rxt);
            draw_text(cr, lay, fd_small, px, y, pw * 0.50, 0.0, 0.95, 0.65, 0.95, buf, PANGO_ALIGN_LEFT);
            snprintf(buf, sizeof(buf), "▲ %s (%s)", txr, txt);
            draw_text(cr, lay, fd_small, px, y, pw, 1.0, 0.62, 0.11, 0.95, buf, PANGO_ALIGN_RIGHT);
            y += 13;
        }
    }

    double gw = (pw - 8.0) / 2.0;
    draw_sparkline(cr, px, y, gw, 30, s->rx_hist, 0.0, 0.0, 0.95, 0.65);
    draw_sparkline(cr, px + gw + 8.0, y, gw, 30, s->tx_hist, 0.0, 1.0, 0.62, 0.11);
    y += 36;

    /* 5. BATTERY & POWER */
    if (s->has_bat && y + 40 < hud_y + hud_h) {
        draw_section_hdr(cr, lay, fd_hdr, px, y, pw, "POWER & BATTERY");
        y += 19;
        snprintf(buf, sizeof(buf), "%s  %d%%  (%.1fW)  %s",
                 s->bat_status, s->bat_pct, s->bat_watts, s->bat_eta);
        double br = s->bat_pct <= 20 ? 1.0 : (strcmp(s->bat_status, "Charging") == 0 ? 0.0 : 0.22);
        double bg = s->bat_pct <= 20 ? 0.16 : (strcmp(s->bat_status, "Charging") == 0 ? 0.96 : 0.82);
        double bb = s->bat_pct <= 20 ? 0.33 : (strcmp(s->bat_status, "Charging") == 0 ? 0.62 : 1.0);
        draw_text(cr, lay, fd_body, px, y, pw * 0.78, br, bg, bb, 0.96, buf, PANGO_ALIGN_LEFT);
        snprintf(buf, sizeof(buf), "[%s]", s->power_profile);
        draw_text(cr, lay, fd_small, px, y, pw, 0.58, 0.66, 0.76, 0.92, buf, PANGO_ALIGN_RIGHT);
        y += 13;
        draw_bar(cr, px, y, pw, 5.0, s->bat_pct, br, bg, bb);
        y += 11;
    }

    /* 6. TOP PROCESSES */
    if (y + 115 < hud_y + hud_h) {
        draw_section_hdr(cr, lay, fd_hdr, px, y, pw, "TOP PROCESSES");
        y += 19;
        draw_text(cr, lay, fd_small, px, y, pw, 0.52, 0.62, 0.74, 0.90,
                  "CPU PROCESS              PID    CPU%    MEM%", PANGO_ALIGN_LEFT);
        y += 12;

        static const double pcol[4][3] = {
            {1.00, 0.20, 0.35}, /* Crimson */
            {1.00, 0.58, 0.15}, /* Tactical Amber */
            {0.00, 0.90, 1.00}, /* Cyberpunk Cyan */
            {0.45, 0.65, 0.95}, /* Cobalt Blue */
        };
        int show_cpu = s->top_cpu_count > 4 ? 4 : s->top_cpu_count;
        for (int i = 0; i < show_cpu; i++) {
            ProcStat *pr = &s->top_cpu[i];
            snprintf(buf, sizeof(buf), "%-21.21s %6d  %5.1f%%  %5.1f%%",
                     pr->name, pr->pid, pr->cpu_pct, pr->mem_pct);
            draw_text(cr, lay, fd_small, px, y, pw, pcol[i][0], pcol[i][1], pcol[i][2], 0.95, buf, PANGO_ALIGN_LEFT);
            y += 12;
        }
        y += 4;

        draw_text(cr, lay, fd_small, px, y, pw, 0.52, 0.62, 0.74, 0.90,
                  "MEM PROCESS              PID    MEM%    CPU%", PANGO_ALIGN_LEFT);
        y += 12;
        int show_mem = s->top_mem_count > 3 ? 3 : s->top_mem_count;
        for (int i = 0; i < show_mem && y + 14 < hud_y + hud_h; i++) {
            ProcStat *pr = &s->top_mem[i];
            snprintf(buf, sizeof(buf), "%-21.21s %6d  %5.1f%%  %5.1f%%",
                     pr->name, pr->pid, pr->mem_pct, pr->cpu_pct);
            draw_text(cr, lay, fd_small, px, y, pw, pcol[i][0], pcol[i][1], pcol[i][2], 0.92, buf, PANGO_ALIGN_LEFT);
            y += 12;
        }
        y += 6;
    }

    /* 7. NETSEC // ACTIVE SOCKETS */
    if (y + 65 < hud_y + hud_h) {
        draw_section_hdr(cr, lay, fd_hdr, px, y, pw, "NETSEC // TCP SOCKETS");
        y += 19;
        snprintf(buf, sizeof(buf), "LISTEN: %d    ESTAB: %d    TIME_WAIT: %d",
                 s->tcp_listen_total, s->tcp_estab_total, s->tcp_tw_total);
        draw_text(cr, lay, fd_bold, px, y, pw, 0.0, 0.95, 0.65, 0.95, buf, PANGO_ALIGN_LEFT);
        y += 14;

        if (s->listen_count > 0) {
            char plist[192] = "PORTS: ";
            for (int i = 0; i < s->listen_count; i++) {
                char tmp[16];
                snprintf(tmp, sizeof(tmp), ":%d%s", s->listen_ports[i], (i + 1 < s->listen_count) ? " " : "");
                strncat(plist, tmp, sizeof(plist) - strlen(plist) - 1);
            }
            draw_text(cr, lay, fd_small, px, y, pw, 0.22, 0.74, 0.97, 0.92, plist, PANGO_ALIGN_LEFT);
            y += 14;
        }

        for (int i = 0; i < s->estab_count && y + 14 < hud_y + hud_h; i++) {
            ConnStat *c = &s->estab[i];
            snprintf(buf, sizeof(buf), ":%-5d ──▶  %s:%d", c->local_port, c->remote_addr, c->remote_port);
            draw_text(cr, lay, fd_small, px, y, pw, 0.78, 0.85, 0.92, 0.88, buf, PANGO_ALIGN_LEFT);
            y += 12;
        }
    }

    g_object_unref(lay);
    cairo_restore(cr);
}

/* ---------- Left Panel: Live Root-Tail Log Stream ---------- */
static void render_left_logs(App *app, cairo_t *cr, double W, double H, int scale, double ui_scale) {
    if (!app->visible) return;
    fonts_init();

    cairo_save(cr);
    cairo_scale(cr, scale * ui_scale, scale * ui_scale);

    PangoLayout *lay = pango_cairo_create_layout(cr);
    PangoFontDescription *fd_hdr = g_fd_hdr;
    PangoFontDescription *fd_log = g_fd_log;

    double margin = 14.0;
    double log_x = margin + 4.0;
    double log_w = W - log_x - 24.0;
    char buf[256];
    if (log_w > 220.0) {
        /* Subtle soft dark gradient vignette behind left log stream for effortless readability */
        cairo_pattern_t *lbg = cairo_pattern_create_linear(0, 0, W, 0);
        cairo_pattern_add_color_stop_rgba(lbg, 0.0, 0.025, 0.035, 0.055, 0.58);
        cairo_pattern_add_color_stop_rgba(lbg, 0.85, 0.025, 0.035, 0.055, 0.28);
        cairo_pattern_add_color_stop_rgba(lbg, 1.0, 0.025, 0.035, 0.055, 0.0);
        cairo_set_source(cr, lbg);
        cairo_rectangle(cr, 0, 0, W, H);
        cairo_fill(cr);
        cairo_pattern_destroy(lbg);

        /* Header tag at top-left */
        static const char *mode_names[3] = { "ALL", "SEC/AUTH/KERN", "WARN/ERR" };
        double lh_y = margin + 4.0;
        /* Live emerald status dot */
        cairo_set_source_rgba(cr, 0.0, 1.0, 0.62, 0.90);
        cairo_arc(cr, log_x + 5, lh_y + 6, 3.5, 0, 2 * M_PI);
        cairo_fill(cr);

        snprintf(buf, sizeof(buf), "LIVE LOG TAIL  //  journald · syslog · auth · kern   [MODE: %s]",
                 mode_names[app->logs.filter_mode % 3]);
        draw_text(cr, lay, fd_hdr, log_x + 15, lh_y, log_w - 20, 0.0, 0.90, 1.0, 0.78, buf, PANGO_ALIGN_LEFT);

        /* Collect matching entries (most recent last) */
        int idx_list[LOG_RING_SIZE];
        int match_n = 0;
        int start = (app->logs.head - app->logs.count + LOG_RING_SIZE) % LOG_RING_SIZE;
        for (int i = 0; i < app->logs.count; i++) {
            int idx = (start + i) % LOG_RING_SIZE;
            const LogEntry *e = &app->logs.entries[idx];
            if (app->logs.filter_mode == 1 && !e->is_sec) continue;
            if (app->logs.filter_mode == 2 && !e->is_err) continue;
            idx_list[match_n++] = idx;
        }

        double line_h = 14.5;
        double top_y = lh_y + 22.0;
        double bot_y = H - margin - 6.0;
        int max_lines = (int)((bot_y - top_y) / line_h);
        if (max_lines < 1) max_lines = 1;

        int draw_n = match_n < max_lines ? match_n : max_lines;
        int first_i = match_n - draw_n;

        /* Render bottom-aligned so newest events sit cleanly above the bottom panel */
        double cur_y = bot_y - draw_n * line_h;
        for (int i = 0; i < draw_n; i++) {
            const LogEntry *e = &app->logs.entries[idx_list[first_i + i]];
            /* Smooth top fade-in for root-tail cyber look */
            double frac = draw_n > 1 ? (double)i / (double)(draw_n - 1) : 1.0;
            double alpha = 0.22 + 0.72 * pow(frac, 0.65);

            /* Timestamp */
            draw_text(cr, lay, fd_log, log_x, cur_y, 60, 0.45, 0.55, 0.68, alpha * 0.85, e->ts, PANGO_ALIGN_LEFT);

            /* Unit badge color */
            double ur = 0.22, ug = 0.74, ub = 0.97;
            if (e->severity == 2)      { ur = 1.00; ug = 0.18; ub = 0.35; } /* error */
            else if (e->severity == 3) { ur = 1.00; ug = 0.30; ub = 0.45; } /* auth/sec */
            else if (e->severity == 1) { ur = 1.00; ug = 0.65; ub = 0.12; } /* warn */
            else if (e->severity == 4) { ur = 1.00; ug = 0.72; ub = 0.20; } /* kernel */
            else if (e->severity == 5) { ur = 0.00; ug = 0.95; ub = 0.62; } /* net/docker */

            char utag[44];
            snprintf(utag, sizeof(utag), "%-15.15s", e->unit);
            draw_text(cr, lay, fd_log, log_x + 60, cur_y, 108, ur, ug, ub, alpha, utag, PANGO_ALIGN_LEFT);

            /* Message color */
            double mr = 0.76, mg = 0.83, mb = 0.90;
            if (e->severity == 2)      { mr = 1.00; mg = 0.48; mb = 0.56; }
            else if (e->severity == 1) { mr = 1.00; mg = 0.80; mb = 0.42; }
            draw_text(cr, lay, fd_log, log_x + 172, cur_y, log_w - 176, mr, mg, mb, alpha * 0.94, e->msg, PANGO_ALIGN_LEFT);

            cur_y += line_h;
        }
    }

    g_object_unref(lay);
    cairo_restore(cr);
}

/* ---------- Wayland SHM buffer management ---------- */
static void buffer_release(void *data, struct wl_buffer *buf) {
    LayerPane *pane = data;
    for (int i = 0; i < 2; i++) {
        if (pane->buffers[i] == buf) pane->buf_busy[i] = false;
    }
}

static const struct wl_buffer_listener buffer_listener = {
    .release = buffer_release,
};

static void destroy_slot(LayerPane *pane, int slot) {
    if (pane->buffers[slot]) { wl_buffer_destroy(pane->buffers[slot]); pane->buffers[slot] = NULL; }
    if (pane->shm_data[slot]) { munmap(pane->shm_data[slot], pane->shm_size[slot]); pane->shm_data[slot] = NULL; }
    pane->shm_size[slot] = 0;
    pane->buf_w[slot] = 0;
    pane->buf_h[slot] = 0;
    pane->buf_busy[slot] = false;
}

static int ensure_buffer(App *app, LayerPane *pane, int bw, int bh) {
    int slot = !pane->buf_busy[0] ? 0 : (!pane->buf_busy[1] ? 1 : -1);
    if (slot < 0) return -1;

    if (pane->buffers[slot] && pane->buf_w[slot] == bw && pane->buf_h[slot] == bh)
        return slot;

    destroy_slot(pane, slot);

    int stride = bw * 4;
    size_t size = (size_t)stride * (size_t)bh;
    int fd = memfd_create("cyberpunk-hud-shm", MFD_CLOEXEC);
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)size) < 0) { close(fd); return -1; }

    void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) { close(fd); return -1; }

    struct wl_shm_pool *pool = wl_shm_create_pool(app->shm, fd, (int32_t)size);
    struct wl_buffer *buf = wl_shm_pool_create_buffer(pool, 0, bw, bh, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);

    wl_buffer_add_listener(buf, &buffer_listener, pane);
    pane->buffers[slot] = buf;
    pane->shm_data[slot] = data;
    pane->shm_size[slot] = size;
    pane->buf_w[slot] = bw;
    pane->buf_h[slot] = bh;
    return slot;
}

static void draw_pane(App *app, LayerPane *pane) {
    if (!pane->configured || pane->width <= 0 || pane->height <= 0 || !pane->surface)
        return;

    OutputState *out = pane->owner;
    int scale = out->scale > 0 ? out->scale : 1;
    double ui_scale = calc_ui_scale(out);

    if (!app->visible) {
        /* Detach buffer so compositor does zero blending while hidden */
        wl_surface_attach(pane->surface, NULL, 0, 0);
        wl_surface_commit(pane->surface);
        pane->dirty = false;
        return;
    }

    int bw = pane->width * scale;
    int bh = pane->height * scale;
    int slot = ensure_buffer(app, pane, bw, bh);
    if (slot < 0) return;

    memset(pane->shm_data[slot], 0, pane->shm_size[slot]);
    cairo_surface_t *cs = cairo_image_surface_create_for_data(
        pane->shm_data[slot], CAIRO_FORMAT_ARGB32, bw, bh, bw * 4);
    cairo_t *cr = cairo_create(cs);
    double W = pane->width / ui_scale;
    double H = pane->height / ui_scale;
    if (pane->is_log)
        render_left_logs(app, cr, W, H, scale, ui_scale);
    else
        render_right_hud(app, cr, W, H, scale, ui_scale);
    cairo_destroy(cr);
    cairo_surface_flush(cs);
    cairo_surface_destroy(cs);

    pane->buf_busy[slot] = true;
    wl_surface_set_buffer_scale(pane->surface, scale);
    wl_surface_attach(pane->surface, pane->buffers[slot], 0, 0);
    wl_surface_damage_buffer(pane->surface, 0, 0, bw, bh);
    wl_surface_commit(pane->surface);
    pane->dirty = false;
}

/* ---------- Layer surface & Output listeners ---------- */
static void layer_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                            uint32_t serial, uint32_t w, uint32_t h) {
    LayerPane *pane = data;
    pane->width = (int32_t)w;
    pane->height = (int32_t)h;
    pane->configured = true;
    pane->dirty = true;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    (void)ls;
    LayerPane *pane = data;
    pane->configured = false;
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
    .configure = layer_configure,
    .closed = layer_closed,
};

static void destroy_pane(LayerPane *pane) {
    destroy_slot(pane, 0);
    destroy_slot(pane, 1);
    if (pane->layer_surface) { zwlr_layer_surface_v1_destroy(pane->layer_surface); pane->layer_surface = NULL; }
    if (pane->surface) { wl_surface_destroy(pane->surface); pane->surface = NULL; }
    pane->configured = false;
    pane->dirty = false;
}

static void create_pane(App *app, OutputState *out, LayerPane *pane, bool is_log, uint32_t anchor, uint32_t width, const char *ns) {
    pane->owner = out;
    pane->is_log = is_log;
    pane->surface = wl_compositor_create_surface(app->compositor);
    struct wl_region *empty = wl_compositor_create_region(app->compositor);
    wl_surface_set_input_region(pane->surface, empty);
    wl_region_destroy(empty);

    pane->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
        app->layer_shell, pane->surface, out->wl_output,
        ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM, ns);
    zwlr_layer_surface_v1_set_anchor(pane->layer_surface, anchor);
    zwlr_layer_surface_v1_set_size(pane->layer_surface, width, 0);
    zwlr_layer_surface_v1_set_exclusive_zone(pane->layer_surface, 0);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        pane->layer_surface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    zwlr_layer_surface_v1_add_listener(pane->layer_surface, &layer_listener, pane);
    wl_surface_commit(pane->surface);
}

static void setup_output_panes(App *app, OutputState *out) {
    if (!app->compositor || !app->layer_shell) return;
    double ui_scale = calc_ui_scale(out);
    int lw = (out->mode_w > 0 && out->scale > 0) ? (out->mode_w / out->scale) : 1440;
    uint32_t hud_w = (uint32_t)(402.0 * ui_scale);
    if (hud_w > (uint32_t)(lw * 0.44)) hud_w = (uint32_t)(lw * 0.44);
    uint32_t log_w = (uint32_t)(lw * 0.52);
    if (log_w + hud_w + 24 > (uint32_t)lw) {
        log_w = lw > (int)(hud_w + 48) ? (uint32_t)(lw - hud_w - 48) : 320;
    }

    if (out->panes_created) {
        if (out->hud.layer_surface) {
            zwlr_layer_surface_v1_set_size(out->hud.layer_surface, hud_w, 0);
            wl_surface_commit(out->hud.surface);
            out->hud.dirty = true;
        }
        if (out->log.layer_surface) {
            zwlr_layer_surface_v1_set_size(out->log.layer_surface, log_w, 0);
            wl_surface_commit(out->log.surface);
            out->log.dirty = true;
        }
        return;
    }

    create_pane(app, out, &out->hud, false,
                ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM,
                hud_w, "cyberpunk-hud-right");
    create_pane(app, out, &out->log, true,
                ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM,
                log_w, "cyberpunk-hud-logs");
    out->panes_created = true;
}

static void destroy_output_state(OutputState *out) {
    destroy_pane(&out->hud);
    destroy_pane(&out->log);
    if (out->wl_output) { wl_output_destroy(out->wl_output); out->wl_output = NULL; }
    memset(out, 0, sizeof(*out));
}

static void output_geometry(void *d, struct wl_output *o, int32_t x, int32_t y,
                            int32_t pw, int32_t ph, int32_t sub,
                            const char *make, const char *model, int32_t tr) {
    (void)d; (void)o; (void)x; (void)y; (void)pw; (void)ph;
    (void)sub; (void)make; (void)model; (void)tr;
}
static void output_mode(void *d, struct wl_output *o, uint32_t flags,
                        int32_t w, int32_t h, int32_t ref) {
    (void)o; (void)ref;
    OutputState *out = d;
    if (flags & WL_OUTPUT_MODE_CURRENT) {
        out->mode_w = w;
        out->mode_h = h;
    }
}
static void output_done(void *d, struct wl_output *o) {
    (void)o;
    OutputState *out = d;
    out->hud.dirty = true;
    out->log.dirty = true;
}
static void output_scale(void *d, struct wl_output *o, int32_t factor) {
    (void)o;
    OutputState *out = d;
    if (factor > 0 && out->scale != factor) {
        out->scale = factor;
        out->hud.dirty = true;
        out->log.dirty = true;
    }
}

static const struct wl_output_listener output_listener = {
    .geometry = output_geometry,
    .mode = output_mode,
    .done = output_done,
    .scale = output_scale,
};

/* ---------- Registry ---------- */
static void reg_global(void *data, struct wl_registry *reg,
                       uint32_t name, const char *iface, uint32_t ver) {
    App *app = data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        app->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, ver < 4 ? ver : 4);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        app->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        app->layer_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, ver < 4 ? ver : 4);
    } else if (strcmp(iface, wl_output_interface.name) == 0 && app->output_count < MAX_OUTPUTS) {
        OutputState *out = &app->outputs[app->output_count++];
        memset(out, 0, sizeof(*out));
        out->wl_name = name;
        out->scale = 1;
        out->wl_output = wl_registry_bind(reg, name, &wl_output_interface, ver < 3 ? ver : 3);
        wl_output_add_listener(out->wl_output, &output_listener, out);
    }
}

static void reg_global_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)reg;
    App *app = data;
    for (int i = 0; i < app->output_count; i++) {
        if (app->outputs[i].wl_name == name) {
            destroy_output_state(&app->outputs[i]);
            for (int j = i; j < app->output_count - 1; j++)
                app->outputs[j] = app->outputs[j + 1];
            app->output_count--;
            break;
        }
    }
}

static const struct wl_registry_listener reg_listener = {
    .global = reg_global,
    .global_remove = reg_global_remove,
};

/* ---------- Main ---------- */
int main(int argc, char **argv) {
    signal(SIGINT, on_term);
    signal(SIGTERM, on_term);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGUSR1, on_usr1);
    signal(SIGUSR2, on_usr2);

    App app;
    memset(&app, 0, sizeof(app));
    app.visible = true;

    if (argc == 3 && strcmp(argv[1], "--preview") == 0) {
        stats_init(&app.stats);
        log_tail_start(&app.logs);
        stats_update(&app.stats, true);
        usleep(250000);
        stats_update(&app.stats, true);
        log_tail_read(&app.logs);

        int pw = 1440, ph = 872;
        cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
        cairo_t *cr = cairo_create(cs);
        const char *home = getenv("HOME");
        if (home) {
            char wp[256];
            snprintf(wp, sizeof(wp), "%s/.config/sway/wallpaper.png", home);
            cairo_surface_t *bg = cairo_image_surface_create_from_png(wp);
            if (cairo_surface_status(bg) == CAIRO_STATUS_SUCCESS) {
                cairo_save(cr);
                cairo_scale(cr, (double)pw / cairo_image_surface_get_width(bg),
                                (double)ph / cairo_image_surface_get_height(bg));
                cairo_set_source_surface(cr, bg, 0, 0);
                cairo_paint(cr);
                cairo_restore(cr);
            }
            cairo_surface_destroy(bg);
        }
        render_left_logs(&app, cr, 760, ph, 1, 1.0);
        cairo_save(cr);
        cairo_translate(cr, pw - 402, 0);
        render_right_hud(&app, cr, 402, ph, 1, 1.0);
        cairo_restore(cr);
        cairo_destroy(cr);
        cairo_surface_write_to_png(cs, argv[2]);
        cairo_surface_destroy(cs);
        fonts_free();
        log_tail_stop(&app.logs);
        return 0;
    }

    app.display = wl_display_connect(NULL);
    if (!app.display) {
        fprintf(stderr, "cyberpunk-hud: failed to connect to Wayland display\n");
        return 1;
    }

    app.registry = wl_display_get_registry(app.display);
    wl_registry_add_listener(app.registry, &reg_listener, &app);
    wl_display_roundtrip(app.display);
    /* Second roundtrip ensures wl_output mode/scale events arrive before sizing panes */
    wl_display_roundtrip(app.display);

    if (!app.compositor || !app.shm || !app.layer_shell) {
        fprintf(stderr, "cyberpunk-hud: missing required Wayland globals (compositor/shm/wlr-layer-shell)\n");
        return 1;
    }

    for (int i = 0; i < app.output_count; i++) {
        setup_output_panes(&app, &app.outputs[i]);
    }
    wl_display_roundtrip(app.display);

    stats_init(&app.stats);
    log_tail_start(&app.logs);
    stats_update(&app.stats, true);
    usleep(120000);
    stats_update(&app.stats, true);
    log_tail_read(&app.logs);

    int wl_fd = wl_display_get_fd(app.display);
    double last_stats = now_mono();
    double last_log_draw = 0.0;
    bool hud_dirty = true;
    bool log_dirty = true;
    const double STATS_INTERVAL = 3.0;

    while (g_running) {
        if (g_toggle_vis) {
            g_toggle_vis = 0;
            app.visible = !app.visible;
            hud_dirty = true;
            log_dirty = true;
            if (app.visible) {
                stats_update(&app.stats, true);
                last_stats = now_mono();
            }
        }
        if (g_cycle_filter) {
            g_cycle_filter = 0;
            app.logs.filter_mode = (app.logs.filter_mode + 1) % 3;
            log_dirty = true;
        }

        /* Ensure any hotplugged outputs have panes created */
        for (int i = 0; i < app.output_count; i++) {
            if (!app.outputs[i].panes_created && app.outputs[i].mode_w > 0) {
                setup_output_panes(&app, &app.outputs[i]);
            }
        }

        double now = now_mono();
        if (app.visible && now - last_stats >= STATS_INTERVAL) {
            stats_update(&app.stats, false);
            last_stats = now;
            hud_dirty = true;
        }

        if (hud_dirty) {
            for (int i = 0; i < app.output_count; i++)
                app.outputs[i].hud.dirty = true;
            hud_dirty = false;
        }
        if (log_dirty) {
            for (int i = 0; i < app.output_count; i++)
                app.outputs[i].log.dirty = true;
            log_dirty = false;
        }

        for (int i = 0; i < app.output_count; i++) {
            if (app.outputs[i].hud.dirty && app.outputs[i].hud.configured)
                draw_pane(&app, &app.outputs[i].hud);
            if (app.outputs[i].log.dirty && app.outputs[i].log.configured)
                draw_pane(&app, &app.outputs[i].log);
        }

        while (wl_display_prepare_read(app.display) != 0) {
            wl_display_dispatch_pending(app.display);
        }
        if (wl_display_flush(app.display) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(app.display);
            break;
        }

        struct pollfd fds[2];
        fds[0].fd = wl_fd;
        fds[0].events = POLLIN;
        int nfds = 1;
        if (app.logs.fd >= 0) {
            fds[1].fd = app.logs.fd;
            fds[1].events = POLLIN;
            nfds = 2;
        }

        int timeout_ms = 1000;
        if (app.visible) {
            timeout_ms = (int)((last_stats + STATS_INTERVAL - now_mono()) * 1000.0);
            if (timeout_ms < 50) timeout_ms = 50;
            if (timeout_ms > 1000) timeout_ms = 1000;
        }

        int ret = poll(fds, nfds, timeout_ms);
        if (ret > 0 && (fds[0].revents & POLLIN)) {
            wl_display_read_events(app.display);
            wl_display_dispatch_pending(app.display);
        } else {
            wl_display_cancel_read(app.display);
        }

        if (ret > 0 && nfds == 2 && (fds[1].revents & POLLIN)) {
            if (log_tail_read(&app.logs) && app.visible) {
                double t2 = now_mono();
                if (t2 - last_log_draw >= 0.75) {
                    log_dirty = true;
                    last_log_draw = t2;
                }
            }
        }
    }

    fonts_free();
    log_tail_stop(&app.logs);
    for (int i = 0; i < app.output_count; i++) {
        destroy_output_state(&app.outputs[i]);
    }
    if (app.layer_shell) zwlr_layer_shell_v1_destroy(app.layer_shell);
    if (app.shm) wl_shm_destroy(app.shm);
    if (app.compositor) wl_compositor_destroy(app.compositor);
    if (app.registry) wl_registry_destroy(app.registry);
    wl_display_disconnect(app.display);
    return 0;
}
