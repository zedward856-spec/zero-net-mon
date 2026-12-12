// zero-net-mon-wifiscan: the one privileged piece of Zero Net Mon's MONSCN.
//
// It makes a USB Wi-Fi adapter listen (monitor mode), hops channels, and writes what it hears
// to its standard output as small records; when it ends, for whatever reason, it puts the
// adapter back as it was and hands it back to NetworkManager.
//
// How it listens: the adapter's own interface is taken from NetworkManager and set down, and a
// second, monitor-only interface ("optmon0") is added on the same radio; that one is removed
// again at the end. (With the rtw89 USB driver, turning the adapter's own interface into a
// monitor leaves the radio deaf on every channel but the last one it was connected on.) A
// driver that can't add an interface gets its own interface switched to monitor and back.
//
// What it does not do, by construction:
//   - it never sends: the packet socket is only ever read (there is no send call in this file)
//   - it never writes a capture: there is no file output at all
//   - it passes on whole frames only for beacons and probe responses (what a network says about
//     itself); of every other frame at most the radio's notes and the 24-byte 802.11 header
//     (kind and addresses) leave this program; control frames are only counted
//     ... unless the app asks for "full" (MONSCN's packet recording, which the user starts): then
//     every frame goes out whole, with its time, for the app to save as a .pcap
//   - it only works on a USB adapter: the built-in radio is refused
//
//   zero-net-mon-wifiscan run <iface> [seconds] [full]   capture until stdin closes, a signal, or the
//                                                      time is up (0 seconds = no limit)
//   zero-net-mon-wifiscan http <iface> [seconds]         watch THIS device's own plain HTTP (port 80) on
//                                                      a normal interface (wlan0/eth0): never changes the
//                                                      radio, reads only, reports the sites it visits
//   zero-net-mon-wifiscan restore <iface>         put an adapter left in monitor mode back
//   zero-net-mon-wifiscan check                   exit 0 when run with admin rights
//   sudo zero-net-mon-wifiscan --allow            let this user run it without a password from now on
//   sudo zero-net-mon-wifiscan --forbid           take that back
//
// Records on stdout: 1 byte kind, 2 bytes length (little endian), then that many bytes.
//   'F' a frame (radiotap header + 802.11, cut as said above)
//   'C' the channel now listened on: u16 channel, u16 MHz
//   'K' u32: control frames counted since the last 'K'
//   'S' a state word ("monitor", "restored"),  'E' an error line
//   'P' (full only, instead of 'F') u64 microseconds since 1970, then the whole frame (radiotap + 802.11)
//   'H' (http only) one HTTP line of text: ">METHOD host path" a request this device sent,
//       "<CODE host" a reply it got (host carried over from the matching request)
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <arpa/inet.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>

#include <linux/genetlink.h>
#include <netinet/ip.h>
#include <netinet/ip6.h>
#include <netinet/tcp.h>
#include <strings.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <linux/netlink.h>
#include <linux/nl80211.h>
#include <linux/ethtool.h>
#include <linux/sockios.h>

#define SUDOERS_FILE "/etc/sudoers.d/zero-net-mon-wifiscan"

#define MON_NAME "optmon0"

static char g_if[IFNAMSIZ];          // the adapter's own interface
static char g_cap[IFNAMSIZ];         // the one listened on: MON_NAME, or the adapter's own
static int g_ifindex = 0, g_capindex = 0;
static int g_changed = 0;            // the adapter was touched: restore it on the way out
static int g_own_type = 0;           // the adapter's own interface was switched to monitor
static int g_nexmon = 0;             // the built-in CYW43439 listening through nexmon firmware (see below)
static int g_conn = 0;               // nexmon while still connected to the router: hears every frame (below)
static char g_join[40];              // "join=<ssid>": join that network first (open, or saved), then listen connected
static char g_prev[40], g_temp[40];  // the connection to go back to after; a profile made only for this
static int g_lock = 0;               // "ch<N>": listen on channel N only (0 = hop / where the chip is)
static volatile sig_atomic_t g_stop = 0;
static int g_nl = -1, g_family = -1;
static uint32_t g_seq = 1;

// ------------------------------------------------------------------ output
static unsigned char g_out[32768];
static size_t g_out_n = 0;
static int g_out_dead = 0;

static void out_flush(void) {
    size_t at = 0;
    while (at < g_out_n && !g_out_dead) {
        ssize_t w = write(STDOUT_FILENO, g_out + at, g_out_n - at);
        if (w < 0) {
            if (errno == EINTR) continue;
            g_out_dead = 1;   // the reader is gone
            g_stop = 1;
            break;
        }
        at += (size_t)w;
    }
    g_out_n = 0;
}

static void emit(char kind, const void* data, size_t len) {
    if (len > 4000) len = 4000;
    if (g_out_n + 3 + len > sizeof g_out) out_flush();
    g_out[g_out_n++] = (unsigned char)kind;
    g_out[g_out_n++] = (unsigned char)(len & 0xFF);
    g_out[g_out_n++] = (unsigned char)(len >> 8);
    memcpy(g_out + g_out_n, data, len);
    g_out_n += len;
}

static void emit_text(char kind, const char* s) {
    emit(kind, s, strlen(s));
    out_flush();
}

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void nap_ms(int ms) {
    struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

// ------------------------------------------------------------------ which adapter
// A wireless interface on the USB bus, and nothing else: the built-in radio (SDIO / PCI /
// platform) is the device's own connection and is never touched.
static int iface_ok(const char* ifn, const char** why) {
    size_t n = strlen(ifn);
    if (n == 0 || n >= IFNAMSIZ) { *why = "not an interface name"; return 0; }
    for (size_t i = 0; i < n; ++i) {
        char c = ifn[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            *why = "not an interface name";
            return 0;
        }
    }
    char path[128], real[PATH_MAX];
    snprintf(path, sizeof path, "/sys/class/net/%s/phy80211", ifn);
    if (access(path, F_OK) != 0) { *why = "not a Wi-Fi interface"; return 0; }
    snprintf(path, sizeof path, "/sys/class/net/%s/device/subsystem", ifn);
    if (!realpath(path, real)) { *why = "can't tell what the interface is on"; return 0; }
    const char* base = strrchr(real, '/');
    if (!base || strcmp(base + 1, "usb") != 0) { *why = "not a USB adapter: the built-in radio is left alone"; return 0; }
    return 1;
}

static int iface_ok_builtin(const char* ifn, const char** why) {
    size_t n = strlen(ifn);
    if (n == 0 || n >= IFNAMSIZ) { *why = "not an interface name"; return 0; }
    for (size_t i = 0; i < n; ++i) {
        char c = ifn[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            *why = "not an interface name";
            return 0;
        }
    }
    char path[128];
    snprintf(path, sizeof path, "/sys/class/net/%s/phy80211", ifn);
    if (access(path, F_OK) != 0) { *why = "not a Wi-Fi interface"; return 0; }
    return 1;
}

static int iface_is_monitor(const char* ifn) {
    char path[128], buf[16] = {0};
    snprintf(path, sizeof path, "/sys/class/net/%s/type", ifn);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t r = read(fd, buf, sizeof buf - 1);
    close(fd);
    return r > 0 && atoi(buf) == 803;   // ARPHRD_IEEE80211_RADIOTAP
}

// ------------------------------------------------------------------ small tools
static int run_quiet(const char* const argv[], int wait_s) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); }
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        execv(argv[0], (char* const*)argv);
        _exit(127);
    }
    int st = 0;
    for (int i = 0; i < wait_s * 20; ++i) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        if (r < 0 && errno != EINTR) return -1;
        nap_ms(50);
    }
    kill(pid, SIGKILL);
    waitpid(pid, &st, 0);
    return -1;
}

static const char* nmcli_path(void) {
    static const char* const places[] = {"/usr/bin/nmcli", "/bin/nmcli", "/usr/local/bin/nmcli"};
    for (size_t i = 0; i < sizeof places / sizeof places[0]; ++i)
        if (access(places[i], X_OK) == 0) return places[i];
    return NULL;
}

