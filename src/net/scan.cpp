#include "scan.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/ip_icmp.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

extern char** environ;

namespace znm {

uint32_t now_ms() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint32_t>(ts.tv_sec * 1000ull + ts.tv_nsec / 1000000ull);
}

namespace {

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    size_t i = 0;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    return s.substr(i);
}
std::string slurp(const std::string& path) {
    std::ifstream f(path);
    if (!f) return "";
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}
std::string read1(const std::string& path) { return trim(slurp(path)); }
bool exists(const std::string& p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0;
}
std::string real(const std::string& p) {
    char buf[PATH_MAX];
    return realpath(p.c_str(), buf) ? std::string(buf) : std::string();
}
std::string base(const std::string& p) {
    const size_t s = p.rfind('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}
std::vector<std::string> dir(const std::string& p) {
    std::vector<std::string> out;
    if (DIR* d = opendir(p.c_str())) {
        while (dirent* e = readdir(d))
            if (e->d_name[0] != '.') out.emplace_back(e->d_name);
        closedir(d);
    }
    std::sort(out.begin(), out.end());
    return out;
}
std::vector<std::string> lines(const std::string& s) {
    std::vector<std::string> out;
    std::stringstream ss(s);
    std::string l;
    while (std::getline(ss, l)) out.push_back(l);
    return out;
}
// one line of text, at most n characters: control characters dropped, UTF-8 kept whole
std::string clean(const std::string& s, size_t n = 60) {
    std::string o;
    size_t chars = 0;
    for (size_t i = 0; i < s.size() && chars < n; ) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == '\r' || c == '\n') break;
        size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (len == 0 || i + len > s.size()) { ++i; continue; }          // a stray byte
        bool ok = true;
        for (size_t k = 1; k < len; ++k) ok = ok && (static_cast<unsigned char>(s[i + k]) & 0xC0) == 0x80;
        if (!ok) { ++i; continue; }
        if (len > 1 || (c >= 32 && c != 127)) { o.append(s, i, len); ++chars; }
        i += len;
    }
    return trim(o);
}
std::string up_copy(std::string s) {
    for (char& c : s) c = c == '-' ? ' ' : static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}
std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

struct RunOut { int rc{-1}; std::string out; };
// argv[0] looked up in PATH plus the sbin dirs; stdout kept, stderr dropped; killed after ms.
RunOut run(const std::vector<std::string>& argv, int ms = 15000) {
    RunOut r;
    int p[2];
    if (pipe2(p, O_CLOEXEC) != 0) return r;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, p[1], 1);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    std::vector<std::string> env = {"LC_ALL=C", "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"};
    for (char** e = environ; *e; ++e)
        if (std::strncmp(*e, "LC_", 3) && std::strncmp(*e, "LANG", 4) && std::strncmp(*e, "PATH=", 5)) env.emplace_back(*e);
    std::vector<char*> av, ev;
    for (auto& a : argv) av.push_back(const_cast<char*>(a.c_str()));
    av.push_back(nullptr);
    for (auto& e : env) ev.push_back(const_cast<char*>(e.c_str()));
    ev.push_back(nullptr);
    std::string prog = argv[0];
    if (prog.find('/') == std::string::npos)
        for (const char* d : {"/usr/bin/", "/usr/sbin/", "/sbin/", "/bin/", "/usr/local/bin/"})
            if (access((d + prog).c_str(), X_OK) == 0) { prog = d + prog; break; }
    pid_t pid = -1;
    const int rc = posix_spawn(&pid, prog.c_str(), &fa, nullptr, av.data(), ev.data());
    posix_spawn_file_actions_destroy(&fa);
    close(p[1]);
    if (rc != 0) { close(p[0]); return r; }
    const uint32_t until = now_ms() + static_cast<uint32_t>(ms);
    char buf[4096];
    for (;;) {
        const int left = static_cast<int>(until - now_ms());
        if (left <= 0) { kill(pid, SIGKILL); break; }
        pollfd pf{p[0], POLLIN, 0};
        if (poll(&pf, 1, left) <= 0) continue;
        const ssize_t n = read(p[0], buf, sizeof buf);
        if (n <= 0) break;
        r.out.append(buf, static_cast<size_t>(n));
        if (r.out.size() > (1u << 20)) { kill(pid, SIGKILL); break; }
    }
    close(p[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    r.rc = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    return r;
}

// one line of `nmcli -t`: ':' separates, '\:' and '\\' are escapes
std::vector<std::string> nm_split(const std::string& l) {
    std::vector<std::string> f(1);
    for (size_t i = 0; i < l.size(); ++i) {
        if (l[i] == '\\' && i + 1 < l.size()) f.back() += l[++i];
        else if (l[i] == ':') f.emplace_back();
        else f.back() += l[i];
    }
    return f;
}

uint32_t ip_u32(const std::string& s) {
    in_addr a{};
    return inet_pton(AF_INET, s.c_str(), &a) == 1 ? ntohl(a.s_addr) : 0;
}
std::string u32_ip(uint32_t v) {
    in_addr a{};
    a.s_addr = htonl(v);
    char b[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &a, b, sizeof b);
    return b;
}

// ---------------------------------------------------------------- MAC makers
struct Oui { uint32_t p; const char* v; };
const Oui kOui[] = {
    {0xB827EB, "Raspberry Pi"}, {0xDCA632, "Raspberry Pi"}, {0xE45F01, "Raspberry Pi"}, {0xD83ADD, "Raspberry Pi"},
    {0x2CCF67, "Raspberry Pi"}, {0x28CDC1, "Raspberry Pi"},
    {0x240AC4, "Espressif"}, {0x30AEA4, "Espressif"}, {0x84CCA8, "Espressif"}, {0xA4CF12, "Espressif"},
    {0x246F28, "Espressif"}, {0x7C9EBD, "Espressif"}, {0x8CAAB5, "Espressif"}, {0xECFABC, "Espressif"},
    {0x3C71BF, "Espressif"}, {0x483FDA, "Espressif"}, {0x349454, "Espressif"}, {0xC82B96, "Espressif"},
    {0x10521C, "Espressif"}, {0x083AF2, "Espressif"}, {0x94B97E, "Espressif"}, {0xE8DB84, "Espressif"},
    {0x4022D8, "Espressif"},
    {0xF01898, "Apple"}, {0x3C22FB, "Apple"}, {0xA483E7, "Apple"}, {0xACBC32, "Apple"}, {0x88665A, "Apple"},
    {0xF40F24, "Apple"}, {0xBCD074, "Apple"}, {0x147DDA, "Apple"}, {0xDCA904, "Apple"}, {0x9801A7, "Apple"},
    {0x001CB3, "Apple"}, {0x28CFE9, "Apple"}, {0x705681, "Apple"}, {0x8C8590, "Apple"}, {0x60F81D, "Apple"},
    {0x40B395, "Apple"},
    {0x001632, "Samsung"}, {0x5C0A5B, "Samsung"}, {0x8C7712, "Samsung"}, {0xF8042E, "Samsung"},
    {0x3423BA, "Samsung"}, {0x78521A, "Samsung"}, {0x002119, "Samsung"},
    {0x640980, "Xiaomi"}, {0x286C07, "Xiaomi"}, {0xF8A45F, "Xiaomi"}, {0x7C1DD9, "Xiaomi"}, {0x508F4C, "Xiaomi"},
    {0x34CE00, "Xiaomi"}, {0x04CF8C, "Xiaomi"},
    {0x50C7BF, "TP-Link"}, {0x14CC20, "TP-Link"}, {0x60E327, "TP-Link"}, {0xF4F26D, "TP-Link"}, {0xC04A00, "TP-Link"},
    {0x98DAC4, "TP-Link"}, {0xB04E26, "TP-Link"}, {0xEC086B, "TP-Link"}, {0x30B5C2, "TP-Link"}, {0xA42BB0, "TP-Link"},
    {0x04D4C4, "ASUS"}, {0x2C56DC, "ASUS"}, {0x1C872C, "ASUS"}, {0xAC220B, "ASUS"}, {0x50465D, "ASUS"},
    {0xA040A0, "Netgear"}, {0x204E7F, "Netgear"}, {0xC03F0E, "Netgear"}, {0x9C3DCF, "Netgear"},
    {0x1C7EE5, "D-Link"}, {0xC8BE19, "D-Link"}, {0x28107B, "D-Link"},
    {0x3CA9F4, "Intel"}, {0x001B21, "Intel"}, {0xA44E31, "Intel"}, {0x8C8D28, "Intel"}, {0x3413E8, "Intel"},
    {0x7C5CF8, "Intel"}, {0xF894C2, "Intel"}, {0x9CB6D0, "Intel"}, {0x4851B7, "Intel"},
    {0x00E04C, "Realtek"}, {0x525400, "QEMU/KVM"}, {0x005056, "VMware"}, {0x000C29, "VMware"},
    {0xF4F5D8, "Google"}, {0x3C5AB4, "Google"}, {0x546009, "Google"}, {0xF88FCA, "Google"}, {0x1CF29A, "Google"},
    {0x20DFB9, "Google"}, {0x18B430, "Google Nest"}, {0x641666, "Google Nest"},
    {0x74C246, "Amazon"}, {0xF0272D, "Amazon"}, {0x44650D, "Amazon"}, {0xFC65DE, "Amazon"}, {0x6854FD, "Amazon"},
    {0x001DBA, "Sony"}, {0xFCF152, "Sony"}, {0x0024BE, "Sony"},
    {0x98B6E9, "Nintendo"}, {0x7CBB8A, "Nintendo"}, {0x001F32, "Nintendo"}, {0x582F40, "Nintendo"},
    {0x00E0FC, "Huawei"}, {0x4846FB, "Huawei"}, {0x286ED4, "Huawei"},
    {0x281878, "Microsoft"}, {0x0050F2, "Microsoft"}, {0x7C1E52, "Microsoft"},
    {0x001422, "Dell"}, {0xF8B156, "Dell"}, {0x180373, "Dell"},
    {0x001A4B, "HP"}, {0x3CD92B, "HP"}, {0x9C8E99, "HP"},
    {0x001B54, "Cisco"}, {0x004096, "Cisco"},
    {0x24A43C, "Ubiquiti"}, {0x0418D6, "Ubiquiti"}, {0x802AA8, "Ubiquiti"}, {0xF09FC2, "Ubiquiti"},
    {0x788A20, "Ubiquiti"}, {0xFCECDA, "Ubiquiti"},
    {0x001018, "Broadcom"}, {0x001132, "Synology"}, {0x001788, "Philips Hue"}, {0xECB5FA, "Philips Hue"},
    {0x000E58, "Sonos"}, {0x5CAAFD, "Sonos"}, {0x949F3E, "Sonos"},
    {0xB0A737, "Roku"}, {0xD83134, "Roku"}, {0xCC6DA0, "Roku"},
    {0x000CE7, "MediaTek"}, {0x00A0C5, "Zyxel"}, {0x94652D, "OnePlus"}, {0xC0EEFB, "OnePlus"},
    {0x2CAA8E, "Wyze"}, {0xC056E3, "Hikvision"}, {0x4419B6, "Hikvision"}, {0xBCAD28, "Hikvision"},
    {0x3CEF8C, "Dahua"}, {0x9002A9, "Dahua"}, {0x1C1B0D, "Gigabyte"}, {0x74D435, "Gigabyte"}, {0xB42E99, "Gigabyte"},
};

// ---------------------------------------------------------------- what ports are
const PortDoc kPorts[] = {
    {20, "FTP-DATA", "File transfer data channel.", 2, "Cleartext. Old protocol."},
    {21, "FTP", "File transfer. Logins and files travel unencrypted.", 2, "Passwords can be sniffed. Prefer SFTP."},
    {22, "SSH", "Secure remote shell and file copy (SFTP).", 1, "Encrypted. Safe with keys; weak passwords get brute-forced."},
    {23, "TELNET", "Remote shell with no encryption at all.", 3, "Everything incl. passwords is readable. Turn it off."},
    {25, "SMTP", "Mail server, sending mail.", 1, "Normal on a mail server; odd on a home device."},
    {53, "DNS", "Name server: turns names into addresses.", 1, "Routers run this for the LAN. Normal on the gateway."},
    {67, "DHCP", "Hands out IP addresses.", 0, "Normal on the router."},
    {69, "TFTP", "Trivial file transfer, no login.", 2, "Used for boot images. No access control."},
    {80, "HTTP", "Web server, unencrypted.", 1, "A web page or admin panel. Logins over it are readable."},
    {81, "HTTP-ALT", "Second web server.", 1, "Often a camera or router panel."},
    {88, "KERBEROS", "Windows domain login.", 1, "A domain controller."},
    {110, "POP3", "Mail download, often cleartext.", 2, "Old. Use 995 (TLS)."},
    {111, "RPCBIND", "Unix RPC directory (NFS uses it).", 2, "Lists other services. Keep off untrusted nets."},
    {119, "NNTP", "Usenet news.", 1, "Rare at home."},
    {123, "NTP", "Clock sync.", 0, "Normal."},
    {135, "MSRPC", "Windows RPC endpoint mapper.", 2, "Windows PC. Old worms spread through it."},
    {137, "NETBIOS-NS", "Windows names on the LAN.", 1, "Leaks the PC's name."},
    {139, "NETBIOS", "Old Windows file sharing.", 2, "SMBv1 era. Prefer 445 with SMBv3."},
    {143, "IMAP", "Mail access, often cleartext.", 2, "Use 993 (TLS)."},
    {161, "SNMP", "Device management and stats.", 2, "Default 'public' community leaks a lot."},
    {389, "LDAP", "Directory service.", 2, "Cleartext unless STARTTLS."},
    {443, "HTTPS", "Web server with TLS.", 0, "Encrypted web. The normal kind."},
    {445, "SMB", "Windows / Samba file sharing.", 2, "File shares. Never expose beyond the LAN."},
    {465, "SMTPS", "Mail sending over TLS.", 0, "Encrypted."},
    {500, "IKE", "IPsec VPN key exchange.", 1, "A VPN endpoint."},
    {515, "LPD", "Old printer queue.", 1, "A printer."},
    {548, "AFP", "Apple file sharing.", 1, "A Mac or Time Machine NAS."},
    {554, "RTSP", "Video streams (cameras).", 2, "IP camera. Check it needs a password."},
    {587, "SUBMISSION", "Mail sending (STARTTLS).", 1, "Mail client port."},
    {631, "IPP", "Printing (CUPS).", 1, "A printer or print server."},
    {636, "LDAPS", "Directory over TLS.", 0, "Encrypted."},
    {853, "DNS-TLS", "DNS over TLS.", 0, "Private DNS."},
    {873, "RSYNC", "File sync daemon.", 2, "Can allow anonymous file access."},
    {990, "FTPS", "FTP over TLS.", 1, "Encrypted FTP."},
    {993, "IMAPS", "Mail access over TLS.", 0, "Encrypted."},
    {995, "POP3S", "Mail download over TLS.", 0, "Encrypted."},
    {1080, "SOCKS", "A proxy.", 2, "An open proxy lets others use your connection."},
    {1194, "OPENVPN", "OpenVPN server.", 1, "A VPN."},
    {1433, "MSSQL", "Microsoft SQL Server.", 2, "A database on the LAN."},
    {1521, "ORACLE", "Oracle database.", 2, "A database."},
    {1723, "PPTP", "Old VPN, broken crypto.", 3, "PPTP is insecure. Replace it."},
    {1883, "MQTT", "IoT message broker, cleartext.", 2, "Smart-home hub. Often no password."},
    {1900, "UPNP", "Device discovery (SSDP).", 2, "UPnP can open router ports by itself."},
    {2049, "NFS", "Unix file sharing.", 2, "File shares; check export rules."},
    {2375, "DOCKER", "Docker API, no TLS.", 3, "Full control of the host. Never leave open."},
    {3000, "DEV-WEB", "Dev web server (Node, Grafana...).", 1, "A web app."},
    {3306, "MYSQL", "MySQL / MariaDB database.", 2, "A database on the LAN."},
    {3389, "RDP", "Windows Remote Desktop.", 2, "Remote control of a PC. Brute-force target."},
    {3478, "STUN", "NAT traversal for calls.", 0, "Video calls / games."},
    {5000, "UPNP/WEB", "Web panel (Synology, Flask, AirPlay).", 1, "Often a NAS panel or AirPlay."},
    {5001, "WEB-TLS", "Web panel over TLS (Synology).", 0, "NAS panel."},
    {5060, "SIP", "Internet phone calls.", 1, "A VoIP phone or box."},
    {5353, "MDNS", "Local names (Bonjour / Avahi).", 0, "Normal."},
    {5432, "POSTGRES", "PostgreSQL database.", 2, "A database."},
    {5555, "ADB", "Android debug bridge: installs apps, runs commands on an Android device.", 3, "Full control of the device if a key is accepted. Turn off when not in use."},
    {5900, "VNC", "Remote screen.", 2, "Remote control. Often weak passwords."},
    {6379, "REDIS", "Redis key store.", 3, "Often no password: anyone can read/write."},
    {6667, "IRC", "Chat server.", 1, "Rare."},
    {7000, "AIRPLAY", "AirPlay / various.", 1, "Apple TV or speaker."},
    {7547, "TR-069", "ISP remote management of the router.", 2, "Your ISP can manage the router through it."},
    {8000, "HTTP-ALT", "Web server (dev, camera).", 1, "A web panel."},
    {8008, "HTTP-ALT", "Web / Chromecast.", 1, "Cast device or web panel."},
    {8009, "CAST", "Chromecast control.", 0, "A cast device."},
    {8080, "HTTP-PROXY", "Web panel or proxy.", 1, "Router panel, camera, or proxy."},
    {8081, "HTTP-ALT", "Second web panel.", 1, "A web panel."},
    {8443, "HTTPS-ALT", "Web panel over TLS.", 0, "Admin panel, encrypted."},
    {8888, "HTTP-ALT", "Web panel / Jupyter.", 1, "A web app."},
    {9000, "WEB/PHP", "Web panel or PHP-FPM.", 1, "Portainer, SonarQube..."},
    {9100, "JETDIRECT", "Raw printing.", 1, "A network printer."},
    {9443, "HTTPS-ALT", "Web panel over TLS.", 0, "Admin panel."},
    {11211, "MEMCACHE", "Memcached.", 3, "No auth. Can be abused for floods."},
    {27017, "MONGODB", "MongoDB database.", 3, "Old setups have no password."},
    {32400, "PLEX", "Plex media server.", 1, "Media server."},
    {49152, "UPNP-WEB", "UPnP device description.", 1, "Smart TV, router or media box."},
    {62078, "IPHONE-SYNC", "iPhone / iPad Wi-Fi sync.", 0, "An Apple phone or tablet."},
};

const int kTopPorts[] = {
    21, 22, 23, 25, 53, 69, 80, 81, 88, 110, 111, 123, 135, 139, 143, 161, 389, 443, 445, 465, 500, 515, 548, 554,
    587, 631, 636, 853, 873, 990, 993, 995, 1080, 1194, 1433, 1521, 1723, 1883, 1900, 2049, 2375, 3000, 3306,
    3389, 3478, 5000, 5001, 5060, 5353, 5432, 5555, 5900, 6379, 6667, 7000, 7547, 8000, 8008, 8009, 8080, 8081,
    8443, 8888, 9000, 9100, 9443, 11211, 27017, 32400, 49152, 62078,
};
const int kQuickPorts[] = {22, 53, 80, 443, 445, 554, 139, 548, 1883, 3389, 5555, 5900, 8009, 8080, 9100, 62078};
const std::set<int> kTls = {443, 465, 636, 853, 990, 993, 995, 5001, 8443, 9443};

// ---------------------------------------------------------------- sockets

struct Probe { uint32_t ip{0}; int port{0}; int fd{-1}; uint32_t t0{0}; int result{-2}; double ms{0}; };
// result: 1 open, 0 refused (host there, port closed), -1 no answer / unreachable
template <class Cancel, class Tick>
void connect_batch(std::vector<Probe>& ps, int conc, int timeout_ms, Cancel cancelled, Tick tick) {
    size_t next = 0, done = 0;
    std::vector<size_t> active;
    while (done < ps.size() && !cancelled()) {
        while (active.size() < static_cast<size_t>(conc) && next < ps.size()) {
            Probe& p = ps[next];
            p.fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
            sockaddr_in sa{};
            sa.sin_family = AF_INET;
            sa.sin_port = htons(static_cast<uint16_t>(p.port));
            sa.sin_addr.s_addr = htonl(p.ip);
            p.t0 = now_ms();
            const int rc = p.fd < 0 ? -1 : connect(p.fd, reinterpret_cast<sockaddr*>(&sa), sizeof sa);
            if (p.fd >= 0 && (rc == 0 || errno == EINPROGRESS)) {
                if (rc == 0) { p.result = 1; p.ms = 0; close(p.fd); p.fd = -1; ++done; tick(p); }
                else active.push_back(next);
            } else {
                p.result = (errno == ECONNREFUSED) ? 0 : -1;
                if (p.fd >= 0) close(p.fd);
                p.fd = -1;
                ++done;
                tick(p);
            }
            ++next;
        }
        if (active.empty()) continue;
        std::vector<pollfd> pf;
        for (size_t i : active) pf.push_back({ps[i].fd, POLLOUT, 0});
        poll(pf.data(), pf.size(), 50);
        const uint32_t t = now_ms();
        std::vector<size_t> keep;
        for (size_t k = 0; k < active.size(); ++k) {
            Probe& p = ps[active[k]];
            bool fin = false;
            if (pf[k].revents) {
                int err = 0;
                socklen_t el = sizeof err;
                getsockopt(p.fd, SOL_SOCKET, SO_ERROR, &err, &el);
                p.result = err == 0 ? 1 : err == ECONNREFUSED ? 0 : -1;
                p.ms = t - p.t0;
                fin = true;
            } else if (static_cast<int>(t - p.t0) > timeout_ms) {
                p.result = -1;
                fin = true;
            }
            if (fin) { close(p.fd); p.fd = -1; ++done; tick(p); }
            else keep.push_back(active[k]);
        }
        active.swap(keep);
    }
    for (size_t i : active) if (ps[i].fd >= 0) { close(ps[i].fd); ps[i].fd = -1; }
}

// one blocking-with-timeout TCP connect
int tcp_open(uint32_t ip, int port, int ms) {
    const int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(static_cast<uint16_t>(port));
    sa.sin_addr.s_addr = htonl(ip);
    if (connect(fd, reinterpret_cast<sockaddr*>(&sa), sizeof sa) != 0 && errno != EINPROGRESS) { close(fd); return -1; }
    pollfd pf{fd, POLLOUT, 0};
    if (poll(&pf, 1, ms) <= 0) { close(fd); return -1; }
    int err = 0;
    socklen_t el = sizeof err;
    getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el);
    if (err) { close(fd); return -1; }
    return fd;
}
std::string read_some(int fd, int ms, size_t cap = 4096) {
    std::string out;
    const uint32_t until = now_ms() + static_cast<uint32_t>(ms);
    char buf[1024];
    while (out.size() < cap) {
        const int left = static_cast<int>(until - now_ms());
        if (left <= 0) break;
        pollfd pf{fd, POLLIN, 0};
        if (poll(&pf, 1, left) <= 0) break;
        const ssize_t n = recv(fd, buf, sizeof buf, 0);
        if (n <= 0) break;
        out.append(buf, static_cast<size_t>(n));
        if (out.find("</title>") != std::string::npos || out.find("</TITLE>") != std::string::npos) break;
    }
    return out;
}
void send_all(int fd, const std::string& s) {
    size_t off = 0;
    while (off < s.size()) {
        pollfd pf{fd, POLLOUT, 0};
        if (poll(&pf, 1, 800) <= 0) return;
        const ssize_t n = send(fd, s.data() + off, s.size() - off, MSG_NOSIGNAL);
        if (n <= 0) return;
        off += static_cast<size_t>(n);
    }
}

