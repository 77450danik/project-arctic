/* arctic-init: PID 1 of the Arctic host.
 *
 * Starts the hardware side (udevd), prepares the NT world (registry from C:,
 * dosdevices without Z:) and runs it as the single user "nt": wineserver as the
 * NT executive, wineboot, which brings up services.exe, then wininit.exe, which
 * brings up the session.
 *
 * Output of every NT process goes to C:\Windows\Logs\Arctic\nt.log; own
 * messages go to host.log, the kernel log and, in development builds, the
 * serial console. */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <grp.h>
#include <limits.h>
#include <net/if.h>
#include <sched.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <linux/fiemap.h>
#include <linux/genetlink.h>
#include <linux/netlink.h>
#include <linux/nl80211.h>
#include <linux/fs.h>
#include <linux/suspend_ioctls.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <sys/klog.h>
#include <linux/rtc.h>
#include <netdb.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#ifndef PR_SET_MEMORY_MERGE
#define PR_SET_MEMORY_MERGE 67 /* Linux 6.4 */
#endif
#include <sys/reboot.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/swap.h>
#include <sys/xattr.h>
#include <sys/sysinfo.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <termios.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "bootanim.h"
#include "gate.h"
#include "hang.h"
#include "hiberfil.h"
#include "lxss-binds.h"
#include "stop.h"
#include "tuning.h"

#define NT_USER "nt"
#define PREFIX "/run/nt"
#define C_DRIVE "/mnt/c"
#define REG_DIR C_DRIVE "/Windows/System32/config"
#define NVIDIA_CACHE C_DRIVE "/Users/User/AppData/Local/NVIDIA" /* the drivers' shaders, see nt_env */
#define MESA_CACHE C_DRIVE "/Users/User/AppData/Local/Mesa"
#define HARDWARE_SETTLED "/run/arctic/hardware-settled" /* udevadm settle and the sound are done */
/* the sound card Bluetooth headphones play from: a loopback whose capture
 * side winebth.sys reads and sends on (docs/bluetooth.md) */
#define BLUETOOTH_CARD_ID "Bluetooth"
#define HOST_STATE REG_DIR "/Host" /* what the host itself keeps, on a C: that keeps what is written */
#define LOG_DIR C_DRIVE "/Windows/Logs/Arctic"
#define WAYLAND_SOCKET "arctic-0" /* served by dwmcore.dll */
#define FONT "/usr/share/arctic/bsod.font"
#define VOLUMES_DIR "/run/arctic/volumes" /* written by arctic-volume */
#define EJECT_DIR "/run/arctic/eject"     /* requests from mountmgr.sys */
#define POWER_DIR "/run/arctic/power"     /* sleep, hibernation, Wi-Fi requests from powrprof.dll */
#define TIME_DIR "/run/arctic/time"       /* requests of the Date and Time page (timedate.cpl) */

static int console = -1, kmsg = -1, hostlog = -1, ntlog = -1;
static int dev_mode, anim = -1, stopped; /* anim: the boot screen's commands (bootanim.h) */
static pid_t anim_pid;
static int c_on_disk; /* C: is a partition that keeps what is written (ARCTIC_C=disk or stick, initrd) */
static int c_installed; /* ARCTIC_C=disk: on an internal disk, where it can sleep (docs/hibernation.md) */
static double desktop_at; /* the boot screen ends then, a little after the desktop is there */
static int fast_startup(int restart);
static uid_t nt_uid;
static gid_t nt_gid;
static pid_t udevd_pid, wineserver_pid, wininit_pid, shell_pid, lxss_pid, smb_pid, smbd_pid;

/* NT's executive in the kernel (kernel/drivers/ntos, docs/ntos.md): started
 * with nt_boot in place of wineserver (ntexec), which stays for a kernel
 * without it, an executive that could not start, and arctic.ntos=0 */
#define __NR_nt_boot 0x0f04
#define __NR_nt_admin 0x0f05
#define NT_ADMIN_FLUSH_REGISTRY 1
#define NT_ADMIN_SHUTDOWN 4
#define NT_ADMIN_LOCK_STATS 5
#ifndef NT_PROTOCOL
#define NT_PROTOCOL 0 /* ci/build-rootfs.sh gives it: 0 is refused (EPROTO), wineserver serves */
#endif
struct nt_boot {
    uint64_t config_dir;
    uint64_t environ;
    uint32_t environ_size;
    uint32_t uid, gid;
    uint32_t protocol;
};
static int ntos_on;
static char cmdline_buf[4096]; /* the kernel's command line (read_cmdline) */

static double uptime(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void say(const char *fmt, ...)
{
    char msg[1024], line[1100];
    va_list ap;
    int n;

    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    n = snprintf(line, sizeof(line), "<5>arctic-init: %s", msg);
    if (kmsg >= 0)
        write(kmsg, line, (size_t)n);
    n = snprintf(line, sizeof(line), "[%8.3f] %s\n", uptime(), msg);
    if (hostlog >= 0)
        write(hostlog, line, (size_t)n);
    if (console >= 0 && dev_mode)
        write(console, line, (size_t)n);
}

/* Lines the smoke test looks for: always on the console */
static void announce(const char *fmt, ...)
{
    char msg[1024], line[1100];
    va_list ap;
    int n;

    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    n = snprintf(line, sizeof(line), "ARCTIC: %s\n", msg);
    if (console >= 0)
        write(console, line, (size_t)n);
    if (hostlog >= 0)
        write(hostlog, line, (size_t)n);
    if (kmsg >= 0) {
        n = snprintf(line, sizeof(line), "<5>ARCTIC: %s", msg);
        write(kmsg, line, (size_t)n);
    }
}

/* A dead NT world is a stop screen, as in Windows. Development builds keep
 * running afterwards so the serial shell stays usable. */
static void nt_stop(const char *code, const char *what)
{
    if (stopped)
        return;
    stopped = 1;
    announce("STOP %s (%s)", code, what);
    bootanim_kill(&anim, &anim_pid); /* the stop screen needs the display */
    stop_screen(-1, FONT, code, what, dev_mode);
}

static char winedebug[256] = "NTDEBUG=fixme-all"; /* arctic.winedebug= on the kernel command line */
/* set_clock: the system's time zone, for the log; programs take it from
 * /etc/localtime, which follows a change (apply_zone) */
static char tz_env[128] = "ARCTIC_TIME_ZONE=Europe/Kyiv";
static char dev_program[128];                        /* arctic.run= */
/* C: on a stick: writes go to it in the background, nobody waits for it
 * (docs/persistence.md, "Повільна флешка"). A flush returns at once (Wine
 * 0058) and the registry is saved every 4 minutes (0057), in a child. */
static char lazy_flush[] = "NT_LAZY_FLUSH=0";
static char dll_overrides[64] = "NTDLLOVERRIDES="; /* for wineboot: no Mono or Gecko installers */
static char save_period[] = "NT_REGISTRY_SAVE_PERIOD=30 ";
/* The NT fast paths (Wine 0139, 0140), on unless the kernel command line
 * says arctic.fastcall=0 / arctic.regcache=0: small requests through shared
 * memory, registry reads from a process's copy of the key */
static char fastcall_env[] = "NT_FASTCALL=1";
static char regcache_env[] = "NT_REGCACHE=1";
/* USER in the kernel (win32k, Wine 0144, docs/win32k.md), on unless
 * arctic.win32k=0: then wineserver keeps it, as before */
static char win32k_env[] = "NT_WIN32K=1";

static char *const nt_env[] = {
    "NTPREFIX=" PREFIX,
    "HOME=" PREFIX "/home",
    "USER=User",
    "LOGNAME=User",
    "LANG=uk_UA.UTF-8",
    tz_env,
    "PATH=/usr/bin",
    /* games see an NVIDIA card as one (NVAPI, DLSS), not as the AMD card
     * DXVK would otherwise make of it */
    "DXVK_ENABLE_NVAPI=1",
    /* The drivers' compiled shaders stay on C: from one start to the next, as
     * Windows keeps them in LocalAppData (NVIDIA\DXCache, GLCache). In HOME,
     * on the tmpfs, they went at every restart: each game began as at its
     * first start, its pipelines unoptimized and compiled anew while it ran
     * (CS2: the GTX 1050 busy all the time at 40 frames/s, 100 on Windows). */
    "__GL_SHADER_DISK_CACHE_PATH=" NVIDIA_CACHE,
    "__GL_SHADER_DISK_CACHE_SIZE=4294967296",
    "MESA_SHADER_CACHE_DIR=" MESA_CACHE,
    "MESA_SHADER_CACHE_MAX_SIZE=4G",
    /* the settings the Games panel gives every game: the frame limit
     * (docs/games.md); DXVK reads the file when a game starts, if it is there */
    "DXVK_CONFIG_FILE=C:\\ProgramData\\Arctic\\dxvk.conf",
    winedebug,
    lazy_flush,
    save_period,
    dll_overrides,
    fastcall_env,
    regcache_env,
    win32k_env,
    /* images Wine cannot map from their file, shared by every process (Wine 0059) */
    "NT_IMAGE_CACHE=" PREFIX "/imagecache",
    "XDG_RUNTIME_DIR=" PREFIX "/xdg",
    "WAYLAND_DISPLAY=" WAYLAND_SOCKET,
    NULL,
};
static char *const host_env[] = {"PATH=/usr/bin", "LANG=C.UTF-8", tz_env, NULL};

static pid_t spawn(char *const argv[], int as_nt, int out);
static int write_sysfs(const char *path, const char *value);

/* Networking. Wired interfaces get an address by DHCP as they come, the way
 * Windows sets up an Ethernet port by itself: one busybox udhcpc each,
 * started again if it ends. Wi-Fi belongs to iwd, which the Windows side
 * (wlanapi.dll) tells what to join over the system bus. */
static pid_t dbus_pid, iwd_pid;
static struct {
    char name[32];
    pid_t pid;
    int manual; /* its IPv4 is set by hand, or the connection is off: no DHCP */
    char repair[32]; /* the last "Діагностика" of its status: DHCP once more */
} wired[8];

static int run(char *const argv[], int as_nt, int out, int timeout_s);
static char computer_name[64];
static int is_wired(const char *name);

/* The TCP/IP settings of an interface, as the Windows side keeps them for an
 * adapter (netcenter.dll: the properties of a connection, of IPv4 and of
 * IPv6): one file each, NETCFG_DIR/<interface>.conf, lines of key=value.
 * Windows applies an adapter's settings at once; here they apply as the file
 * changes. A wired port without a file gets everything by DHCP and SLAAC;
 * Wi-Fi's addresses are iwd's (netcenter.dll writes them into its network
 * files), but the name servers and IPv6 are set here for it too. */
#define NETCFG_DIR "/run/arctic/network"
static int netcfg_watch = -1;

struct netcfg {
    int enabled;              /* enabled=0: the connection is turned off */
    int static4;              /* ipv4=static */
    int ipv4_off;             /* ipv4=off: the protocol unticked */
    int ipv6;                 /* ipv6=auto 0, static 1, off 2 */
    char addr4[4][48], gw4[48], addr6[4][80], gw6[80];
    char repair[32];
    int n4, n6;
    /* Windows' alternate configuration: what the adapter takes when DHCP
     * gives it nothing. alt_addr empty: an automatic private address */
    char alt_addr[48], alt_gw[48], alt_dns[100];
};

static void netcfg_read(const char *ifname, struct netcfg *cfg)
{
    char path[PATH_MAX], line[512];
    FILE *f;

    memset(cfg, 0, sizeof(*cfg));
    cfg->enabled = 1;
    snprintf(path, sizeof(path), NETCFG_DIR "/%s.conf", ifname);
    if (!(f = fopen(path, "re")))
        return;
    while (fgets(line, sizeof(line), f)) {
        char *value = strchr(line, '='), *end;

        if (!value || line[0] == '#')
            continue;
        *value++ = 0;
        if ((end = strpbrk(value, "\r\n")))
            *end = 0;
        /* an address is digits, dots, colons, a slash: nothing to hand a shell */
        if (!strcmp(line, "alternate")) {
            /* "user ADDRESS MASK GATEWAY DNS1 DNS2" with "-" for none, or "apipa ..." */
            char mode[16] = "", ip[48] = "", mask[48] = "", gw[48] = "", dns1[48] = "", dns2[48] = "";
            struct in_addr a, m;

            sscanf(value, "%15s %47s %47s %47s %47s %47s", mode, ip, mask, gw, dns1, dns2);
            if (!strcmp(mode, "user") && inet_pton(AF_INET, ip, &a) == 1) {
                int prefix = inet_pton(AF_INET, mask, &m) == 1 ? __builtin_popcount(m.s_addr) : 24;
                snprintf(cfg->alt_addr, sizeof(cfg->alt_addr), "%s/%d", ip, prefix);
                if (inet_pton(AF_INET, gw, &a) == 1)
                    snprintf(cfg->alt_gw, sizeof(cfg->alt_gw), "%s", gw);
                if (inet_pton(AF_INET, dns1, &a) == 1)
                    snprintf(cfg->alt_dns, sizeof(cfg->alt_dns), "%s", dns1);
                if (inet_pton(AF_INET, dns2, &a) == 1)
                    snprintf(cfg->alt_dns + strlen(cfg->alt_dns), sizeof(cfg->alt_dns) - strlen(cfg->alt_dns),
                             " %s", dns2);
            }
            continue;
        }
        if (strspn(value, "0123456789abcdefABCDEF.:/ ") != strlen(value) && strcmp(line, "ipv4") &&
            strcmp(line, "ipv6"))
            continue;
        if (!strcmp(line, "enabled"))
            cfg->enabled = atoi(value) != 0;
        else if (!strcmp(line, "ipv4"))
            cfg->static4 = !strcmp(value, "static"), cfg->ipv4_off = !strcmp(value, "off");
        else if (!strcmp(line, "ipv6"))
            cfg->ipv6 = !strcmp(value, "static") ? 1 : !strcmp(value, "off") ? 2 : 0;
        else if (!strcmp(line, "address") && cfg->n4 < 4 && *value)
            snprintf(cfg->addr4[cfg->n4++], sizeof(cfg->addr4[0]), "%s", value);
        else if (!strcmp(line, "gateway"))
            snprintf(cfg->gw4, sizeof(cfg->gw4), "%s", value);
        else if (!strcmp(line, "address6") && cfg->n6 < 4 && *value)
            snprintf(cfg->addr6[cfg->n6++], sizeof(cfg->addr6[0]), "%s", value);
        else if (!strcmp(line, "gateway6"))
            snprintf(cfg->gw6, sizeof(cfg->gw6), "%s", value);
        else if (!strcmp(line, "repair"))
            snprintf(cfg->repair, sizeof(cfg->repair), "%s", value);
    }
    fclose(f);
}

static void ip_cmd(const char *a, const char *b, const char *c, const char *d, const char *e, const char *f,
                   const char *g, const char *h, const char *i)
{
    char *argv[] = {"/usr/bin/busybox", "ip", (char *)a, (char *)b, (char *)c, (char *)d, (char *)e,
                    (char *)f, (char *)g, (char *)h, (char *)i, NULL};
    run(argv, 0, hostlog, 10);
}

static void set_ipv6_sysctl(const char *ifname, const char *name, const char *value)
{
    char path[PATH_MAX];

    snprintf(path, sizeof(path), "/proc/sys/net/ipv6/conf/%s/%s", ifname, name);
    write_sysfs(path, value);
}

/* IPv6 of any interface: on with SLAAC, by hand, or off. Done again only when
 * those settings change: it drops the interface's IPv6 for a moment */
static struct {
    char name[32];
    struct netcfg cfg;
} ipv6_applied[16];

static int ipv6_same(const struct netcfg *a, const struct netcfg *b)
{
    return a->enabled == b->enabled && a->ipv6 == b->ipv6 && a->n6 == b->n6 &&
           !memcmp(a->addr6, b->addr6, sizeof(a->addr6)) && !strcmp(a->gw6, b->gw6);
}

static void netcfg_apply_ipv6(const char *ifname, const struct netcfg *cfg)
{
    int slot = -1, i;

    for (i = 0; i < (int)(sizeof(ipv6_applied) / sizeof(ipv6_applied[0])); i++) {
        if (!strcmp(ipv6_applied[i].name, ifname)) {
            slot = i;
            break;
        }
        if (slot < 0 && !ipv6_applied[i].name[0])
            slot = i;
    }
    if (slot >= 0 && !strcmp(ipv6_applied[slot].name, ifname) && ipv6_same(&ipv6_applied[slot].cfg, cfg))
        return;
    /* nothing set by hand, never changed: SLAAC as the kernel does it already */
    if (slot >= 0 && !ipv6_applied[slot].name[0] && cfg->enabled && !cfg->ipv6) {
        snprintf(ipv6_applied[slot].name, sizeof(ipv6_applied[slot].name), "%s", ifname);
        ipv6_applied[slot].cfg = *cfg;
        return;
    }
    if (slot >= 0) {
        snprintf(ipv6_applied[slot].name, sizeof(ipv6_applied[slot].name), "%s", ifname);
        ipv6_applied[slot].cfg = *cfg;
    }

    /* off and on again: addresses set by hand go, SLAAC asks the routers at once */
    set_ipv6_sysctl(ifname, "disable_ipv6", "1");
    if (cfg->ipv6 == 2 || !cfg->enabled)
        return;
    set_ipv6_sysctl(ifname, "accept_ra", cfg->ipv6 == 1 && cfg->gw6[0] ? "0" : "1");
    set_ipv6_sysctl(ifname, "autoconf", cfg->ipv6 == 1 ? "0" : "1");
    set_ipv6_sysctl(ifname, "disable_ipv6", "0");
    if (cfg->ipv6 == 1) {
        for (i = 0; i < cfg->n6; i++)
            ip_cmd("-6", "addr", "add", cfg->addr6[i], "dev", ifname, NULL, NULL, NULL);
        if (cfg->gw6[0])
            ip_cmd("-6", "route", "replace", "default", "via", cfg->gw6, "dev", ifname, NULL);
    }
}

static int wired_slot(const char *ifname)
{
    for (int i = 0; i < (int)(sizeof(wired) / sizeof(wired[0])); i++)
        if (!strcmp(wired[i].name, ifname))
            return i;
    return -1;
}

static void resolv_update(void)
{
    char *argv[] = {"/usr/bin/resolvconf", "-u", NULL};
    run(argv, 0, hostlog, 10);
}

/* a wired port: DHCP, or its addresses by hand, or nothing when it is off */
static void netcfg_apply_wired(const char *ifname, const struct netcfg *cfg)
{
    int slot = wired_slot(ifname);
    char path[PATH_MAX], since[PATH_MAX];

    if (slot < 0)
        return;
    int manual = !cfg->enabled || cfg->static4 || cfg->ipv4_off;

    /* DHCP stays as it is when only the name servers changed: arctic-resolv
     * takes those of the settings. Leaving DHCP, udhcpc ends releasing its
     * lease; back to DHCP, serve_wired starts it again */
    if ((manual || strcmp(cfg->repair, wired[slot].repair)) && wired[slot].pid) {
        kill(wired[slot].pid, SIGTERM);
        wired[slot].pid = 0;
    }
    snprintf(wired[slot].repair, sizeof(wired[slot].repair), "%s", cfg->repair);
    wired[slot].manual = manual;
    ip_cmd("link", "set", "dev", ifname, cfg->enabled ? "up" : "down", NULL, NULL, NULL, NULL);
    snprintf(path, sizeof(path), "/run/arctic/resolv.d/%s", ifname);
    snprintf(since, sizeof(since), "/run/arctic/resolv.d/.since-%s", ifname);
    if (manual) {
        ip_cmd("-4", "addr", "flush", "dev", ifname, NULL, NULL, NULL, NULL);
        unlink(path);
        unlink(since);
    }
    if (cfg->enabled && cfg->static4) {
        for (int i = 0; i < cfg->n4; i++)
            ip_cmd("addr", "add", cfg->addr4[i], "dev", ifname, NULL, NULL, NULL, NULL);
        if (cfg->gw4[0])
            ip_cmd("route", "replace", "default", "via", cfg->gw4, "dev", ifname, "metric", "100");
        /* the name servers by hand: arctic-resolv reads them from the settings */
        int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (fd >= 0)
            close(fd);
        /* connected since now, as arctic-resolv notes it for DHCP */
        struct timespec now;
        FILE *f;
        if (!clock_gettime(CLOCK_BOOTTIME, &now) && (f = fopen(since, "we"))) {
            fprintf(f, "%lld\n", (long long)now.tv_sec);
            fclose(f);
        }
    }
    say("network %s: %s, IPv4 %s, IPv6 %s", ifname, cfg->enabled ? "on" : "off",
        cfg->ipv4_off ? "off" : cfg->static4 ? "by hand" : "DHCP",
        cfg->ipv6 == 2 ? "off" : cfg->ipv6 == 1 ? "by hand" : "auto");
}

static void netcfg_apply(const char *ifname)
{
    char path[PATH_MAX];
    struct netcfg cfg;

    snprintf(path, sizeof(path), "/sys/class/net/%s", ifname);
    if (strchr(ifname, '/') || ifname[0] == '.' || access(path, F_OK))
        return;
    netcfg_read(ifname, &cfg);
    netcfg_apply_wired(ifname, &cfg);
    netcfg_apply_ipv6(ifname, &cfg);
    resolv_update();
}

/* The alternate configuration, as Windows has it: an adapter that is
 * connected and gets no address from DHCP for a while takes the address set
 * for that case ("Альтернативна конфігурація" of IPv4's properties), or an
 * automatic private one, 169.254.x.y from its hardware address. DHCP goes on
 * asking; when it answers, its address takes over. Wired ports (udhcpc, whose
 * lease flushes the others) and Wi-Fi (iwd, whose lease comes beside). */
static struct {
    char name[32];
    double waiting_since;     /* connected, without an address */
    char addr[48];            /* the alternate address it has now */
    int own_dns;              /* its name servers are the alternate's */
} alternate[8];

static int ipv4_addresses(const char *ifname, const char *ours, int *has_ours)
{
    struct ifaddrs *list, *ifa;
    char text[48], want[48] = "";
    int count = 0;

    *has_ours = 0;
    if (ours)
        snprintf(want, sizeof(want), "%.*s", (int)strcspn(ours, "/"), ours);
    if (getifaddrs(&list))
        return 0;
    for (ifa = list; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET || strcmp(ifa->ifa_name, ifname))
            continue;
        count++;
        inet_ntop(AF_INET, &((struct sockaddr_in *)ifa->ifa_addr)->sin_addr, text, sizeof(text));
        if (want[0] && !strcmp(text, want))
            *has_ours = 1;
    }
    freeifaddrs(list);
    return count;
}

static int interface_connected(const char *ifname, int wireless)
{
    char path[PATH_MAX], text[16] = "";
    int fd;

    /* Wi-Fi is up when iwd has joined a network; a wired port when the cable carries */
    snprintf(path, sizeof(path), "/sys/class/net/%s/%s", ifname, wireless ? "operstate" : "carrier");
    if ((fd = open(path, O_RDONLY | O_CLOEXEC)) < 0)
        return 0;
    if (read(fd, text, sizeof(text) - 1) < 0)
        text[0] = 0;
    close(fd);
    return wireless ? !strncmp(text, "up", 2) : text[0] == '1';
}