// Runs argv, returns its stdout (first [len-1] bytes, trailing newline cut); -1 if it failed.
static int run_out(const char* const argv[], int wait_s, char* out, size_t len) {
    int pp[2];
    if (pipe(pp) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) { close(pp[0]); close(pp[1]); return -1; }
    if (pid == 0) {
        int nul = open("/dev/null", O_RDWR);
        dup2(nul, 0); dup2(pp[1], 1); dup2(nul, 2);
        execv(argv[0], (char* const*)argv);
        _exit(127);
    }
    close(pp[1]);
    size_t got = 0;
    int64_t until = now_ms() + wait_s * 1000;
    fcntl(pp[0], F_SETFL, O_NONBLOCK);
    int st = 0, done = 0;
    while (!done && now_ms() < until) {
        char b[256];
        ssize_t r = read(pp[0], b, sizeof b);
        if (r > 0) { size_t k = (size_t)r; if (got + k > len - 1) k = len - 1 - got; memcpy(out + got, b, k); got += k; continue; }
        if (waitpid(pid, &st, WNOHANG) == pid) done = 1; else nap_ms(30);
    }
    if (!done) { kill(pid, SIGKILL); waitpid(pid, &st, 0); }
    close(pp[0]);
    out[got] = 0;
    while (got && (out[got - 1] == '\n' || out[got - 1] == ' ')) out[--got] = 0;
    return done && WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : -1;
}

// The saved Wi-Fi profile (UUID) for [ssid], into [uuid]; 0 if there is none.
static int saved_profile(const char* ssid, char* uuid, size_t len) {
    static char list[8192];
    const char* const a[] = {nmcli_path(), "-t", "-f", "UUID,TYPE", "connection", "show", NULL};
    if (run_out(a, 8, list, sizeof list) != 0) return 0;
    for (char* line = strtok(list, "\n"); line; line = strtok(NULL, "\n")) {
        char* c = strchr(line, ':');
        if (!c || strcmp(c + 1, "802-11-wireless") != 0) continue;
        *c = 0;
        char one[80];
        const char* const b[] = {nmcli_path(), "-g", "802-11-wireless.ssid", "connection", "show", "uuid", line, NULL};
        // (strtok's state survives: run_out does not use it)
        if (run_out(b, 8, one, sizeof one) == 0 && strcmp(one, ssid) == 0) { snprintf(uuid, len, "%s", line); return 1; }
    }
    return 0;
}

static int wifi_up(void) {
    char path[96], st[16] = {0};
    snprintf(path, sizeof path, "/sys/class/net/%s/operstate", g_if);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) { if (read(fd, st, sizeof st - 1) < 0) {} close(fd); }
    return strncmp(st, "up", 2) == 0;
}

// Joins g_join on g_if (its saved profile, or as an open network); remembers what to go back to.
static int join_network(void) {
    const char* const a[] = {nmcli_path(), "-g", "GENERAL.CON-UUID", "device", "show", g_if, NULL};
    if (run_out(a, 8, g_prev, sizeof g_prev) != 0) g_prev[0] = 0;
    char ssid_now[80] = {0};
    if (g_prev[0]) {
        const char* const b[] = {nmcli_path(), "-g", "802-11-wireless.ssid", "connection", "show", "uuid", g_prev, NULL};
        run_out(b, 8, ssid_now, sizeof ssid_now);
        if (strcmp(ssid_now, g_join) == 0 && wifi_up()) { g_prev[0] = 0; return 0; }   // already on it
    }
    char uuid[40];
    int r;
    if (saved_profile(g_join, uuid, sizeof uuid)) {
        const char* const c[] = {nmcli_path(), "--wait", "25", "connection", "up", "uuid", uuid, "ifname", g_if, NULL};
        r = run_quiet(c, 30);
    } else {   // not saved: only an open network can be joined; the profile made is removed after
        static char list[8192];
        const char* const l[] = {nmcli_path(), "-t", "-f", "SSID,SECURITY", "device", "wifi", "list", "--rescan", "no", NULL};
        if (run_out(l, 10, list, sizeof list) != 0) return -1;
        int open_net = 0;
        for (char* line = strtok(list, "\n"); line; line = strtok(NULL, "\n")) {
            char* c = strrchr(line, ':');   // SECURITY is last; "" or "--" = open
            if (!c) continue;
            *c = 0;
            // the SSID field escapes ':' as "\:"
            char name[80]; size_t k = 0;
            for (const char* q = line; *q && k < sizeof name - 1; ++q) { if (*q == '\\' && q[1]) ++q; name[k++] = *q; }
            name[k] = 0;
            if (strcmp(name, g_join) == 0 && (c[1] == 0 || strcmp(c + 1, "--") == 0)) open_net = 1;
        }
        if (!open_net) { g_prev[0] = 0; return -1; }   // secured and no password here: don't touch Wi-Fi
        const char* const c[] = {nmcli_path(), "--wait", "25", "device", "wifi", "connect", g_join, "ifname", g_if, NULL};
        r = run_quiet(c, 30);
        const char* const d[] = {nmcli_path(), "-g", "GENERAL.CON-UUID", "device", "show", g_if, NULL};
        if (run_out(d, 8, g_temp, sizeof g_temp) != 0) g_temp[0] = 0;
        if (g_temp[0] && strcmp(g_temp, g_prev) == 0) g_temp[0] = 0;
    }
    for (int i = 0; i < 50 && !wifi_up(); ++i) nap_ms(100);
    return r == 0 && wifi_up() ? 0 : -1;
}

// Back to the connection there was before join_network (and drop a profile it made).
static void unjoin_network(void) {
    if (g_temp[0]) {
        const char* const c[] = {nmcli_path(), "connection", "delete", "uuid", g_temp, NULL};
        run_quiet(c, 10);
    }
    if (g_prev[0]) {
        const char* const c[] = {nmcli_path(), "--wait", "20", "connection", "up", "uuid", g_prev, "ifname", g_if, NULL};
        run_quiet(c, 25);
    }
    g_prev[0] = g_temp[0] = 0;
}

static void nm_managed(int yes) {
    const char* nm = nmcli_path();
    if (!nm) return;
    const char* const argv[] = {nm, "device", "set", g_if, "managed", yes ? "yes" : "no", NULL};
    run_quiet(argv, 10);
}

static int link_set(const char* ifn, int up) {
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return -errno;
    struct ifreq ifr;
    memset(&ifr, 0, sizeof ifr);
    snprintf(ifr.ifr_name, IFNAMSIZ, "%s", ifn);
    int r = 0;
    if (ioctl(s, SIOCGIFFLAGS, &ifr) < 0) r = -errno;
    else {
        if (up) ifr.ifr_flags |= IFF_UP; else ifr.ifr_flags &= ~IFF_UP;
        if (ioctl(s, SIOCSIFFLAGS, &ifr) < 0) r = -errno;
    }
    close(s);
    return r;
}

// ------------------------------------------------------------------ nl80211, by hand
struct nlreq {
    struct nlmsghdr n;
    struct genlmsghdr g;
    char attrs[256];
};

static void req_init(struct nlreq* r, int type, int cmd) {
    memset(r, 0, sizeof *r);
    r->n.nlmsg_len = NLMSG_LENGTH(GENL_HDRLEN);
    r->n.nlmsg_type = (uint16_t)type;
    r->n.nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK;
    r->g.cmd = (uint8_t)cmd;
    r->g.version = 1;
}

static void req_put(struct nlreq* r, int type, const void* data, size_t len) {
    struct nlattr* a = (struct nlattr*)((char*)r + NLMSG_ALIGN(r->n.nlmsg_len));
    if (NLMSG_ALIGN(r->n.nlmsg_len) + NLA_ALIGN(NLA_HDRLEN + len) > sizeof *r) return;
    a->nla_type = (uint16_t)type;
    a->nla_len = (uint16_t)(NLA_HDRLEN + len);
    memcpy((char*)a + NLA_HDRLEN, data, len);
    r->n.nlmsg_len = (uint32_t)(NLMSG_ALIGN(r->n.nlmsg_len) + NLA_ALIGN(a->nla_len));
}