// unprivileged ping (net.ipv4.ping_group_range); -1 if the kernel says no
struct Pinger {
    int fd{-1};
    uint16_t seq{1};
    std::map<uint32_t, uint32_t> sent;   // ip -> when
    Pinger() { fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_ICMP); }
    ~Pinger() { if (fd >= 0) close(fd); }
    bool ok() const { return fd >= 0; }
    void send(uint32_t ip) {
        if (fd < 0) return;
        uint8_t pkt[16] = {8, 0, 0, 0, 0, 0, static_cast<uint8_t>(seq >> 8), static_cast<uint8_t>(seq & 0xFF)};
        ++seq;
        std::memcpy(pkt + 8, "ZERONMON", 8);
        sockaddr_in sa{};
        sa.sin_family = AF_INET;
        sa.sin_addr.s_addr = htonl(ip);
        sent[ip] = now_ms();
        sendto(fd, pkt, sizeof pkt, 0, reinterpret_cast<sockaddr*>(&sa), sizeof sa);
    }
    // calls got(ip, ms) for each reply that arrives within ms
    template <class F> void drain(int ms, F got) {
        if (fd < 0) return;
        const uint32_t until = now_ms() + static_cast<uint32_t>(ms);
        for (;;) {
            const int left = static_cast<int>(until - now_ms());
            pollfd pf{fd, POLLIN, 0};
            if (poll(&pf, 1, std::max(0, left)) <= 0) break;
            uint8_t buf[256];
            sockaddr_in from{};
            socklen_t fl = sizeof from;
            const ssize_t n = recvfrom(fd, buf, sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &fl);
            if (n >= 8 && buf[0] == 0) {
                const uint32_t ip = ntohl(from.sin_addr.s_addr);
                auto it = sent.find(ip);
                if (it != sent.end()) got(ip, static_cast<double>(now_ms() - it->second));
            }
            if (left <= 0) break;
        }
    }
};