static void alternate_drop(int slot, int connected)
{
    char path[PATH_MAX];

    if (!alternate[slot].addr[0])
        return;
    ip_cmd("addr", "del", alternate[slot].addr, "dev", alternate[slot].name, NULL, NULL, NULL, NULL);
    if (alternate[slot].own_dns && !connected) {
        snprintf(path, sizeof(path), "/run/arctic/resolv.d/%s", alternate[slot].name);
        unlink(path);
        snprintf(path, sizeof(path), "/run/arctic/resolv.d/.since-%s", alternate[slot].name);
        unlink(path);
        resolv_update();
    }
    say("network %s: the alternate address %s goes", alternate[slot].name, alternate[slot].addr);
    alternate[slot].addr[0] = 0;
    alternate[slot].own_dns = 0;
}

static void alternate_apply(int slot, const struct netcfg *cfg)
{
    const char *ifname = alternate[slot].name;
    char path[PATH_MAX], mac[32] = "";
    int fd;

    if (cfg->alt_addr[0]) {
        snprintf(alternate[slot].addr, sizeof(alternate[slot].addr), "%s", cfg->alt_addr);
        ip_cmd("addr", "add", alternate[slot].addr, "dev", ifname, NULL, NULL, NULL, NULL);
        if (cfg->alt_gw[0])
            ip_cmd("route", "replace", "default", "via", cfg->alt_gw, "dev", ifname, "metric", "200");
        if (cfg->alt_dns[0]) {
            FILE *f;

            snprintf(path, sizeof(path), "/run/arctic/resolv.d/%s", ifname);
            if ((f = fopen(path, "we"))) {
                char servers[100], *server, *save;

                snprintf(servers, sizeof(servers), "%s", cfg->alt_dns);
                for (server = strtok_r(servers, " ", &save); server; server = strtok_r(NULL, " ", &save))
                    fprintf(f, "nameserver %s\n", server);
                fclose(f);
                alternate[slot].own_dns = 1;
                resolv_update();
            }
        }
    } else {
        /* 169.254.1.0 - 169.254.254.255, the same every time for the adapter */
        unsigned int b[6] = {0};

        snprintf(path, sizeof(path), "/sys/class/net/%s/address", ifname);
        if ((fd = open(path, O_RDONLY | O_CLOEXEC)) >= 0) {
            if (read(fd, mac, sizeof(mac) - 1) < 0)
                mac[0] = 0;
            close(fd);
        }
        sscanf(mac, "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]);
        snprintf(alternate[slot].addr, sizeof(alternate[slot].addr), "169.254.%u.%u/16", 1 + (b[4] ^ b[2]) % 254,
                 b[5] ^ b[3]);
        ip_cmd("addr", "add", alternate[slot].addr, "dev", ifname, "scope", "link", NULL, NULL);
    }
    say("network %s: no answer from DHCP, the alternate address %s", ifname, alternate[slot].addr);
}

static void serve_alternate(void)
{
    DIR *dir = opendir("/sys/class/net");
    struct dirent *de;

    while (dir && (de = readdir(dir))) {
        char path[PATH_MAX];
        struct netcfg cfg;
        int wireless, slot = -1, free_slot = -1, count, has_ours, connected;

        if (de->d_name[0] == '.' || strlen(de->d_name) >= sizeof(alternate[0].name))
            continue;
        snprintf(path, sizeof(path), "/sys/class/net/%s/wireless", de->d_name);
        wireless = !access(path, F_OK);
        if (!wireless && !is_wired(de->d_name))
            continue;
        for (int i = 0; i < (int)(sizeof(alternate) / sizeof(alternate[0])); i++) {
            if (!strcmp(alternate[i].name, de->d_name))
                slot = i;
            else if (free_slot < 0 && !alternate[i].name[0])
                free_slot = i;
        }
        if (slot < 0) {
            if ((slot = free_slot) < 0)
                continue;
            memset(&alternate[slot], 0, sizeof(alternate[slot]));
            snprintf(alternate[slot].name, sizeof(alternate[slot].name), "%s", de->d_name);
        }
        netcfg_read(de->d_name, &cfg);
        connected = cfg.enabled && !cfg.static4 && !cfg.ipv4_off && interface_connected(de->d_name, wireless);
        count = ipv4_addresses(de->d_name, alternate[slot].addr[0] ? alternate[slot].addr : NULL, &has_ours);
        if (alternate[slot].addr[0]) {
            if (!has_ours) {
                /* the lease of udhcpc flushed it, or the settings did */
                alternate[slot].addr[0] = 0;
                alternate[slot].own_dns = 0;
            } else if (!connected || count > 1) {
                alternate_drop(slot, connected);
            }
            alternate[slot].waiting_since = 0;
            continue;
        }
        if (!connected || count) {
            alternate[slot].waiting_since = 0;
            continue;
        }
        if (!alternate[slot].waiting_since)
            alternate[slot].waiting_since = uptime();
        else if (uptime() - alternate[slot].waiting_since > 15)
            alternate_apply(slot, &cfg);
    }
    if (dir)
        closedir(dir);
}

/* the settings changed: those of each interface whose file was written */
static void serve_netcfg(void)
{
    char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    ssize_t n;

    if (netcfg_watch < 0)
        return;
    while ((n = read(netcfg_watch, buf, sizeof(buf))) > 0) {
        for (char *p = buf; p < buf + n;) {
            struct inotify_event *ev = (struct inotify_event *)p;
            size_t len;

            if (ev->len && (len = strlen(ev->name)) > 5 && !strcmp(ev->name + len - 5, ".conf")) {
                char ifname[64];
                snprintf(ifname, sizeof(ifname), "%.*s", (int)(len - 5), ev->name);
                netcfg_apply(ifname);
            }
            p += sizeof(*ev) + ev->len;
        }
    }
}

static void start_netcfg(void)
{
    const char *dir = c_on_disk ? HOST_STATE "/network" : NETCFG_DIR;
    DIR *d;
    struct dirent *de;

    mkdir(NETCFG_DIR, 0755);
    if (mkdir(dir, 0755) && errno != EEXIST)
        say("network settings folder: %s", strerror(errno));
    if (!c_on_disk && chown(dir, nt_uid, nt_gid))
        say("network settings folder: %s", strerror(errno));
    if (c_on_disk && mount(dir, NETCFG_DIR, NULL, MS_BIND, NULL))
        say("network settings folder: %s", strerror(errno));
    netcfg_watch = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (netcfg_watch >= 0 && inotify_add_watch(netcfg_watch, NETCFG_DIR, IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE) < 0) {
        close(netcfg_watch);
        netcfg_watch = -1;
    }
    /* IPv6 of the interfaces there are now; wired ports take theirs as they come */
    if ((d = opendir("/sys/class/net"))) {
        while ((de = readdir(d))) {
            struct netcfg cfg;
            if (de->d_name[0] == '.' || !strcmp(de->d_name, "lo"))
                continue;
            netcfg_read(de->d_name, &cfg);
            netcfg_apply_ipv6(de->d_name, &cfg);
        }
        closedir(d);
    }
}

static void network_child_exited(pid_t pid)
{
    if (pid == dbus_pid) {
        say("dbus-daemon exited");
        dbus_pid = 0;
    } else if (pid == iwd_pid) {
        say("iwd exited");
        iwd_pid = 0;
    }
    for (int i = 0; i < (int)(sizeof(wired) / sizeof(wired[0])); i++)
        if (wired[i].pid == pid)
            wired[i].pid = 0;
}

/* a real wired port: Ethernet, on a device, not Wi-Fi */
static int is_wired(const char *name)
{
    char path[PATH_MAX], text[16] = "";
    int fd;

    snprintf(path, sizeof(path), "/sys/class/net/%s/wireless", name);
    if (!access(path, F_OK))
        return 0;
    snprintf(path, sizeof(path), "/sys/class/net/%s/device", name);
    if (access(path, F_OK))
        return 0;
    snprintf(path, sizeof(path), "/sys/class/net/%s/type", name);
    if ((fd = open(path, O_RDONLY | O_CLOEXEC)) >= 0) {
        if (read(fd, text, sizeof(text) - 1) < 0)
            text[0] = 0;
        close(fd);
    }
    return atoi(text) == 1; /* ARPHRD_ETHER */
}

static void serve_wired(void)
{
    DIR *dir = opendir("/sys/class/net");
    struct dirent *de;

    while (dir && (de = readdir(dir))) {
        int i, slot = -1;

        if (de->d_name[0] == '.' || strlen(de->d_name) >= sizeof(wired[0].name) || !is_wired(de->d_name))
            continue;
        for (i = 0; i < (int)(sizeof(wired) / sizeof(wired[0])); i++) {
            if (!strcmp(wired[i].name, de->d_name))
                break;
            if (slot < 0 && !wired[i].name[0])
                slot = i;
        }
        if (i < (int)(sizeof(wired) / sizeof(wired[0])))
            slot = i;
        if (slot < 0 || wired[slot].pid || wired[slot].manual)
            continue;
        /* a port seen for the first time: its settings decide */
        if (!wired[slot].name[0]) {
            struct netcfg cfg;

            snprintf(wired[slot].name, sizeof(wired[slot].name), "%s", de->d_name);
            netcfg_read(de->d_name, &cfg);
            snprintf(wired[slot].repair, sizeof(wired[slot].repair), "%s", cfg.repair);
            if (!cfg.enabled || cfg.static4 || cfg.ipv4_off) {
                netcfg_apply(de->d_name);
                continue;
            }
            netcfg_apply_ipv6(de->d_name, &cfg);
        }
        snprintf(wired[slot].name, sizeof(wired[slot].name), "%s", de->d_name);
        char hostname_option[80];
        snprintf(hostname_option, sizeof(hostname_option), "hostname:%s", computer_name);
        char *udhcpc[] = {"/usr/bin/busybox", "udhcpc", "-f", "-S", "-R", "-i", wired[slot].name,
                          "-s", "/usr/lib/arctic/udhcpc.script", "-x", hostname_option, NULL};
        wired[slot].pid = spawn(udhcpc, 0, hostlog);
        say("wired network %s: DHCP", wired[slot].name);
    }
    if (dir)
        closedir(dir);
}

/* The computer's name is the registry's, as in Windows: what System
 * Properties' "Ім'я комп'ютера" set (SetComputerNameEx writes Hostname of
 * Tcpip\Parameters) is the host's name from the next start on. Wine takes its
 * computer name from the host's as it starts, so the name is read here, from
 * the hive as wineserver keeps it, in text. "arctic" until one is given. */
static char computer_name[64] = "arctic"; /* set_computer_name */

static void set_computer_name(void)
{
    FILE *f = fopen(REG_DIR "/system.reg", "re");
    char line[1024];
    int in_key = 0;

    while (f && fgets(line, sizeof(line), f)) {
        if (line[0] == '[') {
            in_key = strstr(line, "\\Services\\Tcpip\\Parameters]") != NULL;
            continue;
        }
        if (in_key && !strncmp(line, "\"Hostname\"=\"", 12)) {
            char name[64];
            size_t n = strcspn(line + 12, "\"");

            if (n && n < sizeof(name) && strspn(line + 12, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-") == n) {
                memcpy(name, line + 12, n);
                name[n] = 0;
                snprintf(computer_name, sizeof(computer_name), "%s", name);
            }
            break;
        }
    }
    if (f)
        fclose(f);
    sethostname(computer_name, strlen(computer_name));
}

/* 127.0.0.1: programs talk to their own parts over it (Steam to its UI) */
static void loopback_up(void)
{
    struct ifreq ifr = {0};
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);

    if (fd < 0)
        return;
    strcpy(ifr.ifr_name, "lo");
    if (ioctl(fd, SIOCGIFFLAGS, &ifr) == 0) {
        ifr.ifr_flags |= IFF_UP;
        if (ioctl(fd, SIOCSIFFLAGS, &ifr))
            say("loopback: %s", strerror(errno));
    }
    close(fd);
}

static void start_network(void)
{
    char *dbus[] = {"/usr/bin/dbus-daemon", "--system", "--nofork", "--nopidfile", NULL};
    /* how a join went (scan, association, handshake, DHCP) goes to host.log */
    char *iwd[] = {"/usr/lib/iwd/iwd", "-d", "*station*:*netdev*:*eapol*:*network*", NULL};

    loopback_up();
    mkdir("/run/dbus", 0755);
    mkdir("/run/arctic/resolv.d", 0755);
    /* The networks iwd knows: on a C: that keeps what is written they stay,
     * with the rest of the host's state; otherwise they live as long as the
     * session. wlanapi.dll hands iwd the key of a network as a file there. */
    const char *iwd_state = c_on_disk ? HOST_STATE "/iwd" : "/run/arctic/iwd";
    mkdir(iwd_state, 0700);
    if (!c_on_disk && chown(iwd_state, nt_uid, nt_gid)) /* on C: everything is nt's already */
        say("iwd state folder: %s", strerror(errno));
    if (mount(iwd_state, "/var/lib/iwd", NULL, MS_BIND, NULL))
        say("no state folder for iwd: %s", strerror(errno));
    dbus_pid = spawn(dbus, 0, hostlog);
    for (int i = 0; i < 100 && access("/run/dbus/system_bus_socket", F_OK); i++)
        usleep(50000);
    iwd_pid = spawn(iwd, 0, hostlog);
    start_netcfg();
    serve_wired();
}

static pid_t spawn(char *const argv[], int as_nt, int out)
{
    pid_t pid = fork();

    if (pid)
        return pid;

    sigset_t all;
    sigemptyset(&all);
    sigprocmask(SIG_SETMASK, &all, NULL);
    setsid();
    int null = open("/dev/null", O_RDWR);
    dup2(null, 0);
    dup2(out >= 0 ? out : null, 1);
    dup2(out >= 0 ? out : null, 2);
    if (as_nt) {
        /* Wine reads a big DLL whose sections are not page aligned (chrome.dll,
         * 250 MB) into each process as a copy of its own, where Windows maps it
         * once for all of them: identical pages the kernel merges (KSM) for
         * every NT process, which inherit this */
        prctl(PR_SET_MEMORY_MERGE, 1, 0, 0, 0);
        if (initgroups(NT_USER, nt_gid) || setgid(nt_gid) || setuid(nt_uid))
            _exit(126);
        if (chdir(PREFIX "/home"))
            _exit(126);
        execve(argv[0], argv, nt_env);
    } else {
        execve(argv[0], argv, host_env);
    }
    _exit(127);
}

/* Logs on the boot medium. A live system keeps C: in memory, so what went
 * wrong on a PC is also kept where it can be read afterwards on any
 * computer: arctic\logs on the medium, rewritten every half minute and
 * before the power goes. A medium that cannot be written (a disc) keeps
 * none, and a C: on a partition needs none: its own logs stay. */
#define MEDIUM "/run/arctic/media"
#define MEDIUM_LOGS MEDIUM "/arctic/logs"

static int medium_writable = -1; /* not tried yet */

static void write_whole(const char *path, const char *data, size_t len)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);

    if (fd < 0)
        return;
    while (len) {
        ssize_t n = write(fd, data, len);
        if (n <= 0)
            break;
        data += n;
        len -= (size_t)n;
    }
    fsync(fd);
    close(fd);
}

/* the last max bytes of a file, once it changed since the last copy */
static void copy_tail(const char *from, const char *to, off_t max, off_t *copied)
{
    struct stat st;
    char *data;
    int fd;

    if (stat(from, &st) || st.st_size == *copied)
        return;
    off_t start = st.st_size > max ? st.st_size - max : 0;
    size_t len = (size_t)(st.st_size - start);
    if ((fd = open(from, O_RDONLY | O_CLOEXEC)) < 0)
        return;
    if ((data = malloc(len ? len : 1)) && pread(fd, data, len, start) == (ssize_t)len) {
        write_whole(to, data, len);
        *copied = st.st_size;
    }
    free(data);
    close(fd);
}

static void write_kernel_log(const char *dir)
{
    int size = klogctl(10 /* SYSLOG_ACTION_SIZE_BUFFER */, NULL, 0);
    char *data;

    if (size <= 0 || !(data = malloc((size_t)size)))
        return;
    if ((size = klogctl(3 /* SYSLOG_ACTION_READ_ALL */, data, size)) > 0) {
        char path[PATH_MAX];

        snprintf(path, sizeof(path), "%s/kernel.log", dir);
        write_whole(path, data, (size_t)size);
    }
    free(data);
}

static void append(char **text, size_t *len, const char *fmt, ...)
{
    char line[1024];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n <= 0)
        return;
    if (n >= (int)sizeof(line))
        n = sizeof(line) - 1;
    char *grown = realloc(*text, *len + (size_t)n + 1);
    if (!grown)
        return;
    memcpy(grown + *len, line, (size_t)n + 1);
    *text = grown;
    *len += (size_t)n;
}

static void read_line(const char *path, char *buf, size_t size)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd >= 0 ? read(fd, buf, size - 1) : -1;

    if (fd >= 0)
        close(fd);
    buf[n > 0 ? n : 0] = 0;
    buf[strcspn(buf, "\n")] = 0;
}

static void link_name(const char *path, char *buf, size_t size)
{
    char target[PATH_MAX];
    ssize_t n = readlink(path, target, sizeof(target) - 1);

    if (n <= 0) {
        snprintf(buf, size, "-");
        return;
    }
    target[n] = 0;
    snprintf(buf, size, "%s", strrchr(target, '/') ? strrchr(target, '/') + 1 : target);
}

/* The PCI devices with their drivers, the display cards and their outputs:
 * what the PC has and what took it */
static void write_hardware(const char *to)
{
    char *text = NULL, a[256], b[256], c[256], d[256], e[64], path[PATH_MAX];
    size_t len = 0;
    DIR *dir;

    read_line("/proc/sys/kernel/osrelease", a, sizeof(a));
    read_line("/proc/cmdline", b, sizeof(b));
    append(&text, &len, "kernel %s\ncmdline %s\n\nPCI devices (vendor:device subsystem rev class driver)\n", a, b);
    if ((dir = opendir("/sys/bus/pci/devices"))) {
        for (struct dirent *de; (de = readdir(dir));) {
            if (de->d_name[0] == '.')
                continue;
#define PCI_FILE(buf, name) \
            snprintf(path, sizeof(path), "/sys/bus/pci/devices/%s/" name, de->d_name); \
            read_line(path, buf, sizeof(buf))
            PCI_FILE(a, "vendor");
            PCI_FILE(b, "device");
            PCI_FILE(c, "subsystem_vendor");
            PCI_FILE(d, "subsystem_device");
            PCI_FILE(e, "revision");
            snprintf(path, sizeof(path), "/sys/bus/pci/devices/%s/class", de->d_name);
            char class[32], driver[64];
            read_line(path, class, sizeof(class));
            snprintf(path, sizeof(path), "/sys/bus/pci/devices/%s/driver", de->d_name);
            link_name(path, driver, sizeof(driver));
            append(&text, &len, "%s %s:%s %s:%s %s %s %s\n", de->d_name, a + 2, b + 2, c + 2, d + 2, e + 2,
                   class + 2, driver);
#undef PCI_FILE
        }
        closedir(dir);
    }

    append(&text, &len, "\nDisplay (card, output, status, first mode)\n");
    if ((dir = opendir("/sys/class/drm"))) {
        for (struct dirent *de; (de = readdir(dir));) {
            if (strncmp(de->d_name, "card", 4))
                continue;
            if (!strchr(de->d_name, '-')) {
                snprintf(path, sizeof(path), "/sys/class/drm/%s/device/driver", de->d_name);
                link_name(path, a, sizeof(a));
                snprintf(path, sizeof(path), "/sys/class/drm/%s/device/boot_vga", de->d_name);
                read_line(path, b, sizeof(b));
                append(&text, &len, "%s driver %s boot_vga %s\n", de->d_name, a, b[0] ? b : "-");
                continue;
            }
            snprintf(path, sizeof(path), "/sys/class/drm/%s/status", de->d_name);
            read_line(path, a, sizeof(a));
            snprintf(path, sizeof(path), "/sys/class/drm/%s/modes", de->d_name);
            read_line(path, b, sizeof(b));
            append(&text, &len, "%s %s %s\n", de->d_name, a, b[0] ? b : "-");
        }
        closedir(dir);
    }

    /* the PC maker's boot logo (ACPI BGRT), which the boot screen keeps */
    if (!access("/sys/firmware/acpi/bgrt", F_OK)) {
        read_line("/sys/firmware/acpi/bgrt/status", a, sizeof(a));
        read_line("/sys/firmware/acpi/bgrt/xoffset", b, sizeof(b));
        read_line("/sys/firmware/acpi/bgrt/yoffset", c, sizeof(c));
        read_line("/sys/firmware/acpi/bgrt/type", d, sizeof(d));
        append(&text, &len, "\nBGRT status %s type %s at %s,%s\n", a, d, b, c);
    } else {
        append(&text, &len, "\nBGRT none\n");
    }

    append(&text, &len, "\nModules\n");
    if ((dir = opendir("/sys/module"))) {
        for (struct dirent *de; (de = readdir(dir));) {
            snprintf(path, sizeof(path), "/sys/module/%s/initstate", de->d_name);
            if (!access(path, F_OK))
                append(&text, &len, "%s\n", de->d_name);
        }
        closedir(dir);
    }
    if (text) {
        snprintf(path, sizeof(path), "%s/hardware.txt", to);
        write_whole(path, text, len);
    }
    free(text);
}

/* The logs of the last few starts stay: logs is this one, logs.1 the one
 * before, up to logs.4. One PC tried after another no longer wipes the first. */
#define KEPT_LOGS 4

static void remove_logs(const char *dir)
{
    static const char *const files[] = {"hardware.txt", "host.log", "kernel.log", "nt.log"};
    char path[PATH_MAX];

    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, files[i]);
        unlink(path);
    }
    rmdir(dir);
}

static void rotate_logs(void)
{
    char from[PATH_MAX], to[PATH_MAX];

    snprintf(to, sizeof(to), MEDIUM_LOGS ".%d", KEPT_LOGS);
    remove_logs(to);
    for (int i = KEPT_LOGS - 1; i >= 0; i--) {
        if (i)
            snprintf(from, sizeof(from), MEDIUM_LOGS ".%d", i);
        else
            snprintf(from, sizeof(from), MEDIUM_LOGS);
        snprintf(to, sizeof(to), MEDIUM_LOGS ".%d", i + 1);
        rename(from, to);
    }
}

/* Where the memory goes, every half minute in host.log: a session with 16 GB
 * and two programs open ran out of it (programs killed one by one), so a
 * leak is to be seen as a number that only grows. Shmem is tmpfs, shared
 * sections and the GPU's buffers on Intel (i915 keeps them in shmem). */