// Sends the request and waits for the kernel's answer: 0 or -errno. [family] gets the id
// from a "which family" answer.
static int req_talk(struct nlreq* r, int* family) {
    r->n.nlmsg_seq = ++g_seq;
    if (send(g_nl, r, r->n.nlmsg_len, 0) < 0) return -errno;
    char buf[8192];
    for (int tries = 0; tries < 16; ++tries) {
        ssize_t got = recv(g_nl, buf, sizeof buf, 0);
        if (got < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }
        unsigned left = (unsigned)got;
        for (struct nlmsghdr* h = (struct nlmsghdr*)buf; NLMSG_OK(h, left); h = NLMSG_NEXT(h, left)) {
            if (h->nlmsg_seq != g_seq) continue;
            if (h->nlmsg_type == NLMSG_ERROR) return ((struct nlmsgerr*)NLMSG_DATA(h))->error;
            if (family && h->nlmsg_len >= NLMSG_LENGTH(GENL_HDRLEN)) {
                int alen = (int)h->nlmsg_len - (int)NLMSG_LENGTH(GENL_HDRLEN);
                struct nlattr* a = (struct nlattr*)((char*)NLMSG_DATA(h) + GENL_HDRLEN);
                while (alen >= (int)NLA_HDRLEN && a->nla_len >= NLA_HDRLEN && (int)a->nla_len <= alen) {
                    if (a->nla_type == CTRL_ATTR_FAMILY_ID && a->nla_len >= NLA_HDRLEN + 2)
                        *family = *(uint16_t*)((char*)a + NLA_HDRLEN);
                    alen -= (int)NLA_ALIGN(a->nla_len);
                    a = (struct nlattr*)((char*)a + NLA_ALIGN(a->nla_len));
                }
            }
        }
    }
    return -ETIMEDOUT;
}

static int nl_open(void) {
    if (g_nl >= 0) return 0;
    g_nl = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_GENERIC);
    if (g_nl < 0) return -errno;
    struct sockaddr_nl sa;
    memset(&sa, 0, sizeof sa);
    sa.nl_family = AF_NETLINK;
    if (bind(g_nl, (struct sockaddr*)&sa, sizeof sa) < 0) return -errno;
    struct timeval tv = {3, 0};
    setsockopt(g_nl, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    struct nlreq r;
    req_init(&r, GENL_ID_CTRL, CTRL_CMD_GETFAMILY);
    req_put(&r, CTRL_ATTR_FAMILY_NAME, "nl80211", 8);
    int e = req_talk(&r, &g_family);
    if (e < 0) return e;
    return g_family > 0 ? 0 : -ENOENT;
}

static int wifi_set_type(uint32_t iftype) {
    struct nlreq r;
    uint32_t idx = (uint32_t)g_ifindex;
    req_init(&r, g_family, NL80211_CMD_SET_INTERFACE);
    req_put(&r, NL80211_ATTR_IFINDEX, &idx, 4);
    req_put(&r, NL80211_ATTR_IFTYPE, &iftype, 4);
    return req_talk(&r, NULL);
}

// The monitor-only interface on the adapter's radio; 0 or -errno.
static int wifi_add_monitor(void) {
    char path[128], buf[16] = {0};
    snprintf(path, sizeof path, "/sys/class/net/%s/phy80211/index", g_if);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    ssize_t got = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (got <= 0) return -EIO;
    struct nlreq r;
    uint32_t phy = (uint32_t)atoi(buf), type = NL80211_IFTYPE_MONITOR;
    req_init(&r, g_family, NL80211_CMD_NEW_INTERFACE);
    req_put(&r, NL80211_ATTR_WIPHY, &phy, 4);
    req_put(&r, NL80211_ATTR_IFNAME, MON_NAME, sizeof MON_NAME);
    req_put(&r, NL80211_ATTR_IFTYPE, &type, 4);
    return req_talk(&r, NULL);
}

// Removes the monitor-only interface, if there is one and it is on this adapter's radio.
static void wifi_del_monitor(void) {
    char a[PATH_MAX], b[PATH_MAX], path[128];
    if (!realpath("/sys/class/net/" MON_NAME "/phy80211", a)) return;
    snprintf(path, sizeof path, "/sys/class/net/%s/phy80211", g_if);
    if (!realpath(path, b) || strcmp(a, b) != 0) return;
    uint32_t idx = if_nametoindex(MON_NAME);
    if (!idx) return;
    link_set(MON_NAME, 0);
    struct nlreq r;
    req_init(&r, g_family, NL80211_CMD_DEL_INTERFACE);
    req_put(&r, NL80211_ATTR_IFINDEX, &idx, 4);
    req_talk(&r, NULL);
}

static int wifi_set_freq(uint32_t mhz) {
    struct nlreq r;
    uint32_t idx = (uint32_t)g_capindex, ht20 = NL80211_CHAN_HT20;
    req_init(&r, g_family, NL80211_CMD_SET_WIPHY);
    req_put(&r, NL80211_ATTR_IFINDEX, &idx, 4);
    req_put(&r, NL80211_ATTR_WIPHY_FREQ, &mhz, 4);
    req_put(&r, NL80211_ATTR_WIPHY_CHANNEL_TYPE, &ht20, 4);
    return req_talk(&r, NULL);
}

// ------------------------------------------------------------------ nexmon (built-in CYW43439)
// The CardputerZero's own Wi-Fi chip has no monitor mode in its stock firmware. Flint's patched
// build of it (nexmon, firmware 7.95.49, github.com/flintdevices/nexmon) adds a listen-only one,
// switched with nexutil on the chip's own interface: no radiotap header, no channel control.
// Learned on the real device (2026-12-09), all of which hang the chip until it is reset:
//   - any chanspec command (set or get) while the patched firmware runs;
//   - turning monitor mode off again (-m0) and then handing the interface back to NetworkManager.
// So listening never changes channel (it hears the channel the chip is on), and stopping is a
// reload of the driver, which loads the firmware fresh. After a reload the interface can come
// back under another name, so the chip is found again by being the Wi-Fi radio not on USB.
#define NX_DIR "/usr/lib/zero-net-mon/nexmon"
#define NX_NEXUTIL NX_DIR "/nexutil"
#define NX_BIN NX_DIR "/cyfmac43439-sdio.49-nexmon.bin"
#define NX_CLM NX_DIR "/cyfmac43439-sdio.49-nexmon.clm_blob"
#define NX_STOCK_BIN NX_DIR "/stock/cyfmac43439-sdio.bin"
#define NX_STOCK_CLM NX_DIR "/stock/cyfmac43439-sdio.clm_blob"
#define NX_LIVE_BIN "/lib/firmware/cypress/cyfmac43439-sdio.bin"
#define NX_LIVE_CLM "/lib/firmware/cypress/cyfmac43439-sdio.clm_blob"
#define NX_MARK "/run/zero-net-mon-nexmon"   // exists while the built-in radio is listening

// The driver reports only the firmware's ID (FWID): this one is Flint's 7.95.49 nexmon build
// (the CardputerZero's own firmware 7.95.75 is 01-bb9b5b66).
#define NX_FWID "01-c51d9400"
// The listening firmware is a patch of exactly this original: it only goes in over it.
#define NX_STOCK_FWID "01-bb9b5b66"
// The running firmware's ID on ifn into out ("" if not the brcmfmac driver): 1 if read.
static int fw_id(const char* ifn, char* out, size_t len) {
    out[0] = 0;
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return 0;
    struct ethtool_drvinfo d;
    memset(&d, 0, sizeof d);
    d.cmd = ETHTOOL_GDRVINFO;
    struct ifreq ifr;
    memset(&ifr, 0, sizeof ifr);
    snprintf(ifr.ifr_name, IFNAMSIZ, "%s", ifn);
    ifr.ifr_data = (char*)&d;
    int ok = ioctl(s, SIOCETHTOOL, &ifr) == 0 && strcmp(d.driver, "brcmfmac") == 0;
    close(s);
    if (ok) snprintf(out, len, "%s", d.fw_version);
    return ok;
}
static int nexmon_loaded(const char* ifn) {
    char id[64];
    return fw_id(ifn, id, sizeof id) && strcmp(id, NX_FWID) == 0;
}

// The built-in Wi-Fi radio's interface name (a wireless interface whose device isn't on USB).
static int find_builtin(char* out, size_t len) {
    static const char* const names[] = {"wlan0", "wlan1", "wlan2", "wlan3"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i) {
        char path[128], real[PATH_MAX];
        snprintf(path, sizeof path, "/sys/class/net/%s/phy80211", names[i]);
        if (access(path, F_OK) != 0) continue;
        snprintf(path, sizeof path, "/sys/class/net/%s/device/subsystem", names[i]);
        if (!realpath(path, real)) continue;
        const char* base = strrchr(real, '/');
        if (base && strcmp(base + 1, "usb") == 0) continue;
        snprintf(out, len, "%s", names[i]);
        return 1;
    }
    return 0;
}

