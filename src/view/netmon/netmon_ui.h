// Zero Net Mon: the whole app's screens (320x170, keys only).
//
// Colour has a job: RED = a link or an input (a cable, a radio, a plugged-in device, a PC),
// BLUE = reconnaissance (looking: every scan and what it found), YELLOW = neutral interface
// (selection, frames, hints, numbers).
//
// Everything is drawn by hand each frame on one full-screen object, so the animations (boot
// glitch, scanline, radar, segmented bars) are free to move anything.
#pragma once

#include "lvgl.h"
#include "net/scan.h"
#include "net/wifiscan.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace velvet { class Sound; enum class Sfx; }

namespace znm {

class NetMonUI {
public:
    using QuitFn = void (*)(void* user);
    NetMonUI(QuitFn quit, void* quit_user, lv_display_t* display);
    ~NetMonUI();
    void build();
    bool handle_key(uint32_t key, bool long_pressed);
    void handle_key_release(uint32_t key);
    void mod_tap(int which) { (void)which; }
    void start_autoshot(const std::string& dir);

    enum class Scr { Boot, Home, Hw, Run, Result, Detail, Live, Usb, UsbDetail, Keyb, About, Mon, MonDetail };
    enum class Fn { NetScn, SubScn, PrtScn, PrtAnl, AirScn, MonScn, BtScn, BtLong, Live, UsbScn, Keyb, PcLink, MonMode, Count };
    enum Hw { HwEth, HwWlan, HwBt, HwUsbA, HwUsbC, HwCount };

private:
    struct HwState {
        bool present{false}, live{false};
        std::string iface;          // the network device it drives, "" none
        std::string line1, line2, line3, line4;   // the tile's status lines
        int devices{0};
    };

    void draw(lv_layer_t* layer);
    void draw_top(lv_layer_t* l, const std::string& crumb);
    void draw_hints(lv_layer_t* l, const std::vector<std::pair<const char*, const char*>>& items);
    void draw_boot(lv_layer_t* l);
    void draw_home(lv_layer_t* l);
    void draw_hw(lv_layer_t* l);
    void draw_run(lv_layer_t* l);
    void draw_result(lv_layer_t* l);
    void draw_detail(lv_layer_t* l);
    void draw_live(lv_layer_t* l);
    void draw_usb(lv_layer_t* l);
    void draw_usb_detail(lv_layer_t* l);
    void draw_keyb(lv_layer_t* l);
    void draw_about(lv_layer_t* l);
    void draw_mon(lv_layer_t* l);
    void draw_mon_detail(lv_layer_t* l);
    void draw_toast(lv_layer_t* l);
    void draw_fx(lv_layer_t* l);

    void go(Scr s);
    void sfx(velvet::Sfx s);
    void toast(const std::string& t, uint32_t ms = 2200);
    void refresh_hw();
    bool find_if(const std::string& name, Iface& out);
    std::vector<Fn> functions() const;
    std::vector<UsbDev> port_devices(int hw) const;
    void run_fn(Fn f);
    void tick();
    static void tick_cb(lv_timer_t* t);
    void save_screen(const std::string& path);
    static void shot_cb(lv_timer_t* t);

    QuitFn quit_;
    void* quit_user_;
    lv_display_t* display_;
    lv_obj_t* root_{};
    lv_obj_t* canvas_{};
    lv_timer_t* timer_{};
    std::unique_ptr<velvet::Sound> snd_;
    Scanner scan_;

    Scr scr_{Scr::Boot};
    uint32_t scr_since_{0};         // when the screen opened (for entry animations)
    uint32_t t_{0};                 // now, ms
    uint32_t glitch_until_{0};      // a short glitch burst on the whole screen
    bool fx_on_{true};              // visual FX (glitch, chromatic split, scanline); toggled on INFO with F
    bool marquee_on_{false};        // a long name on the selected row is scrolling this frame
    std::string marq(const std::string& s, int n, bool sel);
    uint32_t last_key_{0};          // for the idle frame rate
    uint32_t last_draw_{0};
    int hw_sel_{HwWlan};
    int home_top_{0};               // the first of the three tiles on screen
    float home_scroll_{0};          // where the row is drawn (eases toward home_top_)
    std::string ssid_;
    uint32_t ssid_polled_{0};
    int fn_sel_{0};
    int list_sel_{0}, list_top_{0};
    int detail_page_{0};
    // AIRSCN details of a name with several access points: 0 = the network, 1 = its access
    // points listed (ap_sub_ picked, ap_top_ first shown), 2 = one access point
    int ap_view_{0}, ap_sub_{0}, ap_top_{0};
    bool ap_key(uint32_t key);
    bool hold_esc_{false};
    uint32_t hold_since_{0};

    HwState hw_[HwCount];
    std::vector<Iface> ifaces_;
    std::vector<UsbDev> usb_;
    std::vector<BtAdapter> bts_hw_;
    std::vector<std::string> known_usb_;   // paths already seen (for "dongle detected")
    Gadget gadget_;
    bool host_was_{false};
    int usb_a_port_{-1}, usb_c_port_{-1};  // hub port numbers from the config, -1 unknown
    uint32_t hw_polled_{0};

    std::string cur_if_;            // the interface the Net Mon functions act on
    std::string target_ip_;         // PRTSCN's target
    Fn last_fn_{Fn::NetScn};
    JobKind shown_kind_{JobKind::None};
    bool done_handled_{true};
    uint32_t done_at_{0};
    size_t heard_hosts_{0}, heard_ports_{0};
    uint32_t last_tick_sfx_{0};

    // LIVE
    struct Sample { uint64_t rx, tx; uint32_t ms; };
    std::vector<Sample> live_;
    std::vector<float> rx_rate_, tx_rate_;
    std::vector<Conn> conns_;
    uint32_t live_polled_{0};

    // MONSCN: a USB adapter in monitor mode (listens only)
    std::unique_ptr<velvet::WifiScan> mon_;
    velvet::WsState mon_st_;
    uint32_t mon_gen_{0};
    bool mon_rec_{false};          // R: packet recording to ~/Captures (what the user asked for)
    // MONSCN without a USB adapter: the built-in chip's listening firmware (N switches it)
    bool mon_has_chip_{false}, mon_nexmon_on_{false}, mon_nexmon_running_{false};
    uint32_t mon_nexmon_polled_{0};
    std::string mon_nexmon_msg_;
    void mon_nexmon_refresh();
    void mon_apply_channel();
    // L in MONSCN (built-in chip): pick the network to listen to
    bool mon_pick_{false};
    std::vector<velvet::WsPick> mon_picks_;
    int mon_pick_sel_{0};
    void draw_mon_pick(lv_layer_t* l);
    int mon_ch_{0};                  // MONSCN: listen on this channel only (0 = hop / the chip's own)
    std::string mon_ch_typed_;       // digits being typed
    uint32_t mon_ch_typed_at_{0};
    const char* mon_mode_word() const;

    // KEYB
    std::string keyb_echo_;
    std::string keyb_msg_;

    std::string toast_;
    uint32_t toast_until_{0};

    // scripted screenshots (PC testing)
    struct Step { const char* shot; uint32_t wait_ms; std::function<void()> act; };
    std::string shot_dir_;
    std::vector<Step> script_;
    size_t shot_step_{0};
    uint32_t shot_at_{0};
    lv_timer_t* shot_timer_{};
};

}  // namespace znm
