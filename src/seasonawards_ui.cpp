// seasonawards_ui.dll v1.1 - World Season Awards window for Football Life 2027 (sider)
// Draws a Dear ImGui window on top of the game. Ctrl+F7 opens / closes it. By dethbach, MIT License.
// Also shows pop-up messages in the middle of the screen (R3, "Later" or Ctrl+F6 closes one).
// Esc is not used anywhere: the game polls the keyboard itself and would react to it too.
// L3 + R3 together open the window while a career is loaded (Lua says when); R3 alone closes it, or a pop-up.
// In matches the game uses R3 alone (camera) and L3 + R3 + L1 + L2 (dive): any other button pressed = not for us.
// Hooks IDXGISwapChain::Present through the dxgi vtable and chains to whatever was there before
// (sider's own overlay hook or the original), so sider keeps working.
// Log: SiderAddons\modules\seasonawards\seasonawards_ui.log
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <psapi.h>
#include <cstdio>
#include <cmath>
#include <cstdarg>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>
#include <deque>
#include <unordered_map>
#include <algorithm>
#include <memory>
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "stb_image.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include "art.h"                                // our own icons, as a tiny vector font
#include "trophies.h"                           // our own trophies and logo, as pictures

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

typedef HRESULT(__stdcall *PresentFn)(IDXGISwapChain*, UINT, UINT);

static const char* VERSION = "1.1";
static PresentFn g_orig = nullptr;
static char g_log[MAX_PATH] = "seasonawards_ui.log";
static HWND g_hwnd = nullptr;
static WNDPROC g_oldproc = nullptr;
static ID3D11Device* g_dev = nullptr;
static ID3D11DeviceContext* g_ctx = nullptr;
static bool g_ready = false, g_failed = false, g_open = false, g_rtv_warned = false;
static long g_frames = 0;
static volatile LONG g_inside = 0;
static volatile LONG g_started = 0;
static ImFont* g_big = nullptr;
static ImFont* g_mid = nullptr;
static ImFont* g_huge = nullptr;
static ImFont* g_ico = nullptr;                // icons only, 26 px
static ImFont *g_logo = nullptr, *g_logo2 = nullptr;

static const ImVec4 GOLD(0.95f, 0.78f, 0.30f, 1.0f);
static const ImVec4 MUTED(0.60f, 0.64f, 0.72f, 1.0f);

static void logf(const char* fmt, ...) {
    FILE* f = fopen(g_log, "a");
    if (!f) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(f, "[%02d:%02d:%02d.%03d] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list a;
    va_start(a, fmt);
    vfprintf(f, fmt, a);
    va_end(a);
    fputc('\n', f);
    fclose(f);
}

// ---- pictures: player faces and club badges, read from the game's own archives (read only, nothing is written)
// A background thread looks up, reads and decodes them; the drawing code only turns finished ones into textures.
// Faces: common/render/symbol/player/<player id>.dds    Badges: common/render/symbol/flag/e_<team id, 6 digits>_r.png
struct PicSrc { int file; ULONGLONG off; DWORD size; };
struct Pic {
    int state = 0;                              // 0 waiting, 1 decoded, 2 texture ready, 3 there is none
    int w = 0, h = 0;
    std::vector<unsigned char> px;
    ID3D11ShaderResourceView* srv = nullptr;
    long used = 0;
};
static CRITICAL_SECTION g_pcs;
static HANDLE g_pic_event = nullptr;
static std::unordered_map<ULONGLONG, std::shared_ptr<Pic>> g_pics;   // key: kind << 40 | size << 32 | id
static std::deque<ULONGLONG> g_pic_queue;
static volatile LONG g_pic_thread = 0;
static double g_ms_read = 0, g_ms_tex = 0;
static int g_n_read = 0, g_n_tex = 0;
static const size_t MAX_PICS = 500;

static double now_ms() {
    static LARGE_INTEGER f = {};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart * 1000.0 / f.QuadPart;
}

typedef std::vector<unsigned char> Bytes;
static bool read_at(HANDLE f, ULONGLONG off, size_t n, Bytes& out) {
    if (n > 64u * 1024 * 1024) return false;
    out.resize(n);
    OVERLAPPED o = {};
    o.Offset = (DWORD)off; o.OffsetHigh = (DWORD)(off >> 32);
    DWORD got = 0;
    return ReadFile(f, out.data(), (DWORD)n, &got, &o) && got == n;
}

// the @UTF tables of a CPK archive (big endian)
struct Utf {
    Bytes b;
    unsigned rows = 0, strs = 0, rlen = 0, n = 0;
    struct Col { std::string name; int st, ty; unsigned rel; size_t cpos; };
    std::vector<Col> cols;
    unsigned u16(size_t p) const { return p + 2 <= b.size() ? b[p] << 8 | b[p + 1] : 0; }
    unsigned u32(size_t p) const { return p + 4 <= b.size() ? (unsigned)b[p] << 24 | b[p + 1] << 16 | b[p + 2] << 8 | b[p + 3] : 0; }
    std::string str(unsigned o) const {
        std::string r;
        for (size_t p = strs + o; p < b.size() && b[p]; p++) r += (char)b[p];
        return r;
    }
    static int size_of(int t) { static const int z[16] = { 1, 1, 2, 2, 4, 4, 8, 8, 4, 8, 4, 8, 0, 0, 0, 0 }; return z[t & 15]; }
    bool open(Bytes d) {
        b.swap(d);
        if (b.size() < 32) return false;
        if (memcmp(b.data(), "@UTF", 4)) {
            unsigned m = 0x655f;
            for (size_t i = 0; i < b.size(); i++) { b[i] ^= (unsigned char)m; m *= 0x4115; }
            if (memcmp(b.data(), "@UTF", 4)) return false;
        }
        rows = u32(8) + 8; strs = u32(12) + 8; rlen = u16(26); n = u32(28);
        int nc = (int)u16(24);
        size_t p = 32;
        unsigned rel = 0;
        for (int i = 0; i < nc && p < b.size(); i++) {
            int f = b[p++];
            if (!f) { p += 3; if (p >= b.size()) return false; f = b[p++]; }
            Col c;
            c.name = str(u32(p)); p += 4;
            c.st = f >> 4; c.ty = f & 15; c.rel = rel; c.cpos = p;
            if (c.st == 3) p += size_of(c.ty);
            if (c.st == 5) rel += size_of(c.ty);
            cols.push_back(c);
        }
        return (ULONGLONG)rows + (ULONGLONG)rlen * n <= b.size();
    }
    int col(const char* nm) const { for (size_t i = 0; i < cols.size(); i++) if (cols[i].name == nm) return (int)i; return -1; }
    size_t pos(int c, unsigned r) const { return cols[c].st == 5 ? (size_t)rows + (size_t)r * rlen + cols[c].rel : cols[c].cpos; }
    ULONGLONG num(int c, unsigned r) const {
        if (c < 0 || (cols[c].st != 5 && cols[c].st != 3)) return 0;
        size_t p = pos(c, r);
        switch (size_of(cols[c].ty)) {
        case 1: return p < b.size() ? b[p] : 0;
        case 2: return u16(p);
        case 4: return u32(p);
        case 8: return (ULONGLONG)u32(p) << 32 | u32(p + 4);
        }
        return 0;
    }
    std::string text(int c, unsigned r) const { return c < 0 || cols[c].ty != 10 || (cols[c].st != 5 && cols[c].st != 3) ? "" : str(u32(pos(c, r))); }
};
static bool utf_chunk(HANDLE f, ULONGLONG off, Utf& t) {
    Bytes h, d;
    if (!read_at(f, off, 16, h)) return false;
    unsigned n = h[8] | h[9] << 8 | h[10] << 16 | (unsigned)h[11] << 24;
    return read_at(f, off + 16, n, d) && t.open(std::move(d));
}

static std::vector<HANDLE> g_arch;
static std::unordered_map<ULONGLONG, PicSrc> g_index;      // kind << 40 | id
static Bytes g_colfile;                                    // TeamColor.bin: team id (2 bytes), n (1), 0, n colours of 3 bytes
struct TeamCol { float a[3], b[3]; };
static std::unordered_map<unsigned, TeamCol> g_teamcol;    // filled once by the background thread, guarded by g_pcs
static Bytes g_teamfile;                                   // Team.bin: 1532 bytes per team, id at 8, name at 368
static std::unordered_map<unsigned, std::string> g_teamname;
static volatile bool g_names_ready = false;                // guarded by g_pcs
static void parse_teams() {
    std::unordered_map<unsigned, std::string> m;
    Bytes& d = g_teamfile;
    if (d.size() > 16 && !memcmp(&d[3], "WESYS", 5)) {
        int n = 0;
        char* z = stbi_zlib_decode_malloc((const char*)&d[16], (int)d.size() - 16, &n);
        if (z) { d.assign(z, z + n); free(z); } else d.clear();
    }
    const size_t R = 1532;
    if (d.size() % R == 0) for (size_t p = 0; p + R <= d.size(); p += R) {
        unsigned id = d[p + 8] | d[p + 9] << 8 | d[p + 10] << 16 | (unsigned)d[p + 11] << 24;
        const char* s = (const char*)&d[p + 368];
        size_t n = strnlen(s, 70);
        if (id && n && n < 70) m[id] = std::string(s, n);
    }
    logf("team names: %d", (int)m.size());
    EnterCriticalSection(&g_pcs);
    g_teamname.swap(m);
    g_names_ready = true;
    LeaveCriticalSection(&g_pcs);
    Bytes().swap(d);
}
static void parse_colours() {
    std::unordered_map<unsigned, TeamCol> m;
    const Bytes& d = g_colfile;
    for (size_t p = 0; p + 4 <= d.size();) {
        unsigned id = d[p] | d[p + 1] << 8, n = d[p + 2];
        if (d[p + 3] || n < 2 || n > 16 || p + 4 + n * 3 > d.size()) break;
        TeamCol c;
        for (int i = 0; i < 3; i++) { c.a[i] = d[p + 4 + i] / 255.0f; c.b[i] = d[p + 7 + i] / 255.0f; }
        m[id] = c;
        p += 4 + n * 3;
    }
    logf("team colours: %d", (int)m.size());
    EnterCriticalSection(&g_pcs);
    g_teamcol.swap(m);
    LeaveCriticalSection(&g_pcs);
}
static int index_archive(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return -1;
    Utf h, t;
    int found = 0;
    if (utf_chunk(f, 0, h) && h.n) {
        ULONGLONG toc = h.num(h.col("TocOffset"), 0), con = h.num(h.col("ContentOffset"), 0);
        ULONGLONG base = con && con < toc ? con : toc;
        if (toc && utf_chunk(f, toc, t)) {
            int cd = t.col("DirName"), cn = t.col("FileName"), co = t.col("FileOffset"), cs = t.col("FileSize"), ce = t.col("ExtractSize");
            for (unsigned i = 0; i < t.n; i++) {
                std::string dir = t.text(cd, i);
                if (dir == "common/etc" && t.text(cn, i) == "TeamColor.bin" && t.num(cs, i) == t.num(ce, i)) {
                    read_at(f, base + t.num(co, i), (size_t)t.num(cs, i), g_colfile);
                    continue;
                }
                if (dir == "common/etc/pesdb" && t.text(cn, i) == "Team.bin" && t.num(cs, i) == t.num(ce, i)) {
                    read_at(f, base + t.num(co, i), (size_t)t.num(cs, i), g_teamfile);
                    continue;
                }
                bool face = dir == "common/render/symbol/player", badge = dir == "common/render/symbol/flag";
                if (!face && !badge) continue;
                std::string nm = t.text(cn, i);
                for (char& ch : nm) if (ch >= 'A' && ch <= 'Z') ch += 32;       // some files are written _R instead of _r
                unsigned id = 0;
                int used = 0;
                bool big = false;
                if (face) {
                    if (sscanf(nm.c_str(), "%u.dds%n", &id, &used) != 1 || used != (int)nm.size()) continue;
                } else {                                                      // some clubs have two badges: _w is the bright one, for dark backgrounds
                    if (sscanf(nm.c_str(), "e_%6u_r%n", &id, &used) != 1 || used != 10) continue;
                    big = !nm.compare(10, std::string::npos, "_ll.png") || !nm.compare(10, std::string::npos, "_w_ll.png");      // 512 x 512, for the background
                    if (!big && nm.compare(10, std::string::npos, ".png") && nm.compare(10, std::string::npos, "_w.png")) continue;
                }
                DWORD sz = (DWORD)t.num(cs, i);
                if (sz != (DWORD)t.num(ce, i)) continue;                      // packed inside the archive: not used for pictures
                g_index[(ULONGLONG)(big ? 4 : badge ? 2 : 1) << 40 | id] = PicSrc{ (int)g_arch.size(), base + t.num(co, i), sz };
                found++;
            }
        }
    }
    if (found) g_arch.push_back(f); else CloseHandle(f);
    return found;
}
static void index_all() {
    double t0 = now_ms();
    wchar_t exe[MAX_PATH] = L"";
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring root(exe);
    root.erase(root.find_last_of(L"\\/") + 1);
    std::vector<std::wstring> list = { root + L"Data\\dt10_x64.cpk", root + L"Data\\dt14_all.cpk", root + L"Data\\dt15_x64.cpk" };
    std::vector<std::wstring> up;                              // updates: later ones win
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((root + L"download\\*.cpk").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do { if (fd.nFileSizeLow > 8192 || fd.nFileSizeHigh) up.push_back(root + L"download\\" + fd.cFileName); } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(up.begin(), up.end());
    list.insert(list.end(), up.begin(), up.end());
    for (const std::wstring& p : list) {
        int n = index_archive(p);
        if (n) logf("pictures: %d in %ls", n, p.c_str() + root.size());
    }
    logf("pictures: %d found, list read in %.0f ms", (int)g_index.size(), now_ms() - t0);
}

// DXT1 / DXT5 to RGBA
static bool decode_dds(const Bytes& d, int& w, int& h, Bytes& px) {
    if (d.size() < 128 || memcmp(d.data(), "DDS ", 4)) return false;
    h = *(const int*)&d[12]; w = *(const int*)&d[16];
    bool dx5 = !memcmp(&d[84], "DXT5", 4), dx1 = !memcmp(&d[84], "DXT1", 4);
    if ((!dx5 && !dx1) || w < 4 || h < 4 || w > 1024 || h > 1024) return false;
    size_t bs = dx5 ? 16 : 8, need = 128 + (size_t)((w + 3) / 4) * ((h + 3) / 4) * bs;
    if (d.size() < need) return false;
    px.assign((size_t)w * h * 4, 0);
    const unsigned char* s = &d[128];
    for (int by = 0; by < h; by += 4) for (int bx = 0; bx < w; bx += 4, s += bs) {
        int al[8] = { 255 };
        ULONGLONG ab = 0;
        const unsigned char* c = s;
        if (dx5) {
            al[0] = s[0]; al[1] = s[1];
            for (int i = 0; i < 6; i++) ab |= (ULONGLONG)s[2 + i] << (8 * i);
            if (al[0] > al[1]) for (int i = 1; i < 7; i++) al[i + 1] = ((7 - i) * al[0] + i * al[1]) / 7;
            else { for (int i = 1; i < 5; i++) al[i + 1] = ((5 - i) * al[0] + i * al[1]) / 5; al[6] = 0; al[7] = 255; }
            c = s + 8;
        }
        int c0 = c[0] | c[1] << 8, c1 = c[2] | c[3] << 8, p[4][4];
        auto un = [](int v, int* o) { o[0] = (v >> 11 & 31) * 255 / 31; o[1] = (v >> 5 & 63) * 255 / 63; o[2] = (v & 31) * 255 / 31; o[3] = 255; };
        un(c0, p[0]); un(c1, p[1]);
        for (int k = 0; k < 4; k++) {
            if (dx5 || c0 > c1) { p[2][k] = (2 * p[0][k] + p[1][k]) / 3; p[3][k] = (p[0][k] + 2 * p[1][k]) / 3; }
            else { p[2][k] = (p[0][k] + p[1][k]) / 2; p[3][k] = 0; }
        }
        unsigned bits = c[4] | c[5] << 8 | c[6] << 16 | (unsigned)c[7] << 24;
        for (int i = 0; i < 16; i++) {
            int x = bx + (i & 3), y = by + (i >> 2);
            if (x >= w || y >= h) continue;
            const int* q = p[bits >> (2 * i) & 3];
            unsigned char* o = &px[((size_t)y * w + x) * 4];
            o[0] = (unsigned char)q[0]; o[1] = (unsigned char)q[1]; o[2] = (unsigned char)q[2];
            o[3] = (unsigned char)(dx5 ? al[ab >> (3 * i) & 7] : q[3]);
        }
    }
    return true;
}
static void halve(int& w, int& h, Bytes& px) {                 // colours weighted by alpha, so edges stay clean
    int nw = w / 2, nh = h / 2;
    Bytes o((size_t)nw * nh * 4);
    for (int y = 0; y < nh; y++) for (int x = 0; x < nw; x++) {
        int a = 0, c[3] = { 0, 0, 0 };
        for (int k = 0; k < 4; k++) {
            const unsigned char* q = &px[((size_t)(2 * y + (k >> 1)) * w + 2 * x + (k & 1)) * 4];
            a += q[3];
            for (int j = 0; j < 3; j++) c[j] += q[j] * q[3];
        }
        unsigned char* t = &o[((size_t)y * nw + x) * 4];
        for (int j = 0; j < 3; j++) t[j] = (unsigned char)(a ? c[j] / a : 0);
        t[3] = (unsigned char)(a / 4);
    }
    w = nw; h = nh;
    px.swap(o);
}
// the badge for the background: small, with room around it, and strongly blurred
static void soften(int& w, int& h, Bytes& px) {
    while (w >= 128 && h >= 128) halve(w, h, px);
    const int pad = w / 4, W = w + 2 * pad, H = h + 2 * pad;
    std::vector<float> a((size_t)W * H * 4, 0.0f), b(a.size());
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        const unsigned char* p = &px[((size_t)y * w + x) * 4];
        float* q = &a[((size_t)(y + pad) * W + x + pad) * 4];
        for (int c = 0; c < 3; c++) q[c] = p[c] * p[3] / 255.0f;     // colours weighted by alpha, or the edges get dark
        q[3] = p[3];
    }
    const int r = 1;
    for (int pass = 0; pass < 3; pass++) {                        // three box blurs = a smooth one
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) for (int c = 0; c < 4; c++) {
            float s = 0;
            for (int k = -r; k <= r; k++) if (x + k >= 0 && x + k < W) s += a[((size_t)y * W + x + k) * 4 + c];
            b[((size_t)y * W + x) * 4 + c] = s / (2 * r + 1);
        }
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) for (int c = 0; c < 4; c++) {
            float s = 0;
            for (int k = -r; k <= r; k++) if (y + k >= 0 && y + k < H) s += b[((size_t)(y + k) * W + x) * 4 + c];
            a[((size_t)y * W + x) * 4 + c] = s / (2 * r + 1);
        }
    }
    px.resize((size_t)W * H * 4);
    for (size_t i = 0; i < (size_t)W * H; i++) {
        float al = a[i * 4 + 3];
        for (int c = 0; c < 3; c++) { float v = al > 0.5f ? a[i * 4 + c] * 255.0f / al : 0; px[i * 4 + c] = (unsigned char)(v > 255 ? 255 : v); }
        px[i * 4 + 3] = (unsigned char)al;
    }
    w = W; h = H;
}
static bool load_pic(ULONGLONG key, int& w, int& h, Bytes& px) {
    int kind = (int)(key >> 40), size = (int)(key >> 32 & 255);
    if (kind == 5 || kind == 6) {                                // a trophy, or only its shape in white (for the light that runs over it)
        const unsigned id = (unsigned)key;
        if (id >= sizeof TROPHIES / sizeof *TROPHIES) return false;
        int c = 0;
        unsigned char* p = stbi_load_from_memory(TROPHIES[id].p, TROPHIES[id].size, &w, &h, &c, 4);
        if (!p) return false;
        px.assign(p, p + (size_t)w * h * 4);
        free(p);
        if (kind == 6) for (size_t i = 0; i < px.size(); i += 4) px[i] = px[i + 1] = px[i + 2] = 255;
        if (size <= 64) halve(w, h, px);
        return true;
    }
    if (kind >= 7 && kind <= 9) {                                // the logo of World Season Awards, in colour, only its crown, or in silver
        const Trophy& pic = kind == 7 ? LOGO_PIC : kind == 8 ? CROWN_PIC : SILVER_PIC;
        int c = 0;
        unsigned char* p = stbi_load_from_memory(pic.p, pic.size, &w, &h, &c, 4);
        if (!p) return false;
        px.assign(p, p + (size_t)w * h * 4);
        free(p);
        halve(w, h, px);
        if (kind == 7 && size <= 64) halve(w, h, px);
        return true;
    }
    auto it = g_index.find((ULONGLONG)kind << 40 | (key & 0xFFFFFFFF));
    if (it == g_index.end()) return false;
    Bytes d;
    if (!read_at(g_arch[it->second.file], it->second.off, it->second.size, d)) return false;
    if (d.size() > 16 && !memcmp(&d[3], "WESYS", 5)) {          // zlib with a 16 byte header
        int n = 0;
        char* z = stbi_zlib_decode_malloc((const char*)&d[16], (int)d.size() - 16, &n);
        if (!z) return false;
        d.assign(z, z + n);
        free(z);
    }
    if (d.size() > 4 && !memcmp(d.data(), "DDS ", 4)) {
        if (!decode_dds(d, w, h, px)) return false;
    } else {
        int c = 0;
        unsigned char* p = stbi_load_from_memory(d.data(), (int)d.size(), &w, &h, &c, 4);
        if (!p) return false;
        if (w <= 0 || h <= 0 || w > 1024 || h > 1024) { free(p); return false; }
        px.assign(p, p + (size_t)w * h * 4);
        free(p);
    }
    if (kind == 4) soften(w, h, px);
    else while (w >= size * 2 && h >= size * 2) halve(w, h, px);
    return true;
}
static DWORD WINAPI PicThread(LPVOID) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    index_all();
    parse_colours();
    parse_teams();
    for (;;) {
        ULONGLONG key = 0;
        EnterCriticalSection(&g_pcs);
        if (!g_pic_queue.empty()) { key = g_pic_queue.front(); g_pic_queue.pop_front(); }
        LeaveCriticalSection(&g_pcs);
        if (!key) { WaitForSingleObject(g_pic_event, INFINITE); continue; }
        double t0 = now_ms();
        int w = 0, h = 0;
        Bytes px;
        bool ok = load_pic(key, w, h, px);
        EnterCriticalSection(&g_pcs);
        g_ms_read += now_ms() - t0; g_n_read++;
        auto it = g_pics.find(key);
        if (it != g_pics.end()) {
            it->second->w = w; it->second->h = h;
            it->second->px.swap(px);
            it->second->state = ok ? 1 : 3;
        }
        LeaveCriticalSection(&g_pcs);
    }
}
// texture of a picture, or null while it is loading / when there is none. Drawing thread only
static int g_tex_budget = 0;
static void start_pic_thread() {
    if (InterlockedExchange(&g_pic_thread, 1)) return;
    g_pic_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE t = CreateThread(nullptr, 0, PicThread, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
}
static ID3D11ShaderResourceView* get_pic(int kind, unsigned id, float shown) {
    int size = shown <= 32 ? 32 : shown <= 64 ? 64 : 128;
    ULONGLONG key = (ULONGLONG)kind << 40 | (ULONGLONG)size << 32 | id;
    start_pic_thread();
    ID3D11ShaderResourceView* out = nullptr;
    EnterCriticalSection(&g_pcs);
    std::shared_ptr<Pic>& p = g_pics[key];
    if (!p) { p = std::make_shared<Pic>(); g_pic_queue.push_back(key); SetEvent(g_pic_event); }
    p->used = g_frames;
    if (p->state == 1 && g_tex_budget > 0) {
        double t0 = now_ms();
        g_tex_budget--;
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = p->w; td.Height = p->h; td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA sd = { p->px.data(), (UINT)p->w * 4, 0 };
        ID3D11Texture2D* tx = nullptr;
        if (SUCCEEDED(g_dev->CreateTexture2D(&td, &sd, &tx)) && tx) { g_dev->CreateShaderResourceView(tx, nullptr, &p->srv); tx->Release(); }
        p->state = p->srv ? 2 : 3;
        Bytes().swap(p->px);
        g_ms_tex += now_ms() - t0; g_n_tex++;
    }
    out = p->srv;
    LeaveCriticalSection(&g_pcs);
    return out;
}
static bool pic_missing(int kind, unsigned id, float shown) {          // looked for, and there is none
    int size = shown <= 32 ? 32 : shown <= 64 ? 64 : 128;
    bool no = false;
    EnterCriticalSection(&g_pcs);
    auto it = g_pics.find((ULONGLONG)kind << 40 | (ULONGLONG)size << 32 | id);
    if (it != g_pics.end() && it->second && it->second->state == 3) no = true;
    LeaveCriticalSection(&g_pcs);
    return no;
}
static void trim_pics() {                                       // forget the ones not shown for the longest time
    EnterCriticalSection(&g_pcs);
    if (g_pics.size() > MAX_PICS) {
        std::vector<std::pair<long, ULONGLONG>> v;
        for (auto& x : g_pics) if (x.second->state >= 2 && x.second->used < g_frames - 120) v.push_back({ x.second->used, x.first });
        std::sort(v.begin(), v.end());
        for (size_t i = 0; i < v.size() && g_pics.size() > MAX_PICS * 3 / 4; i++) {
            auto it = g_pics.find(v[i].second);
            if (it->second->srv) it->second->srv->Release();
            g_pics.erase(it);
        }
    }
    LeaveCriticalSection(&g_pcs);
}

// ---- data model sent by SeasonAwards.lua (text: one item per line, fields separated by tabs)
//   HEADER<TAB>text          STATUS<TAB>text          TAB<TAB>title[<TAB>page[<TAB>new(0/1)]]
//   page: home | ceremony | history = an own entry in the menu; without it the tab belongs to the page Awards
//   AWARD<TAB>full name<TAB>unit of the value<TAB>names of the numbers...   HOW<TAB>a line about the scoring
//   ARO<TAB>highlight<TAB>player id<TAB>name<TAB>club<TAB>team id<TAB>value<TAB>numbers...      (best first)
//   WPCARD<TAB>player id<TAB>name<TAB>text<TAB>button      the main award on the page Awards, no name = still secret
//   CER<TAB>state<TAB>season<TAB>id<TAB>reveal<TAB>0-1<TAB>test(0/1)<TAB>line      state: race | nominees | ceremony (see SeasonAwards.lua)
//   CERTEXT text   CERHOW big|small   CERCOLS names...   CRO = like ARO
//   CLUB<TAB>club<TAB>team id, then for every season, newest first: CLSEASON<TAB>season<TAB>1 = running<TAB>message<TAB>small message, and its rows:
//   CLROW<TAB>kind (pl = the large one on the left)<TAB>title<TAB>unit<TAB>player id<TAB>name<TAB>value<TAB>small text<TAB>state (0 no record, 1 holds it, 2 not)
//         <TAB>record: player id<TAB>name<TAB>value<TAB>season<TAB>what is missing<TAB>0-1
//   HISTORY, then for every season, newest first: HSEASON<TAB>season, HAWARD<TAB>name<TAB>unit<TAB>names of the numbers..., HRO = like ARO
//   BOX<TAB>title<TAB>tab to open<TAB>gold(0/1), then BOXBIG text, BOXTEXT text, BOXBAR 0-1,
//   BOXROW<TAB>highlight<TAB>player id<TAB>name<TAB>small text<TAB>value<TAB>tab to open      (left side of the home page)
//   TEXT<TAB>style<TAB>text  (style: normal | muted | gold)      NOTE<TAB>text (= gold text)
//   BIG<TAB>text             BUTTON<TAB>id<TAB>label  SEP
//   COLS<TAB>c1<TAB>c2...    starts a table            ROW<TAB>highlight(0/1)<TAB>f1<TAB>f2...
//   PITCH<TAB>card title<TAB>title     starts a team on a pitch. Several in a row = one pitch with arrows, the last one is shown first. SPOT = first choice, SUB = second choice (card on the right):
//   SPOT|SUB<TAB>highlight<TAB>place<TAB>x<TAB>y (0-100)<TAB>player id<TAB>name<TAB>club<TAB>team id<TAB>rating<TAB>goals<TAB>assists
//   a table field can start with a picture:  @f<player id>|text   or   @b<team id>|text
enum ElemType { E_TEXT, E_BIG, E_BUTTON, E_SEP, E_TABLE, E_PITCH, E_BOX, E_AWARD, E_WP, E_CER, E_HIST, E_CLUB };
struct Spot { bool hl; std::string place, name, club, rating; float x, y; unsigned pid, team; int g, a; };
struct Team { bool empty = false; std::string card, title; std::vector<Spot> xi, subs; };
struct BoxRow { bool hl; unsigned pid; std::string name, small, value; int tab; };
struct Box { std::string title, big; std::vector<std::string> text; float bar = -1; int tab = -1; bool gold = false, list = false; std::string wait; std::vector<BoxRow> rows; };
struct AwRow { bool hl; unsigned pid, team; std::string name, club, value; std::vector<std::string> num; };
struct Award { std::string name, unit; std::vector<std::string> cols, how; std::vector<AwRow> rows; };
struct HSeason { std::string title; std::vector<Award> aw; };                  // aw[0] = World Player
// the page My Club: one season, one row for every record. has: 0 no record yet, 1 this season holds it, 2 somebody else holds it
struct ClubRow { std::string kind, title, unit, name, value, small, rname, rvalue, rseason, line; unsigned pid = 0, rpid = 0; int has = 0; float bar = 0; };
struct ClubSeason { std::string title, big, small; bool now = false; std::vector<ClubRow> rows; };
struct Elem {
    ElemType type;
    std::string a, b;                          // text / style, or button id / label
    std::vector<std::string> cols;
    std::vector<std::vector<std::string>> rows;
    std::vector<bool> hl;
    bool pics = false;
    Box box;                                   // E_BOX
    Award aw;                                  // E_AWARD, and E_WP (name = button, unit = text, rows[0] = winner)
    std::vector<HSeason> hist;                 // E_HIST, newest first
    std::vector<Team> teams;                   // E_PITCH, oldest first
    std::vector<ClubSeason> club;              // E_CLUB, newest first; a = name of the club
    unsigned team = 0;                         // E_CLUB
};
struct Tab {
    std::string title, page;                   // page: "" = Awards
    bool fresh = false;                        // something new to see
    std::vector<Elem> elems;
};
static CRITICAL_SECTION g_cs;
static std::vector<Tab> g_tabs;
static std::string g_header, g_status;
static std::deque<std::string> g_events;
static bool g_has_model = false;
static int g_sel_tab = -1;                     // the tab last reported to Lua
static int g_cur = -1;                         // the tab on screen, -1 = home
static volatile bool g_stage_reset = false;    // forget the running show
static const int OVERVIEW = 1000;              // g_cur / g_want_tab: the page Awards with all cards
static volatile bool g_team_reset = false;     // set by any thread, handled by the drawing code
static std::string g_team;                     // Matchday tab: title of the team on show, "" = the latest

// ---- pop-up messages: shown one at a time, each stays until it is closed
struct Popup { std::string id, title, body; int tab; };   // tab: which tab "Open awards" shows, -1 = no such button
static std::deque<Popup> g_popups;
static volatile bool g_popup = false;          // a pop-up is on screen (or about to be)
static volatile bool g_popup_close = false;    // closed from the keyboard
static volatile bool g_popup_open = false;     // Ctrl+F7 was pressed while a pop-up was on screen
static int g_want_tab = -1;                    // tab to select as soon as it exists
static volatile bool g_reset_input = false;    // forget old key / mouse states before drawing again

static void push_event(const std::string& e) {
    EnterCriticalSection(&g_cs);
    if (g_events.size() < 64) g_events.push_back(e);
    LeaveCriticalSection(&g_cs);
}
static void set_open(bool open) {
    if (open == g_open) return;
    if (open && !g_popup) g_reset_input = true;
    g_open = open;
    logf("window %s", open ? "open" : "closed");
    if (open) { push_event("open"); g_sel_tab = -1; g_cur = -1; g_team_reset = true; g_stage_reset = true; }   // the open tab is reported again after opening
}

static LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    bool first = !(l & (1 << 30));             // not an auto-repeat
    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && w == VK_F7 && ctrl) {
        if (first) {
            if (!g_open && g_popup) g_popup_open = true;    // opening the window answers the message
            set_open(!g_open);
        }
        return 0;
    }
    if (g_ready && g_popup && w == VK_F6 && ctrl && (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN)) {
        if (first) g_popup_close = true;
        return 0;
    }
    if (g_popup && g_ready) {
        if (!g_open) {
            // only the mouse is used by the pop-up, and only while it is over it; everything else goes to the game
            if (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) {
                ImGui_ImplWin32_WndProcHandler(h, msg, w, l);
                if (ImGui::GetIO().WantCaptureMouse) return 0;
            }
            return CallWindowProcW(g_oldproc, h, msg, w, l);
        }
    }
    if (g_open && g_ready) {
        ImGui_ImplWin32_WndProcHandler(h, msg, w, l);
        // while the window is open the game does not get mouse and keyboard messages
        bool block = (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) ||
                     (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) || msg == WM_INPUT;
        if (block) return 0;
    }
    return CallWindowProcW(g_oldproc, h, msg, w, l);
}

