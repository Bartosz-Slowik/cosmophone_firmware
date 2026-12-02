#include "menu.h"
#include "display.h"
#include "touch.h"
#include "wifi.h"
#include <algorithm>
#include <cmath>
#include <ctime>

namespace sys {
namespace menu {

struct MenuItem {
    const char  *label;
    const char  *subtitle;
    uint16_t     iconColor;
    AppMode      mode;
};


// -- Palette -------------------------------------------------------------------
constexpr uint16_t M_BG      = 0x0841;  // very dark blue-grey
constexpr uint16_t M_TITLE   = 0x07FF;  // cyan
constexpr uint16_t M_SUB     = 0x7BEF;  // light grey
constexpr uint16_t M_BTN     = 0x2145;  // dark button
constexpr uint16_t M_BTN_HL  = 0x4A6F;  // highlighted button
constexpr uint16_t M_BTN_BDR = 0x07FF;  // cyan border
constexpr uint16_t M_TEXT    = 0xFFFF;  // white
constexpr uint16_t M_DIM     = 0x4A69;  // disabled / inactive
constexpr uint16_t M_OK      = 0x07E0;  // green
constexpr uint16_t M_WARN    = 0xFD20;  // orange

// -- Menu item descriptor ------------------------------------------------------

static const MenuItem ITEMS[] = {
    { "SKETCH",      "Finger drawing pad",      0x07FF, AppMode::SKETCH    },
    { "RAINBOW",     "Scrolling rainbow demo",   0xF81F, AppMode::RAINBOW   },
    { "GAME BOY",    "GB / GBC games from SD",   0x07E0, AppMode::GAMEBOY   },
    { "MEMES",       "r/ProgrammerHumor + JBZD", 0xFFE0, AppMode::MEMES     },
    { "TELEGRAM",    "Chat through your bot",    0x249F, AppMode::TELEGRAM  },
    { "MESHTASTIC",  "LoRa mesh text chat",      0xFC00, AppMode::MESHTASTIC},
};
constexpr int N_ITEMS = sizeof(ITEMS) / sizeof(ITEMS[0]);

// -- Layout --------------------------------------------------------------------
constexpr int HEADER_H    = 90;
constexpr int BTN_W       = 400;
constexpr int BTN_H       = 70;
constexpr int BTN_X       = (480 - BTN_W) / 2;
constexpr int BTN_GAP     = 10;
constexpr int BTN_START_Y = HEADER_H + 10;
constexpr int PER_PAGE    = 4;
constexpr int N_PAGES     = (N_ITEMS + PER_PAGE - 1) / PER_PAGE;

// Page navigation row
constexpr int NAV_Y = 424;
constexpr int NAV_H = 48;
constexpr int NAV_W = 72;
constexpr int PREV_X = BTN_X;
constexpr int NEXT_X = BTN_X + BTN_W - NAV_W;
constexpr int SWIPE_MIN_DX = 60;

// Settings gear icon (top-right)
constexpr int GEAR_X = 420;
constexpr int GEAR_Y = 12;
constexpr int GEAR_SZ = 56;

static int page = 0;

// What the status area last showed, to redraw only on change.
struct StatusSnapshot {
    sys::wifi::State state;
    int bars;
    int minute;  // minutes since midnight, -1 while the clock isn't set
    bool operator!=(const StatusSnapshot &o) const {
        return state != o.state || bars != o.bars || minute != o.minute;
    }
};

static StatusSnapshot readStatus() {
    const sys::wifi::Status s = sys::wifi::status();
    int bars = 0;
    if (s.state == sys::wifi::State::CONNECTED) {
        bars = s.rssi >= -55 ? 4 : s.rssi >= -65 ? 3 : s.rssi >= -75 ? 2 : 1;
    }
    int minute = -1;
    if (sys::wifi::timeValid()) {
        const time_t now = time(nullptr);
        struct tm t;
        localtime_r(&now, &t);
        minute = t.tm_hour * 60 + t.tm_min;
    }
    return {s.state, bars, minute};
}

// Clock and Wi-Fi signal in the top-left corner of the header.
static void drawStatus(const StatusSnapshot &s) {
    gfx->fillRect(8, 8, 104, 74, 0x1082);

    gfx->setTextSize(2);
    gfx->setTextColor(M_TEXT);
    gfx->setCursor(12, 14);
    if (s.minute >= 0) {
        gfx->printf("%02d:%02d", s.minute / 60, s.minute % 60);
    } else {
        gfx->print("--:--");
    }

    const bool connected = s.state == sys::wifi::State::CONNECTED;
    const bool connecting = s.state == sys::wifi::State::CONNECTING;
    const uint16_t color = connected ? M_OK : connecting ? M_WARN : M_DIM;
    for (int i = 0; i < 4; i++) {
        const int h = 5 + i * 4;
        const bool lit = connected ? i < s.bars : connecting;
        gfx->fillRect(12 + i * 7, 60 - h, 5, h, lit ? color : M_DIM);
    }
}

static void drawGear(int cx, int cy, uint16_t color) {
    for (int i = 0; i < 8; i++) {
        const float a = i * (float)M_PI / 4;
        gfx->fillCircle(cx + (int)lroundf(15 * cosf(a)), cy + (int)lroundf(15 * sinf(a)), 4, color);
    }
    gfx->fillCircle(cx, cy, 13, color);
    gfx->fillCircle(cx, cy, 6, M_BTN);
}

static void drawHeader() {
    gfx->fillRect(0, 0, 480, HEADER_H, 0x1082);
    gfx->drawFastHLine(0, HEADER_H, 480, M_TITLE);

    gfx->setTextColor(M_TITLE);
    gfx->setTextSize(4);
    gfx->setCursor((480 - 10 * 24) / 2, 12);
    gfx->print("COSMOPHONE");

    gfx->setTextColor(M_SUB);
    gfx->setTextSize(2);
    gfx->setCursor((480 - 12 * 12) / 2, 58);
    gfx->print("Game Console");

    // Settings gear icon (top-right)
    int gearCx = GEAR_X + GEAR_SZ / 2;
    int gearCy = GEAR_Y + GEAR_SZ / 2;
    gfx->fillRoundRect(GEAR_X, GEAR_Y, GEAR_SZ, GEAR_SZ, 8, M_BTN);
    gfx->drawRoundRect(GEAR_X, GEAR_Y, GEAR_SZ, GEAR_SZ, 8, M_BTN_BDR);
    drawGear(gearCx, gearCy, M_SUB);
}

static void drawItem(int idx, bool highlighted) {
    const MenuItem &item = ITEMS[idx];
    int y = BTN_START_Y + (idx % PER_PAGE) * (BTN_H + BTN_GAP);

    uint16_t bg  = highlighted ? M_BTN_HL : M_BTN;
    gfx->fillRoundRect(BTN_X, y, BTN_W, BTN_H, 14, bg);
    gfx->drawRoundRect(BTN_X, y, BTN_W, BTN_H, 14, M_BTN_BDR);

    gfx->fillRoundRect(BTN_X + 12, y + 10, 50, 50, 8, item.iconColor);

    gfx->setTextColor(M_TEXT);
    gfx->setTextSize(3);
    gfx->setCursor(BTN_X + 78, y + 10);
    gfx->print(item.label);

    gfx->setTextColor(M_SUB);
    gfx->setTextSize(1);
    gfx->setCursor(BTN_X + 80, y + 48);
    gfx->print(item.subtitle);
}

static void drawNavButton(int x, const char *label, bool enabled) {
    gfx->fillRoundRect(x, NAV_Y, NAV_W, NAV_H, 10, enabled ? M_BTN : M_BG);
    gfx->drawRoundRect(x, NAV_Y, NAV_W, NAV_H, 10, enabled ? M_BTN_BDR : M_DIM);
    gfx->setTextColor(enabled ? M_TEXT : M_DIM);
    gfx->setTextSize(3);
    gfx->setCursor(x + (NAV_W - 18) / 2, NAV_Y + 12);
    gfx->print(label);
}

static void drawPageNav() {
    if (N_PAGES < 2) return;
    drawNavButton(PREV_X, "<", page > 0);
    drawNavButton(NEXT_X, ">", page < N_PAGES - 1);
    const int dotsW = N_PAGES * 20;
    for (int i = 0; i < N_PAGES; i++) {
        const int cx = (480 - dotsW) / 2 + i * 20 + 10;
        if (i == page) gfx->fillCircle(cx, NAV_Y + NAV_H / 2, 6, M_TITLE);
        else gfx->drawCircle(cx, NAV_Y + NAV_H / 2, 6, M_SUB);
    }
}

static void drawMenu(const StatusSnapshot &status) {
    gfx->fillScreen(M_BG);
    drawHeader();
    drawStatus(status);
    for (int i = page * PER_PAGE; i < N_ITEMS && i < (page + 1) * PER_PAGE; i++) drawItem(i, false);
    drawPageNav();
    sys::display::endFrame();
}

static int itemHit(int tx, int ty) {
    for (int i = page * PER_PAGE; i < N_ITEMS && i < (page + 1) * PER_PAGE; i++) {
        int y = BTN_START_Y + (i % PER_PAGE) * (BTN_H + BTN_GAP);
        if (tx >= BTN_X && tx < BTN_X + BTN_W && ty >= y && ty < y + BTN_H)
            return i;
    }
    return -1;
}

static bool inRect(int x, int y, int rx, int ry, int rw, int rh) {
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

AppMode showMenu() {
    StatusSnapshot status = readStatus();
    drawMenu(status);

    // Ignore any lingering touch from the previous screen
    do {
        delay(10);
    } while (sys::touch::isTouched());

    int hlItem = -1;
    bool down = false;
    sys::touch::Point start = {0, 0}, last = {0, 0};

    while (true) {
        sys::touch::Point t;

        if (sys::touch::getTouch(t)) {
            if (!down) start = t;
            down = true;
            last = t;
            // No highlight while swiping between pages.
            const int item = abs(t.x - start.x) < SWIPE_MIN_DX ? itemHit(t.x, t.y) : -1;
            if (item != hlItem) {
                if (hlItem >= 0) drawItem(hlItem, false);
                if (item >= 0) drawItem(item, true);
                hlItem = item;
                sys::display::endFrame();
            }
            delay(10);
            continue;
        }

        if (down) {
            down = false;
            if (hlItem >= 0) {
                drawItem(hlItem, false);
                hlItem = -1;
                sys::display::endFrame();
            }

            const int dx = last.x - start.x;
            int newPage = page;
            if (dx <= -SWIPE_MIN_DX || (N_PAGES > 1 && inRect(last.x, last.y, NEXT_X, NAV_Y, NAV_W, NAV_H))) {
                newPage = std::min(page + 1, N_PAGES - 1);
            } else if (dx >= SWIPE_MIN_DX || (N_PAGES > 1 && inRect(last.x, last.y, PREV_X, NAV_Y, NAV_W, NAV_H))) {
                newPage = std::max(page - 1, 0);
            } else if (inRect(last.x, last.y, GEAR_X, GEAR_Y, GEAR_SZ, GEAR_SZ)) {
                return AppMode::SETTINGS;
            } else {
                const int idx = itemHit(last.x, last.y);
                if (idx >= 0) return ITEMS[idx].mode;
            }
            if (newPage != page) {
                page = newPage;
                drawMenu(status);
            }
            continue;
        }

        // Idle: keep the clock and Wi-Fi indicator current.
        const StatusSnapshot now = readStatus();
        if (now != status) {
            status = now;
            drawStatus(status);
            sys::display::endFrame();
        }
        delay(20);
    }
}

}  // namespace menu
}  // namespace sys