static void log_memory(void)
{
    struct { char name[20]; long rss; int pid; } top[5] = {{"", 0, 0}};
    long total = 0, avail = 0, shmem = 0, slab = 0, swap_total = 0, swap_free = 0, value;
    char line[256], key[64], text[512];
    size_t len;
    DIR *proc;
    FILE *f;

    if ((f = fopen("/proc/meminfo", "re"))) {
        while (fgets(line, sizeof(line), f))
            if (sscanf(line, "%63[^:]: %ld", key, &value) == 2) {
                if (!strcmp(key, "MemTotal")) total = value;
                else if (!strcmp(key, "MemAvailable")) avail = value;
                else if (!strcmp(key, "Shmem")) shmem = value;
                else if (!strcmp(key, "Slab")) slab = value;
                else if (!strcmp(key, "SwapTotal")) swap_total = value;
                else if (!strcmp(key, "SwapFree")) swap_free = value;
            }
        fclose(f);
    }
    if ((proc = opendir("/proc"))) {
        for (struct dirent *de; (de = readdir(proc));) {
            char name[20] = "", path[300];
            long rss = 0;
            int pid = atoi(de->d_name);

            if (pid <= 0)
                continue;
            snprintf(path, sizeof(path), "/proc/%d/status", pid);
            if (!(f = fopen(path, "re")))
                continue;
            while (fgets(line, sizeof(line), f))
                if (!strncmp(line, "Name:", 5))
                    sscanf(line + 5, " %19s", name);
                else if (!strncmp(line, "VmRSS:", 6))
                    sscanf(line + 6, " %ld", &rss);
            fclose(f);
            for (int i = 0; i < 5; i++)
                if (rss > top[i].rss) {
                    memmove(&top[i + 1], &top[i], sizeof(top[0]) * (size_t)(4 - i));
                    snprintf(top[i].name, sizeof(top[i].name), "%s", name);
                    top[i].rss = rss;
                    top[i].pid = pid;
                    break;
                }
        }
        closedir(proc);
    }
    /* KSM: pages_sharing is how many pages point at a merged one, i.e. saved */
    char ksm[32] = "";
    if ((f = fopen("/sys/kernel/mm/ksm/pages_sharing", "re"))) {
        if (!fgets(ksm, sizeof(ksm), f))
            ksm[0] = 0;
        fclose(f);
    }
    len = (size_t)snprintf(text, sizeof(text),
                           "memory: %ld of %ld MB free, shmem %ld MB, slab %ld MB, compressed %ld MB, combined %ld MB;",
                           avail >> 10, total >> 10, shmem >> 10, slab >> 10, (swap_total - swap_free) >> 10,
                           atol(ksm) * 4 >> 10);
    for (int i = 0; i < 5 && top[i].rss && len < sizeof(text); i++)
        len += (size_t)snprintf(text + len, sizeof(text) - len, " %s(%d) %ld MB", top[i].name, top[i].pid,
                                top[i].rss >> 10);
    say("%s", text);
}

/* When memory runs out the kernel kills the largest process, then the next:
 * Windows has nothing of the kind, its own processes never go. The ones of
 * the NT world without which the session is lost (the server, the
 * compositor, the window server, logon) are kept out of it, the shell
 * nearly; what they start inherits that and is put back within seconds. */
static void protect_system_processes(void)
{
    static const struct { const char *name; const char *adj; } keep[] = {
        {"ntexec", "-1000"}, {"dwm.exe", "-1000"},      {"csrss.exe", "-1000"},   {"winlogon.exe", "-1000"},
        {"wininit.exe", "-1000"}, {"services.exe", "-900"}, {"explorer.exe", "-500"},
    };
    DIR *proc = opendir("/proc");

    if (!proc)
        return;
    for (struct dirent *de; (de = readdir(proc));) {
        char path[300], comm[32] = "", adj[16] = "";
        const char *want = "0";
        struct stat st;
        int pid = atoi(de->d_name);
        FILE *f;

        if (pid <= 1)
            continue;
        snprintf(path, sizeof(path), "/proc/%d", pid);
        if (stat(path, &st) || st.st_uid != nt_uid)
            continue;
        snprintf(path, sizeof(path), "/proc/%d/comm", pid);
        if ((f = fopen(path, "re"))) {
            if (fgets(comm, sizeof(comm), f))
                comm[strcspn(comm, "\n")] = 0;
            fclose(f);
        }
        snprintf(path, sizeof(path), "/proc/%d/oom_score_adj", pid);
        if ((f = fopen(path, "re"))) {
            if (fgets(adj, sizeof(adj), f))
                adj[strcspn(adj, "\n")] = 0;
            fclose(f);
        }
        for (size_t i = 0; i < sizeof(keep) / sizeof(keep[0]); i++)
            if (!strcmp(comm, keep[i].name))
                want = keep[i].adj;
        /* the others only when they inherited a protection */
        if (!strcmp(adj, want) || (!strcmp(want, "0") && atoi(adj) >= 0))
            continue;
        write_sysfs(path, want);
    }
    closedir(proc);
}

/* compressed memory before the paging file, as Windows squeezes pages before
 * it writes them out */
#define SWAP_PRIO_ZRAM 100
#define SWAP_PRIO_PAGEFILE 10

/* How the kernel behaves when memory runs short, closer to Windows. On
 * 2026-11-16 a session with 16 GB filled up and every program hung for
 * minutes: with swappiness 60 the kernel threw out the code of programs
 * rather than squeeze their data, and code here comes from squashfs, read
 * and unpacked again at every fault (hang-*.txt: threads in
 * squashfs_decompress). Windows keeps code and pages data out.
 * - swappiness 150: data goes to compressed memory before code is dropped
 *   (above 100 means anonymous pages are the cheaper ones, as on zram);
 * - page-cluster 0: zram reads one page at a time, read-ahead only costs;
 * - watermark_scale_factor 125: kswapd starts freeing at about 200 MB free
 *   instead of 16, so programs seldom have to free memory themselves;
 * - min_free_kbytes is left to the kernel. */
static void tune_memory(void)
{
    static const struct { const char *path, *value; } knobs[] = {
        {"/proc/sys/vm/swappiness", "150"},
        {"/proc/sys/vm/page-cluster", "0"},
        {"/proc/sys/vm/watermark_scale_factor", "125"},
    };

    for (size_t i = 0; i < sizeof(knobs) / sizeof(knobs[0]); i++)
        if (write_sysfs(knobs[i].path, knobs[i].value))
            say("memory: %s: %s", knobs[i].path, strerror(errno));
}

/* Memory compression, as Windows 10 has it: a swap on zram, which keeps
 * what goes there compressed in RAM. Without any swap, when memory runs
 * out the kernel kills the biggest program at once; with it, rarely used
 * pages get squeezed first. */
static void start_memory_compression(void)
{
    char id[16] = "", path[64], size[32];
    unsigned char page[4096] = {0};
    struct sysinfo si;
    int fd, n;

    if ((fd = open("/sys/class/zram-control/hot_add", O_RDONLY | O_CLOEXEC)) < 0)
        return;
    n = (int)read(fd, id, sizeof(id) - 1);
    close(fd);
    if (n <= 0)
        return;
    n = atoi(id);
    sysinfo(&si);
    snprintf(path, sizeof(path), "/sys/block/zram%d/comp_algorithm", n);
    write_sysfs(path, "zstd");
    snprintf(path, sizeof(path), "/sys/block/zram%d/disksize", n);
    snprintf(size, sizeof(size), "%llu", (unsigned long long)si.totalram * si.mem_unit / 2);
    if (write_sysfs(path, size)) {
        say("memory compression: %s", strerror(errno));
        return;
    }
    /* a swap signature, as mkswap writes it: version 1, the last page */
    snprintf(path, sizeof(path), "/dev/zram%d", n);
    for (int i = 0; i < 50 && access(path, F_OK); i++)
        usleep(20000);
    uint32_t version = 1, last = (uint32_t)(strtoull(size, NULL, 10) / sizeof(page) - 1);
    memcpy(page + 1024, &version, 4);
    memcpy(page + 1028, &last, 4);
    memcpy(page + sizeof(page) - 10, "SWAPSPACE2", 10);
    if ((fd = open(path, O_WRONLY | O_CLOEXEC)) < 0 || pwrite(fd, page, sizeof(page), 0) != (ssize_t)sizeof(page)) {
        say("memory compression: %s: %s", path, strerror(errno));
        if (fd >= 0)
            close(fd);
        return;
    }
    close(fd);
    /* first, always: with the paging file at the same priority the kernel
     * took the two in turn, and half of what was squeezed went to the disk */
    if (swapon(path, SWAP_FLAG_PREFER | (SWAP_PRIO_ZRAM << SWAP_FLAG_PRIO_SHIFT)))
        say("memory compression: swapon: %s", strerror(errno));
    else
        say("memory compression: up to %llu MB on %s", strtoull(size, NULL, 10) >> 20, path);
}

/* The paging file, as Windows has it: C:\pagefile.sys, its size the system's
 * unless Virtual Memory says otherwise (sysdm.cpl writes PagingFiles in
 * Session Manager\Memory Management; the hive is read here in text, as
 * wineserver keeps it). A swap file the ntfs driver maps to its extents, used
 * once the compressed memory above it is full. Only on an internal disk: a
 * stick is too slow for it, a session in memory keeps nothing. docs/install.md */
#define PAGEFILE C_DRIVE "/pagefile.sys"
#define PAGEFILE_MIB (1ull << 20)
#define PAGEFILE_GIB (1ull << 30)

enum pagefile_mode { PAGEFILE_NONE, PAGEFILE_SYSTEM, PAGEFILE_CUSTOM };

static int pagefile_active;

/* the value's strings one after another, an empty one at the end, from any
 * of the forms a hive has: "a", str(7):"a\0b\0", hex(7):61,00,... Returns
 * whether the value is there at all. */
static int read_paging_files(char *out, size_t size)
{
    FILE *f = fopen(REG_DIR "/system.reg", "re");
    char line[1024];
    int in_key = 0, found = 0;
    size_t n = 0;

    memset(out, 0, size);
    while (f && fgets(line, sizeof(line), f)) {
        const char *p = line + 14;

        if (line[0] == '[') {
            if (in_key)
                break;
            in_key = strstr(line, "\\\\Session Manager\\\\Memory Management]") != NULL;
            continue;
        }
        if (!in_key || strncmp(line, "\"PagingFiles\"=", 14))
            continue;
        found = 1;
        if (!strncmp(p, "hex(7):", 7)) {
            unsigned byte;
            int high = 0;

            for (p += 7;;) {
                for (; sscanf(p, "%2x", &byte) == 1; high = !high) {
                    if (!high && n < size - 2) /* UTF-16: paths in ASCII */
                        out[n++] = (char)byte;
                    p += 2;
                    if (*p == ',')
                        p++;
                }
                if (*p != '\\' || !fgets(line, sizeof(line), f))
                    break;
                p = line + strspn(line, " ");
            }
        } else {
            if (!strncmp(p, "str(7):", 7))
                p += 7;
            if (*p == '"')
                for (p++; *p && *p != '"' && n < size - 2; p++) {
                    if (*p == '\\' && p[1]) {
                        p++;
                        out[n++] = *p == '0' ? 0 : *p;
                    } else {
                        out[n++] = *p;
                    }
                }
        }
        break;
    }
    if (f)
        fclose(f);
    return found;
}

/* What the hive asks of C:. "?:\pagefile.sys" is Windows' automatic; no value
 * and the 27-77 MB Wine's setup left in the hive mean the same here. */
static int paging_file_wanted(uint64_t *maximum)
{
    char value[2048];

    if (!read_paging_files(value, sizeof(value)))
        return PAGEFILE_SYSTEM;
    for (const char *e = value; *e; e += strlen(e) + 1) {
        const char *sizes = strchr(e, ' ');
        unsigned initial = 0, most = 0;

        if ((e[0] == '?' && e[1] == ':') || strstr(e, "pagefile.sys 27 77"))
            return PAGEFILE_SYSTEM;
        if ((e[0] != 'C' && e[0] != 'c') || e[1] != ':')
            continue;
        if (sizes)
            sscanf(sizes, " %u %u", &initial, &most);
        if (!initial && !most)
            return PAGEFILE_SYSTEM;
        *maximum = (uint64_t)most * PAGEFILE_MIB;
        return PAGEFILE_CUSTOM;
    }
    return PAGEFILE_NONE;
}

static void start_paging_file(void)
{
    unsigned char page[4096] = {0};
    uint64_t maximum = 0, want, room, total, have = 0, memory;
    struct statvfs vfs;
    struct sysinfo si;
    struct stat st;
    uint32_t version = 1, last, attributes = 0x26; /* hidden, system, archive */
    int mode, fd, exists;

    if (!c_installed)
        return;
    mode = paging_file_wanted(&maximum);
    exists = !stat(PAGEFILE, &st) && S_ISREG(st.st_mode);
    if (mode == PAGEFILE_NONE) {
        if (exists)
            unlink(PAGEFILE);
        say("paging file: none, as set");
        return;
    }
    if (statvfs(C_DRIVE, &vfs)) {
        say("paging file: statvfs: %s", strerror(errno));
        return;
    }
    if (exists)
        have = (uint64_t)st.st_blocks * 512;
    total = (uint64_t)vfs.f_blocks * vfs.f_frsize;
    room = (uint64_t)vfs.f_bavail * vfs.f_frsize + have; /* the old one's place is free for the new */
    room = room > PAGEFILE_GIB ? room - PAGEFILE_GIB : 0; /* a gigabyte stays, as Windows leaves */
    sysinfo(&si);
    memory = (uint64_t)si.totalram * si.mem_unit;
    if (mode == PAGEFILE_SYSTEM) {
        /* Windows' system-managed start: an eighth of the memory, 32 GB at
         * most, and no more than an eighth of the volume */
        want = memory / 8 < 32 * PAGEFILE_GIB ? memory / 8 : 32 * PAGEFILE_GIB;
        if (want > total / 8)
            want = total / 8;
    } else {
        /* the file cannot grow while it is in use: it has its maximum at once */
        want = maximum;
    }
    if (want > room)
        want = room;
    want &= ~(PAGEFILE_MIB - 1);
    if (want < 16 * PAGEFILE_MIB) {
        if (exists)
            unlink(PAGEFILE);
        say("paging file: no room on C: (%llu MB)", (unsigned long long)(room >> 20));
        return;
    }

    if (exists && ((uint64_t)st.st_size != want || have < want))
        unlink(PAGEFILE);
    if ((fd = open(PAGEFILE, O_RDWR | O_CREAT | O_CLOEXEC, 0600)) < 0) {
        say("paging file: %s", strerror(errno));
        return;
    }
    /* a swap signature, as mkswap writes it (see start_memory_compression) */
    last = (uint32_t)(want / sizeof(page) - 1);
    memcpy(page + 1024, &version, 4);
    memcpy(page + 1028, &last, 4);
    memcpy(page + sizeof(page) - 10, "SWAPSPACE2", 10);
    if (fallocate(fd, 0, 0, (off_t)want) || pwrite(fd, page, sizeof(page), 0) != (ssize_t)sizeof(page) || fsync(fd)) {
        say("paging file: %llu MB: %s", (unsigned long long)(want >> 20), strerror(errno));
        close(fd);
        unlink(PAGEFILE);
        return;
    }
    /* hidden and system as Windows sees it on this volume, and as the
     * programs here do (Wine keeps them in this attribute) */
    if (fsetxattr(fd, "system.ntfs_attrib", &attributes, sizeof(attributes), 0))
        say("paging file: its attributes: %s", strerror(errno));
    fsetxattr(fd, "user.DOSATTRIB", "0x6", 3, 0);
    close(fd);
    if (swapon(PAGEFILE, SWAP_FLAG_PREFER | (SWAP_PRIO_PAGEFILE << SWAP_FLAG_PRIO_SHIFT))) {
        say("paging file: swapon: %s", strerror(errno));
        unlink(PAGEFILE);
        return;
    }
    pagefile_active = 1;
    say("paging file: C:\\pagefile.sys, %llu MB%s", (unsigned long long)(want >> 20),
        mode == PAGEFILE_SYSTEM ? ", the system's size" : "");
}

/* before C: goes read-only: a swap file keeps it writable */
static void stop_paging_file(void)
{
    if (!pagefile_active)
        return;
    if (swapoff(PAGEFILE))
        say("paging file: swapoff: %s", strerror(errno));
    else
        pagefile_active = 0;
}

/* Memory combining, as Windows 8 and later do it: the kernel's KSM finds
 * pages that are the same in different processes and keeps one copy. Here
 * it is what keeps a browser from running out of memory: every Chromium
 * process holds its own copy of chrome.dll (see spawn). The advisor sets
 * how fast it scans: a pass in about 30 s, at most 5 % of a CPU, and only
 * of a CPU nothing else wants (SCHED_IDLE), as Windows combines pages at a
 * low priority. With a quarter of a CPU ksmd took 20-30 % of a core all
 * through a game, heat a laptop at 95 degrees took from the game's clocks. */
static void start_memory_combining(void)
{
    struct sched_param idle = {0};
    DIR *proc;

    if (write_sysfs("/sys/kernel/mm/ksm/advisor_mode", "scan-time")) {
        write_sysfs("/sys/kernel/mm/ksm/pages_to_scan", "2000"); /* no advisor: a fixed pace */
    } else {
        write_sysfs("/sys/kernel/mm/ksm/advisor_target_scan_time", "30");
        write_sysfs("/sys/kernel/mm/ksm/advisor_max_cpu", "5");
        write_sysfs("/sys/kernel/mm/ksm/advisor_max_pages_to_scan", "30000");
    }
    if (write_sysfs("/sys/kernel/mm/ksm/run", "1")) {
        say("memory combining: %s", strerror(errno));
        return;
    }
    if (!(proc = opendir("/proc")))
        return;
    for (struct dirent *de; (de = readdir(proc));) {
        char path[64], comm[32] = "";
        FILE *f;

        if (de->d_name[0] < '1' || de->d_name[0] > '9')
            continue;
        snprintf(path, sizeof(path), "/proc/%s/comm", de->d_name);
        if (!(f = fopen(path, "re")))
            continue;
        if (!fgets(comm, sizeof(comm), f))
            comm[0] = 0;
        fclose(f);
        if (strcmp(comm, "ksmd\n"))
            continue;
        if (sched_setscheduler(atoi(de->d_name), SCHED_IDLE, &idle))
            say("memory combining: ksmd at the idle priority: %s", strerror(errno));
        break;
    }
    closedir(proc);
}