static void init_renderer(IDXGISwapChain* sc) {
    if (FAILED(sc->GetDevice(__uuidof(ID3D11Device), (void**)&g_dev)) || !g_dev) {
        logf("GetDevice failed - not a D3D11 swapchain?");
        g_failed = true;
        return;
    }
    g_dev->GetImmediateContext(&g_ctx);
    DXGI_SWAP_CHAIN_DESC d;
    sc->GetDesc(&d);
    g_hwnd = d.OutputWindow;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    ImGui::StyleColorsDark();
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 8; st.FrameRounding = 6; st.TabRounding = 6; st.WindowPadding = ImVec2(14, 12);
    st.Colors[ImGuiCol_WindowBg]      = ImVec4(0.07f, 0.09f, 0.15f, 0.96f);
    st.Colors[ImGuiCol_TitleBgActive] = ImVec4(0.10f, 0.14f, 0.26f, 1.0f);
    st.Colors[ImGuiCol_TitleBg]       = ImVec4(0.08f, 0.11f, 0.20f, 1.0f);
    st.Colors[ImGuiCol_Tab]           = ImVec4(1.0f, 1.0f, 1.0f, 0.07f);
    st.Colors[ImGuiCol_TabHovered]    = ImVec4(0.78f, 0.62f, 0.22f, 0.9f);
    st.Colors[ImGuiCol_TabSelected]   = ImVec4(0.70f, 0.55f, 0.18f, 1.0f);
    st.Colors[ImGuiCol_Button]        = ImVec4(0.70f, 0.55f, 0.18f, 0.85f);
    st.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.82f, 0.66f, 0.25f, 1.0f);
    st.Colors[ImGuiCol_ButtonActive]  = ImVec4(0.60f, 0.46f, 0.12f, 1.0f);
    st.Colors[ImGuiCol_TableHeaderBg] = ImVec4(0.05f, 0.09f, 0.19f, 0.92f);
    st.Colors[ImGuiCol_TableRowBgAlt] = ImVec4(1.0f, 1.0f, 1.0f, 0.03f);
    st.Colors[ImGuiCol_Separator]     = ImVec4(0.70f, 0.55f, 0.18f, 0.5f);
    // a system font with accents (Latin, Latin Extended, Greek, Cyrillic); falls back to the built-in font
    static const ImWchar ranges[] = { 0x0020, 0x024F, 0x0370, 0x03FF, 0x0400, 0x052F, 0x1E00, 0x1EFF, 0x2000, 0x206F, 0 };
    const char* fonts[] = { "C:\\Windows\\Fonts\\segoeui.ttf", "C:\\Windows\\Fonts\\arial.ttf" };
    bool font_ok = false;
    for (const char* fp : fonts) {
        if (GetFileAttributesA(fp) != INVALID_FILE_ATTRIBUTES && io.Fonts->AddFontFromFileTTF(fp, 17.0f, nullptr, ranges)) {
            ImFontConfig ic;
            ic.FontDataOwnedByAtlas = false;
            ic.MergeMode = true;                                                // the normal font gets the icons too
            ic.GlyphOffset.y = 3.0f;
            io.Fonts->AddFontFromMemoryTTF((void*)ART_TTF, sizeof ART_TTF, 18.0f, &ic, ART_RANGES);
            g_big = io.Fonts->AddFontFromFileTTF(fp, 30.0f, nullptr, ranges);
            g_mid = io.Fonts->AddFontFromFileTTF(fp, 22.0f, nullptr, ranges);
            g_ico = nullptr;
            static const ImWchar latin[] = { 0x0020, 0x024F, 0x2000, 0x206F, 0 };      // names in the game are Latin
            g_huge = io.Fonts->AddFontFromFileTTF(fp, 40.0f, nullptr, latin);
            ic.MergeMode = false; ic.GlyphOffset.y = 0;
            g_ico = io.Fonts->AddFontFromMemoryTTF((void*)ART_TTF, sizeof ART_TTF, 26.0f, &ic, ART_RANGES);
            g_logo = io.Fonts->AddFontFromMemoryTTF((void*)ART_TTF, sizeof ART_TTF, 136.0f, &ic, LOGO_RANGES);      // the envelope
            g_logo2 = io.Fonts->AddFontFromMemoryTTF((void*)ART_TTF, sizeof ART_TTF, 62.0f, &ic, LOGO_RANGES);      // next to a title
            logf("font: %s", fp);
            font_ok = true;
            break;
        }
    }
    if (!font_ok) io.Fonts->AddFontDefault();
    if (!ImGui_ImplWin32_Init(g_hwnd) || !ImGui_ImplDX11_Init(g_dev, g_ctx)) {
        logf("ImGui init failed");
        g_failed = true;
        return;
    }
    g_oldproc = (WNDPROC)SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, (LONG_PTR)WndProc);
    g_ready = true;
    logf("renderer ready: hwnd=%p %ux%u format=%d windowed=%d. Press Ctrl+F7 in game.",
         (void*)g_hwnd, d.BufferDesc.Width, d.BufferDesc.Height, (int)d.BufferDesc.Format, (int)d.Windowed);
}

static void draw_table(const Elem& t, bool fill) {
    int nc = (int)t.cols.size();
    if (nc == 0) return;
    if (t.rows.empty()) { ImGui::TextDisabled("(nothing yet)"); return; }
    ImGuiTableFlags fl = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                         ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_PadOuterX;
    ImVec2 size(0, 0);
    if (fill) { fl |= ImGuiTableFlags_ScrollY; size.y = ImGui::GetContentRegionAvail().y; }
    if (ImGui::BeginTable("tbl", nc, fl, size)) {
        if (fill) ImGui::TableSetupScrollFreeze(0, 1);
        for (int c = 0; c < nc; c++) {
            ImGuiTableColumnFlags cf = (c == 1 || c == 2) ? ImGuiTableColumnFlags_WidthStretch : ImGuiTableColumnFlags_WidthFixed;
            ImGui::TableSetupColumn(t.cols[c].c_str(), cf);
        }
        ImGui::TableHeadersRow();
        const float line = ImGui::GetTextLineHeight(), pic = t.pics ? 30.0f : 0.0f, high = pic > line ? pic : line;
        ImGuiListClipper clip;                                    // only the rows in view are drawn (and their pictures loaded)
        clip.Begin((int)t.rows.size(), high + ImGui::GetStyle().CellPadding.y * 2);
        while (clip.Step()) for (int r = clip.DisplayStart; r < clip.DisplayEnd; r++) {
            ImGui::TableNextRow(0, high + ImGui::GetStyle().CellPadding.y * 2);
            bool hl = t.hl[r];
            for (int c = 0; c < nc; c++) {
                ImGui::TableSetColumnIndex(c);
                const char* s = c < (int)t.rows[r].size() ? t.rows[r][c].c_str() : "";
                if (s[0] == '@' && (s[1] == 'f' || s[1] == 'b')) {
                    const char* bar = strchr(s, '|');
                    if (bar) {
                        ID3D11ShaderResourceView* v = get_pic(s[1] == 'f' ? 1 : 2, (unsigned)strtoul(s + 2, nullptr, 10), pic);
                        ImVec2 at = ImGui::GetCursorScreenPos();
                        float in = s[1] == 'b' ? 3.0f : 0.0f;
                        if (v) ImGui::GetWindowDrawList()->AddImage((ImTextureID)(intptr_t)v, ImVec2(at.x + in, at.y + in), ImVec2(at.x + pic - in, at.y + pic - in));
                        ImGui::Dummy(ImVec2(pic, pic));
                        ImGui::SameLine(0, 7);
                        s = bar + 1;
                    }
                }
                if (high > line) ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (high - line) * 0.5f);
                if (hl) ImGui::TextColored(GOLD, "%s", s);
                else ImGui::TextUnformatted(s);
            }
        }
        ImGui::EndTable();
    }
}

static void glass_card(ImDrawList* dl, ImVec2 a, ImVec2 b, float round = 12.0f);
// a plain shield for a club without a badge
static void shield(ImDrawList* dl, ImVec2 a, float z, float al) {
    auto P = [&](float x, float y) { return ImVec2(a.x + z * x, a.y + z * y); };
    for (int pass = 0; pass < 2; pass++) {
        dl->PathLineTo(P(0.14f, 0.14f));
        dl->PathBezierCubicCurveTo(P(0.30f, 0.14f), P(0.42f, 0.12f), P(0.50f, 0.05f), 8);
        dl->PathBezierCubicCurveTo(P(0.58f, 0.12f), P(0.70f, 0.14f), P(0.86f, 0.14f), 8);
        dl->PathBezierCubicCurveTo(P(0.90f, 0.55f), P(0.78f, 0.82f), P(0.50f, 0.96f), 12);
        dl->PathBezierCubicCurveTo(P(0.22f, 0.82f), P(0.10f, 0.55f), P(0.14f, 0.14f), 12);
        if (pass == 0) dl->PathFillConcave(IM_COL32(74, 90, 124, (int)(235 * al)));
        else dl->PathStroke(IM_COL32(190, 202, 226, (int)(210 * al)), 0, z > 40 ? 2.0f : 1.3f);
    }
}
static void badge(ImDrawList* dl, unsigned team, ImVec2 a, float z, float al = 1) {
    ID3D11ShaderResourceView* v = team ? get_pic(2, team, z) : nullptr;
    if (v) dl->AddImage((ImTextureID)(intptr_t)v, a, ImVec2(a.x + z, a.y + z), ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, (int)(255 * al)));
    else if (!team || pic_missing(2, team, z)) shield(dl, ImVec2(a.x + z * 0.06f, a.y + z * 0.06f), z * 0.88f, al);
}
// ---- skeletons: grey shapes where the numbers will be, softly breathing
static float g_breath = 0;                                                     // 0 .. 1, set once per frame
static ImU32 sk_col(int base = 24) { return IM_COL32(200, 215, 245, base + (int)(14 * g_breath)); }
static void sk_bar(ImDrawList* dl, float x, float y, float w, float h = 9) { dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), sk_col(), h * 0.5f); }
static void sk_face(ImDrawList* dl, ImVec2 c, float z) {
    dl->AddCircleFilled(c, z * 0.5f, sk_col(16), 40);
    dl->AddCircle(c, z * 0.5f, IM_COL32(200, 215, 245, 50), 40, 1.3f);
    dl->AddCircleFilled(ImVec2(c.x, c.y - z * 0.10f), z * 0.15f, sk_col(26), 24);                 // head and shoulders
    dl->PathArcTo(ImVec2(c.x, c.y + z * 0.36f), z * 0.26f, 3.14159f, 6.28319f, 20);
    dl->PathFillConvex(sk_col(26));
}
// ---- a team on a pitch
// the full name, or "E. Haaland" when it is too long; "" of the club etc. is simply cut by the clip rectangle
static std::string fit_name(const std::string& n, float w) {
    if (ImGui::CalcTextSize(n.c_str()).x <= w) return n;
    size_t sp = n.find(' ');
    if (sp == std::string::npos || sp + 1 >= n.size()) return n;
    size_t c = 1;
    while (c < n.size() && ((unsigned char)n[c] & 0xC0) == 0x80) c++;          // first letter, may be more than one byte
    return n.substr(0, c) + ". " + n.substr(sp + 1);
}
static void text_at(ImDrawList* dl, ImVec2 p, ImU32 col, const char* s, float max_w) {
    ImVec4 clip(p.x, p.y - 2, p.x + max_w, p.y + ImGui::GetTextLineHeight() + 4);
    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), p, col, s, nullptr, 0.0f, &clip);
}
// cut a text that is too long: "Athletic Bil..."
static std::string cut_text(const std::string& s, float w) {
    if (ImGui::CalcTextSize(s.c_str()).x <= w) return s;
    std::string t = s;
    const std::string dots = "\xE2\x80\xA6";
    while (!t.empty()) {
        do { t.pop_back(); } while (!t.empty() && ((unsigned char)t.back() & 0xC0) == 0x80);
        if (!t.empty() && (unsigned char)t.back() >= 0xC0) t.pop_back();       // half a letter
        if (ImGui::CalcTextSize((t + dots).c_str()).x <= w) return t + dots;
    }
    return "";
}
static void draw_face(ImDrawList* dl, const Spot& s, ImVec2 c, float z) {
    ImVec2 a(c.x - z * 0.5f, c.y - z * 0.5f), b(c.x + z * 0.5f, c.y + z * 0.5f);
    dl->AddCircleFilled(c, z * 0.5f, IM_COL32(16, 24, 44, 235), 32);
    ID3D11ShaderResourceView* v = get_pic(1, s.pid, z);
    if (v) dl->AddImageRounded((ImTextureID)(intptr_t)v, a, b, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, z * 0.5f);
    else if (!s.pid || pic_missing(1, s.pid, z)) {                             // no picture: a grey head and shoulders
        dl->PushClipRect(a, b, true);
        dl->AddCircleFilled(ImVec2(c.x, c.y - z * 0.11f), z * 0.17f, IM_COL32(112, 124, 152, 255), 28);
        dl->PathArcTo(ImVec2(c.x, c.y + z * 0.40f), z * 0.29f, 3.14159f, 6.28319f, 24);
        dl->PathFillConvex(IM_COL32(112, 124, 152, 255));
        dl->PopClipRect();
    }
    else {                                                                     // still loading: the first letter
        std::string f = s.name.substr(0, 1);
        for (size_t i = 1; i < s.name.size() && ((unsigned char)s.name[i] & 0xC0) == 0x80; i++) f += s.name[i];
        ImVec2 t = ImGui::CalcTextSize(f.c_str());
        dl->AddText(ImVec2(c.x - t.x * 0.5f, c.y - t.y * 0.5f), IM_COL32(150, 160, 185, 255), f.c_str());
    }
    dl->AddCircle(c, z * 0.5f, s.hl ? IM_COL32(236, 192, 84, 255) : IM_COL32(255, 255, 255, 150), 32, s.hl ? 2.5f : 1.5f);
}
static std::string stat_text(const Spot& s) {
    std::string t;
    if (s.g > 0) t += (s.g > 1 ? std::to_string(s.g) + " goals" : "1 goal");
    if (s.a > 0) t += (t.empty() ? "" : ", ") + (s.a > 1 ? std::to_string(s.a) + " assists" : std::string("1 assist"));
    return t;
}
static void tip(const Spot& s, ImVec2 a, ImVec2 b) {
    if (!ImGui::IsWindowHovered() || !ImGui::IsMouseHoveringRect(a, b)) return;
    std::string t = stat_text(s);
    ImGui::SetTooltip("%s\n%s\n%s, rating %s%s%s", s.name.c_str(), s.club.c_str(), s.place.c_str(), s.rating.c_str(), t.empty() ? "" : "\n", t.c_str());
}
static void draw_pitch(const Elem& el) {
    int n = (int)el.teams.size(), at = n - 1;
    if (n == 0) return;
    if (g_team_reset) { g_team_reset = false; g_team.clear(); }
    if (!g_team.empty()) {
        while (at >= 0 && el.teams[at].title != g_team) at--;
        if (at < 0) { at = n - 1; g_team.clear(); }                            // not there any more (another save): the latest
    }
    const int was = at;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float line = ImGui::GetTextLineHeight(), gap = 10, in = 10, nav = ImGui::GetFrameHeight();
    ImVec2 all = ImGui::GetContentRegionAvail(), p0 = ImGui::GetCursorScreenPos();
    if (all.y < 330) all.y = 330;                                              // small window: it scrolls
    if (all.x < 460) all.x = 460;
    float cw = all.x * 0.295f;                                                 // the card with the second choices
    if (cw < 230) cw = 230;
    if (cw > 340) cw = 340;
    const float mw = all.x - cw - gap;                                         // the middle: arrows and pitch
    glass_card(dl, p0, ImVec2(p0.x + mw, p0.y + all.y));
    const bool none = el.teams[at].empty;
    ImGui::SetCursorScreenPos(ImVec2(p0.x + in, p0.y + in));
    if (!none) {
        ImGui::BeginDisabled(at == 0);
        if (ImGui::ArrowButton("prev", ImGuiDir_Left)) at--;
        ImGui::EndDisabled();
        ImGui::SameLine(0, 6);
        ImGui::BeginDisabled(was == n - 1);
        if (ImGui::ArrowButton("next", ImGuiDir_Right)) at++;
        ImGui::EndDisabled();
    }
    float tx = p0.x + in + (none ? 4 : 2 * nav + 18), right = p0.x + mw - in;
    if (was != n - 1) {
        right -= 80;
        ImGui::SetCursorScreenPos(ImVec2(right, p0.y + in));
        if (ImGui::Button("Latest", ImVec2(80, nav))) at = n - 1;
        right -= 10;
    }
    if (at != was) { if (at == n - 1) g_team.clear(); else g_team = el.teams[at].title; }
    const Team& e = el.teams[at];
    std::string title = none ? e.title : "Team of the Matchday   |   " + e.title;
    if (ImGui::CalcTextSize(title.c_str()).x > right - tx) title = e.title;
    text_at(dl, ImVec2(tx, p0.y + in + (nav - line) * 0.5f), ImGui::GetColorU32(GOLD), title.c_str(), right - tx);
    const ImVec2 o(p0.x + in, p0.y + in + nav + 8);
    const float pw = mw - 2 * in, ph = p0.y + all.y - in - o.y;
    const ImU32 GOLDU = ImGui::GetColorU32(GOLD), MUTEDU = ImGui::GetColorU32(MUTED), WHITE = IM_COL32(240, 243, 250, 255);
    // grass and lines (attack at the top)
    ImVec2 q(o.x + pw, o.y + ph);
    dl->AddRectFilled(o, q, IM_COL32(24, 92, 56, 175), 8);
    for (int i = 1; i < 10; i += 2)
        dl->AddRectFilled(ImVec2(o.x, o.y + ph * i / 10), ImVec2(q.x, o.y + ph * (i + 1) / 10), IM_COL32(120, 230, 160, 16), i == 9 ? 8.0f : 0.0f, ImDrawFlags_RoundCornersBottom);
    const ImU32 LN = IM_COL32(255, 255, 255, 60);
    const float m = 8, cx = o.x + pw * 0.5f, cy = o.y + ph * 0.5f, R = ph * 0.12f;
    dl->AddRect(ImVec2(o.x + m, o.y + m), ImVec2(q.x - m, q.y - m), LN, 0, 0, 1.5f);
    dl->AddLine(ImVec2(o.x + m, cy), ImVec2(q.x - m, cy), LN, 1.5f);
    dl->AddCircle(ImVec2(cx, cy), R, LN, 48, 1.5f);
    dl->AddRect(ImVec2(cx - pw * 0.22f, o.y + m), ImVec2(cx + pw * 0.22f, o.y + m + ph * 0.13f), LN, 0, 0, 1.5f);
    dl->AddRect(ImVec2(cx - pw * 0.10f, o.y + m), ImVec2(cx + pw * 0.10f, o.y + m + ph * 0.05f), LN, 0, 0, 1.5f);
    dl->AddRect(ImVec2(cx - pw * 0.22f, q.y - m - ph * 0.13f), ImVec2(cx + pw * 0.22f, q.y - m), LN, 0, 0, 1.5f);
    dl->AddRect(ImVec2(cx - pw * 0.10f, q.y - m - ph * 0.05f), ImVec2(cx + pw * 0.10f, q.y - m), LN, 0, 0, 1.5f);
    // the eleven
    float z = ph * 0.235f - 2 * line - 8;                                      // four lines of players
    if (z > 72) z = 72;
    if (z < 26) z = 26;
    const float block = z + 2 * line + 4;
    for (const Spot& s : e.xi) {
        ImVec2 c(o.x + pw * s.x / 100, o.y + ph * s.y / 100);
        float top = c.y - block * 0.5f;
        if (top < o.y + 3) top = o.y + 3;
        if (top + block > q.y - 3) top = q.y - 3 - block;
        ImVec2 f(c.x, top + z * 0.5f);
        if (e.empty) {
            sk_face(dl, f, z);
            dl->AddRectFilled(ImVec2(c.x - 36, top + z + 3), ImVec2(c.x + 36, top + z + 7 + line), IM_COL32(10, 16, 32, 150), 5);
            ImVec2 ts = ImGui::CalcTextSize(s.place.c_str());
            dl->AddText(ImVec2(c.x - ts.x * 0.5f, top + z + 5), IM_COL32(195, 205, 226, 170), s.place.c_str());
            continue;
        }
        draw_face(dl, s, f, z);
        float bz = z * 0.40f;
        badge(dl, s.team, ImVec2(f.x + z * 0.5f - bz * 0.35f, f.y + z * 0.5f - bz), bz);
        // name and rating on a dark label
        const float maxw = pw * 0.235f;
        std::string n = fit_name(s.name, maxw - 10), st = stat_text(s);
        float nw = ImGui::CalcTextSize(n.c_str()).x;
        if (nw > maxw - 10) nw = maxw - 10;
        std::string g;
        if (s.g > 0) g += "  " + std::to_string(s.g) + "G";
        if (s.a > 0) g += "  " + std::to_string(s.a) + "A";
        float rw = ImGui::CalcTextSize(s.rating.c_str()).x, gw = g.empty() ? 0 : ImGui::CalcTextSize(g.c_str()).x, w = nw > rw + gw ? nw : rw + gw;
        float ty = top + z + 1;
        dl->AddRectFilled(ImVec2(c.x - w * 0.5f - 6, ty), ImVec2(c.x + w * 0.5f + 6, ty + 2 * line + 3), IM_COL32(10, 16, 32, 205), 5);
        text_at(dl, ImVec2(c.x - nw * 0.5f, ty + 1), s.hl ? GOLDU : WHITE, n.c_str(), nw + 1);
        float x = c.x - (rw + gw) * 0.5f;
        dl->AddText(ImVec2(x, ty + line + 1), GOLDU, s.rating.c_str());
        if (gw > 0) dl->AddText(ImVec2(x + rw, ty + line + 1), WHITE, g.c_str());
        float hw = w * 0.5f + 6 > z * 0.5f ? w * 0.5f + 6 : z * 0.5f;
        tip(s, ImVec2(c.x - hw, top), ImVec2(c.x + hw, top + block));
    }
    // the card with the second choices
    ImVec2 k(p0.x + mw + gap, p0.y), l(p0.x + all.x, p0.y + all.y);
    glass_card(dl, k, l);
    dl->AddText(ImVec2(k.x + 12, k.y + 7), GOLDU, e.card.c_str());
    float y0 = k.y + line + 12, rh = e.subs.empty() ? 0 : (l.y - 4 - y0) / e.subs.size();
    if (rh > 52) rh = 52;
    for (size_t i = 0; i < e.subs.size(); i++) {
        const Spot& s = e.subs[i];
        ImVec2 a(k.x + 1, y0 + rh * i), b(l.x - 1, y0 + rh * (i + 1));
        if (i % 2 == 0) dl->AddRectFilled(a, b, IM_COL32(255, 255, 255, 8));
        const float mid = (a.y + b.y) * 0.5f, fz = rh - 4 < 40 ? rh - 4 : 40, pwid = ImGui::CalcTextSize("DMF").x;
        dl->AddText(ImVec2(a.x + 9, mid - line * 0.5f), MUTEDU, s.place.c_str());
        float x = a.x + 9 + pwid + 9;
        if (e.empty) {
            sk_face(dl, ImVec2(x + fz * 0.5f, mid), fz);
            sk_bar(dl, x + fz + 8, mid - 12, 78 + 9 * (i * 5 % 4));
            sk_bar(dl, x + fz + 8, mid + 4, 58 + 8 * (i * 3 % 5), 7);
            continue;
        }
        draw_face(dl, s, ImVec2(x + fz * 0.5f, mid), fz);
        x += fz + 8;
        std::string g;
        if (s.g > 0) g += std::to_string(s.g) + "G ";
        if (s.a > 0) g += std::to_string(s.a) + "A ";
        float rw = ImGui::CalcTextSize(s.rating.c_str()).x, gw = ImGui::CalcTextSize(g.c_str()).x, rx = b.x - 9 - rw;
        dl->AddText(ImVec2(rx, mid - line * 0.5f), GOLDU, s.rating.c_str());
        if (gw > 0) dl->AddText(ImVec2(rx - gw - 3, mid - line * 0.5f), WHITE, g.c_str());
        float room = rx - gw - 8 - x;
        bool two = rh >= 2 * line + 2;                                         // the club below the name when there is room
        float ny = two ? mid - line : mid - line * 0.5f;
        text_at(dl, ImVec2(x, ny), s.hl ? GOLDU : WHITE, cut_text(fit_name(s.name, room), room).c_str(), room);
        if (two) text_at(dl, ImVec2(x, mid), MUTEDU, cut_text(s.club, room).c_str(), room);
        tip(s, a, b);
    }
    ImGui::SetCursorScreenPos(p0);
    ImGui::Dummy(all);
}