// Both files hold the same bytes.
static int same_file(const char* a, const char* b) {
    int fa = open(a, O_RDONLY | O_CLOEXEC), fb = open(b, O_RDONLY | O_CLOEXEC);
    int same = fa >= 0 && fb >= 0;
    unsigned char x[8192], y[8192];
    while (same) {
        ssize_t n = read(fa, x, sizeof x), m = read(fb, y, sizeof y);
        if (n != m || n < 0) same = 0;
        else if (n == 0) break;
        else if (memcmp(x, y, (size_t)n) != 0) same = 0;
    }
    if (fa >= 0) close(fa);
    if (fb >= 0) close(fb);
    return same;
}

// Copy src over dst through a temporary file and a rename, so dst is never half written.
static int copy_file(const char* src, const char* dst) {
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof tmp, "%s.znm-tmp", dst);
    int in = open(src, O_RDONLY | O_CLOEXEC);
    if (in < 0) return -1;
    int out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (out < 0) { close(in); return -1; }
    unsigned char b[8192];
    ssize_t n;
    int bad = 0;
    while ((n = read(in, b, sizeof b)) > 0)
        if (write(out, b, (size_t)n) != n) { bad = 1; break; }
    if (n < 0) bad = 1;
    if (fsync(out) != 0) bad = 1;
    close(in);
    if (close(out) != 0) bad = 1;
    if (bad || rename(tmp, dst) != 0) { unlink(tmp); return -1; }
    return 0;
}

// Reload the Wi-Fi driver: the chip starts over with whatever firmware file is in place.
// The SDIO host the built-in Wi-Fi chip sits on: the mmc host with a Broadcom (0x02d0) SDIO
// function. Fills "<driver dir>" and "<device name>" for an unbind / bind. Never the SD card's host.
static int sdio_host(char* drv, size_t dlen, char* dev, size_t vlen) {
    for (int h = 0; h < 4; ++h) {
        char p[160], v[16] = "";
        snprintf(p, sizeof p, "/sys/class/mmc_host/mmc%d/mmc%d:0001/mmc%d:0001:1/vendor", h, h, h);
        FILE* f = fopen(p, "r");
        if (!f) continue;
        const int ok = fgets(v, sizeof v, f) != NULL;
        fclose(f);
        if (!ok || (strncmp(v, "0x02d0", 6) != 0 && strncmp(v, "0x04b4", 6) != 0)) continue;
        char link[PATH_MAX], tgt[PATH_MAX];
        snprintf(link, sizeof link, "/sys/class/mmc_host/mmc%d/device", h);
        ssize_t n = readlink(link, tgt, sizeof tgt - 1);
        if (n <= 0) continue;
        tgt[n] = 0;
        const char* base = strrchr(tgt, '/');
        snprintf(dev, vlen, "%s", base ? base + 1 : tgt);
        snprintf(link, sizeof link, "/sys/class/mmc_host/mmc%d/device/driver", h);
        n = readlink(link, tgt, sizeof tgt - 1);
        if (n <= 0) continue;
        tgt[n] = 0;
        base = strrchr(tgt, '/');
        snprintf(drv, dlen, "/sys/bus/platform/drivers/%s", base ? base + 1 : tgt);
        return 1;
    }
    return 0;
}

static int write_str(const char* path, const char* v) {
    const int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    const ssize_t n = write(fd, v, strlen(v));
    close(fd);
    return n == (ssize_t)strlen(v) ? 0 : -1;
}

static int wait_builtin(int tenths) {
    for (int i = 0; i < tenths; ++i) {
        char n[IFNAMSIZ];
        if (find_builtin(n, sizeof n)) { snprintf(g_if, sizeof g_if, "%s", n); return 1; }
        nap_ms(100);
    }
    return 0;
}

// Restart the Wi-Fi driver so the chip loads the firmware file that is in place now.
// Quiet first (interface down: nothing in flight on the SDIO bus while the driver goes), then a
// pause before loading again. If the chip doesn't come back ("dongle is not responding"), reset
// its SDIO slot (unbind / bind the host: the card is set up from scratch) and load once more.
static void nexmon_reload(void) {
    const char* const off_cyw[] = {"/usr/sbin/modprobe", "-r", "brcmfmac_cyw", NULL};
    const char* const off[] = {"/usr/sbin/modprobe", "-r", "brcmfmac", NULL};
    const char* const on[] = {"/usr/sbin/modprobe", "brcmfmac", NULL};
    char drv[PATH_MAX] = "", dev[64] = "", path[PATH_MAX + 16];
    const int have_host = sdio_host(drv, sizeof drv, dev, sizeof dev);   // while the chip is still known
    char ifn[IFNAMSIZ];
    if (find_builtin(ifn, sizeof ifn)) { link_set(ifn, 0); nap_ms(1000); }
    run_quiet(off_cyw, 20);
    run_quiet(off, 20);
    nap_ms(1500);
    run_quiet(on, 20);
    if (wait_builtin(150)) return;                     // up to 15 s for the interface to appear
    if (!have_host) return;
    fprintf(stderr, "the Wi-Fi chip didn't answer: resetting its SDIO slot (%s)\n", dev);
    run_quiet(off_cyw, 20);
    run_quiet(off, 20);
    snprintf(path, sizeof path, "%s/unbind", drv);
    write_str(path, dev);
    nap_ms(1500);
    snprintf(path, sizeof path, "%s/bind", drv);
    write_str(path, dev);
    nap_ms(1500);
    run_quiet(on, 20);
    wait_builtin(150);
}

// "nexmon status|on|off": is the listening firmware installed / running, and put it in or take
// it out. Takes effect at the next start of the CardputerZero. The original firmware is kept in
// NX_DIR/stock the first time, and never overwritten with the patched one.
static int nexmon_cmd(const char* what) {
    char ifn[IFNAMSIZ] = "";
    const int have = find_builtin(ifn, sizeof ifn);
    const int installed = same_file(NX_LIVE_BIN, NX_BIN), stock = access(NX_STOCK_BIN, R_OK) == 0;
    if (strcmp(what, "status") == 0) {
        printf("chip=%d shipped=%d installed=%d running=%d stock=%d iface=%s\n", access(NX_LIVE_BIN, F_OK) == 0,
               access(NX_BIN, R_OK) == 0, installed, have && nexmon_loaded(ifn), stock, have ? ifn : "-");
        return 0;
    }
    if (geteuid() != 0) { fprintf(stderr, "needs admin rights\n"); return 1; }
    if (access(NX_LIVE_BIN, F_OK) != 0) { fprintf(stderr, "this isn't a CardputerZero's Wi-Fi chip (CYW43439)\n"); return 3; }
    if (strcmp(what, "on") == 0) {
        if (access(NX_BIN, R_OK) != 0 || access(NX_CLM, R_OK) != 0) { fprintf(stderr, "the listening firmware isn't installed with the app\n"); return 3; }
        // Only over the exact original it was made from: another firmware (another system image,
        // a newer chip build) may not get on with the patch, and a hung chip needs a restart.
        char id[64] = "";
        if (!installed && !(have && fw_id(ifn, id, sizeof id) && (strcmp(id, NX_STOCK_FWID) == 0 || strcmp(id, NX_FWID) == 0))) {
            fprintf(stderr, "this Wi-Fi firmware (%s) isn't the one the listening firmware was made for: not changing it\n",
                    id[0] ? id : "unknown");
            return 5;
        }
        if (!stock) {
            if (installed) { fprintf(stderr, "no copy of the original firmware to go back to: not changing anything\n"); return 3; }
            mkdir(NX_DIR "/stock", 0755);
            if (copy_file(NX_LIVE_BIN, NX_STOCK_BIN) != 0 || copy_file(NX_LIVE_CLM, NX_STOCK_CLM) != 0) {
                fprintf(stderr, "could not keep a copy of the original firmware\n");
                return 4;
            }
        }
        if (copy_file(NX_BIN, NX_LIVE_BIN) != 0 || copy_file(NX_CLM, NX_LIVE_CLM) != 0) { fprintf(stderr, "could not put the firmware in place\n"); return 4; }
        sync();
        printf("on: restart the CardputerZero to start using it\n");
        return 0;
    }
    if (strcmp(what, "reload") == 0) {
        // Start the firmware now in place (no restart of the device): a driver reload, only while
        // nothing listens (a reload during a connected listen once hung the chip).
        if (access(NX_MARK, F_OK) == 0 || (have && iface_is_monitor(ifn))) { fprintf(stderr, "stop listening first\n"); return 6; }
        nexmon_reload();
        char n[IFNAMSIZ] = "";
        const int back = find_builtin(n, sizeof n);
        printf("reloaded: running=%d iface=%s\n", back && nexmon_loaded(n), back ? n : "-");
        return back ? 0 : 7;
    }
    if (strcmp(what, "off") == 0) {
        if (!stock) { fprintf(stderr, "no copy of the original firmware\n"); return 3; }
        if (copy_file(NX_STOCK_BIN, NX_LIVE_BIN) != 0 || copy_file(NX_STOCK_CLM, NX_LIVE_CLM) != 0) { fprintf(stderr, "could not put the original firmware back\n"); return 4; }
        sync();
        printf("off: restart the CardputerZero to finish\n");
        return 0;
    }
    fprintf(stderr, "usage: nexmon status|on|off|reload\n");
    return 2;
}

