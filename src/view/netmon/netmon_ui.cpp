// Zero Net Mon in its own look: near-black, hard chamfered frames, one bitmap font family,
// RED for links and inputs, BLUE for recon, YELLOW for the interface itself.
#include "netmon_ui.h"

#include "../velvet/keys.h"
#include "../velvet/sound.h"

#include <png.h>
#include <unistd.h>
#if LV_USE_FREETYPE
#include "src/libs/freetype/lv_freetype.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>

extern "C" {
extern const lv_font_t velvet_ter_12;
extern const lv_font_t velvet_ter_b14;
extern const lv_font_t velvet_ter_b16;
extern const lv_font_t velvet_ter_b18;
}

namespace znm {

namespace {

// ---------------------------------------------------------------- palette
constexpr uint32_t kBg = 0x05060A, kPanel = 0x0D0E16, kGrid = 0x121624, kInk = 0x05060A;
constexpr uint32_t kRed = 0xFF2D55, kRedDim = 0x4A0F1E, kRedMid = 0x9A1A36;
constexpr uint32_t kBlue = 0x22D3FF, kBlueDim = 0x0A3442, kBlueMid = 0x1584A3;
constexpr uint32_t kYel = 0xF8E71C, kYelDim = 0x3D3907, kYelMid = 0x9C9112;
constexpr uint32_t kWhite = 0xE6EEF6, kGrey = 0x6B7385, kFaint = 0x363B4A;
constexpr int W = 320, H = 170;

// The bitmap Terminus fonts hold printable ASCII only. Anything else falls through to
// DejaVu Sans Mono (accents, Greek, Cyrillic, symbols), then to a CJK font, both loaded with
// FreeType from the system when they are there (fonts-dejavu-core, fonts-droid-fallback).
lv_font_t g_f12, g_f14, g_f16, g_f18;
bool g_fonts_ready = false;

lv_font_t* ft_load(const std::vector<const char*>& paths, uint32_t px) {
#if LV_USE_FREETYPE
    for (const char* p : paths)
        if (access(p, R_OK) == 0)
            if (lv_font_t* f = lv_freetype_font_create(p, LV_FREETYPE_FONT_RENDER_MODE_BITMAP, px, LV_FREETYPE_FONT_STYLE_NORMAL))
                return f;
#else
    (void)paths; (void)px;
#endif
    return nullptr;
}
void init_fonts() {
    if (g_fonts_ready) return;
    g_fonts_ready = true;
    g_f12 = velvet_ter_12; g_f14 = velvet_ter_b14; g_f16 = velvet_ter_b16; g_f18 = velvet_ter_b18;
    const std::vector<const char*> mono = {"/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf",
                                           "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
                                           "/usr/share/fonts/truetype/freefont/FreeMonoBold.ttf"};
    const std::vector<const char*> cjk = {"/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf",
                                          "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
                                          "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
                                          "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
                                          "/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc"};
    lv_font_t* bases[] = {&g_f12, &g_f14, &g_f16, &g_f18};
    const uint32_t sizes[] = {12, 14, 16, 18};
    for (int i = 0; i < 4; ++i) {
        lv_font_t* m = ft_load(mono, sizes[i]);
        lv_font_t* c = ft_load(cjk, sizes[i]);
        if (m) { m->fallback = c; bases[i]->fallback = m; }
        else bases[i]->fallback = c;
    }
}
const lv_font_t* F12() { return &g_f12; }
const lv_font_t* F14() { return &g_f14; }
const lv_font_t* F16() { return &g_f16; }
const lv_font_t* F18() { return &g_f18; }

// ---- UTF-8
// next code point at s[i] (advances i); invalid bytes come back as U+FFFD
uint32_t u8next(const std::string& s, size_t& i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    int n = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : -1;
    if (n < 0 || i + n >= s.size() + (n ? 0 : 1)) { ++i; return n == 0 ? c : 0xFFFD; }
    uint32_t cp = n == 0 ? c : n == 1 ? (c & 0x1F) : n == 2 ? (c & 0x0F) : (c & 0x07);
    for (int k = 1; k <= n; ++k) {
        const unsigned char d = static_cast<unsigned char>(s[i + k]);
        if ((d & 0xC0) != 0x80) { ++i; return 0xFFFD; }
        cp = cp << 6 | (d & 0x3F);
    }
    i += 1 + n;
    return cp;
}
bool wide(uint32_t c) {
    return (c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0xA4CF) || (c >= 0xAC00 && c <= 0xD7A3) ||
           (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE4F) || (c >= 0xFF00 && c <= 0xFF60) ||
           (c >= 0xFFE0 && c <= 0xFFE6) || (c >= 0x1F300 && c <= 0x1FAFF) || (c >= 0x20000 && c <= 0x3FFFD);
}
int cols(const std::string& s) {
    int n = 0;
    for (size_t i = 0; i < s.size();) n += wide(u8next(s, i)) ? 2 : 1;
    return n;
}

lv_color_t C(uint32_t h) { return lv_color_hex(h); }

uint32_t hash(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352d; x ^= x >> 15; x *= 0x846ca68b; x ^= x >> 16;
    return x;
}

// ---------------------------------------------------------------- drawing
void box(lv_layer_t* l, int x, int y, int w, int h, uint32_t col, lv_opa_t opa = LV_OPA_COVER) {
    if (w <= 0 || h <= 0) return;
    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.bg_color = C(col);
    r.bg_opa = opa;
    const lv_area_t a{x, y, x + w - 1, y + h - 1};
    lv_draw_rect(l, &r, &a);
}
// Slanted lines, triangles and circles keep LVGL's exact outline but lose its antialiasing:
// LVGL's software renderer draws their slanted parts with partly covered pixels, so a 45-degree
// line comes out dimmer than a straight one of the same colour. Each such shape is drawn once by
// LVGL into a hidden canvas; every pixel it covered at least kCovered of becomes a pixel in the
// full colour. The pixel set is kept per shape (relative to its corner), so this runs once per
// distinct shape, not per frame. Straight lines and rectangles still go straight to LVGL.
struct Run { int16_t x, y, n; };
constexpr uint8_t kCovered = 40;   // about a sixth: every pixel LVGL visibly lit, incl. a 1 px diagonal's two half-lit ones
constexpr int kMaskW = 340, kMaskH = 190, kPad = 4;
const std::vector<Run>& lvgl_shape(const std::string& key, int bw, int bh, const std::function<void(lv_layer_t*)>& draw) {
    static std::map<std::string, std::vector<Run>> cache;
    if (auto it = cache.find(key); it != cache.end()) return it->second;
    static lv_obj_t* cv = nullptr;
    static lv_draw_buf_t* buf = nullptr;
    if (!cv) {
        buf = lv_draw_buf_create(kMaskW, kMaskH, LV_COLOR_FORMAT_ARGB8888, LV_STRIDE_AUTO);
        cv = lv_canvas_create(lv_layer_sys());
        lv_canvas_set_draw_buf(cv, buf);
        lv_obj_add_flag(cv, LV_OBJ_FLAG_HIDDEN);
    }
    std::vector<Run>& out = cache[key];
    bw = std::min(bw + 2 * kPad, kMaskW);
    bh = std::min(bh + 2 * kPad, kMaskH);
    lv_draw_buf_clear(buf, nullptr);
    lv_layer_t layer;
    lv_canvas_init_layer(cv, &layer);
    draw(&layer);
    lv_canvas_finish_layer(cv, &layer);
    for (int y = 0; y < bh; ++y) {
        const uint8_t* row = static_cast<const uint8_t*>(lv_draw_buf_goto_xy(buf, 0, y));
        for (int x = 0; x < bw;) {
            if (row[x * 4 + 3] < kCovered) { ++x; continue; }
            int e = x;
            while (e < bw && row[e * 4 + 3] >= kCovered) ++e;
            out.push_back({static_cast<int16_t>(x - kPad), static_cast<int16_t>(y - kPad), static_cast<int16_t>(e - x)});
            x = e;
        }
    }
    return out;
}
void paint(lv_layer_t* l, const std::vector<Run>& runs, int ox, int oy, uint32_t col, lv_opa_t opa) {
    for (const Run& r : runs) box(l, ox + r.x, oy + r.y, r.n, 1, col, opa);
}
lv_point_precise_t P(int x, int y) { return {static_cast<lv_value_precise_t>(x), static_cast<lv_value_precise_t>(y)}; }

void line(lv_layer_t* l, int x1, int y1, int x2, int y2, uint32_t col, int w = 1, lv_opa_t opa = LV_OPA_COVER) {
    if (x1 == x2 || y1 == y2) {   // straight: LVGL draws these solid already
        lv_draw_line_dsc_t d;
        lv_draw_line_dsc_init(&d);
        d.color = C(col);
        d.width = w;
        d.opa = opa;
        d.p1 = P(x1, y1);
        d.p2 = P(x2, y2);
        lv_draw_line(l, &d);
        return;
    }
    const int ox = std::min(x1, x2), oy = std::min(y1, y2);
    const int a = x1 - ox, b = y1 - oy, c = x2 - ox, e = y2 - oy;
    const std::string key = "L" + std::to_string(a) + "," + std::to_string(b) + "," + std::to_string(c) + "," + std::to_string(e) + "," + std::to_string(w);
    paint(l, lvgl_shape(key, std::max(a, c) + 1, std::max(b, e) + 1, [&](lv_layer_t* m) {
        lv_draw_line_dsc_t d;
        lv_draw_line_dsc_init(&d);
        d.color = lv_color_white();
        d.width = w;
        d.p1 = P(a + kPad, b + kPad);
        d.p2 = P(c + kPad, e + kPad);
        lv_draw_line(m, &d);
    }), ox, oy, col, opa);
}
// A convex polygon, filled as LVGL's triangles from the first point (as two triangles drew it).
void poly(lv_layer_t* l, const int* px, const int* py, int n, uint32_t col, lv_opa_t opa = LV_OPA_COVER) {
    int ox = px[0], oy = py[0], mx = px[0], my = py[0];
    for (int i = 1; i < n; ++i) { ox = std::min(ox, px[i]); oy = std::min(oy, py[i]); mx = std::max(mx, px[i]); my = std::max(my, py[i]); }
    std::string key = "P";
    for (int i = 0; i < n; ++i) key += std::to_string(px[i] - ox) + "," + std::to_string(py[i] - oy) + ";";
    paint(l, lvgl_shape(key, mx - ox + 1, my - oy + 1, [&](lv_layer_t* m) {
        for (int i = 1; i + 1 < n; ++i) {
            lv_draw_triangle_dsc_t d;
            lv_draw_triangle_dsc_init(&d);
            d.color = lv_color_white();
            d.p[0] = P(px[0] - ox + kPad, py[0] - oy + kPad);
            d.p[1] = P(px[i] - ox + kPad, py[i] - oy + kPad);
            d.p[2] = P(px[i + 1] - ox + kPad, py[i + 1] - oy + kPad);
            lv_draw_triangle(m, &d);
        }
    }), ox, oy, col, opa);
}
void tri(lv_layer_t* l, int x1, int y1, int x2, int y2, int x3, int y3, uint32_t col, lv_opa_t opa = LV_OPA_COVER) {
    const int px[3] = {x1, x2, x3}, py[3] = {y1, y2, y3};
    poly(l, px, py, 3, col, opa);
}
// A 1 px circle outline, LVGL's arc outline in whole pixels.
void ring(lv_layer_t* l, int cx, int cy, int r, uint32_t col, lv_opa_t opa = LV_OPA_COVER) {
    r = std::max(1, r);
    paint(l, lvgl_shape("R" + std::to_string(r), 2 * r + 2, 2 * r + 2, [&](lv_layer_t* m) {
        lv_draw_arc_dsc_t a;
        lv_draw_arc_dsc_init(&a);
        a.color = lv_color_white();
        a.width = 1;
        a.center = {r + kPad, r + kPad};
        a.radius = static_cast<uint16_t>(r);
        a.start_angle = 0;
        a.end_angle = 360;
        lv_draw_arc(m, &a);
    }), cx - r, cy - r, col, opa);
}
int tw(const lv_font_t* f, const std::string& s) {
    int w = 0;
    for (size_t i = 0; i < s.size();) {
        const uint32_t c = u8next(s, i);
        size_t j = i;
        const uint32_t nx = j < s.size() ? u8next(s, j) : 0;
        w += static_cast<int>(lv_font_get_glyph_width(f, c, nx));
    }
    return w;
}
void text(lv_layer_t* l, int x, int y, const std::string& s, const lv_font_t* f, uint32_t col, lv_opa_t opa = LV_OPA_COVER) {
    if (s.empty()) return;
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.color = C(col);
    d.font = f;
    d.opa = opa;
    d.text = s.c_str();
    d.text_local = 1;
    const lv_area_t a{x, y, x + tw(f, s) + 2, y + lv_font_get_line_height(f)};
    lv_draw_label(l, &d, &a);
}
void text_r(lv_layer_t* l, int right, int y, const std::string& s, const lv_font_t* f, uint32_t col) { text(l, right - tw(f, s), y, s, f, col); }
void text_c(lv_layer_t* l, int cx, int y, const std::string& s, const lv_font_t* f, uint32_t col) { text(l, cx - tw(f, s) / 2, y, s, f, col); }

// A frame with the top-left and bottom-right corners cut off.
void cut_frame(lv_layer_t* l, int x, int y, int w, int h, uint32_t col, int c = 6, int lw = 1) {
    const int x2 = x + w - 1, y2 = y + h - 1;
    line(l, x + c, y, x2, y, col, lw);
    line(l, x2, y, x2, y2 - c, col, lw);
    line(l, x2, y2 - c, x2 - c, y2, col, lw);
    line(l, x2 - c, y2, x, y2, col, lw);
    line(l, x, y2, x, y + c, col, lw);
    line(l, x, y + c, x + c, y, col, lw);
}
void cut_fill(lv_layer_t* l, int x, int y, int w, int h, uint32_t col, int c = 6, lv_opa_t opa = LV_OPA_COVER) {
    box(l, x + c, y, w - c, h - c, col, opa);
    box(l, x, y + c, c, h - c, col, opa);
    box(l, x + c, y + h - c, w - 2 * c, c, col, opa);
    tri(l, x, y + c, x + c, y, x + c, y + c, col, opa);
    tri(l, x + w - c, y + h - c, x + w, y + h - c, x + w - c, y + h, col, opa);
}
// corner brackets: the "locked on" mark
void brackets(lv_layer_t* l, int x, int y, int w, int h, uint32_t col, int len = 6) {
    const int x2 = x + w - 1, y2 = y + h - 1;
    line(l, x, y, x + len, y, col, 2); line(l, x, y, x, y + len, col, 2);
    line(l, x2, y, x2 - len, y, col, 2); line(l, x2, y, x2, y + len, col, 2);
    line(l, x, y2, x + len, y2, col, 2); line(l, x, y2, x, y2 - len, col, 2);
    line(l, x2, y2, x2 - len, y2, col, 2); line(l, x2, y2, x2, y2 - len, col, 2);
}

// The segmented bar: slanted blocks; the head block flares, the tail flickers.
void seg_bar(lv_layer_t* l, int x, int y, int w, int h, int permille, uint32_t col, uint32_t dim, uint32_t t, bool busy) {
    const int seg = 7, gap = 2, n = (w + gap) / (seg + gap);
    const int lit = n * std::clamp(permille, 0, 1000) / 1000;
    for (int i = 0; i < n; ++i) {
        const int sx = x + i * (seg + gap);
        uint32_t c = i < lit ? col : dim;
        lv_opa_t o = LV_OPA_COVER;
        if (i < lit && i >= lit - 3 && busy && (hash(i * 131 + t / 60) & 3) == 0) o = LV_OPA_50;   // the tail flickers
        if (i == lit && busy) { c = kWhite; o = (t / 90) % 2 ? LV_OPA_COVER : LV_OPA_40; }         // the head blinks
        // a parallelogram: two triangles
        { const int qx[4] = {sx + 3, sx + seg + 3, sx + seg, sx}, qy[4] = {y, y, y + h, y + h}; poly(l, qx, qy, 4, c, o); }
    }
}
// An indeterminate sweep: a pack of lit blocks that runs across and back.
void sweep_bar(lv_layer_t* l, int x, int y, int w, int h, uint32_t col, uint32_t dim, uint32_t t) {
    const int seg = 7, gap = 2, n = (w + gap) / (seg + gap);
    const int period = 2 * (n - 1);
    int head = static_cast<int>((t / 40) % static_cast<uint32_t>(period));
    if (head >= n) head = period - head;
    for (int i = 0; i < n; ++i) {
        const int d = std::abs(i - head);
        const uint32_t c = d == 0 ? kWhite : d < 4 ? col : dim;
        const int sx = x + i * (seg + gap);
        { const int qx[4] = {sx + 3, sx + seg + 3, sx + seg, sx}, qy[4] = {y, y, y + h, y + h}; poly(l, qx, qy, 4, c); }
    }
}
// A signal meter: 5 rising bars.
void signal_bars(lv_layer_t* l, int x, int y, int pct, uint32_t col) {
    const int lit = pct >= 80 ? 5 : pct >= 60 ? 4 : pct >= 40 ? 3 : pct >= 20 ? 2 : pct > 0 ? 1 : 0;
    for (int i = 0; i < 5; ++i) {
        const int bh = 3 + i * 2;
        box(l, x + i * 4, y + 11 - bh, 3, bh, i < lit ? col : kFaint);
    }
}
uint32_t risk_col(int r) { return r >= 2 ? kRed : r == 1 ? kYel : kBlue; }

// ---------------------------------------------------------------- the mark: Z N M in a chamfered eye
// 5x7 dot letters, drawn as squares
const char* const kZ[7] = {"11111", "00001", "00010", "00100", "01000", "10000", "11111"};
const char* const kN[7] = {"10001", "11001", "11001", "10101", "10011", "10011", "10001"};
const char* const kM[7] = {"10001", "11011", "10101", "10101", "10001", "10001", "10001"};
void dots(lv_layer_t* l, const char* const g[7], int x, int y, int p, uint32_t col, int jitter_row = -1, int jx = 0) {
    for (int r = 0; r < 7; ++r)
        for (int k = 0; k < 5; ++k)
            if (g[r][k] == '1') box(l, x + k * p + (r == jitter_row ? jx : 0), y + r * p, p - (p > 2 ? 1 : 0), p - (p > 2 ? 1 : 0), col);
}
// The logo at scale p (dot size). Glitch g 0..1 offsets slices of it.
void logo(lv_layer_t* l, int x, int y, int p, uint32_t t, float g) {
    const int lw = 5 * p, gap = 2 * p;
    const int jr = g > 0 ? static_cast<int>(hash(t / 50) % 7) : -1;
    const int jx = g > 0 ? static_cast<int>(hash(t / 50 + 7) % 7) - 3 : 0;
    // chromatic split: a blue copy left, a red copy right, yellow on top
    if (g > 0) {
        const int s = std::max(1, static_cast<int>(g * p * 1.5f));
        dots(l, kZ, x - s, y, p, kBlue); dots(l, kN, x + lw + gap - s, y, p, kBlue); dots(l, kM, x + 2 * (lw + gap) - s, y, p, kBlue);
        dots(l, kZ, x + s, y, p, kRed); dots(l, kN, x + lw + gap + s, y, p, kRed); dots(l, kM, x + 2 * (lw + gap) + s, y, p, kRed);
    }
    dots(l, kZ, x, y, p, kYel, jr, jx);
    dots(l, kN, x + lw + gap, y, p, kRed, jr, jx);
    dots(l, kM, x + 2 * (lw + gap), y, p, kBlue, jr, jx);
}

// ---------------------------------------------------------------- small pixel icons for the ports
void icon_eth(lv_layer_t* l, int cx, int cy, uint32_t c) {        // an RJ45 jack
    cut_frame(l, cx - 13, cy - 10, 26, 20, c, 3);
    box(l, cx - 6, cy + 4, 12, 6, c);
    for (int i = 0; i < 4; ++i) box(l, cx - 9 + i * 5, cy - 6, 3, 6, c);
}
void icon_wifi(lv_layer_t* l, int cx, int cy, uint32_t c, uint32_t t) {   // an antenna with waves
    box(l, cx - 1, cy - 2, 3, 13, c);
    tri(l, cx - 6, cy + 11, cx + 6, cy + 11, cx, cy + 4, c);
    const int pulse = static_cast<int>((t / 250) % 4);
    for (int i = 1; i <= 3; ++i) {
        const uint32_t cc = i <= pulse ? c : kFaint;
        const int r = 4 + i * 4;
        line(l, cx - r, cy - 2, cx - r + 3, cy - 2 - r + 3, cc, 2);
        line(l, cx + r, cy - 2, cx + r - 3, cy - 2 - r + 3, cc, 2);
    }
}
void icon_bt(lv_layer_t* l, int cx, int cy, uint32_t c, uint32_t t) {   // a beacon: a core with arcs out both sides
    tri(l, cx, cy - 5, cx + 5, cy, cx, cy + 5, c);
    tri(l, cx, cy - 5, cx - 5, cy, cx, cy + 5, c);
    const int pulse = static_cast<int>((t / 300) % 3);
    for (int i = 0; i < 2; ++i) {
        const uint32_t cc = t && i == pulse ? kWhite : c;
        const int r = 9 + i * 5;
        line(l, cx - r, cy - 6 - i * 2, cx - r - 3, cy, cc, 2); line(l, cx - r - 3, cy, cx - r, cy + 6 + i * 2, cc, 2);
        line(l, cx + r, cy - 6 - i * 2, cx + r + 3, cy, cc, 2); line(l, cx + r + 3, cy, cx + r, cy + 6 + i * 2, cc, 2);
    }
}
void icon_usba(lv_layer_t* l, int cx, int cy, uint32_t c) {       // a USB-A socket
    cut_frame(l, cx - 14, cy - 7, 28, 14, c, 2);
    box(l, cx - 10, cy - 3, 20, 4, c);
    box(l, cx - 6, cy + 3, 3, 2, c); box(l, cx + 3, cy + 3, 3, 2, c);
}
void icon_usbc(lv_layer_t* l, int cx, int cy, uint32_t c) {       // a USB-C socket: a rounded slot
    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.bg_opa = LV_OPA_TRANSP;
    r.border_color = C(c);
    r.border_width = 2;
    r.radius = 5;
    const lv_area_t a{cx - 13, cy - 6, cx + 13, cy + 6};
    lv_draw_rect(l, &r, &a);
    box(l, cx - 7, cy - 1, 14, 3, c);
}

std::string fmt_rate(double bps) {
    char b[32];
    if (bps >= 1e6) std::snprintf(b, sizeof b, "%.1fM", bps / 1e6);
    else if (bps >= 1e3) std::snprintf(b, sizeof b, "%.1fK", bps / 1e3);
    else std::snprintf(b, sizeof b, "%.0fB", bps);
    return b;
}
std::string fmt_bytes(uint64_t v) {
    char b[32];
    if (v >= 1000000000ull) std::snprintf(b, sizeof b, "%.2fGB", v / 1e9);
    else if (v >= 1000000ull) std::snprintf(b, sizeof b, "%.1fMB", v / 1e6);
    else std::snprintf(b, sizeof b, "%.1fKB", v / 1e3);
    return b;
}
std::string up(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}
// at most n columns (a CJK character is two), "~" where it was cut; never splits a character
std::string fit(const std::string& s, size_t n) {
    if (cols(s) <= static_cast<int>(n)) return s;
    std::string o;
    int used = 0;
    for (size_t i = 0; i < s.size();) {
        const size_t at = i;
        const int w = wide(u8next(s, i)) ? 2 : 1;
        if (used + w > static_cast<int>(n) - 1) break;
        o.append(s, at, i - at);
        used += w;
    }
    return o + "~";
}
// the first n characters
std::string u8prefix(const std::string& s, size_t n) {
    size_t i = 0;
    for (size_t k = 0; k < n && i < s.size(); ++k) u8next(s, i);
    return s.substr(0, i);
}
// printable text: valid UTF-8 kept, control characters dropped, broken bytes shown as '?'
std::string ascii(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size();) {
        const size_t at = i;
        const uint32_t c = u8next(s, i);
        if (c == 0xFFFD) o += '?';
        else if (c >= 32 && c != 127 && !(c >= 0x80 && c < 0xA0)) o.append(s, at, i - at);
        else if (c == '\t') o += ' ';
    }
    return o;
}
std::string hex4(uint32_t v) { char b[8]; std::snprintf(b, sizeof b, "%04X", v & 0xFFFF); return b; }

// The CardputerZero prints its arrows on F (up), X (down), Z (left), C (right): those work
// without Fn, as do the ; . , / arrows. No letter shortcut in this app uses F X Z C.
bool is_up(uint32_t k) { return k == LV_KEY_UP || k == ';' || k == 'f' || k == 'F'; }
bool is_down(uint32_t k) { return k == LV_KEY_DOWN || k == '.' || k == 'x' || k == 'X'; }
bool is_left(uint32_t k) { return k == LV_KEY_LEFT || k == ',' || k == 'z' || k == 'Z'; }
bool is_right(uint32_t k) { return k == LV_KEY_RIGHT || k == '/' || k == 'c' || k == 'C'; }

// AIRSCN shows one row per network name: a mesh, a router's 2.4 and 5 GHz radios and extenders
// all carry the same name, and their access points open inside the details instead. Hidden
// networks have no name to match on, so each stays its own row. The list comes in strongest
// first, so each group's first access point is its strongest.
std::vector<std::vector<Ap>> ap_groups(const std::vector<Ap>& as) {
    std::vector<std::vector<Ap>> g;
    for (const Ap& a : as) {
        auto it = a.hidden ? g.end() : std::find_if(g.begin(), g.end(), [&](const std::vector<Ap>& x) {
            return !x[0].hidden && x[0].ssid == a.ssid; });
        if (it != g.end()) it->push_back(a);
        else g.push_back({a});
    }
    return g;
}
bool ap_inuse(const std::vector<Ap>& g) { for (const Ap& a : g) if (a.inuse) return true; return false; }
int ap_worst(const std::vector<Ap>& g) { int r = 0; for (const Ap& a : g) r = std::max(r, a.risk); return r; }
const char* ap_band(const Ap& a) { return a.freq >= 5925 ? "6G" : a.freq >= 4900 ? "5G" : "2.4G"; }

const char* fn_name(NetMonUI::Fn f) {
    switch (f) {
        case NetMonUI::Fn::NetScn: return "NETSCN";
        case NetMonUI::Fn::SubScn: return "SUBSCN";
        case NetMonUI::Fn::PrtScn: return "PRTSCN";
        case NetMonUI::Fn::PrtAnl: return "PRTANL";
        case NetMonUI::Fn::AirScn: return "AIRSCN";
        case NetMonUI::Fn::MonScn: return "MONSCN";
        case NetMonUI::Fn::BtScn: return "BTSCN";
        case NetMonUI::Fn::BtLong: return "BTLONG";
        case NetMonUI::Fn::Live: return "LIVE";
        case NetMonUI::Fn::UsbScn: return "USBSCN";
        case NetMonUI::Fn::Keyb: return "KEYB";
        case NetMonUI::Fn::PcLink: return "PCLINK";
        case NetMonUI::Fn::MonMode: return "MONMODE";
        default: return "?";
    }
}
// Splits text into lines of at most n characters, breaking at spaces (a long word is cut).
std::vector<std::string> wrap_words(std::string m, size_t n) {
    std::vector<std::string> out;
    while (!m.empty()) {
        size_t cut = m.size() <= n ? m.size() : m.rfind(' ', n);
        if (cut == std::string::npos || cut == 0) cut = std::min(n, m.size());
        out.push_back(m.substr(0, cut));
        m = m.substr(cut);
        while (!m.empty() && m[0] == ' ') m.erase(0, 1);
    }
    return out;
}
const char* fn_desc(NetMonUI::Fn f) {
    switch (f) {
        case NetMonUI::Fn::NetScn: return "Link, address, gateway, DNS, uplink, portal";
        case NetMonUI::Fn::SubScn: return "Find every device on this subnet";
        case NetMonUI::Fn::PrtScn: return "Open TCP ports + banners on a target";
        case NetMonUI::Fn::PrtAnl: return "What each open port is, and its risk";
        case NetMonUI::Fn::AirScn: return "Nearby networks, channels, encryption";
        case NetMonUI::Fn::MonScn: return "Monitor mode: hear every channel, no network";
        case NetMonUI::Fn::BtScn: return "Bluetooth devices nearby, trackers too";
        case NetMonUI::Fn::BtLong: return "30 s listen: catches slow beacons";
        case NetMonUI::Fn::Live: return "Live traffic and this device's sockets";
        case NetMonUI::Fn::UsbScn: return "Analyse what is plugged into this port";
        case NetMonUI::Fn::Keyb: return "Type into the PC as a USB keyboard";
        case NetMonUI::Fn::PcLink: return "State of the PC link (device port)";
        case NetMonUI::Fn::MonMode: return "Built-in monitor mode (nexmon, like Flint)";
        default: return "";
    }
}
const char* const kHwName[] = {"ETH", "WLAN", "BT", "USB-A", "USB-C"};
const char* const kHwSub[] = {"10/100", "2.4G", "LE/BR", "HOST", "HOST+PC"};

bool write_png(const std::string& path, lv_draw_buf_t* snap) {
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) return false;
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    png_infop info = png ? png_create_info_struct(png) : nullptr;
    if (!png || !info || setjmp(png_jmpbuf(png))) {
        if (png) png_destroy_write_struct(&png, info ? &info : nullptr);
        std::fclose(fp);
        return false;
    }
    const auto w = snap->header.w, h = snap->header.h;
    png_init_io(png, fp);
    png_set_IHDR(png, info, w, h, 8, PNG_COLOR_TYPE_RGBA, PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    std::vector<uint8_t> row(w * 4);
    const auto* src = static_cast<const uint8_t*>(snap->data);
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* s = src + y * snap->header.stride;
        for (uint32_t x = 0; x < w; ++x) {
            row[x * 4 + 0] = s[x * 4 + 2];
            row[x * 4 + 1] = s[x * 4 + 1];
            row[x * 4 + 2] = s[x * 4 + 0];
            row[x * 4 + 3] = 255;
        }
        png_write_row(png, row.data());
    }
    png_write_end(png, nullptr);
    png_destroy_write_struct(&png, &info);
    std::fclose(fp);
    return true;
}