// ---- the boxes on the left of the home page. A click opens the page they belong to
static void draw_box(const Box& b, ImVec2 a, ImVec2 z, int id) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float line = ImGui::GetTextLineHeight(), in = 13;
    const ImU32 GOLDU = ImGui::GetColorU32(GOLD), SOFT = IM_COL32(195, 205, 226, 255), WHITE = IM_COL32(240, 243, 250, 255);
    const bool win = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    int go = -1;
    glass_card(dl, a, z);
    if (b.gold) dl->AddRect(a, z, IM_COL32(242, 199, 77, 230), 12, 0, 1.8f);
    const bool head = win && ImGui::IsMouseHoveringRect(a, !b.list ? z : ImVec2(z.x, a.y + line + 16));
    std::string tt = std::string(b.title == "Your players" ? IC_USERS : b.title == "Leading now" ? IC_CHART : IC_CALENDAR) + "  " + b.title;
    text_at(dl, ImVec2(a.x + in, a.y + 9), GOLDU, tt.c_str(), z.x - a.x - 2 * in - 14);
    if (b.tab >= 0) {                                                          // a small arrow: this opens something
        ImVec2 p(z.x - in - 3, a.y + 9 + line * 0.5f);
        ImU32 c = head ? GOLDU : IM_COL32(255, 255, 255, 110);
        dl->AddLine(ImVec2(p.x - 4, p.y - 5), ImVec2(p.x + 1, p.y), c, 1.6f);
        dl->AddLine(ImVec2(p.x + 1, p.y), ImVec2(p.x - 4, p.y + 5), c, 1.6f);
        if (head) go = b.tab;
    }
    float y = a.y + 9 + line + 7, w = z.x - a.x - 2 * in;
    if (!b.big.empty()) {
        ImFont* f = g_mid ? g_mid : ImGui::GetFont();
        ImVec4 clip(a.x + in, y - 2, a.x + in + w, y + 30);
        dl->AddText(f, 22.0f, ImVec2(a.x + in, y), WHITE, b.big.c_str(), nullptr, 0.0f, &clip);
        y += 28;
    }
    for (const std::string& t : b.text) { text_at(dl, ImVec2(a.x + in, y), SOFT, t.c_str(), w); y += line + 2; }
    if (b.bar >= 0) {
        float v = b.bar > 1 ? 1 : b.bar;
        y += 5;
        dl->AddRectFilled(ImVec2(a.x + in, y), ImVec2(z.x - in, y + 6), IM_COL32(255, 255, 255, 45), 3);
        if (v > 0.02f) dl->AddRectFilled(ImVec2(a.x + in, y), ImVec2(a.x + in + w * v, y + 6), GOLDU, 3);
    }
    if (b.list && !b.wait.empty()) { text_at(dl, ImVec2(a.x + in, y), SOFT, b.wait.c_str(), w); y += line + 4; }
    if (b.list) {
        float room = z.y - 6 - y;
        int n = 4, fit = (int)(room / 38);
        if (n > fit) n = fit > 0 ? fit : 1;
        float rh = room / n;
        if (rh > 54) rh = 54;
        for (int i = (int)b.rows.size(); i < n; i++) {                          // empty places
            const float fz = rh - 6 < 40 ? rh - 6 : 40, my = y + rh * (i + 0.5f), x = a.x + in + fz + 9;
            sk_face(dl, ImVec2(a.x + in + fz * 0.5f, my), fz);
            sk_bar(dl, x, my - 12, 92 + 11 * (i * 3 % 4));
            sk_bar(dl, x, my + 4, 66 + 9 * (i * 2 % 3), 7);
            sk_bar(dl, z.x - in - 24, my - 5, 24);
        }
        for (int i = 0; i < n && i < (int)b.rows.size(); i++) {
            const BoxRow& r = b.rows[i];
            ImVec2 p(a.x + 5, y + rh * i), q(z.x - 5, y + rh * (i + 1));
            if (win && ImGui::IsMouseHoveringRect(p, q)) { dl->AddRectFilled(p, q, IM_COL32(255, 255, 255, 22), 7); go = r.tab; }
            const float fz = rh - 6 < 40 ? rh - 6 : 40, my = (p.y + q.y) * 0.5f;
            Spot s;
            s.hl = r.hl; s.pid = r.pid; s.name = r.name;
            draw_face(dl, s, ImVec2(a.x + in + fz * 0.5f, my), fz);
            float vx = z.x - in - ImGui::CalcTextSize(r.value.c_str()).x, x = a.x + in + fz + 9, nw = vx - 8 - x;
            dl->AddText(ImVec2(vx, my - line * 0.5f), GOLDU, r.value.c_str());
            text_at(dl, ImVec2(x, my - line), r.hl ? GOLDU : WHITE, cut_text(fit_name(r.name, nw), nw).c_str(), nw);
            text_at(dl, ImVec2(x, my), SOFT, r.small.c_str(), nw);
        }
    }
    ImGui::PushID(id);
    ImGui::SetCursorScreenPos(a);
    if (ImGui::InvisibleButton("box", ImVec2(z.x - a.x, z.y - a.y)) && go >= 0) g_want_tab = go;
    if (go >= 0 && ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImGui::PopID();
}
static void draw_home(const Tab& t) {
    ImVec2 o = ImGui::GetCursorScreenPos(), av = ImGui::GetContentRegionAvail();
    const float gap = 10, line = ImGui::GetTextLineHeight();
    float lw = floorf(av.x * 0.205f);
    if (lw < 220) lw = 220;
    if (lw > 330) lw = 330;
    std::vector<const Box*> bx;
    const Elem* pitch = nullptr;
    std::string note;
    for (const Elem& e : t.elems) {
        if (e.type == E_BOX) bx.push_back(&e.box);
        else if (e.type == E_PITCH) pitch = &e;
        else if (e.type == E_TEXT) note += (note.empty() ? "" : "\n") + e.a;
    }
    // boxes without rows are as high as their text, the others share the rest
    float used = bx.empty() ? 0 : gap * (bx.size() - 1);
    int lists = 0;
    auto high = [&](const Box& b) { return 9 + line + 7 + (b.big.empty() ? 0 : 28) + b.text.size() * (line + 2) + (b.bar >= 0 ? 11 : 0) + 12; };
    for (const Box* b : bx) { if (!b->list) used += high(*b); else lists++; }
    float y = o.y, share = lists ? (av.y - used) / lists : 0;
    for (size_t i = 0; i < bx.size(); i++) {
        float h = !bx[i]->list ? high(*bx[i]) : share;
        draw_box(*bx[i], ImVec2(o.x, y), ImVec2(o.x + lw, y + h), (int)i);
        y += h + gap;
    }
    ImGui::SetCursorScreenPos(ImVec2(o.x + lw + gap, o.y));
    ImGui::BeginChild("pitch", ImVec2(av.x - lw - gap, av.y), 0, ImGuiWindowFlags_NoBackground);
    if (pitch) draw_pitch(*pitch);
    else {
        Elem e;                                                                // nothing yet: the pitch with empty places
        e.type = E_PITCH;
        Team tm;
        tm.empty = true; tm.card = "Second best"; tm.title = note;
        const struct { const char* n; float x, y; } pl[] = { { "GK", 50, 88 }, { "LB", 13, 63 }, { "CB", 37, 66 }, { "CB", 63, 66 }, { "RB", 87, 63 },
            { "DMF", 50, 43 }, { "CMF", 24, 37 }, { "CMF", 76, 37 }, { "LWF", 17, 13 }, { "CF", 50, 11 }, { "RWF", 83, 13 } };
        for (auto& q : pl) { Spot s = {}; s.place = q.n; s.x = q.x; s.y = q.y; tm.xi.push_back(s); tm.subs.push_back(s); }
        e.teams.push_back(tm);
        draw_pitch(e);
    }
    ImGui::EndChild();
}

static const char* award_icon(const std::string& n) {
    static const struct { const char* n; const char* i; } t[] = { { "Golden Boot", IC_SHOE }, { "Top Assists", IC_ASSIST }, { "Best Young Player", IC_YOUNG }, { "Best Goalkeeper", IC_GLOVE },
        { "Best Defender", IC_SHIELD }, { "Best Midfielder", IC_PLAY }, { "Best Defensive Midfielder", IC_SHIELD2 }, { "World Player of the Season", IC_BEST } };
    for (auto& x : t) if (n == x.n) return x.i;
    return IC_TROPHY;
}
static int trophy_id(const std::string& award) {
    static const char* n[] = { "World Player of the Season", "Golden Boot", "Top Assists", "Best Young Player", "Best Goalkeeper", "Best Defender", "Best Midfielder", "Best Defensive Midfielder" };
    for (int i = 0; i < 8; i++) if (award == n[i]) return i;
    return -1;
}
// a trophy inside a box, standing in the middle of its lower edge. shine 0..1: a light runs over it
static void draw_trophy(ImDrawList* dl, int id, ImVec2 foot, float bw, float bh, float al = 1, float shine = 0) {
    if (id < 0 || id > 7 || al <= 0) return;
    const float k0 = bw / TROPHIES[id].w, k1 = bh / TROPHIES[id].h, k = k0 < k1 ? k0 : k1, w = TROPHIES[id].w * k, h = TROPHIES[id].h * k;
    const ImVec2 a(floorf(foot.x - w * 0.5f), floorf(foot.y - h)), b(a.x + w, a.y + h);
    ID3D11ShaderResourceView* v = get_pic(5, id, h > 100 ? 128.0f : 64.0f);
    if (v) dl->AddImage((ImTextureID)(intptr_t)v, a, b, ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, (int)(255 * al)));
    if (!v || shine <= 0 || shine >= 1) return;
    ID3D11ShaderResourceView* s = get_pic(6, id, 128.0f);
    if (!s) return;
    const float lean = h * 0.30f, sw = w * 0.05f, x0 = a.x - lean - sw * 5 + (w + lean + sw * 10) * shine;
    for (int i = -4; i <= 4; i++) {                                            // slanted strips, the middle one the brightest
        const float x = x0 + i * sw;
        auto uv = [&](float px, float py) { return ImVec2((px - a.x) / w, (py - a.y) / h); };
        const ImVec2 p[4] = { ImVec2(x + lean, a.y), ImVec2(x + lean + sw, a.y), ImVec2(x + sw, b.y), ImVec2(x, b.y) };
        dl->AddImageQuad((ImTextureID)(intptr_t)s, p[0], p[1], p[2], p[3], uv(p[0].x, p[0].y), uv(p[1].x, p[1].y), uv(p[2].x, p[2].y), uv(p[3].x, p[3].y), IM_COL32(255, 255, 255, (int)((130 - 28 * abs(i)) * al)));
    }
}
static void icon_at(ImDrawList* dl, const char* ic, ImVec2 c, float size, ImU32 col) {         // centred
    ImFont* f = !strcmp(ic, IC_LOGO) && g_logo && g_logo2 ? (size > 90 ? g_logo : g_logo2) : g_ico ? g_ico : ImGui::GetFont();
    ImVec2 z = f->CalcTextSizeA(size, 1000, 0, ic);
    dl->AddText(f, size, ImVec2(floorf(c.x - z.x * 0.5f), floorf(c.y - z.y * 0.5f)), col, ic);
}
// the logo in colour (7), only its crown (8), or in silver (9), centred, "size" high; col is for the one-colour icon, shown until the picture is ready
static void draw_logo(ImDrawList* dl, ImVec2 c, float size, ImU32 col, int kind = 7) {
    const Trophy& pic = kind == 7 ? LOGO_PIC : kind == 8 ? CROWN_PIC : SILVER_PIC;
    ID3D11ShaderResourceView* v = get_pic(kind, 0, size > 90 ? 128.0f : 64.0f);
    if (!v) { icon_at(dl, kind == 8 ? IC_CROWN : IC_LOGO, c, size, col); return; }
    const float w = size * pic.w / pic.h;
    const ImVec2 a(floorf(c.x - w * 0.5f), floorf(c.y - size * 0.5f));
    dl->AddImage((ImTextureID)(intptr_t)v, a, ImVec2(a.x + w, a.y + size), ImVec2(0, 0), ImVec2(1, 1), (col & IM_COL32_A_MASK) | 0x00FFFFFF);
}
// ---- the page Awards: all cards, or one award
static void big_text(ImDrawList* dl, ImFont* f, float size, float cx, float y, ImU32 col, const std::string& s) {     // centred
    if (!f) f = ImGui::GetFont();
    ImVec2 z = f->CalcTextSizeA(size, 10000, 0, s.c_str());
    dl->AddText(f, size, ImVec2(floorf(cx - z.x * 0.5f), y), col, s.c_str());
}
static const Elem* find_elem(const Tab& t, ElemType k) { for (const Elem& e : t.elems) if (e.type == k) return &e; return nullptr; }
static Spot as_spot(const AwRow& r) { Spot s = {}; s.hl = r.hl; s.pid = r.pid; s.name = r.name; return s; }

static void draw_overview(const std::vector<Tab>& tabs) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 GOLDU = ImGui::GetColorU32(GOLD), SOFT = IM_COL32(195, 205, 226, 255), WHITE = IM_COL32(240, 243, 250, 255);
    const float line = ImGui::GetTextLineHeight(), gap = 10, in = 14;
    ImVec2 o = ImGui::GetCursorScreenPos(), av = ImGui::GetContentRegionAvail();
    const float w = (av.x - 3 * gap) / 4, h = (av.y - gap) / 2;
    int k = 0;
    for (size_t i = 0; i < tabs.size() && k < 8; i++) {
        const Elem *e = find_elem(tabs[i], E_AWARD), *wp = find_elem(tabs[i], E_WP);
        if (!e && !wp) continue;
        ImVec2 a(floorf(o.x + (k % 4) * (w + gap)), floorf(o.y + (k / 4) * (h + gap))), z(a.x + w, a.y + h);
        k++;
        ImGui::PushID((int)i);
        ImGui::SetCursorScreenPos(a);
        if (ImGui::InvisibleButton("card", ImVec2(w, h))) g_want_tab = (int)i;
        bool over = ImGui::IsItemHovered();
        if (over) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::PopID();
        glass_card(dl, a, z);
        if (over) dl->AddRectFilled(a, z, IM_COL32(255, 255, 255, 14), 12);
        if (over || wp) dl->AddRect(a, z, IM_COL32(242, 199, 77, over ? 220 : 130), 12, 0, 1.5f);
        const Award& aw = e ? e->aw : wp->aw;
        const float cx = a.x + w * 0.5f;
        if (wp) {
            big_text(dl, ImGui::GetFont(), 17, cx, a.y + 12, GOLDU, IC_BEST "  World Player of the Season");
            const float r = floorf(h * 0.36f) < 124 ? floorf(h * 0.36f) : 124;
            bool known = !aw.rows.empty() && !aw.rows[0].name.empty();
            ImVec2 c(cx, a.y + 44 + r * 0.5f);
            if (known) { Spot s = as_spot(aw.rows[0]); s.hl = true; draw_face(dl, s, c, r); }
            else {
                dl->AddCircleFilled(c, r * 0.5f, IM_COL32(16, 24, 44, 235), 40);
                dl->AddCircle(c, r * 0.5f, GOLDU, 40, 2.5f);
                big_text(dl, g_big, 30, c.x, c.y - 17, SOFT, "?");
            }
            float y = a.y + 44 + r + 12;
            if (known) { big_text(dl, g_mid, 22, cx, y, WHITE, aw.rows[0].name); y += 28; }
            big_text(dl, ImGui::GetFont(), 17, cx, y, known ? SOFT : WHITE, aw.unit);
            big_text(dl, ImGui::GetFont(), 17, cx, z.y - line - 14, GOLDU, aw.name);
            continue;
        }
        icon_at(dl, award_icon(aw.name), ImVec2(a.x + in + 10, a.y + 20), 22, GOLDU);
        text_at(dl, ImVec2(a.x + in + 28, a.y + 11), GOLDU, cut_text(aw.name, w - 2 * in - 28).c_str(), w - 2 * in - 28);
        // the leader large, 2nd and 3rd below
        const float low = 2 * 40 + 14;                                         // height of the two rows
        float top = a.y + 11 + line + 8, fz = z.y - low - top - 14;
        if (fz > 104) fz = 104;
        if (fz < 48) fz = 48;
        const float mid = (top + z.y - low - 6) * 0.5f, y = z.y - low;
        dl->AddLine(ImVec2(a.x + in, y), ImVec2(z.x - in, y), IM_COL32(255, 255, 255, 40));
        for (int n = aw.rows.empty() ? 1 : (int)aw.rows.size(); n <= 2; n++) {  // nobody there yet
            const float my = y + 7 + 40 * (n - 0.5f);
            dl->AddText(ImVec2(a.x + in, my - line * 0.5f), IM_COL32(195, 205, 226, 120), n == 1 ? "2" : "3");
            sk_face(dl, ImVec2(a.x + in + 34, my), 32);
            sk_bar(dl, a.x + in + 60, my - 5, n == 1 ? 112.0f : 90.0f);
            sk_bar(dl, z.x - in - 30, my - 5, 30);
        }
        if (aw.rows.empty()) {
            const float x = a.x + in + fz + 14;
            sk_face(dl, ImVec2(a.x + in + fz * 0.5f, mid), fz);
            sk_bar(dl, x, mid - line - 6, 118, 11);
            sk_bar(dl, x, mid - 8, 84);
            text_at(dl, ImVec2(x, mid + 12), SOFT, "No matches yet", z.x - in - x);
            continue;
        }
        const AwRow& f = aw.rows[0];
        draw_face(dl, as_spot(f), ImVec2(a.x + in + fz * 0.5f, mid), fz);
        badge(dl, f.team, ImVec2(a.x + in + fz * 0.72f, mid + fz * 0.5f - 30), 32);
        const float tx = a.x + in + fz + 14, tw = z.x - in - tx;
        std::string nm = fit_name(f.name, tw);
        text_at(dl, ImVec2(tx, mid - line * 1.5f - 6), f.hl ? GOLDU : WHITE, cut_text(nm, tw).c_str(), tw);
        text_at(dl, ImVec2(tx, mid - line * 0.5f - 6), SOFT, cut_text(f.club, tw).c_str(), tw);
        ImFont* bf = g_big ? g_big : ImGui::GetFont();
        dl->AddText(bf, 30, ImVec2(tx, mid + line * 0.5f - 6), GOLDU, f.value.c_str());
        float vw = bf->CalcTextSizeA(30, 10000, 0, f.value.c_str()).x;
        text_at(dl, ImVec2(tx + vw + 7, mid + line * 0.5f + 7), SOFT, aw.unit.c_str(), z.x - in - tx - vw - 7);
        for (int n = 1; n <= 2 && n < (int)aw.rows.size(); n++) {
            const AwRow& r = aw.rows[n];
            const float my = y + 7 + 40 * (n - 0.5f);
            char no[4]; snprintf(no, sizeof no, "%d", n + 1);
            dl->AddText(ImVec2(a.x + in, my - line * 0.5f), SOFT, no);
            draw_face(dl, as_spot(r), ImVec2(a.x + in + 34, my), 32);
            float vx = z.x - in - ImGui::CalcTextSize(r.value.c_str()).x, nx = a.x + in + 60;
            dl->AddText(ImVec2(vx, my - line * 0.5f), SOFT, r.value.c_str());
            text_at(dl, ImVec2(nx, my - line * 0.5f), r.hl ? GOLDU : WHITE, cut_text(fit_name(r.name, vx - 8 - nx), vx - 8 - nx).c_str(), vx - 8 - nx);
        }
    }
}