// ------------------------------------------------------------------ there and back
// Managed mode again, and NetworkManager's again. Safe to call twice, and from a signal
// handler (system calls only, plus a fork for nmcli).
static void restore_iface(void) {
    if (!g_changed) return;
    g_changed = 0;
    if (g_nexmon && g_conn) {   // connected: -m0, as Flint does (a driver reload here crashed the chip)
        const char* const argv[] = {NX_NEXUTIL, "-I", g_if, "-m0", NULL};
        if (run_quiet(argv, 8) != 0) { nexmon_reload(); nm_managed(1); }
        unjoin_network();
        unlink(NX_MARK);
        emit_text('S', "restored");
        return;
    }
    if (g_nexmon) {                                    // see "nexmon" above: never -m0, reload instead
        nexmon_reload();
        unlink(NX_MARK);
        nm_managed(1);
        emit_text('S', "restored");
        return;
    }
    int e = nl_open();
    if (e == 0) wifi_del_monitor();
    if (g_own_type || iface_is_monitor(g_if)) {
        link_set(g_if, 0);
        e = -1;
        if (nl_open() == 0) {
            for (int i = 0; i < 3 && e != 0; ++i) {
                e = wifi_set_type(NL80211_IFTYPE_STATION);
                if (e != 0) nap_ms(200);
            }
        }
        g_own_type = 0;
    }
    link_set(g_if, 1);
    nm_managed(1);
    if (e != 0 || iface_is_monitor(g_if) || access("/sys/class/net/" MON_NAME, F_OK) == 0)
        emit_text('E', "could not put the adapter back as it was");
    else emit_text('S', "restored");
}

static void on_stop(int sig) {
    (void)sig;
    g_stop = 1;
}

static void on_crash(int sig) {
    restore_iface();
    signal(sig, SIG_DFL);
    raise(sig);
}

static void set_signals(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_stop;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGQUIT, &sa, NULL);
    sa.sa_handler = on_crash;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    prctl(PR_SET_PDEATHSIG, SIGTERM);   // whoever started this is gone: stop
}

static int to_monitor_nexmon(void) {
    g_changed = 1;
    int fd = open(NX_MARK, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);   // a killed run is put right later
    if (fd >= 0) {
        char m[128];
        int k = snprintf(m, sizeof m, "%s\n%s\n%s\n", g_conn ? "conn" : "free", g_prev, g_temp);
        if (write(fd, m, (size_t)k) < 0) {}
        close(fd);
    }
    if (g_conn) {
        // Still connected (Flint's way): the chip stays awake and hears EVERY frame, but only on
        // the router's channel, and only the router's own network. The device keeps its Wi-Fi.
        const char* const argv[] = {NX_NEXUTIL, "-I", g_if, "-m1", NULL};
        if (run_quiet(argv, 8) != 0) return -1;
        snprintf(g_cap, sizeof g_cap, "%s", g_if);
        g_capindex = g_ifindex;
        return 0;
    }
    nm_managed(0);
    for (int i = 0; i < 30 && !g_stop; ++i) nap_ms(50);   // NetworkManager lets go of it
    link_set(g_if, 1);
    if (g_lock >= 1 && g_lock <= 13) {
        // The plain "set channel" command (WLC_SET_CHANNEL, 30), sent BEFORE monitor mode: tested
        // fine on the device, unlike chanspec. Sent once listening, it leaves the chip deaf, so a
        // new channel means starting again.
        char v[8];
        snprintf(v, sizeof v, "%d", g_lock);
        const char* const sc[] = {NX_NEXUTIL, "-I", g_if, "-s30", "-i", "-v", v, NULL};
        if (run_quiet(sc, 8) != 0) emit_text('E', "the built-in chip would not change channel");
    }
    const char* const argv[] = {NX_NEXUTIL, "-I", g_if, "-m1", NULL};
    if (run_quiet(argv, 8) != 0) return -1;
    snprintf(g_cap, sizeof g_cap, "%s", g_if);
    g_capindex = g_ifindex;
    return 0;
}

static int to_monitor(void) {
    if (g_nexmon) return to_monitor_nexmon();
    g_changed = 1;
    nm_managed(0);
    for (int i = 0; i < 30 && !g_stop; ++i) nap_ms(50);   // NetworkManager lets go of it
    int e = link_set(g_if, 0);
    if (e < 0) return e;
    wifi_del_monitor();   // one left behind by a run that was killed
    if (wifi_add_monitor() == 0 && (g_capindex = (int)if_nametoindex(MON_NAME)) > 0) {
        snprintf(g_cap, sizeof g_cap, "%s", MON_NAME);
        return link_set(g_cap, 1);
    }
    // this driver adds no interfaces: the adapter's own one becomes the monitor
    g_own_type = 1;
    e = wifi_set_type(NL80211_IFTYPE_MONITOR);
    if (e < 0) return e;
    snprintf(g_cap, sizeof g_cap, "%s", g_if);
    g_capindex = g_ifindex;
    return link_set(g_if, 1);
}

// ------------------------------------------------------------------ capture
static const uint16_t kChannels[] = {1,  6,  11, 2,  7,  12,  3,   8,   13,  4,   9,   5,   10,
                                     36, 40, 44, 48, 52, 56,  60,  64,  100, 104, 108, 112, 116,
                                     120, 124, 128, 132, 136, 140, 144, 149, 153, 157, 161, 165};
#define N_CHANNELS ((int)(sizeof kChannels / sizeof kChannels[0]))
#ifndef DWELL_MS
#define DWELL_MS 200
#endif
#define FLUSH_MS 100

static int g_full = 0;   // "full": every frame whole, as 'P' records
static int g_band = 0;   // which channels to hop: 0 = all, 24 = 2.4 GHz only, 5 = 5 GHz only
// A channel belongs to the chosen band (2.4 GHz is channels 1..14, 5 GHz is 32..165).
static int band_ok(uint16_t ch) {
    if (g_lock) return ch == g_lock;
    if (g_band == 24) return ch <= 14;
    if (g_band == 5) return ch >= 32;
    return 1;
}

// CRC-32 (IEEE 802.11 FCS) of the frame without its last 4 bytes, against those 4 bytes.
static int fcs_ok(const unsigned char* f, size_t n) {
    static uint32_t tab[256];
    if (!tab[1]) for (uint32_t i = 0; i < 256; ++i) { uint32_t c = i; for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; tab[i] = c; }
    if (n < 8) return 0;
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n - 4; ++i) c = tab[(c ^ f[i]) & 0xFF] ^ (c >> 8);
    c ^= 0xFFFFFFFFu;
    return f[n - 4] == (c & 0xFF) && f[n - 3] == ((c >> 8) & 0xFF) && f[n - 2] == ((c >> 16) & 0xFF) && f[n - 1] == (c >> 24);
}