static void save_logs(void)
{
    static off_t host_copied = -1, nt_copied = -1;
    static int hardware_written;

    if (c_on_disk)
        return;
    if (medium_writable < 0) {
        medium_writable = !mount(NULL, MEDIUM, NULL, MS_REMOUNT | MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
        if (medium_writable)
            rotate_logs();
        if (medium_writable && mkdir(MEDIUM_LOGS, 0755) && errno != EEXIST)
            medium_writable = 0;
        say("logs on the boot medium: %s", medium_writable ? MEDIUM_LOGS : "no, it cannot be written");
    }
    if (!medium_writable)
        return;
    if (!hardware_written) {
        write_hardware(MEDIUM_LOGS);
        hardware_written = 1;
    }
    write_kernel_log(MEDIUM_LOGS);
    copy_tail(LOG_DIR "/host.log", MEDIUM_LOGS "/host.log", 4 << 20, &host_copied);
    copy_tail(LOG_DIR "/nt.log", MEDIUM_LOGS "/nt.log", 16 << 20, &nt_copied);
}

/* every Windows program (the processes of nt), wineserver stays: it holds
 * the registry; with no client left, the next start of Wine begins anew */
static void kill_nt_programs(void)
{
    DIR *proc = opendir("/proc");
    char path[64];
    struct stat st;

    for (struct dirent *de; proc && (de = readdir(proc));) {
        pid_t pid = (pid_t)atoi(de->d_name);
        snprintf(path, sizeof(path), "/proc/%d", (int)pid);
        if (pid > 1 && pid != wineserver_pid && !stat(path, &st) && st.st_uid == nt_uid)
            kill(pid, SIGKILL);
    }
    if (proc)
        closedir(proc);
    usleep(500000); /* they are reaped by the waits that follow (child_exited) */
}

/* NT's executive: ntos, in the kernel (nt_boot), run as nt with the
 * environment of the prefix. There is no other: wineserver is gone from
 * Arctic (docs/ntos.md), and a kernel whose executive cannot start stops the
 * machine with the reason, as Windows stops when ntoskrnl cannot. */
static void start_executive(void)
{
    static char env[8192];
    size_t len = 0;

    for (int i = 0; nt_env[i]; i++) {
        size_t n = strlen(nt_env[i]) + 1;

        if (len + n >= sizeof(env))
            break;
        memcpy(env + len, nt_env[i], n);
        len += n;
    }
    env[len++] = 0;
    struct nt_boot boot = {
        .config_dir = (uintptr_t)PREFIX,
        .environ = (uintptr_t)env,
        .environ_size = (uint32_t)len,
        .uid = nt_uid,
        .gid = nt_gid,
        .protocol = NT_PROTOCOL,
    };
    double at = uptime();
    if (!syscall(__NR_nt_boot, &boot)) {
        ntos_on = 1;
        say("NT's executive is in the kernel (%.0f ms)", (uptime() - at) * 1000);
        return;
    }
    /* ENOSYS: a kernel without it; EPROTO: another protocol than ntdll's;
     * EIO: it could not start (kernel.log says why) */
    say("NT's executive could not start: %s", strerror(errno));
    nt_stop("PHASE1_INITIALIZATION_FAILED", strerror(errno));
}

/* the registry on the disk before the power goes, and every file of the
 * executive let go so that C: can go read-only: what wineserver did when it
 * got SIGTERM and ended */
static void flush_executive(void)
{
    double at = uptime();

    if (!ntos_on)
        return;
    /* how the executive's lock was used this session (docs/ntos.md, «Замки») */
    static char stats[8192];
    long n = syscall(__NR_nt_admin, NT_ADMIN_LOCK_STATS, 0, stats, sizeof(stats) - 1);
    if (n > 0) {
        stats[n] = 0;
        for (char *line = strtok(stats, "\n"); line; line = strtok(NULL, "\n"))
            say("ntos lock: %s", line);
    }
    if (syscall(__NR_nt_admin, NT_ADMIN_SHUTDOWN, 0, NULL, 0))
        say("registry: not written: %s", strerror(errno));
    else
        say("registry: written, NT's executive stopped in %.1f s", uptime() - at);
}

/* The session asked for it (winlogon.exe): every process goes, then the machine */
/* every process but this one and the shutdown screen */
static void kill_all_but(pid_t keep, int signal)
{
    DIR *proc = opendir("/proc");

    for (struct dirent *de; proc && (de = readdir(proc));) {
        pid_t pid = (pid_t)atoi(de->d_name);
        if (pid > 1 && pid != keep)
            kill(pid, signal);
    }
    if (proc)
        closedir(proc);
}

static void power_off(int restart)
{
    /* wineserver saves the registry as it goes (its last save waits for any
     * save still running in a child): on a slow stick that takes its time */
    double wait_s = c_on_disk ? 120 : 15;
    pid_t screen = 0;

    announce("%s", restart ? "restart" : "shut down");
    /* The WSL distributions go first: their disks are VHDX files on D:,
     * which qemu-nbd must write out before anything else ends */
    if (lxss_pid > 0) {
        kill(lxss_pid, SIGTERM);
        for (int i = 0; i < 600 && waitpid(lxss_pid, NULL, WNOHANG) == 0; i++)
            usleep(100000);
        say("arctic-lxss %s", waitpid(lxss_pid, NULL, WNOHANG) < 0 ? "stopped" : "did not stop in 60 s");
        lxss_pid = 0;
    }
    kill(-1, SIGTERM);
    /* Windows' "Завершення роботи" while everything is written out: on a
     * slow stick the minutes of changes kept in memory take their time.
     * dwm.exe has just been told to go and gives the display up. */
    if (anim >= 0)
        close(anim);
    anim = bootanim_start("/usr/share/arctic/spinner.bin", "/usr/share/arctic/logo.bgra", FONT, &screen);
    bootanim_send(anim, "update %s\t", restart ? "Перезавантаження" : "Завершення роботи");
    for (int i = 0; i < wait_s * 10; i++) {
        pid_t pid;
        int status;

        while ((pid = waitpid(-1, &status, WNOHANG)) > 0)
            if (pid == wineserver_pid)
                wineserver_pid = 0;
        if (!wineserver_pid && i >= 20)
            break;
        usleep(100000);
    }
    if (wineserver_pid)
        say("ntexec did not end in %.0f s", wait_s);
    kill_all_but(screen, SIGKILL);
    flush_executive();
    stop_paging_file();
    sync();
    save_logs();
    if (medium_writable > 0)
        mount(NULL, MEDIUM, NULL, MS_REMOUNT | MS_RDONLY, NULL);
    /* the other drives are written out whole before the power goes */
    DIR *drives = opendir("/run/arctic/drives");
    for (struct dirent *de; drives && (de = readdir(drives));) {
        char path[PATH_MAX];

        if (de->d_name[0] == '.')
            continue;
        snprintf(path, sizeof(path), "/run/arctic/drives/%.200s", de->d_name);
        if (umount2(path, 0))
            umount2(path, MNT_DETACH);
    }
    if (drives)
        closedir(drives);
    /* C: cannot be unmounted, the host itself runs from it on a stick. Read
     * only, it is written out and marked clean; that needs no file left open
     * for writing, the logs included. */
    log_memory();
    if (c_on_disk)
        write_kernel_log(LOG_DIR);
    say("C: goes read-only");
    close(hostlog);
    close(ntlog);
    hostlog = ntlog = -1;
    sync();
    /* the session ended cleanly: the next start needs no check (initrd) */
    unlink(HOST_STATE "/session");
    sync();
    if (mount(NULL, C_DRIVE, NULL, MS_REMOUNT | MS_RDONLY, NULL)) {
        say("C: stays writable: %s", strerror(errno));
        /* who still has a file of C: open: the next shutdown is fixed by it */
        DIR *proc = opendir("/proc");
        int shown = 0;
        for (struct dirent *de; proc && shown < 12 && (de = readdir(proc));) {
            char dir[64], link[64], target[PATH_MAX], comm[64] = "";
            DIR *fds;

            if (!isdigit((unsigned char)de->d_name[0]))
                continue;
            snprintf(dir, sizeof(dir), "/proc/%s/fd", de->d_name);
            if (!(fds = opendir(dir)))
                continue;
            snprintf(link, sizeof(link), "/proc/%s/comm", de->d_name);
            read_line(link, comm, sizeof(comm));
            for (struct dirent *fe; shown < 12 && (fe = readdir(fds));) {
                ssize_t n;

                snprintf(link, sizeof(link), "/proc/%s/fd/%.20s", de->d_name, fe->d_name);
                if ((n = readlink(link, target, sizeof(target) - 1)) <= 0)
                    continue;
                target[n] = 0;
                if (!strncmp(target, C_DRIVE "/", strlen(C_DRIVE) + 1)) {
                    say("C: still open: %s(%s) %s", comm, de->d_name, target);
                    shown++;
                }
            }
            closedir(fds);
        }
        if (proc)
            closedir(proc);
        FILE *swaps = fopen("/proc/swaps", "re");
        char line[256];
        while (swaps && fgets(line, sizeof(line), swaps))
            if (strstr(line, C_DRIVE "/"))
                say("C: still a swap file: %.*s", (int)strcspn(line, " \t"), line);
        if (swaps)
            fclose(swaps);
    } else
        say("C: read-only");
    if (!c_on_disk)
        umount2(C_DRIVE, MNT_DETACH);
    sync();
    reboot(restart ? RB_AUTOBOOT : RB_POWER_OFF);
}

static void child_exited(pid_t pid, int status)
{
    if (pid == lxss_pid) {
        say("arctic-lxss exited (status %d)", status);
        lxss_pid = 0;
    } else if (pid == smb_pid) {
        say("arctic-smb exited (status %d)", status);
        smb_pid = 0;
    } else if (pid == smbd_pid) {
        say("arctic-smbd exited (status %d)", status);
        smbd_pid = 0;
    } else if (pid == wineserver_pid) {
        say("ntexec exited (status %d)", status);
        wineserver_pid = 0;
        nt_stop("CRITICAL_PROCESS_DIED", "ntexec");
    } else if (pid == wininit_pid) {
        int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;

        say("wininit.exe exited (status %d)", status);
        wininit_pid = 0;
        /* its exit codes: 1 dwm.exe could not take the display, 2 csrss.exe
         * ended, 3 restart, 4 shut down, 5 winlogon.exe ended */
        if (code == 3 || code == 4) {
            if (!fast_startup(code == 3))
                power_off(code == 3);
        }
        else if (code == 1)
            nt_stop("VIDEO_DWM_INIT_ERROR", "dwm.exe");
        else
            nt_stop("CRITICAL_PROCESS_DIED", code == 2 ? "csrss.exe" : code == 5 ? "winlogon.exe" : "wininit.exe");
    } else if (pid == udevd_pid) {
        say("udevd exited (status %d)", status);
        udevd_pid = 0;
    } else if (pid == shell_pid) {
        shell_pid = 0;
    } else {
        network_child_exited(pid);
    }
}

/* Waits for one child while still reaping everything else (PID 1 duty) */
static int wait_for(pid_t pid, int timeout_s, const char *what)
{
    double deadline = uptime() + timeout_s;
    int killed = 0;

    for (;;) {
        int status;
        pid_t r = waitpid(-1, &status, WNOHANG);

        if (r == pid)
            return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        if (r > 0) {
            child_exited(r, status);
            continue;
        }
        if (!killed && uptime() > deadline) {
            say("%s: no result after %d s, killing it", what, timeout_s);
            kill(pid, SIGKILL);
            killed = 1;
        }
        usleep(50000);
    }
}

static int run(char *const argv[], int as_nt, int out, int timeout_s)
{
    double t0 = uptime();
    int rc = wait_for(spawn(argv, as_nt, out), timeout_s, argv[0]);

    say("%s %s: exit %d in %.1f s", argv[0], argv[1] ? argv[1] : "", rc, uptime() - t0);
    return rc;
}

/* Runs an NT program and returns its output, with CR/LF collapsed to spaces */
static char *capture(char *const argv[], int timeout_s)
{
    static char buf[8192];
    char path[] = "/run/arctic/capture";
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    ssize_t n;

    buf[0] = 0;
    if (fd < 0)
        return buf;
    run(argv, 1, fd, timeout_s);
    lseek(fd, 0, SEEK_SET);
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    buf[n > 0 ? n : 0] = 0;
    return buf;
}

/* Windows' "Working on updates" goes on after the restart: the start that
 * brings the registry up to a new Wine shows it from where the initrd left
 * it (ARCTIC_UPDATE_PERCENT). wineboot has no progress of its own, so the count follows the time:
 * it nears 99% and waits there, and the screen never stands still as if the
 * computer hung (once it did, and the power button cost the registry). */
static pid_t update_progress(int from)
{
    pid_t pid = fork();

    if (pid)
        return pid;
    for (unsigned int half_s = 0;; half_s++) {
        int percent = from + (int)((99 - from) * half_s / (half_s + 40));
        bootanim_send(anim, "update Робота з оновленнями, виконано %d%%\tНе вимикайте комп’ютер", percent);
        usleep(500000);
    }
}

/* After wineboot brought C:'s registry up to a newer Wine from wine.inf,
 * Arctic's own settings go over it again, as the image was made with them
 * (ci/build-rootfs.sh): the .reg files in /usr/share/arctic/registry,
 * Windows 11 as the version (version.reg) and the build number among them.
 * There is no Z:, so they go through C:\Windows\Temp. */
static void reapply_registry(void)
{
    char from[PATH_MAX], to[PATH_MAX], winpath[PATH_MAX], buf[65536];
    struct dirent *de;
    DIR *dir;

    mkdir(C_DRIVE "/Windows/Temp/Arctic", 0755);
    if (!(dir = opendir("/usr/share/arctic/registry")))
        return;
    while ((de = readdir(dir))) {
        int in, out;
        ssize_t n;

        if (!strstr(de->d_name, ".reg"))
            continue;
        snprintf(from, sizeof(from), "/usr/share/arctic/registry/%s", de->d_name);
        snprintf(to, sizeof(to), C_DRIVE "/Windows/Temp/Arctic/%s", de->d_name);
        if ((in = open(from, O_RDONLY | O_CLOEXEC)) < 0)
            continue;
        if ((out = open(to, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)) >= 0) {
            while ((n = read(in, buf, sizeof(buf))) > 0)
                if (write(out, buf, (size_t)n) != n)
                    break;
            close(out);
            snprintf(winpath, sizeof(winpath), "C:\\Windows\\Temp\\Arctic\\%s", de->d_name);
            char *import[] = {"/usr/bin/ntloader", "reg.exe", "import", winpath, NULL};
            run(import, 1, ntlog, 60);
            unlink(to);
        }
        close(in);
    }
    closedir(dir);
    rmdir(C_DRIVE "/Windows/Temp/Arctic");
}

/* How good a card is as the default output, and which of its devices: an
 * analog or USB output first, then HDMI/DisplayPort with a monitor on it,
 * then any other that plays. 0: none plays (a webcam's microphone, say). */
static int sound_card_rank(int card, int *device)
{
    char path[PATH_MAX], line[256];
    int rank = 0, monitor = 0, hdmi_device = -1;
    DIR *dir;
    struct dirent *e;

    /* the loopbacks are never the default: the one the Bluetooth driver plays
     * headphones from, and the software sound cards' (winealsa's "Virtual") */
    snprintf(path, sizeof(path), "/proc/asound/card%d/id", card);
    read_line(path, line, sizeof(line));
    if (!strcmp(line, BLUETOOTH_CARD_ID) || !strcmp(line, "Virtual"))
        return 0;
    snprintf(path, sizeof(path), "/proc/asound/card%d", card);
    if (!(dir = opendir(path)))
        return 0;
    while ((e = readdir(dir))) {
        size_t len = strlen(e->d_name);
        int digital = 0;
        FILE *f;

        if (!strncmp(e->d_name, "eld#", 4)) {
            /* HDMI: a monitor that takes sound is there */
            snprintf(path, sizeof(path), "/proc/asound/card%d/%s", card, e->d_name);
            if ((f = fopen(path, "re"))) {
                while (fgets(line, sizeof(line), f))
                    if (!strncmp(line, "monitor_present", 15) && strchr(line, '1'))
                        monitor = 1;
                fclose(f);
            }
            continue;
        }
        if (strncmp(e->d_name, "pcm", 3) || e->d_name[len - 1] != 'p')
            continue;
        snprintf(path, sizeof(path), "/proc/asound/card%d/%s/info", card, e->d_name);
        if ((f = fopen(path, "re"))) {
            while (fgets(line, sizeof(line), f))
                if (!strncmp(line, "name:", 5) && (strstr(line, "HDMI") || strstr(line, "DP")))
                    digital = 1;
            fclose(f);
        }
        int dev = atoi(e->d_name + 3);
        if (!digital) {
            if (rank < 3 || dev < *device)
                *device = dev;
            rank = 3;
        }
        else if (hdmi_device < 0 || dev < hdmi_device)
            hdmi_device = dev;
    }
    closedir(dir);
    if (rank == 3 || hdmi_device < 0)
        return rank;
    *device = hdmi_device;
    return monitor ? 2 : 1;
}

/* The volume Windows programs hear is the endpoint's, applied in software by
 * mmdevapi as Windows' audio engine does, and 100% there is the card at full,
 * as with the card's Windows driver. alsactl init leaves Master at -20 dB, so
 * the main playback controls go to 0 dB (their top, when that is lower) and
 * are unmuted; a card without one of them just has nothing to set. */
static void raise_playback(int card)
{
    static const char *const controls[] = {"Master", "PCM", "Speaker", "Headphone", "Front"};
    char number[12];

    snprintf(number, sizeof(number), "%d", card);
    for (size_t i = 0; i < sizeof(controls) / sizeof(controls[0]); i++) {
        char *argv[] = {"/usr/bin/amixer", "-q", "-c", number, "sset", (char *)controls[i], "0dB", "unmute", NULL};
        run(argv, 0, -1, 5);
    }
}

/* Sound: every card's mixer to sensible levels (the kernel leaves them
 * muted), and the best one as ALSA's default, which is what Windows
 * programs play to. The config lies on /run; /etc/asound.conf points to it. */
static void setup_sound(void)
{
    char *init[] = {"/usr/bin/alsactl", "init", NULL};
    char conf[160], name[64], path[PATH_MAX];
    int best = -1, best_rank = 0, best_device = 0;

    run(init, 0, hostlog, 20);
    for (int card = 0; card < 32; card++) {
        snprintf(path, sizeof(path), "/proc/asound/card%d", card);
        if (!access(path, F_OK))
            raise_playback(card);
    }
    for (int card = 0; card < 32; card++) {
        int device = 0, rank = sound_card_rank(card, &device);
        if (rank > best_rank) {
            best = card;
            best_rank = rank;
            best_device = device;
        }
    }
    if (best < 0) {
        say("sound: no card plays");
        return;
    }
    snprintf(path, sizeof(path), "/proc/asound/card%d/id", best);
    read_line(path, name, sizeof(name));
    say("sound: card %d (%s), device %d", best, name, best_device);
    int n = snprintf(conf, sizeof(conf), "defaults.pcm.card %d\ndefaults.pcm.device %d\ndefaults.ctl.card %d\n",
                     best, best_device, best);
    write_whole("/run/arctic/asound.conf", conf, (size_t)n);
}

static void make_dir(const char *path, mode_t mode, int nt_owned)
{
    mkdir(path, mode);
    if (nt_owned)
        chown(path, nt_uid, nt_gid);
}

/* RegBack, as Windows keeps one in config\RegBack: the hives of the last
 * start that came up. wineserver replaces a hive by renaming a new file over
 * it; when the power goes before that reaches the disk, the check of C:
 * at the next start can drop both names, and Wine would start with an empty
 * registry: Windows 10's defaults, Wine's own shell32 in place of
 * ReactOS', no explorer. */
#define REG_BACK REG_DIR "/RegBack"
static const char *const hives[] = {"system.reg", "user.reg", "userdef.reg"};
static int arctic_registry; /* the registry this start came up with is Arctic's */
static int hives_restored;  /* a hive of this start came back from RegBack */

static int copy_whole(const char *from, const char *to)
{
    char buf[65536];
    ssize_t n = 0;
    int in = open(from, O_RDONLY | O_CLOEXEC), out = -1, ok = 0;

    if (in >= 0 && (out = open(to, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)) >= 0) {
        while ((n = read(in, buf, sizeof(buf))) > 0)
            if (write(out, buf, (size_t)n) != n)
                break;
        ok = n == 0 && !fsync(out);
    }
    if (out >= 0)
        close(out);
    if (in >= 0)
        close(in);
    return ok ? 0 : -1;
}

static void restore_hives(void)
{
    char path[256], back[256];
    struct stat st;

    for (size_t i = 0; i < sizeof(hives) / sizeof(*hives); i++) {
        snprintf(path, sizeof(path), "%s/%s", REG_DIR, hives[i]);
        snprintf(back, sizeof(back), "%s/%s", REG_BACK, hives[i]);
        if ((!stat(path, &st) && st.st_size > 0) || stat(back, &st) || !st.st_size)
            continue;
        if (copy_whole(back, path))
            say("registry: %s could not come back from RegBack: %s", hives[i], strerror(errno));
        else {
            chown(path, nt_uid, nt_gid);
            say("registry: %s was lost, it came back from RegBack", hives[i]);
            hives_restored = 1;
        }
    }
    /* RegBack may be from before an update the lost hives had: the stamp of
     * the Wine its hives were made with comes back with them, and only a
     * RegBack older than the update runs the update of the registry again.
     * A RegBack without a stamp (made before it kept one) runs it as well:
     * after a plain power cut that showed "Working on updates" when there
     * was none, and put Arctic's defaults over the user's settings. */
    if (hives_restored && copy_whole(REG_BACK "/.update-timestamp", REG_DIR "/.update-timestamp"))
        unlink(REG_DIR "/.update-timestamp");
    else if (hives_restored)
        chown(REG_DIR "/.update-timestamp", nt_uid, nt_gid);
}

/* once the desktop is up: these hives work */
static void back_up_hives(void)
{
    char path[256], back[256], next[264];

    make_dir(REG_BACK, 0755, 1);
    for (size_t i = 0; i < sizeof(hives) / sizeof(*hives); i++) {
        snprintf(path, sizeof(path), "%s/%s", REG_DIR, hives[i]);
        snprintf(back, sizeof(back), "%s/%s", REG_BACK, hives[i]);
        snprintf(next, sizeof(next), "%s.new", back);
        if (!copy_whole(path, next) && !rename(next, back))
            chown(back, nt_uid, nt_gid);
        else
            unlink(next);
    }
    /* and which Wine they were made with (restore_hives) */
    if (!copy_whole(REG_DIR "/.update-timestamp", REG_BACK "/.update-timestamp.new") &&
        !rename(REG_BACK "/.update-timestamp.new", REG_BACK "/.update-timestamp"))
        chown(REG_BACK "/.update-timestamp", nt_uid, nt_gid);
    else {
        unlink(REG_BACK "/.update-timestamp.new");
        unlink(REG_BACK "/.update-timestamp");
    }
    say("registry: backed up to RegBack");
}

/* Wine's settings are in Software\Arctic\Runtime of HKLM and HKCU, WineDbg
 * in it is Debugger, and the buses it installs have Arctic's names in the
 * Device Manager (ci/wine-names.pl). A registry made before has them moved
 * here, in the text of the hives, before wineserver loads them: the drives,
 * the DLL overrides ReactOS' shell lives by and the rest stay as they were.
 * Only a registry behind this Wine (its stamp is not wine.inf's) is read;
 * a hive is kept as it was in RegBack before it is written. */
static const char *const wine_keys[][2] = {
    {"[Software\\\\Wine\\\\WineDbg", "[Software\\\\Arctic\\\\Runtime\\\\Debugger"},
    {"[Software\\\\Wine", "[Software\\\\Arctic\\\\Runtime"},
    {"[Software\\\\Wow6432Node\\\\Wine\\\\WineDbg", "[Software\\\\Wow6432Node\\\\Arctic\\\\Runtime\\\\Debugger"},
    {"[Software\\\\Wow6432Node\\\\Wine", "[Software\\\\Wow6432Node\\\\Arctic\\\\Runtime"},
    {"[Software\\\\Microsoft\\\\Speech\\\\Voices\\\\Tokens\\\\Wine Default Voice",
     "[Software\\\\Microsoft\\\\Speech\\\\Voices\\\\Tokens\\\\Arctic Default Voice"},
    {"[Software\\\\Wow6432Node\\\\Microsoft\\\\Speech\\\\Voices\\\\Tokens\\\\Wine Default Voice",
     "[Software\\\\Wow6432Node\\\\Microsoft\\\\Speech\\\\Voices\\\\Tokens\\\\Arctic Default Voice"},
    {"[Software\\\\Classes\\\\WINEDBROWPRX.", "[Software\\\\Classes\\\\DBROWPRX."},
    {"[Software\\\\Classes\\\\WINEDBRSTPRX.", "[Software\\\\Classes\\\\DBRSTPRX."},
};
/* keys that go with all under them: kernelbase's zone names nothing reads,
 * winecfg's DPI setting (winecfg is not in Arctic) */
static const char *const wine_dropped[] = {
    "[Software\\\\Wine\\\\Time Zones",
    "[Software\\\\Wow6432Node\\\\Wine\\\\Time Zones",
    "[Software\\\\Arctic\\\\Runtime\\\\Time Zones",
    "[Software\\\\Wow6432Node\\\\Arctic\\\\Runtime\\\\Time Zones",
    "[Software\\\\Microsoft\\\\Windows NT\\\\CurrentVersion\\\\Image File Execution Options\\\\winecfg.exe",
    "[Software\\\\Wow6432Node\\\\Microsoft\\\\Windows NT\\\\CurrentVersion\\\\Image File Execution Options\\\\winecfg.exe",
};
/* the ProgIDs the CLSIDs of msdaps name, and the start of the name changed */
static const char *const wine_progids[][2] = {
    {"@=\"WINEDBROWPRX.", "@=\"DBROWPRX."},
    {"@=\"WINEDBRSTPRX.", "@=\"DBRSTPRX."},
};

static int wine_key_dropped(const char *line)
{
    for (size_t i = 0; i < sizeof(wine_dropped) / sizeof(*wine_dropped); i++) {
        size_t n = strlen(wine_dropped[i]);
        if (!strncasecmp(line, wine_dropped[i], n) && (line[n] == ']' || line[n] == '\\'))
            return 1;
    }
    return 0;
}
/* what the devices and services of the buses say, under System; the first
 * four are the whole value, the rest its start */
static const char *const wine_device_names[][2] = {
    {"=\"Wine HID compatible device\"", "=\"HID Input Device\""},
    {"=\"Wine HID device\"", "=\"HID-compliant device\""},
    {"=\"Wine XInput compatible device\"", "=\"XINPUT compatible HID device\""},
    {"=\"Wine\"", "=\"Arctic\""},
    {"=\"Wine HID", "=\"Arctic HID"},
    {"=\"Wine USB", "=\"Arctic USB"},
    {"=\"Wine Bluetooth", "=\"Arctic Bluetooth"},
    {"=\"Wine XInput", "=\"Arctic XInput"},
};
static const char *const wine_device_values[] = {"\"DeviceDesc\"", "\"Mfg\"", "\"DisplayName\"", "\"Description\""};

/* The drivers and their host, and the programs and libraries named after
 * Wine (wineboot, winevulkan, winewayland.drv...), are Windows'
 * (ci/wine-names.pl): winebus,
 * WineBus, WINEBUS... are winbus, WinBus, WINBUS (winedbg and wineusb are
 * windowsdbg, windowsusb), in keys and in values (Wine writes multi-strings
 * as str(7):"..." text), and so are the root devices of the buses
 * (ROOT\WINE\ is ROOT\WIN\, ##?#ROOT#WINE# is ##?#ROOT#WIN#). A new string, or
 * NULL when the line has none of them. */
static char *driver_names(const char *line)
{
    static const char *const words[] = {"bus", "hid", "usb", "bth", "xinput", "device", "plugplay", "_comp_",
                                        "boot", "dbg", "browser", "file", "mine", "path", "menubuilder", "console",
                                        "msibuilder", "d3d", "vulkan", "wayland", "dmo", "mapi"};
    size_t len = strlen(line), o = 0;
    char *out = NULL;

    for (size_t i = 0; i < len; i++) {
        int hit = 0, full = 0;
        if (!strncasecmp(line + i, "wine", 4)) {
            for (size_t w = 0; w < sizeof(words) / sizeof(*words) && !hit; w++)
                if ((hit = !strncasecmp(line + i + 4, words[w], strlen(words[w]))))
                    /* windbg is Microsoft's debugger, winusb.sys the WinUSB
                     * driver: those two are "windows", the rest "win" */
                    full = !strcmp(words[w], "dbg") || !strcmp(words[w], "usb");
            /* ROOT\WINE\ of a key or a value, ROOT#WINE# of a device's path */
            if (!hit && i >= 6 && !strncasecmp(line + i - 6, "root\\\\", 6) && !strncmp(line + i + 4, "\\\\", 2))
                hit = 1;
            if (!hit && i >= 5 && !strncasecmp(line + i - 5, "root#", 5) && line[i + 4] == '#')
                hit = 1;
        }
        if (hit && !out) {
            if (!(out = malloc(len * 2 + 1)))
                return NULL;
            memcpy(out, line, i);
            o = i;
        }
        if (hit) {
            int upper = !strncmp(line + i, "WINE", 4), lower = !strncmp(line + i, "wine", 4);
            const char *as = full ? (upper ? "WINDOWS" : lower ? "windows" : "Windows")
                                  : (upper ? "WIN" : lower ? "win" : "Win");
            memcpy(out + o, as, strlen(as));
            o += strlen(as);
            i += 3;
        } else if (out)
            out[o++] = line[i];
    }
    if (out)
        out[o] = 0;
    return out;
}

/* the line, with a key of Wine's as Arctic's; 1 when it changed */
static int rename_wine_keys_line(const char *line, int in_system, FILE *out)
{
    if (line[0] == '[') {
        for (size_t i = 0; i < sizeof(wine_keys) / sizeof(*wine_keys); i++) {
            size_t n = strlen(wine_keys[i][0]);
            /* a whole name, or the start of one ("WINEDBROWPRX.") */
            if (!strncasecmp(line, wine_keys[i][0], n) &&
                (line[n] == ']' || line[n] == '\\' || wine_keys[i][0][n - 1] == '.')) {
                fprintf(out, "%s%s", wine_keys[i][1], line + n);
                return 1;
            }
        }
    } else if (line[0] == '@') {
        for (size_t i = 0; i < sizeof(wine_progids) / sizeof(*wine_progids); i++) {
            size_t n = strlen(wine_progids[i][0]);
            if (!strncmp(line, wine_progids[i][0], n)) {
                fprintf(out, "%s%s", wine_progids[i][1], line + n);
                return 1;
            }
        }
    } else if (in_system) {
        for (size_t v = 0; v < sizeof(wine_device_values) / sizeof(*wine_device_values); v++) {
            size_t name = strlen(wine_device_values[v]);
            if (strncmp(line, wine_device_values[v], name))
                continue;
            const char *data = line + name;
            for (size_t i = 0; i < sizeof(wine_device_names) / sizeof(*wine_device_names); i++) {
                size_t n = strlen(wine_device_names[i][0]);
                if (strncmp(data, wine_device_names[i][0], n) || (i < 4 && data[n] != '\n' && data[n]))
                    continue;
                fprintf(out, "%.*s%s%s", (int)name, line, wine_device_names[i][1], data + n);
                return 1;
            }
        }
    }
    fputs(line, out);
    return 0;
}

/* Wine's keys first (Software\Wine\WineDbg is ...\Debugger, not WindowsDbg),
 * then the names of the drivers and programs */
static int rename_wine_line(const char *line, int in_system, FILE *out)
{
    char *mid = NULL, *renamed;
    size_t size = 0;
    FILE *m = open_memstream(&mid, &size);
    int moved;

    if (!m)
        return rename_wine_keys_line(line, in_system, out);
    moved = rename_wine_keys_line(line, in_system, m);
    fclose(m);
    renamed = driver_names(mid);
    fputs(renamed ? renamed : mid, out);
    moved = moved || renamed;
    free(renamed);
    free(mid);
    return moved;
}

static void rename_wine_keys(void)
{
    char stamp[32] = "", path[256], tmp[264];
    struct stat inf;

    read_line(REG_DIR "/.update-timestamp", stamp, sizeof(stamp));
    if (stat("/usr/share/nt/nt.inf", &inf) || strtoull(stamp, NULL, 10) == (unsigned long long)inf.st_mtime)
        return;
    for (size_t i = 0; i < sizeof(hives) / sizeof(*hives); i++) {
        char *line = NULL;
        size_t cap = 0;
        int in_system = 0, dropping = 0, moved = 0, ok;
        FILE *in, *out;

        snprintf(path, sizeof(path), "%s/%s", REG_DIR, hives[i]);
        snprintf(tmp, sizeof(tmp), "%s.rename", path);
        if (!(in = fopen(path, "re")))
            continue;
        if (!(out = fopen(tmp, "we"))) {
            fclose(in);
            continue;
        }
        while (getline(&line, &cap, in) > 0) {
            if (line[0] == '[') {
                in_system = !strncasecmp(line, "[System\\\\", 9);
                if ((dropping = wine_key_dropped(line)))
                    moved++;
            }
            if (!dropping)
                moved += rename_wine_line(line, in_system, out);
        }
        free(line);
        ok = !ferror(in) && !fflush(out) && !fsync(fileno(out));
        fclose(in);
        ok = !fclose(out) && ok;
        /* the hive as it was stays in RegBack as <hive>.wine, once */
        char before[280];
        make_dir(REG_BACK, 0755, 1);
        snprintf(before, sizeof(before), "%s/%s.wine", REG_BACK, hives[i]);
        if (moved && ok && access(before, F_OK) && copy_whole(path, before))
            ok = 0;
        if (moved && ok && !rename(tmp, path)) {
            chown(path, nt_uid, nt_gid);
            say("registry: %d keys and names of Wine's in %s are Arctic's", moved, hives[i]);
        } else
            unlink(tmp);
    }
}

/* The prefix directory holds only what Wine needs outside C:. Registry
 * hives live on C: like in Windows, and wineserver writes them there: the
 * prefix only links to them (a hive is replaced whole, next to its target).
 * There is no Z: drive. */
/* The displays dwm.exe needs: every GPU that can drive a monitor (PCI class
 * 03, but for 0302, a "3D controller" with no outputs: a laptop's NVIDIA
 * behind Intel's screen) has its driver's DRM card. A desktop PC's NVIDIA
 * or AMD card is waited for; with no such GPU found, every driver is. */
static int display_cards_ready(void)
{
    DIR *dir = opendir("/sys/bus/pci/devices");
    struct dirent *de;
    int gpus = 0, ready = 0;

    while (dir && (de = readdir(dir))) {
        char path[PATH_MAX], class[16] = "";
        if (de->d_name[0] == '.')
            continue;
        snprintf(path, sizeof(path), "/sys/bus/pci/devices/%s/class", de->d_name);
        read_line(path, class, sizeof(class));
        if (strncmp(class, "0x03", 4) || !strncmp(class, "0x0302", 6))
            continue;
        gpus++;
        snprintf(path, sizeof(path), "/sys/bus/pci/devices/%s/drm", de->d_name);
        DIR *drm = opendir(path);
        struct dirent *ce;
        while (drm && (ce = readdir(drm)))
            if (!strncmp(ce->d_name, "card", 4)) {
                ready++;
                break;
            }
        if (drm)
            closedir(drm);
    }
    if (dir)
        closedir(dir);
    return gpus && ready == gpus;
}

static void wait_for_display(void)
{
    double t0 = uptime();

    while (access(HARDWARE_SETTLED, F_OK) && !display_cards_ready() && uptime() - t0 < 60)
        usleep(20000);
    say("display ready in %.1f s (%s)", uptime(), access(HARDWARE_SETTLED, F_OK) ? "every display GPU's card" : "all hardware");
}

/* Wine's shared image cache (WINE_IMAGE_CACHE, Wine 0059) keeps a copy of
 * every image it could not map from its file, laid out as it is mapped:
 * Chromium's and Electron's DLLs, 200-300 MB each, in /run, that is in
 * memory. Nothing took them out: after a day 1.1 GB of 2 GB were images of
 * programs long closed. Every three minutes, at the lowest priority, the
 * copies no process maps any more go (not one written in the last two
 * minutes: a process may be about to map it). One loaded again is written
 * again, as the first time. */
#define IMAGE_CACHE PREFIX "/imagecache"

static int name_listed(char **names, size_t count, const char *name)
{
    for (size_t i = 0; i < count; i++)
        if (!strcmp(names[i], name))
            return 1;
    return 0;
}

static void sweep_image_cache(void)
{
    char **used = NULL, path[64], line[4096];
    size_t used_count = 0, used_size = 0;
    time_t now = time(NULL);
    struct dirent *de;
    DIR *dir;

    if (!(dir = opendir("/proc")))
        return;
    while ((de = readdir(dir))) {
        FILE *maps;

        if (de->d_name[0] < '0' || de->d_name[0] > '9')
            continue;
        snprintf(path, sizeof(path), "/proc/%s/maps", de->d_name);
        if (!(maps = fopen(path, "re")))
            continue;
        while (fgets(line, sizeof(line), maps)) {
            char *name = strstr(line, IMAGE_CACHE "/"), *end;

            if (!name)
                continue;
            name += sizeof(IMAGE_CACHE);
            if ((end = strpbrk(name, " \n")))
                *end = 0; /* and " (deleted)" */
            if (!*name || name_listed(used, used_count, name))
                continue;
            if (used_count == used_size) {
                size_t size = used_size ? used_size * 2 : 64;
                char **more = realloc(used, size * sizeof(*more));

                if (!more)
                    break;
                used = more;
                used_size = size;
            }
            if (!(used[used_count] = strdup(name)))
                break;
            used_count++;
        }
        fclose(maps);
    }
    closedir(dir);

    if ((dir = opendir(IMAGE_CACHE))) {
        while ((de = readdir(dir))) {
            struct stat st;

            if (de->d_name[0] == '.' || name_listed(used, used_count, de->d_name))
                continue;
            if (fstatat(dirfd(dir), de->d_name, &st, AT_SYMLINK_NOFOLLOW) || now - st.st_mtime < 120)
                continue;
            unlinkat(dirfd(dir), de->d_name, 0);
        }
        closedir(dir);
    }
    for (size_t i = 0; i < used_count; i++)
        free(used[i]);
    free(used);
}

static void start_image_cache_sweep(void)
{
    struct sched_param param = {0};

    /* the kernel lays images out itself (fs/ntimage.c): the cache in /run is
     * left for a kernel without it */
    say("images: %s", access("/dev/ntimage", F_OK) ? "copied to /run/nt/imagecache"
                                                   : "laid out by the kernel (/dev/ntimage)");
    if (fork())
        return;
    sched_setscheduler(0, SCHED_IDLE, &param);
    for (;;) {
        sleep(180);
        sweep_image_cache();
    }
}

static void prepare_nt(void)
{
    char from[256], to[256];

    make_dir(PREFIX, 0700, 1);
    make_dir(PREFIX "/home", 0700, 1);
    make_dir(PREFIX "/xdg", 0700, 1);
    make_dir(PREFIX "/dosdevices", 0755, 1);
    make_dir(EJECT_DIR, 0755, 1);
    make_dir("/run/arctic/hold", 0755, 1); /* mountmgr.sys: volumes a program has locked */
    make_dir("/run/arctic/disks", 0755, 0); /* arctic-volume: the USB disks programs may write */
    make_dir(POWER_DIR, 0755, 1);
    make_dir(TIME_DIR, 0755, 1);
    if (symlink(C_DRIVE, PREFIX "/dosdevices/c:") && errno != EEXIST)
        say("dosdevices/c: %s", strerror(errno));
    lchown(PREFIX "/dosdevices/c:", nt_uid, nt_gid);
    /* NVIDIA's driver writes no cache at all into a directory that is not
     * there (Mesa makes its own); the profile itself comes with wineboot */
    make_dir(NVIDIA_CACHE, 0755, 1);
    make_dir(MESA_CACHE, 0755, 1);
    restore_hives();
    rename_wine_keys();
    for (size_t i = 0; i < sizeof(hives) / sizeof(*hives); i++) {
        snprintf(from, sizeof(from), "%s/%s", REG_DIR, hives[i]);
        snprintf(to, sizeof(to), "%s/%s", PREFIX, hives[i]);
        if (symlink(from, to) && errno != EEXIST)
            say("%s: %s", to, strerror(errno));
        lchown(to, nt_uid, nt_gid);
    }
    /* the prefix's version on C: too: wineboot brings the registry up to a
     * new Wine once (an update brings one), not at every start after it */
    if (symlink(REG_DIR "/.update-timestamp", PREFIX "/.update-timestamp") && errno != EEXIST)
        say(".update-timestamp: %s", strerror(errno));
    lchown(PREFIX "/.update-timestamp", nt_uid, nt_gid);
}

/* The clock, as Windows keeps it. The PC's real-time clock holds local time
 * (Windows writes it so; the kernel read it as UTC, and the time was hours
 * off: the browser's sign-in to a site failed with "400"). It is read in
 * the system's time zone, C:\Windows\System32\config\Host\timezone ("Europe/
 * Warsaw"; Kyiv when there is none).
 *
 * Programs get no TZ: /etc/localtime (a link in the image) is LOCALTIME, a
 * link to the zone's file. glibc looks at that file again whenever it changes
 * (TZ named one file for good), and so do wineserver's time zone bias and
 * ntdll's zone: the Date and Time page changes the zone of every program
 * while they run, as in Windows. ntdll names the zone by the file's name
 * (Europe/Kyiv) through Arctic\Runtime\Time Zones\TZ Mapping. */
#define LOCALTIME "/run/arctic/localtime"
#define DEFAULT_ZONE "Europe/Kyiv"

static int zone_valid(const char *zone)
{
    char path[160];

    if (!zone[0] || strspn(zone, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_/+-0123456789") != strlen(zone) ||
        strstr(zone, "..") || zone[0] == '/' || strlen(zone) > 64)
        return 0;
    snprintf(path, sizeof(path), "/usr/share/zoneinfo/%s", zone);
    return !access(path, R_OK);
}

/* where the host keeps a setting of the clock: on C: when C: keeps what is
 * written, else for this session */
static void time_state_path(const char *name, char *path, size_t size)
{
    snprintf(path, size, "%s/%s", c_on_disk ? HOST_STATE : TIME_DIR, name);
}

static void read_time_state(const char *name, char *value, size_t size)
{
    char path[PATH_MAX];

    value[0] = 0;
    time_state_path(name, path, sizeof(path));
    read_line(path, value, size);
}

static void write_time_state(const char *name, const char *value)
{
    char path[PATH_MAX], line[256];

    time_state_path(name, path, sizeof(path));
    snprintf(line, sizeof(line), "%s\n", value);
    write_whole(path, line, strlen(line));
}

/* the system's zone, now and for every program */
static int apply_zone(const char *zone)
{
    char path[160], env[176];

    if (!zone_valid(zone))
        return -1;
    snprintf(path, sizeof(path), "/usr/share/zoneinfo/%s", zone);
    mkdir("/run/arctic", 0755);
    unlink(LOCALTIME ".new");
    if (symlink(path, LOCALTIME ".new") || rename(LOCALTIME ".new", LOCALTIME)) {
        say("time zone %s: %s", zone, strerror(errno));
        return -1;
    }
    snprintf(tz_env, sizeof(tz_env), "ARCTIC_TIME_ZONE=%s", zone);
    /* arctic-init's own clock: TZ, whose name changes with the zone */
    snprintf(env, sizeof(env), ":%s", path);
    setenv("TZ", env, 1);
    tzset();
    return 0;
}

static void set_clock(void)
{
    char zone[96] = "";
    struct rtc_time rtc;
    struct tm tm = {0};
    int fd;

    mkdir("/run/arctic", 0755);
    mkdir(TIME_DIR, 0755);
    read_line(HOST_STATE "/timezone", zone, sizeof(zone));
    if (zone[0] && !zone_valid(zone)) {
        say("time zone %s: no such zone", zone);
        zone[0] = 0;
    }
    if (!zone[0])
        read_line(TIME_DIR "/timezone", zone, sizeof(zone));
    if (!zone_valid(zone))
        snprintf(zone, sizeof(zone), "%s", DEFAULT_ZONE);
    apply_zone(zone);

    if ((fd = open("/dev/rtc0", O_RDONLY | O_CLOEXEC)) < 0)
        return;
    if (!ioctl(fd, RTC_RD_TIME, &rtc)) {
        tm.tm_sec = rtc.tm_sec;
        tm.tm_min = rtc.tm_min;
        tm.tm_hour = rtc.tm_hour;
        tm.tm_mday = rtc.tm_mday;
        tm.tm_mon = rtc.tm_mon;
        tm.tm_year = rtc.tm_year;
        tm.tm_isdst = -1;
        struct timeval tv = {.tv_sec = mktime(&tm)};
        if (tv.tv_sec > 0 && !settimeofday(&tv, NULL))
            say("clock from the real-time clock as local time (%s)", tz_env + 17);
    }
    close(fd);
}

/* The real-time clock in local time, as Windows writes it: when the time
 * was set by hand */
static void write_rtc(time_t now)
{
    struct rtc_time rtc = {0};
    struct tm tm;
    int fd;

    if (!localtime_r(&now, &tm) || (fd = open("/dev/rtc0", O_RDONLY | O_CLOEXEC)) < 0)
        return;
    rtc.tm_sec = tm.tm_sec;
    rtc.tm_min = tm.tm_min;
    rtc.tm_hour = tm.tm_hour;
    rtc.tm_mday = tm.tm_mday;
    rtc.tm_mon = tm.tm_mon;
    rtc.tm_year = tm.tm_year;
    if (ioctl(fd, RTC_SET_TIME, &rtc))
        say("real-time clock: %s", strerror(errno));
    close(fd);
}

/* the time server, "off" when the clock is not set from the network
 * ("Установлювати час автоматично" of the Date and Time page) */
static void time_server(char *server, size_t size)
{
    read_time_state("time-server", server, size);
    if (!server[0])
        snprintf(server, size, "time.windows.com");
}

/* One SNTP question: 0 and the server's time, or -1 and why */
static int sntp_query(const char *server, struct timeval *tv, const char **why)
{
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_DGRAM}, *ai = NULL;
    unsigned char packet[48] = {0x1b}; /* client, version 3 */
    struct timeval wait = {3, 0};
    int s, ret = -1;

    *why = "no-server";
    if (getaddrinfo(server, "123", &hints, &ai) || !ai)
        return -1;
    *why = "no-answer";
    if ((s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0)) >= 0) {
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
        if (sendto(s, packet, sizeof(packet), 0, ai->ai_addr, ai->ai_addrlen) == sizeof(packet) &&
            recv(s, packet, sizeof(packet), 0) == sizeof(packet)) {
            /* the transmit time: seconds since 1900, then a binary fraction */
            uint32_t sec = (uint32_t)packet[40] << 24 | packet[41] << 16 | packet[42] << 8 | packet[43];
            uint32_t frac = (uint32_t)packet[44] << 24 | packet[45] << 16 | packet[46] << 8 | packet[47];
            if (sec) {
                tv->tv_sec = (time_t)sec - 2208988800u;
                tv->tv_usec = (suseconds_t)((uint64_t)frac * 1000000 >> 32);
                ret = 0;
            }
        }
        close(s);
    }
    freeaddrinfo(ai);
    return ret;
}