static bool g_full = false;                    // Ceremony: the full ranking is shown
static bool g_hfull = false;                   // the same in History
// the best one on the left, everyone else on the right. ids: the other awards, for the arrows (empty = none)
static void draw_ranking(const Award& aw, const char* back, int back_to, const std::vector<int>& ids, int me, int cur) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 GOLDU = ImGui::GetColorU32(GOLD), SOFT = IM_COL32(195, 205, 226, 255), WHITE = IM_COL32(240, 243, 250, 255);
    const float line = ImGui::GetTextLineHeight(), gap = 10;
    ImVec2 o = ImGui::GetCursorScreenPos(), av = ImGui::GetContentRegionAvail();
    float lw = floorf(av.x * 0.26f);
    if (lw < 270) lw = 270;
    if (lw > 400) lw = 400;
    // left: the leader
    ImVec2 a = o, z(o.x + lw, o.y + av.y);
    const float cx = (a.x + z.x) * 0.5f;
    glass_card(dl, a, z);
    ImGui::SetCursorScreenPos(ImVec2(a.x + 10, a.y + 10));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(1, 1, 1, 0.07f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1, 1, 1, 0.16f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(1, 1, 1, 0.10f));
    std::string bl = std::string(IC_BACK "  ") + back;
    if (ImGui::Button(bl.c_str(), ImVec2(ImGui::CalcTextSize(bl.c_str()).x + 24, 28))) { g_want_tab = back_to; g_full = g_hfull = false; }
    const int cnt = (int)ids.size();
    if (cnt > 1) {                                                             // to the award before / after this one
        ImGui::SetCursorScreenPos(ImVec2(z.x - 10 - 62, a.y + 10));
        if (ImGui::ArrowButtonEx("before", ImGuiDir_Left, ImVec2(28, 28))) g_want_tab = ids[(me + cnt - 1) % cnt];
        ImGui::SetCursorScreenPos(ImVec2(z.x - 10 - 28, a.y + 10));
        if (ImGui::ArrowButtonEx("after", ImGuiDir_Right, ImVec2(28, 28))) g_want_tab = ids[(me + 1) % cnt];
    }
    ImGui::PopStyleColor(3);
    icon_at(dl, award_icon(aw.name), ImVec2(cx, a.y + 58), 28, GOLDU);
    big_text(dl, g_mid, 22, cx, a.y + 76, GOLDU, aw.name);
    const int tid = trophy_id(aw.name);                                         // the winner on the left, his trophy on the right
    const float in = lw - 24, tg = 14;
    if (aw.rows.empty()) {
        float fz = av.y * 0.27f < 168 ? av.y * 0.27f : 168, y = a.y + av.y * 0.22f, fx = cx;
        const float ty = y + fz;
        if (tid >= 0) {
            float f2 = floorf((in - tg) * 0.52f);
            if (f2 > fz) f2 = fz;
            const float tb = in - tg - f2 < f2 * 0.96f ? in - tg - f2 : f2 * 0.96f, x0 = cx - (f2 + tg + tb) * 0.5f;
            draw_trophy(dl, tid, ImVec2(x0 + f2 + tg + tb * 0.5f, ty), tb, f2 * 1.12f, 0.45f);
            fx = x0 + f2 * 0.5f;
            sk_face(dl, ImVec2(fx, ty - f2 * 0.5f), f2);
        } else sk_face(dl, ImVec2(fx, y + fz * 0.5f), fz);
        sk_bar(dl, cx - 80, y + fz + 20, 160, 12);
        sk_bar(dl, cx - 55, y + fz + 44, 110);
        sk_bar(dl, cx - 40, y + fz + 68, 80, 20);
        for (int i = 0; i < 4; i++) { float x = a.x + 10 + (lw - 20) * (i + 0.5f) / 4; sk_bar(dl, x - 14, y + fz + 112, 28, 11); sk_bar(dl, x - 24, y + fz + 130, 48, 7); }
    }
    else {
        const AwRow& f = aw.rows[0];
        const float rest = 28 + line + 8 + 40 + line + 18 + 2 * line + 60;     // everything below the face
        float fz = av.y - 112 - rest, y = a.y + 112;
        if (fz > 168) fz = 168;
        if (fz < 60) fz = 60;
        float slack = av.y - 112 - rest - fz;
        if (slack > 0) y += slack * 0.35f;
        if (tid >= 0) {
            float f2 = floorf((in - tg) * 0.52f);
            if (f2 > fz) f2 = fz;
            const float tb = in - tg - f2 < f2 * 0.96f ? in - tg - f2 : f2 * 0.96f, x0 = floorf(cx - (f2 + tg + tb) * 0.5f), fx = x0 + f2 * 0.5f, fy = y + fz;
            draw_face(dl, as_spot(f), ImVec2(fx, fy - f2 * 0.5f), f2);
            badge(dl, f.team, ImVec2(fx + f2 * 0.22f, fy - 42), 44);
            draw_trophy(dl, tid, ImVec2(x0 + f2 + tg + tb * 0.5f, fy), tb, f2 * 1.12f);
        } else {
            draw_face(dl, as_spot(f), ImVec2(cx, y + fz * 0.5f), fz);
            badge(dl, f.team, ImVec2(cx + fz * 0.22f, y + fz - 46), 48);
        }
        y += fz + 12;
        big_text(dl, g_mid, 22, cx, y, f.hl ? GOLDU : WHITE, f.name); y += 28;
        big_text(dl, ImGui::GetFont(), 17, cx, y, SOFT, f.club); y += line + 8;
        big_text(dl, g_big, 30, cx, y, GOLDU, f.value); y += 34;
        big_text(dl, ImGui::GetFont(), 17, cx, y, SOFT, aw.unit); y += line + 14;
        const int nn = (int)f.num.size();
        for (int i = 0; i < nn; i++) {                                         // the numbers, two lines each
            float x = a.x + 10 + (lw - 20) * (i + 0.5f) / nn, m = (lw - 20) / nn - 4;
            big_text(dl, ImGui::GetFont(), 17, x, y, WHITE, f.num[i]);
            std::string lb = i < (int)aw.cols.size() ? aw.cols[i] : "";
            ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(14, 10000, 0, lb.c_str());
            if (ts.x > m && lb == "Clean sheets") lb = "Clean s.";
            if (ts.x > m && lb == "Avg rating") lb = "Rating";
            big_text(dl, ImGui::GetFont(), 14, x, y + line + 1, SOFT, lb);
        }
    }
    const char* q = aw.how.empty() ? "" : IC_INFO "  How is this scored?";
    ImVec2 qs = ImGui::CalcTextSize(q), qa(floorf(cx - qs.x * 0.5f), z.y - line - 14);
    ImGui::SetCursorScreenPos(ImVec2(qa.x - 8, qa.y - 6));
    if (*q) ImGui::InvisibleButton("how", ImVec2(qs.x + 16, qs.y + 12)); else ImGui::Dummy(ImVec2(1, 1));
    bool how = ImGui::IsItemHovered();
    dl->AddText(qa, how ? GOLDU : SOFT, q);
    if (*q) dl->AddLine(ImVec2(qa.x, qa.y + qs.y + 1), ImVec2(qa.x + qs.x, qa.y + qs.y + 1), how ? GOLDU : IM_COL32(195, 205, 226, 90));
    if (how && !aw.how.empty()) {
        ImGui::BeginTooltip();
        for (const std::string& h : aw.how) ImGui::TextUnformatted(h.c_str());
        ImGui::EndTooltip();
    }
    // right: everyone else
    ImVec2 b(z.x + gap, o.y), d(o.x + av.x, z.y);
    glass_card(dl, b, d);
    const int nc = (int)aw.cols.size();
    const float vx = d.x - 26, cwid = 84;                                      // right edge of the values, width of a number column
    auto colx = [&](int i) { return vx - 84 - cwid * (nc - 1 - i) - cwid * 0.5f; };
    auto head = [&](float x, const char* s, int how2) { ImVec2 t = ImGui::GetFont()->CalcTextSizeA(15, 10000, 0, s); dl->AddText(ImGui::GetFont(), 15, ImVec2(how2 == 0 ? x : how2 == 1 ? x - t.x * 0.5f : x - t.x, b.y + 12), GOLDU, s); };
    head(b.x + 16, "#", 0); head(b.x + 100, "Player", 0);
    for (int i = 0; i < nc; i++) head(colx(i), aw.cols[i].c_str(), 1);
    std::string un = aw.unit;
    if (!un.empty()) un[0] = (char)toupper(un[0]);
    head(vx, un.c_str(), 2);
    dl->AddLine(ImVec2(b.x + 12, b.y + 36), ImVec2(d.x - 12, b.y + 36), IM_COL32(255, 255, 255, 40));
    ImGui::SetCursorScreenPos(ImVec2(b.x + 6, b.y + 40));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
    ImGui::PushID(cur);                                                        // every award keeps its own place in the list
    ImGui::BeginChild("list", ImVec2(d.x - b.x - 10, d.y - b.y - 48), 0, ImGuiWindowFlags_NoBackground);
    ImDrawList* ld = ImGui::GetWindowDrawList();
    const float rh = 46;
    const int n = (int)aw.rows.size() - 1;
    if (n < 10) {                                                              // empty places below the few that are there
        const ImVec2 p = ImGui::GetCursorScreenPos();
        for (int i = n > 0 ? n : 0; i < 12; i++) {
            const float my = p.y + rh * (i + 0.5f);
            sk_face(ld, ImVec2(b.x + 70, my), 38);
            sk_bar(ld, b.x + 100, my - 12, 120 + 14 * (i * 5 % 4));
            sk_bar(ld, b.x + 100, my + 4, 84 + 12 * (i * 3 % 5), 7);
            for (int c = 0; c < nc; c++) sk_bar(ld, colx(c) - 11, my - 5, 22);
            sk_bar(ld, vx - 38, my - 5, 38);
        }
    }
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGuiListClipper clip;
    clip.Begin(n > 0 ? n : 0, rh);
    while (clip.Step()) for (int i = clip.DisplayStart; i < clip.DisplayEnd; i++) {
        const AwRow& r = aw.rows[i + 1];
        ImVec2 p = ImGui::GetCursorScreenPos();
        const float my = p.y + rh * 0.5f;
        if (r.hl) ld->AddRectFilled(ImVec2(p.x, p.y + 1), ImVec2(vx + 8, p.y + rh - 1), IM_COL32(242, 199, 77, 26), 7);
        else if (i % 2 == 0) ld->AddRectFilled(ImVec2(p.x, p.y + 1), ImVec2(vx + 8, p.y + rh - 1), IM_COL32(255, 255, 255, 9), 7);
        const ImU32 col = r.hl ? GOLDU : WHITE;
        char no[8]; snprintf(no, sizeof no, "%d", i + 2);
        ld->AddText(ImVec2(b.x + 16, my - line * 0.5f), SOFT, no);
        draw_face(ld, as_spot(r), ImVec2(b.x + 70, my), 38);
        const float nx = b.x + 100, nw = (nc ? colx(0) - cwid * 0.5f : vx - 90) - 40 - nx;
        text_at(ld, ImVec2(nx, my - line), col, cut_text(fit_name(r.name, nw), nw).c_str(), nw);
        text_at(ld, ImVec2(nx, my), SOFT, cut_text(r.club, nw).c_str(), nw);
        badge(ld, r.team, ImVec2(nx + nw + 4, my - 14), 28);
        for (int c = 0; c < nc && c < (int)r.num.size(); c++) {
            float tw = ImGui::CalcTextSize(r.num[c].c_str()).x;
            ld->AddText(ImVec2(floorf(colx(c) - tw * 0.5f), my - line * 0.5f), col, r.num[c].c_str());
        }
        ld->AddText(ImVec2(vx - ImGui::CalcTextSize(r.value.c_str()).x, my - line * 0.5f), GOLDU, r.value.c_str());
        ImGui::Dummy(ImVec2(10, rh));
    }
    ImGui::PopStyleVar();
    ImGui::EndChild();
    ImGui::PopID();
    ImGui::PopStyleColor();
}

static void draw_award(const std::vector<Tab>& tabs, int cur) {
    const Elem* e = find_elem(tabs[cur], E_AWARD);
    if (!e) return;
    std::vector<int> ids;
    int me = 0;
    for (size_t i = 0; i < tabs.size(); i++) if (find_elem(tabs[i], E_AWARD)) { if ((int)i == cur) me = (int)ids.size(); ids.push_back((int)i); }
    draw_ranking(e->aw, "All awards", OVERVIEW, ids, me, cur);
}

// ---- the page Ceremony: the race, the nominees, the countdown, the envelope and the winner
// The window counts the reveal itself, so nothing waits for Lua: Lua is only told ("reveal N") and saves it.
static std::string g_cer_id;                   // which ceremony g_reveal belongs to
static int g_reveal = 0;                       // 0 nothing, 1 = places 30-11, 2 = 10th ... 10 = 2nd, 11 = winner
static int g_env = 0;                          // 0 no show, 1 closed envelope, 2 opening, then the winner
static const double HOLD = 2.9;                 // extra seconds with the card open, so the name has its moment
static double g_env_t = 0, g_step_t = 0;       // when it was opened / when the last place was revealed
static bool g_replay = false;                  // watched again
static std::string g_wall_id;                  // the wall of places 30 to 4: which ceremony, since when, how many were open before
static double g_wall_t = 0;
static int g_wall_from = 0;
static bool g_stage = false;                   // the show has the whole screen: no header

static std::string ordinal(int n) {
    const char* s = "th";
    if (n % 100 < 11 || n % 100 > 13) { if (n % 10 == 1) s = "st"; else if (n % 10 == 2) s = "nd"; else if (n % 10 == 3) s = "rd"; }
    return std::to_string(n) + s;
}
static void set_reveal(int n) {
    if (n <= g_reveal) return;
    g_reveal = n;
    g_step_t = now_ms();
    g_events.push_back("reveal " + std::to_string(n));
}
static float ease(double t, double from, double len) {                          // 0 .. 1, soft at both ends
    double x = len > 0 ? (t - from) / len : (t >= from);
    if (x <= 0) return 0;
    if (x >= 1) return 1;
    return (float)(x * x * (3 - 2 * x));
}
static ImU32 fade(ImU32 c, float a) { return (c & 0x00FFFFFF) | ((ImU32)(((c >> 24) & 255) * (a < 0 ? 0 : a > 1 ? 1 : a)) << 24); }
static bool gold_button(const char* label, float cx, float y, float w, float h = 38) {
    ImGui::SetCursorScreenPos(ImVec2(floorf(cx - w * 0.5f), y));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.12f, 0.09f, 0.0f, 1));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.95f, 0.78f, 0.30f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 0.87f, 0.46f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.85f, 0.68f, 0.22f, 1));
    bool r = ImGui::Button(label, ImVec2(w, h));
    ImGui::PopStyleColor(4);
    return r;
}
static bool soft_button(const char* label, float cx, float y, float w, float h = 30) {
    ImGui::SetCursorScreenPos(ImVec2(floorf(cx - w * 0.5f), y));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(1, 1, 1, 0.08f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1, 1, 1, 0.18f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(1, 1, 1, 0.12f));
    bool r = ImGui::Button(label, ImVec2(w, h));
    ImGui::PopStyleColor(3);
    return r;
}
static void player_tip(const AwRow& r, const std::vector<std::string>& cols) {
    ImGui::BeginTooltip();
    ImGui::TextUnformatted(r.name.c_str());
    ImGui::TextColored(MUTED, "%s", r.club.c_str());
    std::string t;
    for (size_t i = 0; i < r.num.size() && i < cols.size(); i++) t += (t.empty() ? "" : "   ") + cols[i] + " " + r.num[i];
    ImGui::TextUnformatted(t.c_str());
    ImGui::EndTooltip();
}
// faces side by side. first >= 0: with their place, starting there
static void face_grid(const Award& aw, int from, int to, int cols, ImVec2 a, ImVec2 z, int first) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const int n = to - from, rows = (n + cols - 1) / cols;
    if (n <= 0) return;
    const float cw = (z.x - a.x) / cols, ch = (z.y - a.y) / rows, small = 15;
    float fz = ch - 2 * small - 16;
    if (fz > cw - 26) fz = cw - 26;
    if (fz > 112) fz = 112;
    if (fz < 30) fz = 30;
    for (int i = 0; i < n; i++) {
        const AwRow& r = aw.rows[from + i];
        ImVec2 p(a.x + cw * (i % cols), a.y + ch * (i / cols));
        const float cx = p.x + cw * 0.5f, top = p.y + (ch - fz - 2 * small - 8) * 0.5f;
        draw_face(dl, as_spot(r), ImVec2(cx, top + fz * 0.5f), fz);
        badge(dl, r.team, ImVec2(cx + fz * 0.5f - fz * 0.28f, top + fz - fz * 0.34f), fz * 0.34f);
        ImFont* f = ImGui::GetFont();
        std::string nm = fit_name(r.name, (cw - 6) * 17 / small);
        nm = cut_text(nm, (cw - 6) * 17 / small);
        big_text(dl, f, small, cx, top + fz + 6, r.hl ? ImGui::GetColorU32(GOLD) : IM_COL32(240, 243, 250, 255), nm);
        if (first >= 0) {                                                       // the place, at the upper left of the face
            ImVec2 c(cx - fz * 0.40f, top + fz * 0.14f);
            dl->AddCircleFilled(c, 13, IM_COL32(16, 26, 50, 255), 24);
            dl->AddCircle(c, 13, IM_COL32(242, 199, 77, 200), 24, 1.3f);
            big_text(dl, f, 15, c.x, c.y - 9, ImGui::GetColorU32(GOLD), std::to_string(first + i));
        }
        big_text(dl, f, 14, cx, top + fz + 6 + small + 1, IM_COL32(195, 205, 226, 255), cut_text(r.club, (cw - 6) * 17 / 14.0f));
        if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(p, ImVec2(p.x + cw, p.y + ch))) player_tip(r, aw.cols);
    }
}
static void beam(ImDrawList* dl, float x, float ang, float len, float w0, float w1, ImVec4 c) {     // soft stage light from above
    const ImVec2 d(sinf(ang), cosf(ang)), s(d.y, -d.x), top(x, -20), end(x + d.x * len, -20 + d.y * len);
    const ImU32 on = ImGui::ColorConvertFloat4ToU32(c), off = on & 0x00FFFFFF;
    const ImVec2 uv = ImGui::GetFontTexUvWhitePixel(), p[6] = {
        ImVec2(top.x - s.x * w0, top.y - s.y * w0), top, ImVec2(top.x + s.x * w0, top.y + s.y * w0),
        ImVec2(end.x - s.x * w1, end.y - s.y * w1), end, ImVec2(end.x + s.x * w1, end.y + s.y * w1) };
    const ImU32 col[6] = { off, on, off, off, off, off };
    dl->PrimReserve(12, 6);
    const ImDrawIdx b = (ImDrawIdx)dl->_VtxCurrentIdx;
    for (int k : { 0, 1, 4, 0, 4, 3, 1, 2, 5, 1, 5, 4 }) dl->PrimWriteIdx((ImDrawIdx)(b + k));
    for (int i = 0; i < 6; i++) dl->PrimWriteVtx(p[i], uv, col[i]);
}
// everything drawn since `from` is pressed together towards the height y: a flap that swings
static void squash(ImDrawList* dl, int from, float y, float k) {
    for (int i = from; i < dl->VtxBuffer.Size; i++) dl->VtxBuffer[i].pos.y = y + (dl->VtxBuffer[i].pos.y - y) * k;
}

static void draw_show(const Elem& e) {
    const Award& aw = e.aw;
    const AwRow& w = aw.rows[0];
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 ds = io.DisplaySize, wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
    const float cx = floorf(wp.x + ws.x * 0.5f), y0 = wp.y, H = ws.y;
    const ImU32 GOLDU = ImGui::GetColorU32(GOLD), SOFT = IM_COL32(195, 205, 226, 255), WHITE = IM_COL32(240, 243, 250, 255), INK = IM_COL32(11, 23, 48, 255);
    const double now = now_ms(), real = g_env == 2 ? (now - g_env_t) / 1000 : g_env == 1 ? 0 : 1e6;  // seconds since it was opened
    const double t = real < 3.0 ? real : real < 3.0 + HOLD ? 3.0 : real - HOLD;                       // the show: it waits at 3.0 while the name is read
    const bool closed = g_env == 1;
    // the room goes dark, a glow in the club colours stays
    const float dark = closed ? ease((now - g_step_t) / 1000, 0, 0.6) : 1;
    ImDrawList* bg = ImGui::GetBackgroundDrawList();                           // behind the header
    bg->AddRectFilled(ImVec2(0, 0), ds, fade(IM_COL32(4, 8, 20, 215), dark));
    const float fin = ease(t, 3.5, 0.9);
    TeamCol tc = { { 0.9f, 0.8f, 0.5f }, { 0.9f, 0.8f, 0.5f } };
    EnterCriticalSection(&g_pcs);
    auto it = g_teamcol.find(w.team);
    if (it != g_teamcol.end()) tc = it->second;
    LeaveCriticalSection(&g_pcs);
    if (fin > 0) {
        const float sw = 0.13f * sinf((float)(now * 0.00045)), L = ds.y * 1.12f;
        auto warm = [&](const float* c, float a) { return ImVec4(1.0f * 0.72f + c[0] * 0.28f, 0.91f * 0.72f + c[1] * 0.28f, 0.69f * 0.72f + c[2] * 0.28f, a * fin); };
        beam(bg, ds.x * 0.27f, 0.24f + sw, L, 14, ds.y * 0.20f, warm(tc.a, 0.34f));
        beam(bg, ds.x * 0.73f, -0.24f + sw * 0.8f, L, 14, ds.y * 0.20f, warm(tc.b, 0.34f));
        beam(bg, ds.x * 0.50f, -sw * 0.5f, L, 10, ds.y * 0.26f, warm(tc.a, 0.16f));
        for (int i = 0; i < 46; i++) {                                          // gold dust
            const float r1 = fmodf(i * 0.6180340f, 1), r2 = fmodf(i * 0.7548777f, 1), r3 = fmodf(i * 0.5698403f, 1);
            const float k = fmodf((float)(now * 0.001 * (0.05 + 0.05 * r3)) + r2, 1), al = sinf(k * 3.14159f);
            ImVec2 p(ds.x * (0.04f + 0.92f * r1) + 14 * sinf((float)(now * 0.0006) + i), ds.y * (1.02f - 0.85f * k));
            bg->AddCircleFilled(p, 1.0f + 1.5f * r3, fade(IM_COL32(246, 206, 96, 190), al * fin * (0.4f + 0.6f * r2)), 8);
        }
    }

    // ---- the envelope: a navy cover with gold frames, a lining with a fine pattern, ivory paper
    if (t < 3.7) {
        const float cw = 540, ch = 204, hinge = floorf(y0 + H * 0.5f), out = 1 - ease(t, 3.0, 0.6);
        const float x0 = cx - cw * 0.5f, x1 = cx + cw * 0.5f, a = out * dark;
        const float flap = ease(t, 0.05, 0.42), in = ease(t, 0.47, 0.42);
        const ImU32 NAVY = IM_COL32(17, 29, 56, 255), DEEP = IM_COL32(11, 20, 42, 255), PAPER = IM_COL32(250, 246, 235, 255), BRONZE = IM_COL32(150, 112, 28, 255);
        ImFont* small = ImGui::GetFont();
        // letters with air between them, centred
        auto spaced = [&](float size, float x, float y, ImU32 col, const char* s, float air) {
            float tw = -air;
            for (const char* p = s; *p; p++) { char c[2] = { *p, 0 }; tw += small->CalcTextSizeA(size, 1000, 0, c).x + air; }
            x -= tw * 0.5f;
            for (const char* p = s; *p; p++) { char c[2] = { *p, 0 }; dl->AddText(small, size, ImVec2(x, y), col, c); x += small->CalcTextSizeA(size, 1000, 0, c).x + air; }
        };
        // fine diagonal lines inside a rectangle
        auto weave = [&](float ax, float ay, float bx, float by2, float step, ImU32 col) {
            for (float s = ax + ay; s < bx + by2; s += step) {
                float xa = s - by2 > ax ? s - by2 : ax, xb = s - ay < bx ? s - ay : bx;
                if (xb > xa) dl->AddLine(ImVec2(xa, s - xa), ImVec2(xb, s - xb), col, 1);
            }
            for (float s = ax - by2; s < bx - ay; s += step) {
                float xa = s + ay > ax ? s + ay : ax, xb = s + by2 < bx ? s + by2 : bx;
                if (xb > xa) dl->AddLine(ImVec2(xa, xa - s), ImVec2(xb, xb - s), col, 1);
            }
        };
        // two gold frames with small diamonds in the corners
        auto frame = [&](float ax, float ay, float bx, float by2, ImU32 col) {
            dl->AddRect(ImVec2(ax + 11, ay + 11), ImVec2(bx - 11, by2 - 11), col, 3, 0, 1.6f);
            dl->AddRect(ImVec2(ax + 16, ay + 16), ImVec2(bx - 16, by2 - 16), fade(col, 0.45f), 2, 0, 1.0f);
            for (int i = 0; i < 4; i++) {
                ImVec2 c(i & 1 ? bx - 13.5f : ax + 13.5f, i & 2 ? by2 - 13.5f : ay + 13.5f);
                dl->AddQuadFilled(ImVec2(c.x, c.y - 7), ImVec2(c.x + 7, c.y), ImVec2(c.x, c.y + 7), ImVec2(c.x - 7, c.y), col);
            }
        };
        // a line that thins out on both sides of a small diamond
        auto rule = [&](float y, float half2, ImU32 col) {
            const ImU32 no = col & 0x00FFFFFF;
            dl->AddRectFilledMultiColor(ImVec2(cx - half2, y - 0.8f), ImVec2(cx - 9, y + 0.8f), no, col, col, no);
            dl->AddRectFilledMultiColor(ImVec2(cx + 9, y - 0.8f), ImVec2(cx + half2, y + 0.8f), col, no, no, col);
            dl->AddQuadFilled(ImVec2(cx, y - 4), ImVec2(cx + 4, y), ImVec2(cx, y + 4), ImVec2(cx - 4, y), col);
        };
        const int all0 = dl->VtxBuffer.Size;
        for (int i = 6; i >= 1; i--)                                            // a soft shadow
            dl->AddRectFilled(ImVec2(x0 - i * 3, hinge - ch * in - i * 3 + 7), ImVec2(x1 + i * 3, hinge + ch + i * 3 + 9), fade(IM_COL32(0, 0, 0, 26), a), 12 + i * 3.0f);
        if (in > 0) {                                                           // the lining of the cover, above the hinge
            int v = dl->VtxBuffer.Size;
            dl->AddRectFilled(ImVec2(x0, hinge - ch), ImVec2(x1, hinge), fade(DEEP, a), 10, ImDrawFlags_RoundCornersTop);
            weave(x0 + 16, hinge - ch + 16, x1 - 16, hinge - 10, 17, fade(IM_COL32(242, 199, 77, 24), a));
            dl->AddRect(ImVec2(x0 + 11, hinge - ch + 11), ImVec2(x1 - 11, hinge - 7), fade(IM_COL32(242, 199, 77, 150), a), 3, 0, 1.3f);
            draw_logo(dl, ImVec2(cx, hinge - ch * 0.5f), 136, fade(GOLDU, a * 0.93f), 9);   // in silver and a little see-through, so it looks printed on the lid
            squash(dl, v, hinge, in);
        }
        if (flap > 0) {                                                         // the paper
            dl->AddRectFilled(ImVec2(x0, hinge), ImVec2(x1, hinge + ch), fade(PAPER, a), 10, ImDrawFlags_RoundCornersBottom);
            dl->AddRectFilledMultiColor(ImVec2(x0, hinge), ImVec2(x1, hinge + 16), fade(IM_COL32(60, 45, 10, 60), a), fade(IM_COL32(60, 45, 10, 60), a), IM_COL32(60, 45, 10, 0), IM_COL32(60, 45, 10, 0));
            dl->AddRect(ImVec2(x0 + 11, hinge + 11), ImVec2(x1 - 11, hinge + ch - 11), fade(IM_COL32(178, 138, 44, 255), a), 3, 0, 1.3f);
            spaced(13, cx, hinge + 31, fade(BRONZE, a), "WORLD PLAYER OF THE SEASON", 2.2f);
            const float nx01 = (float)((real - 1.3) / 1.7), nl = nx01 < 0 ? 0 : nx01 > 1 ? 1 : nx01, nm = nl * nl * (3 - 2 * nl);   // slowly, after a short pause
            if (nm > 0) {
                ImFont* f = g_huge ? g_huge : g_big;
                float sz = g_huge ? 40.0f : 30.0f, tw = f ? f->CalcTextSizeA(sz, 10000, 0, w.name.c_str()).x : 0;
                if (tw > cw - 70) sz *= (cw - 70) / tw;
                big_text(dl, f, sz, cx, hinge + ch * 0.5f - sz * 0.62f + 2, fade(INK, nm * a), w.name);
                rule(hinge + ch * 0.5f + 36, 120 * nm, fade(IM_COL32(178, 138, 44, 255), nm * a));
                spaced(13, cx, hinge + ch - 46, fade(BRONZE, nm * a), e.b.c_str(), 2.2f);
            }
        }
        if (flap < 1) {                                                         // the cover, still closed or swinging up
            int v = dl->VtxBuffer.Size;
            const bool over = closed && dark > 0.9f && ImGui::IsMouseHoveringRect(ImVec2(x0, hinge - ch * 0.5f), ImVec2(x1, hinge + ch * 0.5f));
            const ImU32 g = fade(over ? IM_COL32(255, 220, 120, 255) : GOLDU, a);
            dl->AddRectFilled(ImVec2(x0, hinge), ImVec2(x1, hinge + ch), fade(NAVY, a), 10, flap > 0 ? ImDrawFlags_RoundCornersBottom : ImDrawFlags_RoundCornersAll);
            weave(x0 + 17, hinge + 17, x1 - 17, hinge + ch - 17, 26, fade(IM_COL32(255, 255, 255, over ? 13 : 8), a));
            frame(x0, hinge, x1, hinge + ch, g);
            draw_logo(dl, ImVec2(cx, hinge + 45), 36, g, 8);
            spaced(13, cx, hinge + 70, fade(IM_COL32(205, 214, 234, 255), a), "THE WINNER OF THE", 2.6f);
            big_text(dl, g_big, 30, cx, hinge + 89, g, "World Player of the Season");
            rule(hinge + 139, 130, g);
            spaced(14, cx, hinge + 152, fade(IM_COL32(205, 214, 234, 255), a), e.b.c_str(), 2.6f);
            squash(dl, v, hinge, 1 - flap);
        }
        const float grow = 1 + 0.10f * (1 - out);                               // it comes closer while it fades
        const float mv = -ch * 0.5f * (1 - ease(t, 0.05, 0.84));                // closed: the card is in the middle; open: the hinge is
        for (int i = all0; i < dl->VtxBuffer.Size; i++) {
            ImVec2& p = dl->VtxBuffer[i].pos;
            p.x = cx + (p.x - cx) * grow; p.y = hinge + (p.y - hinge) * grow + mv;
        }
        if (closed && dark > 0.9f) {
            const ImVec2 k0(x0, hinge - ch * 0.5f), k1(x1, hinge + ch * 0.5f);
            ImGui::SetCursorScreenPos(k0);
            if (ImGui::InvisibleButton("envelope", ImVec2(k1.x - k0.x, k1.y - k0.y))) { g_env = 2; g_env_t = now; if (!g_replay) set_reveal(11); }
            if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            big_text(dl, ImGui::GetFont(), 17, cx, k1.y + 30, fade(SOFT, 0.55f + 0.35f * g_breath), "Click to open");
        }
    }
    if (closed) return;
    if (g_env == 2 && t > 0.9 && t < 6.5 && ImGui::IsMouseClicked(0)) g_env_t = now - 7000 - HOLD * 1000;          // a click jumps to the end

    // ---- the winner
    if (fin > 0) {
        const float portrait = H * 0.31f < 210 ? floorf(H * 0.31f) : 210, top = y0 + H * 0.055f;
        big_text(dl, g_mid, 22, cx, top, fade(GOLDU, fin), "World Player of the Season " + e.b);
        const ImVec2 c(cx, top + 52 + portrait * 0.5f + 8);
        const float face = ease(t, 4.5, 0.7), ring = ease(t, 4.0, 1.2);
        dl->AddCircleFilled(c, portrait * 0.5f, fade(IM_COL32(11, 23, 48, 255), fin), 64);
        ID3D11ShaderResourceView* v = get_pic(1, w.pid, portrait);
        if (v) dl->AddImageRounded((ImTextureID)(intptr_t)v, ImVec2(c.x - portrait * 0.5f, c.y - portrait * 0.5f), ImVec2(c.x + portrait * 0.5f, c.y + portrait * 0.5f),
                                   ImVec2(0, 0), ImVec2(1, 1), fade(IM_COL32(255, 255, 255, 255), face), portrait * 0.5f);
        if (ring > 0) {
            dl->PathArcTo(c, portrait * 0.5f + 9, -1.5708f, -1.5708f + 6.28319f * ring, 72);
            dl->PathStroke(GOLDU, 0, 3.5f);
        }
        if (face > 0) {
            ImVec2 p(c.x + portrait * 0.30f, c.y + portrait * 0.22f);
            badge(dl, w.team, p, 60, face);
        }
        const float tr = ease(t, 5.2, 0.8);                                     // the trophy rises next to him, then a light runs over it
        if (tr > 0) {
            const float th = portrait * 1.10f, tx = c.x + portrait * 0.5f + 9 + 48 + th * 0.28f, foot = c.y + portrait * 0.5f + 9 + 34 * (1 - tr);
            for (int i = 1; i <= 26; i++) dl->AddCircleFilled(ImVec2(tx, foot - th * 0.55f), th * 0.029f * i, fade(IM_COL32(246, 206, 96, 2), tr), 64);
            draw_trophy(dl, 0, ImVec2(tx, foot), th * 0.7f, th, tr, (float)((t - 5.9) / 1.1));
        }
        // the name, with a light running over it once
        float y = c.y + portrait * 0.5f + 24;
        ImFont* f = g_huge ? g_huge : g_big ? g_big : ImGui::GetFont();
        const float sz = g_huge ? 40.0f : 30.0f, tw = f->CalcTextSizeA(sz, 10000, 0, w.name.c_str()).x, nx = floorf(cx - tw * 0.5f), na = ease(t, 4.7, 0.6);
        dl->AddText(f, sz, ImVec2(nx, y), fade(GOLDU, na), w.name.c_str());
        const float sh = (float)((t - 5.3) / 1.0);
        if (sh > 0 && sh < 1) for (int i = -3; i <= 3; i++) {
            const float x = nx - 60 + (tw + 120) * sh + i * 9;
            ImVec4 clip(x, y, x + 9, y + sz + 8);
            dl->AddText(f, sz, ImVec2(nx, y), IM_COL32(255, 255, 255, 230 - 55 * abs(i)), w.name.c_str(), nullptr, 0, &clip);
        }
        y += sz + 8;
        big_text(dl, ImGui::GetFont(), 17, cx, y, fade(SOFT, na), w.club);
        y += 36;
        // numbers count up
        const float st = ease(t, 5.4, 1.0);
        if (st > 0) {
            std::vector<std::pair<std::string, std::string>> q;
            for (size_t i = 0; i < w.num.size() && i < aw.cols.size(); i++) q.push_back({ w.num[i], aw.cols[i] });
            q.push_back({ w.value, "Points" });
            for (size_t i = 0; i < q.size(); i++) {
                const float x = cx + (i - (q.size() - 1) * 0.5f) * 112;
                char b[24];
                const char* dot = strchr(q[i].first.c_str(), '.');
                snprintf(b, sizeof b, "%.*f", dot ? (int)strlen(dot) - 1 : 0, atof(q[i].first.c_str()) * st);
                big_text(dl, g_big, 30, x, y, fade(i + 1 == q.size() ? GOLDU : WHITE, st), b);
                big_text(dl, ImGui::GetFont(), 15, x, y + 34, fade(SOFT, st), q[i].second);
            }
            y += 64;
            if (!e.a.empty()) big_text(dl, ImGui::GetFont(), 17, cx, y, fade(WHITE, st), cut_text("Won: " + e.a, ws.x * 0.8f));
            // 2nd and 3rd at the sides
            for (int i = 1; i <= 2 && i < (int)aw.rows.size(); i++) {
                const AwRow& r = aw.rows[i];
                const float x = cx + (i == 1 ? -1 : 1) * ws.x * 0.335f, py = c.y + 6, z = 88;
                Spot s = as_spot(r);
                s.hl = false;
                draw_face(dl, s, ImVec2(x, py), z);
                dl->AddCircle(ImVec2(x, py), z * 0.5f + 5, GOLDU, 48, 1.8f);
                big_text(dl, ImGui::GetFont(), 17, x, py + z * 0.5f + 14, GOLDU, ordinal(i + 1) + " place");
                big_text(dl, ImGui::GetFont(), 17, x, py + z * 0.5f + 34, r.hl ? GOLDU : WHITE, r.name);
                big_text(dl, ImGui::GetFont(), 15, x, py + z * 0.5f + 54, SOFT, r.club);
            }
        }
    }
    if (t > 6.5) {
        const float by = y0 + H - 46;
        if (soft_button(IC_LIST "  Full ranking", cx - 82, by, 150, 34)) g_full = true;
        if (soft_button(IC_REFRESH "  Watch again", cx + 82, by, 150, 34)) { g_env = 1; g_replay = true; g_step_t = now; }
    }
}