static int capture(int seconds) {
    int fd = socket(AF_PACKET, SOCK_RAW | SOCK_CLOEXEC, htons(ETH_P_ALL));
    if (fd < 0) { emit_text('E', "can't open the capture socket"); return 5; }
    struct sockaddr_ll ll;
    memset(&ll, 0, sizeof ll);
    ll.sll_family = AF_PACKET;
    ll.sll_protocol = htons(ETH_P_ALL);
    ll.sll_ifindex = g_capindex;
    if (bind(fd, (struct sockaddr*)&ll, sizeof ll) < 0) { emit_text('E', "can't listen on the adapter"); close(fd); return 5; }
    emit_text('S', "monitor");
    if (g_nexmon && g_lock) {   // parked on it before listening began
        const uint16_t mhz = (uint16_t)(2407 + 5 * g_lock);
        const unsigned char rec[4] = {(unsigned char)g_lock, 0, (unsigned char)(mhz & 0xFF), (unsigned char)(mhz >> 8)};
        emit('C', rec, 4);
    }

    char dead[N_CHANNELS];
    memset(dead, 0, sizeof dead);
    int ci = -1, alive = g_nexmon ? 0 : N_CHANNELS, in_open = 1;   // nexmon: no channel control
    unsigned heard_ch = 0, heard[15] = {0};   // nexmon: beacons heard per channel
    uint32_t control = 0;
    const int64_t t0 = now_ms();
    int64_t hop_at = 0, flush_at = t0 + FLUSH_MS;
    unsigned char buf[2400];

    while (!g_stop) {
        int64_t now = now_ms();
        if (seconds > 0 && now - t0 >= (int64_t)seconds * 1000) break;
        if (now >= hop_at && alive > 0) {
            for (int tries = 0; tries < N_CHANNELS; ++tries) {
                ci = (ci + 1) % N_CHANNELS;
                if (dead[ci]) continue;
                const uint16_t ch = kChannels[ci];
                if (!band_ok(ch)) { dead[ci] = 1; if (--alive == 0) { emit_text('E', "no channels in this band"); break; } continue; }
                const uint16_t mhz = (uint16_t)(ch <= 13 ? 2407 + 5 * ch : 5000 + 5 * ch);
                if (wifi_set_freq(mhz) == 0) {
                    const unsigned char rec[4] = {(unsigned char)(ch & 0xFF), (unsigned char)(ch >> 8),
                                                  (unsigned char)(mhz & 0xFF), (unsigned char)(mhz >> 8)};
                    emit('C', rec, 4);
                    break;
                }
                dead[ci] = 1;   // not allowed here, or not one the adapter has
                if (--alive == 0) { emit_text('E', "the adapter won't change channel: listening where it is"); break; }
            }
            now = now_ms();
            hop_at = now + DWELL_MS;
        }
        if (now >= flush_at) {
            if (control) {
                const unsigned char rec[4] = {(unsigned char)control, (unsigned char)(control >> 8),
                                              (unsigned char)(control >> 16), (unsigned char)(control >> 24)};
                emit('K', rec, 4);
                control = 0;
            }
            out_flush();
            flush_at = now + FLUSH_MS;
        }
        int64_t until = flush_at;
        if (alive > 0 && hop_at < until) until = hop_at;
        int wait = (int)(until - now);
        if (wait < 1) wait = 1;
        struct pollfd p[2] = {{fd, POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}};
        int pr = poll(p, in_open ? 2 : 1, wait);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (in_open && (p[1].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) {
            char junk[64];
            ssize_t r = read(STDIN_FILENO, junk, sizeof junk);
            if (r == 0 || (r < 0 && errno != EINTR && errno != EAGAIN)) break;   // the app let go: stop
            if (r > 0 && memchr(junk, 'q', (size_t)r)) break;
        }
        if (p[0].revents & (POLLERR | POLLHUP | POLLNVAL)) { emit_text('E', "the adapter went away"); break; }
        if (!(p[0].revents & POLLIN)) continue;
        for (int burst = 0; burst < 64; ++burst) {
            struct sockaddr_ll from;
            socklen_t fl = sizeof from;
            // nexmon frames come without a radiotap header: read them in after a small one that only
            // says "the frame ends in its checksum (FCS)" (they all do; checked on captures)
            const size_t pre = g_nexmon ? 9 : 0;
            ssize_t n = recvfrom(fd, buf + pre, sizeof buf - pre, MSG_DONTWAIT | MSG_TRUNC, (struct sockaddr*)&from, &fl);
            if (n < 0) break;
            if (from.sll_pkttype == PACKET_OUTGOING) continue;
            if ((size_t)n > sizeof buf - pre) n = (ssize_t)(sizeof buf - pre);
            // connected: the device's own traffic comes in here too, as Ethernet frames; frames
            // from the air end in a valid checksum (FCS), those don't
            if (g_conn && (n < 14 || !fcs_ok(buf + pre, (size_t)n))) continue;
            if (pre) {
                static const unsigned char fcs_radiotap[9] = {0, 0, 9, 0, 0x02, 0, 0, 0, 0x10};
                memcpy(buf, fcs_radiotap, 9);
                n += 9;
                // the channel the chip sits on, from the beacons it hears (DS parameter set, IE 3)
                if (!g_lock && n > 9 + 36 + 4 && buf[9] == 0x80) {
                    for (size_t i = 9 + 36; i + 2 < (size_t)n - 4; i += 2 + buf[i + 1]) {
                        if (buf[i] == 3 && buf[i + 1] == 1) {
                            // the chip also hears networks a channel or two away: report the
                            // channel heard most, not the last one
                            const unsigned c = buf[i + 2];
                            if (c >= 1 && c <= 14) ++heard[c];
                            unsigned ch = heard_ch;
                            for (unsigned k = 1; k <= 14; ++k) if (heard[k] > heard[ch]) ch = k;
                            if (ch != heard_ch) {
                                heard_ch = ch;
                                const uint16_t mhz = (uint16_t)(ch == 14 ? 2484 : 2407 + 5 * ch);
                                const unsigned char rec[4] = {(unsigned char)ch, 0, (unsigned char)(mhz & 0xFF), (unsigned char)(mhz >> 8)};
                                emit('C', rec, 4);
                            }
                            break;
                        }
                    }
                }
            }
            if (n < 12) continue;
            const size_t rt = (size_t)buf[2] | ((size_t)buf[3] << 8);
            if (buf[0] != 0 || rt < 8 || rt > 256 || rt + 2 > (size_t)n) continue;
            const unsigned type = (buf[rt] >> 2) & 3, sub = buf[rt] >> 4;
            if (g_full) {
                unsigned char rec[8 + sizeof buf];
                struct timeval tv;
                gettimeofday(&tv, NULL);
                const uint64_t us = (uint64_t)tv.tv_sec * 1000000u + (uint64_t)tv.tv_usec;
                for (int b = 0; b < 8; ++b) rec[b] = (unsigned char)(us >> (8 * b));
                memcpy(rec + 8, buf, (size_t)n);
                emit('P', rec, 8 + (size_t)n);
                if (type == 1) ++control;
                continue;
            }
            if (type == 1) { ++control; continue; }
            size_t keep = (size_t)n;
            const int says_network = type == 0 && (sub == 8 || sub == 5);   // beacon, probe response
            if (!says_network && keep > rt + 24) keep = rt + 24;
            emit('F', buf, keep);
        }
    }
    close(fd);
    return 0;
}

// ------------------------------------------------------------------ --allow / --forbid
// A rule for one user and this one program. Refused unless the program is root's and nobody
// else can change it (or the rule would hand out root).
static int path_is_roots(const char* path) {
    char p[PATH_MAX];
    snprintf(p, sizeof p, "%s", path);
    for (;;) {
        struct stat st;
        if (stat(p, &st) != 0) return 0;
        if (st.st_uid != 0 || (st.st_mode & (S_IWGRP | S_IWOTH))) return 0;
        char* slash = strrchr(p, '/');
        if (!slash) return 0;
        if (slash == p) {
            if (p[1] == 0) return 1;
            p[1] = 0;
        } else {
            *slash = 0;
        }
    }
}

static int allow(const char* user) {
    if (!user || !*user) { fprintf(stderr, "Run it as: sudo zero-net-mon-wifiscan --allow\n"); return 2; }
    for (const char* c = user; *c; ++c) {
        if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '_' || *c == '-' || *c == '.')) {
            fprintf(stderr, "Odd user name: not writing a rule for it.\n");
            return 2;
        }
    }
    if (!getpwnam(user)) { fprintf(stderr, "No user called %s.\n", user); return 2; }
    char self[PATH_MAX];
    if (!realpath("/proc/self/exe", self)) { perror("zero-net-mon-wifiscan"); return 2; }
    for (const char* c = self; *c; ++c) {
        if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || strchr("/_-.+", *c))) {
            fprintf(stderr, "This program's path has characters a sudo rule can't hold: %s\n", self);
            return 2;
        }
    }
    if (!path_is_roots(self)) {
        fprintf(stderr, "%s (or a folder above it) can be changed by someone other than root,\n"
                        "so a no-password rule for it would not be safe. Install the package and use its copy.\n", self);
        return 2;
    }
    const char* tmp = SUDOERS_FILE ".tmp";
    unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0440);
    if (fd < 0) { perror(tmp); return 2; }
    char line[PATH_MAX + 256];
    int n = snprintf(line, sizeof line,
                     "# Optic Suite's Wi-Fi analyser: %s may start its capture helper without a password.\n"
                     "# Written by `zero-net-mon-wifiscan --allow`; `sudo zero-net-mon-wifiscan --forbid` removes it.\n"
                     "%s ALL=(root) NOPASSWD: %s\n", user, user, self);
    if (write(fd, line, (size_t)n) != n) { perror(tmp); close(fd); unlink(tmp); return 2; }
    fchmod(fd, 0440);
    close(fd);
    const char* visudo = access("/usr/sbin/visudo", X_OK) == 0 ? "/usr/sbin/visudo" : "/sbin/visudo";
    const char* const check[] = {visudo, "-c", "-f", tmp, NULL};
    if (run_quiet(check, 10) != 0) {
        unlink(tmp);
        fprintf(stderr, "visudo did not accept the rule: nothing was changed.\n");
        return 2;
    }
    if (rename(tmp, SUDOERS_FILE) != 0) { perror(SUDOERS_FILE); unlink(tmp); return 2; }
    printf("Done: %s can now use MONSCN. (sudo zero-net-mon-wifiscan --forbid takes it back.)\n", user);
    return 0;
}