// ---------------------------------------------------------------- DNS / mDNS / NetBIOS names
std::string ptr_name(uint32_t ip) {
    char b[64];
    std::snprintf(b, sizeof b, "%u.%u.%u.%u.in-addr.arpa", ip & 0xFF, (ip >> 8) & 0xFF, (ip >> 16) & 0xFF, ip >> 24);
    return b;
}
std::string dns_query(uint16_t id, const std::string& name, uint16_t type, bool rd) {
    std::string q;
    q += static_cast<char>(id >> 8);
    q += static_cast<char>(id & 0xFF);
    q += static_cast<char>(rd ? 0x01 : 0x00);
    q += '\0';
    q += std::string("\0\x01\0\0\0\0\0\0", 8);
    size_t s = 0;
    while (s < name.size()) {
        size_t d = name.find('.', s);
        if (d == std::string::npos) d = name.size();
        q += static_cast<char>(d - s);
        q += name.substr(s, d - s);
        s = d + 1;
    }
    q += '\0';
    q += static_cast<char>(type >> 8);
    q += static_cast<char>(type & 0xFF);
    q += std::string("\0\x01", 2);
    return q;
}
bool dns_name(const uint8_t* p, size_t n, size_t& off, std::string& out, int depth = 0) {
    if (depth > 8) return false;
    while (off < n) {
        const uint8_t len = p[off];
        if (len == 0) { ++off; return true; }
        if ((len & 0xC0) == 0xC0) {
            if (off + 1 >= n) return false;
            size_t ptr = static_cast<size_t>((len & 0x3F) << 8 | p[off + 1]);
            off += 2;
            return dns_name(p, n, ptr, out, depth + 1);
        }
        if (off + 1 + len > n) return false;
        if (!out.empty()) out += '.';
        out.append(reinterpret_cast<const char*>(p + off + 1), len);
        off += 1 + len;
    }
    return false;
}
// the first PTR answer's name, "" none
std::string dns_ptr_answer(const uint8_t* p, size_t n) {
    if (n < 12) return "";
    const int qd = p[4] << 8 | p[5], an = p[6] << 8 | p[7];
    size_t off = 12;
    for (int i = 0; i < qd; ++i) {
        std::string skip;
        if (!dns_name(p, n, off, skip)) return "";
        off += 4;
    }
    for (int i = 0; i < an && off < n; ++i) {
        std::string nm;
        if (!dns_name(p, n, off, nm) || off + 10 > n) return "";
        const int type = p[off] << 8 | p[off + 1];
        const size_t rdl = static_cast<size_t>(p[off + 8] << 8 | p[off + 9]);
        off += 10;
        if (type == 12) {
            std::string target;
            size_t o2 = off;
            if (dns_name(p, n, o2, target)) return target;
        }
        off += rdl;
    }
    return "";
}
std::string nbns_status_query(uint16_t id) {
    std::string q;
    q += static_cast<char>(id >> 8);
    q += static_cast<char>(id & 0xFF);
    q += std::string("\0\0\0\x01\0\0\0\0\0\0", 10);
    q += '\x20';
    q += "CK";                                   // '*'
    for (int i = 0; i < 15; ++i) q += "AA";      // padded with zero bytes
    q += '\0';
    q += std::string("\0\x21\0\x01", 4);         // NBSTAT, IN
    return q;
}
std::string nbns_name(const uint8_t* p, size_t n) {
    if (n < 12 + 2) return "";
    size_t off = 12;
    if ((p[off] & 0xC0) == 0xC0) off += 2;
    else { while (off < n && p[off]) off += 1 + p[off]; ++off; }
    off += 2 + 2 + 4 + 2;                        // type, class, ttl, rdlength
    if (off >= n) return "";
    const int count = p[off++];
    for (int i = 0; i < count && off + 18 <= n; ++i, off += 18) {
        const uint8_t suffix = p[off + 15];
        const bool group = p[off + 16] & 0x80;
        if (suffix == 0 && !group) return trim(std::string(reinterpret_cast<const char*>(p + off), 15));
    }
    return "";
}

std::string strip_local(std::string s) {
    if (!s.empty() && s.back() == '.') s.pop_back();
    for (const char* suf : {".local", ".lan", ".home", ".localdomain"}) {
        const size_t L = std::strlen(suf);
        if (s.size() > L && lower(s.substr(s.size() - L)) == suf) s.resize(s.size() - L);
    }
    return s;
}

// ---------------------------------------------------------------- the routing table, ARP
std::string gateway_of(const std::string& iface) {
    for (const auto& l : lines(slurp("/proc/net/route"))) {
        char dev[64], dst[16], gw[16];
        if (std::sscanf(l.c_str(), "%63s %15s %15s", dev, dst, gw) == 3 && iface == dev && std::strcmp(dst, "00000000") == 0) {
            const uint32_t g = static_cast<uint32_t>(std::strtoul(gw, nullptr, 16));   // little endian
            return u32_ip(ntohl(g));
        }
    }
    return "";
}
struct ArpRow { std::string ip, mac, dev; bool complete{false}; };
std::vector<ArpRow> arp_table() {
    std::vector<ArpRow> out;
    auto ls = lines(slurp("/proc/net/arp"));
    for (size_t i = 1; i < ls.size(); ++i) {
        char ip[64], hw[16], fl[16], mac[64], mask[16], dev[64];
        if (std::sscanf(ls[i].c_str(), "%63s %15s %15s %63s %15s %63s", ip, hw, fl, mac, mask, dev) == 6) {
            ArpRow r;
            r.ip = ip;
            r.mac = mac;
            r.dev = dev;
            r.complete = (std::strtoul(fl, nullptr, 16) & 0x2) && r.mac != "00:00:00:00:00:00";
            out.push_back(r);
        }
    }
    return out;
}
std::vector<std::string> dns_servers() {
    std::vector<std::string> out;
    for (const auto& l : lines(slurp("/etc/resolv.conf"))) {
        std::istringstream ss(l);
        std::string k, v;
        if (ss >> k >> v && k == "nameserver") out.push_back(v);
    }
    return out;
}

int chan_of(int mhz) {
    if (mhz == 2484) return 14;
    if (mhz >= 2412 && mhz <= 2472) return (mhz - 2407) / 5;
    if (mhz >= 5000 && mhz <= 5900) return (mhz - 5000) / 5;
    if (mhz >= 5955 && mhz <= 7115) return (mhz - 5950) / 5;
    return 0;
}

void wifi_security(const std::string& sec, const std::string& wpa, const std::string& rsn, Ap& a) {
    const std::string s = lower(sec + " " + wpa + " " + rsn);
    const bool none = trim(sec).empty() || trim(sec) == "--";
    if (s.find("wep") != std::string::npos) { a.auth = "WEP"; a.cipher = "WEP"; a.risk = 3; a.note = "WEP is broken: cracked in minutes."; return; }
    if (none && s.find("owe") == std::string::npos) { a.auth = "OPEN"; a.cipher = "NONE"; a.risk = 3; a.note = "No encryption. Anyone nearby can read traffic."; return; }
    if (s.find("owe") != std::string::npos) { a.auth = "OWE"; a.cipher = "CCMP"; a.risk = 1; a.note = "Enhanced Open: encrypted, but no password."; return; }
    const bool sae = s.find("sae") != std::string::npos, psk = s.find("psk") != std::string::npos;
    const bool eap = s.find("802.1x") != std::string::npos;
    const bool ccmp = s.find("ccmp") != std::string::npos, tkip = s.find("tkip") != std::string::npos;
    a.cipher = ccmp && tkip ? "CCMP+TKIP" : ccmp ? "CCMP/AES" : tkip ? "TKIP" : "?";
    if (eap) { a.auth = "WPA-EAP"; a.risk = 0; a.note = "Enterprise login per user. Strong."; }
    else if (sae && psk) { a.auth = "WPA2/3"; a.risk = 1; a.note = "WPA3 with WPA2 fallback. Fine."; }
    else if (sae) { a.auth = "WPA3-SAE"; a.risk = 0; a.note = "WPA3: resists password guessing."; }
    else { a.auth = sec.find("WPA2") != std::string::npos ? "WPA2-PSK" : "WPA-PSK"; a.risk = 1; a.note = "Shared password. Safe if it is long."; }
    if (sec.find("WPA1") != std::string::npos && sec.find("WPA2") == std::string::npos) { a.auth = "WPA1"; a.risk = 2; a.note = "WPA1 is outdated."; }
    if (tkip && !ccmp) { a.risk = std::max(a.risk, 2); a.note = "TKIP is weak and slow."; }
}

std::string guess_type(const Host& h) {
    const std::string v = lower(h.vendor);
    auto has = [&](int p) { return std::find(h.ports.begin(), h.ports.end(), p) != h.ports.end(); };
    if (h.self) return "THIS ZERO";
    if (h.gw) return "ROUTER";
    if (has(62078)) return "IPHONE/IPAD";
    if (has(8009)) return "CAST DEVICE";
    if (has(9100) || has(631)) return "PRINTER";
    if (has(554)) return "CAMERA";
    if (has(5555)) return "ANDROID(ADB)";
    if (has(3389) || has(135)) return "WINDOWS PC";
    if (has(548)) return "MAC";
    if (has(445) && has(5000)) return "NAS";
    if (has(1883)) return "IOT HUB";
    if (v.find("espressif") != std::string::npos) return "IOT (ESP)";
    if (v.find("raspberry") != std::string::npos) return "RASPBERRY PI";
    if (v.find("apple") != std::string::npos) return "APPLE";
    if (v.find("samsung") != std::string::npos || v.find("xiaomi") != std::string::npos || v.find("oneplus") != std::string::npos) return "PHONE";
    if (v.find("nintendo") != std::string::npos || v.find("sony") != std::string::npos) return "CONSOLE";
    if (v.find("hikvision") != std::string::npos || v.find("dahua") != std::string::npos || v.find("wyze") != std::string::npos) return "CAMERA";
    if (v.find("amazon") != std::string::npos || v.find("google") != std::string::npos) return "SMART HOME";
    if (v.find("tp-link") != std::string::npos || v.find("netgear") != std::string::npos || v.find("ubiquiti") != std::string::npos) return "NET GEAR";
    if (has(22) && !has(80)) return "LINUX BOX";
    if (h.random_mac) return "PHONE? (PRIVATE MAC)";
    if (has(80) || has(443)) return "WEB DEVICE";
    return "UNKNOWN";
}

}  // namespace

// ================================================================ public helpers

std::string mac_vendor(const std::string& mac) {
    unsigned a, b, c;
    if (std::sscanf(mac.c_str(), "%x:%x:%x", &a, &b, &c) != 3) return "";
    const uint32_t p = a << 16 | b << 8 | c;
    for (const Oui& o : kOui) if (o.p == p) return o.v;
    return "";
}
bool mac_random(const std::string& mac) {
    unsigned a;
    return std::sscanf(mac.c_str(), "%x", &a) == 1 && (a & 0x02);
}
bool is_private(const std::string& ip) {
    const uint32_t v = ip_u32(ip);
    return (v >> 24) == 10 || (v >> 20) == (172u << 4 | 1) || (v >> 16) == (192u << 8 | 168) ||
           (v >> 22) == (100u << 2 | 1) || (v >> 16) == (169u << 8 | 254);
}
const PortDoc* port_doc(int port) {
    for (const PortDoc& d : kPorts) if (d.port == port) return &d;
    return nullptr;
}
std::string service_name(int port) {
    if (const PortDoc* d = port_doc(port)) return d->name;
    if (const servent* s = getservbyport(htons(static_cast<uint16_t>(port)), "tcp")) {
        std::string n = s->s_name;
        for (char& c : n) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return n;
    }
    return "UNKNOWN";
}
const char* risk_word(int r) { return r <= 0 ? "LOW" : r == 1 ? "MED" : r == 2 ? "HIGH" : "CRIT"; }

bool read_iface(const std::string& name, Iface& o) {
    const std::string b = "/sys/class/net/" + name;
    if (!exists(b)) return false;
    o = Iface{};
    o.name = name;
    o.wireless = exists(b + "/wireless") || exists(b + "/phy80211");
    const std::string dev = real(b + "/device");
    o.usb = dev.find("/usb") != std::string::npos;
    if (o.usb) {
        std::stringstream ss(dev);
        std::string seg;
        while (std::getline(ss, seg, '/'))
            if (!seg.empty() && std::isdigit(static_cast<unsigned char>(seg[0])) && seg.find('-') != std::string::npos && seg.find(':') == std::string::npos)
                o.usb_path = seg;
    }
    o.driver = base(real(b + "/device/driver"));
    o.mac = read1(b + "/address");
    const std::string op = read1(b + "/operstate");
    o.up = op == "up" || op == "unknown";
    o.carrier = read1(b + "/carrier") == "1";
    const std::string sp = read1(b + "/speed");
    o.speed = sp.empty() ? -1 : std::atoi(sp.c_str());
    if (o.speed <= 0 || o.speed > 1000000) o.speed = -1;
    o.duplex = read1(b + "/duplex");
    o.mtu = std::atoi(read1(b + "/mtu").c_str());
    auto st = [&](const char* f) { return static_cast<uint64_t>(std::strtoull(read1(b + "/statistics/" + f).c_str(), nullptr, 10)); };
    o.rx = st("rx_bytes"); o.tx = st("tx_bytes");
    o.rx_err = st("rx_errors"); o.tx_err = st("tx_errors");
    o.rx_drop = st("rx_dropped"); o.tx_drop = st("tx_dropped");
    o.coll = st("collisions");
    ifaddrs* ifa = nullptr;
    if (getifaddrs(&ifa) == 0) {
        for (ifaddrs* p = ifa; p; p = p->ifa_next) {
            if (!p->ifa_addr || name != p->ifa_name) continue;
            char buf[INET6_ADDRSTRLEN];
            if (p->ifa_addr->sa_family == AF_INET && o.ip.empty()) {
                inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(p->ifa_addr)->sin_addr, buf, sizeof buf);
                o.ip = buf;
                if (p->ifa_netmask) o.prefix = __builtin_popcount(reinterpret_cast<sockaddr_in*>(p->ifa_netmask)->sin_addr.s_addr);
            } else if (p->ifa_addr->sa_family == AF_INET6) {
                inet_ntop(AF_INET6, &reinterpret_cast<sockaddr_in6*>(p->ifa_addr)->sin6_addr, buf, sizeof buf);
                o.ip6.emplace_back(buf);
            }
        }
        freeifaddrs(ifa);
    }
    return true;
}

std::vector<Iface> list_ifaces() {
    std::vector<Iface> out;
    for (const auto& n : dir("/sys/class/net")) {
        if (n == "lo" || read1("/sys/class/net/" + n + "/type") != "1") continue;   // Ethernet-type only (no tun)
        if (n.rfind("optmon", 0) == 0 || n.rfind("mon", 0) == 0) continue;          // monitor helpers
        Iface i;
        if (read_iface(n, i)) out.push_back(i);
    }
    return out;
}