static void draw_ceremony(const Tab& t, int tab) {
    const Elem* e = find_elem(t, E_CER);
    g_stage = false;
    static long seen = 0;
    if (g_stage_reset || g_frames > seen + 2) { g_env = 0; g_replay = g_full = false; g_stage_reset = false; g_wall_id.clear(); }      // opened again
    seen = g_frames;
    if (!e) return;
    const Award& aw = e->aw;
    const std::string& state = e->box.title;
    const int n = (int)aw.rows.size();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 GOLDU = ImGui::GetColorU32(GOLD), SOFT = IM_COL32(195, 205, 226, 255), WHITE = IM_COL32(240, 243, 250, 255);
    const float line = ImGui::GetTextLineHeight(), gap = 10;
    ImVec2 o = ImGui::GetCursorScreenPos(), av = ImGui::GetContentRegionAvail(), z(o.x + av.x, o.y + av.y);
    const float cx = floorf((o.x + z.x) * 0.5f);
    if (state == "ceremony" && n > 0) {
        if (g_cer_id != e->box.big) { g_cer_id = e->box.big; g_reveal = e->box.tab; g_env = 0; g_replay = g_full = false; }
        else if (e->box.tab > g_reveal) g_reveal = e->box.tab;
        if (g_env > 0 || g_reveal >= 11) {
            if (g_full) { draw_ranking(aw, "Back", tab, {}, 0, 900); return; }
            draw_show(*e);
            g_stage = g_env == 1 || (g_env == 2 && now_ms() - g_env_t < 6500 + HOLD * 1000);
            return;
        }
        if (g_reveal == 0) {
            g_wall_id.clear();
            glass_card(dl, o, z);
            float y = o.y + av.y * 0.26f;
            icon_at(dl, IC_CROWN, ImVec2(cx, y - 34), 52, GOLDU);
            big_text(dl, g_huge ? g_huge : g_big, g_huge ? 40.0f : 30.0f, cx, y, GOLDU, "World Player of the Season"); y += 52;
            big_text(dl, g_mid, 22, cx, y, WHITE, e->b); y += 56;
            big_text(dl, ImGui::GetFont(), 17, cx, y, SOFT, "The votes are in. " + std::to_string(n) + " nominees, one winner."); y += 46;
            if (gold_button(IC_MAIL "  Start the ceremony", cx, y, 230, 44)) set_reveal(1);
            return;
        }
        const int last = 4;                                                     // the final three have their own stage
        if (g_reveal < 8 && n > 3) {                                            // ---- places 30 to 4: a wall that fills by itself
            const int cells = n - 3, known = g_reveal >= 2 ? (n - (12 - g_reveal) + 1) : 0;       // known: seen in an older session
            if (g_wall_id != e->box.big) { g_wall_id = e->box.big; g_wall_t = now_ms(); g_wall_from = known; }
            const double t = (now_ms() - g_wall_t) / 1000 - 0.5;
            // when does cell i open? a steady beat, slower near the end, a breath for your own players
            auto beat = [&](int i) { int p = n - i; return (p <= 6 ? 1.5 : p <= 10 ? 1.0 : 0.55) + (aw.rows[p - 1].hl ? 0.7 : 0.0); };
            int shown = g_wall_from;
            double at = 0, since = 0;
            while (shown < cells && t >= at) { since = t - at; at += beat(shown); shown++; }
            const bool done = shown >= cells;
            // left: the place that was just opened
            const float lw = av.x * 0.25f < 270 ? 270 : floorf(av.x * 0.25f);
            ImVec2 lz(o.x + lw, z.y);
            const float lx = floorf(o.x + lw * 0.5f);
            glass_card(dl, o, lz);
            if (shown > 0) {
                const int p = n - shown + 1;
                const AwRow& r = aw.rows[p - 1];
                const float k = ease(since, 0, 0.28), fz = lw * 0.60f < 200 ? lw * 0.60f : 200, fy = o.y + av.y * 0.19f;
                if (r.hl) dl->AddRect(o, lz, fade(GOLDU, 0.35f + 0.65f * (1 - ease(since, 0, 0.9))), 12, 0, 2.5f);
                big_text(dl, g_huge ? g_huge : g_big, g_huge ? 40.0f : 30.0f, lx, o.y + av.y * 0.065f, GOLDU, ordinal(p));
                dl->AddCircle(ImVec2(lx, fy + fz * 0.5f), fz * 0.5f + 6 + 26 * ease(since, 0, 0.6), fade(GOLDU, 0.8f * (1 - ease(since, 0, 0.6))), 64, 2.5f);
                draw_face(dl, as_spot(r), ImVec2(lx, fy + fz * 0.5f), fz * (0.90f + 0.10f * k));
                badge(dl, r.team, ImVec2(lx + fz * 0.22f, fy + fz - 50), 54, k);
                float y = fy + fz + 16;
                std::string nm = fit_name(r.name, (lw - 24) * 17 / 22);
                big_text(dl, g_mid, 22, lx, y, fade(r.hl ? GOLDU : WHITE, k), nm); y += 30;
                big_text(dl, ImGui::GetFont(), 17, lx, y, fade(SOFT, k), r.club); y += 40;
                const int c = 3;
                const std::string num[] = { r.num.size() > 0 ? r.num[0] : "", r.num.size() > 1 ? r.num[1] : "", r.value };
                static const char* nn[] = { "Goals", "Assists", "Points" };
                for (int i = 0; i < c; i++) {
                    const float x = lx + (i - 1) * lw * 0.29f;
                    big_text(dl, g_mid, 22, x, y, fade(i == 2 ? GOLDU : WHITE, k), num[i]);
                    big_text(dl, ImGui::GetFont(), 14, x, y + 27, fade(SOFT, k), nn[i]);
                }
            } else {
                icon_at(dl, IC_CROWN, ImVec2(lx, o.y + av.y * 0.40f), 56, GOLDU);
                big_text(dl, g_mid, 22, lx, o.y + av.y * 0.50f, WHITE, "Here we go");
            }
            // right: the wall
            ImVec2 ra(lz.x + gap, o.y);
            glass_card(dl, ra, z);
            const float rx = floorf((ra.x + z.x) * 0.5f);
            big_text(dl, g_mid, 22, rx, ra.y + 14, GOLDU, "Places " + std::to_string(n) + " to 4");
            const int cols = 9, rows = (cells + cols - 1) / cols;
            const float gx = ra.x + 10, gy = ra.y + 50, cw = (z.x - 10 - gx) / cols, ch = (z.y - 66 - gy) / (rows ? rows : 1);
            float fz = ch - 48 < cw - 18 ? ch - 48 : cw - 18;
            if (fz < 28) fz = 28;
            for (int i = 0; i < cells; i++) {
                const int p = n - i;
                const float mx = gx + cw * (i % cols + 0.5f), ty = gy + ch * (i / cols) + (ch - fz - 42) * 0.5f, my = ty + fz * 0.5f;
                if (i >= shown) {
                    const bool next = i == shown;
                    dl->AddCircleFilled(ImVec2(mx, my), fz * 0.5f, IM_COL32(16, 26, 50, 170), 40);
                    dl->AddCircle(ImVec2(mx, my), fz * 0.5f, next ? fade(GOLDU, 0.4f + 0.5f * g_breath) : IM_COL32(255, 255, 255, 48), 40, next ? 2.0f : 1.2f);
                    big_text(dl, g_mid, 22, mx, my - 14, IM_COL32(195, 205, 226, next ? 220 : 95), std::to_string(p));
                    continue;
                }
                const AwRow& r = aw.rows[p - 1];
                const float k = i == shown - 1 ? ease(since, 0, 0.25) : 1;
                draw_face(dl, as_spot(r), ImVec2(mx, my), fz * (0.7f + 0.3f * k));
                if (i == shown - 1 && !done) dl->AddCircle(ImVec2(mx, my), fz * 0.5f + 3, fade(GOLDU, k), 40, 2.0f);
                ImVec2 c(mx - fz * 0.40f, ty + fz * 0.12f);
                dl->AddCircleFilled(c, 12, IM_COL32(16, 26, 50, 255), 24);
                dl->AddCircle(c, 12, IM_COL32(242, 199, 77, 200), 24, 1.3f);
                big_text(dl, ImGui::GetFont(), 14, c.x, c.y - 9, GOLDU, std::to_string(p));
                badge(dl, r.team, ImVec2(mx + fz * 0.22f, ty + fz * 0.66f), fz * 0.34f, k);
                std::string nm = cut_text(fit_name(r.name, (cw - 4) * 17 / 14), (cw - 4) * 17 / 14);
                big_text(dl, ImGui::GetFont(), 14, mx, ty + fz + 5, fade(r.hl ? GOLDU : WHITE, k), nm);
                big_text(dl, ImGui::GetFont(), 13, mx, ty + fz + 22, fade(SOFT, k), cut_text(r.club, (cw - 4) * 17 / 13));
                if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(ImVec2(mx - cw * 0.5f, ty), ImVec2(mx + cw * 0.5f, ty + fz + 38))) player_tip(r, aw.cols);
            }
            const float by = z.y - 56;
            if (!done) { if (soft_button(IC_SKIP "  Skip", z.x - 72, by + 8, 116, 30)) g_wall_t = now_ms() - 1e6; }
            else if (since > 0.5 || g_wall_t < now_ms() - 1e5) { if (gold_button(IC_MEDAL "  The final three", rx, by, 220, 42)) { set_reveal(8); g_step_t = 0; } }
            return;
        }
        // ---- the final three: a podium, 2nd on the left, 3rd on the right
        glass_card(dl, o, z);
        big_text(dl, g_big, 30, cx, o.y + 16, GOLDU, "The final three");
        big_text(dl, ImGui::GetFont(), 17, cx, o.y + 54, SOFT, "World Player of the Season " + e->b);
        const int low = 12 - g_reveal;                                          // the best place known: 4, 3 or 2
        const float by = z.y - 58, floor_y = by - 14, colw = av.x * 0.235f;
        for (int p : { 2, 3, 1 }) {
            if (p > n) continue;
            const AwRow& r = aw.rows[p - 1];
            const bool open = p >= low && p != 1;
            const float x = floorf(cx + (p == 2 ? -1 : p == 3 ? 1 : 0) * (colw + 14)), bh = av.y * (p == 1 ? 0.22f : p == 2 ? 0.16f : 0.11f);
            const float fz = av.y * (p == 1 ? 0.32f : 0.27f), k = open && p == low ? ease((now_ms() - g_step_t) / 1000, 0, 0.5) : 1;
            const ImVec2 b0(x - colw * 0.5f, floor_y - bh), b1(x + colw * 0.5f, floor_y);
            dl->AddRectFilled(b0, b1, p == 1 ? IM_COL32(242, 199, 77, 34) : IM_COL32(255, 255, 255, 16), 10, ImDrawFlags_RoundCornersTop);
            dl->AddRect(b0, b1, IM_COL32(242, 199, 77, p == 1 ? 200 : 110), 10, ImDrawFlags_RoundCornersTop, 1.5f);
            big_text(dl, g_huge ? g_huge : g_big, g_huge ? 40.0f : 30.0f, x, (b0.y + b1.y) * 0.5f - 24, fade(GOLDU, p == 1 ? 1.0f : 0.75f), std::to_string(p));
            const float txt = open ? 74.0f : 12.0f, fy = b0.y - txt - fz;
            const ImVec2 fc(x, fy + fz * 0.5f);
            if (open) {
                if (p == low) dl->AddCircle(fc, fz * 0.5f + 6 + 34 * ease((now_ms() - g_step_t) / 1000, 0, 0.8), fade(GOLDU, 0.8f * (1 - ease((now_ms() - g_step_t) / 1000, 0, 0.8))), 64, 3);
                draw_face(dl, as_spot(r), fc, fz * (0.86f + 0.14f * k));
                if (!r.hl) dl->AddCircle(fc, fz * 0.5f * (0.86f + 0.14f * k), GOLDU, 64, 2.0f);
                badge(dl, r.team, ImVec2(x + fz * 0.24f, fy + fz - 44), 48, k);
                big_text(dl, g_mid, 22, x, fy + fz + 6, fade(r.hl ? GOLDU : WHITE, k), cut_text(fit_name(r.name, colw * 17 / 22), colw * 17 / 22));
                big_text(dl, ImGui::GetFont(), 17, x, fy + fz + 32, fade(SOFT, k), cut_text(r.club, colw));
                std::string st = r.value + " points";
                if (r.num.size() > 1) st = r.num[0] + " goals   " + r.num[1] + " assists   " + st;
                big_text(dl, ImGui::GetFont(), 15, x, fy + fz + 52, fade(GOLDU, k), st);
            } else {
                sk_face(dl, fc, fz);
                dl->AddCircle(fc, fz * 0.5f, fade(GOLDU, p == 1 ? 0.55f + 0.45f * g_breath : p == low - 1 ? 0.4f + 0.4f * g_breath : 0.30f), 64, p == 1 ? 2.5f : 1.6f);
                if (p == 1) icon_at(dl, IC_CROWN, ImVec2(x, fy - 20), 30, GOLDU);
            }
        }
        if (g_reveal < 10) {
            std::string label = std::string(IC_MEDAL "  Reveal ") + (low == 4 ? "3rd" : "2nd") + " place";
            if (gold_button(label.c_str(), cx, by, 220, 42)) set_reveal(g_reveal + 1);
            if (soft_button(IC_SKIP "  Skip to the envelope", z.x - 122, by + 6, 204, 30)) set_reveal(10);
        } else if (gold_button(IC_MAIL "  Open the envelope", cx, by, 230, 42)) { g_env = 1; g_replay = false; g_step_t = now_ms(); }
        (void)last;
        return;
    }
    if (state == "nominees") {
        const float th = 66;
        glass_card(dl, o, ImVec2(z.x, o.y + th));
        dl->AddText(g_mid ? g_mid : ImGui::GetFont(), 22, ImVec2(o.x + 18, o.y + 10), GOLDU, ("The " + std::to_string(n) + " nominees").c_str());
        if (!e->box.text.empty()) text_at(dl, ImVec2(o.x + 18, o.y + 38), SOFT, e->box.text[0].c_str(), av.x * 0.6f);
        auto right = [&](const std::string& s, float y, ImU32 c) { dl->AddText(ImVec2(z.x - 18 - ImGui::CalcTextSize(s.c_str()).x, y), c, s.c_str()); };
        right("Ceremony", o.y + 13, GOLDU);
        if (e->box.text.size() > 1) right(e->box.text[1], o.y + 38, WHITE);
        ImVec2 g(o.x, o.y + th + gap);
        glass_card(dl, g, z);
        face_grid(aw, 0, n, 10, ImVec2(g.x + 10, g.y + 6), ImVec2(z.x - 10, z.y - 6), -1);
        return;
    }
    // the race: the way to the ceremony on top, four cards below
    const float th = 232 < av.y * 0.42f ? 232 : av.y * 0.42f;
    glass_card(dl, o, ImVec2(z.x, o.y + th));
    float y = o.y + 14;
    {                                                                           // the logo, and two lines next to it
        const std::string l2 = "World Player of the Season " + e->b;
        ImFont* bf = g_big ? g_big : ImGui::GetFont();
        const float tw = bf->CalcTextSizeA(30, 10000, 0, "The race is on").x, sw = ImGui::GetFont()->CalcTextSizeA(17, 10000, 0, l2.c_str()).x, w2 = tw > sw ? tw : sw;
        const float lx = floorf(cx - (w2 + 66) * 0.5f);
        draw_logo(dl, ImVec2(lx + 26, y + 31), 66, GOLDU);
        dl->AddText(bf, 30, ImVec2(lx + 66, y), GOLDU, "The race is on"); y += 40;
        dl->AddText(ImGui::GetFont(), 17, ImVec2(lx + 66, y), SOFT, l2.c_str()); y += 52;
    }
    const float half = av.x * 0.32f, xa = cx - half, xb = cx + half;
    float v = e->box.bar < 0 ? 0 : e->box.bar > 1 ? 1 : e->box.bar;
    dl->AddRectFilled(ImVec2(xa, y - 3), ImVec2(xb, y + 3), IM_COL32(255, 255, 255, 45), 3);
    dl->AddRectFilled(ImVec2(xa, y - 3), ImVec2(xa + half * v, y + 3), GOLDU, 3);
    dl->AddCircleFilled(ImVec2(xa + half * v, y), 13 + 3 * g_breath, IM_COL32(242, 199, 77, 50), 32);
    dl->AddCircleFilled(ImVec2(xa + half * v, y), 8, GOLDU, 24);
    for (int i = 1; i <= 2; i++) {
        ImVec2 c(xa + half * i, y);
        dl->AddCircleFilled(c, 15, IM_COL32(16, 26, 50, 255), 32);
        dl->AddCircle(c, 15, GOLDU, 32, 2.0f);
        icon_at(dl, i == 1 ? IC_LIST : IC_CROWN, c, 18, GOLDU);
        big_text(dl, g_mid, 22, c.x, y + 22, WHITE, i == 1 ? "Nominees" : "Ceremony");
        if ((int)e->box.text.size() >= i * 2) {
            big_text(dl, ImGui::GetFont(), 17, c.x, y + 50, GOLDU, e->box.text[i * 2 - 2]);
            big_text(dl, ImGui::GetFont(), 17, c.x, y + 70, SOFT, e->box.text[i * 2 - 1]);
        }
    }
    big_text(dl, ImGui::GetFont(), 17, xa, y + 24, SOFT, "Season start");

    static const Award none;
    auto part = [&](size_t i) -> const Award& { return !e->hist.empty() && i < e->hist[0].aw.size() ? e->hist[0].aw[i] : none; };
    const float top = o.y + th + gap, w = (av.x - 3 * gap) / 4, in = 14;
    auto card = [&](int i, const char* ic, const char* title, const std::string& sub) {
        ImVec2 a(floorf(o.x + i * (w + gap)), top);
        glass_card(dl, a, ImVec2(a.x + w, z.y));
        icon_at(dl, ic, ImVec2(a.x + in + 10, a.y + 21), 22, GOLDU);
        text_at(dl, ImVec2(a.x + in + 28, a.y + 12), GOLDU, title, w - 2 * in - 28);
        text_at(dl, ImVec2(a.x + in, a.y + 36), SOFT, cut_text(sub, w - 2 * in).c_str(), w - 2 * in);
        return a;
    };
    const float y0 = top + 62, room = z.y - 8 - y0;
    // 1: what counts
    {
        ImVec2 a = card(0, IC_CHART, "What counts", "How the points are earned");
        static const char* ics[] = { IC_BALL, IC_ASSIST, IC_STAR, IC_TROPHY };
        const int hn = (int)aw.how.size() < 4 ? (int)aw.how.size() : 4;
        const float rh = hn ? room / hn : 0;
        for (int i = 0; i < hn; i++) {
            size_t p1 = aw.how[i].find('|'), p2 = aw.how[i].find('|', p1 + 1);
            std::string big = aw.how[i].substr(0, p1), n1 = aw.how[i].substr(p1 + 1, p2 - p1 - 1), n2 = p2 == std::string::npos ? "" : aw.how[i].substr(p2 + 1);
            const float my = y0 + rh * (i + 0.5f);
            if (i % 2 == 0) dl->AddRectFilled(ImVec2(a.x + 6, my - rh * 0.5f + 2), ImVec2(a.x + w - 6, my + rh * 0.5f - 2), IM_COL32(255, 255, 255, 9), 8);
            dl->AddCircleFilled(ImVec2(a.x + in + 20, my), 20, IM_COL32(16, 26, 50, 230), 32);
            dl->AddCircle(ImVec2(a.x + in + 20, my), 20, IM_COL32(242, 199, 77, 120), 32, 1.2f);
            icon_at(dl, ics[i], ImVec2(a.x + in + 20, my), 22, GOLDU);
            const float nx = a.x + in + 52, nw = a.x + w - in - 48 - nx;
            text_at(dl, ImVec2(nx, my - line), WHITE, n1.c_str(), nw);
            text_at(dl, ImVec2(nx, my), SOFT, cut_text(n2, nw).c_str(), nw);
            const float bw = (g_big ? g_big : ImGui::GetFont())->CalcTextSizeA(30, 10000, 0, big.c_str()).x;
            dl->AddText(g_big ? g_big : ImGui::GetFont(), 30, ImVec2(a.x + w - in - bw, my - 19), GOLDU, big.c_str());
        }
    }
    // 2: names to watch, from A to Z
    {
        const Award& q = part(0);
        ImVec2 a = card(1, IC_EYE, "Names to watch", q.rows.empty() ? "After the first matches" : "From A to Z, no order given away");
        const float cw = (w - 12) / 2, ch = room / 4;
        for (int i = 0; i < 8; i++) {
            const float x = a.x + 6 + cw * (i % 2), my = y0 + ch * (i / 2 + 0.5f), fz = ch - 14 < 52 ? ch - 14 : 52, tx = x + 8 + fz + 8, tw = x + cw - 4 - tx;
            if (i >= (int)q.rows.size()) { sk_face(dl, ImVec2(x + 8 + fz * 0.5f, my), fz); sk_bar(dl, tx, my - 11, tw * 0.9f); sk_bar(dl, tx, my + 4, tw * 0.6f, 7); continue; }
            const AwRow& r = q.rows[i];
            draw_face(dl, as_spot(r), ImVec2(x + 8 + fz * 0.5f, my), fz);
            badge(dl, r.team, ImVec2(x + 8 + fz * 0.68f, my + fz * 0.5f - fz * 0.38f), fz * 0.38f);
            size_t sp = r.name.rfind(' ');                                      // the last name on its own line
            std::string first = sp == std::string::npos ? "" : r.name.substr(0, sp), last = sp == std::string::npos ? r.name : r.name.substr(sp + 1);
            text_at(dl, ImVec2(tx, my - (first.empty() ? line * 0.5f : line)), first.empty() ? (r.hl ? GOLDU : WHITE) : SOFT, cut_text(first.empty() ? last : first, tw).c_str(), tw);
            if (!first.empty()) text_at(dl, ImVec2(tx, my), r.hl ? GOLDU : WHITE, cut_text(last, tw).c_str(), tw);
            if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(ImVec2(x, my - ch * 0.5f), ImVec2(x + cw, my + ch * 0.5f))) player_tip(r, q.cols);
        }
    }
    // 3: your players who would be nominated today
    {
        const Award& q = part(1);
        ImVec2 a = card(2, IC_USERS, "Your players", q.rows.empty() ? "Nobody in the top " + e->a + " yet" : std::to_string(q.rows.size()) + (q.rows.size() == 1 ? " player" : " players") + " on course for a nomination");
        const float rh = room / 5;
        for (int i = 0; i < 5; i++) {
            const float my = y0 + rh * (i + 0.5f), fz = rh - 10 < 46 ? rh - 10 : 46, tx = a.x + in + fz + 10, tw = a.x + w - in - tx;
            if (i >= (int)q.rows.size()) { sk_face(dl, ImVec2(a.x + in + fz * 0.5f, my), fz); sk_bar(dl, tx, my - 12, tw * (0.55f + 0.1f * (i % 3))); sk_bar(dl, tx, my + 4, tw * 0.45f, 7); continue; }
            const AwRow& r = q.rows[i];
            draw_face(dl, as_spot(r), ImVec2(a.x + in + fz * 0.5f, my), fz);
            text_at(dl, ImVec2(tx, my - line), GOLDU, cut_text(fit_name(r.name, tw), tw).c_str(), tw);
            text_at(dl, ImVec2(tx, my), SOFT, r.num.size() > 1 ? (r.num[0] + " goals, " + r.num[1] + " assists").c_str() : "", tw);
        }
    }
    // 4: the last winner
    {
        const Award& q = part(2);
        ImVec2 a = card(3, IC_CROWN, "Reigning winner", q.rows.empty() ? "Your first ceremony is still to come" : "World Player of " + q.unit);
        const float mx = a.x + w * 0.5f, fz = room - 96 < 150 ? room - 96 : 150, fy = y0 + 4;
        if (q.rows.empty()) {
            sk_face(dl, ImVec2(mx, fy + fz * 0.5f), fz);
            sk_bar(dl, mx - 75, fy + fz + 18, 150, 12);
            sk_bar(dl, mx - 48, fy + fz + 42, 96);
            sk_bar(dl, mx - 60, fy + fz + 66, 120, 8);
        } else {
            const AwRow& r = q.rows[0];
            draw_face(dl, as_spot(r), ImVec2(mx, fy + fz * 0.5f), fz);
            if (!r.hl) dl->AddCircle(ImVec2(mx, fy + fz * 0.5f), fz * 0.5f, GOLDU, 64, 2.2f);
            badge(dl, r.team, ImVec2(mx + fz * 0.22f, fy + fz - 40), 44);
            big_text(dl, g_mid, 22, mx, fy + fz + 10, r.hl ? GOLDU : WHITE, r.name);
            big_text(dl, ImGui::GetFont(), 17, mx, fy + fz + 38, SOFT, r.club);
            if (r.num.size() > 1) big_text(dl, ImGui::GetFont(), 17, mx, fy + fz + 60, GOLDU, r.num[0] + " goals, " + r.num[1] + " assists");
        }
    }
}