/* the clock set from the server: its offset in milliseconds, kept with when */
static int sntp_set(const char *server, long *offset_ms, const char **why)
{
    struct timeval tv, now;
    char line[160];

    if (sntp_query(server, &tv, why))
        return -1;
    gettimeofday(&now, NULL);
    if (settimeofday(&tv, NULL)) {
        *why = "not-allowed";
        return -1;
    }
    *offset_ms = (long)(tv.tv_sec - now.tv_sec) * 1000 + (long)(tv.tv_usec - now.tv_usec) / 1000;
    snprintf(line, sizeof(line), "%lld %s", (long long)tv.tv_sec, server);
    write_time_state("time-synced", line);
    say("clock from %s, %+ld ms", server, *offset_ms);
    return 0;
}

/* The zone where the machine is, by its address on the Internet: what
 * ip-api.com says (plain HTTP, its free service). Only when "Установлювати
 * часовий пояс автоматично" is on. */
static int detect_zone(char *zone, size_t size)
{
    static const char request[] = "GET /line/?fields=status,timezone HTTP/1.0\r\nHost: ip-api.com\r\n"
                                  "User-Agent: Arctic\r\nConnection: close\r\n\r\n";
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *ai = NULL;
    struct timeval wait = {5, 0};
    char reply[2048], *body, *line;
    size_t got = 0;
    ssize_t n;
    int s;

    zone[0] = 0;
    if (getaddrinfo("ip-api.com", "80", &hints, &ai) || !ai)
        return -1;
    if ((s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)) < 0) {
        freeaddrinfo(ai);
        return -1;
    }
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &wait, sizeof(wait));
    if (!connect(s, ai->ai_addr, ai->ai_addrlen) && write(s, request, sizeof(request) - 1) == sizeof(request) - 1)
        while (got < sizeof(reply) - 1 && (n = read(s, reply + got, sizeof(reply) - 1 - got)) > 0)
            got += n;
    close(s);
    freeaddrinfo(ai);
    reply[got] = 0;
    /* the body: "success", then the zone */
    if (!(body = strstr(reply, "\r\n\r\n")) || strncmp(body + 4, "success", 7))
        return -1;
    line = body + 4 + 7;
    line += strspn(line, "\r\n");
    line[strcspn(line, "\r\n")] = 0;
    if (!zone_valid(line))
        return -1;
    snprintf(zone, size, "%s", line);
    return 0;
}

/* the zone found, kept and in use */
static int set_zone(const char *zone)
{
    if (apply_zone(zone))
        return -1;
    write_time_state("timezone", zone);
    say("time zone: %s", zone);
    return 0;
}

/* Then the time from the network, as Windows' time service takes it from
 * time.windows.com (SNTP), or from the server the Date and Time page names,
 * unless it says not to. The real-time clock is left as it is: Windows,
 * next to Arctic, keeps it. The zone too, when it is found automatically.
 * In the background, while the network comes. */
static void sync_time(void)
{
    char server[128], auto_zone[16];
    const char *why = "";
    long offset;
    int synced = 0;

    time_server(server, sizeof(server));
    read_time_state("timezone-auto", auto_zone, sizeof(auto_zone));
    if (!strcmp(server, "off") && strcmp(auto_zone, "on"))
        return;
    if (fork())
        return;
    for (int attempt = 0; attempt < 24; attempt++) {
        if (attempt)
            sleep(5);
        if (!strcmp(server, "off") || !sntp_set(server, &offset, &why)) {
            synced = 1;
            break;
        }
        if (!strcmp(why, "not-allowed"))
            break;
    }
    if (!synced)
        say("no time from %s (%s)", server, why);
    if (!strcmp(auto_zone, "on")) {
        char zone[96];
        for (int attempt = 0; attempt < 6; attempt++) {
            if (attempt)
                sleep(5);
            if (!detect_zone(zone, sizeof(zone))) {
                if (strcmp(zone, tz_env + 17))
                    set_zone(zone);
                break;
            }
        }
    }
    _exit(synced ? 0 : 1);
}

/* The answer the Date and Time page waits for, written whole before it appears */
static void time_answer(const char *text)
{
    int fd = open(TIME_DIR "/.result", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);

    if (fd < 0)
        return;
    if (write(fd, text, strlen(text)) < 0)
        say("time: %s", strerror(errno));
    fchown(fd, nt_uid, nt_gid);
    close(fd);
    rename(TIME_DIR "/.result", TIME_DIR "/result");
}