// ---------------------------------------------------------------- HTTP (own traffic)
// A name check for a NORMAL interface: HTTP watching only reads, never touches the radio, so
// (unlike the monitor path) it is allowed on the built-in Wi-Fi and Ethernet too.
static int iface_name_ok(const char* ifn, const char** why) {
    size_t n = strlen(ifn);
    if (n == 0 || n >= IFNAMSIZ) { *why = "not an interface name"; return 0; }
    for (size_t i = 0; i < n; ++i) {
        char c = ifn[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            *why = "not an interface name"; return 0;
        }
    }
    char path[128];
    snprintf(path, sizeof path, "/sys/class/net/%s", ifn);
    if (access(path, F_OK) != 0) { *why = "no such interface"; return 0; }
    return 1;
}

static void clean_line(const char* src, size_t max, char* out, size_t outn);

struct HostSlot { uint32_t key; char host[80]; };
#define HOST_SLOTS 64
static struct HostSlot g_hosts[HOST_SLOTS];
static unsigned g_host_at = 0;

// a stream key from the server address bytes and the client port (v4: 4 bytes, v6: 16)
static uint32_t stream_key(const void* addr, size_t alen, uint16_t cport) {
    uint32_t h = 2166136261u ^ cport;
    const unsigned char* a = addr;
    for (size_t i = 0; i < alen; ++i) { h ^= a[i]; h *= 16777619u; }
    return h ? h : 1;
}
static void host_remember(uint32_t key, const char* host) {
    for (unsigned i = 0; i < HOST_SLOTS; ++i)
        if (g_hosts[i].key == key) { snprintf(g_hosts[i].host, sizeof g_hosts[i].host, "%s", host); return; }
    struct HostSlot* h = &g_hosts[g_host_at++ % HOST_SLOTS];
    h->key = key;
    snprintf(h->host, sizeof h->host, "%s", host);
}
static const char* host_recall(uint32_t key) {
    for (unsigned i = 0; i < HOST_SLOTS; ++i)
        if (g_hosts[i].key == key && g_hosts[i].host[0]) return g_hosts[i].host;
    return NULL;
}

// Pull out an HTTP request or reply from one TCP payload and emit it. server_addr/alen identify
// the :80 end so a reply can be shown with the host its request named.
static void http_payload(const char* pay, size_t plen, int to_server,
                         const void* server_addr, size_t alen, uint16_t cport) {
    if (plen < 5) return;
    const uint32_t key = stream_key(server_addr, alen, cport);
    char line[160];
    if (to_server && (!memcmp(pay, "GET ", 4) || !memcmp(pay, "POST ", 5) || !memcmp(pay, "HEAD ", 5)
                      || !memcmp(pay, "PUT ", 4) || !memcmp(pay, "DELETE ", 7) || !memcmp(pay, "OPTIONS ", 8))) {
        char reqline[128]; clean_line(pay, plen, reqline, sizeof reqline);
        char method[12] = {0}, path[96] = {0};
        sscanf(reqline, "%11s %95s", method, path);
        char host[80] = {0};
        for (size_t i = 0; i + 6 < plen; ++i)
            if ((pay[i] == 'H' || pay[i] == 'h') && !strncasecmp(pay + i, "Host:", 5) && (i == 0 || pay[i-1] == '\n')) {
                const char* hh = pay + i + 5;
                while (*hh == ' ' && (size_t)(hh - pay) < plen) ++hh;
                clean_line(hh, plen - (size_t)(hh - pay), host, sizeof host);
                break;
            }
        if (host[0]) host_remember(key, host);
        snprintf(line, sizeof line, ">%s %s %s", method, host[0] ? host : "?", path);
        emit('H', line, strlen(line));
    } else if (!to_server && !memcmp(pay, "HTTP/", 5)) {
        char status[128]; clean_line(pay, plen, status, sizeof status);
        char ver[16] = {0}, code[8] = {0};
        sscanf(status, "%15s %7s", ver, code);
        const char* host = host_recall(key);
        snprintf(line, sizeof line, "<%s %s", code[0] ? code : "?", host ? host : "");
        emit('H', line, strlen(line));
    }
}

static void clean_line(const char* src, size_t max, char* out, size_t outn) {
    size_t o = 0;
    for (size_t i = 0; i < max && o + 1 < outn; ++i) {
        unsigned char c = (unsigned char)src[i];
        if (c == '\r' || c == '\n') break;
        out[o++] = (c >= 32 && c < 127) ? (char)c : '.';
    }
    out[o] = 0;
}

static int http_watch(int seconds) {
    // SOCK_DGRAM (not RAW): the kernel strips the link-layer header, so buf starts at the IP header
    // on Ethernet and on managed Wi-Fi alike. ETH_P_ALL (not ETH_P_IP): a socket bound to one
    // protocol gets only INCOMING frames, so the device's own OUTGOING requests would be missed;
    // ETH_P_ALL catches both ways, and the loop keeps only IPv4/IPv6 by sll_protocol.
    int fd = socket(AF_PACKET, SOCK_DGRAM | SOCK_CLOEXEC, htons(ETH_P_ALL));
    if (fd < 0) { emit_text('E', "can't open the capture socket"); return 5; }
    struct sockaddr_ll ll;
    memset(&ll, 0, sizeof ll);
    ll.sll_family = AF_PACKET;
    ll.sll_protocol = htons(ETH_P_ALL);
    ll.sll_ifindex = g_ifindex;
    if (bind(fd, (struct sockaddr*)&ll, sizeof ll) < 0) { emit_text('E', "can't listen on the interface"); close(fd); return 5; }
    emit_text('S', "watching");

    const int64_t t0 = now_ms();
    int64_t flush_at = t0 + FLUSH_MS;
    unsigned char buf[2048];
    while (!g_stop) {
        int64_t now = now_ms();
        if (seconds > 0 && now - t0 >= (int64_t)seconds * 1000) break;
        if (now >= flush_at) { out_flush(); flush_at = now + FLUSH_MS; }
        struct pollfd p[2] = {{fd, POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}};
        int pr = poll(p, 2, (int)(flush_at - now < 1 ? 1 : flush_at - now));
        if (pr < 0) { if (errno == EINTR) continue; break; }
        if (p[1].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) {
            char junk[64];
            ssize_t r = read(STDIN_FILENO, junk, sizeof junk);
            if (r == 0 || (r < 0 && errno != EINTR && errno != EAGAIN)) break;
            if (r > 0 && memchr(junk, 'q', (size_t)r)) break;
        }
        if (p[0].revents & (POLLERR | POLLHUP | POLLNVAL)) { emit_text('E', "the interface went away"); break; }
        if (!(p[0].revents & POLLIN)) continue;
        for (int burst = 0; burst < 64; ++burst) {
            struct sockaddr_ll from;
            socklen_t fl = sizeof from;
            ssize_t n = recvfrom(fd, buf, sizeof buf, MSG_DONTWAIT, (struct sockaddr*)&from, &fl);
            if (n < 0) break;
            if (from.sll_hatype == 803) continue;   // a monitor iface: not our job
            const uint16_t proto = ntohs(from.sll_protocol);
            const struct tcphdr* tcp = NULL;
            const void* server_addr = NULL; size_t alen = 0;
            if (proto == ETH_P_IP) {
                if (n < (ssize_t)sizeof(struct iphdr)) continue;
                const struct iphdr* ip = (const struct iphdr*)buf;
                if (ip->version != 4 || ip->protocol != IPPROTO_TCP) continue;
                size_t ihl = (size_t)ip->ihl * 4;
                if (ihl < sizeof(struct iphdr) || ihl + sizeof(struct tcphdr) > (size_t)n) continue;
                tcp = (const struct tcphdr*)(buf + ihl);
                size_t thl = (size_t)tcp->doff * 4;
                if (thl < sizeof(struct tcphdr) || ihl + thl > (size_t)n) continue;
                const uint16_t dport = ntohs(tcp->dest), sport = ntohs(tcp->source);
                if (sport != 80 && dport != 80) continue;
                const int to_server = dport == 80;
                server_addr = to_server ? (const void*)&ip->daddr : (const void*)&ip->saddr; alen = 4;
                http_payload((const char*)(buf + ihl + thl), (size_t)n - ihl - thl, to_server,
                             server_addr, alen, to_server ? sport : dport);
            } else if (proto == ETH_P_IPV6) {
                if (n < (ssize_t)sizeof(struct ip6_hdr)) continue;
                const struct ip6_hdr* ip6 = (const struct ip6_hdr*)buf;
                if (ip6->ip6_nxt != IPPROTO_TCP) continue;   // no extension headers: the common case
                size_t off = sizeof(struct ip6_hdr);
                if (off + sizeof(struct tcphdr) > (size_t)n) continue;
                tcp = (const struct tcphdr*)(buf + off);
                size_t thl = (size_t)tcp->doff * 4;
                if (thl < sizeof(struct tcphdr) || off + thl > (size_t)n) continue;
                const uint16_t dport = ntohs(tcp->dest), sport = ntohs(tcp->source);
                if (sport != 80 && dport != 80) continue;
                const int to_server = dport == 80;
                server_addr = to_server ? (const void*)&ip6->ip6_dst : (const void*)&ip6->ip6_src; alen = 16;
                http_payload((const char*)(buf + off + thl), (size_t)n - off - thl, to_server,
                             server_addr, alen, to_server ? sport : dport);
            }
        }
    }
    out_flush();
    close(fd);
    return 0;
}