// ---- the page History: one season at a time
static void draw_history(const Tab& t, int tab) {
    const Elem* e = find_elem(t, E_HIST);
    if (!e) return;
    static std::string on;                                                     // the season on screen, "" = the newest
    static long seen = 0;
    if (g_frames > seen + 2) { on.clear(); g_hfull = false; }                  // opened again
    seen = g_frames;
    const int n = (int)e->hist.size();
    int at = 0;
    for (int i = 0; i < n; i++) if (e->hist[i].title == on) at = i;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 GOLDU = ImGui::GetColorU32(GOLD), SOFT = IM_COL32(195, 205, 226, 255), WHITE = IM_COL32(240, 243, 250, 255);
    const float line = ImGui::GetTextLineHeight(), gap = 10;
    ImVec2 o = ImGui::GetCursorScreenPos(), av = ImGui::GetContentRegionAvail();
    static const Award none;
    const HSeason* hs = n ? &e->hist[at] : nullptr;
    const Award& wp = hs && !hs->aw.empty() ? hs->aw[0] : none;
    if (g_hfull && wp.rows.size() > 1) { draw_ranking(wp, "Back", tab, {}, 0, 901 + at); return; }
    // left: the season and its World Player
    float lw = floorf(av.x * 0.29f);
    if (lw < 290) lw = 290;
    if (lw > 440) lw = 440;
    ImVec2 z(o.x + lw, o.y + av.y);
    const float cx = floorf(o.x + lw * 0.5f);
    glass_card(dl, o, z);
    dl->AddRect(o, z, IM_COL32(242, 199, 77, 130), 12, 0, 1.4f);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(1, 1, 1, 0.07f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1, 1, 1, 0.16f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(1, 1, 1, 0.10f));
    int go = at;
    ImGui::SetCursorScreenPos(ImVec2(o.x + 10, o.y + 10));
    ImGui::BeginDisabled(at + 1 >= n);
    if (ImGui::ArrowButtonEx("older", ImGuiDir_Left, ImVec2(30, 30))) go = at + 1;
    ImGui::EndDisabled();
    ImGui::SetCursorScreenPos(ImVec2(z.x - 40, o.y + 10));
    ImGui::BeginDisabled(at == 0);
    if (ImGui::ArrowButtonEx("newer", ImGuiDir_Right, ImVec2(30, 30))) go = at - 1;
    ImGui::EndDisabled();
    ImGui::PopStyleColor(3);
    if (go != at) on = e->hist[go].title;
    big_text(dl, g_mid, 22, cx, o.y + 11, hs ? WHITE : SOFT, hs ? "Season " + hs->title : "No season yet");
    const float tz = av.y > 520 ? 92.0f : av.y > 440 ? 60.0f : 36.0f, hd = 44 + tz + 34;   // the trophy, its name, then the winner
    draw_trophy(dl, 0, ImVec2(cx, o.y + 46 + tz), 90, tz, wp.rows.empty() ? 0.45f : 1.0f);
    big_text(dl, ImGui::GetFont(), 17, cx, o.y + 46 + tz + 6, GOLDU, "World Player of the Season");
    const float low = 2 * 48 + 58;                                             // 2nd, 3rd and the button
    float fz = av.y - hd - 140 - low, y = o.y + hd;
    if (fz > 190) fz = 190;
    if (fz < 70) fz = 70;
    const float slack = av.y - hd - 140 - low - fz;
    if (slack > 0) y += slack * 0.4f;
    if (wp.rows.empty()) {
        if (hs) {                                                              // the winner has not been revealed
            dl->AddCircleFilled(ImVec2(cx, y + fz * 0.5f), fz * 0.5f, IM_COL32(16, 24, 44, 235), 64);
            dl->AddCircle(ImVec2(cx, y + fz * 0.5f), fz * 0.5f, GOLDU, 64, 2.5f);
            big_text(dl, g_huge ? g_huge : g_big, g_huge ? 40.0f : 30.0f, cx, y + fz * 0.5f - 24, SOFT, "?");
            big_text(dl, ImGui::GetFont(), 17, cx, y + fz + 16, WHITE, "The ceremony has not been held");
        } else {
            sk_face(dl, ImVec2(cx, y + fz * 0.5f), fz);
            sk_bar(dl, cx - 85, y + fz + 18, 170, 12);
            sk_bar(dl, cx - 55, y + fz + 42, 110);
            sk_bar(dl, cx - 40, y + fz + 66, 80, 18);
        }
    } else {
        const AwRow& f = wp.rows[0];
        draw_face(dl, as_spot(f), ImVec2(cx, y + fz * 0.5f), fz);
        if (!f.hl) dl->AddCircle(ImVec2(cx, y + fz * 0.5f), fz * 0.5f, GOLDU, 64, 2.5f);
        badge(dl, f.team, ImVec2(cx + fz * 0.22f, y + fz - 50), 54);
        y += fz + 12;
        big_text(dl, g_big, 30, cx, y, f.hl ? GOLDU : WHITE, f.name); y += 38;
        big_text(dl, ImGui::GetFont(), 17, cx, y, SOFT, f.club); y += line + 6;
        std::string st = f.value + " points";
        for (size_t i = 0; i < 2 && i < f.num.size(); i++) st += "   |   " + f.num[i] + (i == 0 ? " goals" : " assists");
        big_text(dl, ImGui::GetFont(), 17, cx, y, GOLDU, st);
    }
    const float y2 = z.y - low;
    dl->AddLine(ImVec2(o.x + 16, y2), ImVec2(z.x - 16, y2), IM_COL32(255, 255, 255, 40));
    for (int i = 1; i <= 2; i++) {
        const float my = y2 + 6 + 48 * (i - 0.5f);
        dl->AddText(ImVec2(o.x + 18, my - line * 0.5f), SOFT, std::to_string(i + 1).c_str());
        if (i < (int)wp.rows.size()) {
            const AwRow& q = wp.rows[i];
            draw_face(dl, as_spot(q), ImVec2(o.x + 58, my), 38);
            const float vx = z.x - 18 - ImGui::CalcTextSize(q.value.c_str()).x, nx = o.x + 88, w = vx - 8 - nx;
            text_at(dl, ImVec2(nx, my - line), q.hl ? GOLDU : WHITE, cut_text(fit_name(q.name, w), w).c_str(), w);
            text_at(dl, ImVec2(nx, my), SOFT, cut_text(q.club, w).c_str(), w);
            dl->AddText(ImVec2(vx, my - line * 0.5f), SOFT, q.value.c_str());
        } else {
            sk_face(dl, ImVec2(o.x + 58, my), 38);
            sk_bar(dl, o.x + 88, my - 12, 120 - 20.0f * i);
            sk_bar(dl, o.x + 88, my + 4, 80, 7);
        }
    }
    if (wp.rows.size() > 3 && soft_button(IC_LIST "  Full ranking", cx, z.y - 42, 160, 32)) g_hfull = true;
    // right: the other awards, one line each
    static const char* names[] = { "Golden Boot", "Top Assists", "Best Young Player", "Best Goalkeeper", "Best Defender", "Best Midfielder", "Best Defensive Midfielder" };
    const float x0 = z.x + gap, x1 = o.x + av.x, h = (av.y - 6 * gap) / 7, W = x1 - x0;
    for (int i = 0; i < 7; i++) {
        ImVec2 a(x0, floorf(o.y + i * (h + gap))), b(x1, floorf(o.y + i * (h + gap) + h));
        const float my = (a.y + b.y) * 0.5f, f1 = h - 16 < 62 ? h - 16 : 62;
        glass_card(dl, a, b);
        const Award* aw = nullptr;
        if (hs) for (const Award& q : hs->aw) if (q.name == names[i]) aw = &q;
        icon_at(dl, award_icon(names[i]), ImVec2(a.x + 30, my), 28, GOLDU);
        const float fx = a.x + 60, tx = fx + f1 + 14, c2 = x0 + W * 0.60f;     // winner, text, column of 2nd and 3rd
        if (!aw || aw->rows.empty()) {
            text_at(dl, ImVec2(tx, my - line - 6), GOLDU, names[i], 300);
            sk_face(dl, ImVec2(fx + f1 * 0.5f, my), f1);
            sk_bar(dl, tx, my + 4, 130 + 13 * (i * 3 % 4), 11);
            for (int k = 0; k < 2; k++) { sk_face(dl, ImVec2(c2 + 34, my + (k ? 17 : -17)), 26); sk_bar(dl, c2 + 56, my + (k ? 12 : -22), 120 + 10 * ((i + k) * 3 % 4)); sk_bar(dl, x1 - 46, my + (k ? 12 : -22), 30); }
            continue;
        }
        const AwRow& f = aw->rows[0];
        draw_face(dl, as_spot(f), ImVec2(fx + f1 * 0.5f, my), f1);
        badge(dl, f.team, ImVec2(fx + f1 * 0.70f, my + f1 * 0.5f - 21), 23);
        const std::string val = f.value;
        ImFont* bf = g_big ? g_big : ImGui::GetFont();
        const float vw = bf->CalcTextSizeA(30, 10000, 0, val.c_str()).x, uw = ImGui::CalcTextSize(aw->unit.c_str()).x * 14 / 17, vc = vw > uw ? vw : uw, vx = floorf(c2 - 22 - (vc > 84 ? vc : 84) * 0.5f), tw = vx - (vc > 84 ? vc : 84) * 0.5f - 12 - tx;
        text_at(dl, ImVec2(tx, my - line * 1.5f), GOLDU, cut_text(aw->name, tw).c_str(), tw);
        text_at(dl, ImVec2(tx, my - line * 0.5f), f.hl ? GOLDU : WHITE, cut_text(fit_name(f.name, tw), tw).c_str(), tw);
        text_at(dl, ImVec2(tx, my + line * 0.5f), SOFT, cut_text(f.club, tw).c_str(), tw);
        big_text(dl, bf, 30, vx, my - 25, GOLDU, val);
        big_text(dl, ImGui::GetFont(), 14, vx, my + 9, SOFT, aw->unit);
        dl->AddLine(ImVec2(c2, a.y + 12), ImVec2(c2, b.y - 12), IM_COL32(255, 255, 255, 36));
        for (int k = 1; k <= 2; k++) {
            const float ry = my + (k == 1 ? -1 : 1) * h * 0.235f, rf = h * 0.40f < 30 ? h * 0.40f : 30;
            dl->AddText(ImVec2(c2 + 14, ry - line * 0.5f), SOFT, k == 1 ? "2" : "3");
            if (k >= (int)aw->rows.size()) { sk_face(dl, ImVec2(c2 + 44, ry), rf); sk_bar(dl, c2 + 68, ry - 5, 110); continue; }
            const AwRow& q = aw->rows[k];
            draw_face(dl, as_spot(q), ImVec2(c2 + 44, ry), rf);
            const float rv = x1 - 16 - ImGui::CalcTextSize(q.value.c_str()).x, w = rv - 8 - (c2 + 68);
            text_at(dl, ImVec2(c2 + 68, ry - line * 0.5f), q.hl ? GOLDU : WHITE, cut_text(fit_name(q.name, w), w).c_str(), w);
            dl->AddText(ImVec2(rv, ry - line * 0.5f), SOFT, q.value.c_str());
        }
    }
    if (!hs) {                                                                 // say why it is empty
        const char* m = "The first season appears here after its ceremony";
        ImVec2 ts = ImGui::CalcTextSize(m), c(floorf(x0 + W * 0.5f), floorf(o.y + av.y * 0.5f));
        dl->AddRectFilled(ImVec2(c.x - ts.x * 0.5f - 22, c.y - 22), ImVec2(c.x + ts.x * 0.5f + 22, c.y + 22), IM_COL32(10, 18, 40, 245), 10);
        dl->AddRect(ImVec2(c.x - ts.x * 0.5f - 22, c.y - 22), ImVec2(c.x + ts.x * 0.5f + 22, c.y + 22), IM_COL32(242, 199, 77, 150), 10);
        dl->AddText(ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f), WHITE, m);
    }
}

// ---- the page My Club: the best of your club in one season, against the club records
static const char* club_icon(const std::string& k) {
    static const struct { const char* k; const char* i; } t[] = { { "gb", IC_SHOE }, { "as", IC_ASSIST }, { "rt", IC_STAR }, { "yg", IC_YOUNG }, { "gk", IC_GLOVE }, { "df", IC_SHIELD }, { "mf", IC_PLAY }, { "dm", IC_SHIELD2 } };
    for (auto& x : t) if (k == x.k) return x.i;
    return IC_BEST;
}
static void draw_club(const Tab& t) {
    const Elem* e = find_elem(t, E_CLUB);
    if (!e) return;
    static std::string on;                                                     // the season on screen, "" = the newest
    static long seen = 0;
    if (g_frames > seen + 2) on.clear();                                       // opened again
    seen = g_frames;
    const int n = (int)e->club.size();
    int at = 0;
    for (int i = 0; i < n; i++) if (e->club[i].title == on) at = i;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 GOLDU = ImGui::GetColorU32(GOLD), SOFT = IM_COL32(195, 205, 226, 255), WHITE = IM_COL32(240, 243, 250, 255);
    ImFont* F = ImGui::GetFont();
    const float line = ImGui::GetTextLineHeight(), gap = 8;
    ImVec2 o = ImGui::GetCursorScreenPos(), av = ImGui::GetContentRegionAvail();
    const ClubSeason* cs = n ? &e->club[at] : nullptr;
    const ClubRow* pl = nullptr;
    std::vector<const ClubRow*> rows;
    if (cs) for (const ClubRow& q : cs->rows) { if (q.kind == "pl") pl = &q; else rows.push_back(&q); }
    // left: the season and the best player of the club
    float lw = floorf(av.x * 0.29f);
    if (lw < 290) lw = 290;
    if (lw > 440) lw = 440;
    const ImVec2 z(o.x + lw, o.y + av.y);
    const float cx = floorf(o.x + lw * 0.5f);
    glass_card(dl, o, z);
    dl->AddRect(o, z, IM_COL32(242, 199, 77, 130), 12, 0, 1.4f);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(1, 1, 1, 0.07f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1, 1, 1, 0.16f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(1, 1, 1, 0.10f));
    int go = at;
    ImGui::SetCursorScreenPos(ImVec2(o.x + 10, o.y + 10));
    ImGui::BeginDisabled(at + 1 >= n);
    if (ImGui::ArrowButtonEx("older", ImGuiDir_Left, ImVec2(30, 30))) go = at + 1;
    ImGui::EndDisabled();
    ImGui::SetCursorScreenPos(ImVec2(z.x - 40, o.y + 10));
    ImGui::BeginDisabled(at == 0);
    if (ImGui::ArrowButtonEx("newer", ImGuiDir_Right, ImVec2(30, 30))) go = at - 1;
    ImGui::EndDisabled();
    ImGui::PopStyleColor(3);
    if (go != at) on = e->club[go].title;
    big_text(dl, g_mid, 22, cx, o.y + 11, cs ? WHITE : SOFT, cs ? "Season " + cs->title : "No season yet");
    // below: the message
    const float wrap = lw - 44, msg = cs ? 116.0f : 60.0f, y2 = z.y - msg;
    float room = y2 - (o.y + 48), fz = room - 156;                             // title, name, points, record
    if (fz > 190) fz = 190;
    if (fz < 70) fz = 70;
    float y = o.y + 48;
    if (room - 156 - fz > 0) y += (room - 156 - fz) * 0.4f;
    big_text(dl, F, 17, cx, y, GOLDU, IC_BEST "  Player of the Season");
    y += line + 12;
    if (!pl || pl->name.empty()) {
        sk_face(dl, ImVec2(cx, y + fz * 0.5f), fz);
        sk_bar(dl, cx - 85, y + fz + 18, 170, 12);
        sk_bar(dl, cx - 55, y + fz + 42, 110);
    } else {
        Spot s = {}; s.pid = pl->pid; s.name = pl->name;
        draw_face(dl, s, ImVec2(cx, y + fz * 0.5f), fz);
        dl->AddCircle(ImVec2(cx, y + fz * 0.5f), fz * 0.5f, GOLDU, 64, 2.5f);
        badge(dl, e->team, ImVec2(cx + fz * 0.22f, y + fz - 50), 54);
        y += fz + 12;
        const float nw = g_big ? g_big->CalcTextSizeA(30, 10000, 0, pl->name.c_str()).x : 0;
        big_text(dl, g_big, nw > lw - 24 ? 22.0f : 30.0f, cx, y, WHITE, pl->name); y += 38;
        big_text(dl, F, 17, cx, y, GOLDU, pl->small); y += line + 7;
        if (pl->has == 1) big_text(dl, F, 17, cx, y, WHITE, IC_CROWN "  " + pl->line);
        else if (pl->has == 2) big_text(dl, F, 15, cx, y, SOFT, "Record: " + fit_name(pl->rname, 130) + " " + pl->rvalue + ", " + pl->rseason);
    }
    dl->AddLine(ImVec2(o.x + 16, y2), ImVec2(z.x - 16, y2), IM_COL32(255, 255, 255, 40));
    if (cs) {                                                                  // centred, on up to two lines each
        ImFont* mf = g_mid ? g_mid : F;
        auto lines = [&](ImFont* f, float size, const std::string& tx, float top, ImU32 col) {
            const char *p = tx.c_str(), *end = p + tx.size();
            while (p < end) {
                const char* q = f->CalcWordWrapPositionA(size / f->FontSize, p, end, wrap);
                if (q == p) q++;
                big_text(dl, f, size, cx, top, col, std::string(p, q));
                top += size + 3;
                p = q;
                while (p < end && *p == ' ') p++;
            }
            return top;
        };
        const float h1 = lines(mf, 22, cs->big, 0, 0), h2 = lines(F, 16, cs->small, 0, 0);
        float ty = y2 + floorf((msg - h1 - h2 - 5) * 0.5f);
        ty = lines(mf, 22, cs->big, ty, GOLDU) + 5;
        lines(F, 16, cs->small, ty, SOFT);
    }
    // right: one row for every record
    static const char* sk[] = { "gb", "as", "rt", "yg", "gk", "df", "mf", "dm" };
    static const char* sn[] = { "Top scorer", "Top assists", "Best rating", "Best young player", "Best goalkeeper", "Best defender", "Best midfielder", "Best defensive midfielder" };
    const int m = cs && !rows.empty() ? (int)rows.size() : 8;
    const float x0 = z.x + 10, x1 = o.x + av.x, h = (av.y - (m - 1) * gap) / m, W = x1 - x0, c2 = floorf(x0 + W * 0.57f);
    for (int i = 0; i < m; i++) {
        const ImVec2 a(x0, floorf(o.y + i * (h + gap))), b(x1, floorf(o.y + i * (h + gap) + h));
        const float my = (a.y + b.y) * 0.5f, f1 = h - 14 < 62 ? h - 14 : 62, fx = a.x + 56, tx = fx + f1 + 14;
        glass_card(dl, a, b);
        const ClubRow* q = cs && !rows.empty() ? rows[i] : nullptr;
        icon_at(dl, club_icon(q ? q->kind : sk[i]), ImVec2(a.x + 29, my), 26, GOLDU);
        dl->AddLine(ImVec2(c2, a.y + 11), ImVec2(c2, b.y - 11), IM_COL32(255, 255, 255, 36));
        const float vx = c2 - 52, tw = vx - 46 - tx;                           // the value and its unit, centred on vx
        if (!q || q->name.empty()) {
            text_at(dl, ImVec2(tx, my - line - 5), GOLDU, q ? q->title.c_str() : i < 8 ? sn[i] : "", tw);
            sk_face(dl, ImVec2(fx + f1 * 0.5f, my), f1);
            sk_bar(dl, tx, my + 5, 130 + 13 * (i * 3 % 4), 11);
        } else {
            Spot s = {}; s.pid = q->pid; s.name = q->name; s.hl = q->has == 1;
            draw_face(dl, s, ImVec2(fx + f1 * 0.5f, my), f1);
            text_at(dl, ImVec2(tx, my - line * 1.5f), GOLDU, cut_text(q->title, tw).c_str(), tw);
            text_at(dl, ImVec2(tx, my - line * 0.5f), WHITE, cut_text(fit_name(q->name, tw), tw).c_str(), tw);
            text_at(dl, ImVec2(tx, my + line * 0.5f), SOFT, cut_text(q->small, tw).c_str(), tw);
            big_text(dl, g_big, 30, vx, my - 25, GOLDU, q->value);
            big_text(dl, F, 14, vx, my + 9, SOFT, q->unit);
        }
        if (!q || !q->has) {
            if (q && !q->line.empty()) text_at(dl, ImVec2(c2 + 18, my - line * 0.5f), SOFT, q->line.c_str(), x1 - 14 - c2 - 18);
            continue;
        }
        const float rx = c2 + 18, rf = f1 * 0.72f, nx = rx + rf + 12;
        if (q->has == 1) {                                                     // this season holds the record
            dl->AddRect(a, b, IM_COL32(242, 199, 77, 150), 12, 0, 1.4f);
            icon_at(dl, IC_CROWN, ImVec2(rx + rf * 0.5f, my), 30, GOLDU);
            const float w = x1 - 14 - nx;
            const bool old = !q->rname.empty();
            text_at(dl, ImVec2(nx, my - line * (old ? 1.05f : 0.5f)), GOLDU, q->line.c_str(), w);
            if (old) text_at(dl, ImVec2(nx, my + line * 0.10f), SOFT, cut_text("before: " + fit_name(q->rname, 110) + " " + q->rvalue + ", " + q->rseason, w).c_str(), w);
        } else {
            Spot s = {}; s.pid = q->rpid; s.name = q->rname;
            draw_face(dl, s, ImVec2(rx + rf * 0.5f, my), rf);
            const float rv = x1 - 16 - ImGui::CalcTextSize(q->rvalue.c_str()).x, w = rv - 10 - nx;
            dl->AddText(ImVec2(rv, my - line * 1.4f), WHITE, q->rvalue.c_str());
            std::string who = fit_name(q->rname, w - ImGui::CalcTextSize((", " + q->rseason).c_str()).x);
            text_at(dl, ImVec2(nx, my - line * 1.4f), WHITE, cut_text(who, w).c_str(), w);
            const float wx = nx + ImGui::CalcTextSize(who.c_str()).x;
            text_at(dl, ImVec2(wx, my - line * 1.4f), SOFT, (", " + q->rseason).c_str(), rv - 10 - wx);
            text_at(dl, ImVec2(nx, my - line * 0.33f), SOFT, cut_text(q->line, x1 - 16 - nx).c_str(), x1 - 16 - nx);
            const float by = floorf(my + line * 1.02f), bw = x1 - 16 - nx, k = q->bar < 0 ? 0 : q->bar > 1 ? 1 : q->bar;
            dl->AddRectFilled(ImVec2(nx, by), ImVec2(nx + bw, by + 6), IM_COL32(255, 255, 255, 28), 3);
            if (k > 0.02f) dl->AddRectFilled(ImVec2(nx, by), ImVec2(nx + bw * k, by + 6), GOLDU, 3);
        }
    }
}