std::vector<UsbDev> list_usb() {
    std::vector<UsbDev> out;
    const std::string root = "/sys/bus/usb/devices/";
    for (const auto& n : dir(root)) {
        if (n.find(':') != std::string::npos || n.rfind("usb", 0) == 0) continue;
        const std::string b = root + n;
        UsbDev d;
        d.path = n;
        const size_t dash = n.find('-');
        const std::string tail = dash == std::string::npos ? n : n.substr(dash + 1);
        d.depth = static_cast<int>(std::count(tail.begin(), tail.end(), '.'));
        const size_t lp = tail.find_last_of('.');
        d.port = std::atoi((lp == std::string::npos ? tail : tail.substr(lp + 1)).c_str());
        d.vid = read1(b + "/idVendor");
        d.pid = read1(b + "/idProduct");
        d.maker = clean(read1(b + "/manufacturer"), 30);
        d.product = clean(read1(b + "/product"), 34);
        d.serial = clean(read1(b + "/serial"), 24);
        d.speed = read1(b + "/speed");
        d.version = read1(b + "/version");
        d.max_ma = std::atoi(read1(b + "/bMaxPower").c_str());
        const std::string dc = read1(b + "/bDeviceClass");
        d.hub = dc == "09";
        for (const auto& ifn : dir(b)) {
            if (ifn.rfind(n + ":", 0) != 0) continue;
            const std::string ib = b + "/" + ifn;
            const std::string c = read1(ib + "/bInterfaceClass"), sc = read1(ib + "/bInterfaceSubClass"), pr = read1(ib + "/bInterfaceProtocol");
            std::string name;
            if (c == "01") name = "Audio";
            else if (c == "02") name = "CDC comms";
            else if (c == "03") {
                name = pr == "01" ? "HID keyboard" : pr == "02" ? "HID mouse" : "HID";
                if (pr == "01") d.hid_kbd = true;
                if (pr == "02") d.hid_mouse = true;
            }
            else if (c == "07") name = "Printer";
            else if (c == "08") { name = "Mass storage"; d.storage = true; }
            else if (c == "09") { name = "Hub"; d.hub = true; }
            else if (c == "0a") name = "CDC data";
            else if (c == "0e") name = "Video";
            else if (c == "e0") { name = sc == "01" && pr == "01" ? "Bluetooth" : "Wireless"; if (name == "Bluetooth") d.bt = true; }
            else if (c == "ef") name = "Misc";
            else if (c == "ff") name = "Vendor";
            else name = "Class " + c;
            if (std::find(d.classes.begin(), d.classes.end(), name) == d.classes.end()) d.classes.push_back(name);
            const std::string drv = base(real(ib + "/driver"));
            if (!drv.empty() && std::find(d.drivers.begin(), d.drivers.end(), drv) == d.drivers.end()) d.drivers.push_back(drv);
            for (const auto& nd : dir(ib + "/net")) {
                d.netdevs.push_back(nd);
                if (exists("/sys/class/net/" + nd + "/wireless") || exists("/sys/class/net/" + nd + "/phy80211")) d.wifi = true;
                else d.eth = true;
            }
        }
        for (const auto& drv : d.drivers) {
            const std::string l = lower(drv);
            if (l.find("rtw") == 0 || l.find("rtl8") == 0 || l.find("ath9k") == 0 || l.find("mt76") == 0 ||
                l.find("mt7601") == 0 || l.find("rt2800") == 0 || l.find("88x") == 0)
                d.wifi = true;
        }
        if (d.hub) d.cls = "Hub";
        else if (d.wifi) d.cls = "Wi-Fi adapter";
        else if (d.eth) d.cls = "Ethernet";
        else if (d.hid_kbd) d.cls = "Keyboard";
        else if (d.hid_mouse) d.cls = "Mouse";
        else if (d.storage) d.cls = "Storage";
        else if (d.bt) d.cls = "Bluetooth";
        else if (!d.classes.empty()) d.cls = d.classes[0];
        else d.cls = "Device";
        out.push_back(d);
    }
    return out;
}

Gadget gadget_state() {
    Gadget g;
    for (const auto& u : dir("/sys/class/udc")) {
        g.udc = u;
        g.state = read1("/sys/class/udc/" + u + "/state");
        break;
    }
    g.hid_ready = access("/dev/hidg0", W_OK) == 0;
    return g;
}

std::string hid_gadget(bool on) {
    if (access("/usr/bin/zero-net-mon-hid", X_OK) != 0) return "Helper missing (reinstall the app)";
    const RunOut r = run({"sudo", "-n", "/usr/bin/zero-net-mon-hid", on ? "on" : "off"}, 15000);
    if (r.rc == 0) return "";
    std::string last;
    for (const auto& l : lines(r.out)) if (!trim(l).empty()) last = trim(l);
    return last.empty() ? (r.rc == 1 ? std::string("Needs sudo without a password") : "Failed (" + std::to_string(r.rc) + ")") : clean(last, 70);
}