// key=value from the app's config (usb_a_port=, usb_c_port=)
int conf_int(const char* key, int def) {
    for (const char* p : {"/etc/zero-net-mon.conf", "config/zero-net-mon.conf"}) {
        std::ifstream f(p);
        std::string l;
        while (std::getline(f, l)) {
            const size_t eq = l.find('=');
            if (eq != std::string::npos && l.substr(0, eq) == key) return std::atoi(l.c_str() + eq + 1);
        }
    }
    return def;
}

std::string sound_file() {
    const char* h = std::getenv("HOME");
    return std::string(h && *h ? h : "/tmp") + "/.config/zero-net-mon/sound";
}
// MONSCN's channel (0 = hop / the chip's own), typed in MONSCN and remembered
std::string channel_file() {
    const char* h = std::getenv("HOME");
    return std::string(h && *h ? h : "/tmp") + "/.config/zero-net-mon/channel";
}
int channel_saved() {
    std::ifstream f(channel_file());
    int v = 0;
    return f >> v && v >= 0 && v <= 196 ? v : 0;
}
void save_channel(int ch) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(channel_file()).parent_path(), ec);
    std::ofstream(channel_file()) << ch << "\n";
}
bool sound_saved() {
    std::ifstream f(sound_file());
    std::string v;
    return f >> v && v == "on";
}
void save_sound(bool on) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(sound_file()).parent_path(), ec);
    std::ofstream(sound_file()) << (on ? "on" : "off") << "\n";
}
// Visual FX (the glitch bursts, chromatic split and scanline). On by default; remembered on INFO.
std::string fx_file() {
    const char* h = std::getenv("HOME");
    return std::string(h && *h ? h : "/tmp") + "/.config/zero-net-mon/fx";
}
bool fx_saved() {
    std::ifstream f(fx_file());
    std::string v;
    return !(f >> v) || v != "off";   // default on; only an explicit "off" turns it off
}
void save_fx(bool on) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(fx_file()).parent_path(), ec);
    std::ofstream(fx_file()) << (on ? "on" : "off") << "\n";
}

}  // namespace

// ================================================================ life

NetMonUI::NetMonUI(QuitFn quit, void* quit_user, lv_display_t* display) : quit_(quit), quit_user_(quit_user), display_(display) {}

NetMonUI::~NetMonUI() {
    scan_.cancel();
    if (mon_) mon_->stop();
    if (shot_timer_) lv_timer_delete(shot_timer_);
    if (timer_) lv_timer_delete(timer_);
}