static void draw_tab(const Tab& t) {
    for (size_t i = 0; i < t.elems.size(); i++) {
        const Elem& e = t.elems[i];
        ImGui::PushID((int)i);
        switch (e.type) {
        case E_TEXT:
            if (e.b == "gold") ImGui::TextColored(GOLD, "%s", e.a.c_str());
            else if (e.b == "muted") ImGui::TextColored(MUTED, "%s", e.a.c_str());
            else ImGui::TextWrapped("%s", e.a.c_str());
            break;
        case E_BIG:
            if (g_big) ImGui::PushFont(g_big);
            ImGui::TextColored(GOLD, "%s", e.a.c_str());
            if (g_big) ImGui::PopFont();
            break;
        case E_BUTTON:
            if (ImGui::Button(e.b.c_str(), ImVec2(0, 34))) g_events.push_back("btn " + e.a);
            break;
        case E_SEP:
            ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
            break;
        case E_TABLE:
            draw_table(e, i + 1 == t.elems.size());
            break;
        case E_PITCH: case E_BOX: case E_AWARD: case E_WP: case E_CER: case E_HIST: case E_CLUB:                     // drawn by their own pages
            break;
        }
        ImGui::PopID();
    }
}

// right stick click on any connected controller (the game sees the button too, so A / B are not used)
static bool g_pad_hit = false;                 // R3 was pressed in this frame and nobody has used it yet
static volatile bool g_pad_allowed = false;    // L3 + R3 may open the window
struct PadState { DWORD packet; WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; };
typedef DWORD(WINAPI *PadGet)(DWORD, PadState*);
enum { PAD_NONE = 0, PAD_R3 = 1, PAD_BOTH = 2 };
static int pad_pressed(bool watch) {            // a new press; after each one everything must be released first
    static PadGet get = nullptr;
    static bool looked = false, armed = false;
    static ULONGLONG retry[4] = {};
    if (!looked) {
        looked = true;
        for (const char* n : { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" }) {
            HMODULE m = LoadLibraryA(n);
            if (m) get = (PadGet)(void*)GetProcAddress(m, "XInputGetState");
            if (get) { logf("controller: %s", n); break; }
        }
    }
    if (!get) return PAD_NONE;
    if (!watch || GetForegroundWindow() != g_hwnd) { armed = false; return PAD_NONE; }
    bool l3 = false, r3 = false, other = false;
    ULONGLONG now = GetTickCount64();
    for (DWORD i = 0; i < 4; i++) {
        if (now < retry[i]) continue;
        PadState st = {};
        if (get(i, &st) != ERROR_SUCCESS) { retry[i] = now + 2000; continue; }   // empty slots are slow to ask
        if (st.buttons & 0x0040) l3 = true;
        if (st.buttons & 0x0080) r3 = true;
        if ((st.buttons & ~0x00C0) || st.lt > 30 || st.rt > 30) other = true;
    }
    if (!l3 && !r3) { armed = true; return PAD_NONE; }
    if (!armed) return PAD_NONE;
    const bool wait_both = !g_open && !g_popup;                  // R3 alone does nothing then: wait for L3
    if (other) { if (wait_both) armed = false; return PAD_NONE; }
    if (wait_both) { if (!(l3 && r3)) return PAD_NONE; armed = false; return PAD_BOTH; }
    if (!r3) return PAD_NONE;
    armed = false;
    return PAD_R3;
}

static std::vector<std::string> split(const std::string& s, char sep);

// text in the middle, broken into lines; returns the height. al < 0: only measure
static float middle(ImDrawList* dl, ImFont* f, float size, float cx, float y, float wrap, ImU32 col, const std::string& s) {
    if (!f) f = ImGui::GetFont();
    const char *p = s.c_str(), *e = p + s.size();
    const float y0 = y;
    while (p < e) {
        const char* b = f->CalcWordWrapPositionA(size / f->FontSize, p, e, wrap);
        const char* nl = (const char*)memchr(p, '\n', e - p);
        if (nl && nl < b) b = nl;
        if (b == p && *b != '\n') b++;
        if (dl) big_text(dl, f, size, cx, y, col, std::string(p, b));
        y += b == p ? size * 0.5f : size * 1.32f;
        p = b;
        if (p < e && *p == '\n') p++; else while (p < e && *p == ' ') p++;
    }
    return y - y0;
}
static void popup_glass(ImDrawList* dl, ImVec2 a, ImVec2 b, ImVec2 ds, float al, float round);

// draws the first waiting pop-up; g_cs is held
static void draw_popup(ImVec2 ds) {
    static std::string shown;
    static double t0 = 0;
    const Popup p = g_popups.front();
    const bool fresh = shown != p.id;
    if (fresh) { shown = p.id; t0 = ImGui::GetTime(); g_popup_close = false; }
    const bool has_open = p.tab >= 0, cer = p.id.compare(0, 8, "ceremony") == 0;
    const float t = (float)(ImGui::GetTime() - t0), a = ease(t, 0, 0.35), W = 560, pad = 44, cx = floorf(ds.x * 0.5f), art = cer ? 132.0f : 96.0f;
    // first line = the message, the rest = names
    const size_t cut = p.body.find('\n');
    const std::string l1 = p.body.substr(0, cut), l2 = cut == std::string::npos ? "" : p.body.substr(cut + 1);
    const ImU32 GOLDU = ImGui::GetColorU32(GOLD), WHITE = IM_COL32(240, 243, 250, 255), SOFT = IM_COL32(195, 205, 226, 255);
    ImFont* f = ImGui::GetFont();
    const float h1 = middle(nullptr, f, 17, cx, 0, W - 2 * pad, 0, l1), h2 = l2.empty() ? 0 : middle(nullptr, f, 17, cx, 0, W - 2 * pad, 0, l2) + 8;
    const float H = 26 + art + 16 + 40 + 26 + h1 + h2 + 22 + 42 + 14 + 18 + 16;
    const ImVec2 o(cx - W * 0.5f, floorf((ds.y - H) * 0.5f + 16 * (1 - a))), z(o.x + W, o.y + H);
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), ds, fade(IM_COL32(4, 8, 20, 120), a));
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, a < 0.05f ? 0.05f : a);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::SetNextWindowPos(o);
    ImGui::SetNextWindowSize(ImVec2(W, H));
    if (fresh) ImGui::SetNextWindowFocus();
    ImGui::Begin("##popup", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRectFullScreen();
    for (int i = 8; i >= 1; i--) dl->AddRectFilled(ImVec2(o.x - i * 3, o.y - i * 3 + 8), ImVec2(z.x + i * 3, z.y + i * 3 + 8), fade(IM_COL32(0, 0, 0, 18), a), 16 + i * 3.0f);
    popup_glass(dl, o, z, ds, a, 16);
    dl->AddRect(o, z, fade(IM_COL32(242, 199, 77, 150), a), 16, 0, 1.4f);
    dl->PopClipRect();
    float y = o.y + 26;
    for (int i = 1; i <= 22; i++) dl->AddCircleFilled(ImVec2(cx, y + art * 0.5f), art * 0.037f * i, fade(IM_COL32(246, 206, 96, 2), a), 48);
    if (cer) draw_trophy(dl, 0, ImVec2(cx, y + art), 120, art, a, (t - 0.5f) / 1.1f);
    else draw_logo(dl, ImVec2(cx, y + art * 0.5f), art, fade(GOLDU, a));
    y += art + 16;
    big_text(dl, g_big, 30, cx, y, fade(GOLDU, a), p.title); y += 40;
    const ImU32 g0 = GOLDU & 0x00FFFFFF, g1 = fade(GOLDU, a);
    dl->AddRectFilledMultiColor(ImVec2(cx - 120, y + 7), ImVec2(cx - 9, y + 8.4f), g0, g1, g1, g0);
    dl->AddRectFilledMultiColor(ImVec2(cx + 9, y + 7), ImVec2(cx + 120, y + 8.4f), g1, g0, g0, g1);
    dl->AddQuadFilled(ImVec2(cx, y + 3.7f), ImVec2(cx + 4, y + 7.7f), ImVec2(cx, y + 11.7f), ImVec2(cx - 4, y + 7.7f), g1);
    y += 26;
    y += middle(dl, f, 17, cx, y, W - 2 * pad, fade(WHITE, a), l1);
    if (!l2.empty()) { y += 8; y += middle(dl, f, 17, cx, y, W - 2 * pad, fade(cer ? SOFT : GOLDU, a), l2); }
    y += 22;
    bool open = false, close = false;
    if (has_open) {
        open = gold_button(cer ? IC_CROWN "  Go to the ceremony" : IC_LIST "  See the nominees", cx - 66, y, 230, 42);
        close = soft_button("Later", cx + 122, y, 126, 42);
    } else close = gold_button("Close", cx, y, 160, 42);
    y += 42 + 14;
    big_text(dl, f, 14, cx, y, fade(IM_COL32(160, 172, 198, 255), a), has_open ? "Controller: press the right stick (R3) for later" : "Controller: press the right stick (R3) to close");
    ImGui::End();
    ImGui::PopStyleVar(2);
    if (g_pad_hit && !fresh) close = true;
    g_pad_hit = false;
    if (g_popup_close) { close = true; g_popup_close = false; }
    if (g_popup_open) { open = true; g_popup_open = false; }
    if (open) {
        if (has_open) g_want_tab = p.tab;
        set_open(true);
        close = true;
    }
    if (close) {
        g_events.push_back("popupclosed " + p.id);
        logf("pop-up closed: %s", p.id.c_str());
        shown.clear();
        g_popups.pop_front();
        g_popup = !g_popups.empty();
    }
}

// ---- glass: a small blurred copy of the game picture, shown inside the cards.
// A few times per second: copy the finished frame, shrink it to 1/16, blur it, add a soft glow in the club colours.
// The work is recorded on a deferred context, so the game's own drawing state is put back afterwards.
static const char* GLASS_HLSL = R"(
Texture2D t : register(t0); SamplerState s : register(s0);
cbuffer C : register(b0) { float2 px; float asp; float glow; float4 c1; float4 c2; };
struct V { float4 p : SV_Position; float2 u : TEXCOORD0; };
V vs(uint i : SV_VertexID) { V o; o.u = float2((i << 1) & 2, i & 2); o.p = float4(o.u * float2(2, -2) + float2(-1, 1), 0, 1); return o; }
float4 down(V v) : SV_Target {
    return (t.Sample(s, v.u + px * float2(-1, -1)) + t.Sample(s, v.u + px * float2(1, -1)) + t.Sample(s, v.u + px * float2(-1, 1)) + t.Sample(s, v.u + px)) * 0.25;
}
float3 blur(float2 u) {
    static const float w[7] = { 0.137, 0.129, 0.110, 0.083, 0.056, 0.034, 0.019 };
    float3 c = t.Sample(s, u).rgb * w[0]; float n = w[0];
    for (int i = 1; i < 7; i++) { c += (t.Sample(s, u + px * i).rgb + t.Sample(s, u - px * i).rgb) * w[i]; n += 2 * w[i]; }
    return c / n;
}
float4 bl(V v) : SV_Target { return float4(blur(v.u), 1); }
float4 fin(V v) : SV_Target {
    float3 c = blur(v.u);
    float2 a = (v.u - float2(0.06, 0.12)) * float2(asp, 1), b = (v.u - float2(0.96, 0.92)) * float2(asp, 1);
    c = lerp(c, c1.rgb, glow * saturate(1 - length(a) / 1.0));
    c = lerp(c, c2.rgb, glow * saturate(1 - length(b) / 1.0));
    c *= min(1, 0.36 / max(0.001, dot(c, float3(0.30, 0.59, 0.11))));      // a bright menu is darkened: white and gold text must stay readable
    return float4(c, 1);
}
)";
struct GlassTex { ID3D11Texture2D* t = nullptr; ID3D11ShaderResourceView* srv = nullptr; ID3D11RenderTargetView* rtv = nullptr; UINT w = 0, h = 0; };
static struct {
    bool made = false, bad = false, ok = false;                 // ok: there is a picture to show
    ID3D11DeviceContext* dc = nullptr;
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader *down = nullptr, *bl = nullptr, *fin = nullptr;
    ID3D11SamplerState* smp = nullptr;
    ID3D11Buffer* cb = nullptr;
    ID3D11RasterizerState* rs = nullptr;
    ID3D11DepthStencilState* ds = nullptr;
    GlassTex full, half, a, b;                                   // same size, 1/4, 1/16, 1/16
    UINT w = 0, h = 0; DXGI_FORMAT f = DXGI_FORMAT_UNKNOWN;
    ID3D11Query *qd = nullptr, *q0 = nullptr, *q1 = nullptr;     // how long the graphics chip needs
    bool asked = false;
    double last = 0, gpu_sum = 0, gpu_max = 0, cpu_sum = 0;
    int gpu_n = 0, n = 0;
} G;
static void glass_free(GlassTex& x) {
    if (x.rtv) x.rtv->Release();
    if (x.srv) x.srv->Release();
    if (x.t) x.t->Release();
    x = GlassTex();
}
static bool glass_tex(GlassTex& x, UINT w, UINT h, DXGI_FORMAT f, bool target) {
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = w ? w : 1; d.Height = h ? h : 1; d.MipLevels = d.ArraySize = 1; d.Format = f; d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (target ? D3D11_BIND_RENDER_TARGET : 0);
    x.w = d.Width; x.h = d.Height;
    if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &x.t)) || FAILED(g_dev->CreateShaderResourceView(x.t, nullptr, &x.srv))) return false;
    return !target || SUCCEEDED(g_dev->CreateRenderTargetView(x.t, nullptr, &x.rtv));
}
static bool glass_make() {
    G.made = true;
    if (FAILED(g_dev->CreateDeferredContext(0, &G.dc))) return false;
    auto comp = [](const char* fn, const char* prof) -> ID3DBlob* {
        ID3DBlob *b = nullptr, *e = nullptr;
        HRESULT hr = D3DCompile(GLASS_HLSL, strlen(GLASS_HLSL), nullptr, nullptr, nullptr, fn, prof, 0, 0, &b, &e);
        if (FAILED(hr)) logf("glass shader %s: %s", fn, e ? (const char*)e->GetBufferPointer() : "?");
        if (e) e->Release();
        return FAILED(hr) ? nullptr : b;
    };
    ID3DBlob* b = comp("vs", "vs_4_0");
    if (!b) return false;
    HRESULT hr = g_dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &G.vs);
    b->Release();
    if (FAILED(hr)) return false;
    struct { const char* n; ID3D11PixelShader** p; } ps[] = { { "down", &G.down }, { "bl", &G.bl }, { "fin", &G.fin } };
    for (auto& x : ps) {
        if (!(b = comp(x.n, "ps_4_0"))) return false;
        hr = g_dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, x.p);
        b->Release();
        if (FAILED(hr)) return false;
    }
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
    D3D11_BUFFER_DESC bd = { 48, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
    D3D11_DEPTH_STENCIL_DESC dd = {};
    if (FAILED(g_dev->CreateSamplerState(&sd, &G.smp)) || FAILED(g_dev->CreateBuffer(&bd, nullptr, &G.cb)) ||
        FAILED(g_dev->CreateRasterizerState(&rd, &G.rs)) || FAILED(g_dev->CreateDepthStencilState(&dd, &G.ds))) return false;
    D3D11_QUERY_DESC q = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
    g_dev->CreateQuery(&q, &G.qd);
    q.Query = D3D11_QUERY_TIMESTAMP;
    g_dev->CreateQuery(&q, &G.q0);
    g_dev->CreateQuery(&q, &G.q1);
    return true;
}
static void glass_pass(GlassTex& to, GlassTex& from, ID3D11PixelShader* ps, float dx, float dy, const TeamCol* tc) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(G.dc->Map(G.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        float v[12] = { dx, dy, (float)G.w / G.h, tc ? 0.55f : 0.0f };
        if (tc) for (int i = 0; i < 3; i++) { v[4 + i] = tc->a[i]; v[8 + i] = tc->b[i]; }
        memcpy(m.pData, v, sizeof v);
        G.dc->Unmap(G.cb, 0);
    }
    ID3D11ShaderResourceView* none = nullptr;
    D3D11_VIEWPORT vp = { 0, 0, (float)to.w, (float)to.h, 0, 1 };
    G.dc->PSSetShaderResources(0, 1, &none);
    G.dc->OMSetRenderTargets(1, &to.rtv, nullptr);
    G.dc->RSSetViewports(1, &vp);
    G.dc->PSSetShader(ps, nullptr, 0);
    G.dc->PSSetShaderResources(0, 1, &from.srv);
    G.dc->Draw(3, 0);
}
static void glass_update(IDXGISwapChain* sc, unsigned team, bool now) {
    if (G.bad) return;
    if (G.asked) {                                               // the measurement of the last time, when it is ready
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj; UINT64 a, b;
        if (g_ctx->GetData(G.qd, &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && g_ctx->GetData(G.q0, &a, 8, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
            g_ctx->GetData(G.q1, &b, 8, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK) {
            G.asked = false;
            if (!dj.Disjoint && dj.Frequency && b >= a) {
                double ms = (b - a) * 1000.0 / dj.Frequency;
                G.gpu_sum += ms; G.gpu_n++;
                if (ms > G.gpu_max) G.gpu_max = ms;
            }
        }
    }
    double t0 = now_ms();
    if (!now && G.ok && t0 - G.last < 100) return;               // ten times per second is enough for a blurred picture
    if (!G.made && !glass_make()) { G.bad = true; logf("glass: not available here, plain cards instead"); return; }
    ID3D11Texture2D* bb = nullptr;
    if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb)) || !bb) return;
    D3D11_TEXTURE2D_DESC d;
    bb->GetDesc(&d);
    if (d.Width != G.w || d.Height != G.h || d.Format != G.f || !G.b.rtv) {
        glass_free(G.full); glass_free(G.half); glass_free(G.a); glass_free(G.b);
        G.w = d.Width; G.h = d.Height; G.f = d.Format; G.ok = false;
        const DXGI_FORMAT small = DXGI_FORMAT_R8G8B8A8_UNORM;
        if (!glass_tex(G.full, G.w, G.h, G.f, false) || !glass_tex(G.half, G.w / 4, G.h / 4, small, true) ||
            !glass_tex(G.a, G.w / 16, G.h / 16, small, true) || !glass_tex(G.b, G.w / 16, G.h / 16, small, true)) {
            G.bad = true;
            logf("glass: could not make the textures (%ux%u format %d), plain cards instead", G.w, G.h, (int)G.f);
            bb->Release();
            return;
        }
        logf("glass: %ux%u format %d, %u samples", G.w, G.h, (int)G.f, d.SampleDesc.Count);
    }
    TeamCol tc;
    bool has = false;
    EnterCriticalSection(&g_pcs);
    auto it = g_teamcol.find(team);
    if (team && it != g_teamcol.end()) { tc = it->second; has = true; }
    LeaveCriticalSection(&g_pcs);
    if (d.SampleDesc.Count > 1) G.dc->ResolveSubresource(G.full.t, 0, bb, 0, G.f);
    else G.dc->CopyResource(G.full.t, bb);
    G.dc->IASetInputLayout(nullptr);
    G.dc->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    G.dc->VSSetShader(G.vs, nullptr, 0);
    G.dc->RSSetState(G.rs);
    G.dc->OMSetDepthStencilState(G.ds, 0);
    G.dc->OMSetBlendState(nullptr, nullptr, 0xffffffff);
    G.dc->PSSetSamplers(0, 1, &G.smp);
    G.dc->PSSetConstantBuffers(0, 1, &G.cb);
    glass_pass(G.half, G.full, G.down, 1.0f / G.w, 1.0f / G.h, nullptr);
    glass_pass(G.b, G.half, G.down, 1.0f / G.half.w, 1.0f / G.half.h, nullptr);
    glass_pass(G.a, G.b, G.bl, 1.0f / G.b.w, 0, nullptr);
    glass_pass(G.b, G.a, G.fin, 0, 1.0f / G.a.h, has ? &tc : nullptr);
    ID3D11CommandList* cl = nullptr;
    if (SUCCEEDED(G.dc->FinishCommandList(FALSE, &cl)) && cl) {
        bool ask = !G.asked && G.qd && G.q0 && G.q1;
        if (ask) { g_ctx->Begin(G.qd); g_ctx->End(G.q0); }
        g_ctx->ExecuteCommandList(cl, TRUE);
        if (ask) { g_ctx->End(G.q1); g_ctx->End(G.qd); G.asked = true; }
        cl->Release();
        G.ok = true;
    }
    bb->Release();
    G.last = t0;
    G.cpu_sum += now_ms() - t0; G.n++;
}
// the background of the whole window: the blurred game under navy, and the badge of your club, large and faint
static void glass_background(ImDrawList* dl, ImVec2 ds, unsigned team) {
    if (G.ok && !G.bad) {
        dl->AddImage((ImTextureID)(intptr_t)G.b.srv, ImVec2(0, 0), ds);
        dl->AddRectFilled(ImVec2(0, 0), ds, IM_COL32(7, 15, 34, 172));
    } else {
        dl->AddRectFilled(ImVec2(0, 0), ds, IM_COL32(9, 18, 38, 248));
    }
    ID3D11ShaderResourceView* v = team ? get_pic(4, team, 512) : nullptr;
    if (v) {                                                      // partly outside on the right, so it does not stand behind the names
        const float z = ds.y * 1.05f * 1.5f;                       // 1.5: the empty room around the soft badge
        const ImVec2 c(ds.x * 0.86f, ds.y * 0.60f);
        dl->AddImage((ImTextureID)(intptr_t)v, ImVec2(c.x - z * 0.5f, c.y - z * 0.5f), ImVec2(c.x + z * 0.5f, c.y + z * 0.5f), ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, 30));
    }
}
// one glass card on that background
static void glass_card(ImDrawList* dl, ImVec2 a, ImVec2 b, float round) {
    dl->AddRectFilled(a, b, IM_COL32(255, 255, 255, 11), round);
    dl->AddRect(a, b, IM_COL32(255, 255, 255, 52), round, 0, 1.0f);
}

// a pop-up is one piece of thicker glass
static void popup_glass(ImDrawList* dl, ImVec2 a, ImVec2 b, ImVec2 ds, float al, float round) {
    if (G.ok && !G.bad) {
        dl->AddImageRounded((ImTextureID)(intptr_t)G.b.srv, a, b, ImVec2(a.x / ds.x, a.y / ds.y), ImVec2(b.x / ds.x, b.y / ds.y), fade(IM_COL32(255, 255, 255, 255), al), round);
        dl->AddRectFilled(a, b, fade(IM_COL32(9, 18, 40, 190), al), round);
    } else dl->AddRectFilled(a, b, fade(IM_COL32(13, 23, 46, 250), al), round);
}

static void draw_window(ImVec2 ds, unsigned team);