bool hid_send(uint8_t mods, uint8_t usage) {
    const int fd = open("/dev/hidg0", O_WRONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return false;
    uint8_t down[8] = {mods, 0, usage, 0, 0, 0, 0, 0}, up[8] = {};
    bool ok = write(fd, down, 8) == 8;
    usleep(8000);
    ok = write(fd, up, 8) == 8 && ok;
    close(fd);
    return ok;
}

bool hid_type(uint32_t k) {
    constexpr uint8_t S = 0x02;   // left shift
    uint8_t u = 0, m = 0;
    if (k >= 'a' && k <= 'z') u = static_cast<uint8_t>(0x04 + (k - 'a'));
    else if (k >= 'A' && k <= 'Z') { u = static_cast<uint8_t>(0x04 + (k - 'A')); m = S; }
    else if (k >= '1' && k <= '9') u = static_cast<uint8_t>(0x1E + (k - '1'));
    else switch (k) {
        case '0': u = 0x27; break;
        case 10: case 13: u = 0x28; break;      // LV_KEY_ENTER
        case 27: u = 0x29; break;               // LV_KEY_ESC
        case 8: u = 0x2A; break;                // LV_KEY_BACKSPACE
        case 9: u = 0x2B; break;
        case ' ': u = 0x2C; break;
        case '-': u = 0x2D; break; case '_': u = 0x2D; m = S; break;
        case '=': u = 0x2E; break; case '+': u = 0x2E; m = S; break;
        case '[': u = 0x2F; break; case '{': u = 0x2F; m = S; break;
        case ']': u = 0x30; break; case '}': u = 0x30; m = S; break;
        case '\\': u = 0x31; break; case '|': u = 0x31; m = S; break;
        case ';': u = 0x33; break; case ':': u = 0x33; m = S; break;
        case '\'': u = 0x34; break; case '"': u = 0x34; m = S; break;
        case '`': u = 0x35; break; case '~': u = 0x35; m = S; break;
        case ',': u = 0x36; break; case '<': u = 0x36; m = S; break;
        case '.': u = 0x37; break; case '>': u = 0x37; m = S; break;
        case '/': u = 0x38; break; case '?': u = 0x38; m = S; break;
        case '!': u = 0x1E; m = S; break; case '@': u = 0x1F; m = S; break;
        case '#': u = 0x20; m = S; break; case '$': u = 0x21; m = S; break;
        case '%': u = 0x22; m = S; break; case '^': u = 0x23; m = S; break;
        case '&': u = 0x24; m = S; break; case '*': u = 0x25; m = S; break;
        case '(': u = 0x26; m = S; break; case ')': u = 0x27; m = S; break;
        case 127: u = 0x4C; break;              // LV_KEY_DEL
        case 19: u = 0x4F; break;               // LV_KEY_RIGHT
        case 20: u = 0x50; break;               // LV_KEY_LEFT
        case 18: u = 0x51; break;               // LV_KEY_DOWN
        case 17: u = 0x52; break;               // LV_KEY_UP
        default: return false;
    }
    return hid_send(m, u);
}

std::vector<Conn> list_conns() {
    static const char* kSt[] = {"?", "ESTAB", "SYN-SENT", "SYN-RECV", "FIN-W1", "FIN-W2", "TIME-W", "CLOSE", "CLOSE-W", "LAST-ACK", "LISTEN", "CLOSING"};
    std::vector<Conn> out;
    for (const char* proto : {"tcp", "udp"}) {
        auto ls = lines(slurp(std::string("/proc/net/") + proto));
        for (size_t i = 1; i < ls.size(); ++i) {
            unsigned la, lp, ra, rp, st;
            if (std::sscanf(ls[i].c_str(), " %*d: %8X:%4X %8X:%4X %2X", &la, &lp, &ra, &rp, &st) != 5) continue;
            Conn c;
            c.proto = proto;
            c.local = u32_ip(ntohl(la)) + ":" + std::to_string(lp);
            c.remote = ra ? u32_ip(ntohl(ra)) + ":" + std::to_string(rp) : "*";
            c.rport = static_cast<int>(rp);
            c.state = std::string(proto) == "udp" ? (ra ? "CONN" : "OPEN") : (st < 12 ? kSt[st] : "?");
            out.push_back(c);
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const Conn& a, const Conn& b) {
        auto rank = [](const Conn& c) { return c.state == "ESTAB" ? 0 : c.state == "LISTEN" ? 1 : 2; };
        return rank(a) < rank(b);
    });
    return out;
}

// ================================================================ the scanner

Scanner::Scanner() = default;
Scanner::~Scanner() {
    cancel_ = true;
    if (th_.joinable()) th_.join();
}

void Scanner::start(JobKind k, std::function<void()> fn) {
    if (busy_) return;
    if (th_.joinable()) th_.join();
    {
        std::lock_guard<std::mutex> l(mu_);
        log_.clear();
        error_.clear();
        stage_.clear();
        kind_ = k;
    }
    cancel_ = false;
    prog_ = 0;
    probed_ = 0;
    total_ = 0;
    busy_ = true;
    th_ = std::thread([this, fn] {
        fn();
        if (cancel_) say("// ABORTED BY USER");
        prog_ = 1000;
        busy_ = false;
    });
}
void Scanner::say(const std::string& line) {
    std::lock_guard<std::mutex> l(mu_);
    log_.push_back(line);
    if (log_.size() > 200) log_.erase(log_.begin());
}
void Scanner::set_stage(const std::string& s) {
    std::lock_guard<std::mutex> l(mu_);
    stage_ = s;
}
void Scanner::fail(const std::string& e) {
    std::lock_guard<std::mutex> l(mu_);
    error_ = e;
    log_.push_back("!! " + e);
}
std::vector<std::string> Scanner::log() const { std::lock_guard<std::mutex> l(mu_); return log_; }
std::string Scanner::stage() const { std::lock_guard<std::mutex> l(mu_); return stage_; }
std::string Scanner::error() const { std::lock_guard<std::mutex> l(mu_); return error_; }
std::string Scanner::target() const { std::lock_guard<std::mutex> l(mu_); return target_; }
NetInfo Scanner::net() const { std::lock_guard<std::mutex> l(mu_); return net_; }
std::vector<Host> Scanner::hosts() const { std::lock_guard<std::mutex> l(mu_); return hosts_; }
std::vector<PortRes> Scanner::ports() const { std::lock_guard<std::mutex> l(mu_); return ports_; }
std::vector<Ap> Scanner::aps() const { std::lock_guard<std::mutex> l(mu_); return aps_; }

void Scanner::net_scan(const std::string& iface) {
    { std::lock_guard<std::mutex> l(mu_); net_ = NetInfo{}; target_ = iface; }
    start(JobKind::NetScan, [this, iface] { do_net(iface); });
}
void Scanner::sub_scan(const std::string& iface) {
    { std::lock_guard<std::mutex> l(mu_); hosts_.clear(); target_ = iface; }
    start(JobKind::SubScan, [this, iface] { do_sub(iface); });
}
void Scanner::port_scan(const std::string& ip, int depth) {
    { std::lock_guard<std::mutex> l(mu_); ports_.clear(); target_ = ip; }
    start(JobKind::PortScan, [this, ip, depth] { do_ports(ip, depth); });
}
void Scanner::air_scan(const std::string& iface) {
    { std::lock_guard<std::mutex> l(mu_); aps_.clear(); target_ = iface; }
    start(JobKind::AirScan, [this, iface] { do_air(iface); });
}

// ---------------------------------------------------------------- NET SCAN
void Scanner::do_net(std::string iface) {
    NetInfo n;
    n.iface = iface;
    set_stage("LINK");
    say("> LINK " + iface);
    Iface i;
    if (!read_iface(iface, i)) { fail("No such interface"); return; }
    n.mac = i.mac;
    n.ip = i.ip;
    n.prefix = i.prefix;
    n.ip6 = i.ip6;
    if (n.prefix > 0) n.mask = u32_ip(n.prefix >= 32 ? 0xFFFFFFFFu : ~((1u << (32 - n.prefix)) - 1));
    n.wifi = i.wireless;
    prog_ = 80;
    if (n.ip.empty()) { fail(i.carrier || i.wireless ? "No IPv4 address (DHCP?)" : "No cable / no link"); std::lock_guard<std::mutex> l(mu_); net_ = n; return; }
    say("  ADDR " + n.ip + "/" + std::to_string(n.prefix));
    n.gw = gateway_of(iface);
    n.dns = dns_servers();
    say("  GW   " + (n.gw.empty() ? std::string("none") : n.gw));
    { std::lock_guard<std::mutex> l(mu_); net_ = n; }
    prog_ = 150;

    if (n.wifi) {
        set_stage("RADIO");
        say("> RADIO");
        const RunOut r = run({"iw", "dev", iface, "link"}, 5000);
        for (const auto& l0 : lines(r.out)) {
            const std::string l = trim(l0);
            if (l.rfind("Connected to ", 0) == 0) n.bssid = l.substr(13, 17);
            else if (l.rfind("SSID: ", 0) == 0) n.ssid = l.substr(6);
            else if (l.rfind("freq: ", 0) == 0) n.freq = static_cast<int>(std::atof(l.c_str() + 6));
            else if (l.rfind("signal: ", 0) == 0) n.signal = std::atoi(l.c_str() + 8);
            else if (l.rfind("tx bitrate: ", 0) == 0) n.bitrate = std::atof(l.c_str() + 12);
        }
        const RunOut w = run({"nmcli", "-t", "-f", "IN-USE,SSID,BSSID,CHAN,FREQ,SIGNAL,SECURITY,WPA-FLAGS,RSN-FLAGS",
                              "device", "wifi", "list", "ifname", iface, "--rescan", "no"}, 8000);
        for (const auto& l : lines(w.out)) {
            auto f = nm_split(l);
            if (f.size() < 9 || f[0] != "*") continue;
            if (n.ssid.empty()) n.ssid = f[1];
            if (n.bssid.empty()) n.bssid = lower(f[2]);
            if (!n.freq) n.freq = std::atoi(f[4].c_str());
            n.quality = std::atoi(f[5].c_str());
            Ap a;
            wifi_security(f[6], f[7], f[8], a);
            n.security = a.auth + " " + a.cipher;
            n.sec_note = a.note;
        }
        n.chan = chan_of(n.freq);
        n.band = n.freq >= 5900 ? "6 GHz" : n.freq >= 5000 ? "5 GHz" : n.freq ? "2.4 GHz" : "";
        n.bssid_vendor = mac_vendor(n.bssid);
        say("  SSID " + (n.ssid.empty() ? std::string("?") : n.ssid) + "  CH " + std::to_string(n.chan));
        if (!n.security.empty()) say("  SEC  " + n.security);
        { std::lock_guard<std::mutex> l(mu_); net_ = n; }
    }
    prog_ = 300;
    if (cancelled()) return;

    set_stage("GATEWAY");
    if (!n.gw.empty()) {
        say("> PING GW " + n.gw);
        Pinger pg;
        const uint32_t g = ip_u32(n.gw);
        if (pg.ok()) {
            for (int k = 0; k < 3 && n.gw_ms < 0; ++k) { pg.send(g); pg.drain(700, [&](uint32_t, double ms) { n.gw_ms = ms; }); }
        }
        if (n.gw_ms < 0) {                                   // no ping socket: time a TCP knock
            std::vector<Probe> ps(2);
            ps[0].ip = ps[1].ip = g;
            ps[0].port = 80; ps[1].port = 53;
            connect_batch(ps, 2, 1000, [this] { return cancelled(); }, [](const Probe&) {});
            for (auto& p : ps) if (p.result >= 0 && (n.gw_ms < 0 || p.ms < n.gw_ms)) n.gw_ms = p.ms;
        }
        for (const auto& a : arp_table()) if (a.ip == n.gw && a.complete) n.gw_mac = a.mac;
        n.gw_vendor = mac_vendor(n.gw_mac);
        say(n.gw_ms >= 0 ? "  RTT  " + std::to_string(static_cast<int>(n.gw_ms + 0.5)) + " ms" : std::string("  GW SILENT"));
    }
    { std::lock_guard<std::mutex> l(mu_); net_ = n; }
    prog_ = 450;
    if (cancelled()) return;

    set_stage("DNS");
    say("> RESOLVE");
    const char* kHost = "connectivitycheck.gstatic.com";
    const uint32_t t0 = now_ms();
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    uint32_t check_ip = 0;
    if (getaddrinfo(kHost, "80", &hints, &res) == 0 && res) {
        n.dns_ms = now_ms() - t0;
        check_ip = ntohl(reinterpret_cast<sockaddr_in*>(res->ai_addr)->sin_addr.s_addr);
        freeaddrinfo(res);
        say("  DNS  " + std::to_string(static_cast<int>(n.dns_ms)) + " ms");
    } else {
        say("  DNS  FAILED");
    }
    prog_ = 600;
    if (cancelled()) return;

    set_stage("UPLINK");
    say("> UPLINK 1.1.1.1:443");
    {
        const uint32_t t1 = now_ms();
        const int fd = tcp_open(ip_u32("1.1.1.1"), 443, 2500);
        if (fd >= 0) { n.wan_ms = now_ms() - t1; close(fd); say("  WAN  " + std::to_string(static_cast<int>(n.wan_ms)) + " ms"); }
        else say("  WAN  NO ROUTE");
    }
    { std::lock_guard<std::mutex> l(mu_); net_ = n; }
    prog_ = 750;
    if (cancelled()) return;

    set_stage("PORTAL");
    say("> PORTAL CHECK");
    if (!check_ip) n.portal = n.wan_ms >= 0 ? "NO DNS" : "NO INTERNET";
    else {
        const int fd = tcp_open(check_ip, 80, 3000);
        if (fd < 0) n.portal = "NO INTERNET";
        else {
            send_all(fd, std::string("GET /generate_204 HTTP/1.1\r\nHost: ") + kHost + "\r\nUser-Agent: ZeroNetMon\r\nConnection: close\r\n\r\n");
            const std::string resp = read_some(fd, 3000, 2048);
            close(fd);
            int code = 0;
            std::sscanf(resp.c_str(), "HTTP/%*s %d", &code);
            if (code == 204) n.portal = "ONLINE";
            else if (code >= 300 && code < 400) {
                n.portal = "PORTAL";
                const size_t lp = lower(resp).find("\nlocation:");
                if (lp != std::string::npos) {
                    std::string loc = clean(resp.substr(lp + 10), 80);
                    const size_t ss = loc.find("//");
                    if (ss != std::string::npos) loc = loc.substr(ss + 2);
                    n.portal_host = loc.substr(0, loc.find('/'));
                }
            } else if (code) n.portal = "PORTAL";
            else n.portal = "NO INTERNET";
        }
    }
    say("  NET  " + n.portal + (n.portal_host.empty() ? "" : " > " + n.portal_host));
    for (const auto& a : n.ip6)
        if (a.rfind("fe80", 0) != 0 && a.rfind("fd", 0) != 0) { n.public_v6 = a; break; }
    { std::lock_guard<std::mutex> l(mu_); net_ = n; }
    say("// NETSCN COMPLETE");
}

// ---------------------------------------------------------------- SUB SCAN
void Scanner::do_sub(std::string iface) {
    set_stage("RANGE");
    Iface i;
    if (!read_iface(iface, i) || i.ip.empty()) { fail("No IPv4 address on " + iface); return; }
    if (!is_private(i.ip)) { fail("Not a private network: refused"); return; }
    const uint32_t me = ip_u32(i.ip);
    int prefix = std::max(i.prefix, 24);
    if (prefix > 30) prefix = 30;
    const uint32_t mask = ~((1u << (32 - prefix)) - 1);
    const uint32_t net = me & mask, bcast = net | ~mask;
    const std::string gw = gateway_of(iface);
    say("> RANGE " + u32_ip(net) + "/" + std::to_string(prefix) + (i.prefix < 24 ? " (cut to /24)" : ""));
    std::vector<uint32_t> targets;
    for (uint32_t a = net + 1; a < bcast; ++a) if (a != me) targets.push_back(a);
    total_ = static_cast<int>(targets.size());

    std::map<uint32_t, Host> found;
    auto publish = [&] {
        std::vector<Host> v;
        for (auto& kv : found) v.push_back(kv.second);
        std::lock_guard<std::mutex> l(mu_);
        hosts_ = v;
    };
    auto add = [&](uint32_t ip, const char* how, double rtt) {
        auto it = found.find(ip);
        if (it == found.end()) {
            Host h;
            h.ip = u32_ip(ip);
            h.how = how;
            h.rtt = rtt;
            h.gw = h.ip == gw;
            h.seen_ms = now_ms();
            found[ip] = h;
            say("  + " + h.ip + (h.gw ? "  [GATEWAY]" : ""));
            publish();
        } else if (it->second.rtt < 0 && rtt >= 0) it->second.rtt = rtt;
    };
    {   // this device
        Host h;
        h.ip = i.ip;
        h.mac = i.mac;
        h.self = true;
        h.how = "self";
        h.rtt = 0;
        h.vendor = "CardputerZero";
        h.seen_ms = now_ms();
        found[me] = h;
        publish();
    }

    // 1: ICMP sweep
    set_stage("ICMP SWEEP");
    say("> ICMP SWEEP");
    Pinger pg;
    if (pg.ok()) {
        int sent = 0;
        for (uint32_t a : targets) {
            if (cancelled()) return;
            pg.send(a);
            ++sent;
            probed_ = sent;
            prog_ = 300 * sent / static_cast<int>(targets.size());
            pg.drain(4, [&](uint32_t ip, double ms) { add(ip, "icmp", ms); });
        }
        pg.drain(1200, [&](uint32_t ip, double ms) { add(ip, "icmp", ms); });
    } else {
        say("  (ping not allowed: TCP only)");
    }
    prog_ = 300;

    // 2: TCP knock on whoever stayed quiet (a firewall drops pings, not ARP)
    set_stage("TCP KNOCK");
    say("> TCP KNOCK :80 :443");
    std::vector<Probe> ps;
    for (uint32_t a : targets)
        if (!found.count(a)) {
            for (int port : {80, 443}) { Probe p; p.ip = a; p.port = port; ps.push_back(p); }
        }
    int knocked = 0;
    connect_batch(ps, 48, 700, [this] { return cancelled(); }, [&](const Probe& p) {
        ++knocked;
        prog_ = 300 + 300 * knocked / std::max<int>(1, static_cast<int>(ps.size()));
        probed_ = static_cast<int>(targets.size()) * knocked / std::max<int>(1, static_cast<int>(ps.size()));
        if (p.result >= 0) add(p.ip, "tcp", p.ms);
    });
    if (cancelled()) return;
    usleep(400000);

    // 3: ARP: every host that answered the knock's ARP, even with every port filtered
    set_stage("ARP");
    say("> ARP TABLE");
    for (const auto& a : arp_table()) {
        if (a.dev != iface || !a.complete) continue;
        const uint32_t ip = ip_u32(a.ip);
        if ((ip & mask) != net) continue;
        add(ip, "arp", -1);
        found[ip].mac = a.mac;
    }
    for (auto& kv : found) {
        Host& h = kv.second;
        if (!h.self) { h.vendor = mac_vendor(h.mac); h.random_mac = mac_random(h.mac); }
    }
    publish();
    prog_ = 650;

    // 4: names: reverse DNS at the router, mDNS and NetBIOS at each host
    set_stage("NAMES");
    say("> NAMES rDNS mDNS NBNS");
    const int us = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (us >= 0) {
        const auto dns = dns_servers();
        uint32_t dns_ip = 0;
        for (const auto& d : dns) if (ip_u32(d) && d.rfind("127.", 0) != 0) { dns_ip = ip_u32(d); break; }
        if (!dns_ip && !gw.empty()) dns_ip = ip_u32(gw);
        std::map<uint16_t, uint32_t> ids;
        uint16_t id = static_cast<uint16_t>(now_ms());
        auto sendto_ip = [&](uint32_t ip, int port, const std::string& q) {
            sockaddr_in sa{};
            sa.sin_family = AF_INET;
            sa.sin_port = htons(static_cast<uint16_t>(port));
            sa.sin_addr.s_addr = htonl(ip);
            sendto(us, q.data(), q.size(), 0, reinterpret_cast<sockaddr*>(&sa), sizeof sa);
        };
        for (auto& kv : found) {
            if (kv.second.self) continue;
            const std::string pn = ptr_name(kv.first);
            if (dns_ip) { ids[++id] = kv.first; sendto_ip(dns_ip, 53, dns_query(id, pn, 12, true)); }
            ids[++id] = kv.first; sendto_ip(kv.first, 5353, dns_query(id, pn, 12, false));
            ids[++id] = kv.first; sendto_ip(kv.first, 137, nbns_status_query(id));
            usleep(2000);
        }
        const uint32_t until = now_ms() + 1800;
        while (!cancelled()) {
            const int left = static_cast<int>(until - now_ms());
            if (left <= 0) break;
            pollfd pf{us, POLLIN, 0};
            if (poll(&pf, 1, left) <= 0) break;
            uint8_t buf[1500];
            sockaddr_in from{};
            socklen_t fl = sizeof from;
            const ssize_t n = recvfrom(us, buf, sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &fl);
            if (n < 12) continue;
            const uint16_t rid = static_cast<uint16_t>(buf[0] << 8 | buf[1]);
            auto it = ids.find(rid);
            if (it == ids.end()) continue;
            Host& h = found[it->second];
            const int sport = ntohs(from.sin_port);
            std::string nm = sport == 137 ? nbns_name(buf, static_cast<size_t>(n)) : dns_ptr_answer(buf, static_cast<size_t>(n));
            nm = clean(strip_local(nm), 28);
            if (!nm.empty() && (h.name.empty() || sport == 5353)) {   // mDNS names are the device's own
                if (h.name.empty()) say("  = " + h.ip + " " + nm);
                h.name = nm;
            }
        }
        close(us);
    }
    publish();
    prog_ = 800;
    if (cancelled()) return;

    // 5: a quick look at a few telling ports
    set_stage("FINGERPRINT");
    say("> FINGERPRINT");
    std::vector<Probe> qp;
    for (auto& kv : found) {
        if (kv.second.self) continue;
        for (int port : kQuickPorts) { Probe p; p.ip = kv.first; p.port = port; qp.push_back(p); }
    }
    int qd = 0;
    connect_batch(qp, 48, 600, [this] { return cancelled(); }, [&](const Probe& p) {
        ++qd;
        prog_ = 800 + 190 * qd / std::max<int>(1, static_cast<int>(qp.size()));
        if (p.result == 1) found[p.ip].ports.push_back(p.port);
    });
    for (auto& kv : found) {
        std::sort(kv.second.ports.begin(), kv.second.ports.end());
        kv.second.guess = guess_type(kv.second);
    }
    publish();
    say("// SUBSCN " + std::to_string(found.size()) + " NODES");
}

// ---------------------------------------------------------------- PORT SCAN
// ADB's opening message (CNXN, "host::"): an ADB daemon answers STLS (wireless debugging,
// wants TLS), AUTH (classic, wants a key) or CNXN. Nothing is paired and no key is offered.
uint32_t a32(const std::string& ip) { return ip_u32(ip); }

std::string adb_hello() {
    const char payload[] = "host::\0";
    const uint32_t cmd = 0x4e584e43, ver = 0x01000001, maxd = 256 * 1024, len = sizeof payload - 1;
    uint32_t sum = 0;
    for (size_t i = 0; i < len; ++i) sum += static_cast<unsigned char>(payload[i]);
    const uint32_t hdr[6] = {cmd, ver, maxd, len, sum, cmd ^ 0xFFFFFFFFu};
    std::string m(reinterpret_cast<const char*>(hdr), sizeof hdr);   // little endian, as ADB wants
    m.append(payload, len);
    return m;
}

void Scanner::do_ports(std::string ip, int depth) {
    const bool deep = depth >= 1;
    if (!is_private(ip)) { fail("Not a private address: refused"); return; }
    set_stage("SYN");
    std::vector<int> list(std::begin(kTopPorts), std::end(kTopPorts));
    if (deep) {
        for (int p = 1; p <= 1024; ++p) list.push_back(p);
        for (int p : {1433, 1521, 1723, 1883, 1900, 2049, 2375, 2376, 3000, 3306, 3389, 4000, 4443, 5000, 5001, 5060,
                      5353, 5432, 5555, 5800, 5900, 5901, 6000, 6379, 6667, 7000, 7070, 7547, 8000, 8008, 8009, 8010,
                      8060, 8080, 8081, 8086, 8088, 8123, 8200, 8443, 8888, 8889, 9000, 9001, 9090, 9100, 9200, 9443,
                      10000, 11211, 27017, 32400, 37777, 49152, 49153, 50000, 62078})
            list.push_back(p);
        std::sort(list.begin(), list.end());
        list.erase(std::unique(list.begin(), list.end()), list.end());
    }
    if (depth >= 2) {                     // every port: Android's wireless debugging sits on a random high one
        list.clear();
        for (int p = 1; p <= 65535; ++p) list.push_back(p);
    }
    say("> TCP CONNECT x" + std::to_string(list.size()) + " " + ip);
    total_ = static_cast<int>(list.size());
    std::vector<Probe> ps;
    const uint32_t a = ip_u32(ip);
    for (int p : list) { Probe pr; pr.ip = a; pr.port = p; ps.push_back(pr); }
    int done = 0;
    std::vector<PortRes> open;
    int refused = 0;
    connect_batch(ps, 48, 800, [this] { return cancelled(); }, [&](const Probe& p) {
        ++done;
        probed_ = done;
        prog_ = 700 * done / static_cast<int>(ps.size());
        if (p.result == 0) ++refused;
        if (p.result == 1) {
            PortRes r;
            r.port = p.port;
            r.ms = p.ms;
            open.push_back(r);
            say("  OPEN " + std::to_string(p.port) + "/" + service_name(p.port));
            std::lock_guard<std::mutex> l(mu_);
            ports_ = open;
        }
    });
    if (cancelled()) return;
    if (open.empty()) say(refused ? "  host up, every port closed" : "  no answer: down or firewalled");

    set_stage("BANNER");
    say("> BANNER GRAB");
    for (size_t k = 0; k < open.size() && !cancelled(); ++k) {
        PortRes& r = open[k];
        prog_ = 700 + 300 * static_cast<int>(k) / static_cast<int>(open.size());
        if (kTls.count(r.port)) { r.banner = "TLS (encrypted)"; continue; }
        const int fd = tcp_open(a, r.port, 1200);
        if (fd < 0) continue;
        std::string got = read_some(fd, r.port == 22 || r.port == 21 || r.port == 25 ? 2000 : 900, 512);
        if (got.empty() && (r.port == 5555 || r.port >= 1024) && !port_doc(r.port)) {
            // a silent high port: is it ADB? (wireless debugging picks a random port)
            send_all(fd, adb_hello());
            const std::string a = read_some(fd, 1500, 64);
            if (a.size() >= 4 && (a.compare(0, 4, "STLS") == 0 || a.compare(0, 4, "AUTH") == 0 || a.compare(0, 4, "CNXN") == 0)) {
                r.svc = "ADB";
                r.risk = 3;
                r.banner = a.compare(0, 4, "STLS") == 0 ? "ADB wireless debugging (TLS)" : a.compare(0, 4, "AUTH") == 0 ? "ADB, asks for a key" : "ADB, OPEN WITHOUT A KEY";
                close(fd);
                say("  " + std::to_string(r.port) + " " + r.banner);
                std::lock_guard<std::mutex> l(mu_);
                ports_ = open;
                continue;
            }
            close(fd);
            const int fd2 = tcp_open(a32(ip), r.port, 1200);
            if (fd2 < 0) continue;
            got = read_some(fd2, 300, 512);
            if (got.empty()) send_all(fd2, "GET / HTTP/1.0\r\nHost: " + ip + "\r\nUser-Agent: ZeroNetMon\r\n\r\n");
            if (got.empty()) got = read_some(fd2, 1500, 8192);
            close(fd2);
            goto parsed;
        } else if (got.empty()) {
            if (r.port == 554) send_all(fd, "OPTIONS rtsp://" + ip + "/ RTSP/1.0\r\nCSeq: 1\r\n\r\n");
            else if (r.port != 53 && r.port != 445 && r.port != 139 && r.port != 135 && r.port != 3389)
                send_all(fd, "GET / HTTP/1.0\r\nHost: " + ip + "\r\nUser-Agent: ZeroNetMon\r\n\r\n");
            got = read_some(fd, 1500, 8192);
        }
        close(fd);
    parsed:
        if (got.rfind("HTTP/", 0) == 0 || got.rfind("RTSP/", 0) == 0) {
            r.http_status = clean(got.substr(got.find(' ') + 1), 30);
            const std::string lg = lower(got);
            auto header = [&](const char* h) {
                const size_t p = lg.find(std::string("\n") + h + ":");
                return p == std::string::npos ? std::string() : clean(got.substr(p + std::strlen(h) + 2), 40);
            };
            r.http_server = header("server");
            r.http_loc = header("location");
            const size_t t0 = lg.find("<title");
            if (t0 != std::string::npos) {
                const size_t s = lg.find('>', t0), e = lg.find("</title", t0);
                if (s != std::string::npos && e != std::string::npos && e > s) r.http_title = clean(got.substr(s + 1, e - s - 1), 40);
            }
            r.banner = got.rfind("RTSP/", 0) == 0 ? "RTSP " + r.http_status : "HTTP " + r.http_status;
        } else if (!got.empty()) {
            if (static_cast<unsigned char>(got[0]) == 0xFF && r.port == 23) r.banner = "telnet negotiation";
            else {
                r.banner = clean(got, 60);
                if (r.banner.empty()) r.banner = "binary reply (" + std::to_string(got.size()) + " bytes)";
            }
        }
        if (!r.banner.empty()) say("  " + std::to_string(r.port) + " " + clean(r.banner, 30));
        std::lock_guard<std::mutex> l(mu_);
        ports_ = open;
    }
    std::lock_guard<std::mutex> l(mu_);
    ports_ = open;
    log_.push_back("// PRTSCN " + std::to_string(open.size()) + " OPEN");
}

// ---------------------------------------------------------------- AIR SCAN
namespace {
// iw writes bytes it won't print as \xNN: put them back, so UTF-8 names survive
std::string iw_unescape(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 3 < s.size() && s[i + 1] == 'x' && std::isxdigit(static_cast<unsigned char>(s[i + 2])) &&
            std::isxdigit(static_cast<unsigned char>(s[i + 3]))) {
            o += static_cast<char>(std::strtol(s.substr(i + 2, 2).c_str(), nullptr, 16));
            i += 3;
        } else o += s[i];
    }
    return o;
}
// `iw dev X scan` output -> networks (what the kernel's own scan heard)
std::vector<Ap> parse_iw_scan(const std::string& out) {
    std::vector<Ap> v;
    Ap cur;
    bool have = false, privacy = false, rsn = false, wpa = false, in_rsn = false;
    std::string flags;
    auto flush = [&] {
        if (!have) return;
        std::string sec;
        if (wpa) sec += "WPA1 ";
        if (rsn) sec += flags.find("sae") != std::string::npos && flags.find("psk") == std::string::npos ? "WPA3 " :
                        flags.find("sae") != std::string::npos ? "WPA2 WPA3 " : "WPA2 ";
        if (!rsn && !wpa && privacy) sec = "WEP";
        if (flags.find("802.1x") != std::string::npos) sec += "802.1X";
        cur.security = trim(sec);
        wifi_security(cur.security, "", flags, cur);
        cur.hidden = cur.ssid.empty();
        cur.chan = chan_of(cur.freq);
        cur.vendor = mac_vendor(cur.bssid);
        cur.random_mac = mac_random(cur.bssid);
        cur.mode = "Infra";
        v.push_back(cur);
    };
    for (const auto& l0 : lines(out)) {
        const std::string l = trim(l0);
        if (l0.rfind("BSS ", 0) == 0) {
            flush();
            cur = Ap{};
            have = true; privacy = rsn = wpa = in_rsn = false; flags.clear();
            cur.bssid = lower(l.substr(4, 17));
            cur.inuse = l.find("associated") != std::string::npos;
        } else if (l.rfind("freq:", 0) == 0) cur.freq = static_cast<int>(std::atof(l.c_str() + 5));
        else if (l.rfind("signal:", 0) == 0) cur.signal = std::clamp(2 * (static_cast<int>(std::atof(l.c_str() + 7)) + 100), 0, 100);
        else if (l.rfind("SSID:", 0) == 0) cur.ssid = clean(iw_unescape(trim(l.substr(5))), 32);
        else if (l.rfind("capability:", 0) == 0) privacy = l.find("Privacy") != std::string::npos;
        else if (l.rfind("RSN:", 0) == 0) { rsn = true; in_rsn = true; }
        else if (l.rfind("WPA:", 0) == 0) { wpa = true; in_rsn = true; }
        else if (in_rsn && l.rfind("*", 0) == 0) {
            const std::string ll = lower(l);
            if (ll.find("ciphers") != std::string::npos || ll.find("cipher:") != std::string::npos) {
                if (ll.find("ccmp") != std::string::npos) flags += " pair_ccmp";
                if (ll.find("tkip") != std::string::npos) flags += " pair_tkip";
            }
            if (ll.find("authentication suites") != std::string::npos) {
                if (ll.find("psk") != std::string::npos) flags += " psk";
                if (ll.find("sae") != std::string::npos) flags += " sae";
                if (ll.find("802.1x") != std::string::npos || ll.find("ieee 802.1x") != std::string::npos) flags += " 802.1x";
                if (ll.find("owe") != std::string::npos) flags += " owe";
            }
        } else if (!l.empty() && l.back() == ':') in_rsn = false;
    }
    flush();
    return v;
}
}  // namespace

