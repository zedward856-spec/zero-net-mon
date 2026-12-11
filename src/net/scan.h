// Zero Net Mon: what the hardware is, and the scans. No LVGL here.
//
// Everything is read-only towards the network it looks at, and only ever aimed at the network
// the CardputerZero is itself on:
//   - addresses outside private ranges (10/8, 172.16/12, 192.168/16, 100.64/10, 169.254/16)
//     are refused, and a subnet bigger than /24 is cut to the /24 around this device
//   - a host sweep sends one ping, then at most two TCP connection attempts per address, at most
//     48 at a time; a port scan opens plain TCP connections (no raw packets, no root), at most
//     48 at a time, and reads what the service says first (or asks an HTTP server for its head)
//   - the Wi-Fi scan asks NetworkManager for the list every Wi-Fi device hears anyway: the radio
//     stays in its normal mode, nothing is sent to the networks
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace znm {

// ---------------------------------------------------------------- hardware

struct Iface {
    std::string name;          // wlan0, eth0, wlan1, enx...
    bool wireless{false};
    bool usb{false};           // sits on the USB hub (the Ethernet chip, or a dongle)
    std::string usb_path;      // "1-1.3" when usb
    std::string driver;        // brcmfmac, sr9800, rtw89_8851bu ...
    std::string mac;
    bool up{false}, carrier{false};
    int speed{-1};             // Mbit/s, -1 unknown
    std::string duplex;
    int mtu{0};
    std::string ip;            // first IPv4, "" none
    int prefix{0};
    std::vector<std::string> ip6;
    uint64_t rx{0}, tx{0}, rx_err{0}, tx_err{0}, rx_drop{0}, tx_drop{0}, coll{0};
};
std::vector<Iface> list_ifaces();
bool read_iface(const std::string& name, Iface& out);

struct UsbDev {
    std::string path;          // sysfs name: "1-1.2"
    int port{0};               // the hub port it hangs off (last number of the path)
    int depth{0};              // 0 = the hub itself
    std::string vid, pid, maker, product, serial, speed, version;
    int max_ma{0};
    std::string cls;           // "Hub", "HID keyboard", "Wi-Fi", "Ethernet", "Storage", ...
    std::vector<std::string> classes;   // every interface's class, readable
    std::vector<std::string> drivers;
    std::vector<std::string> netdevs;   // wlan1, eth1 ...
    bool hub{false}, hid_kbd{false}, hid_mouse{false}, wifi{false}, eth{false}, storage{false}, bt{false};
};
std::vector<UsbDev> list_usb();

// The right USB-C: the CM0's own device port. A PC on it shows as "configured".
struct Gadget {
    std::string udc;           // "" = this board has no device port
    std::string state;         // not attached / attached / powered / configured / suspended
    bool pc() const { return state == "configured" || state == "suspended"; }
    bool hid_ready{false};     // /dev/hidg0 is there and writable
};
Gadget gadget_state();
// The keyboard function on the device port (zero-net-mon-hid through sudo). on=false removes it.
std::string hid_gadget(bool on);                     // "" ok, else why not
bool hid_send(uint8_t mods, uint8_t usage);          // one key press + release on /dev/hidg0
bool hid_type(uint32_t key);                         // an LVGL key / character, typed into the PC

// ---------------------------------------------------------------- results

struct NetInfo {
    std::string iface, ip, gw, gw_mac, gw_vendor, mac, mask;
    int prefix{0};
    std::vector<std::string> dns, ip6;
    // Wi-Fi
    bool wifi{false};
    std::string ssid, bssid, bssid_vendor, security, sec_note, band;
    int freq{0}, chan{0}, signal{0}, quality{0};
    double bitrate{0};
    // reachability
    double gw_ms{-1}, wan_ms{-1}, dns_ms{-1};
    std::string portal;        // ONLINE / PORTAL / NO INTERNET / NO DNS
    std::string portal_host;   // where a captive portal redirects
    std::string public_v6;
};

struct Host {
    std::string ip, mac, vendor, name, how, guess;
    double rtt{-1};
    bool self{false}, gw{false}, random_mac{false};
    std::vector<int> ports;    // the quick look's open ports
    uint32_t seen_ms{0};       // when it was found (for the radar blip)
};

struct PortRes {
    int port{0};
    double ms{0};
    std::string banner;        // first line the service said, printable
    std::string http_status, http_server, http_title, http_loc;
    std::string svc;           // what the service turned out to be when the port number says otherwise ("ADB")
    int risk{-1};              // set with svc
};

struct Ap {
    std::string ssid, bssid, vendor, security, auth, cipher, note, rate, mode;
    int chan{0}, freq{0}, signal{0};
    int risk{0};               // 0 strong .. 3 none
    bool inuse{false}, hidden{false}, random_mac{false};
};

struct BtDev {
    std::string addr, name, addr_type, kind, icon, maker, note;
    std::vector<std::string> services;
    int rssi{0}, tx_power{-999};
    uint32_t cls{0};
    bool classic{false}, le{false}, paired{false}, connected{false}, trusted{false}, tracker{false}, rand_addr{false};
    uint32_t seen_ms{0};
};
struct BtAdapter { std::string hci, bus, driver; };
std::vector<BtAdapter> list_bt();
std::string wifi_ssid(const std::string& iface);   // the network wlan is joined to, "" none   // hci0 (built-in), hci1 (a dongle) ...

struct LiveSample { uint64_t rx{0}, tx{0}; uint32_t ms{0}; };
struct Conn { std::string proto, local, remote, state; int rport{0}; };
std::vector<Conn> list_conns();   // this device's own TCP/UDP sockets (/proc/net)

// What a port usually is.
struct PortDoc { int port; const char* name; const char* what; int risk; const char* note; };
const PortDoc* port_doc(int port);
std::string service_name(int port);
const char* risk_word(int risk);  // LOW / MED / HIGH / CRIT

// Maker from the first three bytes of a MAC (a small built-in list), "" unknown.
std::string mac_vendor(const std::string& mac);
bool mac_random(const std::string& mac);   // locally administered: a phone's private address
bool is_private(const std::string& ip);

// ---------------------------------------------------------------- jobs

enum class JobKind { None, NetScan, SubScan, PortScan, AirScan, BtScan };

// One scan at a time, in a thread of its own; the screen reads a copy each frame.
class Scanner {
public:
    Scanner();
    ~Scanner();
    bool busy() const { return busy_.load(); }
    JobKind kind() const { return kind_; }
    void cancel() { cancel_ = true; }
    int progress() const { return prog_.load(); }   // 0..1000

    void net_scan(const std::string& iface);
    void sub_scan(const std::string& iface);
    void port_scan(const std::string& ip, int depth);   // 0 top ports, 1 deep (1-1024 + extras), 2 all 65535
    void air_scan(const std::string& iface);
    void bt_scan(int seconds);
    // ZNM_DEMO: made-up results (store screenshots, videos): no packet leaves the device
    void demo(JobKind k, const std::string& target);

    // copies, safe from the UI thread
    std::vector<std::string> log() const;
    std::string stage() const;
    std::string error() const;
    NetInfo net() const;
    std::vector<Host> hosts() const;
    std::vector<PortRes> ports() const;
    std::vector<Ap> aps() const;
    std::vector<BtDev> bts() const;
    std::string target() const;
    int probed() const { return probed_.load(); }
    int total() const { return total_.load(); }

private:
    void start(JobKind k, std::function<void()> fn);
    void say(const std::string& line);
    void set_stage(const std::string& s);
    void fail(const std::string& e);
    void do_net(std::string iface);
    void do_sub(std::string iface);
    void do_ports(std::string ip, int depth);
    void do_air(std::string iface);
    void do_bt(int seconds);
    bool cancelled() const { return cancel_.load(); }

    mutable std::mutex mu_;
    std::thread th_;
    std::atomic<bool> busy_{false}, cancel_{false};
    std::atomic<int> prog_{0}, probed_{0}, total_{0};
    JobKind kind_{JobKind::None};
    std::vector<std::string> log_;
    std::string stage_, error_, target_;
    NetInfo net_;
    std::vector<Host> hosts_;
    std::vector<PortRes> ports_;
    std::vector<Ap> aps_;
    std::vector<BtDev> bts_;
};

uint32_t now_ms();

// ZNM_DEMO=1: the whole app runs on made-up hardware and results (for screenshots/videos)
bool demo_mode();
std::vector<Iface> demo_ifaces();
std::vector<UsbDev> demo_usb();

}  // namespace znm