// how fast the window is: written to the log each time it is closed
static double g_draw_sum = 0, g_draw_max = 0, g_gap_sum = 0, g_gap_max = 0, g_last_frame = 0;
static int g_draw_n = 0, g_gap_n = 0;
static void speed_report() {
    if (g_draw_n > 30) {
        EnterCriticalSection(&g_pcs);
        logf("speed: %d frames, %.0f fps (slowest frame %.0f ms) | our drawing %.2f ms, slowest %.1f ms | pictures: %d read, %.1f ms each in the background, %d textures, %.2f ms each",
             g_draw_n, g_gap_sum > 0 ? 1000.0 * g_gap_n / g_gap_sum : 0.0, g_gap_max, g_draw_sum / g_draw_n, g_draw_max,
             g_n_read, g_n_read ? g_ms_read / g_n_read : 0.0, g_n_tex, g_n_tex ? g_ms_tex / g_n_tex : 0.0);
        LeaveCriticalSection(&g_pcs);
        if (G.bad) logf("glass: off");
        else logf("glass: %d updates, %.2f ms each for the processor | graphics chip %.2f ms each, slowest %.2f ms (%d measured)",
                  G.n, G.n ? G.cpu_sum / G.n : 0.0, G.gpu_n ? G.gpu_sum / G.gpu_n : 0.0, G.gpu_max, G.gpu_n);
    }
    G.cpu_sum = G.gpu_sum = G.gpu_max = 0; G.n = G.gpu_n = 0;
    g_draw_sum = g_draw_max = g_gap_sum = g_gap_max = g_last_frame = 0;
    g_draw_n = g_gap_n = 0;
}

static void draw(IDXGISwapChain* sc) {
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    if (g_reset_input) { g_reset_input = false; ImGui::GetIO().ClearInputKeys(); ImGui::GetIO().ClearInputMouse(); }
    ImGui::NewFrame();
    ImGui::GetIO().MouseDrawCursor = true;
    ImVec2 ds = ImGui::GetIO().DisplaySize;
    static bool was_open = false;
    if (g_open || g_popup) {
        unsigned team = 0;
        EnterCriticalSection(&g_cs);
        if (g_header.compare(0, 2, "@b") == 0) team = (unsigned)strtoul(g_header.c_str() + 2, nullptr, 10);
        LeaveCriticalSection(&g_cs);
        glass_update(sc, team, !was_open);
        if (g_open) draw_window(ds, team);
    }
    was_open = g_open || g_popup;
    EnterCriticalSection(&g_cs);
    if (!g_popups.empty()) draw_popup(ds);
    LeaveCriticalSection(&g_cs);
    ImGui::Render();

    ID3D11Texture2D* bb = nullptr;
    if (SUCCEEDED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb)) && bb) {
        ID3D11RenderTargetView* rtv = nullptr;
        HRESULT hr = g_dev->CreateRenderTargetView(bb, nullptr, &rtv);
        if (SUCCEEDED(hr) && rtv) {
            g_ctx->OMSetRenderTargets(1, &rtv, nullptr);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            rtv->Release();
        } else if (!g_rtv_warned) {
            g_rtv_warned = true;
            logf("CreateRenderTargetView failed (hr=0x%08lX)", (unsigned long)hr);
        }
        bb->Release();
    }
}

// small round buttons drawn by hand: the fonts have no such signs
static bool icon_button(const char* id, ImVec2 c, bool refresh) {
    const float r = 15;
    ImGui::SetCursorScreenPos(ImVec2(c.x - r, c.y - r));
    bool hit = ImGui::InvisibleButton(id, ImVec2(2 * r, 2 * r)), over = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (over) dl->AddCircleFilled(c, r, IM_COL32(255, 255, 255, 34), 24);
    ImU32 col = over ? ImGui::GetColorU32(GOLD) : IM_COL32(230, 236, 248, 255);
    icon_at(ImGui::GetWindowDrawList(), refresh ? IC_REFRESH : IC_X, c, 24, col);
    return hit;
}

static void draw_window(ImVec2 ds, unsigned team) {
    g_breath = 0.5f + 0.5f * sinf((float)fmod(now_ms() * 0.0022, 6.283185));
    // the whole screen: one background, on it a header card and a card with the pages
    glass_background(ImGui::GetBackgroundDrawList(), ds, team);
    ImGui::SetNextWindowSize(ds);
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::Begin("##awards", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                 ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleVar(2);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float mx = floorf(ds.x * 0.02f), my = floorf(ds.y * 0.025f), hh = 62, gap = 10;
    const bool stage = g_stage;                                                // envelope and winner: the whole screen, no header
    ImVec2 a(mx, stage ? my - 400 : my), b(ds.x - mx, a.y + hh);
    glass_card(dl, a, b);
    bool close = icon_button("close", ImVec2(b.x - 28, a.y + hh * 0.5f), false);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Close (R3 or Ctrl+F7)");
    EnterCriticalSection(&g_cs);
    if (icon_button("refresh", ImVec2(b.x - 66, a.y + hh * 0.5f), true)) g_events.push_back("refresh");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Refresh%s%s", g_status.empty() ? "" : "\n", g_status.c_str());
    // your club: badge, name, season
    const char* hd = g_has_model ? g_header.c_str() : "World Season Awards";
    float x = a.x + 16;
    if (hd[0] == '@' && hd[1] == 'b' && strchr(hd, '|')) {
        const float z = 44;
        badge(dl, (unsigned)strtoul(hd + 2, nullptr, 10), ImVec2(x, a.y + (hh - z) * 0.5f), z);
        hd = strchr(hd, '|') + 1;
        x += z + 14;
    }
    std::string name = hd, sub;
    size_t cut = name.find("   |   ");
    if (cut != std::string::npos) { sub = name.substr(cut + 7); name.erase(cut); }
    ImFont* mid = g_mid ? g_mid : ImGui::GetFont();
    dl->AddText(mid, 22.0f, ImVec2(x, a.y + (sub.empty() ? 19 : 9)), IM_COL32_WHITE, name.c_str());
    const bool special = !g_tabs.empty() && g_status.compare(0, 12, "Latest match") != 0;       // not ready, or an error: say so
    if (!sub.empty()) dl->AddText(ImVec2(x, a.y + 35), special ? ImGui::GetColorU32(GOLD) : IM_COL32(195, 205, 226, 255), special ? g_status.c_str() : sub.c_str());
    // which tab: asked for by a pop-up, a box or the menu; home after opening
    const int nt = (int)g_tabs.size();
    if (nt > 0 && (g_want_tab == OVERVIEW || (g_want_tab >= 0 && g_want_tab < nt))) { g_cur = g_want_tab; g_want_tab = -1; }
    if (g_cur >= nt && g_cur != OVERVIEW) g_cur = -1;
    if (g_cur < 0) for (int i = 0; i < nt; i++) if (g_tabs[i].page == "home") g_cur = i;
    if (g_cur < 0 && nt > 0) g_cur = 0;
    const bool all = nt > 0 && g_cur == OVERVIEW;
    const std::string page = nt > 0 && !all ? g_tabs[g_cur].page : "";          // "" = Awards
    // the menu
    if (nt > 0) {
        struct { const char* label; const char* page; } menu[] = { { IC_HOME "  Home", "home" }, { IC_TROPHY "  Awards", "" }, { IC_CROWN "  Ceremony", "ceremony" }, { IC_USERS "  My Club", "club" }, { IC_HISTORY "  History", "history" } };
        float mxr = b.x - 104;
        for (int i = 4; i >= 0; i--) {
            int to = -1;
            if (!menu[i].page[0]) to = OVERVIEW;
            else for (int k = 0; k < nt; k++) if (g_tabs[k].page == menu[i].page) to = k;
            if (to < 0) continue;
            ImVec2 ts = ImGui::CalcTextSize(menu[i].label);
            float w = ts.x + 30, l = mxr - w;
            ImGui::SetCursorScreenPos(ImVec2(l, a.y + 9));
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("menu", ImVec2(w, hh - 18))) g_want_tab = to;
            bool over = ImGui::IsItemHovered(), on = page == menu[i].page;
            ImGui::PopID();
            if (over && !on) dl->AddRectFilled(ImVec2(l, a.y + 9), ImVec2(l + w, b.y - 9), IM_COL32(255, 255, 255, 22), 8);
            dl->AddText(ImVec2(l + 15, a.y + (hh - ts.y) * 0.5f), on ? ImGui::GetColorU32(GOLD) : IM_COL32(235, 240, 250, 255), menu[i].label);
            if (on) dl->AddRectFilled(ImVec2(l + 15, a.y + (hh + ts.y) * 0.5f + 4), ImVec2(l + 15 + ts.x, a.y + (hh + ts.y) * 0.5f + 6), ImGui::GetColorU32(GOLD), 1);
            if (menu[i].page[0] && g_tabs[to].fresh) dl->AddCircleFilled(ImVec2(l + 20 + ts.x, a.y + (hh - ts.y) * 0.5f + 2), 4, ImGui::GetColorU32(GOLD), 12);
            mxr = l - 2;
        }
        if (g_sel_tab != g_cur) { g_sel_tab = g_cur; g_events.push_back("tab " + std::to_string(g_cur)); }
    }
    // the page
    ImVec2 c(mx, my + hh + gap), d(ds.x - mx, ds.y - my);
    if (page != "ceremony") g_stage = false;
    const bool home = nt > 0 && (page == "home" || page.empty() || page == "ceremony" || page == "history" || page == "club");
    const float px = home ? 0.0f : 14.0f, py = home ? 0.0f : 12.0f;            // these pages have their own cards
    if (!home) glass_card(dl, c, d);
    ImGui::SetCursorScreenPos(ImVec2(c.x + px, c.y + py));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::BeginChild("pages", ImVec2(d.x - c.x - 2 * px, d.y - c.y - 2 * py), 0, ImGuiWindowFlags_NoBackground);
    ImGui::PopStyleVar();
    if (nt == 0) {
        const char* m = g_has_model && !g_status.empty() ? g_status.c_str() : "Loading... (load a Master League if you have not yet)";
        ImVec2 ts = ImGui::CalcTextSize(m), z = ImGui::GetContentRegionAvail();
        ImGui::SetCursorPos(ImVec2((z.x - ts.x) * 0.5f, z.y * 0.45f));
        ImGui::TextUnformatted(m);
    } else if (all) {
        draw_overview(g_tabs);
    } else if (page.empty()) {
        draw_award(g_tabs, g_cur);
    } else if (page == "ceremony") {
        draw_ceremony(g_tabs[g_cur], g_cur);
    } else if (page == "club") {
        draw_club(g_tabs[g_cur]);
    } else if (page == "history") {
        draw_history(g_tabs[g_cur], g_cur);
    } else if (home) {
        draw_home(g_tabs[g_cur]);
    } else {
        draw_tab(g_tabs[g_cur]);
    }
    ImGui::EndChild();
    LeaveCriticalSection(&g_cs);
    ImGui::End();
    if (close) set_open(false);
}

static HRESULT __stdcall HookPresent(IDXGISwapChain* sc, UINT sync, UINT flags) {
    if (InterlockedIncrement(&g_inside) == 1) {
        if (!g_ready && !g_failed) init_renderer(sc);
        if (g_ready) {
            g_pad_hit = pad_pressed(g_open || g_popup || g_pad_allowed) != PAD_NONE;
            if (g_pad_hit && !g_popup) { set_open(!g_open); g_pad_hit = false; }     // with a pop-up on screen R3 closes the pop-up
        }
        if (g_ready && (g_open || g_popup)) {
            double t0 = now_ms();
            g_tex_budget = 4;                                    // at most 4 new textures per frame
            draw(sc);
            double t1 = now_ms();
            if (g_open) {
                g_draw_sum += t1 - t0; g_draw_n++;
                if (t1 - t0 > g_draw_max) g_draw_max = t1 - t0;
                if (g_last_frame > 0) { g_gap_sum += t0 - g_last_frame; g_gap_n++; if (t0 - g_last_frame > g_gap_max) g_gap_max = t0 - g_last_frame; }
                g_last_frame = t0;
            }
            if (g_frames % 240 == 0) trim_pics();
        } else if (g_draw_n) speed_report();
        g_frames++;
    }
    HRESULT hr = g_orig(sc, sync, flags);
    InterlockedDecrement(&g_inside);
    return hr;
}

static int patch_slots(void* cur) {
    HMODULE dx = GetModuleHandleW(L"dxgi.dll");
    if (!dx) return 0;
    BYTE* base = (BYTE*)dx;
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
    int n = 0;
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, s++) {
        if (!(s->Characteristics & IMAGE_SCN_MEM_READ) || (s->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        BYTE* p = base + s->VirtualAddress;
        BYTE* end = p + (s->Misc.VirtualSize & ~7u);
        for (; p + 8 <= end; p += 8) {
            if (*(void**)p == cur) {
                DWORD old;
                if (VirtualProtect(p, 8, PAGE_READWRITE, &old)) {
                    *(void**)p = (void*)&HookPresent;
                    VirtualProtect(p, 8, old, &old);
                    logf("hooked Present slot at %p (section %.8s)", (void*)p, (const char*)s->Name);
                    n++;
                }
            }
        }
    }
    return n;
}

static DWORD WINAPI Setup(LPVOID) {
    logf("seasonawards_ui %s starting", VERSION);
    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"seasonawards_ui_dummy";
    RegisterClassExW(&wc);
    HWND hw = CreateWindowW(L"seasonawards_ui_dummy", L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);

    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 1;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hw;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    IDXGISwapChain* sc = nullptr;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    D3D_FEATURE_LEVEL fl;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                               D3D11_SDK_VERSION, &sd, &sc, &dev, &fl, &ctx);
    if (FAILED(hr)) {
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                           D3D11_SDK_VERSION, &sd, &sc, &dev, &fl, &ctx);
    }
    if (FAILED(hr) || !sc) {
        logf("could not create the dummy swapchain (hr=0x%08lX)", (unsigned long)hr);
        if (hw) DestroyWindow(hw);
        return 0;
    }
    void** vt = *(void***)sc;
    void* cur = vt[8];
    HMODULE owner = nullptr;
    char mod[MAX_PATH] = "?";
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)cur, &owner) && owner) {
        GetModuleFileNameA(owner, mod, MAX_PATH);
    }
    logf("Present slot points to %p in %s", cur, mod);
    if (cur == (void*)&HookPresent) {
        logf("already hooked");
    } else {
        g_orig = (PresentFn)cur;
        int n = patch_slots(cur);
        logf("%d Present slot(s) hooked", n);
    }
    sc->Release();
    ctx->Release();
    dev->Release();
    DestroyWindow(hw);
    return 0;
}

static std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    size_t a = 0;
    while (true) {
        size_t b = s.find(sep, a);
        out.push_back(s.substr(a, b == std::string::npos ? std::string::npos : b - a));
        if (b == std::string::npos) break;
        a = b + 1;
    }
    return out;
}

extern "C" __declspec(dllexport) int seasonawards_ui_start(const char* logpath) {
    if (InterlockedExchange(&g_started, 1)) return 2;
    if (logpath && *logpath) lstrcpynA(g_log, logpath, MAX_PATH);
    WIN32_FILE_ATTRIBUTE_DATA fa;                                 // the log never grows large
    if (GetFileAttributesExA(g_log, GetFileExInfoStandard, &fa) && (fa.nFileSizeHigh || fa.nFileSizeLow > 100000)) DeleteFileA(g_log);
    HANDLE t = CreateThread(nullptr, 0, Setup, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
    return t ? 1 : 0;
}

extern "C" __declspec(dllexport) const char* seasonawards_ui_version() { return VERSION; }

extern "C" __declspec(dllexport) void seasonawards_ui_set_model(const char* data, int len) {
    std::string s(data, len > 0 ? (size_t)len : 0);
    std::vector<Tab> tabs;
    std::string header, status;
    for (const std::string& line : split(s, '\n')) {
        if (line.empty()) continue;
        std::vector<std::string> f = split(line, '\t');
        const std::string& k = f[0];
        if (k == "HEADER" && f.size() > 1) { header = f[1]; continue; }
        if (k == "STATUS" && f.size() > 1) { status = f[1]; continue; }
        if (k == "TAB" && f.size() > 1) { 
            tabs.push_back(Tab());
            tabs.back().title = f[1];
            if (f.size() > 2) tabs.back().page = f[2];
            if (f.size() > 3) tabs.back().fresh = f[3] == "1";
            continue;
        }
        if (tabs.empty()) continue;
        std::vector<Elem>& el = tabs.back().elems;
        if (k == "TEXT" && f.size() > 2) { Elem e; e.type = E_TEXT; e.b = f[1]; e.a = f[2]; el.push_back(e); }
        else if (k == "NOTE" && f.size() > 1) { Elem e; e.type = E_TEXT; e.b = "gold"; e.a = f[1]; el.push_back(e); }
        else if (k == "BIG" && f.size() > 1) { Elem e; e.type = E_BIG; e.a = f[1]; el.push_back(e); }
        else if (k == "BUTTON" && f.size() > 2) { Elem e; e.type = E_BUTTON; e.a = f[1]; e.b = f[2]; el.push_back(e); }
        else if (k == "AWARD" && f.size() > 2) {
            Elem e; e.type = E_AWARD;
            e.aw.name = f[1]; e.aw.unit = f[2]; e.aw.cols.assign(f.begin() + 3, f.end());
            el.push_back(e);
        }
        else if (k == "HOW" && f.size() > 1 && !el.empty() && el.back().type == E_AWARD) el.back().aw.how.push_back(f[1]);
        else if ((k == "ARO" || k == "CRO") && f.size() > 6 && !el.empty() && el.back().type == (k == "ARO" ? E_AWARD : E_CER)) {
            AwRow x;
            x.hl = f[1] == "1"; x.pid = (unsigned)strtoul(f[2].c_str(), nullptr, 10); x.name = f[3]; x.club = f[4];
            x.team = (unsigned)strtoul(f[5].c_str(), nullptr, 10); x.value = f[6]; x.num.assign(f.begin() + 7, f.end());
            el.back().aw.rows.push_back(x);
        }
        else if (k == "CLUB" && f.size() > 2) { Elem e; e.type = E_CLUB; e.a = f[1]; e.team = (unsigned)strtoul(f[2].c_str(), nullptr, 10); el.push_back(e); }
        else if (k == "CLSEASON" && f.size() > 4 && !el.empty() && el.back().type == E_CLUB) {
            ClubSeason c; c.title = f[1]; c.now = f[2] == "1"; c.big = f[3]; c.small = f[4]; el.back().club.push_back(c);
        }
        else if (k == "CLROW" && f.size() > 14 && !el.empty() && el.back().type == E_CLUB && !el.back().club.empty()) {
            ClubRow c; c.kind = f[1]; c.title = f[2]; c.unit = f[3]; c.pid = (unsigned)strtoul(f[4].c_str(), nullptr, 10); c.name = f[5]; c.value = f[6]; c.small = f[7];
            c.has = atoi(f[8].c_str()); c.rpid = (unsigned)strtoul(f[9].c_str(), nullptr, 10); c.rname = f[10]; c.rvalue = f[11]; c.rseason = f[12]; c.line = f[13]; c.bar = (float)atof(f[14].c_str());
            el.back().club.back().rows.push_back(c);
        }
        else if (k == "HISTORY") { Elem e; e.type = E_HIST; el.push_back(e); }
        else if (k == "HSEASON" && f.size() > 1 && !el.empty() && (el.back().type == E_HIST || el.back().type == E_CER)) { HSeason h; h.title = f[1]; el.back().hist.push_back(h); }
        else if (k == "HAWARD" && f.size() > 2 && !el.empty() && (el.back().type == E_HIST || el.back().type == E_CER) && !el.back().hist.empty()) {
            Award x; x.name = f[1]; x.unit = f[2]; x.cols.assign(f.begin() + 3, f.end());
            el.back().hist.back().aw.push_back(x);
        }
        else if (k == "HRO" && f.size() > 6 && !el.empty() && (el.back().type == E_HIST || el.back().type == E_CER) && !el.back().hist.empty() && !el.back().hist.back().aw.empty()) {
            AwRow x;
            x.hl = f[1] == "1"; x.pid = (unsigned)strtoul(f[2].c_str(), nullptr, 10); x.name = f[3]; x.club = f[4];
            x.team = (unsigned)strtoul(f[5].c_str(), nullptr, 10); x.value = f[6]; x.num.assign(f.begin() + 7, f.end());
            el.back().hist.back().aw.back().rows.push_back(x);
        }
        else if (k == "CER" && f.size() > 7) {
            Elem e; e.type = E_CER;
            e.box.title = f[1]; e.b = f[2]; e.box.big = f[3]; e.box.tab = atoi(f[4].c_str()); e.box.bar = (float)atof(f[5].c_str());
            e.box.gold = f[6] == "1"; e.a = f[7];
            e.aw.name = "World Player of the Season"; e.aw.unit = "points";
            el.push_back(e);
        }
        else if (k == "CERTEXT" && f.size() > 1 && !el.empty() && el.back().type == E_CER) el.back().box.text.push_back(f[1]);
        else if (k == "CERHOW" && f.size() > 1 && !el.empty() && el.back().type == E_CER) el.back().aw.how.push_back(f[1]);
        else if (k == "CERCOLS" && !el.empty() && el.back().type == E_CER) el.back().aw.cols.assign(f.begin() + 1, f.end());
        else if (k == "WPCARD" && f.size() > 4) {
            Elem e; e.type = E_WP;
            AwRow x = {};
            x.pid = (unsigned)strtoul(f[1].c_str(), nullptr, 10); x.name = f[2];
            e.aw.unit = f[3]; e.aw.name = f[4]; e.aw.rows.push_back(x);
            el.push_back(e);
        }
        else if (k == "BOX" && f.size() > 3) {
            Elem e; e.type = E_BOX;
            e.box.title = f[1]; e.box.tab = atoi(f[2].c_str()); e.box.gold = f[3] == "1";
            el.push_back(e);
        }
        else if (k.compare(0, 3, "BOX") == 0 && f.size() > 1 && !el.empty() && el.back().type == E_BOX) {
            Box& b = el.back().box;
            if (k == "BOXBIG") b.big = f[1];
            else if (k == "BOXTEXT") b.text.push_back(f[1]);
            else if (k == "BOXLIST") { b.list = true; b.wait = f[1]; }
            else if (k == "BOXBAR") b.bar = (float)atof(f[1].c_str());
            else if (k == "BOXROW" && f.size() > 6) {
                BoxRow x;
                x.hl = f[1] == "1"; x.pid = (unsigned)strtoul(f[2].c_str(), nullptr, 10);
                x.name = f[3]; x.small = f[4]; x.value = f[5]; x.tab = atoi(f[6].c_str());
                b.rows.push_back(x);
            }
        }
        else if (k == "SEP") { Elem e; e.type = E_SEP; el.push_back(e); }
        else if (k == "COLS") { Elem e; e.type = E_TABLE; e.cols.assign(f.begin() + 1, f.end()); el.push_back(e); }
        else if (k == "PITCH" && f.size() > 2) {
            if (el.empty() || el.back().type != E_PITCH) { Elem e; e.type = E_PITCH; el.push_back(e); }
            Team t; t.card = f[1]; t.title = f[2];
            el.back().teams.push_back(t);
        }
        else if ((k == "SPOT" || k == "SUB") && f.size() > 11 && !el.empty() && el.back().type == E_PITCH) {
            Spot p;
            p.hl = f[1] == "1"; p.place = f[2]; p.x = (float)atof(f[3].c_str()); p.y = (float)atof(f[4].c_str());
            p.pid = (unsigned)strtoul(f[5].c_str(), nullptr, 10); p.name = f[6]; p.club = f[7]; p.team = (unsigned)strtoul(f[8].c_str(), nullptr, 10);
            p.rating = f[9]; p.g = atoi(f[10].c_str()); p.a = atoi(f[11].c_str());
            Team& t = el.back().teams.back();
            (k == "SPOT" ? t.xi : t.subs).push_back(p);
        }
        else if (k == "ROW" && f.size() > 1 && !el.empty() && el.back().type == E_TABLE) {
            el.back().hl.push_back(f[1] == "1");
            el.back().rows.push_back(std::vector<std::string>(f.begin() + 2, f.end()));
            for (const std::string& x : el.back().rows.back()) if (x.size() > 2 && x[0] == '@' && x.find('|') != std::string::npos) el.back().pics = true;
        }
    }
    EnterCriticalSection(&g_cs);
    g_tabs.swap(tabs);
    g_header = header;
    g_status = status;
    g_has_model = true;
    LeaveCriticalSection(&g_cs);
}

// queue a pop-up: id <TAB> title <TAB> text (may contain line breaks) [<TAB> tab index for the "Open awards" button]
extern "C" __declspec(dllexport) void seasonawards_ui_popup(const char* data, int len) {
    std::vector<std::string> f = split(std::string(data, len > 0 ? (size_t)len : 0), '\t');
    if (f.size() < 3 || f[0].empty()) return;
    EnterCriticalSection(&g_cs);
    bool dup = false;
    for (const Popup& p : g_popups) if (p.id == f[0]) dup = true;
    if (!dup && g_popups.size() < 8) {
        if (!g_popup && !g_open) g_reset_input = true;
        g_popups.push_back(Popup{ f[0], f[1], f[2], f.size() > 3 && !f[3].empty() ? atoi(f[3].c_str()) : -1 });
        g_popup = true;
    }
    LeaveCriticalSection(&g_cs);
    logf("pop-up %s: %s", dup ? "already waiting" : "queued", f[0].c_str());
}

// returns the length of the next event copied into buf, or 0 when there is none
extern "C" __declspec(dllexport) int seasonawards_ui_poll_event(char* buf, int cap) {
    int n = 0;
    EnterCriticalSection(&g_cs);
    if (!g_events.empty() && cap > 1) {
        const std::string& e = g_events.front();
        n = (int)e.size() < cap - 1 ? (int)e.size() : cap - 1;
        memcpy(buf, e.data(), n);
        buf[n] = 0;
        g_events.pop_front();
    }
    LeaveCriticalSection(&g_cs);
    return n;
}

extern "C" __declspec(dllexport) void seasonawards_ui_allow_pad(int on) {
    if ((on != 0) != g_pad_allowed) logf("L3 + R3: %s", on ? "on" : "off");
    g_pad_allowed = on != 0;
}
// name of a team: its length, 0 = unknown, -1 = the list is still being read (the first call starts that)
extern "C" __declspec(dllexport) int seasonawards_ui_team_name(unsigned id, char* buf, int cap) {
    start_pic_thread();
    int n = -1;
    EnterCriticalSection(&g_pcs);
    if (g_names_ready) {
        n = 0;
        auto it = g_teamname.find(id);
        if (it != g_teamname.end() && buf && (int)it->second.size() < cap) { n = (int)it->second.size(); memcpy(buf, it->second.c_str(), n + 1); }
    }
    LeaveCriticalSection(&g_pcs);
    return n;
}
extern "C" __declspec(dllexport) int seasonawards_ui_is_open() { return g_open ? 1 : 0; }

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) { DisableThreadLibraryCalls(h); InitializeCriticalSection(&g_cs); InitializeCriticalSection(&g_pcs); }
    return TRUE;
}