void NetMonUI::build() {
    init_fonts();
    root_ = lv_obj_create(nullptr);
    lv_obj_remove_style_all(root_);
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(root_, C(kBg), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_screen_load(root_);
    canvas_ = lv_obj_create(root_);
    lv_obj_remove_style_all(canvas_);
    lv_obj_set_size(canvas_, W, H);
    lv_obj_remove_flag(canvas_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(canvas_, [](lv_event_t* e) {
        static_cast<NetMonUI*>(lv_event_get_user_data(e))->draw(lv_event_get_layer(e));
    }, LV_EVENT_DRAW_MAIN, this);
    snd_ = std::make_unique<velvet::Sound>();
    snd_->set_gain(0.7f);
    // sound starts OFF; M turns it on and the choice is remembered (~/.config/zero-net-mon/sound)
    snd_->set_enabled(sound_saved());
    if (const char* q = std::getenv("ZNM_MUTE"); q && *q) snd_->set_enabled(false);
    fx_on_ = fx_saved();
    if (const char* q = std::getenv("ZNM_NOFX"); q && *q) fx_on_ = false;
    usb_a_port_ = conf_int("usb_a_port", -1);
    usb_c_port_ = conf_int("usb_c_port", -1);
    t_ = lv_tick_get();
    refresh_hw();
    for (const auto& d : usb_) known_usb_.push_back(d.path);
    timer_ = lv_timer_create(tick_cb, 33, this);
    go(Scr::Boot);
    sfx(velvet::Sfx::Boot);
}

void NetMonUI::sfx(velvet::Sfx s) { if (snd_) snd_->play(s); }

void NetMonUI::toast(const std::string& t, uint32_t ms) {
    toast_ = t;
    toast_until_ = lv_tick_get() + ms;
}

void NetMonUI::go(Scr s) {
    scr_ = s;
    scr_since_ = lv_tick_get();
    glitch_until_ = scr_since_ + 140;
    list_sel_ = list_top_ = 0;
    detail_page_ = 0;
    ap_view_ = ap_sub_ = ap_top_ = 0;
    if (s == Scr::Live) { live_.clear(); rx_rate_.clear(); tx_rate_.clear(); live_polled_ = 0; }
}

// ================================================================ hardware

// The live interface, or in demo mode the made-up one (whose counters keep moving).
bool NetMonUI::find_if(const std::string& name, Iface& out) {
    if (!demo_mode()) return read_iface(name, out);
    for (const auto& i : ifaces_)
        if (i.name == name) {
            out = i;
            const uint32_t t = lv_tick_get();
            out.rx += static_cast<uint64_t>(t) * 900 + (hash(t / 500) % 400000);
            out.tx += static_cast<uint64_t>(t) * 120 + (hash(t / 500 + 9) % 60000);
            return true;
        }
    return false;
}

void NetMonUI::refresh_hw() {
    if (demo_mode()) {
        ifaces_ = demo_ifaces();
        usb_ = demo_usb();
        gadget_.udc = "3f980000.usb";
        gadget_.state = "configured";
        gadget_.hid_ready = true;
    } else {
        ifaces_ = list_ifaces();
        usb_ = list_usb();
        gadget_ = gadget_state();
    }
    for (auto& h : hw_) h = HwState{};
    // ETH: a wired interface with a real device behind it (the SR9900A on the hub, or any NIC)
    for (const auto& i : ifaces_) {
        if (i.wireless) continue;
        if (!demo_mode() && !std::filesystem::exists("/sys/class/net/" + i.name + "/device")) continue;
        hw_[HwEth].present = true;
        hw_[HwEth].iface = i.name;
        hw_[HwEth].live = i.carrier;
        hw_[HwEth].line1 = i.carrier ? (i.speed > 0 ? std::to_string(i.speed) + "M " + up(i.duplex) + " LINK" : "LINK") : "NO CABLE";
        hw_[HwEth].line2 = i.ip.empty() ? "NO ADDRESS" : i.ip;
        hw_[HwEth].line3 = up(i.name) + " " + i.driver;
        hw_[HwEth].line4 = i.mac;
        hw_[HwEth].line4.erase(std::remove(hw_[HwEth].line4.begin(), hw_[HwEth].line4.end(), ':'), hw_[HwEth].line4.end());
        hw_[HwEth].line4 = up(hw_[HwEth].line4);
        break;
    }
    if (!hw_[HwEth].present) { hw_[HwEth].line1 = "NO CHIP"; hw_[HwEth].line2 = "USB SLAVE?"; }
    // WLAN: the built-in radio (not on USB)
    for (const auto& i : ifaces_) {
        if (!i.wireless || i.usb) continue;
        hw_[HwWlan].present = true;
        hw_[HwWlan].iface = i.name;
        hw_[HwWlan].live = !i.ip.empty();
        hw_[HwWlan].line1 = i.ip.empty() ? "NO ASSOC" : "ONLINE";
        hw_[HwWlan].line2 = i.ip.empty() ? "NO ADDRESS" : i.ip;
        if (t_ - ssid_polled_ > 5000 || ssid_.empty()) { ssid_polled_ = t_; ssid_ = demo_mode() ? "NEON-LAB" : wifi_ssid(i.name); }
        hw_[HwWlan].line3 = ssid_.empty() ? up(i.name) : ssid_;
        hw_[HwWlan].line4 = up(i.name) + " " + i.driver;
        break;
    }
    if (!hw_[HwWlan].present) { hw_[HwWlan].line1 = "NO RADIO"; hw_[HwWlan].line2 = "-"; }
    // BT: every controller (the built-in one on the UART, a dongle's on USB)
    bts_hw_ = demo_mode() ? std::vector<BtAdapter>{{"hci0", "UART", "hci_uart_bcm"}, {"hci1", "USB", "btusb"}} : list_bt();
    hw_[HwBt].present = !bts_hw_.empty();
    hw_[HwBt].live = hw_[HwBt].present;
    hw_[HwBt].devices = static_cast<int>(bts_hw_.size());
    hw_[HwBt].line1 = bts_hw_.empty() ? "NO RADIO" : std::to_string(bts_hw_.size()) + (bts_hw_.size() > 1 ? " RADIOS" : " RADIO");
    {
        std::string names;
        for (const auto& a : bts_hw_) names += (names.empty() ? "" : "+") + a.hci.substr(3);
        hw_[HwBt].line2 = bts_hw_.empty() ? "-" : "HCI " + names;
        hw_[HwBt].line3 = bts_hw_.empty() ? "" : bts_hw_[0].hci + " " + (bts_hw_[0].bus == "USB" ? "USB" : "BUILT-IN");
        hw_[HwBt].line4 = bts_hw_.size() > 1 ? bts_hw_[1].hci + " " + (bts_hw_[1].bus == "USB" ? "USB" : "BUILT-IN") : "";
    }
    for (int h : {HwUsbA, HwUsbC}) {
        const auto devs = port_devices(h);
        hw_[h].present = true;
        hw_[h].devices = static_cast<int>(devs.size());
        hw_[h].live = !devs.empty();
        for (const auto& d : devs)
            if ((d.wifi || d.eth) && !d.netdevs.empty()) { hw_[h].iface = d.netdevs[0]; break; }
        hw_[h].line1 = devs.empty() ? "EMPTY" : std::to_string(devs.size()) + " DEVICE" + (devs.size() > 1 ? "S" : "");
        hw_[h].line2 = devs.empty() ? "-" : up(devs[0].cls);
        hw_[h].line3 = devs.size() > 1 ? up(devs[1].cls) : devs.empty() ? "" : devs[0].product;
        hw_[h].line4 = devs.size() > 2 ? up(devs[2].cls) : devs.size() > 1 ? devs[1].product : "";
    }
    if (gadget_.pc()) { hw_[HwUsbC].live = true; hw_[HwUsbC].line4 = "HOST LINKED"; }
}

// What hangs off one external port. The hub's ports are told apart by the config
// (usb_a_port=, usb_c_port=); until those are set, both pages list every external device.
std::vector<UsbDev> NetMonUI::port_devices(int hw) const {
    std::vector<UsbDev> out;
    const int want = hw == HwUsbA ? usb_a_port_ : usb_c_port_;
    for (const auto& d : usb_) {
        if (d.depth == 0 && d.hub) continue;               // the board's own hub
        if (d.vid == "0fe6" && d.pid == "9900") continue;   // the board's own Ethernet chip (SR9900A)
        if (!hw_[HwEth].iface.empty() && std::find(d.netdevs.begin(), d.netdevs.end(), hw_[HwEth].iface) != d.netdevs.end())
            continue;                                         // ... or whichever chip drives the ETH port (r8152)
        if (d.hub && d.depth == 0) continue;
        if (want > 0) {
            // the first number after the hub's own: "1-1.<port>[.more]"
            const size_t dash = d.path.find('-');
            const std::string tail = dash == std::string::npos ? d.path : d.path.substr(dash + 1);
            const size_t dot = tail.find('.');
            const int p = dot == std::string::npos ? -1 : std::atoi(tail.c_str() + dot + 1);
            if (p != want) continue;
        }
        out.push_back(d);
    }
    return out;
}

std::vector<NetMonUI::Fn> NetMonUI::functions() const {
    std::vector<Fn> f;
    const HwState& h = hw_[hw_sel_];
    const bool net = !cur_if_.empty();
    if (hw_sel_ == HwUsbA || hw_sel_ == HwUsbC) {
        f.push_back(Fn::UsbScn);
        const auto ds = port_devices(hw_sel_);
        if (demo_mode() || std::any_of(ds.begin(), ds.end(), [](const UsbDev& d) { return d.wifi; })) f.push_back(Fn::MonScn);
    }
    if (hw_sel_ == HwUsbC) { f.push_back(Fn::PcLink); if (gadget_.pc()) f.push_back(Fn::Keyb); }
    if (net) {
        bool wifi = false, addr = false;
        for (const auto& i : ifaces_)
            if (i.name == cur_if_) { wifi = i.wireless; addr = !i.ip.empty(); }
        if (addr || hw_sel_ == HwEth || hw_sel_ == HwWlan) {   // the built-in ports keep their list (NETSCN says why it can't)
            f.push_back(Fn::NetScn);
            f.push_back(Fn::SubScn);
            f.push_back(Fn::PrtScn);
            f.push_back(Fn::PrtAnl);
        }
        if (wifi) f.push_back(Fn::AirScn);
        f.push_back(Fn::Live);
    }
    // the built-in chip's monitor mode (nexmon firmware). Switching the firmware on / off is N
    // inside MONSCN.
    if (hw_sel_ == HwWlan && mon_has_chip_) f.push_back(Fn::MonScn);
    if (hw_sel_ == HwBt && !bts_hw_.empty()) { f.push_back(Fn::BtScn); f.push_back(Fn::BtLong); }
    (void)h;
    return f;
}

// ================================================================ ticking

void NetMonUI::tick_cb(lv_timer_t* t) { static_cast<NetMonUI*>(lv_timer_get_user_data(t))->tick(); }

void NetMonUI::tick() {
    t_ = lv_tick_get();
    if (scr_ == Scr::Boot && t_ - scr_since_ > 2300) go(Scr::Home);
    if (hold_esc_ && t_ - hold_since_ > 700) { hold_esc_ = false; scan_.cancel(); if (quit_) quit_(quit_user_); return; }

    // the built-in chip's monitor mode, while its port is open (a helper call: every few seconds)
    if (scr_ == Scr::Hw && hw_sel_ == HwWlan && !demo_mode() && t_ - mon_nexmon_polled_ > 4000) mon_nexmon_refresh();
    // the hardware, once a second: plugging something in shows up by itself
    if (t_ - hw_polled_ > 1000) {
        hw_polled_ = t_;
        refresh_hw();
        for (const auto& d : usb_) {
            if (std::find(known_usb_.begin(), known_usb_.end(), d.path) != known_usb_.end()) continue;
            known_usb_.push_back(d.path);
            if (d.depth == 0) continue;
            if (d.wifi && !d.netdevs.empty() && !scan_.busy() && scr_ != Scr::Keyb) {
                // a Wi-Fi dongle: straight into its Net Mon
                sfx(velvet::Sfx::Alert);
                toast("DONGLE " + d.netdevs[0] + " DETECTED > NETMON");
                const auto a = port_devices(HwUsbA);
                hw_sel_ = std::any_of(a.begin(), a.end(), [&](const UsbDev& x) { return x.path == d.path; }) ? HwUsbA : HwUsbC;
                cur_if_ = d.netdevs[0];
                fn_sel_ = 0;
                go(Scr::Hw);
            } else {
                sfx(velvet::Sfx::Ping);
                toast("USB IN: " + up(d.cls) + (d.product.empty() ? "" : " " + up(d.product)));
            }
        }
        // a host (PC or phone) on the device port: say so and point at KEYB
        const bool host = gadget_.pc();
        if (host && !host_was_ && scr_ != Scr::Keyb && scr_ != Scr::Boot) {
            sfx(velvet::Sfx::Alert);
            toast("HOST LINKED ON USB-C > OPEN USB-C, KEYB");
            if (scr_ == Scr::Home) hw_sel_ = HwUsbC;
        } else if (!host && host_was_) {
            toast("HOST UNPLUGGED");
        }
        host_was_ = host;
        known_usb_.erase(std::remove_if(known_usb_.begin(), known_usb_.end(), [&](const std::string& p) {
            return std::none_of(usb_.begin(), usb_.end(), [&](const UsbDev& d) { return d.path == p; });
        }), known_usb_.end());
    }

    // the scan's sounds: a heartbeat, a chirp per host, a blip per port
    if (scr_ == Scr::Run && scan_.busy()) {
        if (t_ - last_tick_sfx_ > 420) { last_tick_sfx_ = t_; sfx(velvet::Sfx::ScanTick); }
        const size_t nh = scan_.hosts().size() + scan_.bts().size(), np = scan_.ports().size();
        if (nh > heard_hosts_) {
            heard_hosts_ = nh;
            const auto bs = scan_.bts();
            sfx(!bs.empty() && bs.back().tracker ? velvet::Sfx::Alert : velvet::Sfx::Ping);
        }
        if (np > heard_ports_) {
            heard_ports_ = np;
            const auto ps = scan_.ports();
            const PortDoc* d = port_doc(ps.back().port);
            sfx(d && d->risk >= 3 ? velvet::Sfx::Alert : velvet::Sfx::Hit);
        }
    }
    if (scr_ == Scr::Run && !scan_.busy() && !done_handled_) {
        done_handled_ = true;
        done_at_ = t_;
        glitch_until_ = t_ + 220;
        sfx(scan_.error().empty() ? velvet::Sfx::Success : velvet::Sfx::Error);
    }
    if (scr_ == Scr::Run && done_handled_ && done_at_ && t_ - done_at_ > 900 && scan_.error().empty()) {
        done_at_ = 0;
        go(Scr::Result);
    }

    if ((scr_ == Scr::Mon || scr_ == Scr::MonDetail) && mon_) {
        const uint32_t g = mon_->generation();
        if (g != mon_gen_) {
            const size_t before = mon_st_.nets.size(), warn = mon_st_.warnings.size();
            mon_gen_ = g;
            const velvet::WsPhase was = mon_st_.phase;
            mon_st_ = mon_->state();
            if (mon_st_.phase != was && (mon_st_.phase == velvet::WsPhase::NoAdapter || mon_st_.phase == velvet::WsPhase::Running ||
                                         mon_st_.phase == velvet::WsPhase::Failed)) {
                mon_nexmon_refresh();
                mon_nexmon_msg_.clear();   // the page's own message now says what happened
            }
            if (mon_st_.warnings.size() > warn) sfx(velvet::Sfx::Alert);
            else if (mon_st_.nets.size() > before) sfx(velvet::Sfx::Ping);
        }
    }
    // MONSCN: a typed channel number applies itself after a short pause
    if (scr_ == Scr::Mon && !mon_ch_typed_.empty() && t_ - mon_ch_typed_at_ > 1400) mon_apply_channel();
    // LIVE: counters twice a second
    if (scr_ == Scr::Live && t_ - live_polled_ > 500) {
        live_polled_ = t_;
        Iface i;
        if (find_if(cur_if_, i)) {
            live_.push_back({i.rx, i.tx, t_});
            if (live_.size() >= 2) {
                const auto& a = live_[live_.size() - 2];
                const auto& b = live_.back();
                const double dt = std::max(1u, b.ms - a.ms) / 1000.0;
                rx_rate_.push_back(static_cast<float>((b.rx - a.rx) / dt));
                tx_rate_.push_back(static_cast<float>((b.tx - a.tx) / dt));
                if (rx_rate_.size() > 120) { rx_rate_.erase(rx_rate_.begin()); tx_rate_.erase(tx_rate_.begin()); }
            }
            if (live_.size() > 4) live_.erase(live_.begin());
        }
        conns_ = list_conns();
    }
    // Redraw only as fast as something moves: the whole screen is drawn by the CPU, and at a
    // steady 30 fps that alone keeps a core busy (and the device warm).
    const bool moving = scr_ == Scr::Boot || scr_ == Scr::Run || t_ < glitch_until_ || hold_esc_ || marquee_on_ ||
                        (!toast_.empty() && t_ < toast_until_ + 50) ||
                        (scr_ == Scr::Home && std::fabs(home_top_ - home_scroll_) > 0.01f) ||
                        (scr_ == Scr::Detail && t_ - scr_since_ < 450) ||
                        (scr_ == Scr::Keyb && gadget_.pc() && gadget_.hid_ready);
    const uint32_t idle = t_ - last_key_;
    const uint32_t every = moving ? 33 : idle > 60000 ? 1000 : 200;
    if (t_ - last_draw_ >= every) {
        last_draw_ = t_;
        lv_obj_invalidate(canvas_);
    }
}

// ================================================================ actions

void NetMonUI::run_fn(Fn f) {
    last_fn_ = f;
    heard_hosts_ = heard_ports_ = 0;
    switch (f) {
        case Fn::NetScn: if (demo_mode()) scan_.demo(JobKind::NetScan, cur_if_); else scan_.net_scan(cur_if_); break;
        case Fn::SubScn: if (demo_mode()) scan_.demo(JobKind::SubScan, cur_if_); else scan_.sub_scan(cur_if_); break;
        case Fn::PrtScn: {
            std::string tgt = target_ip_;
            if (tgt.empty()) {
                const NetInfo n = scan_.net();
                tgt = n.gw;
                if (tgt.empty()) { /* the route table knows the gateway even before a NETSCN */
                    std::ifstream r("/proc/net/route");
                    std::string l;
                    while (std::getline(r, l)) {
                        char dev[64], dst[16], gw[16];
                        if (std::sscanf(l.c_str(), "%63s %15s %15s", dev, dst, gw) == 3 && cur_if_ == dev && !std::strcmp(dst, "00000000")) {
                            const uint32_t g = static_cast<uint32_t>(std::strtoul(gw, nullptr, 16));
                            char b[20];
                            std::snprintf(b, sizeof b, "%u.%u.%u.%u", g & 0xFF, (g >> 8) & 0xFF, (g >> 16) & 0xFF, g >> 24);
                            tgt = b;
                        }
                    }
                }
            }
            if (tgt.empty()) { sfx(velvet::Sfx::Error); toast("NO TARGET: RUN SUBSCN FIRST"); return; }
            target_ip_ = tgt;
            if (demo_mode()) scan_.demo(JobKind::PortScan, tgt); else scan_.port_scan(tgt, 0);
            break;
        }
        case Fn::PrtAnl:
            if (scan_.ports().empty()) { sfx(velvet::Sfx::Error); toast("NO OPEN PORTS YET: RUN PRTSCN"); return; }
            last_fn_ = Fn::PrtScn;
            sfx(velvet::Sfx::Open);
            go(Scr::Result);
            return;
        case Fn::AirScn: if (demo_mode()) scan_.demo(JobKind::AirScan, cur_if_); else scan_.air_scan(cur_if_); break;
        case Fn::BtScn: if (demo_mode()) scan_.demo(JobKind::BtScan, "BT"); else scan_.bt_scan(12); break;
        case Fn::BtLong: if (demo_mode()) scan_.demo(JobKind::BtScan, "BT"); else scan_.bt_scan(30); break;
        case Fn::Live: sfx(velvet::Sfx::Open); go(Scr::Live); return;
        case Fn::MonMode: {
            if (!mon_) mon_ = velvet::make_wifiscan();
            mon_nexmon_refresh();
            const std::string m = mon_->nexmon_set(!mon_nexmon_on_);
            mon_nexmon_refresh();
            const bool ok = m.find("is o") != std::string::npos;
            sfx(ok ? (mon_nexmon_on_ ? velvet::Sfx::ToggleOn : velvet::Sfx::ToggleOff) : velvet::Sfx::Error);
            toast(ok ? (mon_nexmon_on_ == mon_nexmon_running_ ? std::string(mon_nexmon_on_ ? "MONMODE ON" : "MONMODE OFF")
                                                              : std::string(mon_nexmon_on_ ? "MONMODE ON: RESTART TO USE" : "MONMODE OFF: RESTART TO FINISH"))
                     : "!! " + up(m.substr(0, 40)));
            return;
        }
        case Fn::MonScn:
            if (!mon_) mon_ = velvet::make_wifiscan();
            mon_->set_builtin(hw_sel_ == HwWlan);
            mon_ch_ = channel_saved();
            mon_->set_target("", 0);
            mon_->set_channel(mon_ch_);
            mon_pick_ = false;
            mon_ch_typed_.clear();
            mon_->set_record(mon_rec_);
            mon_->start();
            mon_gen_ = 0;
            mon_nexmon_msg_.clear();
            sfx(velvet::Sfx::Glitch);
            go(Scr::Mon);
            return;
        case Fn::UsbScn: sfx(velvet::Sfx::Open); go(Scr::Usb); return;
        case Fn::PcLink: sfx(velvet::Sfx::Open); go(Scr::Keyb); keyb_msg_.clear(); return;
        case Fn::Keyb: {
            sfx(velvet::Sfx::Open);
            go(Scr::Keyb);
            keyb_echo_.clear();
            keyb_msg_.clear();
            if (!gadget_state().hid_ready) {
                keyb_msg_ = "ARMING KEYBOARD...";
                lv_obj_invalidate(canvas_);
                const std::string e = hid_gadget(true);
                keyb_msg_ = e.empty() ? "" : "!! " + e;
            }
            return;
        }
        default: return;
    }
    done_handled_ = false;
    done_at_ = 0;
    sfx(velvet::Sfx::Glitch);
    go(Scr::Run);
}

// ================================================================ keys

// AIRSCN details of a name with several access points: OK opens them, ESC closes one level.
// Returns false when the key is for the usual details handling (next network, back to the list).
bool NetMonUI::ap_key(uint32_t key) {
    const auto gs = ap_groups(scan_.aps());
    if (list_sel_ >= static_cast<int>(gs.size())) return false;
    const int n = static_cast<int>(gs[list_sel_].size());
    if (n < 2) return false;
    auto to = [this](int v, velvet::Sfx s) { ap_view_ = v; scr_since_ = lv_tick_get(); glitch_until_ = scr_since_ + 100; sfx(s); };
    if (ap_view_ == 0) {
        if (key != LV_KEY_ENTER) return false;
        ap_sub_ = ap_top_ = 0;
        to(1, velvet::Sfx::Open);
    } else if (key == LV_KEY_ESC) {
        to(ap_view_ - 1, velvet::Sfx::Back);
    } else if (ap_view_ == 1) {
        if (is_up(key) || is_left(key)) { if (ap_sub_ > 0) { --ap_sub_; sfx(velvet::Sfx::Move); } }
        else if (is_down(key) || is_right(key)) { if (ap_sub_ + 1 < n) { ++ap_sub_; sfx(velvet::Sfx::Move); } }
        else if (key == LV_KEY_ENTER) to(2, velvet::Sfx::Open);
    } else {
        if ((is_left(key) || is_up(key)) && ap_sub_ > 0) { --ap_sub_; to(2, velvet::Sfx::Move); }
        else if ((is_right(key) || is_down(key)) && ap_sub_ + 1 < n) { ++ap_sub_; to(2, velvet::Sfx::Move); }
    }
    return true;
}

bool NetMonUI::handle_key(uint32_t key, bool long_pressed) {
    last_key_ = lv_tick_get();
    if (long_pressed) {
        if (key == LV_KEY_ESC && quit_) { scan_.cancel(); quit_(quit_user_); }
        return true;
    }
    if (scr_ == Scr::Keyb && gadget_.pc() && gadget_.hid_ready && key != LV_KEY_ESC) {   // straight to the PC
        if (hid_type(key)) {
            sfx(velvet::Sfx::Key);
            if (key >= 32 && key < 127) keyb_echo_ += static_cast<char>(key);
            else if (key == LV_KEY_ENTER) keyb_echo_ += '|';
            else if (key == LV_KEY_BACKSPACE && !keyb_echo_.empty()) keyb_echo_.pop_back();
            if (keyb_echo_.size() > 120) keyb_echo_.erase(0, keyb_echo_.size() - 120);
        }
        return true;
    }
    if ((key == 'm' || key == 'M') && snd_) {
        const bool on = !snd_->enabled();
        snd_->set_enabled(on);
        save_sound(on);
        if (on) sfx(velvet::Sfx::ToggleOn);
        toast(on ? "SOUND ON" : "SOUND OFF", 1200);
        return true;
    }
    auto back = [this](Scr s) { sfx(velvet::Sfx::Back); go(s); };
    auto move = [this](int& sel, int n, int d) {
        if (n <= 0) return;
        sel = (sel + d + n) % n;
        sfx(velvet::Sfx::Move);
        glitch_until_ = lv_tick_get() + 60;
    };
    switch (scr_) {
        case Scr::Boot: go(Scr::Home); break;
        case Scr::Home:
            if (key == LV_KEY_ESC) { hold_esc_ = true; hold_since_ = lv_tick_get(); }
            else if (is_left(key) || is_up(key)) move(hw_sel_, HwCount, -1);
            else if (is_right(key) || is_down(key) || key == LV_KEY_NEXT || key == '\t') move(hw_sel_, HwCount, 1);
            else if (key == 'i' || key == 'I') { sfx(velvet::Sfx::Open); go(Scr::About); }
            else if (key == LV_KEY_ENTER) {
                cur_if_ = hw_[hw_sel_].iface;
                fn_sel_ = 0;
                target_ip_.clear();
                sfx(velvet::Sfx::Open);
                go(Scr::Hw);
            }
            break;
        case Scr::Hw: {
            const auto fs = functions();
            if (key == LV_KEY_ESC) back(Scr::Home);
            else if (is_up(key)) move(fn_sel_, static_cast<int>(fs.size()), -1);
            else if (is_down(key)) move(fn_sel_, static_cast<int>(fs.size()), 1);
            else if (key == LV_KEY_ENTER && !fs.empty()) run_fn(fs[std::min<size_t>(fn_sel_, fs.size() - 1)]);
            break;
        }
        case Scr::Run:
            if (key == LV_KEY_ESC) {
                if (scan_.busy()) { scan_.cancel(); sfx(velvet::Sfx::Back); }
                else back(Scr::Hw);
            } else if (key == LV_KEY_ENTER && !scan_.busy()) { sfx(velvet::Sfx::Open); go(Scr::Result); }
            break;
        case Scr::Result: {
            int n = 0;
            const JobKind k = scan_.kind();
            if (k == JobKind::SubScan) n = static_cast<int>(scan_.hosts().size());
            else if (k == JobKind::PortScan) n = static_cast<int>(scan_.ports().size());
            else if (k == JobKind::AirScan) n = static_cast<int>(ap_groups(scan_.aps()).size());
            else if (k == JobKind::BtScan) n = static_cast<int>(scan_.bts().size());
            else if (k == JobKind::NetScan) n = 2;   // two pages
            if (key == LV_KEY_ESC) back(Scr::Hw);
            else if (k == JobKind::NetScan && (is_down(key) || is_right(key) || is_up(key) || is_left(key))) { detail_page_ ^= 1; sfx(velvet::Sfx::Move); }
            else if (is_up(key)) move(list_sel_, n, -1);
            else if (is_down(key)) move(list_sel_, n, 1);
            else if (key == 'r' || key == 'R') run_fn(last_fn_ == Fn::PrtAnl ? Fn::PrtScn : last_fn_);
            else if (key == LV_KEY_ENTER && n > 0 && k != JobKind::NetScan) {
                const int keep = list_sel_;
                sfx(velvet::Sfx::Open);
                go(Scr::Detail);
                list_sel_ = keep;
            }
            break;
        }
        case Scr::Detail: {
            const JobKind k = scan_.kind();
            if (k == JobKind::AirScan && ap_key(key)) break;
            if (key == LV_KEY_ESC) { const int keep = list_sel_; back(Scr::Result); list_sel_ = keep; }
            else if (k == JobKind::SubScan && (key == 'p' || key == 'P' || key == 'd' || key == 'D' || key == 'a' || key == 'A' || key == LV_KEY_ENTER)) {
                const auto hs = scan_.hosts();
                if (list_sel_ < static_cast<int>(hs.size())) {
                    target_ip_ = hs[list_sel_].ip;
                    heard_hosts_ = heard_ports_ = 0;
                    last_fn_ = Fn::PrtScn;
                    if (demo_mode()) scan_.demo(JobKind::PortScan, target_ip_);
                    else scan_.port_scan(target_ip_, key == 'a' || key == 'A' ? 2 : key == 'd' || key == 'D' ? 1 : 0);
                    done_handled_ = false;
                    done_at_ = 0;
                    sfx(velvet::Sfx::Glitch);
                    go(Scr::Run);
                }
            } else if (is_left(key) || is_up(key)) { const int keep = list_sel_; if (list_sel_ > 0) { go(Scr::Detail); list_sel_ = keep - 1; sfx(velvet::Sfx::Move); } }
            else if (is_right(key) || is_down(key)) {
                int n = k == JobKind::PortScan ? static_cast<int>(scan_.ports().size()) : k == JobKind::AirScan ? static_cast<int>(ap_groups(scan_.aps()).size())
                      : k == JobKind::BtScan ? static_cast<int>(scan_.bts().size()) : static_cast<int>(scan_.hosts().size());
                const int keep = list_sel_;
                if (keep + 1 < n) { go(Scr::Detail); list_sel_ = keep + 1; sfx(velvet::Sfx::Move); }
            }
            break;
        }
        case Scr::Live:
            if (key == LV_KEY_ESC) back(Scr::Hw);
            else if (is_up(key)) { list_top_ = std::max(0, list_top_ - 1); }
            else if (is_down(key)) { ++list_top_; }
            break;
        case Scr::Usb: {
            const int n = static_cast<int>(port_devices(hw_sel_).size());
            if (key == LV_KEY_ESC) back(Scr::Hw);
            else if (is_up(key)) move(list_sel_, n, -1);
            else if (is_down(key)) move(list_sel_, n, 1);
            else if (key == LV_KEY_ENTER && n > 0) { const int keep = list_sel_; sfx(velvet::Sfx::Open); go(Scr::UsbDetail); list_sel_ = keep; }
            break;
        }
        case Scr::UsbDetail: {
            const auto ds = port_devices(hw_sel_);
            if (key == LV_KEY_ESC) { const int keep = list_sel_; back(Scr::Usb); list_sel_ = keep; }
            else if (key == LV_KEY_ENTER && list_sel_ < static_cast<int>(ds.size()) && !ds[list_sel_].netdevs.empty()) {
                cur_if_ = ds[list_sel_].netdevs[0];   // a network adapter: its Net Mon
                fn_sel_ = 0;
                sfx(velvet::Sfx::Open);
                go(Scr::Hw);
            }
            break;
        }
        case Scr::Keyb:
            if (key == LV_KEY_ESC) back(Scr::Hw);
            else if (key == LV_KEY_ENTER && gadget_.pc() && !gadget_.hid_ready) {
                keyb_msg_ = "ARMING KEYBOARD...";
                const std::string e = hid_gadget(true);
                keyb_msg_ = e.empty() ? "" : "!! " + e;
                sfx(e.empty() ? velvet::Sfx::ToggleOn : velvet::Sfx::Error);
            }
            break;
        case Scr::About:
            if (key == 'f' || key == 'F') {
                fx_on_ = !fx_on_;
                save_fx(fx_on_);
                sfx(fx_on_ ? velvet::Sfx::ToggleOn : velvet::Sfx::ToggleOff);
            } else {
                back(Scr::Home);
            }
            break;
        case Scr::Mon: {
            const int n = static_cast<int>(mon_st_.nets.size());
            if (mon_pick_) {   // the network picker (L)
                const int pn = static_cast<int>(mon_picks_.size()) + 1;   // row 0: the connected one
                if (key == LV_KEY_ESC || key == 'l' || key == 'L') mon_pick_ = false;
                else if (is_up(key)) move(mon_pick_sel_, pn, -1);
                else if (is_down(key)) move(mon_pick_sel_, pn, 1);
                else if (key == LV_KEY_ENTER && mon_) {
                    mon_pick_ = false;
                    mon_ch_typed_.clear();
                    if (mon_pick_sel_ == 0) {
                        mon_ch_ = 0; save_channel(0);
                        mon_->set_target("", 0);
                        toast("MY NETWORK: ALL FRAMES");
                    } else {
                        const velvet::WsPick& p = mon_picks_[static_cast<size_t>(mon_pick_sel_ - 1)];
                        mon_ch_ = 0;
                        mon_->set_target(p.ssid, p.channel);
                        toast(up(fit(p.ssid, 16)) + (p.joinable ? ": JOINING, ALL FRAMES" : ": CH " + std::to_string(p.channel) + ", ~1 IN 10"));
                    }
                    sfx(velvet::Sfx::ToggleOn);
                }
                break;
            }
            if ((key == 'l' || key == 'L') && mon_ && (mon_st_.builtin || hw_sel_ == HwWlan)) {
                mon_picks_ = mon_->nearby();
                mon_pick_ = true;
                mon_pick_sel_ = 0;
                sfx(velvet::Sfx::Open);
                break;
            }
            if (key == LV_KEY_ESC) { if (mon_) mon_->stop(); mon_rec_ = false; back(Scr::Hw); }
            else if (key == LV_KEY_ENTER && mon_ && mon_st_.phase == velvet::WsPhase::NoAdapter && mon_has_chip_ &&
                     !mon_nexmon_on_ && hw_sel_ == HwWlan) {
                // the built-in chip: put the listening firmware in place (it starts at the next restart)
                mon_->nexmon_switch(true);
                sfx(velvet::Sfx::ToggleOn);
                toast(mon_nexmon_running_ ? "LISTENING FIRMWARE KEPT" : "INSTALLING THE LISTENING FIRMWARE");
            }
            else if ((key == 'n' || key == 'N') && mon_ && mon_has_chip_ && mon_nexmon_on_ &&
                     (mon_st_.phase == velvet::WsPhase::NoAdapter || mon_st_.phase == velvet::WsPhase::Failed || mon_st_.builtin)) {
                // the original firmware back, running again at once (normal Wi-Fi)
                mon_->nexmon_switch(false);
                sfx(velvet::Sfx::ToggleOff);
                toast("MONITOR MODE OFF: ORIGINAL FIRMWARE BACK IN PLACE");
            }
            else if (key >= '0' && key <= '9' && mon_ && mon_ch_typed_.size() < 3) {
                mon_ch_typed_ += static_cast<char>(key);   // a channel number: applied on OK or after a pause
                mon_ch_typed_at_ = t_;
                sfx(velvet::Sfx::Move);
            }
            else if (key == LV_KEY_BACKSPACE && !mon_ch_typed_.empty()) mon_ch_typed_.pop_back();
            else if (key == LV_KEY_ENTER && !mon_ch_typed_.empty()) mon_apply_channel();
            else if ((key == 'r' || key == 'R') && mon_) {
                mon_rec_ = !mon_rec_;
                mon_->set_record(mon_rec_);
                sfx(mon_rec_ ? velvet::Sfx::ToggleOn : velvet::Sfx::ToggleOff);
            }
            else if (is_up(key)) move(list_sel_, n, -1);
            else if (is_down(key)) move(list_sel_, n, 1);
            else if (key == LV_KEY_ENTER && n > 0) { const int keep = list_sel_; sfx(velvet::Sfx::Open); go(Scr::MonDetail); list_sel_ = keep; }
            break;
        }
        case Scr::MonDetail:
            if (key == LV_KEY_ESC) { const int keep = list_sel_; back(Scr::Mon); list_sel_ = keep; }
            else if (is_left(key) || is_up(key)) { if (list_sel_ > 0) { --list_sel_; sfx(velvet::Sfx::Move); } }
            else if (is_right(key) || is_down(key)) { if (list_sel_ + 1 < static_cast<int>(mon_st_.nets.size())) { ++list_sel_; sfx(velvet::Sfx::Move); } }
            break;
    }
    lv_obj_invalidate(canvas_);
    return true;
}

void NetMonUI::handle_key_release(uint32_t key) {
    if (key == LV_KEY_ESC) hold_esc_ = false;
}

// ================================================================ drawing

// A long name on the selected row scrolls (marquee) instead of being cut; others keep the static "~".
// Callers pass ascii() text (one column per char). Sets marquee_on_ so the tick keeps redrawing.
std::string NetMonUI::marq(const std::string& s, int n, bool sel) {
    const int len = static_cast<int>(s.size());
    if (!sel || len <= n) return fit(s, n);
    marquee_on_ = true;
    const std::string pad = s + "   -   ";
    const int period = static_cast<int>(pad.size());
    const int off = static_cast<int>((t_ / 200) % period);
    std::string w;
    for (int i = 0; i < n; ++i) w += pad[(off + i) % period];
    return w;
}

void NetMonUI::draw(lv_layer_t* l) {
    marquee_on_ = false;
    box(l, 0, 0, W, H, kBg);
    // the faint grid and a slow scanline: the screen is always "on"
    for (int x = 0; x < W; x += 16) line(l, x, 15, x, H - 15, kGrid);
    for (int y = 15; y < H - 14; y += 16) line(l, 0, y, W, y, kGrid);
    if (fx_on_ && (scr_ == Scr::Run || scr_ == Scr::Boot)) {
        const int sl = 15 + static_cast<int>((t_ / 28) % (H - 30));
        box(l, 0, sl, W, 1, kBlueDim, LV_OPA_60);
    }

    switch (scr_) {
        case Scr::Boot: draw_boot(l); break;
        case Scr::Home: draw_home(l); break;
        case Scr::Hw: draw_hw(l); break;
        case Scr::Run: draw_run(l); break;
        case Scr::Result: draw_result(l); break;
        case Scr::Detail: draw_detail(l); break;
        case Scr::Live: draw_live(l); break;
        case Scr::Usb: draw_usb(l); break;
        case Scr::UsbDetail: draw_usb_detail(l); break;
        case Scr::Keyb: draw_keyb(l); break;
        case Scr::About: draw_about(l); break;
        case Scr::Mon: draw_mon(l); break;
        case Scr::MonDetail: draw_mon_detail(l); break;
    }
    draw_toast(l);
    if (hold_esc_ && t_ - hold_since_ > 120) {
        cut_fill(l, 96, 72, 128, 24, kInk, 5);
        cut_frame(l, 96, 72, 128, 24, kRed, 5);
        box(l, 100, 90, static_cast<int>(120 * std::min(1.0f, (t_ - hold_since_) / 700.0f)), 3, kRed);
        text_c(l, 160, 74, "HOLD: JACK OUT", F14(), kRed);
    }
    draw_fx(l);
}

// Screen-change glitch: a few displaced horizontal slices in the three colours.
void NetMonUI::draw_fx(lv_layer_t* l) {
    if (!fx_on_ || t_ >= glitch_until_) return;
    const uint32_t seed = t_ / 30;
    for (int i = 0; i < 5; ++i) {
        const uint32_t h = hash(seed * 31 + i);
        const int y = static_cast<int>(h % H), hh = 1 + static_cast<int>((h >> 8) % 5);
        const int x = static_cast<int>((h >> 12) % W), ww = 20 + static_cast<int>((h >> 20) % 120);
        const uint32_t c = i % 3 == 0 ? kRed : i % 3 == 1 ? kBlue : kYel;
        box(l, x - ww / 2, y, ww, hh, c, LV_OPA_70);
    }
}

void NetMonUI::draw_top(lv_layer_t* l, const std::string& crumb) {
    box(l, 0, 0, W, 14, kPanel);
    line(l, 0, 14, W, 14, kYelMid);
    // the small mark
    dots(l, kZ, 3, 3, 1, kYel); dots(l, kN, 10, 3, 1, kRed); dots(l, kM, 17, 3, 1, kBlue);
    // A long title takes the room of the MUTE mark and the hex readout (up to the clock) instead of being cut.
    const std::string title = "//" + crumb;
    const bool wide = title.size() > 29;
    text(l, 26, 1, fit(title, wide ? 36 : 29), F12(), kYel);
    // a ticking hex readout and the clock
    std::time_t tt = std::time(nullptr);
    char clk[8];
    std::strftime(clk, sizeof clk, "%H:%M", std::localtime(&tt));
    text_r(l, W - 3, 1, clk, F12(), kWhite);
    if (wide) return;
    text_r(l, W - 38, 1, "0x" + hex4(hash(t_ / 120)), F12(), kFaint);
    if (scan_.busy() && (t_ / 300) % 2) box(l, W - 80, 4, 6, 6, kRed);
    text(l, W - 112, 1, snd_ && snd_->enabled() ? "SND" : "MUTE", F12(), snd_ && snd_->enabled() ? kBlue : kFaint);
}

void NetMonUI::draw_hints(lv_layer_t* l, const std::vector<std::pair<const char*, const char*>>& items) {
    line(l, 0, H - 14, W, H - 14, kFaint);
    int x = W - 3;
    for (auto it = items.rbegin(); it != items.rend(); ++it) {
        const int w2 = tw(F12(), it->second);
        x -= w2;
        text(l, x, H - 13, it->second, F12(), kGrey);
        x -= 3;
        const int w1 = tw(F12(), it->first) + 6;
        x -= w1;
        cut_fill(l, x, H - 12, w1, 11, kYel, 2);
        text(l, x + 3, H - 13, it->first, F12(), kInk);
        x -= 8;
    }
}

void NetMonUI::draw_toast(lv_layer_t* l) {
    if (toast_.empty() || t_ > toast_until_) return;
    const std::string s = fit(ascii(toast_), 48);
    const int w = std::min(W - 8, tw(F12(), s) + 16);
    const int x = (W - w) / 2;
    const int age = static_cast<int>(t_ - (toast_until_ - 2200));
    const int y = 18 - std::max(0, 6 - age / 20);
    cut_fill(l, x, y, w, 16, kRed, 4);
    text(l, x + 8, y + 2, s, F12(), kInk);
}

// ---------------------------------------------------------------- BOOT
void NetMonUI::draw_boot(lv_layer_t* l) {
    const uint32_t a = t_ - scr_since_;
    // 1) the mark assembles: glitching hard at first, steadier as it settles
    const float g = !fx_on_ ? 0.0f : a < 900 ? 1.0f - a / 900.0f : ((hash(t_ / 70) & 15) == 0 ? 0.4f : 0.0f);
    if (a > 80) logo(l, 160 - 51, 26, 6, t_, g);
    if (a > 500) {
        brackets(l, 98, 18, 124, 58, a < 700 ? kWhite : kYel, 8);
        text_c(l, 160, 82, "ZERO NET MON", F16(), kYel);
    }
    // 2) the boot log types out
    const char* const steps[] = {"NETSTACK", "IFACES", "USB HUB", "RADIO", "AUDIO", "UPLINK"};
    const int shown = std::clamp(static_cast<int>((a - 600) / 220), 0, 6);
    for (int i = 0; i < shown && a > 600; ++i) {
        const int x = 18 + (i % 3) * 98, y = 104 + (i / 3) * 13;
        text(l, x, y, std::string("> ") + steps[i], F12(), kBlue);
        text(l, x + 72, y, "OK", F12(), kYel);
    }
    // 3) the bar
    const int pm = std::clamp(static_cast<int>((a - 300) * 1000 / 1800), 0, 1000);
    seg_bar(l, 18, 136, 284, 8, pm, kRed, kRedDim, t_, pm < 1000);
    char pct[8];
    std::snprintf(pct, sizeof pct, "%03d%%", pm / 10);
    text_r(l, 302, 147, pct, F12(), kYel);
    text(l, 18, 147, "v" ZNM_VERSION "  ANY KEY", F12(), kFaint);
}

// ---------------------------------------------------------------- HOME: the four ports
void NetMonUI::draw_home(lv_layer_t* l) {
    draw_top(l, "HARDWARE");
    // three tiles across; the row slides so the picked one is always on screen
    constexpr int kVis = 3, tw0 = 100, gap = 6, y0 = 22, th = 114;
    if (hw_sel_ < home_top_) home_top_ = hw_sel_;
    if (hw_sel_ >= home_top_ + kVis) home_top_ = hw_sel_ - kVis + 1;
    home_scroll_ += (home_top_ - home_scroll_) * 0.35f;                 // eased, settles in a few frames
    if (std::fabs(home_top_ - home_scroll_) < 0.01f) home_scroll_ = static_cast<float>(home_top_);
    for (int i = 0; i < HwCount; ++i) {
        const HwState& h = hw_[i];
        const bool sel = i == hw_sel_;
        const int x = 4 + static_cast<int>((i - home_scroll_) * (tw0 + gap));
        if (x > W || x + tw0 < 0) continue;
        const int y = y0 - (sel ? 3 : 0);
        const uint32_t edge = h.live ? kRed : h.present ? kRedMid : kFaint;
        cut_fill(l, x, y, tw0, th, sel ? 0x150910 : kPanel, 9);
        cut_frame(l, x, y, tw0, th, sel ? kYel : edge, 9, sel ? 2 : 1);
        if (sel) {

            tri(l, x + tw0 / 2 - 5, y + th + 4, x + tw0 / 2 + 5, y + th + 4, x + tw0 / 2, y + th - 1, kYel);
        }
        const int cx = x + tw0 / 2;
        const uint32_t ic = h.live ? kRed : h.present ? kGrey : kFaint;
        // icon left, name and kind right of it
        const int icx = x + 22, icy = y + 22;
        if (i == HwEth) icon_eth(l, icx, icy, ic);
        else if (i == HwWlan) icon_wifi(l, icx, icy, ic, h.live ? t_ : 0);
        else if (i == HwBt) icon_bt(l, icx, icy, ic, h.live ? t_ : 0);
        else if (i == HwUsbA) icon_usba(l, icx, icy, ic);
        else icon_usbc(l, icx, icy, ic);
        text(l, x + 42, y + 8, kHwName[i], F16(), sel ? kYel : kWhite);
        text(l, x + 42, y + 25, kHwSub[i], F12(), kFaint);
        line(l, x + 6, y + 42, x + tw0 - 6, y + 42, kFaint);
        text_c(l, cx, y + 46, fit(h.line1, 15), F12(), h.live ? kRed : kGrey);
        text_c(l, cx, y + 60, fit(h.line2, 15), F12(), kBlue);
        text_c(l, cx, y + 74, fit(h.line3, 15), F12(), kWhite);
        text_c(l, cx, y + 88, fit(h.line4, 15), F12(), kGrey);
        if (h.live) box(l, x + tw0 - 10, y + 5, 4, 4, (t_ / 400) % 2 ? kRed : kRedDim);
    }
    // more tiles off either edge: arrows, and dots for where the row is
    if (home_top_ > 0) tri(l, 1, 79, 6, 72, 6, 86, (t_ / 300) % 2 ? kYel : kYelMid);
    if (home_top_ + kVis < HwCount) tri(l, W - 2, 79, W - 7, 72, W - 7, 86, (t_ / 300) % 2 ? kYel : kYelMid);
    for (int i = 0; i < HwCount; ++i) box(l, 136 + i * 10, 143, 6, 3, i == hw_sel_ ? kYel : i >= home_top_ && i < home_top_ + kVis ? kYelMid : kFaint);
    int live = 0;
    for (const auto& h : hw_) live += h.live;
    char st[64];
    std::snprintf(st, sizeof st, "%d PORTS // %d LIVE", static_cast<int>(HwCount), live);
    text(l, 4, H - 13, st, F12(), kRed);
    draw_hints(l, {{"<>", "PORT"}, {"OK", "OPEN"}, {"M", "SOUND"}, {"I", "INFO"}});
}

// ---------------------------------------------------------------- one port's functions
void NetMonUI::draw_hw(lv_layer_t* l) {
    const auto fs = functions();
    if (fn_sel_ >= static_cast<int>(fs.size())) fn_sel_ = 0;
    draw_top(l, std::string(kHwName[hw_sel_]) + (cur_if_.empty() ? "" : " > " + up(cur_if_)));
    // left: the functions
    const int lx = 4, ly = 19;
    for (size_t i = 0; i < fs.size(); ++i) {
        const int y = ly + static_cast<int>(i) * 17;
        const bool sel = static_cast<int>(i) == fn_sel_;
        const bool red = fs[i] == Fn::Keyb || fs[i] == Fn::PcLink;
        const uint32_t c = red ? kRed : fs[i] == Fn::PrtAnl || fs[i] == Fn::UsbScn ? kYel : kBlue;
        if (sel) {
            const int jx = t_ < glitch_until_ ? static_cast<int>(hash(t_) % 5) - 2 : 0;
            cut_fill(l, lx + jx, y, 104, 15, kYel, 4);
            text(l, lx + 6 + jx, y, std::string(fn_name(fs[i])), F14(), kInk);
            if (fs[i] == Fn::MonMode) text_r(l, lx + 100, y + 1, mon_mode_word(), F12(), kInk);
            else text_r(l, lx + 100, y + 1, ">", F14(), kInk);
        } else {
            box(l, lx, y + 3, 2, 9, c);
            text(l, lx + 6, y, fn_name(fs[i]), F14(), c);
            if (fs[i] == Fn::MonMode)
                text_r(l, lx + 100, y + 1, mon_mode_word(), F12(), mon_nexmon_on_ != mon_nexmon_running_ ? kYel : mon_nexmon_on_ ? kBlue : kGrey);
        }
    }
    if (fs.empty()) {
        text(l, lx, ly, "NO FUNCTIONS", F14(), kGrey);
        text(l, lx, ly + 16, hw_sel_ == HwEth ? "No Ethernet chip" : "Nothing here yet", F12(), kFaint);
    }
    // right: the device behind the port
    const int rx = 114, ry = 19, rw = 202, rh = 120;
    cut_frame(l, rx, ry, rw, rh, kFaint, 8);
    Iface i;
    const bool have = !cur_if_.empty() && find_if(cur_if_, i);
    if (have) {
        text(l, rx + 8, ry + 4, up(i.name), F16(), kRed);
        text_r(l, rx + rw - 8, ry + 6, i.carrier || !i.ip.empty() ? "LINK UP" : "NO LINK", F12(), i.carrier || !i.ip.empty() ? kRed : kGrey);
        const std::pair<const char*, std::string> rows[] = {
            {"ADDR", i.ip.empty() ? "-" : i.ip + "/" + std::to_string(i.prefix)},
            {"MAC", i.mac},
            {"DRV", i.driver.empty() ? "-" : i.driver},
            {"LINK", i.wireless ? std::string("802.11 ") + (i.usb ? "USB" : "SDIO") : (i.speed > 0 ? std::to_string(i.speed) + "M " + up(i.duplex) : "-")},
            {"RX/TX", fmt_bytes(i.rx) + " / " + fmt_bytes(i.tx)},
        };
        const bool hint = i.ip.empty() && (hw_sel_ == HwUsbA || hw_sel_ == HwUsbC);   // shown in the last row
        int y = ry + 24;
        for (const auto& r : rows) {
            if (hint && &r == &rows[4]) break;
            text(l, rx + 8, y, r.first, F12(), kYelMid);
            text(l, rx + 50, y, fit(r.second, 24), F12(), kWhite);
            y += 13;
        }
    } else if (hw_sel_ == HwBt) {
        text(l, rx + 8, ry + 4, "BLUETOOTH", F16(), bts_hw_.empty() ? kGrey : kRed);
        text_r(l, rx + rw - 8, ry + 6, std::to_string(bts_hw_.size()) + " RADIO", F12(), bts_hw_.empty() ? kGrey : kRed);
        int y = ry + 24;
        for (const auto& a : bts_hw_) {
            text(l, rx + 8, y, up(a.hci), F12(), kYelMid);
            text(l, rx + 50, y, fit(a.bus == "USB" ? "USB dongle  " + a.driver : "built-in  " + a.driver, 24), F12(), kWhite);
            y += 13;
        }
        if (bts_hw_.empty()) text(l, rx + 8, y, "No Bluetooth controller.", F12(), kFaint);
        text(l, rx + 8, ry + 54, "Scans with the default radio.", F12(), kFaint);
        text(l, rx + 8, ry + 67, "Trackers flash red.", F12(), kFaint);
    } else if (hw_sel_ == HwUsbA || hw_sel_ == HwUsbC) {
        const auto ds = port_devices(hw_sel_);
        text(l, rx + 8, ry + 4, kHwName[hw_sel_], F16(), ds.empty() ? kGrey : kRed);
        text_r(l, rx + rw - 8, ry + 6, std::to_string(ds.size()) + " DEV", F12(), ds.empty() ? kGrey : kRed);
        int y = ry + 24;
        for (size_t k = 0; k < ds.size() && k < 4; ++k, y += 13) {
            text(l, rx + 8, y, "P" + std::to_string(ds[k].port), F12(), kYelMid);
            text(l, rx + 30, y, fit(up(ds[k].cls) + " " + ds[k].product, 27), F12(), kWhite);
        }
        if (ds.empty()) text(l, rx + 8, y, "PLUG SOMETHING IN", F12(), kFaint);
        if (hw_sel_ == HwUsbC) {
            const bool pc = gadget_.pc();
            text(l, rx + 8, ry + 82, "DEVICE PORT", F12(), kYelMid);
            text(l, rx + 90, ry + 82, gadget_.udc.empty() ? "NONE" : pc ? "PC LINKED" : up(gadget_.state), F12(), pc ? kRed : kGrey);
        }
    } else {
        text(l, rx + 8, ry + 4, kHwName[hw_sel_], F16(), kGrey);
        text(l, rx + 8, ry + 26, hw_sel_ == HwEth ? "No cable or no chip." : "No radio.", F12(), kFaint);
    }
    if (have && i.ip.empty() && (hw_sel_ == HwUsbA || hw_sel_ == HwUsbC))
        text(l, rx + 8, ry + 24 + 4 * 13, i.wireless ? "NOT JOINED: AIRSCN works" : "NO ADDRESS: plug a network in", F12(), kYel);
    if (!fs.empty()) {
        const std::string d = fs[fn_sel_] != Fn::MonMode ? std::string(fn_desc(fs[fn_sel_]))
                            : mon_nexmon_on_ != mon_nexmon_running_ ? std::string("Restart the CardputerZero to apply")
                            : mon_nexmon_on_ ? std::string("ON: MONSCN listens on 1 channel") : std::string("OK: listen-only monitor mode");
        auto lines = wrap_words(d, 32);
        if (lines.size() > 2) { lines.resize(2); lines[1] = fit(lines[1] + " ...", 32); }
        for (size_t k = 0; k < lines.size(); ++k)
            text(l, rx + 8, ry + rh - 16 - 12 * static_cast<int>(lines.size() - 1 - k), lines[k], F12(), kBlue);
    }
    draw_hints(l, {{"^v", "PICK"}, {"OK", "RUN"}, {"ESC", "BACK"}});
}

// ---------------------------------------------------------------- RUN: the scan, live
void NetMonUI::draw_run(lv_layer_t* l) {
    const JobKind k = scan_.kind();
    const char* nm = k == JobKind::NetScan ? "NETSCN" : k == JobKind::SubScan ? "SUBSCN" : k == JobKind::PortScan ? "PRTSCN" : k == JobKind::BtScan ? "BTSCN" : "AIRSCN";
    draw_top(l, std::string(nm) + " > " + scan_.target());
    const bool busy = scan_.busy();
    const int pm = scan_.progress();

    // left: the picture of the scan
    const int ax = 4, ay = 18, aw = 132, ah = 118;
    cut_frame(l, ax, ay, aw, ah, kBlueMid, 8);
    if (k == JobKind::SubScan) {
        // radar: a sweeping beam, blips at angle = last octet, distance = reply time
        const int cx = ax + aw / 2, cy = ay + ah / 2, r = 54;
        for (int rr = 18; rr <= r; rr += 18) {
            ring(l, cx, cy, rr, kBlueDim);
        }
        line(l, cx - r, cy, cx + r, cy, kBlueDim);
        line(l, cx, cy - r, cx, cy + r, kBlueDim);
        const float ang = (t_ % 2400) / 2400.0f * 6.2832f;
        for (int s = 0; s < 6; ++s) {
            const float aa = ang - s * 0.07f;
            line(l, cx, cy, cx + static_cast<int>(std::cos(aa) * r), cy + static_cast<int>(std::sin(aa) * r), s == 0 ? kBlue : kBlueMid, 1,
                 static_cast<lv_opa_t>(255 - s * 40));
        }
        for (const auto& h : scan_.hosts()) {
            if (h.self) { box(l, cx - 2, cy - 2, 5, 5, kYel); continue; }
            const int oct = std::atoi(h.ip.substr(h.ip.rfind('.') + 1).c_str());
            const float a2 = oct / 256.0f * 6.2832f;
            const float d = h.rtt < 0 ? 0.85f : std::clamp(0.3f + static_cast<float>(h.rtt) / 60.0f, 0.3f, 0.95f);
            const int bx = cx + static_cast<int>(std::cos(a2) * r * d), by = cy + static_cast<int>(std::sin(a2) * r * d);
            const uint32_t age = t_ - h.seen_ms;
            const uint32_t c = h.gw ? kYel : kRed;
            box(l, bx - 2, by - 2, 4, 4, c);
            if (age < 600) {   // a ring grows out of a new blip
                ring(l, bx, by, 3 + age / 60, c, static_cast<lv_opa_t>(255 - age * 255 / 600));
            }
        }
        text(l, ax + 6, ay + ah - 14, std::to_string(scan_.hosts().size()) + " NODES", F12(), kRed);
    } else if (k == JobKind::PortScan) {
        // the port grid: one cell per probe; lit as tried, red where open
        const int total = std::max(1, scan_.total()), done = scan_.probed();
        const int cols = 16, rows = std::min(10, (total + cols - 1) / cols);
        const int cw = 7, chh = 8;
        const int per = std::max(1, (total + cols * rows - 1) / (cols * rows));
        const auto ps = scan_.ports();
        for (int c = 0; c < cols * rows; ++c) {
            const int x = ax + 9 + (c % cols) * cw, y = ay + 8 + (c / cols) * (chh + 1);
            const bool tried = c * per < done;
            box(l, x, y, cw - 2, chh, tried ? kBlueDim : kGrid);
        }
        for (size_t i = 0; i < ps.size(); ++i) {
            const int c = static_cast<int>(i * 37 % static_cast<size_t>(cols * rows));
            const int x = ax + 9 + (c % cols) * cw, y = ay + 8 + (c / cols) * (chh + 1);
            box(l, x, y, cw - 2, chh, (t_ / 200 + i) % 3 ? kRed : kYel);
        }
        text(l, ax + 6, ay + ah - 26, std::to_string(done) + "/" + std::to_string(total) + " PROBED", F12(), kBlue);
        text(l, ax + 6, ay + ah - 14, std::to_string(ps.size()) + " OPEN", F12(), kRed);
    } else if (k == JobKind::BtScan) {
        // sonar: rings pulse out; each device sits at a distance set by its signal
        const int cx = ax + aw / 2, cy = ay + ah / 2 - 4, r = 52;
        for (int i = 0; i < 3; ++i) {
            const int rr = static_cast<int>((t_ / 12 + i * 18) % 54);
            ring(l, cx, cy, std::max(1, rr), kBlue, static_cast<lv_opa_t>(std::max(0, 200 - rr * 3)));
        }
        box(l, cx - 2, cy - 2, 5, 5, kYel);
        for (const auto& d : scan_.bts()) {
            uint32_t hsh = 0;
            for (char ch : d.addr) hsh = hsh * 31 + static_cast<unsigned char>(ch);
            const float a2 = (hsh % 360) / 57.3f;
            const float dist = std::clamp((-d.rssi - 40) / 55.0f, 0.15f, 1.0f);
            const int bx = cx + static_cast<int>(std::cos(a2) * r * dist), by = cy + static_cast<int>(std::sin(a2) * r * dist);
            const uint32_t c = d.tracker ? ((t_ / 200) % 2 ? kRed : kYel) : d.paired ? kYel : kRed;
            box(l, bx - 2, by - 2, 5, 5, c);
        }
        text(l, ax + 6, ay + ah - 14, std::to_string(scan_.bts().size()) + " DEVICES", F12(), kRed);
    } else if (k == JobKind::NetScan) {
        // the pipeline: each stage a node that fills as the scan passes it
        const char* const st[] = {"LINK", "RADIO", "GATEWAY", "DNS", "UPLINK", "PORTAL"};
        const int marks[] = {0, 150, 300, 450, 600, 750};
        for (int i = 0; i < 6; ++i) {
            const int y = ay + 8 + i * 18;
            const bool past = pm > marks[i] + 100 || (!busy && pm >= 1000);
            const bool here = !past && pm >= marks[i];
            const uint32_t c = past ? kBlue : here ? ((t_ / 150) % 2 ? kYel : kYelMid) : kFaint;
            cut_fill(l, ax + 8, y, 10, 10, c, 3);
            if (i < 5) line(l, ax + 13, y + 10, ax + 13, y + 18, past ? kBlueMid : kFaint);
            text(l, ax + 24, y - 1, st[i], F12(), c);
            if (here) text_r(l, ax + aw - 8, y - 1, std::string(1 + (t_ / 200) % 3, '.'), F12(), kYel);
        }
    } else {
        // the air: noise bars that settle into the channel picture
        const auto aps = scan_.aps();
        int per[14] = {};
        for (const auto& a : aps) if (a.chan >= 1 && a.chan <= 13) per[a.chan]++;
        for (int c = 1; c <= 13; ++c) {
            const int x = ax + 6 + (c - 1) * 9;
            int hgt = busy ? 6 + static_cast<int>(hash(t_ / 80 + c * 17) % 60) : 4 + per[c] * 12;
            hgt = std::min(hgt, ah - 30);
            box(l, x, ay + ah - 18 - hgt, 7, hgt, busy ? kBlueMid : per[c] ? kBlue : kFaint);
        }
        text(l, ax + 6, ay + ah - 14, busy ? "LISTENING" : std::to_string(aps.size()) + " NETS", F12(), busy ? kYel : kRed);
    }

    // right: the log, newest line typing out
    const int lx = 142, ly = 18;
    const auto lg = scan_.log();
    const int rows = 8;
    const int first = std::max(0, static_cast<int>(lg.size()) - rows);
    for (int i = first, r = 0; i < static_cast<int>(lg.size()); ++i, ++r) {
        std::string s = fit(ascii(lg[i]), 29);
        const bool last = i == static_cast<int>(lg.size()) - 1;
        if (last && busy) {
            s = u8prefix(s, static_cast<size_t>((t_ / 18) % 64)) + ((t_ / 250) % 2 ? "_" : "");
        }
        const uint32_t c = s.rfind("!!", 0) == 0 ? kRed : s.rfind(">", 0) == 0 ? kYel : s.rfind("//", 0) == 0 ? kRed : s.rfind("  +", 0) == 0 || s.rfind("  OPEN", 0) == 0 ? kRed : kBlue;
        text(l, lx, ly + r * 13, s, F12(), c);
    }

    // bottom: stage, percent, bar
    const std::string err = scan_.error();
    if (!err.empty() && !busy) {
        cut_fill(l, 142, 122, 174, 14, kRed, 4);
        text(l, 147, 122, fit(ascii(err), 27), F12(), kInk);
    }
    char pct[8];
    std::snprintf(pct, sizeof pct, "%03d", busy ? std::clamp(pm / 10, 0, 99) : 100);
    text(l, 4, 138, busy ? up(scan_.stage()) : (err.empty() ? "COMPLETE" : "FAILED"), F12(), busy ? kYel : err.empty() ? kRed : kRed);
    text_r(l, W - 4, 136, std::string(pct) + "%", F14(), kYel);
    if (busy && pm == 0) sweep_bar(l, 4, 151, 270, 5, kBlue, kBlueDim, t_);
    else seg_bar(l, 4, 151, 270, 5, busy ? pm : 1000, busy ? kBlue : kRed, kBlueDim, t_, busy);
    box(l, 0, H - 9, W, 9, kBg);
    text(l, 4, H - 12, busy ? "ESC ABORT" : "OK RESULTS   ESC BACK", F12(), kFaint);
}

// ---------------------------------------------------------------- RESULT lists
void NetMonUI::draw_result(lv_layer_t* l) {
    const JobKind k = scan_.kind();
    if (k == JobKind::NetScan) {
        const NetInfo n = scan_.net();
        draw_top(l, "NETSCN > " + up(n.iface) + (detail_page_ ? " 2/2" : " 1/2"));
        std::vector<std::pair<std::string, std::string>> rows;
        if (detail_page_ == 0) {
            rows = {{"ADDR", n.ip.empty() ? "-" : n.ip + "/" + std::to_string(n.prefix)},
                    {"MASK", n.mask.empty() ? "-" : n.mask},
                    {"GATEWAY", n.gw.empty() ? "-" : n.gw},
                    {"GW MAC", n.gw_mac.empty() ? "-" : n.gw_mac + (n.gw_vendor.empty() ? "" : " " + n.gw_vendor)},
                    {"DNS", n.dns.empty() ? "-" : n.dns[0] + (n.dns.size() > 1 ? " +" + std::to_string(n.dns.size() - 1) : "")},
                    {"GW RTT", n.gw_ms < 0 ? "-" : std::to_string(static_cast<int>(n.gw_ms + .5)) + " ms"},
                    {"WAN RTT", n.wan_ms < 0 ? "-" : std::to_string(static_cast<int>(n.wan_ms + .5)) + " ms (1.1.1.1)"},
                    {"DNS T", n.dns_ms < 0 ? "-" : std::to_string(static_cast<int>(n.dns_ms + .5)) + " ms"}};
        } else {
            rows = {{"SSID", n.wifi ? (n.ssid.empty() ? "?" : n.ssid) : "(wired)"},
                    {"BSSID", n.bssid.empty() ? "-" : n.bssid + (n.bssid_vendor.empty() ? "" : " " + n.bssid_vendor)},
                    {"CHAN", n.chan ? std::to_string(n.chan) + "  " + std::to_string(n.freq) + " MHz " + n.band : "-"},
                    {"SIGNAL", n.signal ? std::to_string(n.signal) + " dBm" + (n.quality ? "  " + std::to_string(n.quality) + "%" : "") : "-"},
                    {"RATE", n.bitrate > 0 ? std::to_string(static_cast<int>(n.bitrate)) + " Mbit/s" : "-"},
                    {"CRYPT", n.security.empty() ? "-" : n.security},
                    {"IPV6", n.public_v6.empty() ? (n.ip6.empty() ? "none" : "link-local only") : n.public_v6},
                    {"MAC", n.mac}};
        }
        int y = 18;
        for (const auto& r : rows) {
            text(l, 6, y, r.first, F12(), kYelMid);
            text(l, 62, y, fit(ascii(r.second), 38), F12(), kWhite);
            y += 13;
        }
        // the verdict panel
        const bool ok = n.portal == "ONLINE";
        const uint32_t c = ok ? kBlue : kRed;
        cut_fill(l, 4, 124, 312, 18, ok ? kBlueDim : kRedDim, 5);
        cut_frame(l, 4, 124, 312, 18, c, 5);
        std::string v = n.portal.empty() ? "UNKNOWN" : n.portal;
        if (!n.portal_host.empty()) v += " > " + n.portal_host;
        if (detail_page_ == 1 && !n.sec_note.empty()) v = n.sec_note;
        text(l, 10, 126, fit(up(ascii(v)), 48), F12(), c);
        draw_hints(l, {{"^v", "PAGE"}, {"R", "AGAIN"}, {"ESC", "BACK"}});
        return;
    }
    const int rows = 8, rh = 15, y0 = 18;
    auto scroll = [&](int n) {
        list_sel_ = std::clamp(list_sel_, 0, std::max(0, n - 1));
        if (list_sel_ < list_top_) list_top_ = list_sel_;
        if (list_sel_ >= list_top_ + rows) list_top_ = list_sel_ - rows + 1;
    };
    auto row_bg = [&](int r, bool sel) {
        const int y = y0 + r * rh;
        if (sel) { cut_fill(l, 2, y, W - 4, rh - 1, kYel, 4); }
        else if (r % 2) box(l, 2, y, W - 4, rh - 1, kPanel);
        return y;
    };
    if (k == JobKind::SubScan) {
        const auto hs = scan_.hosts();
        draw_top(l, "SUBSCN > " + std::to_string(hs.size()) + " NODES");
        scroll(static_cast<int>(hs.size()));
        for (int r = 0; r < rows && list_top_ + r < static_cast<int>(hs.size()); ++r) {
            const Host& h = hs[list_top_ + r];
            const bool sel = list_top_ + r == list_sel_;
            const int y = row_bg(r, sel);
            const uint32_t a = sel ? kInk : h.self || h.gw ? kYel : kRed, b = sel ? kInk : kBlue, c = sel ? kInk : kGrey;
            text(l, 6, y + 1, h.ip, F12(), a);
            const std::string who = !h.name.empty() ? h.name : !h.vendor.empty() ? h.vendor : h.random_mac ? "private MAC" : h.mac.empty() ? "?" : h.mac;
            text(l, 100, y + 1, marq(ascii(who), 17, sel), F12(), b);
            text_r(l, W - 6, y + 1, fit(h.guess, 14), F12(), c);
        }
        if (hs.empty()) text(l, 8, 24, "NO NODES FOUND", F14(), kGrey);
        draw_hints(l, {{"OK", "NODE"}, {"R", "AGAIN"}, {"ESC", "BACK"}});
    } else if (k == JobKind::PortScan) {
        const auto ps = scan_.ports();
        draw_top(l, "PRTANL > " + scan_.target() + " " + std::to_string(ps.size()) + " OPEN");
        scroll(static_cast<int>(ps.size()));
        for (int r = 0; r < rows && list_top_ + r < static_cast<int>(ps.size()); ++r) {
            const PortRes& p = ps[list_top_ + r];
            const bool sel = list_top_ + r == list_sel_;
            const int y = row_bg(r, sel);
            const PortDoc* d = port_doc(p.port);
            const int risk = p.risk >= 0 ? p.risk : d ? d->risk : 1;
            text(l, 6, y + 1, std::to_string(p.port), F12(), sel ? kInk : kYel);
            text(l, 50, y + 1, fit(p.svc.empty() ? service_name(p.port) : p.svc, 11), F12(), sel ? kInk : kBlue);
            text(l, 124, y + 1, fit(ascii(!p.http_title.empty() ? p.http_title : !p.http_server.empty() ? p.http_server : p.banner), 24), F12(), sel ? kInk : kGrey);
            cut_fill(l, W - 40, y + 2, 34, 10, sel ? kInk : risk_col(risk), 2);
            text_c(l, W - 23, y + 1, risk_word(risk), F12(), sel ? kYel : kInk);
        }
        if (ps.empty()) text(l, 8, 24, "NO OPEN PORTS", F14(), kGrey);
        draw_hints(l, {{"OK", "ANALYSE"}, {"R", "AGAIN"}, {"ESC", "BACK"}});
    } else if (k == JobKind::BtScan) {
        const auto bs = scan_.bts();
        int tr = 0;
        for (const auto& d : bs) tr += d.tracker;
        draw_top(l, "BTSCN > " + std::to_string(bs.size()) + " DEVICES" + (tr ? " / " + std::to_string(tr) + (tr == 1 ? " TRACKER" : " TRACKERS") : ""));
        scroll(static_cast<int>(bs.size()));
        for (int r = 0; r < rows && list_top_ + r < static_cast<int>(bs.size()); ++r) {
            const BtDev& d = bs[list_top_ + r];
            const bool sel = list_top_ + r == list_sel_;
            const int y = row_bg(r, sel);
            const int pct = std::clamp((d.rssi + 100) * 2, 0, 100);
            signal_bars(l, 6, y + 1, pct, sel ? kInk : kRed);
            text(l, 30, y + 1, fit(ascii(d.name.empty() ? d.addr : d.name), 18), F12(), sel ? kInk : d.paired ? kYel : kWhite);
            text(l, 146, y + 1, fit(d.kind, 20), F12(), sel ? kInk : d.tracker ? kRed : kBlue);
            text_r(l, W - 6, y + 1, std::to_string(d.rssi) + "dBm", F12(), sel ? kInk : kGrey);
        }
        if (bs.empty()) text(l, 8, 24, "NOTHING HEARD", F14(), kGrey);
        draw_hints(l, {{"OK", "DEVICE"}, {"R", "AGAIN"}, {"ESC", "BACK"}});
    } else if (k == JobKind::AirScan) {
        const auto gs = ap_groups(scan_.aps());
        draw_top(l, "AIRSCN > " + std::to_string(gs.size()) + " NETWORKS");
        scroll(static_cast<int>(gs.size()));
        for (int r = 0; r < rows && list_top_ + r < static_cast<int>(gs.size()); ++r) {
            const std::vector<Ap>& g = gs[list_top_ + r];
            const Ap& a = g[0];
            const bool sel = list_top_ + r == list_sel_;
            const int y = row_bg(r, sel);
            signal_bars(l, 6, y + 1, a.signal, sel ? kInk : kRed);
            const bool many = g.size() > 1;
            text(l, 30, y + 1, fit(ascii(a.hidden ? "<hidden>" : a.ssid), many ? 14 : 18), F12(), sel ? kInk : ap_inuse(g) ? kYel : kWhite);
            if (many) text_r(l, 142, y + 1, "x" + std::to_string(g.size()), F12(), sel ? kInk : kBlue);
            text(l, 146, y + 1, "CH" + std::to_string(a.chan), F12(), sel ? kInk : kBlue);
            text(l, 184, y + 1, fit(a.auth, 9), F12(), sel ? kInk : risk_col(ap_worst(g)));
            text_r(l, W - 6, y + 1, std::to_string(a.signal) + "%", F12(), sel ? kInk : kGrey);
        }
        if (gs.empty()) text(l, 8, 24, "NOTHING HEARD", F14(), kGrey);
        draw_hints(l, {{"OK", "NETWORK"}, {"R", "AGAIN"}, {"ESC", "BACK"}});
    }
}

// ---------------------------------------------------------------- DETAIL: one host / port / network
void NetMonUI::draw_detail(lv_layer_t* l) {
    const JobKind k = scan_.kind();
    const uint32_t a = t_ - scr_since_;
    auto kv = [&](int y, const char* key, const std::string& val, uint32_t c = kWhite) {
        text(l, 8, y, key, F12(), kYelMid);
        text(l, 66, y, marq(ascii(val), 41, true), F12(), c);   // overflowing values auto-scroll
    };
    if (k == JobKind::SubScan) {
        const auto hs = scan_.hosts();
        if (list_sel_ >= static_cast<int>(hs.size())) return;
        const Host& h = hs[list_sel_];
        draw_top(l, "NODE > " + h.ip);
        text(l, 8, 18, marq(ascii(h.name.empty() ? h.ip : h.name), 26, true), F18(), h.gw || h.self ? kYel : kRed);
        text_r(l, W - 8, 21, h.guess, F12(), kBlue);
        brackets(l, 4, 16, W - 8, 24, kYelMid, 5);
        kv(46, "ADDRESS", h.ip);
        kv(59, "MAC", h.mac.empty() ? "-" : h.mac + (h.random_mac ? " (private)" : ""));
        kv(72, "MAKER", h.vendor.empty() ? "unknown" : h.vendor);
        kv(85, "FOUND BY", up(h.how) + (h.rtt >= 0 ? "  " + std::to_string(static_cast<int>(h.rtt + .5)) + " ms" : ""));
        std::string ps;
        for (int p : h.ports) ps += std::to_string(p) + "/" + service_name(p) + " ";
        kv(98, "PORTS", ps.empty() ? "none of the usual" : ps, kRed);
        draw_hints(l, {{"P", "SCAN"}, {"D", "DEEP"}, {"A", "ALL"}, {"<>", "NEXT"}});
    } else if (k == JobKind::PortScan) {
        const auto ps = scan_.ports();
        if (list_sel_ >= static_cast<int>(ps.size())) return;
        const PortRes& p = ps[list_sel_];
        const PortDoc* d = p.svc == "ADB" ? port_doc(5555) : port_doc(p.port);
        const int risk = p.risk >= 0 ? p.risk : d ? d->risk : 1;
        draw_top(l, "PRTANL > " + scan_.target() + ":" + std::to_string(p.port));
        // the big port number counts up into place
        const int shown = a < 400 ? static_cast<int>(p.port * a / 400) : p.port;
        text(l, 8, 18, std::to_string(shown), F18(), kYel);
        text(l, 8 + tw(F18(), std::to_string(p.port)) + 8, 21, (p.svc.empty() ? service_name(p.port) : p.svc) + "/TCP", F14(), kBlue);
        // the risk meter: four blocks
        text(l, 216, 21, "RISK", F12(), kYelMid);
        for (int i = 0; i < 4; ++i) cut_fill(l, 246 + i * 17, 22, 15, 9, i <= risk ? risk_col(risk) : kFaint, 2);
        line(l, 4, 38, W - 4, 38, kFaint);
        int y = 42;
        const std::string what = d ? d->what : "Not in the built-in list. Look at the banner.";
        for (size_t s = 0; s < what.size() && y < 70; s += 50, y += 13) text(l, 8, y, what.substr(s, 50), F12(), kWhite);
        if (d) {
            const std::string note = d->note;
            for (size_t s = 0; s < note.size(); ) {           // wrap at a space, 50 columns
                size_t e = std::min(note.size(), s + 50);
                if (e < note.size()) { const size_t sp = note.rfind(' ', e); if (sp != std::string::npos && sp > s) e = sp; }
                text(l, 8, y, note.substr(s, e - s), F12(), risk_col(risk));
                y += 13;
                s = e + (e < note.size() && note[e] == ' ' ? 1 : 0);
            }
            y += 2;
        }
        kv(y, "BANNER", p.banner.empty() ? "(said nothing)" : p.banner, kBlue); y += 13;
        if (!p.http_server.empty()) { kv(y, "SERVER", p.http_server, kBlue); y += 13; }
        if (!p.http_title.empty()) { kv(y, "TITLE", p.http_title, kBlue); y += 13; }
        if (!p.http_loc.empty() && y < 140) { kv(y, "REDIRECT", p.http_loc, kBlue); y += 13; }
        if (y < 140) kv(y, "CONNECT", std::to_string(static_cast<int>(p.ms + .5)) + " ms", kGrey);
        draw_hints(l, {{"<>", "NEXT PORT"}, {"ESC", "BACK"}});
    } else if (k == JobKind::BtScan) {
        const auto bs = scan_.bts();
        if (list_sel_ >= static_cast<int>(bs.size())) return;
        const BtDev& d = bs[list_sel_];
        draw_top(l, "BT DEVICE > " + d.addr);
        text(l, 8, 18, marq(ascii(d.name.empty() ? "<no name>" : d.name), 24, true), F18(), d.tracker ? kRed : d.paired ? kYel : kRed);
        const int pct = std::clamp((d.rssi + 100) * 2, 0, 100);
        signal_bars(l, W - 30, 21, pct, kRed);
        brackets(l, 4, 16, W - 8, 24, d.tracker && (t_ / 300) % 2 ? kRed : kYelMid, 5);
        kv(44, "ADDRESS", d.addr + " (" + d.addr_type + ")");
        kv(57, "KIND", d.kind + (d.classic && d.le ? "  CLASSIC+LE" : d.classic ? "  CLASSIC" : "  LE"), d.tracker ? kRed : kBlue);
        kv(70, "MAKER", d.maker.empty() ? (d.rand_addr ? "hidden (private address)" : "unknown") : d.maker);
        kv(83, "SIGNAL", std::to_string(d.rssi) + " dBm" + (d.tx_power > -999 ? "  tx " + std::to_string(d.tx_power) : "") +
                         (d.rssi > -55 ? "  (very close)" : d.rssi > -70 ? "  (same room)" : "  (further)"));
        std::string sv;
        for (const auto& x : d.services) sv += x + ", ";
        if (sv.size() > 2) sv.resize(sv.size() - 2);
        kv(96, "SERVICES", sv.empty() ? "none advertised" : sv, kBlue);
        kv(109, "STATE", std::string(d.connected ? "CONNECTED " : "") + (d.paired ? "PAIRED " : "") + (d.trusted ? "TRUSTED" : "") +
                        (!d.connected && !d.paired && !d.trusted ? "not paired" : ""));
        cut_fill(l, 4, 124, 312, 16, d.tracker ? kRedDim : kBlueDim, 4);
        text(l, 10, 125, fit(up(d.note), 48), F12(), d.tracker ? kRed : kBlue);
        draw_hints(l, {{"<>", "NEXT"}, {"ESC", "BACK"}});
    } else if (k == JobKind::AirScan) {
        const auto gs = ap_groups(scan_.aps());
        if (list_sel_ >= static_cast<int>(gs.size())) return;
        const std::vector<Ap>& g = gs[list_sel_];
        const int n = static_cast<int>(g.size());
        const bool many = n > 1;
        const std::string name = ascii(g[0].hidden ? "<hidden SSID>" : g[0].ssid);
        if (many && ap_view_ == 1) {   // the access points behind the name, opened out
            draw_top(l, "NETWORK > " + std::to_string(n) + " ACCESS POINTS");
            text(l, 8, 18, fit(name, 26), F18(), ap_inuse(g) ? kYel : kRed);
            brackets(l, 4, 16, W - 8, 24, kYelMid, 5);
            const int vis = 7, rh = 13, y0 = 42;
            ap_sub_ = std::clamp(ap_sub_, 0, n - 1);
            if (ap_sub_ < ap_top_) ap_top_ = ap_sub_;
            if (ap_sub_ >= ap_top_ + vis) ap_top_ = ap_sub_ - vis + 1;
            // rows slide open one after another
            const int open = std::min(vis, 1 + static_cast<int>(a / 40));
            for (int r = 0; r < open && ap_top_ + r < n; ++r) {
                const Ap& x = g[ap_top_ + r];
                const bool sel = ap_top_ + r == ap_sub_;
                const int y = y0 + r * rh;
                if (sel) cut_fill(l, 2, y, W - 4, rh - 1, kYel, 4);
                text(l, 8, y, x.bssid, F12(), sel ? kInk : x.inuse ? kYel : kWhite);
                text(l, 126, y, ap_band(x), F12(), sel ? kInk : kBlueMid);
                text(l, 158, y, "CH" + std::to_string(x.chan), F12(), sel ? kInk : kBlue);
                text(l, 196, y, fit(x.auth, 8), F12(), sel ? kInk : risk_col(x.risk));
                text_r(l, W - 6, y, std::to_string(x.signal) + "%", F12(), sel ? kInk : kGrey);
            }
            if (ap_top_ > 0) text_r(l, W - 6, 30, "^", F12(), kYel);
            if (ap_top_ + vis < n) text_r(l, W - 6, 133, "v", F12(), kYel);
            draw_hints(l, {{"OK", "AP"}, {"^v", "PICK"}, {"ESC", "CLOSE"}});
            return;
        }
        const Ap& ap = many && ap_view_ == 2 ? g[std::clamp(ap_sub_, 0, n - 1)] : g[0];
        draw_top(l, many && ap_view_ == 2 ? "NETWORK > AP " + std::to_string(ap_sub_ + 1) + "/" + std::to_string(n) + " > CH" + std::to_string(ap.chan)
                                          : "NETWORK > CH" + std::to_string(ap.chan));
        text(l, 8, 18, fit(name, 26), F18(), ap.inuse ? kYel : kRed);
        signal_bars(l, W - 30, 21, ap.signal, kRed);
        if (many && ap_view_ == 0) {   // the row that opens the access points
            std::string chans;
            for (const Ap& x : g) {
                const std::string c = std::to_string(x.chan);
                if (("/" + chans + "/").find("/" + c + "/") == std::string::npos) chans += (chans.empty() ? "" : "/") + c;
            }
            const bool blink = a < 900 && (a / 150) % 2;
            cut_fill(l, 4, 41, 312, 13, blink ? kYel : kYelDim, 3);
            text(l, 8, 41, "APS", F12(), blink ? kInk : kYel);
            text(l, 66, 41, fit(std::to_string(n) + " ACCESS POINTS  CH " + chans, 32), F12(), blink ? kInk : kWhite);
            text_r(l, W - 8, 41, "OK >", F12(), blink ? kInk : kYel);
        } else {
            kv(42, "BSSID", ap.bssid + (ap.random_mac ? " (virtual)" : ""));
        }
        kv(55, "MAKER", ap.vendor.empty() ? "unknown" : ap.vendor);
        kv(68, "CHANNEL", std::to_string(ap.chan) + "  " + std::to_string(ap.freq) + " MHz");
        kv(81, "SIGNAL", std::to_string(ap.signal) + "%  " + ap.rate);
        kv(94, "AUTH", ap.auth + "  (" + (ap.security.empty() ? "none" : ap.security) + ")", risk_col(ap.risk));
        kv(107, "CIPHER", ap.cipher, risk_col(ap.risk));
        cut_fill(l, 4, 122, 312, 16, ap.risk >= 2 ? kRedDim : kBlueDim, 4);
        text(l, 10, 123, fit(up(ap.note), 48), F12(), risk_col(ap.risk));
        if (!many) draw_hints(l, {{"<>", "NEXT"}, {"ESC", "BACK"}});
        else if (ap_view_ == 0) { const std::string lb = std::to_string(n) + " APS"; draw_hints(l, {{"OK", lb.c_str()}, {"<>", "NEXT"}, {"ESC", "BACK"}}); }
        else draw_hints(l, {{"<>", "NEXT AP"}, {"ESC", "LIST"}});
    }
}

// ---------------------------------------------------------------- LIVE: traffic + sockets
void NetMonUI::draw_live(lv_layer_t* l) {
    draw_top(l, "LIVE > " + up(cur_if_));
    const int gx = 4, gy = 18, gw = 312, gh = 62;
    cut_frame(l, gx, gy, gw, gh, kFaint, 6);
    float mx = 1024;
    for (float v : rx_rate_) mx = std::max(mx, v);
    for (float v : tx_rate_) mx = std::max(mx, v);
    const int n = static_cast<int>(rx_rate_.size());
    for (int i = 1; i < n; ++i) {
        const int x1 = gx + gw - 4 - (n - i) * 2 - 2, x2 = x1 + 2;
        if (x1 < gx + 2) continue;
        auto yv = [&](float v) { return gy + gh - 4 - static_cast<int>(v / mx * (gh - 10)); };
        line(l, x1, yv(rx_rate_[i - 1]), x2, yv(rx_rate_[i]), kBlue, 2);
        line(l, x1, yv(tx_rate_[i - 1]), x2, yv(tx_rate_[i]), kRed, 1);
    }
    const float rx = rx_rate_.empty() ? 0 : rx_rate_.back(), tx = tx_rate_.empty() ? 0 : tx_rate_.back();
    text(l, gx + 8, gy + 3, "RX " + fmt_rate(rx) + "/s", F12(), kBlue);
    text(l, gx + 100, gy + 3, "TX " + fmt_rate(tx) + "/s", F12(), kRed);
    text(l, gx + 196, gy + 3, "PEAK " + fmt_rate(mx), F12(), kYelMid);
    // sockets
    const int rows = 5;
    const int maxtop = std::max(0, static_cast<int>(conns_.size()) - rows);
    list_top_ = std::min(list_top_, maxtop);
    text(l, 6, 83, std::to_string(conns_.size()) + " SOCKETS", F12(), kYel);
    for (int r = 0; r < rows && list_top_ + r < static_cast<int>(conns_.size()); ++r) {
        const Conn& c = conns_[list_top_ + r];
        const int y = 96 + r * 11;
        text(l, 6, y, up(c.proto), F12(), kGrey);
        text(l, 32, y, fit(c.state, 7), F12(), c.state == "ESTAB" ? kRed : kBlue);
        text(l, 80, y, fit(c.remote == "*" ? c.local : c.remote, 22), F12(), kWhite);
        if (c.rport) text_r(l, W - 6, y, fit(service_name(c.rport), 10), F12(), kBlueMid);
    }
    draw_hints(l, {{"^v", "SCROLL"}, {"ESC", "BACK"}});
}

// ---------------------------------------------------------------- USB
void NetMonUI::draw_usb(lv_layer_t* l) {
    const auto ds = port_devices(hw_sel_);
    draw_top(l, std::string("USBSCN > ") + kHwName[hw_sel_]);
    if (ds.empty()) {
        const int pulse = static_cast<int>((t_ / 30) % 40);
        cut_frame(l, 110 - pulse / 4, 40 - pulse / 8, 100 + pulse / 2, 50 + pulse / 4, kRedDim, 8);
        if (hw_sel_ == HwUsbA) icon_usba(l, 160, 64, kRed); else icon_usbc(l, 160, 64, kRed);
        text_c(l, 160, 104, "NOTHING PLUGGED IN", F14(), kGrey);
        text_c(l, 160, 122, "WI-FI DONGLES OPEN NETMON BY THEMSELVES", F12(), kFaint);
    }
    list_sel_ = std::clamp(list_sel_, 0, std::max(0, static_cast<int>(ds.size()) - 1));
    for (size_t i = 0; i < ds.size() && i < 8; ++i) {
        const UsbDev& d = ds[i];
        const bool sel = static_cast<int>(i) == list_sel_;
        const int y = 18 + static_cast<int>(i) * 15;
        if (sel) cut_fill(l, 2, y, W - 4, 14, kYel, 4);
        const uint32_t c1 = sel ? kInk : d.wifi || d.eth || d.hid_kbd ? kRed : kBlue;
        text(l, 6, y + 1, "P" + std::to_string(d.port), F12(), sel ? kInk : kYelMid);
        text(l, 30, y + 1, fit(up(d.cls), 13), F12(), c1);
        text(l, 116, y + 1, marq(ascii(d.product.empty() ? d.vid + ":" + d.pid : d.product), 22, sel), F12(), sel ? kInk : kWhite);
        text_r(l, W - 6, y + 1, d.speed.empty() ? "" : d.speed + "M", F12(), sel ? kInk : kGrey);
    }
    draw_hints(l, {{"OK", "ANALYSE"}, {"ESC", "BACK"}});
}

void NetMonUI::draw_usb_detail(lv_layer_t* l) {
    const auto ds = port_devices(hw_sel_);
    if (list_sel_ >= static_cast<int>(ds.size())) { draw_usb(l); return; }
    const UsbDev& d = ds[list_sel_];
    draw_top(l, "PORT ANALYSIS > " + d.path);
    text(l, 8, 18, fit(ascii(d.product.empty() ? up(d.cls) : d.product), 26), F18(), kRed);
    brackets(l, 4, 16, W - 8, 24, kYelMid, 5);
    auto kv = [&](int y, const char* k, const std::string& v, uint32_t c = kWhite) {
        text(l, 8, y, k, F12(), kYelMid);
        text(l, 70, y, fit(ascii(v), 40), F12(), c);
    };
    std::string cls, drv, net;
    for (const auto& c : d.classes) cls += c + " ";
    for (const auto& c : d.drivers) drv += c + " ";
    for (const auto& c : d.netdevs) net += c + " ";
    kv(44, "ID", d.vid + ":" + d.pid + (d.maker.empty() ? "" : "  " + d.maker));
    kv(57, "TYPE", up(d.cls), kRed);
    kv(70, "CLASSES", cls.empty() ? "-" : cls, kBlue);
    kv(83, "DRIVER", drv.empty() ? "none bound" : drv, kBlue);
    const std::string spd = d.speed == "480" ? "480M HIGH" : d.speed == "12" ? "12M FULL" : d.speed == "1.5" ? "1.5M LOW" : d.speed == "5000" ? "5G SUPER" : d.speed + "M";
    kv(96, "BUS", "USB " + d.version + "  " + spd);
    kv(109, "POWER", std::to_string(d.max_ma) + " mA asked" + (d.max_ma > 400 ? "  (HEAVY)" : ""), d.max_ma > 400 ? kRed : kWhite);
    if (!net.empty()) kv(122, "NETDEV", net + " > OK: NETMON", kRed);
    else if (!d.serial.empty()) kv(122, "SERIAL", d.serial, kGrey);
    draw_hints(l, {{"OK", d.netdevs.empty() ? "" : "NETMON"}, {"ESC", "BACK"}});
}

// ---------------------------------------------------------------- KEYB / PC LINK
void NetMonUI::draw_keyb(lv_layer_t* l) {
    if (!demo_mode()) gadget_ = gadget_state();
    draw_top(l, "PCLINK > " + (gadget_.udc.empty() ? std::string("NO DEVICE PORT") : gadget_.udc));
    const bool pc = gadget_.pc();
    // a cable between the Zero and the PC; packets run along it while typing works
    cut_frame(l, 16, 30, 70, 44, kRed, 6);
    text_c(l, 51, 46, "ZERO", F14(), kRed);
    cut_frame(l, 234, 30, 70, 44, pc ? kRed : kFaint, 6);
    text_c(l, 269, 46, "PC", F14(), pc ? kRed : kFaint);
    for (int x = 90; x < 230; x += 6) box(l, x, 51, 3, 2, pc ? kRedMid : kFaint);
    if (pc && gadget_.hid_ready) {
        const int px = 90 + static_cast<int>((t_ / 8) % 140);
        box(l, px, 49, 8, 6, kYel);
    }
    std::string st = gadget_.udc.empty() ? "THIS BOARD HAS NO DEVICE PORT" : !pc ? "PLUG THE RIGHT USB-C INTO A PC" : gadget_.hid_ready ? "KEYBOARD LIVE: TYPE, IT GOES TO THE PC" : "PC FOUND: OK ARMS THE KEYBOARD";
    text_c(l, 160, 82, st, F12(), pc ? kYel : kGrey);
    text_c(l, 160, 96, "LINK STATE: " + up(gadget_.state.empty() ? "-" : gadget_.state), F12(), kBlue);
    if (!keyb_msg_.empty()) text_c(l, 160, 110, fit(keyb_msg_, 50), F12(), kRed);
    // what was typed, last 44 characters
    cut_frame(l, 4, 122, 312, 18, kYelMid, 4);
    const std::string e = keyb_echo_.size() > 44 ? keyb_echo_.substr(keyb_echo_.size() - 44) : keyb_echo_;
    text(l, 10, 124, e + ((t_ / 300) % 2 ? "_" : ""), F12(), kWhite);
    draw_hints(l, {{"ESC", "BACK"}});
}

// ---------------------------------------------------------------- ABOUT
void NetMonUI::draw_about(lv_layer_t* l) {
    draw_top(l, "INFO");
    logo(l, 12, 22, 3, t_, fx_on_ && (hash(t_ / 90) & 15) == 0 ? 0.5f : 0.0f);
    text(l, 84, 22, "ZERO NET MON", F16(), kYel);
    text(l, 84, 38, "v" ZNM_VERSION "  by sl01220", F12(), kGrey);
    const char* const ls[] = {
        "RED    links and inputs: cables, radios, ports",
        "BLUE   recon: every scan and what it found",
        "YELLOW the interface: picks, frames, numbers",
        "",
        "Scans only private networks you are on.",
        "TCP connects, no raw packets, no root.",
        "Wi-Fi: the normal scan list, nothing sent.",
    };
    int y = 58;
    for (const char* s : ls) {
        const uint32_t c = std::strncmp(s, "RED", 3) == 0 ? kRed : std::strncmp(s, "BLUE", 4) == 0 ? kBlue : std::strncmp(s, "YELLOW", 6) == 0 ? kYel : kGrey;
        text(l, 8, y, s, F12(), c);
        y += 12;
    }
    text(l, 8, y + 2, "VISUAL FX", F12(), kYel);
    text(l, 84, y + 2, fx_on_ ? "[ON]" : "[OFF]", F12(), fx_on_ ? kBlue : kFaint);
    text(l, 128, y + 2, "glitch, split, scanline", F12(), kGrey);
    draw_hints(l, {{"F", "FX"}, {"ESC", "BACK"}});
}

// ---------------------------------------------------------------- MONSCN
namespace {
uint32_t ws_col(velvet::WsSec s) {
    using velvet::WsSec;
    return s == WsSec::Open || s == WsSec::Wep ? kRed : s == WsSec::Wpa ? kYel : s == WsSec::Unknown ? kGrey : kBlue;
}
const char* ws_phase_text(velvet::WsPhase p) {
    using velvet::WsPhase;
    switch (p) {
        case WsPhase::Starting: return "MONITOR MODE ON...";
        case WsPhase::Running: return "LISTENING";
        case WsPhase::Stopping: return "HANDING THE RADIO BACK";
        case WsPhase::NoAdapter: return "NO USB WI-FI ADAPTER";
        case WsPhase::NeedAdmin: return "NEEDS ADMIN";
        case WsPhase::Failed: return "FAILED";
        default: return "IDLE";
    }
}
}  // namespace

const char* NetMonUI::mon_mode_word() const {
    return mon_nexmon_on_ != mon_nexmon_running_ ? "RESTART" : mon_nexmon_on_ ? "ON" : "OFF";
}

void NetMonUI::draw_mon_pick(lv_layer_t* l) {
    const int lx = 128, rows = 8;
    box(l, lx - 2, 17, W - lx + 2, 122, kInk);
    const int pn = static_cast<int>(mon_picks_.size()) + 1;
    mon_pick_sel_ = std::clamp(mon_pick_sel_, 0, pn - 1);
    const int top = std::clamp(mon_pick_sel_ - rows + 1, 0, std::max(0, pn - rows));
    for (int r = 0; r < rows && top + r < pn; ++r) {
        const int i = top + r;
        const bool sel = i == mon_pick_sel_;
        const int y = 18 + r * 15;
        if (sel) cut_fill(l, lx - 2, y, W - lx, 14, kYel, 4);
        std::string name, tag, ch;
        bool all = true;
        if (i == 0) { name = "MY NETWORK"; tag = "ALL"; }
        else {
            const velvet::WsPick& p = mon_picks_[static_cast<size_t>(i - 1)];
            name = p.ssid; all = p.joinable; tag = all ? "ALL" : "1/10"; ch = std::to_string(p.channel);
        }
        text(l, lx + 2, y + 1, fit(ascii(name), 17), F12(), sel ? kInk : i == 0 ? kYel : kWhite);
        text(l, lx + 128, y + 1, tag, F12(), sel ? kInk : all ? kBlue : kGrey);
        text_r(l, W - 4, y + 1, ch, F12(), sel ? kInk : kGrey);
    }
    if (pn == 1) text(l, lx + 2, 36, "No scan yet: try AIRSCN", F12(), kGrey);
}

void NetMonUI::mon_apply_channel() {
    const int ch = std::atoi(mon_ch_typed_.c_str());
    mon_ch_typed_.clear();
    lv_obj_invalidate(canvas_);
    const bool builtin = mon_st_.builtin || hw_sel_ == HwWlan;
    const bool ok = ch == 0 || (ch >= 1 && ch <= 13) || (!builtin && (ch == 14 || (ch >= 32 && ch <= 177)));
    if (!ok) { sfx(velvet::Sfx::Error); toast(builtin ? "BUILT-IN: CHANNEL 1-13" : "NO SUCH CHANNEL"); return; }
    mon_ch_ = ch;
    save_channel(ch);
    if (mon_) { mon_->set_target("", 0); mon_->set_channel(ch); }
    sfx(velvet::Sfx::ToggleOn);
    // the built-in chip hears every frame only on the router's channel (0); elsewhere about 1 in 10
    toast(ch ? "CHANNEL " + std::to_string(ch) + (builtin ? ": ~1 IN 10 FRAMES" : "")
             : std::string(builtin ? "ROUTER'S CHANNEL: ALL FRAMES" : "CHANNEL: HOP ALL"));
}

void NetMonUI::mon_nexmon_refresh() {
    if (!mon_ && !demo_mode()) mon_ = velvet::make_wifiscan();
    mon_nexmon_polled_ = lv_tick_get();
    const std::string st = mon_ ? mon_->nexmon_status() : std::string();
    mon_nexmon_running_ = st.find("running=1") != std::string::npos;
    mon_has_chip_ = st.find("chip=1") != std::string::npos && st.find("shipped=1") != std::string::npos;
    mon_nexmon_on_ = st.find("installed=1") != std::string::npos;
}

void NetMonUI::draw_mon(lv_layer_t* l) {
    const auto& st = mon_st_;
    if (!st.target.empty())
        draw_top(l, "MONSCN > " + up(fit(ascii(st.target), 14)) + (st.target_mode == 1 ? " ALL" : st.target_mode == 2 ? " 1/10" : " ..."));
    else draw_top(l, "MONSCN > " + (st.iface.empty() ? std::string("USB") : st.iface) + (st.channel ? " CH" + std::to_string(st.channel) : ""));
    // left: the channels the radio hops over; the one it is on now lit
    const int ax = 4, ay = 18, aw = 120, ah = 92;
    cut_frame(l, ax, ay, aw, ah, kBlueMid, 8);
    std::vector<int> chans = st.channels;
    if (chans.empty()) for (int c = 1; c <= 13; ++c) chans.push_back(c);
    const int n24 = static_cast<int>(std::count_if(chans.begin(), chans.end(), [](int c) { return c <= 14; }));
    std::vector<int> shown;
    for (int c : chans) if (c <= 14 || static_cast<int>(shown.size()) < 20) shown.push_back(c);
    const int bw = std::max(2, (aw - 12) / std::max<int>(1, static_cast<int>(shown.size())) - 1);
    for (size_t i = 0; i < shown.size(); ++i) {
        int cnt = 0, best = -100;
        for (const auto& nw : st.nets) if (nw.channel == shown[i]) { ++cnt; best = std::max(best, nw.signal); }
        const int hgt = std::min(ah - 26, 3 + cnt * 9);
        const int x = ax + 6 + static_cast<int>(i) * (bw + 1);
        const bool here = shown[i] == st.channel;
        box(l, x, ay + ah - 16 - hgt, bw, hgt, here ? kYel : cnt ? (best > -60 ? kRed : kBlue) : kFaint);
    }
    (void)n24;
    if (!mon_ch_typed_.empty()) {   // typing a channel number
        cut_fill(l, ax + 2, ay + ah - 15, 64, 13, kYel, 3);
        text(l, ax + 6, ay + ah - 14, "CH " + mon_ch_typed_ + ((t_ / 300) % 2 ? "_" : ""), F12(), kInk);
    } else {
        const std::string chs = "CH " + (st.channel ? std::to_string(st.channel) : std::string("-"));
        if (mon_ch_) {   // locked on one channel (typed): a filled tag
            cut_fill(l, ax + 2, ay + ah - 15, 52, 13, kYel, 3);
            text(l, ax + 6, ay + ah - 14, chs, F12(), kInk);
        } else {
            text(l, ax + 6, ay + ah - 14, chs, F12(), kYel);
        }
    }
    text_r(l, ax + aw - 6, ay + ah - 14, std::to_string(st.phase == velvet::WsPhase::Running ? st.fps : 0) + " F/S", F12(), kBlue);
    // under it: what was counted
    const auto& c = st.counters;
    auto cnt_line = [&](int y, const char* k, uint64_t v, uint32_t col) {
        text(l, ax + 2, y, k, F12(), kYelMid);
        text_r(l, ax + aw, y, std::to_string(v), F12(), col);
    };
    cnt_line(ay + ah + 2, "BEACON", c.beacons, kBlue);
    cnt_line(ay + ah + 13, "DATA", c.data, kBlue);
    cnt_line(ay + ah + 24, "DEAUTH", c.deauth, c.deauth ? kRed : kGrey);
    // right: the networks heard
    const int lx = 130, rows = 8;
    if (st.phase != velvet::WsPhase::Running || st.nets.empty()) {
        const bool bad = st.phase == velvet::WsPhase::Failed || st.phase == velvet::WsPhase::NeedAdmin || st.phase == velvet::WsPhase::NoAdapter;
        // the built-in radio isn't "missing a USB adapter": it just isn't listening (yet)
        const bool on_chip = st.phase == velvet::WsPhase::NoAdapter && st.iface.find("BUILT-IN") != std::string::npos;
        text(l, lx, 22, on_chip ? (mon_nexmon_on_ && !mon_nexmon_running_ ? "RESTART TO LISTEN"
                                : !mon_nexmon_on_ && mon_nexmon_running_ ? "RESTART TO FINISH" : "NOT LISTENING") : st.phase == velvet::WsPhase::Starting && st.nexmon_off ? "MONITOR MODE OFF..." : ws_phase_text(st.phase), F14(),
             on_chip ? kYel : bad ? kRed : kYel);
        int y = 42;
        std::string m = ascii(st.phase == velvet::WsPhase::NoAdapter && !mon_nexmon_msg_.empty() ? mon_nexmon_msg_ : st.message);
        for (const std::string& line : wrap_words(m, 30)) {
            if (y >= 120) break;
            text(l, lx, y, line, F12(), kGrey);
            y += 12;
        }
        if (!bad) sweep_bar(l, lx, 128, 180, 5, kBlue, kBlueDim, t_);
    } else {
        list_sel_ = std::clamp(list_sel_, 0, static_cast<int>(st.nets.size()) - 1);
        if (list_sel_ < list_top_) list_top_ = list_sel_;
        if (list_sel_ >= list_top_ + rows) list_top_ = list_sel_ - rows + 1;
        for (int r = 0; r < rows && list_top_ + r < static_cast<int>(st.nets.size()); ++r) {
            const auto& nw = st.nets[list_top_ + r];
            const bool sel = list_top_ + r == list_sel_;
            const int y = 18 + r * 15;
            if (sel) cut_fill(l, lx - 2, y, W - lx, 14, kYel, 4);
            if (nw.signal) signal_bars(l, lx, y + 1, std::clamp((nw.signal + 100) * 2, 0, 100), sel ? kInk : kRed);
            else text(l, lx + 4, y + 1, "?", F12(), sel ? kInk : kGrey);   // built-in chip: no signal strength
            text(l, lx + 24, y + 1, marq(ascii(nw.hidden ? "<hidden>" : nw.ssid), 13, sel), F12(), sel ? kInk : kWhite);
            text(l, lx + 106, y + 1, fit(velvet::ws_sec_tag(nw.sec), 7), F12(), sel ? kInk : ws_col(nw.sec));
            text_r(l, W - 4, y + 1, std::to_string(nw.channel), F12(), sel ? kInk : kGrey);
        }
    }
    if (mon_pick_) draw_mon_pick(l);
    if (!st.warnings.empty()) {
        cut_fill(l, 128, 140, W - 130, 13, (t_ / 300) % 2 ? kRed : kRedDim, 3);   // right half: the counters stay visible
        text(l, 132, 140, fit(up(st.warnings[0].title) + ": " + st.warnings[0].ssid, 31), F12(), kInk);
    } else if (st.recording || mon_rec_) {
        // packet recording: a blinking dot, frames and size so far
        const bool lit = (t_ / 500) % 2 == 0;
        cut_fill(l, 128, 140, W - 130, 13, kRedDim, 3);
        if (lit) box(l, 133, 143, 7, 7, kRed);
        const uint64_t kb = st.rec_bytes / 1024;
        const std::string size = kb >= 1024 ? std::to_string(kb / 1024) + "." + std::to_string(kb % 1024 * 10 / 1024) + " MB"
                                            : std::to_string(kb) + " KB";
        text(l, 144, 140, st.recording ? "REC  " + std::to_string(st.rec_frames) + " FRAMES  " + size : std::string("REC  STARTING..."),
             F12(), kWhite);
    } else if (!st.rec_file.empty()) {
        const size_t slash = st.rec_file.rfind('/');
        text(l, 132, 140, fit("SAVED " + (slash == std::string::npos ? st.rec_file : st.rec_file.substr(slash + 1)), 31),
             F12(), kBlue);
    }
    if (st.phase == velvet::WsPhase::NoAdapter && mon_has_chip_ && hw_sel_ == HwWlan && !mon_nexmon_running_) {
        if (mon_nexmon_on_) draw_hints(l, {{"N", "UNDO"}, {"ESC", "BACK"}});              // installed: restart to listen
        else draw_hints(l, {{"OK", "INSTALL"}, {"ESC", "BACK"}});
    }
    else if (st.phase == velvet::WsPhase::NoAdapter && mon_has_chip_ && hw_sel_ == HwWlan && !mon_nexmon_on_)
        draw_hints(l, {{"OK", "UNDO"}, {"ESC", "BACK"}});                                 // put back: restart to finish
    else if (st.phase == velvet::WsPhase::NoAdapter && mon_has_chip_ && mon_nexmon_on_)
        draw_hints(l, {{"N", "MON OFF"}, {"ESC", "BACK"}});
    else if (mon_pick_) draw_hints(l, {{"^v", "PICK"}, {"OK", "LISTEN"}, {"ESC", "BACK"}});
    else if (st.builtin) draw_hints(l, {{"L", "NET"}, {"0-9", "CH"}, {"R", mon_rec_ ? "REC OFF" : "REC"}, {"N", "MON OFF"}, {"ESC", "STOP"}});
    else draw_hints(l, {{"OK", "NETWORK"}, {"0-9", "CHANNEL"}, {"R", mon_rec_ ? "STOP REC" : "RECORD"}, {"ESC", "STOP"}});
}

void NetMonUI::draw_mon_detail(lv_layer_t* l) {
    const auto& st = mon_st_;
    if (list_sel_ >= static_cast<int>(st.nets.size())) { draw_mon(l); return; }
    const auto& nw = st.nets[list_sel_];
    draw_top(l, "MON NET > CH" + std::to_string(nw.channel));
    text(l, 8, 18, marq(ascii(nw.hidden ? "<hidden name>" : nw.ssid), 24, true), F18(), kRed);
    if (nw.signal) signal_bars(l, W - 30, 21, std::clamp((nw.signal + 100) * 2, 0, 100), kRed);
    brackets(l, 4, 16, W - 8, 24, nw.warnings ? kRed : kYelMid, 5);
    auto kv = [&](int y, const char* k, const std::string& v, uint32_t col = kWhite) {
        text(l, 8, y, k, F12(), kYelMid);
        text(l, 70, y, marq(ascii(v), 40, true), F12(), col);   // overflowing values auto-scroll
    };
    kv(44, "BSSID", nw.bssid + "  " + mac_vendor(nw.bssid));
    kv(57, "SIGNAL", (nw.signal ? std::to_string(nw.signal) + " dBm" : std::string("unknown")) + "  CH " + std::to_string(nw.channel));
    kv(70, "CRYPT", velvet::ws_sec_name(nw), ws_col(nw.sec));
    kv(83, "PMF/WPS", std::string(nw.info.pmf_required ? "PMF required" : nw.info.pmf_capable ? "PMF capable" : "no PMF") + (nw.info.wps ? "  WPS ON" : ""),
       nw.info.wps ? kYel : kWhite);
    kv(96, "CLIENTS", "~" + std::to_string(nw.clients) + " talking  " + std::to_string(nw.beacons) + " beacons", kBlue);
    kv(109, "DEAUTH", nw.deauth_peak ? std::to_string(nw.deauth_peak) + " in 10 s (peak)" : "none seen", nw.deauth_peak ? kRed : kGrey);
    cut_fill(l, 4, 124, 312, 16, nw.warnings ? kRedDim : kBlueDim, 4);
    text(l, 10, 125, marq(up(velvet::ws_verdict(nw)), 48, true), F12(), nw.warnings ? kRed : kBlue);
    draw_hints(l, {{"<>", "NEXT"}, {"ESC", "BACK"}});
}

// ================================================================ screenshots (PC testing)

void NetMonUI::save_screen(const std::string& path) {
    lv_draw_buf_t* snap = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_ARGB8888);
    if (snap) {
        std::printf("[znm] shot %s %s\n", path.c_str(), write_png(path, snap) ? "ok" : "FAILED");
        lv_draw_buf_destroy(snap);
    }
}

// ZNM_SHOTS=<dir>: walks the screens on this machine's own network and saves a PNG of each.
void NetMonUI::start_autoshot(const std::string& dir) {
    shot_dir_ = dir;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    auto key = [this](uint32_t k) { return [this, k] { handle_key(k, false); }; };
    script_ = {
        {"01-boot", 700, nullptr},
        {nullptr, 2200, key(' ')},
        {"02-home", 600, key(LV_KEY_LEFT)},          // WLAN -> ETH
        {"03-home-eth", 300, key(LV_KEY_RIGHT)},
        {nullptr, 300, key(LV_KEY_ENTER)},
        {"04-wlan", 500, key(LV_KEY_DOWN)},
        {"05-wlan-pick", 300, [this] { fn_sel_ = 0; handle_key(LV_KEY_ENTER, false); }},   // NETSCN
        {"06-netscn-run", 1500, nullptr},
        {nullptr, 9000, nullptr},
        {"07-netscn", 200, key(LV_KEY_DOWN)},
        {"08-netscn-2", 200, key(LV_KEY_ESC)},
        {nullptr, 300, [this] { fn_sel_ = 1; handle_key(LV_KEY_ENTER, false); }},          // SUBSCN
        {"09-subscn-run", 6000, nullptr},
        {nullptr, 14000, nullptr},
        {"10-subscn", 300, key(LV_KEY_ENTER)},
        {"11-node", 300, key('p')},
        {"12-prtscn-run", 2500, nullptr},
        {nullptr, 12000, nullptr},
        {"13-prtanl", 300, key(LV_KEY_ENTER)},
        {"14-port", 600, key(LV_KEY_ESC)},
        {nullptr, 200, key(LV_KEY_ESC)},
        {nullptr, 300, [this] { fn_sel_ = 4; handle_key(LV_KEY_ENTER, false); }},          // AIRSCN
        {"15-airscn-run", 2500, nullptr},
        {nullptr, 12000, nullptr},
        {"16-airscn", 300, key(LV_KEY_ENTER)},
        {"17-network", 1000, key(LV_KEY_ENTER)},
        {"17n-network-aps", 600, key(LV_KEY_DOWN)},
        {"17o-network-aps-2", 300, key(LV_KEY_ENTER)},
        {"17p-network-ap", 300, key(LV_KEY_ESC)},
        {nullptr, 200, key(LV_KEY_ESC)},
        {nullptr, 200, key(LV_KEY_ESC)},
        {nullptr, 200, key(LV_KEY_ESC)},
        {nullptr, 200, key(LV_KEY_ESC)},
        {nullptr, 300, [this] { hw_sel_ = HwBt; handle_key(LV_KEY_ENTER, false); }},
        {"17a-bt", 400, [this] { fn_sel_ = 0; handle_key(LV_KEY_ENTER, false); }},          // BTSCN
        {"17b-btscn-run", 3500, nullptr},
        {nullptr, 14000, nullptr},
        {"17c-btscn", 300, key(LV_KEY_DOWN)},
        {nullptr, 200, key(LV_KEY_ENTER)},
        {"17d-btdev", 400, key(LV_KEY_ESC)},
        {nullptr, 200, key(LV_KEY_ESC)},
        {nullptr, 200, key(LV_KEY_ESC)},
        {nullptr, 300, [this] { hw_sel_ = HwWlan; handle_key(LV_KEY_ENTER, false); }},
        {nullptr, 300, [this] { fn_sel_ = 5; handle_key(LV_KEY_ENTER, false); }},          // LIVE
        {"18-live", 4000, key(LV_KEY_ESC)},
        {nullptr, 200, key(LV_KEY_ESC)},
        {nullptr, 300, [this] { hw_sel_ = HwUsbA; handle_key(LV_KEY_ENTER, false); }},
        {"19-usba", 400, [this] { fn_sel_ = 1; handle_key(LV_KEY_ENTER, false); }},           // MONSCN
        {"19a-monscn-start", 6000, nullptr},
        {"19b-monscn", 400, key('1')},
        {nullptr, 150, key('1')},
        {"19b2-monscn-typing", 150, key(LV_KEY_ENTER)},
        {"19b3-monscn-ch11", 2500, [this] { mon_picks_ = mon_->nearby(); mon_pick_ = true; mon_pick_sel_ = 2; }},
        {"19b4-monscn-pick", 300, [this] { mon_pick_ = false; handle_key(LV_KEY_ENTER, false); }},
        {"19c-monnet", 400, key(LV_KEY_ESC)},
        {nullptr, 300, key(LV_KEY_ESC)},
        {nullptr, 1500, [this] { fn_sel_ = 0; handle_key(LV_KEY_ENTER, false); }},
        {"20-usbscn", 400, key(LV_KEY_ENTER)},
        {"21-usbdev", 400, key(LV_KEY_ESC)},
        {nullptr, 200, key(LV_KEY_ESC)},
        {nullptr, 200, key(LV_KEY_ESC)},
        {nullptr, 300, [this] { hw_sel_ = HwUsbC; handle_key(LV_KEY_ENTER, false); }},
        {"22-usbc", 400, [this] { fn_sel_ = 1; handle_key(LV_KEY_ENTER, false); }},
        {"23-pclink", 400, key(LV_KEY_ESC)},
        {nullptr, 200, key(LV_KEY_ESC)},
        {nullptr, 200, key('i')},
        {"24-about", 400, key(LV_KEY_ESC)},
    };
    if (const char* only = std::getenv("ZNM_SHOTS_QUICK"); only && *only) {   // no scans: just the static screens
        script_ = {{"01-boot", 700, nullptr}, {nullptr, 2200, key(' ')}, {"02-home", 600, key(LV_KEY_ENTER)},
                   {"04-wlan", 400, key(LV_KEY_ESC)}, {nullptr, 200, key('i')}, {"24-about", 400, nullptr}};
    }
    shot_step_ = 0;
    shot_at_ = lv_tick_get();
    shot_timer_ = lv_timer_create(shot_cb, 50, this);
}

void NetMonUI::shot_cb(lv_timer_t* t) {
    auto* self = static_cast<NetMonUI*>(lv_timer_get_user_data(t));
    if (self->shot_step_ >= self->script_.size()) {
        lv_timer_delete(t);
        self->shot_timer_ = nullptr;
        if (self->quit_) self->quit_(self->quit_user_);
        return;
    }
    const Step& s = self->script_[self->shot_step_];
    if (lv_tick_elaps(self->shot_at_) < s.wait_ms) return;
    // a running scan: wait for it (the scripted waits are only the least)
    if (self->scr_ == Scr::Run && self->scan_.busy() && !s.shot) return;
    self->tick();
    lv_refr_now(nullptr);
    if (s.shot) self->save_screen(self->shot_dir_ + "/" + s.shot + ".png");
    if (s.act) s.act();
    ++self->shot_step_;
    self->shot_at_ = lv_tick_get();
}

}  // namespace znm