/* What the Date and Time page (timedate.cpl) asks the host, one line in
 * TIME_DIR/request:
 *   state                   the settings: server=, zone=, zone-auto=, synced=
 *   set SECONDS             the time, in seconds since 1970 (UTC), by hand
 *   zone NAME               the zone, a name of the tz database
 *   sync SERVER             the time from that server now
 *   auto SERVER|off         the clock set from that server at every start
 *   zone-auto on|off        the zone found by the address at every start
 *   zone-detect             the zone found now
 * The answer: "done ..." or "refused why". */
static void serve_time(void)
{
    char request[256] = "", answer[512];
    const char *why = "";

    if (access(TIME_DIR "/request", F_OK))
        return;
    read_line(TIME_DIR "/request", request, sizeof(request));
    unlink(TIME_DIR "/request");

    if (!strcmp(request, "state")) {
        char server[128], zone[96], zone_auto[16], synced[192];
        time_server(server, sizeof(server));
        snprintf(zone, sizeof(zone), "%s", tz_env + 17);
        read_time_state("timezone-auto", zone_auto, sizeof(zone_auto));
        read_time_state("time-synced", synced, sizeof(synced));
        snprintf(answer, sizeof(answer), "done server=%s\nzone=%s\nzone-auto=%s\nsynced=%s\n", server, zone,
                 strcmp(zone_auto, "on") ? "off" : "on", synced);
        time_answer(answer);
    } else if (!strncmp(request, "set ", 4)) {
        long long seconds = strtoll(request + 4, NULL, 10);
        struct timeval tv = {.tv_sec = (time_t)seconds};
        if (seconds < 946684800LL || settimeofday(&tv, NULL)) {
            time_answer("refused bad-time\n");
            return;
        }
        write_rtc(tv.tv_sec);
        say("time set by hand");
        time_answer("done\n");
    } else if (!strncmp(request, "zone ", 5)) {
        time_answer(set_zone(request + 5) ? "refused bad-zone\n" : "done\n");
    } else if (!strncmp(request, "sync ", 5)) {
        long offset = 0;
        if (sntp_set(request + 5, &offset, &why)) {
            snprintf(answer, sizeof(answer), "refused %s\n", why);
            time_answer(answer);
            return;
        }
        snprintf(answer, sizeof(answer), "done %ld\n", offset);
        time_answer(answer);
    } else if (!strncmp(request, "auto ", 5)) {
        const char *server = request + 5;
        if (strcmp(server, "off") && (!server[0] || strspn(server, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != strlen(server))) {
            time_answer("refused bad-server\n");
            return;
        }
        write_time_state("time-server", server);
        time_answer("done\n");
    } else if (!strncmp(request, "zone-auto ", 10)) {
        write_time_state("timezone-auto", strcmp(request + 10, "on") ? "off" : "on");
        time_answer("done\n");
    } else if (!strcmp(request, "zone-detect")) {
        char zone[96];
        if (detect_zone(zone, sizeof(zone)) || set_zone(zone)) {
            time_answer("refused no-zone\n");
            return;
        }
        snprintf(answer, sizeof(answer), "done %s\n", zone);
        time_answer(answer);
    } else {
        time_answer("refused unknown\n");
    }
}

/* The host's own state that a C: keeping what is written keeps too, in
 * C:\Windows\System32\config\Host: the networks iwd knows (start_network)
 * and the machine's id, made once for each stick rather than for each build */
static void keep_host_state(void)
{
    char id[64] = "";
    int fd;

    if (!c_on_disk)
        return;
    mkdir(HOST_STATE, 0755);
    if (access(HOST_STATE "/machine-id", F_OK)) {
        read_line("/proc/sys/kernel/random/uuid", id, sizeof(id));
        for (char *from = id, *to = id;; from++)
            if (*from != '-' && !(*to++ = *from))
                break;
        strcat(id, "\n");
        write_whole(HOST_STATE "/machine-id", id, strlen(id));
    }
    if ((fd = open(HOST_STATE "/machine-id", O_RDONLY | O_CLOEXEC)) >= 0) {
        close(fd);
        if (mount(HOST_STATE "/machine-id", "/etc/machine-id", NULL, MS_BIND, NULL))
            say("machine-id: %s", strerror(errno));
    }
}

/* Safely Remove Hardware. mountmgr.sys, which runs as nt, asks for a disk
 * by creating EJECT_DIR/<disk>; the answer goes in EJECT_DIR/<disk>.done:
 * "ok", or "busy" when a program still has a file open on one of its
 * volumes, as Windows answers. The disk is left as Windows leaves it: its
 * volumes unmounted and their letters gone, its cache flushed, the disk
 * stopped and the USB port it is on switched off. */
static int write_sysfs(const char *path, const char *value)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC), ok;

    if (fd < 0)
        return -1;
    ok = write(fd, value, strlen(value)) == (ssize_t)strlen(value);
    close(fd);
    return ok ? 0 : -1;
}

/* the answer to mountmgr.sys; "ok" waits until it has been read, so the
 * eject request completes before the volumes and their letters go */
static void send_answer(const char *disk, const char *result)
{
    char answer[PATH_MAX], tmp[PATH_MAX];
    int fd;

    snprintf(tmp, sizeof(tmp), EJECT_DIR "/.%s.done", disk);
    snprintf(answer, sizeof(answer), EJECT_DIR "/%s.done", disk);
    if ((fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)) < 0)
        return;
    write(fd, result, strlen(result));
    fchown(fd, nt_uid, nt_gid);
    close(fd);
    rename(tmp, answer);
    if (strcmp(result, "ok"))
        return;
    for (int i = 0; i < 50 && !access(answer, F_OK); i++)
        usleep(100000);
}

static void eject_disk(const char *disk)
{
    char parts[16][64], mounts[16][PATH_MAX], path[PATH_MAX + 64], line[PATH_MAX + 64];
    char sys[PATH_MAX], usb[PATH_MAX];
    int n = 0, done = 0;
    struct dirent *de;
    DIR *dir;

    /* its volumes, from the records */
    if ((dir = opendir(VOLUMES_DIR))) {
        while (n < 16 && (de = readdir(dir))) {
            char mount[PATH_MAX] = "", on[64] = "";
            FILE *f;

            if (de->d_name[0] == '.')
                continue;
            snprintf(path, sizeof(path), VOLUMES_DIR "/%s", de->d_name);
            if (!(f = fopen(path, "re")))
                continue;
            while (fgets(line, sizeof(line), f)) {
                line[strcspn(line, "\n")] = 0;
                if (!strncmp(line, "mount=", 6))
                    snprintf(mount, sizeof(mount), "%.4000s", line + 6);
                else if (!strncmp(line, "disk=", 5))
                    snprintf(on, sizeof(on), "%.63s", line + 5);
            }
            fclose(f);
            if (strcmp(on, disk) || !mount[0])
                continue;
            snprintf(parts[n], sizeof(parts[n]), "%.63s", de->d_name);
            snprintf(mounts[n], sizeof(mounts[n]), "%s", mount);
            n++;
        }
        closedir(dir);
    }

    sync();
    for (; done < n; done++)
        if (release_lxss_binds(parts[done], 0) || umount2(mounts[done], 0))
            break;
    if (done < n) {
        int error = errno;

        say("eject %s: %s: %s", disk, mounts[done], strerror(error));
        /* the volumes already unmounted come back, with their letters */
        for (int i = 0; i < done; i++) {
            snprintf(path, sizeof(path), VOLUMES_DIR "/%s", parts[i]);
            unlink(path);
            rmdir(mounts[i]);
            snprintf(path, sizeof(path), "/sys/class/block/%s/uevent", parts[i]);
            write_sysfs(path, "add");
        }
        send_answer(disk, error == EBUSY ? "busy" : "error");
        return;
    }
    send_answer(disk, "ok");
    for (int i = 0; i < n; i++) {
        snprintf(path, sizeof(path), VOLUMES_DIR "/%s", parts[i]);
        unlink(path);
        rmdir(mounts[i]);
    }

    /* the USB device the disk is on, found before the disk goes */
    usb[0] = 0;
    snprintf(path, sizeof(path), "/sys/class/block/%s", disk);
    if (realpath(path, sys)) {
        snprintf(usb, sizeof(usb), "%s", sys);
        for (char *slash; (slash = strrchr(usb, '/')) && slash != usb;) {
            *slash = 0;
            snprintf(path, sizeof(path), "%s/idVendor", usb);
            if (!access(path, F_OK))
                break;
        }
        snprintf(path, sizeof(path), "%s/idVendor", usb);
        if (access(path, F_OK))
            usb[0] = 0;
    }
    /* a SCSI disk flushes its cache and stops as it is deleted */
    snprintf(path, sizeof(path), "/sys/class/block/%s/device/delete", disk);
    write_sysfs(path, "1");
    if (usb[0]) {
        snprintf(path, sizeof(path), "%s/remove", usb);
        write_sysfs(path, "1");
    }
    say("eject %s: %d volume(s), %s", disk, n, usb[0] ? "USB port off" : "stopped");
}

static void serve_ejects(void)
{
    char request[PATH_MAX];
    struct dirent *de;
    DIR *dir;

    if (!(dir = opendir(EJECT_DIR)))
        return;
    while ((de = readdir(dir))) {
        const char *name = de->d_name;

        if (name[0] == '.' || strchr(name, '.') || strspn(name, "abcdefghijklmnopqrstuvwxyz0123456789") != strlen(name))
            continue;
        snprintf(request, sizeof(request), EJECT_DIR "/%s", name);
        unlink(request);
        eject_disk(name);
    }
    closedir(dir);
}

/* the names in a directory, renamed or new, on the disk */
static void sync_dir(const char *path)
{
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

    if (fd >= 0) {
        fsync(fd);
        close(fd);
    }
}

/* A C: that keeps what is written keeps the logs of the last few starts:
 * host.log is this one, host.1.log the one before, up to host.4.log. The
 * kernel's too: a session that ended with the power button left its
 * kernel.log to be overwritten by the next start's, the very one wanted. */
static void rotate_c_logs(void)
{
    static const char *const logs[] = {"host", "nt", "kernel"};
    char from[PATH_MAX], to[PATH_MAX];

    for (size_t i = 0; i < sizeof(logs) / sizeof(logs[0]); i++)
        for (int n = KEPT_LOGS - 1; n >= 0; n--) {
            if (n)
                snprintf(from, sizeof(from), LOG_DIR "/%s.%d.log", logs[i], n);
            else
                snprintf(from, sizeof(from), LOG_DIR "/%s.log", logs[i]);
            snprintf(to, sizeof(to), LOG_DIR "/%s.%d.log", logs[i], n + 1);
            rename(from, to);
        }
    sync_dir(LOG_DIR);
}