int main(int argc, char** argv) {
    const char* cmd = argc > 1 ? argv[1] : "";
    if (strcmp(cmd, "check") == 0) return geteuid() == 0 ? 0 : 1;
    if (strcmp(cmd, "--allow") == 0 || strcmp(cmd, "--forbid") == 0) {
        if (geteuid() != 0) { fprintf(stderr, "Needs admin rights: sudo zero-net-mon-wifiscan %s\n", cmd); return 1; }
        if (strcmp(cmd, "--forbid") == 0) {
            if (unlink(SUDOERS_FILE) != 0 && errno != ENOENT) { perror(SUDOERS_FILE); return 2; }
            printf("Done: MONSCN will ask for admin rights again.\n");
            return 0;
        }
        return allow(argc > 2 ? argv[2] : getenv("SUDO_USER"));
    }
    if (strcmp(cmd, "nexmon") == 0) return nexmon_cmd(argc > 2 ? argv[2] : "status");
    if (strcmp(cmd, "http") == 0) {
        if (argc < 3) { emit_text('E', "usage: http <iface> [seconds]"); return 2; }
        if (geteuid() != 0) { emit_text('E', "needs admin rights"); return 1; }
        const char* why = "";
        if (!iface_name_ok(argv[2], &why)) { emit_text('E', why); return 3; }
        snprintf(g_if, sizeof g_if, "%s", argv[2]);
        g_ifindex = (int)if_nametoindex(g_if);
        if (g_ifindex <= 0) { emit_text('E', "no such interface"); return 3; }
        set_signals();
        int secs = argc > 3 ? atoi(argv[3]) : 0;
        if (secs < 0 || secs > 86400) secs = 0;
        return http_watch(secs);
    }
    const int run = strcmp(cmd, "run") == 0, run_builtin = strcmp(cmd, "run-builtin") == 0,
              restore = strcmp(cmd, "restore") == 0;
    if ((!run && !run_builtin && !restore) || argc < 3) {
        fprintf(stderr, "zero-net-mon-wifiscan: the capture helper of Zero Net Mon's MONSCN (listens only).\n"
                        "  sudo zero-net-mon-wifiscan --allow    let your user start it without a password\n"
                        "  sudo zero-net-mon-wifiscan --forbid   take that back\n"
                        "  zero-net-mon-wifiscan nexmon status|on|off   the built-in radio's listening firmware\n");
        return 2;
    }
    if (geteuid() != 0) { emit_text('E', "needs admin rights"); return 1; }
    const char* why = "";
    // run-builtin drops the USB-only guard: the app asks for it only on the built-in radio, and
    // only once nexmon monitor firmware is in place (it marks that with a file the app checks).
    // restore only undoes monitor mode, so it is allowed on any Wi-Fi interface too.
    if ((run_builtin || restore) ? !iface_ok_builtin(argv[2], &why) : !iface_ok(argv[2], &why)) { emit_text('E', why); return 3; }
    snprintf(g_if, sizeof g_if, "%s", argv[2]);
    g_ifindex = (int)if_nametoindex(g_if);
    if (g_ifindex <= 0) { emit_text('E', "no such interface"); return 3; }
    set_signals();
    if ((run_builtin || restore) && nexmon_loaded(g_if)) g_nexmon = 1;
    if (restore && g_nexmon) {                          // a nexmon run that was killed: reload
        if (access(NX_MARK, F_OK) != 0) return 0;
        char m[128] = {0};
        int fd = open(NX_MARK, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) { if (read(fd, m, sizeof m - 1) < 0) {} close(fd); }
        g_conn = strncmp(m, "conn\n", 5) == 0;
        char* p1 = strchr(m, '\n');
        char* p2 = p1 ? strchr(p1 + 1, '\n') : NULL;
        char* p3 = p2 ? strchr(p2 + 1, '\n') : NULL;
        if (p1 && p2) { *p2 = 0; snprintf(g_prev, sizeof g_prev, "%s", p1 + 1); }
        if (p2 && p3) { *p3 = 0; snprintf(g_temp, sizeof g_temp, "%s", p2 + 1); }
        g_changed = 1;
        restore_iface();
        return 0;
    }
    if (nl_open() != 0 && !g_nexmon) { emit_text('E', "can't talk to the Wi-Fi driver"); return 4; }

    if (restore) {
        if (!iface_is_monitor(g_if) && access("/sys/class/net/" MON_NAME, F_OK) != 0) return 0;   // nothing to put back
        g_changed = 1;
        restore_iface();
        return iface_is_monitor(g_if) || access("/sys/class/net/" MON_NAME, F_OK) == 0 ? 4 : 0;
    }

    int seconds = 0;
    for (int i = 3; i < argc; ++i) {               // seconds (a number), "full", "b24" / "b5" (band), "ch<N>" (one channel)
        if (strcmp(argv[i], "full") == 0) g_full = 1;
        else if (strcmp(argv[i], "b24") == 0) g_band = 24;
        else if (strcmp(argv[i], "b5") == 0) g_band = 5;
        else if (strncmp(argv[i], "join=", 5) == 0) {
            if (strlen(argv[i] + 5) < 1 || strlen(argv[i] + 5) > 32 || !g_nexmon) { emit_text('E', "can't join that"); return 2; }
            snprintf(g_join, sizeof g_join, "%s", argv[i] + 5);
        }
        else if (argv[i][0] == 'c' && argv[i][1] == 'h') {
            g_lock = atoi(argv[i] + 2);
            if (g_lock < 1 || g_lock > 196 || (g_nexmon && g_lock > 13)) { emit_text('E', "no such channel"); return 2; }
        }
        else seconds = atoi(argv[i]);
    }
    if (seconds < 0 || seconds > 86400) seconds = 0;
    if (g_nexmon && g_join[0]) {   // a network picked: join it (every frame), else its channel (~1 in 10)
        if (join_network() == 0) { g_lock = 0; g_conn = 1; emit_text('S', "joined"); }
        else { unjoin_network(); emit_text('S', "not-joined"); }
        out_flush();
    } else if (g_nexmon && !g_lock) {   // no channel asked for and connected to a router: listen connected
        g_conn = wifi_up();
    }
    int rc = 0;
    if (to_monitor() < 0 || (!g_nexmon && !iface_is_monitor(g_cap))) {
        emit_text('E', "the adapter did not go into monitor mode");
        rc = 4;
    } else if (!g_stop) {
        rc = capture(seconds);
    }
    out_flush();
    restore_iface();
    out_flush();
    return rc;
}
