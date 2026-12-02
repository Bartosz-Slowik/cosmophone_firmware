#include "gameboy.h"

#include "system/display.h"
#include "system/display_direct.h"
#include "system/sd.h"
#include "system/touch.h"

#include <Arduino.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <string>
#include <strings.h>
#include <sys/stat.h>
#include <vector>

extern "C" {
#include <gnuboy.h>
}

namespace apps::gameboy {

namespace {

constexpr int W = SCREEN_W;
constexpr int H = SCREEN_H;

// ---- Game area: 160x144 scaled 3x = 480x432 at the top of the screen ----
constexpr int SCALE = 3;
constexpr int GAME_W = GB_WIDTH * SCALE;
constexpr int GAME_H = GB_HEIGHT * SCALE;
static_assert(GAME_W == W && GAME_H <= H, "the scanline filler assumes the 3x GB screen spans the full panel width");

// ---- Translucent touch controls drawn over the bottom of the game ----
constexpr int DPAD_CX = 100;
constexpr int DPAD_CY = 346;     // keeps the down arm above the bottom bar
constexpr int DPAD_ARM = 54;     // size of each arrow square
constexpr int DPAD_HIT_R = 115;  // touches within this radius count as d-pad
constexpr int DPAD_DEAD = 14;    // dead zone around the d-pad center

constexpr int A_CX = 418, A_CY = 330;
constexpr int B_CX = 326, B_CY = 382;
constexpr int AB_R = 38;
constexpr int AB_HIT_R = AB_R + 14;

// ---- Bottom bar in the empty strip under the game: back, SELECT, START, hide/show controls ----
constexpr int BAR_Y = GAME_H;          // touches at or below this row belong to the bar
constexpr int BTN_Y = BAR_Y + 6, BTN_H = H - BAR_Y - 12;
constexpr int BACK_X = 8, BACK_W = 72;
constexpr int SEL_X = 140, SEL_W = 88;
constexpr int START_X = 252, START_W = 88;
constexpr int TOGGLE_X = 400, TOGGLE_W = 72;
constexpr int BAR_HIT_PAD = 6;  // extra horizontal slack around bar buttons

constexpr uint16_t COL_CTRL = 0x8410;       // grey, blended 50% over the game
constexpr uint16_t COL_CTRL_DOWN = 0xFFFF;  // white when pressed
constexpr uint16_t COL_OUTLINE = 0xFFFF;

// ---- ROM picker ----
constexpr uint16_t COL_BG = 0x0841;
constexpr uint16_t COL_HEADER = 0x1082;
constexpr uint16_t COL_ACCENT = 0x07FF;
constexpr uint16_t COL_ROW = 0x2145;
constexpr uint16_t COL_TEXT = 0xFFFF;
constexpr uint16_t COL_SUB = 0x7BEF;

constexpr int HEADER_H = 56;
constexpr int ROW_H = 52;
constexpr int ROW_GAP = 6;
constexpr int ROWS_PER_PAGE = 6;
constexpr int LIST_Y = HEADER_H + 12;
constexpr int NAV_Y = H - 56;
constexpr int NAV_W = 120, NAV_H = 44;
constexpr int PREV_X = 20, NEXT_X = W - NAV_W - 20;

const char *const ROM_DIRS[] = {"/sd/roms/gb", "/sd/roms/gbc"};
constexpr char SAVE_DIR[] = "/sd/saves";

constexpr uint32_t SRAM_SAVE_DELAY_MS = 3000;

// 70224 cycles per frame at 4.194304 MHz = 59.73 fps.
constexpr int64_t GB_FRAME_US = 16743;
constexpr int MAX_SKIP = 3;          // max consecutive frames emulated without drawing
constexpr int MAX_LAG_FRAMES = 30;   // beyond this, resync the clock instead of catching up
constexpr int64_t PERF_PERIOD_US = 2000000;

struct Rom {
    std::string path;
    std::string name;  // file name without extension
};

bool emuReady = false;

// ---- Direct-mode video, shared with the LCD interrupt (core 0) ----
// The emulator renders into one internal-RAM GB frame while the interrupt scales the other to the panel.
// A finished frame is published in pendingFrame and becomes shownFrame at the start of the next refresh.
uint16_t *gbBuf[2] = {nullptr, nullptr};
uint16_t *volatile shownFrame = nullptr;
uint16_t *volatile pendingFrame = nullptr;
volatile uint16_t pressedMask = 0;  // GB pad bits + bar buttons; lights up the matching controls
volatile bool controlsHidden = false;

// The controls overlay is stored as horizontal spans per row and blended in while scanning out.
// Span ids are bit indexes in pressedMask (GB pad bits first), so `pressedMask >> id` tells if it's held.
enum : uint8_t { ID_RIGHT = 0, ID_LEFT = 1, ID_UP = 2, ID_DOWN = 3, ID_A = 4, ID_B = 5, ID_SELECT = 6, ID_START = 7,
                 ID_BACK = 8, ID_TOGGLE = 9,
                 ID_STATIC = 15 };  // never lights up
enum : uint8_t { KIND_FILL = 1, KIND_SOLID = 2 };

struct Span {
    uint16_t x0, x1;
    uint8_t id, kind;
};
// Two prebuilt overlays: [0] with all controls, [1] with only the bottom bar. The interrupt picks one
// from controlsHidden.
struct Overlay {
    Span *spans = nullptr;
    uint16_t *rowStart = nullptr;  // H + 1 entries: spans of row y are [rowStart[y], rowStart[y + 1])
};
Overlay overlays[2];

bool inRect(int x, int y, int rx, int ry, int rw, int rh) {
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

bool inCircle(int x, int y, int cx, int cy, int r) {
    const int dx = x - cx, dy = y - cy;
    return dx * dx + dy * dy <= r * r;
}

// Waits until every finger is lifted, then returns the last touched point (a "tap").
sys::touch::Point waitRelease(sys::touch::Point p) {
    sys::touch::Point t;
    while (sys::touch::getTouch(t)) {
        p = t;
        delay(10);
    }
    return p;
}

// ------------------------------------------------------------------ ROM list

bool hasRomExtension(const char *file) {
    const char *dot = strrchr(file, '.');
    return dot && (strcasecmp(dot, ".gb") == 0 || strcasecmp(dot, ".gbc") == 0);
}

std::vector<Rom> scanRoms() {
    std::vector<Rom> roms;
    for (const char *dir : ROM_DIRS) {
        DIR *d = opendir(dir);
        if (!d) continue;
        while (dirent *e = readdir(d)) {
            if (e->d_type == DT_DIR || !hasRomExtension(e->d_name)) continue;
            std::string name = e->d_name;
            roms.push_back({std::string(dir) + "/" + name, name.substr(0, name.rfind('.'))});
        }
        closedir(d);
    }
    std::sort(roms.begin(), roms.end(), [](const Rom &a, const Rom &b) {
        return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
    });
    return roms;
}

void drawHeader(const char *title) {
    gfx->fillScreen(COL_BG);
    gfx->fillRect(0, 0, W, HEADER_H, COL_HEADER);
    gfx->drawFastHLine(0, HEADER_H, W, COL_ACCENT);
    gfx->setTextColor(COL_ACCENT);
    gfx->setTextSize(3);
    gfx->setCursor(64, 16);
    gfx->print(title);
    sys::display::drawBackButton();
}

void drawMessage(const char *line1, const char *line2) {
    drawHeader("GAME BOY");
    gfx->setTextColor(COL_TEXT);
    gfx->setTextSize(2);
    gfx->setCursor(20, 200);
    gfx->print(line1);
    gfx->setTextColor(COL_SUB);
    gfx->setCursor(20, 236);
    gfx->print(line2);
    sys::display::endFrame();
}

void drawNavButton(int x, const char *label) {
    gfx->fillRoundRect(x, NAV_Y, NAV_W, NAV_H, 10, COL_ROW);
    gfx->drawRoundRect(x, NAV_Y, NAV_W, NAV_H, 10, COL_ACCENT);
    gfx->setTextColor(COL_TEXT);
    gfx->setTextSize(2);
    gfx->setCursor(x + (NAV_W - (int)strlen(label) * 12) / 2, NAV_Y + 14);
    gfx->print(label);
}

void drawRomList(const std::vector<Rom> &roms, int page) {
    drawHeader("GAME BOY");
    const int pages = (roms.size() + ROWS_PER_PAGE - 1) / ROWS_PER_PAGE;

    for (int i = 0; i < ROWS_PER_PAGE; i++) {
        const size_t idx = page * ROWS_PER_PAGE + i;
        if (idx >= roms.size()) break;
        const int y = LIST_Y + i * (ROW_H + ROW_GAP);
        gfx->fillRoundRect(20, y, W - 40, ROW_H, 10, COL_ROW);
        gfx->drawRoundRect(20, y, W - 40, ROW_H, 10, COL_ACCENT);
        gfx->setTextColor(COL_TEXT);
        gfx->setTextSize(2);
        gfx->setCursor(36, y + 18);
        // Text size 2 = 12 px per char; truncate to fit the row.
        gfx->print(roms[idx].name.substr(0, 33).c_str());
    }

    if (pages > 1) {
        if (page > 0) drawNavButton(PREV_X, "PREV");
        if (page < pages - 1) drawNavButton(NEXT_X, "NEXT");
        char buf[16];
        snprintf(buf, sizeof(buf), "%d/%d", page + 1, pages);
        gfx->setTextColor(COL_SUB);
        gfx->setTextSize(2);
        gfx->setCursor((W - (int)strlen(buf) * 12) / 2, NAV_Y + 14);
        gfx->print(buf);
    }
    sys::display::endFrame();
}

// Returns the chosen ROM index, or -1 if the user tapped back.
int pickRom(const std::vector<Rom> &roms) {
    const int pages = (roms.size() + ROWS_PER_PAGE - 1) / ROWS_PER_PAGE;
    int page = 0;
    drawRomList(roms, page);

    while (true) {
        sys::touch::Point t;
        if (!sys::touch::getTouch(t)) {
            delay(10);
            continue;
        }
        t = waitRelease(t);

        if (sys::display::backButtonTapped(t.x, t.y)) return -1;

        if (pages > 1 && inRect(t.x, t.y, PREV_X, NAV_Y, NAV_W, NAV_H) && page > 0) {
            drawRomList(roms, --page);
            continue;
        }
        if (pages > 1 && inRect(t.x, t.y, NEXT_X, NAV_Y, NAV_W, NAV_H) && page < pages - 1) {
            drawRomList(roms, ++page);
            continue;
        }
        for (int i = 0; i < ROWS_PER_PAGE; i++) {
            const size_t idx = page * ROWS_PER_PAGE + i;
            if (idx >= roms.size()) break;
            if (inRect(t.x, t.y, 20, LIST_Y + i * (ROW_H + ROW_GAP), W - 40, ROW_H)) return idx;
        }
    }
}

// Waits for a back-button tap on a message screen.
void waitBack() {
    while (true) {
        sys::touch::Point t;
        if (sys::touch::getTouch(t)) {
            t = waitRelease(t);
            if (sys::display::backButtonTapped(t.x, t.y)) return;
        }
        delay(10);
    }
}

// ------------------------------------------------------------------ emulator

uint8_t *loadFile(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return nullptr;
    fseek(f, 0, SEEK_END);
    const long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *data = len > 0 ? (uint8_t *)heap_caps_malloc(len, MALLOC_CAP_SPIRAM) : nullptr;
    if (data && fread(data, 1, len, f) != (size_t)len) {
        heap_caps_free(data);
        data = nullptr;
    }
    fclose(f);
    *size = data ? (size_t)len : 0;
    return data;
}

bool initEmulator() {
    if (emuReady) return true;
    // gnuboy_init allocates its state without freeing previous allocations, so it runs once per boot.
    // Its RAM (>4 KB blocks) lands in PSRAM, so it doesn't permanently take internal RAM from Wi-Fi/TLS.
    // There is no audio output yet: the sound core runs but has no buffer to write into.
    if (gnuboy_init(32000, GB_AUDIO_MONO_S16, GB_PIXEL_565_LE, nullptr, nullptr) < 0) return false;
    gnuboy_set_soundbuffer(nullptr, 0);
    emuReady = true;
    return true;
}

// GB frames are read by the LCD interrupt, so prefer internal RAM; PSRAM still works if it's short.
bool allocFrames() {
    for (auto &buf : gbBuf) {
        buf = (uint16_t *)heap_caps_calloc(GB_WIDTH * GB_HEIGHT, sizeof(uint16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!buf) buf = (uint16_t *)heap_caps_calloc(GB_WIDTH * GB_HEIGHT, sizeof(uint16_t), MALLOC_CAP_SPIRAM);
        if (!buf) return false;
    }
    return true;
}

void freeFrames() {
    for (auto &buf : gbBuf) {
        heap_caps_free(buf);
        buf = nullptr;
    }
}

struct Input {
    int pad = 0;
    bool back = false;
    bool toggle = false;  // held, not edge
};

Input readInput() {
    Input in;
    sys::touch::Point p;
    sys::touch::getTouch(p);  // refreshes the touch state
    const int n = sys::touch::getTouchCount();
    auto inBarButton = [](int x, int bx, int bw) { return x >= bx - BAR_HIT_PAD && x < bx + bw + BAR_HIT_PAD; };

    for (int i = 0; i < n && i < sys::touch::MAX_TOUCHES; i++) {
        if (!sys::touch::getTouch(p, i)) continue;
        const int x = p.x, y = p.y;

        if (y >= BAR_Y) {
            if (inBarButton(x, BACK_X, BACK_W)) in.back = true;
            else if (inBarButton(x, SEL_X, SEL_W)) in.pad |= GB_PAD_SELECT;
            else if (inBarButton(x, START_X, START_W)) in.pad |= GB_PAD_START;
            else if (inBarButton(x, TOGGLE_X, TOGGLE_W)) in.toggle = true;
        } else if (inCircle(x, y, DPAD_CX, DPAD_CY, DPAD_HIT_R)) {
            // Hidden controls keep working, so the game stays playable with an unobstructed view.
            const int dx = x - DPAD_CX, dy = y - DPAD_CY;
            // 4-way: the dominant axis wins, like a real d-pad under a thumb.
            if (abs(dx) > abs(dy)) {
                if (dx < -DPAD_DEAD) in.pad |= GB_PAD_LEFT;
                if (dx > DPAD_DEAD) in.pad |= GB_PAD_RIGHT;
            } else {
                if (dy < -DPAD_DEAD) in.pad |= GB_PAD_UP;
                if (dy > DPAD_DEAD) in.pad |= GB_PAD_DOWN;
            }
        } else if (inCircle(x, y, A_CX, A_CY, AB_HIT_R)) {
            in.pad |= GB_PAD_A;
        } else if (inCircle(x, y, B_CX, B_CY, AB_HIT_R)) {
            in.pad |= GB_PAD_B;
        }
    }
    return in;
}

static inline __attribute__((always_inline)) uint16_t blend50(uint16_t a, uint16_t b) {
    return ((a >> 1) & 0x7BEF) + ((b >> 1) & 0x7BEF);
}

// Draw "colors" encode (kind, id) so the shapes can be drawn with gfx and then turned into spans.
constexpr uint16_t overlayCode(uint8_t kind, uint8_t id) {
    return (uint16_t)((kind << 8) | (id + 1));
}

void drawLabel(int cx, int cy, const char *text, int size, uint16_t color) {
    gfx->setTextColor(color);
    gfx->setTextSize(size);
    gfx->setCursor(cx - (int)strlen(text) * 3 * size, cy - 4 * size);
    gfx->print(text);
}

void drawBarButton(int x, int w, uint8_t id, const char *label, int textSize) {
    gfx->fillRoundRect(x, BTN_Y, w, BTN_H, 8, overlayCode(KIND_FILL, id));
    gfx->drawRoundRect(x, BTN_Y, w, BTN_H, 8, overlayCode(KIND_SOLID, id));
    drawLabel(x + w / 2, BTN_Y + BTN_H / 2, label, textSize, overlayCode(KIND_SOLID, id));
}

void drawOverlayShapes(bool hidden) {
    gfx->fillScreen(0);

    drawBarButton(BACK_X, BACK_W, ID_BACK, "<", 3);
    drawBarButton(SEL_X, SEL_W, ID_SELECT, "SELECT", 2);
    drawBarButton(START_X, START_W, ID_START, "START", 2);
    drawBarButton(TOGGLE_X, TOGGLE_W, ID_TOGGLE, hidden ? "SHOW" : "HIDE", 2);
    if (hidden) return;

    const int h = DPAD_ARM / 2;
    const struct { int cx, cy; uint8_t id; const char *label; } arms[] = {
        {DPAD_CX, DPAD_CY - DPAD_ARM, ID_UP, "^"},
        {DPAD_CX, DPAD_CY + DPAD_ARM, ID_DOWN, "v"},
        {DPAD_CX - DPAD_ARM, DPAD_CY, ID_LEFT, "<"},
        {DPAD_CX + DPAD_ARM, DPAD_CY, ID_RIGHT, ">"},
    };

    // Fills first, then outlines and labels on top of them.
    gfx->fillRect(DPAD_CX - h, DPAD_CY - h, DPAD_ARM, DPAD_ARM, overlayCode(KIND_FILL, ID_STATIC));
    for (const auto &a : arms) gfx->fillRect(a.cx - h, a.cy - h, DPAD_ARM, DPAD_ARM, overlayCode(KIND_FILL, a.id));
    gfx->fillCircle(A_CX, A_CY, AB_R, overlayCode(KIND_FILL, ID_A));
    gfx->fillCircle(B_CX, B_CY, AB_R, overlayCode(KIND_FILL, ID_B));

    for (const auto &a : arms) {
        gfx->drawRect(a.cx - h, a.cy - h, DPAD_ARM, DPAD_ARM, overlayCode(KIND_SOLID, a.id));
        drawLabel(a.cx, a.cy, a.label, 2, overlayCode(KIND_SOLID, a.id));
    }
    gfx->drawCircle(A_CX, A_CY, AB_R, overlayCode(KIND_SOLID, ID_A));
    drawLabel(A_CX, A_CY, "A", 3, overlayCode(KIND_SOLID, ID_A));
    gfx->drawCircle(B_CX, B_CY, AB_R, overlayCode(KIND_SOLID, ID_B));
    drawLabel(B_CX, B_CY, "B", 3, overlayCode(KIND_SOLID, ID_B));
}

void freeOverlays() {
    for (auto &o : overlays) {
        heap_caps_free(o.spans);
        heap_caps_free(o.rowStart);
        o = Overlay{};
    }
}

// Renders the controls into the (not shown) back buffer with code colors and converts them to spans in
// internal RAM, so the LCD interrupt never has to read PSRAM.
bool buildOverlay(Overlay &o, bool hidden) {
    drawOverlayShapes(hidden);
    const uint16_t *fb = sys::display::getFramebuffer();

    size_t count = 0;
    for (int y = 0; y < H; y++) {
        const uint16_t *row = fb + y * W;
        for (int x = 0; x < W; x++) {
            if (row[x] && (x == 0 || row[x - 1] != row[x])) count++;
        }
    }
    if (count > UINT16_MAX) return false;

    // Read by the LCD interrupt: internal RAM if possible, PSRAM otherwise.
    const size_t spanBytes = std::max<size_t>(count, 1) * sizeof(Span), rowBytes = (H + 1) * sizeof(uint16_t);
    o.spans = (Span *)heap_caps_malloc(spanBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!o.spans) o.spans = (Span *)heap_caps_malloc(spanBytes, MALLOC_CAP_SPIRAM);
    o.rowStart = (uint16_t *)heap_caps_malloc(rowBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!o.rowStart) o.rowStart = (uint16_t *)heap_caps_malloc(rowBytes, MALLOC_CAP_SPIRAM);
    if (!o.spans || !o.rowStart) return false;

    size_t n = 0;
    for (int y = 0; y < H; y++) {
        o.rowStart[y] = n;
        const uint16_t *row = fb + y * W;
        for (int x = 0; x < W;) {
            const uint16_t code = row[x];
            if (!code) {
                x++;
                continue;
            }
            const int x0 = x;
            while (x < W && row[x] == code) x++;
            o.spans[n++] = {(uint16_t)x0, (uint16_t)x, (uint8_t)((code & 0xFF) - 1), (uint8_t)(code >> 8)};
        }
    }
    o.rowStart[H] = n;
    return true;
}

bool buildOverlays() {
    if (buildOverlay(overlays[0], false) && buildOverlay(overlays[1], true)) return true;
    freeOverlays();
    return false;
}

// LCD interrupt (core 0): produces `lines` panel rows starting at `y` from the shown GB frame plus overlay.
void IRAM_ATTR fillLines(uint16_t *dst, int y, int lines, void *) {
    if (y == 0 && pendingFrame) {
        shownFrame = pendingFrame;
        pendingFrame = nullptr;
    }
    const uint16_t *frame = shownFrame;
    const uint16_t pressed = pressedMask;
    const Overlay &overlay = overlays[controlsHidden ? 1 : 0];

    for (int i = 0; i < lines; i++, y++, dst += W) {
        if (y < GAME_H && frame) {
            // 3x horizontal scale, two source pixels -> three 32-bit stores.
            const uint16_t *src = frame + (y / SCALE) * GB_WIDTH;
            uint32_t *out = (uint32_t *)dst;
            for (int x = 0; x < GB_WIDTH; x += 2) {
                const uint32_t a = src[x], b = src[x + 1];
                *out++ = a | (a << 16);
                *out++ = a | (b << 16);
                *out++ = b | (b << 16);
            }
        } else {
            memset(dst, 0, W * sizeof(uint16_t));
        }

        for (int s = overlay.rowStart[y]; s < overlay.rowStart[y + 1]; s++) {
            const Span sp = overlay.spans[s];
            if (sp.kind == KIND_SOLID) {
                for (int x = sp.x0; x < sp.x1; x++) dst[x] = COL_OUTLINE;
            } else {
                const uint16_t c = ((pressed >> sp.id) & 1) ? COL_CTRL_DOWN : COL_CTRL;
                for (int x = sp.x0; x < sp.x1; x++) dst[x] = blend50(dst[x], c);
            }
        }
    }
}

struct Perf {
    int64_t input = 0, emu = 0, idle = 0;
    int emulated = 0, drawn = 0;
};

std::string savePathFor(const Rom &rom) {
    mkdir(SAVE_DIR, 0777);
    return std::string(SAVE_DIR) + "/" + rom.name + ".sav";
}

void play(const Rom &rom) {
    drawMessage("Loading...", rom.name.substr(0, 38).c_str());

    size_t size = 0;
    uint8_t *data = loadFile(rom.path.c_str(), &size);
    if (!data) {
        drawMessage("Can't read ROM file", rom.path.substr(0, 38).c_str());
        waitBack();
        return;
    }
    const int loaded = gnuboy_load_rom(data, size);
    if (loaded < 0) {
        heap_caps_free(data);
        drawMessage("Not a valid GB/GBC ROM", rom.name.substr(0, 38).c_str());
        waitBack();
        return;
    }

    gnuboy_set_palette(GB_PALETTE_CGB);
    gnuboy_reset(true);
    const std::string savePath = savePathFor(rom);
    gnuboy_load_sram(savePath.c_str());

    if (!buildOverlays()) {
        gnuboy_free_rom();
        heap_caps_free(data);
        drawMessage("Out of memory", "Can't build touch controls");
        waitBack();
        return;
    }
    // Switch the display first: the direct panel's line buffers need internal DMA RAM, which the
    // framebuffer panel releases right before. The GB frames are allocated only afterwards.
    shownFrame = nullptr;  // the interrupt draws black until the first frame
    pendingFrame = nullptr;
    pressedMask = 0;
    Serial0.printf("[gb] internal RAM free %u, largest block %u\n",
                   (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                   (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    if (!sys::display::beginDirect(fillLines, nullptr)) {
        freeOverlays();
        gnuboy_free_rom();
        heap_caps_free(data);
        drawMessage("Out of memory", "Not enough RAM for the game screen");
        waitBack();
        return;
    }
    if (!allocFrames()) {
        sys::display::endDirect();
        freeFrames();
        freeOverlays();
        gnuboy_free_rom();
        heap_caps_free(data);
        drawMessage("Out of memory", "Not enough RAM for the game screen");
        waitBack();
        return;
    }
    shownFrame = gbBuf[0];

    uint32_t dirtySince = 0;
    Perf perf;
    int64_t perfStart = esp_timer_get_time();
    // Emulation follows wall-clock time at the real GB rate (the panel refreshes at ~56 Hz). Frames are
    // only drawn when a GB buffer is free and we're on time; otherwise they're emulated without drawing.
    int64_t clockStart = perfStart;
    int64_t emulated = 0;
    int skipped = 0;
    bool toggleHeld = false;

    while (true) {
        int64_t t = esp_timer_get_time();
        const Input in = readInput();
        if (in.back) break;
        if (in.toggle && !toggleHeld) controlsHidden = !controlsHidden;
        toggleHeld = in.toggle;
        const int pad = in.pad;
        pressedMask = pad | (in.toggle ? 1 << ID_TOGGLE : 0);
        perf.input += esp_timer_get_time() - t;

        const int64_t now = esp_timer_get_time();
        int64_t due = (now - clockStart) / GB_FRAME_US;
        if (due - emulated > MAX_LAG_FRAMES) {
            // Long stall (e.g. SD save): resync instead of fast-forwarding to catch up.
            clockStart = now - emulated * GB_FRAME_US;
            due = emulated;
        }
        // Only the buffer that is neither shown nor waiting to be shown may be drawn into.
        const bool bufferFree = pendingFrame == nullptr;
        const bool draw = bufferFree && (due - emulated <= 1 || skipped >= MAX_SKIP);
        uint16_t *target = shownFrame == gbBuf[0] ? gbBuf[1] : gbBuf[0];

        gnuboy_set_pad(pad);
        if (draw) gnuboy_set_framebuffer(target);
        t = esp_timer_get_time();
        gnuboy_run(draw);
        perf.emu += esp_timer_get_time() - t;
        emulated++;
        perf.emulated++;

        if (draw) {
            __sync_synchronize();  // frame data must be visible to core 0 before it's published
            pendingFrame = target;
            perf.drawn++;
            skipped = 0;
        } else {
            skipped++;
        }

        // Don't run ahead of real time.
        const int64_t next = clockStart + emulated * GB_FRAME_US;
        t = esp_timer_get_time();
        const int64_t idleStart = t;
        while (t < next) {
            if (next - t > 1500) vTaskDelay(1);
            t = esp_timer_get_time();
        }
        perf.idle += t - idleStart;

        const int64_t elapsed = esp_timer_get_time() - perfStart;
        if (elapsed >= PERF_PERIOD_US) {
            const int n = perf.emulated ? perf.emulated : 1;
            Serial0.printf("[gb] speed %d%% | drawn %.1f fps | per frame: input %.1f ms, emu %.1f ms | idle %d%%\n",
                           (int)(perf.emulated * GB_FRAME_US * 100 / elapsed), perf.drawn * 1e6f / elapsed,
                           perf.input / 1000.0f / n, perf.emu / 1000.0f / n, (int)(perf.idle * 100 / elapsed));
            perf = Perf{};
            perfStart = esp_timer_get_time();
        }

        // Save shortly after the game writes to battery RAM, so a power-off loses little progress.
        if (gnuboy_sram_dirty()) {
            if (!dirtySince) dirtySince = millis() | 1;
            else if (millis() - dirtySince > SRAM_SAVE_DELAY_MS) {
                // Full save: quick_save rewrites the file with "wb" and would zero untouched banks.
                gnuboy_save_sram(savePath.c_str(), false);
                dirtySince = 0;
            }
        }
    }

    sys::display::endDirect();  // the interrupt no longer reads the frames or overlay after this
    freeFrames();
    freeOverlays();
    if (gnuboy_sram_dirty()) gnuboy_save_sram(savePath.c_str(), false);
    gnuboy_free_rom();
    heap_caps_free(data);
    waitRelease({0, 0});
}

}  // namespace

void run() {
    if (!sys::sd::isMounted() && !sys::sd::init()) {
        drawMessage("No SD card", "Insert a FAT32 card and retry");
        waitBack();
        return;
    }

    const std::vector<Rom> roms = scanRoms();
    if (roms.empty()) {
        drawMessage("No ROMs found", "Copy .gb/.gbc to /roms/gb or /roms/gbc");
        waitBack();
        return;
    }

    if (!initEmulator()) {
        drawMessage("Emulator init failed", "Out of memory");
        waitBack();
        return;
    }

    while (true) {
        const int idx = pickRom(roms);
        if (idx < 0) return;
        play(roms[idx]);
    }
}

}  // namespace apps::gameboy