static void open_logs(void)
{
    mkdir(C_DRIVE "/Windows/Logs", 0755);
    mkdir(LOG_DIR, 0755);
    if (c_on_disk)
        rotate_c_logs();
    hostlog = open(LOG_DIR "/host.log", O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    ntlog = open(LOG_DIR "/nt.log", O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
}

/* Development builds mirror nt.log to the serial console */
static void mirror_ntlog(void)
{
    static off_t done;
    char buf[4096];
    ssize_t n;

    if (!dev_mode || ntlog < 0 || console < 0)
        return;
    while ((n = pread(ntlog, buf, sizeof(buf), done)) > 0) {
        write(console, buf, (size_t)n);
        done += n;
    }
}

/* A line typed at the tty with echo off (a password, or a bare Enter):
 * 0 only when the tty itself is gone (closed, unplugged) */
static int read_hidden_line(int tty, char *buf, size_t size)
{
    struct termios old, new;
    size_t len = 0;
    int have_old = tcgetattr(tty, &old) == 0;

    if (have_old) {
        new = old;
        new.c_lflag &= ~(tcflag_t)ECHO;
        tcsetattr(tty, TCSANOW, &new);
    }
    for (;;) {
        char c;
        ssize_t n = read(tty, &c, 1);

        if (n <= 0) {
            if (have_old)
                tcsetattr(tty, TCSANOW, &old);
            return 0;
        }
        if (c == '\n' || c == '\r')
            break;
        if ((c == 8 || c == 127) && len) { /* backspace / delete */
            len--;
            continue;
        }
        if (c >= 32 && len + 1 < size)
            buf[len++] = c;
    }
    buf[len] = 0;
    if (have_old)
        tcsetattr(tty, TCSANOW, &old);
    write(tty, "\r\n", 2);
    return 1;
}

/* The dev console's own gate (docs/linux-gate.md, section 6): the same
 * password as wsl.exe's consent window, asked here directly since there is
 * no desktop yet to show it on. Three tries, then 30 s, then three more. */
static void gate_check_at_console(int tty)
{
    struct gate_state st;
    static const char ask[] = "\r\nПароль підсистеми Linux: ";
    static const char confirm[] = "\r\nНатисніть Enter, щоб підтвердити доступ до підсистеми Linux: ";
    static const char wrong[] = "\r\nНеправильний пароль.\r\n";
    char pw[256];

    gate_load(&st);
    if (!st.password_on) {
        write(tty, confirm, strlen(confirm));
        if (!read_hidden_line(tty, pw, sizeof(pw)))
            _exit(1);
        return;
    }
    for (;;) {
        int tries, ok = 0;

        for (tries = 0; tries < 3; tries++) {
            write(tty, ask, strlen(ask));
            if (!read_hidden_line(tty, pw, sizeof(pw)))
                _exit(1);
            if (gate_check_password(&st, pw)) {
                ok = 1;
                break;
            }
            write(tty, wrong, strlen(wrong));
        }
        if (ok)
            return;
        sleep(30);
    }
}

static void start_shell(void)
{
    pid_t pid;

    if (!dev_mode || access("/dev/ttyS0", R_OK | W_OK))
        return;
    pid = fork();
    if (pid == 0) {
        setsid();
        int tty = open("/dev/ttyS0", O_RDWR);
        if (tty < 0)
            _exit(1);
        ioctl(tty, TIOCSCTTY, 1);
        dup2(tty, 0);
        dup2(tty, 1);
        dup2(tty, 2);
        gate_check_at_console(tty);
        char *argv[] = {"/usr/bin/busybox", "sh", NULL};
        char *envp[] = {"PATH=/usr/bin", "HOME=/root", "TERM=vt100", "PS1=arctic# ", NULL};
        execve(argv[0], argv, envp);
        _exit(127);
    }
    shell_pid = pid;
}

static char cmdline_buf[4096];

static void read_cmdline(void)
{
    int fd = open("/proc/cmdline", O_RDONLY | O_CLOEXEC);

    if (fd >= 0) {
        read(fd, cmdline_buf, sizeof(cmdline_buf) - 1);
        close(fd);
    }
    dev_mode = strstr(cmdline_buf, "arctic.dev=1") != NULL;

    const char *debug = strstr(cmdline_buf, "arctic.winedebug=");
    if (debug) {
        size_t n = strcspn(debug += strlen("arctic.winedebug="), " \t\n");
        snprintf(winedebug, sizeof(winedebug), "NTDEBUG=%.*s", (int)n, debug);
    }

    const char *run = strstr(cmdline_buf, "arctic.run=");
    if (run) {
        size_t n = strcspn(run += strlen("arctic.run="), " \t\n");
        snprintf(dev_program, sizeof(dev_program), "%.*s", (int)n, run);
    }

    if (strstr(cmdline_buf, "arctic.fastcall=0"))
        fastcall_env[sizeof(fastcall_env) - 2] = '0';
    if (strstr(cmdline_buf, "arctic.regcache=0"))
        regcache_env[sizeof(regcache_env) - 2] = '0';
    if (strstr(cmdline_buf, "arctic.win32k=0"))
        win32k_env[sizeof(win32k_env) - 2] = '0';
}

/* The session: wininit.exe starts dwm.exe, csrss.exe and winlogon.exe.
 * The display now belongs to dwm.exe: the boot screen gives up DRM master
 * but leaves its picture, and dwm becomes master by opening the card; the
 * boot screen ends a little after the desktop is there (desktop_at). At
 * the start, and again after a fast startup woke the machine. */
static void start_session(const char *drm_debug)
{
    char *wininit[] = {"/usr/bin/ntloader", "wininit.exe", NULL};

    wait_for_display();
    bootanim_send(anim, "release");
    wininit_pid = spawn(wininit, 1, ntlog);
    say("wininit.exe pid %d", wininit_pid);

    /* windows can only appear once dwm serves buffers */
    int served = 0;
    for (int i = 0; i < 200 && !(served = !access(PREFIX "/xdg/" WAYLAND_SOCKET, F_OK)); i++)
        usleep(50000);
    if (served)
        announce("dwm ready in %.1f s", uptime());
    else
        say("dwm.exe did not start serving");
    if (drm_debug && drm_debug[0])
        write_sysfs("/sys/module/drm/parameters/debug", "0");
    desktop_at = uptime() + 5;

    /* a program named on the command line, for tests */
    if (served && dev_program[0]) {
        char *program[] = {"/usr/bin/ntloader", dev_program, NULL};
        say("%s pid %d", dev_program, spawn(program, 1, ntlog));
    }
}

/* --- Fast startup (docs/hibernation.md) ---
 * Windows' "Швидкий запуск": the session has closed (wininit.exe ended with
 * "restart" or "shut down"), the kernel with its drivers and NT's system
 * part (wineserver, the services) sleep in C:\hiberfil.sys, and the next
 * start wakes them and opens a new session. Off unless HiberbootEnabled is
 * 1, as Windows keeps it; never with an update waiting. */
#define HIBERFIL C_DRIVE "/hiberfil.sys"
#define UPDATE_READY C_DRIVE "/Windows/System32/Host/Update/ready"

/* services.exe runs: NT's system part is up */
static int services_run(void)
{
    DIR *proc = opendir("/proc");
    int found = 0;

    for (struct dirent *de; proc && !found && (de = readdir(proc));) {
        char path[300], comm[32] = "";
        FILE *f;

        if (!isdigit((unsigned char)de->d_name[0]))
            continue;
        snprintf(path, sizeof(path), "/proc/%s/comm", de->d_name);
        if (!(f = fopen(path, "re")))
            continue;
        if (fgets(comm, sizeof(comm), f))
            found = !strcmp(comm, "services.exe\n");
        fclose(f);
    }
    if (proc)
        closedir(proc);
    return found;
}

/* A DWORD of the registry, through reg.exe while NT's system part still runs.
 * Without services.exe reg.exe would bring all of it up again, the drivers
 * too, in the middle of a shutdown: on 2026-12-15 that moved the drive letters.
 * There is nothing to keep asleep then either, so the answer is no. */
static int registry_flag(const char *key, const char *value)
{
    char *query[] = {"/usr/bin/ntloader", "reg.exe", "query", (char *)key, "/v", (char *)value, NULL};
    char *out, *p;

    if (!services_run()) {
        say("registry: %s is not asked for, services.exe does not run", value);
        return 0;
    }
    out = capture(query, 30);
    p = strstr(out, "REG_DWORD");
    if (!p) {
        for (char *c = out; *c; c++)
            if (*c == '\n' || *c == '\r')
                *c = '|';
        say("registry: %s\\%s: %.300s", key, value, out);
    }
    return p && strtoul(p + strlen("REG_DWORD"), NULL, 0) != 0;
}

/* Windows' disks go before the machine sleeps: Windows 10 may change them
 * meanwhile. A volume still in use keeps the machine from sleeping. */
static int unmount_drives(void)
{
    DIR *dir = opendir(VOLUMES_DIR);
    struct dirent *de;
    int busy = 0;

    while (dir && (de = readdir(dir))) {
        char path[PATH_MAX], record[PATH_MAX];
        if (de->d_name[0] == '.')
            continue;
        snprintf(path, sizeof(path), "/run/arctic/drives/%.200s", de->d_name);
        snprintf(record, sizeof(record), VOLUMES_DIR "/%.200s", de->d_name);
        if (umount2(path, 0) && errno != EINVAL && errno != ENOENT) {
            say("sleep: %s is in use (%s)", de->d_name, strerror(errno));
            busy = 1;
            continue;
        }
        unlink(record); /* mountmgr.sys takes its letter away */
        rmdir(path);
    }
    if (dir)
        closedir(dir);
    return busy ? -1 : 0;
}

/* and come back: arctic-volume mounts every volume udev knows again */
static void mount_drives(void)
{
    char *trigger[] = {"/usr/bin/udevadm", "trigger", "--action=add", "--subsystem-match=block", NULL};

    run(trigger, 0, hostlog, 30);
}

static int fiemap_extents(int fd, uint64_t size, uint64_t part_start, struct hib_extent *ext, uint32_t *count)
{
    size_t bytes = sizeof(struct fiemap) + 512 * sizeof(struct fiemap_extent);
    struct fiemap *fm = calloc(1, bytes);
    uint64_t next = 0;

    *count = 0;
    if (!fm)
        return -1;
    while (next < size) {
        memset(fm, 0, bytes);
        fm->fm_start = next;
        fm->fm_length = size - next;
        fm->fm_flags = FIEMAP_FLAG_SYNC;
        fm->fm_extent_count = 512;
        if (ioctl(fd, FS_IOC_FIEMAP, fm) || !fm->fm_mapped_extents)
            break;
        for (uint32_t i = 0; i < fm->fm_mapped_extents; i++) {
            struct fiemap_extent *e = &fm->fm_extents[i];
            if (e->fe_logical != next || e->fe_flags & (FIEMAP_EXTENT_UNKNOWN | FIEMAP_EXTENT_ENCODED |
                                                          FIEMAP_EXTENT_DATA_INLINE | FIEMAP_EXTENT_DATA_TAIL |
                                                          FIEMAP_EXTENT_NOT_ALIGNED) ||
                *count >= HIB_MAX_EXTENTS) {
                free(fm);
                return -1; /* a hole, a compressed or a scattered file: no sectors of its own to write */
            }
            ext[*count].file_offset = e->fe_logical;
            ext[*count].disk_offset = part_start + e->fe_physical;
            ext[*count].length = e->fe_length;
            (*count)++;
            next = e->fe_logical + e->fe_length;
        }
    }
    free(fm);
    return next >= size ? 0 : -1;
}

/* writes len bytes at a file offset, through the extents, straight to the disk */
static int write_mapped(int disk, const struct hib_extent *ext, uint32_t count, uint64_t off, const uint8_t *buf,
                        size_t len)
{
    while (len) {
        uint32_t i = 0;
        while (i < count && !(off >= ext[i].file_offset && off < ext[i].file_offset + ext[i].length))
            i++;
        if (i == count)
            return -1;
        size_t piece = (size_t)(ext[i].file_offset + ext[i].length - off);
        if (piece > len)
            piece = len;
        if (pwrite(disk, buf, piece, (off_t)(ext[i].disk_offset + off - ext[i].file_offset)) != (ssize_t)piece)
            return -1;
        off += piece;
        buf += piece;
        len -= piece;
    }
    return 0;
}

/* What is left of the session goes, as Windows logs session 1 off before
 * it hibernates session 0: csrss.exe, dwm.exe and anything else of the
 * session's that outlived winlogon. NT's system part stays: wineserver,
 * services.exe and the services (windevice, plugplay, rpcss...). */
static void end_session_processes(void)
{
    enum { MAX = 4096 };
    static pid_t pid[MAX];
    static char keep[MAX], name[MAX][32];
    int n = 0;
    DIR *proc = opendir("/proc");

    for (struct dirent *de; proc && n < MAX && (de = readdir(proc));) {
        char path[64], line[256];
        pid_t p = (pid_t)atoi(de->d_name);
        uid_t uid = (uid_t)-1;
        FILE *f;

        if (p <= 1)
            continue;
        snprintf(path, sizeof(path), "/proc/%d/status", p);
        if (!(f = fopen(path, "re")))
            continue;
        pid[n] = p;
        name[n][0] = 0;
        while (fgets(line, sizeof(line), f)) {
            if (!strncmp(line, "Name:", 5))
                sscanf(line + 5, "%31s", name[n]);
            else if (!strncmp(line, "Uid:", 4))
                uid = (uid_t)strtoul(line + 4, NULL, 10);
        }
        fclose(f);
        if (uid == nt_uid)
            n++;
    }
    if (proc)
        closedir(proc);
    /* NT's session 0, by name: Wine starts every process with a double
     * fork, so a service's parent is not services.exe but arctic-init */
    static const char *const system[] = {"ntexec", "services.exe", "windevice.exe", "plugplay.exe",
                                         "svchost.exe", "rpcss.exe", "spoolsv.exe", NULL};
    for (int i = 0; i < n; i++) {
        keep[i] = 0;
        for (int k = 0; system[k]; k++)
            if (!strcmp(name[i], system[k]))
                keep[i] = 1;
    }
    char gone[1024] = "";
    for (int i = 0; i < n; i++)
        if (!keep[i]) {
            size_t len = strlen(gone);
            snprintf(gone + len, sizeof(gone) - len, " %s(%d)", name[i], pid[i]);
            kill(pid[i], SIGTERM);
        }
    if (gone[0])
        say("fast startup: the session's processes go:%s", gone);
    for (int t = 0; t < 30; t++) { /* three seconds, then by force */
        int alive = 0;
        for (int i = 0; i < n; i++)
            if (!keep[i] && !kill(pid[i], 0))
                alive = 1;
        if (!alive)
            return;
        usleep(100000);
        int status;
        pid_t r;
        while ((r = waitpid(-1, &status, WNOHANG)) > 0)
            child_exited(r, status);
    }
    for (int i = 0; i < n; i++)
        if (!keep[i])
            kill(pid[i], SIGKILL);
}

/* 1: woke up again; 0: did not sleep (the caller shuts down as before) */
static int sleep_to_disk(int mode, int restart)
{
    struct stat st;
    struct sysinfo si;
    struct utsname un;
    struct hib_where where = {0};
    char link[64], real[PATH_MAX], disk[32], path[64];
    const char *part;
    int num, gpt = -1, raw = -1, hf = -1, snap = -1, frozen = 0, rc = 0, nvidia = 0;
    uint64_t part_start, capacity;
    uint8_t type[16], *buf = NULL, *area = NULL;
    static struct hib_extent ext[HIB_MAX_EXTENTS];
    uint32_t count = 0;

    /* C:'s partition, its disk, and that it is a partition Windows sees */
    if (stat(C_DRIVE, &st))
        return 0;
    snprintf(link, sizeof(link), "/sys/dev/block/%u:%u", major(st.st_dev), minor(st.st_dev));
    if (!realpath(link, real) || !(part = strrchr(real, '/')) ||
        hib_partition_disk(part + 1, disk, sizeof(disk), &num, &part_start)) {
        say("sleep: C: is not a partition");
        return 0;
    }
    snprintf(path, sizeof(path), "/dev/%s", disk);
    if ((gpt = open(path, O_RDWR | O_CLOEXEC)) < 0 || (raw = open(path, O_RDWR | O_DIRECT | O_CLOEXEC)) < 0 ||
        hib_gpt_get_type(gpt, num, type) || memcmp(type, hib_type_basic_data, 16)) {
        say("sleep: C: is not a basic data partition of a GPT disk");
        goto out;
    }

    /* hiberfil.sys: two fifths of the memory, as Windows sizes it */
    sysinfo(&si);
    capacity = ((uint64_t)si.totalram * si.mem_unit * 2 / 5 + HIB_HEADER_AREA + (1u << 20) - 1) & ~(uint64_t)((1u << 20) - 1);
    if ((hf = open(HIBERFIL, O_RDWR | O_CREAT | O_CLOEXEC, 0644)) < 0 || fallocate(hf, 0, 0, (off_t)capacity) ||
        fsync(hf) || fiemap_extents(hf, capacity, part_start, ext, &count)) {
        say("sleep: hiberfil.sys: %s", strerror(errno));
        goto out;
    }
    char limit[32];
    snprintf(limit, sizeof(limit), "%llu", (unsigned long long)(capacity - HIB_HEADER_AREA));
    write_sysfs("/sys/power/image_size", limit);

    /* where the initrd finds it */
    const char *root = strstr(cmdline_buf, "arctic.root=PARTUUID=");
    if (root)
        snprintf(where.partuuid, sizeof(where.partuuid), "%.*s", (int)strcspn(root + 21, " \n"), root + 21);
    where.header_disk_offset = ext[0].disk_offset;
    snprintf(where.disk, sizeof(where.disk), "%s", disk);
    if (!where.partuuid[0] || hib_efi_mount() || hib_efi_write(&where)) {
        say("sleep: no EFI variable for it: %s", strerror(errno));
        goto out;
    }

    if (posix_memalign((void **)&buf, 4096, HIB_CHUNK) || posix_memalign((void **)&area, 4096, HIB_HEADER_AREA))
        goto out;
    /* no image to wake from until the whole new one is there */
    memset(area, 0, HIB_HEADER_AREA);
    if (write_mapped(raw, ext, count, 0, area, 4096) || fdatasync(raw))
        goto out;

    /* wineserver writes the registry in a child of its own (rename over the
     * hive at the end): frozen in between, a machine that then lost power
     * would start without system.reg. Its save ends first. */
    for (int t = 0; t < 100; t++) {
        DIR *proc = opendir("/proc");
        int saving = 0;
        for (struct dirent *de; proc && !saving && (de = readdir(proc));) {
            char path[64], st[256] = "";
            snprintf(path, sizeof(path), "/proc/%s/stat", de->d_name);
            read_line(path, st, sizeof(st));
            char *end = strrchr(st, ')');
            int ppid = 0;
            saving = strstr(st, "(ntexec)") && end && sscanf(end + 1, " %*c %d", &ppid) == 1 &&
                     ppid == wineserver_pid;
        }
        if (proc)
            closedir(proc);
        if (!saving)
            break;
        if (!t)
            say("sleep: the registry is being saved, waiting");
        usleep(100000);
    }

    uname(&un);
    say("%s: goes to sleep (%u extents, %llu MB at most)",
        mode == HIB_HIBERNATE ? "hibernation" : restart ? "fast startup, restart" : "fast startup, shut down", count,
        (unsigned long long)(capacity >> 20));
    sync();
    write_sysfs("/proc/sys/vm/drop_caches", "3");

    /* NVIDIA's driver keeps what is in video memory (NVreg_PreserveVideoMemoryAllocations) */
    nvidia = !write_sysfs("/proc/driver/nvidia/suspend", "hibernate");
    if ((snap = open("/dev/snapshot", O_RDONLY | O_CLOEXEC)) < 0 || ioctl(snap, SNAPSHOT_FREEZE, 0)) {
        say("sleep: /dev/snapshot: %s", strerror(errno));
        goto out;
    }
    frozen = 1;
    int in_suspend = 0;
    if (ioctl(snap, SNAPSHOT_CREATE_IMAGE, &in_suspend)) {
        say("sleep: no image: %s", strerror(errno));
        goto out;
    }
    if (!in_suspend) {
        rc = 1; /* the machine woke up here */
        goto out;
    }

    /* From here the file systems are not written: the image holds them as
     * they were. The image goes to the file's own sectors on the disk. */
    loff_t size = 0;
    uint64_t at = HIB_HEADER_AREA, total = 0;
    uint32_t *crcs = (uint32_t *)(area + HIB_CRCS_AT), chunks = 0;
    ioctl(snap, SNAPSHOT_GET_IMAGE_SIZE, &size);
    if ((uint64_t)size > capacity - HIB_HEADER_AREA || (uint64_t)size / HIB_CHUNK + 1 > HIB_MAX_CHUNKS)
        goto unwind;
    for (;;) {
        size_t fill = 0;
        ssize_t n = 1;
        while (fill < HIB_CHUNK && (n = read(snap, buf + fill, HIB_CHUNK - fill)) > 0)
            fill += (size_t)n;
        if (n < 0)
            goto unwind;
        if (!fill)
            break;
        crcs[chunks++] = hib_crc32c(0, buf, fill);
        size_t padded = (fill + 4095) & ~(size_t)4095;
        memset(buf + fill, 0, padded - fill);
        if (write_mapped(raw, ext, count, at, buf, padded))
            goto unwind;
        at += padded;
        total += fill;
        if (n == 0)
            break;
    }
    if (total != (uint64_t)size)
        goto unwind;

    struct hib_header *h = (struct hib_header *)area;
    memcpy(h->magic, HIB_MAGIC, 8);
    h->version = HIB_VERSION;
    h->mode = (uint32_t)mode;
    snprintf(h->kernel, sizeof(h->kernel), "%s %s", un.release, un.version);
    snprintf(h->partuuid, sizeof(h->partuuid), "%s", where.partuuid);
    h->image_bytes = total;
    h->created = (uint64_t)time(NULL);
    h->extent_count = count;
    h->chunk_count = chunks;
    memcpy(area + HIB_EXTENTS_AT, ext, (size_t)count * sizeof(*ext));
    h->area_crc = 0;
    h->area_crc = hib_crc32c(0, area, HIB_HEADER_AREA);
    if (write_mapped(raw, ext, count, 0, area, HIB_HEADER_AREA) || fdatasync(raw))
        goto unwind;
    /* Windows 10 must not mount C: while it sleeps */
    if (hib_gpt_set_type(gpt, num, hib_type_asleep))
        goto unwind;
    reboot(restart ? RB_AUTOBOOT : RB_POWER_OFF);

unwind:
    /* not written whole: the machine shuts down as before; the header page
     * stays empty, so nothing wakes from a half image */
    ioctl(snap, SNAPSHOT_FREE, 0);
out:
    if (frozen)
        ioctl(snap, SNAPSHOT_UNFREEZE, 0);
    if (snap >= 0)
        close(snap);
    if (nvidia)
        write_sysfs("/proc/driver/nvidia/suspend", "resume");
    if (hf >= 0)
        close(hf);
    if (raw >= 0)
        close(raw);
    if (gpt >= 0)
        close(gpt);
    free(buf);
    free(area);
    return rc;
}

static int fast_startup(int restart)
{
    if (!c_installed || stopped || (!wineserver_pid && !ntos_on))
        return 0;
    if (!registry_flag("HKLM\\SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Power", "HiberbootEnabled"))
        return 0;
    if (!access(UPDATE_READY, F_OK)) {
        say("fast startup: an update waits, so a full %s", restart ? "restart" : "shut down");
        return 0;
    }
    /* Windows' "Завершення роботи" while the image is written */
    if (anim >= 0)
        bootanim_kill(&anim, &anim_pid);
    anim = bootanim_start("/usr/share/arctic/spinner.bin", "/usr/share/arctic/logo.bgra", FONT, &anim_pid);
    bootanim_send(anim, "update %s\t", restart ? "Перезавантаження" : "Завершення роботи");
    bootanim_send(anim, "resume"); /* on waking: the boot screen again */
    if (lxss_pid > 0) {
        kill(lxss_pid, SIGTERM);
        for (int i = 0; i < 600 && waitpid(lxss_pid, NULL, WNOHANG) == 0; i++)
            usleep(100000);
        lxss_pid = 0;
    }
    end_session_processes();
    if (unmount_drives() || sleep_to_disk(HIB_FAST_STARTUP, restart) != 1) {
        mount_drives();
        say("fast startup: a full %s", restart ? "restart" : "shut down");
        return 0;
    }

    /* Awake. The real-time clock holds local time, which the kernel read
     * as UTC on waking; the network's time follows. */
    announce("fast startup: awake");
    set_clock();
    sync_time();
    mount_drives();
    char *lxss[] = {"/usr/bin/arctic-lxss", NULL};
    if (!access(lxss[0], X_OK))
        lxss_pid = spawn(lxss, 0, hostlog);
    start_session(NULL);
    return 1;
}

/* The power policy of the NT world (winlogon, powrprof.dll; docs/power.md)
 * sets the processor's energy preference and limits, the platform profile
 * and PCI Express power saving itself: those files become the NT user's.
 * Again after a sleep, as the processors that went offline come back. The
 * backlight and USB devices are udev's (99-arctic.rules). */
static void grant_power_knobs(void)
{
    static const char *const knobs[] = {
        "/sys/devices/system/cpu/cpufreq/policy*/energy_performance_preference",
        "/sys/devices/system/cpu/cpufreq/policy*/scaling_governor",
        "/sys/devices/system/cpu/cpufreq/policy*/scaling_max_freq",
        "/sys/devices/system/cpu/cpufreq/policy*/scaling_min_freq",
        "/sys/devices/system/cpu/intel_pstate/max_perf_pct",
        "/sys/devices/system/cpu/intel_pstate/min_perf_pct",
        "/sys/devices/system/cpu/intel_pstate/no_turbo",
        "/sys/devices/system/cpu/cpufreq/boost",
        "/sys/firmware/acpi/platform_profile",
        "/sys/module/pcie_aspm/parameters/policy",
        /* what the processor and its graphics draw, for the Control Panel */
        "/sys/class/powercap/intel-rapl:*/energy_uj",
        "/sys/class/powercap/intel-rapl:*:*/energy_uj",
        "/sys/class/backlight/*/brightness",
    };
    int granted = 0;

    for (size_t i = 0; i < sizeof(knobs) / sizeof(knobs[0]); i++) {
        glob_t found;

        if (glob(knobs[i], 0, NULL, &found))
            continue;
        for (size_t k = 0; k < found.gl_pathc; k++)
            if (!chown(found.gl_pathv[k], nt_uid, nt_gid))
                granted++;
        globfree(&found);
    }
    say("power: %d settings are the NT world's", granted);
}

/* Wi-Fi power saving (Windows' "Режим енергозбереження" of the wireless
 * adapter): nl80211's power save on every wireless interface */
static int nl80211_family(int sock)
{
    struct {
        struct nlmsghdr n;
        struct genlmsghdr g;
        char buf[256];
    } req = {0}, ans;
    struct nlattr *a;

    req.n.nlmsg_type = GENL_ID_CTRL;
    req.n.nlmsg_flags = NLM_F_REQUEST;
    req.g.cmd = CTRL_CMD_GETFAMILY;
    req.g.version = 1;
    a = (struct nlattr *)req.buf;
    a->nla_type = CTRL_ATTR_FAMILY_NAME;
    a->nla_len = NLA_HDRLEN + sizeof("nl80211");
    memcpy((char *)a + NLA_HDRLEN, "nl80211", sizeof("nl80211"));
    req.n.nlmsg_len = NLMSG_LENGTH(GENL_HDRLEN) + NLA_ALIGN(a->nla_len);
    if (send(sock, &req, req.n.nlmsg_len, 0) < 0)
        return -1;
    ssize_t n = recv(sock, &ans, sizeof(ans), 0);
    if (n < (ssize_t)NLMSG_LENGTH(GENL_HDRLEN) || ans.n.nlmsg_type == NLMSG_ERROR)
        return -1;
    int left = (int)ans.n.nlmsg_len - NLMSG_LENGTH(GENL_HDRLEN);
    for (a = (struct nlattr *)ans.buf; left >= NLA_HDRLEN && a->nla_len >= NLA_HDRLEN && a->nla_len <= left;
         left -= NLA_ALIGN(a->nla_len), a = (struct nlattr *)((char *)a + NLA_ALIGN(a->nla_len)))
        if (a->nla_type == CTRL_ATTR_FAMILY_ID)
            return *(uint16_t *)((char *)a + NLA_HDRLEN);
    return -1;
}

static int wifi_power_save(int on)
{
    int sock = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_GENERIC), family, done = 0;
    struct dirent *de;
    DIR *net;

    if (sock < 0)
        return -1;
    if ((family = nl80211_family(sock)) < 0 || !(net = opendir("/sys/class/net"))) {
        close(sock);
        return -1;
    }
    while ((de = readdir(net))) {
        char path[PATH_MAX];
        struct {
            struct nlmsghdr n;
            struct genlmsghdr g;
            char buf[64];
        } req = {0}, ans;
        struct nlattr *a;
        unsigned int index;

        snprintf(path, sizeof(path), "/sys/class/net/%s/wireless", de->d_name);
        if (de->d_name[0] == '.' || access(path, F_OK) || !(index = if_nametoindex(de->d_name)))
            continue;
        req.n.nlmsg_type = (uint16_t)family;
        req.n.nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK;
        req.g.cmd = NL80211_CMD_SET_POWER_SAVE;
        a = (struct nlattr *)req.buf;
        a->nla_type = NL80211_ATTR_IFINDEX;
        a->nla_len = NLA_HDRLEN + 4;
        memcpy((char *)a + NLA_HDRLEN, &index, 4);
        a = (struct nlattr *)(req.buf + NLA_ALIGN(a->nla_len));
        a->nla_type = NL80211_ATTR_PS_STATE;
        a->nla_len = NLA_HDRLEN + 4;
        uint32_t state = on ? NL80211_PS_ENABLED : NL80211_PS_DISABLED;
        memcpy((char *)a + NLA_HDRLEN, &state, 4);
        req.n.nlmsg_len = NLMSG_LENGTH(GENL_HDRLEN) + 2 * NLA_ALIGN(NLA_HDRLEN + 4);
        if (send(sock, &req, req.n.nlmsg_len, 0) < 0)
            continue;
        if (recv(sock, &ans, sizeof(ans), 0) >= (ssize_t)NLMSG_LENGTH(sizeof(struct nlmsgerr)) &&
            ans.n.nlmsg_type == NLMSG_ERROR && !((struct nlmsgerr *)NLMSG_DATA(&ans.n))->error)
            done++;
    }
    closedir(net);
    close(sock);
    say("power: Wi-Fi power saving %s on %d adapters", on ? "on" : "off", done);
    return done ? 0 : -1;
}

/* Sleep (Windows' "Сон"): suspend to memory, S3 where the firmware has it,
 * s2idle otherwise. NVIDIA's driver keeps the video memory itself. The
 * real-time clock holds local time, which the kernel takes for UTC on
 * waking: the clock is set again, then the network's time. WSL's
 * distributions stop first and start again after, as for hibernation: their
 * disks (qemu-nbd on a file of a Windows drive) came back from a sleep with
 * I/O errors, and bash.exe with them, until the next start. */
/* A step of going to sleep, on the disk before it is taken: a machine that
 * stays dark with its fans on shows after the power button which one hung */
static void sleep_step(const char *what)
{
    say("sleep: %s", what);
    if (c_on_disk)
        write_kernel_log(LOG_DIR);
    else
        save_logs();
    sync();
}

/* Between NVIDIA's suspend and the sleep nothing may wait for a file: a
 * program that touches video memory is held until NVIDIA resumes, and when it
 * holds a lock of C: (a write from a mapped buffer), whoever writes there
 * waits for it. On 2026-12-15 arctic-init did, twice: its log was never
 * written, the machine stayed on with a dark screen, and only the power
 * button helped. The guard is for what else may hang there: 25 s awake (the
 * clock stands still in the sleep) and NVIDIA resumes, which lets everything
 * go; the kernel's log then has the tasks that were stuck. */
#define SLEEP_GUARD_S 25

static pid_t sleep_guard(void)
{
    pid_t pid = fork();

    if (!pid) {
        struct timespec until;
        static const char text[] = "<4>arctic-init: sleep: not reached in 25 s, NVIDIA resumes; the tasks that wait:";

        clock_gettime(CLOCK_MONOTONIC, &until);
        until.tv_sec += SLEEP_GUARD_S;
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, NULL) == EINTR)
            ;
        if (kmsg >= 0)
            write(kmsg, text, sizeof(text) - 1);
        write_sysfs("/proc/sysrq-trigger", "w");
        write_sysfs("/proc/driver/nvidia/suspend", "resume");
        _exit(0);
    }
    return pid;
}

static int sleep_to_memory(void)
{
    char *redraw[] = {"/usr/bin/udevadm", "trigger", "--action=change", "--subsystem-match=drm", NULL};
    char *lxss[] = {"/usr/bin/arctic-lxss", NULL};
    int nvidia, ok, error = 0, had_lxss = lxss_pid > 0;
    pid_t guard;

    announce("sleep");
    /* how long each driver takes to sleep and wake, in the kernel's log */
    write_sysfs("/sys/power/pm_print_times", "1");
    if (had_lxss) {
        kill(lxss_pid, SIGTERM);
        for (int i = 0; i < 600 && waitpid(lxss_pid, NULL, WNOHANG) == 0; i++)
            usleep(100000);
        lxss_pid = 0;
    }
    /* the kernel would write the disks again after NVIDIA's suspend */
    write_sysfs("/sys/power/sync_on_suspend", "0");
    sleep_step("the disks are written, now to memory");
    guard = sleep_guard();
    nvidia = !write_sysfs("/proc/driver/nvidia/suspend", "suspend");
    if (nvidia && kmsg >= 0) {
        static const char text[] = "<5>arctic-init: sleep: NVIDIA's video memory is kept";
        write(kmsg, text, sizeof(text) - 1);
    }
    ok = !write_sysfs("/sys/power/state", "mem");
    if (!ok)
        error = errno;
    if (nvidia)
        write_sysfs("/proc/driver/nvidia/suspend", "resume");
    if (guard > 0) {
        kill(guard, SIGKILL);
        waitpid(guard, NULL, 0);
    }
    if (!ok)
        say("sleep: %s", strerror(error));
    announce("sleep: awake");
    set_clock();
    sync_time();
    run(redraw, 0, hostlog, 10);
    grant_power_knobs();
    if (had_lxss && !access(lxss[0], X_OK))
        lxss_pid = spawn(lxss, 0, hostlog);
    return ok;
}

/* The answer powrprof.dll waits for, written whole before it appears */
static void power_answer(const char *text)
{
    int fd = open(POWER_DIR "/.result", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);

    if (fd < 0)
        return;
    if (write(fd, text, strlen(text)) < 0)
        say("power: %s", strerror(errno));
    fchown(fd, nt_uid, nt_gid);
    close(fd);
    rename(POWER_DIR "/.result", POWER_DIR "/result");
}

/* "Гібернація" (docs/hibernation.md): the whole session sleeps, programs
 * and all. WSL's distributions stop first: their disks are files on a
 * drive of Windows'. A drive of Windows' still open keeps the machine
 * awake, and the menu says so. */