void Scanner::do_air(std::string iface) {
    set_stage("RESCAN");
    say("> AIR " + iface + " (passive list)");
    const std::vector<std::string> fields = {"-t", "-f", "IN-USE,SSID,BSSID,CHAN,FREQ,SIGNAL,SECURITY,WPA-FLAGS,RSN-FLAGS,MODE,RATE",
                                             "device", "wifi", "list", "ifname", iface, "--rescan"};
    std::atomic<bool> fin{false};
    std::thread ticker([&] {   // the scans are quiet while they run: show time passing
        for (int t = 0; !fin && t < 85; ++t) { prog_ = t * 10; usleep(100000); }
    });
    auto argv = fields;
    argv.insert(argv.begin(), "nmcli");
    argv.push_back("yes");
    RunOut r = run(argv, 20000);
    std::vector<Ap> out;
    for (const auto& l : lines(r.rc == 0 ? r.out : std::string())) {
        auto f = nm_split(l);
        if (f.size() < 11) continue;
        Ap a;
        a.inuse = f[0] == "*";
        a.ssid = f[1];
        a.hidden = a.ssid.empty();
        a.bssid = lower(f[2]);
        a.chan = std::atoi(f[3].c_str());
        a.freq = std::atoi(f[4].c_str());
        a.signal = std::atoi(f[5].c_str());
        a.security = f[6];
        wifi_security(f[6], f[7], f[8], a);
        a.mode = f[9];
        a.rate = f[10];
        a.vendor = mac_vendor(a.bssid);
        a.random_mac = mac_random(a.bssid);
        out.push_back(a);
    }
    if (out.empty()) {
        // NetworkManager doesn't scan with this radio (unmanaged, or left down by another tool):
        // the kernel's own scan, through sudo. The same scan, nothing is sent to the networks.
        say("  NetworkManager: no list");
        say("> KERNEL SCAN (iw)");
        set_stage("IW SCAN");
        run({"sudo", "-n", "ip", "link", "set", iface, "up"}, 4000);
        RunOut w = run({"sudo", "-n", "iw", "dev", iface, "scan"}, 20000);
        if (w.rc != 0 || w.out.empty()) {
            usleep(1500000);                                      // a radio just brought up can be busy for a moment
            w = run({"sudo", "-n", "iw", "dev", iface, "scan"}, 20000);
        }
        out = parse_iw_scan(w.out);
        if (out.empty() && w.rc != 0) {
            fin = true;
            ticker.join();
            fail(w.rc == 1 ? "Scan refused (needs sudo without a password)" : "This radio could not scan (busy or blocked)");
            return;
        }
    }
    fin = true;
    ticker.join();
    std::sort(out.begin(), out.end(), [](const Ap& x, const Ap& y) { return x.signal > y.signal; });
    int open = 0;
    for (const auto& a : out) if (a.risk >= 3) ++open;
    say("  " + std::to_string(out.size()) + " NETWORKS, " + std::to_string(open) + " UNSAFE");
    std::lock_guard<std::mutex> l(mu_);
    aps_ = out;
    log_.push_back("// AIRSCN COMPLETE");
}