static void serve_power(void)
{
    char request[64] = "";

    if (access(POWER_DIR "/request", F_OK))
        return;
    read_line(POWER_DIR "/request", request, sizeof(request));
    unlink(POWER_DIR "/request");
    if (!strcmp(request, "sleep")) {
        if (stopped)
            power_answer("refused stopped\n");
        else
            power_answer(sleep_to_memory() ? "awake\n" : "refused no sleep\n");
        return;
    }
    if (!strcmp(request, "games")) {
        /* the Games panel saved its settings: the tuning now */
        tuning_apply();
        power_answer("done\n");
        return;
    }
    if (!strcmp(request, "games-settings")) {
        /* game mode turned on or off: the settings, nothing applied */
        games_load();
        power_answer("done\n");
        return;
    }
    if (!strncmp(request, "wifi-powersave ", 15)) {
        power_answer(wifi_power_save(!strcmp(request + 15, "on")) ? "refused\n" : "done\n");
        return;
    }
    if (strcmp(request, "hibernate"))
        return;
    if (!c_installed || stopped ||
        !registry_flag("HKLM\\SYSTEM\\CurrentControlSet\\Control\\Power", "HibernateEnabled")) {
        say("hibernation: not on here");
        power_answer("refused not enabled\n");
        return;
    }
    announce("hibernation");
    if (lxss_pid > 0) {
        kill(lxss_pid, SIGTERM);
        for (int i = 0; i < 600 && waitpid(lxss_pid, NULL, WNOHANG) == 0; i++)
            usleep(100000);
        lxss_pid = 0;
    }
    char *lxss[] = {"/usr/bin/arctic-lxss", NULL};
    if (unmount_drives()) {
        mount_drives();
        if (!access(lxss[0], X_OK))
            lxss_pid = spawn(lxss, 0, hostlog);
        power_answer("refused a drive is in use\n");
        return;
    }
    int woke = sleep_to_disk(HIB_HIBERNATE, 0) == 1;
    if (woke) {
        /* what a card kept in its own memory (a VM's, a dedicated GPU's)
         * did not sleep with the rest: dwm.exe draws every monitor again on
         * a "change" of its card */
        char *redraw[] = {"/usr/bin/udevadm", "trigger", "--action=change", "--subsystem-match=drm", NULL};
        announce("hibernation: awake");
        run(redraw, 0, hostlog, 10);
        set_clock();
        sync_time();
        grant_power_knobs();
    }
    mount_drives();
    if (!access(lxss[0], X_OK))
        lxss_pid = spawn(lxss, 0, hostlog);
    power_answer(woke ? "awake\n" : "refused no image\n");
}

/* Game mode, as Windows has it (docs/games.md): while dwm.exe says a game
 * fills a monitor (POWER_DIR/game, its process id), memory combining stops
 * scanning; the pages already combined stay so. No CPU share for that
 * process: the one that shows the frames is not always the one that makes
 * them (a browser game runs in its tab, Chrome's GPU process shows it, and a
 * share for the GPU process starved the game), and threads already get the
 * CPU by their NT priorities (no autogroups, see main). */
static void serve_game_mode(void)
{
    static pid_t game, seen; /* seen: what dwm says, game mode on or off */
    char line[32] = "";
    pid_t now = 0;

    if (!access(POWER_DIR "/game", F_OK)) {
        read_line(POWER_DIR "/game", line, sizeof(line));
        now = (pid_t)atoi(line);
    }
    if (now && now != seen)
        tuning_game_started();
    seen = now;
    if (!games.game_mode)
        now = 0; /* turned off in the Games panel: the overlay still counts frames */
    if (now == game)
        return;
    write_sysfs("/sys/kernel/mm/ksm/run", now ? "0" : "1");
    say("game mode %s%s", now ? "on for process " : "off", now ? line : "");
    game = now;
}

/* Keys the kernel has no code for: the buttons laptops add (on an MSI the
 * one beside Cooler Boost sends 0x8a, Cooler Boost 0xbd) reach no program,
 * the keyboard driver only says "Unknown key pressed". The first press of
 * one gives it a free key, F13 to F23, which Windows programs see and the
 * Games panel can bind; the keys learned are applied again at every start
 * (HOST_STATE/keys, on a C: that keeps them). Any machine, any such key. */
#define KEYS_STATE HOST_STATE "/keys"
#define KEY_FIRST_FREE 183 /* KEY_F13 */
#define KEY_LAST_FREE 193  /* KEY_F23: F24 is a key keyboards have */
#ifndef EVIOCSKEYCODE
#define EVIOCSKEYCODE _IOW('E', 0x04, unsigned int[2])
#endif

static unsigned int learned[KEY_LAST_FREE - KEY_FIRST_FREE + 1][2]; /* scan code, key */
static int learned_count;

/* the event device of the built-in keyboard (atkbd: isa0060/serio0) */
static int keyboard_device(void)
{
    char path[96], phys[64];

    for (int i = 0; i < 64; i++) {
        snprintf(path, sizeof(path), "/sys/class/input/event%d/device/phys", i);
        phys[0] = 0;
        read_line(path, phys, sizeof(phys));
        if (strncmp(phys, "isa0060/serio0", 14))
            continue;
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        return open(path, O_RDONLY | O_CLOEXEC);
    }
    return -1;
}

static int set_keycode(unsigned int scan, unsigned int key)
{
    unsigned int codes[2] = {scan, key};
    int fd = keyboard_device(), ok;

    if (fd < 0)
        return 0;
    ok = !ioctl(fd, EVIOCSKEYCODE, codes);
    close(fd);
    return ok;
}

static void apply_learned_keys(void)
{
    FILE *f = fopen(KEYS_STATE, "re");
    unsigned int scan, key;

    if (!f)
        return;
    while (learned_count < (int)(sizeof(learned) / sizeof(*learned)) && fscanf(f, "%x %u", &scan, &key) == 2) {
        if (key < KEY_FIRST_FREE || key > KEY_LAST_FREE || !set_keycode(scan, key))
            continue;
        learned[learned_count][0] = scan;
        learned[learned_count][1] = key;
        learned_count++;
        say("keys: 0x%02x is key %u", scan, key);
    }
    fclose(f);
}

static void learn_key(unsigned int scan)
{
    unsigned int key = KEY_FIRST_FREE;
    FILE *f;

    for (int i = 0; i < learned_count; i++)
        if (learned[i][0] == scan)
            return; /* a key of its own already, set before the driver knew */
    for (int i = 0; i < learned_count; i++)
        if (learned[i][1] >= key)
            key = learned[i][1] + 1;
    if (key > KEY_LAST_FREE || !set_keycode(scan, key))
        return;
    learned[learned_count][0] = scan;
    learned[learned_count][1] = key;
    learned_count++;
    say("keys: the unknown key 0x%02x is key %u (F%u) from now on", scan, key, key - KEY_FIRST_FREE + 13);
    if (c_on_disk && (f = fopen(KEYS_STATE, "ae"))) {
        fprintf(f, "%02x %u\n", scan, key);
        fclose(f);
    }
}

/* the kernel's messages since the last look: "atkbd serio0: Unknown key
 * pressed (translated set 2, code 0x8a on isa0060/serio0)." */
static void serve_keys(void)
{
    static int kmsg = -2;
    char record[1024];
    ssize_t n;

    if (kmsg == -2) {
        kmsg = open("/dev/kmsg", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (kmsg >= 0)
            lseek(kmsg, 0, SEEK_END);
    }
    if (kmsg < 0)
        return;
    while ((n = read(kmsg, record, sizeof(record) - 1)) > 0 || (n < 0 && errno == EPIPE)) {
        char *at, *code;

        if (n <= 0)
            continue; /* records were overwritten: the next ones come */
        record[n] = 0;
        if (!(at = strstr(record, "Unknown key pressed")) || !strstr(at, "serio0") ||
            !(code = strstr(at, "code 0x")))
            continue;
        learn_key((unsigned int)strtoul(code + 5, NULL, 16));
    }
}

int main(void)
{
    const char *anim_env = getenv("ARCTIC_BOOTANIM"), *c_env = getenv("ARCTIC_C");
    struct passwd *pw;

    /* "stick": C: on a USB stick, written in the background; "disk": on an
     * internal disk (installed), written as any system writes */
    c_on_disk = c_env && (!strcmp(c_env, "disk") || !strcmp(c_env, "stick"));
    c_installed = c_env && !strcmp(c_env, "disk");
    if (c_env && !strcmp(c_env, "stick")) {
        lazy_flush[sizeof(lazy_flush) - 2] = '1';
        snprintf(save_period, sizeof(save_period), "NT_REGISTRY_SAVE_PERIOD=240");
    }
    /* The boot screen's command pipe came from the initrd across exec on
     * purpose, but no child may inherit it: the boot screen ends when the
     * last writer closes it. */
    if (anim_env && sscanf(anim_env, "%d:%d", &anim, &anim_pid) == 2 && anim >= 0)
        fcntl(anim, F_SETFD, FD_CLOEXEC);
    else
        anim = -1;

    signal(SIGPIPE, SIG_IGN);
    mkdir("/dev/pts", 0755);
    mount("devpts", "/dev/pts", "devpts", MS_NOSUID | MS_NOEXEC, "gid=5,mode=620,ptmxmode=666");
    mkdir("/dev/shm", 01777);
    mount("tmpfs", "/dev/shm", "tmpfs", MS_NOSUID | MS_NODEV, "mode=1777");
    mkdir("/run/arctic", 0755);
    /* arctic-volume (run by udev) mounts and describes the volumes that get a
     * drive letter here; mountmgr.sys watches the descriptions */
    mkdir("/run/arctic/drives", 0755);
    mkdir("/run/arctic/volumes", 0755);
    set_computer_name();

    console = open("/dev/console", O_WRONLY | O_NOCTTY | O_CLOEXEC);
    kmsg = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    read_cmdline();
    open_logs();
    say("start (dev=%d, C: %s)", dev_mode, c_on_disk ? "keeps what is written" : "changes stay in memory");
    /* Every NT handle to a file, event or section is a descriptor in
     * wineserver and often in the process too: Steam's browser alone runs
     * past the kernel's 4096. Everything started from here inherits this. */
    struct rlimit files = {524288, 524288};
    if (setrlimit(RLIMIT_NOFILE, &files))
        say("open files limit: %s", strerror(errno));
    /* Thread priorities as NT gives them: wineserver maps a thread's NT
     * priority to a nice value only when it may go below 0 (RLIMIT_NICE above
     * 20), else every thread of every program runs at one level. With one
     * level Chrome's shader compiler (3 CPUs) shared the CPU evenly with its
     * frame and audio threads (ABOVE_NORMAL, TIME_CRITICAL): a WebGPU game
     * ran at 20 fps with 200-500 ms stops where Windows stays smooth. 40
     * allows -20, wineserver keeps -20 for itself and gives programs -19..19,
     * the NT range below the realtime class, as Windows lets any program. */
    struct rlimit nice_range = {40, 40};
    if (setrlimit(RLIMIT_NICE, &nice_range))
        say("nice limit: %s", strerror(errno));
    /* ...and the CPU shared among threads by those priorities, as NT does,
     * not among processes: every Windows process is a session of its own
     * (Wine's setsid), so the kernel's autogroups gave each the same share
     * whatever its threads. A WebGPU game's tab got no more than Chrome's
     * GPU process, whose shader compiler took the rest, and nice values
     * counted only inside one process. */
    if (write_sysfs("/proc/sys/kernel/sched_autogroup_enabled", "0"))
        say("autogroups: %s", strerror(errno));
    /* Every stretch of memory a program commits, frees or protects apart from
     * its neighbours is a mapping of its own under Wine: Chrome's YouTube tab
     * passed the kernel's 65530 in 20 minutes and its next 40 KB failed
     * ("Out of Memory" with 1.7 GB in use). SteamOS's limit, for the same
     * reason with games. */
    if (write_sysfs("/proc/sys/vm/max_map_count", "2147483642"))
        say("map count limit: %s", strerror(errno));
    /* right after C: is mounted (already true by here) and before
     * wineserver starts: docs/linux-gate.md, "Де живе пароль" */
    if (gate_prepare_state_dir())
        say("gate: the Linux gate's state folder: %s", strerror(errno));
    start_shell();

    pw = getpwnam(NT_USER);
    if (!pw) {
        say("no user %s", NT_USER);
        nt_stop("SESSION1_INITIALIZATION_FAILED", NT_USER);
        for (;;)
            pause();
    }
    nt_uid = pw->pw_uid;
    nt_gid = pw->pw_gid;
    keep_host_state();
    set_clock();
    sync_time();
    tune_memory();
    start_memory_compression();
    start_paging_file();
    start_memory_combining();

    /* C:\Windows\System32\config\Host\drm-debug (a drm.debug mask, e.g.
     * 0x04): the display drivers say in kernel.log what they do while they
     * load, until dwm.exe is there; for a screen that goes black at boot */
    char drm_debug[32] = "";
    if (!access(HOST_STATE "/drm-debug", F_OK)) {
        read_line(HOST_STATE "/drm-debug", drm_debug, sizeof(drm_debug));
        if (!drm_debug[0])
            snprintf(drm_debug, sizeof(drm_debug), "0x04");
        say("drm debug %s until the desktop: %s", drm_debug,
            write_sysfs("/sys/module/drm/parameters/debug", drm_debug) ? "not set" : "on");
    }

    /* Hardware: modules and firmware for whatever is plugged in */
    char *udevd[] = {"/usr/lib/systemd/systemd-udevd", NULL};
    char *trig_sub[] = {"/usr/bin/udevadm", "trigger", "--type=subsystems", "--action=add", NULL};
    char *trig_dev[] = {"/usr/bin/udevadm", "trigger", "--type=devices", "--action=add", NULL};
    char *settle[] = {"/usr/bin/udevadm", "settle", "--timeout=60", NULL};
    udevd_pid = spawn(udevd, 0, hostlog);
    /* events triggered before udevd listens are lost: no modules, no device owners */
    for (int i = 0; i < 100 && access("/run/udev/control", F_OK); i++)
        usleep(50000);
    run(trig_sub, 0, hostlog, 60);
    run(trig_dev, 0, hostlog, 60);
    /* VM tests (docs/power.md): a battery and a power supply the machine does
     * not have, test_power's; /sys/module/test_power/parameters changes them */
    if (strstr(cmdline_buf, "arctic.testpower")) {
        char *modprobe[] = {"/usr/bin/modprobe", "test_power", NULL};
        run(modprobe, 0, hostlog, 10);
    }
    /* The rest of the hardware comes in the background, as Windows starts
     * the desktop before every driver is there: the NVIDIA driver alone took
     * 3.7 s of udevadm settle on the MSI laptop. The NT world starts beside
     * it, the session waits only for the GPUs with monitors (wait_for_display). */
    if (!fork()) {
        /* Bluetooth headphones: the Windows side's A2DP plays what programs
         * send to this card's first substream, its hands-free gives the second
         * what the headset's microphone hears (the last index, out of the way).
         * The second card, "Virtual", is the software sound cards' (FxSound,
         * VB-Cable: winealsa, Wine patch 0168): one substream each, played
         * to on one side, recorded from on the other */
        char *aloop[] = {"/usr/bin/modprobe", "snd-aloop", "enable=1,1", "index=31,30",
                         "id=" BLUETOOTH_CARD_ID ",Virtual", "pcm_substreams=2,8", NULL};
        run(settle, 0, hostlog, 90);
        run(aloop, 0, hostlog, 10);
        grant_power_knobs();
        setup_sound();
        close(open(HARDWARE_SETTLED, O_WRONLY | O_CREAT | O_CLOEXEC, 0644));
        _exit(0);
    }
    start_network(); /* iwd and the wired loop take adapters as they come */
    sync_time();

    /* The NT world */
    prepare_nt();
    start_image_cache_sweep();
    start_executive();

    /* WSL: wsl.exe and bash.exe run commands in the distributions of
     * C:\ProgramData\Arctic\Lxss\distros through it (docs/updates.md) */
    char *lxss[] = {"/usr/bin/arctic-lxss", NULL};
    if (!access(lxss[0], X_OK))
        lxss_pid = spawn(lxss, 0, hostlog);

    /* Network folders: \\server\share is mounted when a program names it,
     * the computers and their shares are found by ntlanman.dll
     * (docs/M5-network.md) */
    char *smb[] = {"/usr/bin/arctic-smb", NULL};
    if (!access(smb[0], X_OK))
        smb_pid = spawn(smb, 0, hostlog);

    /* Sharing out of Arctic: \\ARCTIC\share served to the network
     * (docs/M5-network.md), the shares themselves set from the "Sharing"
     * tab and the advanced sharing settings page */
    char *smbd[] = {"/usr/bin/arctic-smbd", NULL};
    if (!access(smbd[0], X_OK))
        smbd_pid = spawn(smbd, 0, hostlog);

    /* what programs of Windows that write USB disks need root for (docs/disks.md) */
    char *disk[] = {"/usr/bin/arctic-disk", NULL};
    if (!access(disk[0], X_OK))
        spawn(disk, 0, hostlog);

    /* the handles of the Bluetooth controllers that the Windows side's
     * driver (winebth.sys) needs root for (docs/bluetooth.md) */
    char *bt[] = {"/usr/bin/arctic-bt", NULL};
    if (!access(bt[0], X_OK))
        spawn(bt, 0, hostlog);

    /* A Wine newer than what C:'s registry was made with (an update) makes
     * wineboot bring it up to date: Windows' "getting ready" after updates.
     * Without Mono and Gecko it must not offer to download them: that dialog
     * has no screen yet and waited for ever (the start hung).
     * -r: the Run keys and the Startup folder are explorer's, at logon, as in
     * Windows; wineboot started them too, before the session, and each program
     * ran twice (two Antigravity IDEs on one profile: its webviews found the
     * Service Worker store taken and could not register theirs). */
    char *wineboot[] = {"/usr/bin/ntloader", "winboot.exe", "-r", NULL};   /* wineboot, by its Windows name (ci/wine-names.pl) */
    char stamp[32] = "";
    struct stat inf;
    int updating = 0;
    read_line(REG_DIR "/.update-timestamp", stamp, sizeof(stamp));
    if (!stat("/usr/share/nt/nt.inf", &inf) && strtoull(stamp, NULL, 10) != (unsigned long long)inf.st_mtime &&
        strncmp(stamp, "disable", 7)) {
        say("the registry is brought up to this Wine (%s -> %llu)", stamp, (unsigned long long)inf.st_mtime);
        updating = 1;
        /* a power cut while wineboot rewrites the hives loses them: RegBack
         * then gives back the registry of just before, not of the start
         * that last backed it up (everything since: gone, a service with it) */
        if (!hives_restored)
            back_up_hives();
    }
    /* from where the initrd left the screen; an initrd from before, from 0 */
    const char *left_at = getenv("ARCTIC_UPDATE_PERCENT");
    pid_t progress = updating ? update_progress(left_at ? atoi(left_at) : 0) : 0;
    /* Only then: the programs of HKLM\RunOnce, which wineboot still starts,
     * keep the variable, and a .NET program without mscoree loads no assembly */
    if (updating)
        snprintf(dll_overrides, sizeof(dll_overrides), "NTDLLOVERRIDES=mscoree,mshtml=");
    /* Arctic's own settings go in before wineboot as well as after it: a
     * service the update brings (Appinfo, the broker of User Account Control)
     * is in these .reg files, and services.exe - which wineboot starts - reads
     * the list of services once. Applied only afterwards, a new service would
     * start a whole boot later. What wine.inf then writes over is put back by
     * the second reapply_registry below. */
    if (updating)
        reapply_registry();
    int rc = run(wineboot, 1, ntlog, 300);
    if (updating && rc == 137) {
        /* wineboot hung: every Wine program started after it waits for its
         * boot event (up to 5 minutes each), and the start took 20 minutes to
         * end on a blue screen. Wine stops, the update is tried again at the
         * next start, and this one goes on as a plain start. */
        say("the update of the registry hung: Wine starts again without it");
        kill_nt_programs();
        unlink(REG_DIR "/.update-timestamp");
        updating = 0;
        rc = run(wineboot, 1, ntlog, 300);
    }
    if (updating)
        reapply_registry();
    snprintf(dll_overrides, sizeof(dll_overrides), "NTDLLOVERRIDES=");
    if (progress > 0) {
        kill(progress, SIGKILL);
        waitpid(progress, NULL, 0);
        bootanim_send(anim, "update Робота з оновленнями, виконано 100%%\tНе вимикайте комп’ютер");
        sleep(1);
    }
    bootanim_send(anim, "boot");
    mirror_ntlog();
    if (rc == 126 || rc == 127)
        nt_stop("SESSION3_INITIALIZATION_FAILED", "wineboot");

    char *ver[] = {"/usr/bin/ntloader", "cmd.exe", "/c", "ver", NULL};
    char *out = capture(ver, 120);
    for (char *p = out; *p; p++)
        if (*p == '\r' || *p == '\n')
            *p = ' ';
    announce("NT ready in %.1f s: %s", uptime(), out);
    /* Arctic's registry says Windows 11; an empty one, Wine's Windows 10 */
    arctic_registry = strstr(out, "10.0.22") != NULL;

    char *tasklist[] = {"/usr/bin/ntloader", "tasklist.exe", NULL};
    out = capture(tasklist, 120);
    for (char *line = strtok(out, "\r\n"); line; line = strtok(NULL, "\r\n"))
        announce("  %s", line);

    if (strstr(cmdline_buf, "arctic.stoptest=nt"))
        nt_stop("MANUALLY_INITIATED_CRASH", "arctic.stoptest");

    if (!stopped)
        start_session(drm_debug);

    int keys_applied = 0;
    hang_log = say;
    for (unsigned int tick = 0;; tick++) {
        int status;
        pid_t r;

        while ((r = waitpid(-1, &status, WNOHANG)) > 0)
            child_exited(r, status);
        if (!shell_pid)
            start_shell();
        mirror_ntlog();
        /* NT says a thread waited too long: where all of them wait, now */
        if (tick % 5 == 0)
            hang_watch(ntlog, LOG_DIR, nt_uid);
        serve_ejects();
        serve_power();
        serve_time();
        serve_game_mode();
        serve_keys();
        if (!keys_applied && !access(HARDWARE_SETTLED, F_OK)) {
            apply_learned_keys();
            keys_applied = 1;
            tuning_log = say;
            tuning_boot(c_on_disk, nt_uid, nt_gid);
        }
        tuning_tick();
        /* dwm.exe has had its first frames on the screen: the boot screen goes */
        if (anim >= 0 && !stopped && desktop_at && uptime() > desktop_at) {
            close(anim);
            anim = -1;
        }
        /* the first copy once the desktop had time to come, then every half
         * minute; on a C: that keeps them the kernel's log goes with the others */
        if (tick % 150 == 75) {
            save_logs();
            log_memory();
            if (ntos_on) { /* the executive's lock, its totals (docs/ntos.md, «Замки») */
                static char stats[8192];
                long n = syscall(__NR_nt_admin, NT_ADMIN_LOCK_STATS, 0, stats, sizeof(stats) - 1);
                if (n > 0) {
                    stats[n] = 0;
                    say("ntos lock: %.*s", (int)strcspn(stats, "\n"), stats);
                }
            }
            if (c_on_disk) {
                static int hardware_written, hives_backed_up;
                if (!hardware_written++)
                    write_hardware(LOG_DIR);
                write_kernel_log(LOG_DIR);
                /* on the disk every half minute: a session that hangs and is
                 * ended with the power button keeps its logs to the end */
                if (hostlog >= 0)
                    fsync(hostlog);
                if (ntlog >= 0)
                    fsync(ntlog);
                /* a desktop up for a minute with its shell: the registry works */
                if (!hives_backed_up && arctic_registry && !stopped && desktop_at && uptime() > desktop_at + 60 &&
                    shell_pid) {
                    back_up_hives();
                    hives_backed_up = 1;
                }
            }
        }
        /* a USB network adapter plugged in, a udhcpc that ended */
        if (tick % 10 == 0)
            serve_wired();
        serve_netcfg();
        if (tick % 15 == 7)
            serve_alternate();
        if (tick % 15 == 5)
            protect_system_processes();
        usleep(200000);
    }
}