// ---------------------------------------------------------------- BLUETOOTH
namespace {
// bluetoothctl colours its output: drop the escape sequences and the prompt
std::string unansi(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\x1b') { while (i < s.size() && !std::isalpha(static_cast<unsigned char>(s[i]))) ++i; continue; }
        if (s[i] == '\x01' || s[i] == '\x02' || s[i] == '\r') continue;
        o += s[i];
    }
    return o;
}
const char* bt_company(int id) {
    switch (id) {
        case 0x004C: return "Apple"; case 0x0006: return "Microsoft"; case 0x0075: return "Samsung";
        case 0x00E0: return "Google"; case 0x0059: return "Nordic Semi"; case 0x02E5: return "Espressif";
        case 0x0087: return "Garmin"; case 0x000F: return "Broadcom"; case 0x001D: return "Qualcomm";
        case 0x012D: return "Sony"; case 0x0499: return "Ruuvi"; case 0x0171: return "Amazon"; case 0x038F: return "Xiaomi";
        default: return "";
    }
}
const char* bt_major(uint32_t cls) {
    switch ((cls >> 8) & 0x1F) {
        case 1: return "COMPUTER"; case 2: return "PHONE"; case 3: return "NETWORK AP"; case 4: return "AUDIO/VIDEO";
        case 5: return "INPUT"; case 6: return "IMAGING"; case 7: return "WEARABLE"; case 8: return "TOY"; case 9: return "HEALTH";
        default: return "";
    }
}
int last_int(const std::string& v) {   // "-60", "0xffffffc4 (-60)"
    const size_t p = v.rfind('(');
    return std::atoi((p != std::string::npos ? v.substr(p + 1) : v).c_str());
}
}  // namespace

std::string wifi_ssid(const std::string& iface) {
    for (const auto& l0 : lines(run({"iw", "dev", iface, "link"}, 2000).out)) {
        const std::string l = trim(l0);
        if (l.rfind("SSID: ", 0) == 0) return clean(l.substr(6), 32);
    }
    return "";
}

std::vector<BtAdapter> list_bt() {
    std::vector<BtAdapter> out;
    for (const auto& n : dir("/sys/class/bluetooth")) {
        if (n.find(':') != std::string::npos) continue;
        BtAdapter a;
        a.hci = n;
        const std::string dev = real("/sys/class/bluetooth/" + n + "/device");
        a.bus = dev.find("/usb") != std::string::npos ? "USB" : "UART";
        a.driver = base(real("/sys/class/bluetooth/" + n + "/device/driver"));
        out.push_back(a);
    }
    return out;
}

void Scanner::bt_scan(int seconds) {
    { std::lock_guard<std::mutex> l(mu_); bts_.clear(); target_ = "BT"; }
    start(JobKind::BtScan, [this, seconds] { do_bt(seconds); });
}
std::vector<BtDev> Scanner::bts() const { std::lock_guard<std::mutex> l(mu_); return bts_; }

void Scanner::do_bt(int seconds) {
    set_stage("POWER");
    const auto ad = list_bt();
    if (ad.empty()) { fail("No Bluetooth controller"); return; }
    for (const auto& a : ad) say("  " + a.hci + " " + a.bus + (a.driver.empty() ? "" : " " + a.driver));
    const RunOut show = run({"bluetoothctl", "show"}, 4000);
    if (show.out.find("Powered: no") != std::string::npos) {
        say("> RADIO OFF: POWER ON");
        run({"bluetoothctl", "power", "on"}, 5000);
    }
    set_stage("DISCOVER");
    say("> BT DISCOVERY " + std::to_string(seconds) + "s");
    // Discovery runs in its own thread. A device's signal (RSSI) only exists while discovery
    // is on, so the details are read near its end, before it stops.
    RunOut scan;
    std::thread disc([&] { scan = run({"bluetoothctl", "--timeout", std::to_string(seconds), "scan", "on"}, (seconds + 8) * 1000); });
    const uint32_t t0 = now_ms();
    while (!cancelled() && static_cast<int>(now_ms() - t0) < (seconds - 4) * 1000) {
        prog_ = static_cast<int>((now_ms() - t0) * 600 / (seconds * 1000));
        usleep(100000);
    }
    set_stage("PROFILE");
    std::map<std::string, std::string> infos;
    {
        const RunOut dv = run({"bluetoothctl", "devices"}, 4000);
        std::vector<std::string> macs;
        for (const auto& l0 : lines(unansi(dv.out))) {
            const std::string l = trim(l0);
            if (l.rfind("Device ", 0) == 0 && l.size() >= 24) macs.push_back(l.substr(7, 17));
        }
        int k = 0;
        for (const auto& m : macs) {
            if (cancelled() || static_cast<int>(now_ms() - t0) > (seconds - 1) * 1000 || k >= 60) break;
            infos[m] = unansi(run({"bluetoothctl", "info", m}, 2000).out);
            prog_ = 600 + 300 * (++k) / std::max<int>(1, static_cast<int>(macs.size()));
        }
    }
    disc.join();
    if (scan.out.find("No default controller") != std::string::npos) { fail("Bluetooth is off or blocked"); return; }
    if (const size_t e = scan.out.find("Failed to start discovery"); e != std::string::npos) { fail(clean(scan.out.substr(e), 44)); return; }
    if (scan.rc < 0 && scan.out.empty()) { fail("bluetoothctl missing (sudo apt install bluez)"); return; }
    // what discovery heard now (the [NEW] / [CHG] events), with the signal it reported
    std::vector<std::string> seen;
    std::map<std::string, int> srssi;
    std::map<std::string, std::string> sname;
    for (const auto& l0 : lines(unansi(scan.out))) {
        const std::string l = trim(l0);
        const size_t p = l.find("Device ");
        if (p == std::string::npos || (l.find("[NEW]") == std::string::npos && l.find("[CHG]") == std::string::npos)) continue;
        const std::string mac = l.substr(p + 7, 17);
        if (mac.size() != 17 || mac[2] != ':') continue;
        if (std::find(seen.begin(), seen.end(), mac) == seen.end()) seen.push_back(mac);
        const std::string rest = l.size() > p + 25 ? trim(l.substr(p + 25)) : "";
        if (rest.rfind("RSSI:", 0) == 0) srssi[mac] = last_int(rest.substr(5));
        else if (l.find("[NEW]") != std::string::npos && !rest.empty()) sname[mac] = rest;
    }
    std::vector<BtDev> out;
    for (const auto& mac : seen) {
        BtDev d;
        d.addr = mac;
        d.seen_ms = now_ms();
        d.rssi = srssi.count(mac) ? srssi[mac] : 0;
        std::string dashed = mac;
        std::replace(dashed.begin(), dashed.end(), ':', '-');
        if (sname.count(mac) && sname[mac] != dashed) d.name = clean(sname[mac], 40);
        bool apple_findmy = false, want_val = false;
        int mkey = -1;
        for (const auto& l0 : lines(infos[mac])) {
            const std::string l = trim(l0);
            auto val = [&](const char* key) { return trim(l.substr(std::strlen(key))); };
            if (l.rfind("Device " + mac, 0) == 0) d.addr_type = l.find("(random)") != std::string::npos ? "random" : "public";
            else if (l.rfind("Name:", 0) == 0) d.name = clean(val("Name:"), 40);
            else if (l.rfind("Alias:", 0) == 0 && d.name.empty() && val("Alias:") != dashed) d.name = clean(val("Alias:"), 40);
            else if (l.rfind("Class:", 0) == 0) { d.cls = static_cast<uint32_t>(std::strtoul(val("Class:").c_str(), nullptr, 16)); d.classic = true; }
            else if (l.rfind("Icon:", 0) == 0) d.icon = val("Icon:");
            else if (l.rfind("Paired:", 0) == 0) d.paired = val("Paired:") == "yes";
            else if (l.rfind("Trusted:", 0) == 0) d.trusted = val("Trusted:") == "yes";
            else if (l.rfind("Connected:", 0) == 0) d.connected = val("Connected:") == "yes";
            else if (l.rfind("RSSI:", 0) == 0) d.rssi = last_int(val("RSSI:"));
            else if (l.rfind("TxPower:", 0) == 0) d.tx_power = last_int(val("TxPower:"));
            else if (l.rfind("UUID:", 0) == 0) {
                std::string u = val("UUID:");
                const std::string lu = lower(u);
                if (lu.find("0000feed") != std::string::npos || lu.find("0000feec") != std::string::npos) { d.tracker = true; d.note = "Tile tracker"; }
                if (lu.find("0000fd5a") != std::string::npos) { d.tracker = true; d.note = "Samsung SmartTag"; }
                if (lu.find("0000fe2c") != std::string::npos) u = "Google Fast Pair";
                const size_t pp = u.find(" (");
                if (pp != std::string::npos) u = u.substr(0, pp);
                if (d.services.size() < 12) d.services.push_back(clean(u, 26));
            } else if (l.find("ManufacturerData") != std::string::npos && l.find("Key:") != std::string::npos) {
                mkey = static_cast<int>(std::strtol(l.substr(l.find("Key:") + 4).c_str(), nullptr, 16));
                if (const char* m = bt_company(mkey); *m) d.maker = m;
                want_val = true;
            } else if (want_val && mkey == 0x004C && l.find("Value") == std::string::npos) {
                unsigned b0 = 0;   // the first byte of Apple's data says what kind of broadcast it is (0x12: Find My)
                if (std::sscanf(l.c_str(), "%2x", &b0) == 1) { if (b0 == 0x12) apple_findmy = true; want_val = false; }
            }
        }
        if (d.addr_type.empty()) {
            unsigned a0 = 0;
            std::sscanf(mac.c_str(), "%x", &a0);
            d.addr_type = (a0 & 0xC0) == 0xC0 || (a0 & 0xC0) == 0x40 ? "random" : "public";
        }
        d.rand_addr = d.addr_type == "random";
        d.le = !d.classic || d.rand_addr;
        if (d.maker.empty() && !d.rand_addr) d.maker = mac_vendor(lower(mac));
        if (apple_findmy) { d.tracker = true; d.note = "Apple Find My (AirTag or lost device)"; }
        d.kind = d.tracker ? "TRACKER" : !d.icon.empty() ? up_copy(d.icon) : bt_major(d.cls);
        if (d.kind.empty()) d.kind = d.maker == "Apple" ? "APPLE DEVICE" : d.le ? "LE DEVICE" : "CLASSIC";
        if (d.note.empty())
            d.note = d.connected ? "Connected to this Zero." : d.paired ? "Paired with this Zero." :
                     d.classic ? "Discoverable: its name is visible to anyone nearby." :
                     d.rand_addr ? "Private address: changes, hard to track." : "Fixed address: can be recognised again.";
        out.push_back(d);
    }
    std::sort(out.begin(), out.end(), [](const BtDev& a, const BtDev& b) {
        const int ra = a.rssi ? a.rssi : -200, rb = b.rssi ? b.rssi : -200;
        return ra > rb;
    });
    int trackers = 0;
    for (const auto& d : out) {
        trackers += d.tracker;
        if (out.size() <= 12 || d.rssi > -75) say(std::string("  + ") + (d.name.empty() ? d.addr : d.name) + (d.rssi ? " " + std::to_string(d.rssi) + "dBm" : ""));
    }
    std::lock_guard<std::mutex> lk(mu_);
    bts_ = out;
    log_.push_back("// BTSCN " + std::to_string(out.size()) + " DEVICES" + (trackers ? ", " + std::to_string(trackers) + " TRACKER" : ""));
}

// ================================================================ demo data (made up)

bool demo_mode() {
    static const bool on = [] { const char* v = std::getenv("ZNM_DEMO"); return v && *v && *v != '0'; }();
    return on;
}
std::vector<Iface> demo_ifaces() {
    Iface e; e.name = "eth0"; e.usb = true; e.usb_path = "1-1.1"; e.driver = "r8152"; e.mac = "2c:cf:67:4e:0a:01";
    e.up = e.carrier = true; e.speed = 100; e.duplex = "full"; e.mtu = 1500; e.ip = "10.77.0.23"; e.prefix = 24;
    e.rx = 48211234; e.tx = 9120331;
    Iface w; w.name = "wlan0"; w.wireless = true; w.driver = "brcmfmac"; w.mac = "2c:cf:67:4e:0a:02";
    w.up = true; w.mtu = 1500; w.ip = "10.77.0.24"; w.prefix = 24; w.rx = 812334120; w.tx = 61022871;
    Iface d; d.name = "wlan1"; d.wireless = true; d.usb = true; d.usb_path = "1-1.2"; d.driver = "rtw89_8851bu";
    d.mac = "f0:40:af:13:37:00"; d.up = true; d.mtu = 1500;
    return {e, w, d};
}
std::vector<UsbDev> demo_usb() {
    UsbDev hub; hub.path = "1-1"; hub.depth = 0; hub.hub = true; hub.cls = "Hub"; hub.vid = "05e3"; hub.pid = "0610";
    UsbDev eth; eth.path = "1-1.1"; eth.depth = 1; eth.port = 1; eth.vid = "0bda"; eth.pid = "8152"; eth.cls = "Ethernet";
    eth.eth = true; eth.netdevs = {"eth0"}; eth.drivers = {"r8152"}; eth.speed = "480"; eth.version = "2.10";
    UsbDev w; w.path = "1-1.2"; w.depth = 1; w.port = 2; w.vid = "0bda"; w.pid = "b851"; w.maker = "Realtek";
    w.product = "802.11ax WLAN Adapter"; w.cls = "Wi-Fi adapter"; w.wifi = true; w.bt = true; w.netdevs = {"wlan1"};
    w.drivers = {"btusb", "rtw89_8851bu_git"}; w.classes = {"Bluetooth", "Vendor"}; w.speed = "480"; w.version = "2.00"; w.max_ma = 500;
    UsbDev k; k.path = "1-1.3"; k.depth = 1; k.port = 3; k.vid = "1a2c"; k.pid = "4c5e"; k.maker = "Generic";
    k.product = "USB Keyboard"; k.cls = "Keyboard"; k.hid_kbd = true; k.drivers = {"usbhid"}; k.classes = {"HID keyboard"};
    k.speed = "1.5"; k.version = "1.10"; k.max_ma = 98;
    return {hub, eth, w, k};
}

void Scanner::demo(JobKind k, const std::string& tgt) {
    {
        std::lock_guard<std::mutex> l(mu_);
        target_ = tgt;
        if (k == JobKind::NetScan) net_ = NetInfo{};
        if (k == JobKind::SubScan) hosts_.clear();
        if (k == JobKind::PortScan) ports_.clear();
        if (k == JobKind::AirScan) aps_.clear();
        if (k == JobKind::BtScan) bts_.clear();
    }
    start(k, [this, k] {
        auto wait = [this](int ms) { for (int i = 0; i < ms / 20 && !cancelled(); ++i) usleep(20000); };
        if (k == JobKind::NetScan) {
            NetInfo n;
            n.iface = "wlan0"; n.ip = "10.77.0.24"; n.prefix = 24; n.mask = "255.255.255.0"; n.mac = "2c:cf:67:4e:0a:02";
            n.gw = "10.77.0.1"; n.dns = {"10.77.0.1", "1.1.1.1"}; n.wifi = true; n.ssid = "NEON-LAB"; n.bssid = "a4:2b:b0:77:00:01";
            n.bssid_vendor = "TP-Link"; n.freq = 2437; n.chan = 6; n.band = "2.4 GHz"; n.signal = -48; n.quality = 82; n.bitrate = 72;
            n.security = "WPA3-SAE CCMP/AES"; n.sec_note = "WPA3: resists password guessing.";
            const char* st[] = {"LINK", "RADIO", "GATEWAY", "DNS", "UPLINK", "PORTAL"};
            const char* lg[][2] = {{"> LINK wlan0", "  ADDR 10.77.0.24/24"}, {"> RADIO", "  SSID NEON-LAB  CH 6"}, {"> PING GW 10.77.0.1", "  RTT  3 ms"},
                                   {"> RESOLVE", "  DNS  18 ms"}, {"> UPLINK 1.1.1.1:443", "  WAN  24 ms"}, {"> PORTAL CHECK", "  NET  ONLINE"}};
            for (int i = 0; i < 6 && !cancelled(); ++i) {
                set_stage(st[i]); say(lg[i][0]); prog_ = i * 150; wait(450); say(lg[i][1]);
            }
            n.gw_mac = "a4:2b:b0:77:00:01"; n.gw_vendor = "TP-Link"; n.gw_ms = 3; n.dns_ms = 18; n.wan_ms = 24; n.portal = "ONLINE";
            std::lock_guard<std::mutex> l(mu_); net_ = n; log_.push_back("// NETSCN COMPLETE");
        } else if (k == JobKind::SubScan) {
            struct D { const char* ip; const char* mac; const char* vendor; const char* name; double rtt; std::vector<int> ports; bool gw; };
            const D ds[] = {
                {"10.77.0.1", "a4:2b:b0:77:00:01", "TP-Link", "neon-router", 3, {53, 80, 443}, true},
                {"10.77.0.8", "b8:27:eb:10:20:30", "Raspberry Pi", "pi-hole", 5, {22, 53, 80}, false},
                {"10.77.0.12", "24:0a:c4:aa:bb:01", "Espressif", "lamp-esp32", 21, {80}, false},
                {"10.77.0.17", "3c:22:fb:01:02:03", "Apple", "lab-ipad", 34, {62078}, false},
                {"10.77.0.31", "00:11:32:9a:8b:7c", "Synology", "vault-nas", 4, {22, 139, 445, 5000}, false},
                {"10.77.0.42", "9c:8e:99:42:42:42", "HP", "print-hub", 9, {80, 631, 9100}, false},
                {"10.77.0.55", "c0:56:e3:55:66:77", "Hikvision", "cam-door", 12, {80, 554}, false},
                {"10.77.0.66", "7a:11:22:33:44:55", "", "Sam\u2019s iPhone", 48, {62078}, false},
                {"10.77.0.71", "3c:22:fb:71:71:71", "Apple", "\u0410\u043b\u0438\u0441\u0430-MacBook", 15, {22}, false},
                {"10.77.0.90", "d8:3a:dd:90:90:90", "Raspberry Pi", "deck-pi", 6, {22}, false},
            };
            Host self; self.ip = "10.77.0.24"; self.mac = "2c:cf:67:4e:0a:02"; self.self = true; self.how = "self"; self.rtt = 0;
            self.vendor = "CardputerZero"; self.guess = "THIS ZERO"; self.seen_ms = now_ms();
            { std::lock_guard<std::mutex> l(mu_); hosts_ = {self}; }
            set_stage("ICMP SWEEP"); say("> RANGE 10.77.0.0/24"); say("> ICMP SWEEP");
            total_ = 253;
            int i = 0;
            for (const D& d : ds) {
                if (cancelled()) return;
                wait(520);
                Host h; h.ip = d.ip; h.mac = d.mac; h.vendor = d.vendor; h.name = d.name; h.rtt = d.rtt; h.ports = d.ports; h.gw = d.gw;
                h.how = "icmp"; h.random_mac = mac_random(h.mac); h.seen_ms = now_ms(); h.guess = guess_type(h);
                say(std::string("  + ") + d.ip + (d.gw ? "  [GATEWAY]" : ""));
                ++i; prog_ = i * 100; probed_ = i * 28;
                if (i == 4) set_stage("ARP");
                if (i == 7) set_stage("NAMES");
                std::lock_guard<std::mutex> l(mu_); hosts_.push_back(h);
            }
            set_stage("FINGERPRINT"); say("> FINGERPRINT"); wait(600);
            std::lock_guard<std::mutex> l(mu_);
            std::sort(hosts_.begin(), hosts_.end(), [](const Host& a, const Host& b) { return ip_u32(a.ip) < ip_u32(b.ip); });
            log_.push_back("// SUBSCN 10 NODES");
        } else if (k == JobKind::PortScan) {
            struct P { int port; const char* banner; const char* server; const char* title; };
            const P ps[] = {{22, "SSH-2.0-OpenSSH_9.6", "", ""}, {23, "telnet negotiation", "", ""}, {80, "HTTP 200 OK", "lighttpd/1.4", "NEON-LAB Router"},
                            {139, "", "", ""}, {445, "", "", ""}, {5000, "HTTP 200 OK", "nginx", "Vault NAS - Sign in"}};
            set_stage("SYN"); say("> TCP CONNECT x71 " + target());
            total_ = 71;
            std::vector<PortRes> open;
            for (int i = 0; i < 71 && !cancelled(); ++i) {
                wait(35); probed_ = i + 1; prog_ = 700 * (i + 1) / 71;
                if (i % 12 == 5 && open.size() < 6) {
                    const P& p = ps[open.size()];
                    PortRes r; r.port = p.port; r.ms = 4 + i % 7;
                    open.push_back(r);
                    say("  OPEN " + std::to_string(p.port) + "/" + service_name(p.port));
                    std::lock_guard<std::mutex> l(mu_); ports_ = open;
                }
            }
            set_stage("BANNER"); say("> BANNER GRAB");
            for (size_t i = 0; i < open.size() && !cancelled(); ++i) {
                wait(250); prog_ = 700 + 300 * static_cast<int>(i) / static_cast<int>(open.size());
                open[i].banner = ps[i].banner; open[i].http_server = ps[i].server; open[i].http_title = ps[i].title;
                if (!open[i].http_server.empty()) open[i].http_status = "200 OK";
                if (*ps[i].banner) say("  " + std::to_string(ps[i].port) + " " + ps[i].banner);
                std::lock_guard<std::mutex> l(mu_); ports_ = open;
            }
            std::lock_guard<std::mutex> l(mu_); log_.push_back("// PRTSCN 6 OPEN");
        } else if (k == JobKind::AirScan) {
            set_stage("RESCAN"); say("> AIR wlan0 (passive list)");
            for (int t = 0; t < 40 && !cancelled(); ++t) { prog_ = t * 22; usleep(60000); }
            struct A { const char* ssid; const char* bssid; int ch; int sig; const char* sec; const char* rsn; bool inuse; };
            const A as[] = {{"NEON-LAB", "a4:2b:b0:77:00:01", 6, 82, "WPA3", "pair_ccmp group_ccmp sae", true},
                            {"NEON-LAB-IOT", "a6:2b:b0:77:00:02", 6, 80, "WPA2", "pair_ccmp group_ccmp psk", false},
                            {"NEON-LAB", "a4:2b:b0:77:00:05", 36, 74, "WPA3", "pair_ccmp group_ccmp sae", false},
                            {"NEON-LAB", "a4:2b:b0:77:01:01", 11, 46, "WPA3", "pair_ccmp group_ccmp sae", false},
                            {"GRID-7", "50:c7:bf:11:22:34", 44, 49, "WPA2 WPA3", "pair_ccmp group_ccmp psk sae", false},
                            {"GRID-7", "50:c7:bf:11:22:33", 1, 64, "WPA2 WPA3", "pair_ccmp group_ccmp psk sae", false},
                            {"CAFE-FREE", "04:d4:c4:44:55:66", 11, 58, "", "", false},
                            {"\u5496\u5561\u9928-\u8a2a\u5ba2", "28:6c:07:12:12:12", 11, 52, "WPA2", "pair_ccmp group_ccmp psk", false},
                            {"", "8c:aa:b5:00:00:01", 3, 41, "WPA2", "pair_ccmp group_ccmp psk", false},
                            {"OLD-ROUTER", "1c:7e:e5:99:88:77", 9, 37, "WEP", "", false},
                            {"OFFICE-ENT", "f0:9f:c2:12:34:56", 1, 33, "WPA2 802.1X", "pair_ccmp group_ccmp 802.1X", false}};
            std::vector<Ap> out;
            for (const A& a0 : as) {
                Ap a; a.ssid = a0.ssid; a.hidden = a.ssid.empty(); a.bssid = a0.bssid; a.chan = a0.ch; a.freq = a0.ch > 14 ? 5000 + 5 * a0.ch : 2407 + 5 * a0.ch;
                a.signal = a0.sig; a.security = a0.sec; a.inuse = a0.inuse; a.rate = "130 Mbit/s"; a.mode = "Infra";
                wifi_security(a0.sec, "", a0.rsn, a); a.vendor = mac_vendor(a.bssid); a.random_mac = mac_random(a.bssid);
                out.push_back(a);
            }
            std::stable_sort(out.begin(), out.end(), [](const Ap& x, const Ap& y) { return x.signal > y.signal; });
            say("  7 NETWORKS, 2 UNSAFE");
            std::lock_guard<std::mutex> l(mu_); aps_ = out; log_.push_back("// AIRSCN COMPLETE");
        } else if (k == JobKind::BtScan) {
            set_stage("DISCOVER"); say("> BT DISCOVERY 12s"); say("  hci0 UART hci_uart_bcm"); say("  hci1 USB btusb");
            struct B { const char* addr; const char* name; const char* type; const char* kind; const char* maker; int rssi; bool classic, paired, tracker; const char* note; std::vector<std::string> sv; };
            const std::vector<B> bs = {
                {"F4:0F:24:11:22:33", "Lab Buds Pro", "public", "AUDIO HEADSET", "Apple", -52, true, true, false, "Paired with this Zero.", {"Audio Sink", "A/V Remote Control", "Handsfree"}},
                {"4A:7B:9C:01:02:03", "", "random", "TRACKER", "Apple", -61, false, false, true, "Apple Find My (AirTag or lost device)", {}},
                {"C8:2B:96:AA:00:11", "esp32-sensor", "public", "LE DEVICE", "Espressif", -67, false, false, false, "Fixed address: can be recognised again.", {"Environmental Sensing", "Battery Service"}},
                {"5E:44:21:90:10:20", "Galaxy Watch", "random", "WEARABLE", "Samsung", -70, false, false, false, "Private address: changes, hard to track.", {"Heart Rate", "Battery Service"}},
                {"00:1A:7D:DA:71:13", "DESK-PC", "public", "COMPUTER", "", -74, true, false, false, "Discoverable: its name is visible to anyone nearby.", {"Audio Source", "OBEX Object Push"}},
                {"D0:03:4B:55:66:77", "Logi K380", "public", "INPUT KEYBOARD", "", -80, true, false, false, "Discoverable: its name is visible to anyone nearby.", {"Human Interface Device"}},
            };
            std::vector<BtDev> out;
            for (size_t i = 0; i < bs.size() && !cancelled(); ++i) {
                wait(900); prog_ = static_cast<int>(i + 1) * 130;
                BtDev d; d.addr = bs[i].addr; d.name = bs[i].name; d.addr_type = bs[i].type; d.kind = bs[i].kind; d.maker = bs[i].maker;
                d.rssi = bs[i].rssi; d.classic = bs[i].classic; d.le = !d.classic; d.paired = bs[i].paired; d.tracker = bs[i].tracker;
                d.rand_addr = d.addr_type == "random"; d.note = bs[i].note; d.services = bs[i].sv; d.seen_ms = now_ms();
                out.push_back(d);
                say(std::string("  + ") + (d.name.empty() ? d.addr : d.name) + " " + std::to_string(d.rssi) + "dBm");
                std::lock_guard<std::mutex> l(mu_); bts_ = out;
            }
            set_stage("PROFILE"); wait(500);
            std::lock_guard<std::mutex> l(mu_); log_.push_back("// BTSCN 6 DEVICES, 1 TRACKER");
        }
    });
}

}  // namespace znm
