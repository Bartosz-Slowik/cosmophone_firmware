#include "system/menu.h"
#include "system/display.h"
#include "system/touch.h"
#include "system/wifi.h"
#include <cmath>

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

// -- Menu item descriptor ------------------------------------------------------

static const MenuItem ITEMS[] = {
    { "SKETCH",      "Finger drawing pad",      0x07FF, AppMode::SKETCH    },
    { "RAINBOW",     "Scrolling rainbow demo",   0xF81F, AppMode::RAINBOW   },
    { "MEMES",       "Random internet memes",    0xFFE0, AppMode::MEMES     },
    { "JBZD",        "Square memes from JBZD",   0xF800, AppMode::JBZD      },
    { "MESHTASTIC",  "LoRa text messaging",      0x07E0, AppMode::MESHTASTIC },
    { "TELEGRAM",    "Send bot messages",        0x249F, AppMode::TELEGRAM },
};
constexpr int N_ITEMS = sizeof(ITEMS) / sizeof(ITEMS[0]);

// -- Layout --------------------------------------------------------------------
constexpr int STATUS_BAR_H = 18;
constexpr int HEADER_H    = 104;
constexpr int BTN_COLUMNS = 2;
constexpr int BTN_MARGIN_X = 16;
constexpr int BTN_GAP_X   = 12;
constexpr int BTN_W       = (480 - 2 * BTN_MARGIN_X - BTN_GAP_X) / BTN_COLUMNS;
constexpr int BTN_H       = 80;
constexpr int BTN_GAP_Y   = 8;
constexpr int BTN_START_Y = HEADER_H + 10;

static int itemX(int idx) {
    return BTN_MARGIN_X + (idx % BTN_COLUMNS) * (BTN_W + BTN_GAP_X);
}

static int itemY(int idx) {
    return BTN_START_Y + (idx / BTN_COLUMNS) * (BTN_H + BTN_GAP_Y);
}

// Settings button (top-right)
constexpr int GEAR_X = 420;
constexpr int GEAR_Y = 28;
constexpr int GEAR_SZ = 56;

static void drawSettingsButton(bool highlighted) {
    const uint16_t bg = highlighted ? M_BTN_HL : M_BTN;
    gfx->fillRoundRect(GEAR_X, GEAR_Y, GEAR_SZ, GEAR_SZ, 8, bg);
    gfx->drawRoundRect(GEAR_X, GEAR_Y, GEAR_SZ, GEAR_SZ, 8, M_BTN_BDR);

    const int center_x = GEAR_X + GEAR_SZ / 2;
    const int center_y = GEAR_Y + GEAR_SZ / 2;
    constexpr int start_x[] = {0, 9, 13, 9, 0, -9, -13, -9};
    constexpr int start_y[] = {-13, -9, 0, 9, 13, 9, 0, -9};
    constexpr int end_x[] = {0, 14, 20, 14, 0, -14, -20, -14};
    constexpr int end_y[] = {-20, -14, 0, 14, 20, 14, 0, -14};
    constexpr int perpendicular_x[] = {1, 1, 0, -1, -1, -1, 0, 1};
    constexpr int perpendicular_y[] = {0, 1, 1, 1, 0, -1, -1, -1};

    gfx->fillCircle(center_x, center_y, 13, M_TEXT);
    gfx->drawCircle(center_x, center_y, 13, M_TEXT);
    for (int i = 0; i < 8; ++i) {
        for (int thickness = -2; thickness <= 2; ++thickness) {
            gfx->drawLine(center_x + start_x[i] +
                              thickness * perpendicular_x[i],
                          center_y + start_y[i] +
                              thickness * perpendicular_y[i],
                          center_x + end_x[i] + thickness * perpendicular_x[i],
                          center_y + end_y[i] + thickness * perpendicular_y[i],
                          M_TEXT);
        }
    }
    gfx->drawCircle(center_x, center_y, 6, M_TEXT);
    gfx->fillCircle(center_x, center_y, 3, bg);
}

static bool settingsButtonHit(int x, int y) {
    return x >= GEAR_X && x < GEAR_X + GEAR_SZ &&
           y >= GEAR_Y && y < GEAR_Y + GEAR_SZ;
}

static void drawWifiStatusIcon(int center_x, int center_y) {
    const uint16_t color = sys::wifi::isConnected() ? 0x07E0 : 0xF800;
    constexpr int outer_x[] = {-8, -5, 0, 5, 8};
    constexpr int outer_y[] = {0, -3, -5, -3, 0};
    for (int i = 0; i < 4; ++i) {
        gfx->drawLine(center_x + outer_x[i], center_y + outer_y[i],
                      center_x + outer_x[i + 1], center_y + outer_y[i + 1],
                      color);
    }

    gfx->drawLine(center_x - 5, center_y + 4, center_x, center_y + 1, color);
    gfx->drawLine(center_x, center_y + 1, center_x + 5, center_y + 4, color);
    gfx->fillCircle(center_x, center_y + 7, 1, color);
}

static void drawStatusBar() {
    gfx->fillRect(0, 0, 480, STATUS_BAR_H, M_BG);
    drawWifiStatusIcon(452, 8);
}

static void drawHeader() {
    gfx->fillRect(0, 0, 480, HEADER_H, 0x1082);
    gfx->drawFastHLine(0, HEADER_H, 480, M_TITLE);

    gfx->setTextColor(M_TITLE);
    gfx->setTextSize(4);
    gfx->setCursor((480 - 10 * 24) / 2, 24);
    gfx->print("COSMOPHONE");

    gfx->setTextColor(M_SUB);
    gfx->setTextSize(2);
    gfx->setCursor((480 - 12 * 12) / 2, 68);
    gfx->print("Game Console");

    drawSettingsButton(false);
    drawStatusBar();
}

static void drawItem(int idx, bool highlighted) {
    const MenuItem &item = ITEMS[idx];
    const int x = itemX(idx);
    const int y = itemY(idx);

    uint16_t bg  = highlighted ? M_BTN_HL : M_BTN;
    gfx->fillRoundRect(x, y, BTN_W, BTN_H, 14, bg);
    gfx->drawRoundRect(x, y, BTN_W, BTN_H, 14, M_BTN_BDR);

    gfx->fillRoundRect(x + 12, y + 16, 48, 48, 8, item.iconColor);

    gfx->setTextColor(M_TEXT);
    gfx->setTextSize(2);
    gfx->setCursor(x + 70, y + 14);
    gfx->print(item.label);

    gfx->setTextColor(M_SUB);
    gfx->setTextSize(1);
    gfx->setCursor(x + 70, y + 45);
    gfx->print(item.subtitle);
}

static void drawMenu() {
    gfx->fillScreen(M_BG);
    drawHeader();
    for (int i = 0; i < N_ITEMS; i++) drawItem(i, false);
    sys::display::flush();
}

static int itemHit(int tx, int ty) {
    for (int i = 0; i < N_ITEMS; i++) {
        const int x = itemX(i);
        const int y = itemY(i);
        if (tx >= x && tx < x + BTN_W && ty >= y && ty < y + BTN_H)
            return i;
    }
    return -1;
}

AppMode showMenu() {
    drawMenu();

    // Ignore any lingering touch from the previous screen
    do {
        delay(10);
    } while (sys::touch::isTouched());

    int hlItem = -1;
    bool hlGear = false;
    bool wifiConnected = sys::wifi::isConnected();

    while (true) {
        const bool wifiConnectedNow = sys::wifi::isConnected();
        if (wifiConnectedNow != wifiConnected) {
            wifiConnected = wifiConnectedNow;
            drawStatusBar();
            sys::display::flush();
        }

        sys::touch::Point t = {0, 0};

        if (sys::touch::getTouch(t)) {
            int item = itemHit(t.x, t.y);
            const bool gear = settingsButtonHit(t.x, t.y);
            if (item != hlItem || gear != hlGear) {
                if (hlItem >= 0) drawItem(hlItem, false);
                if (hlGear) drawSettingsButton(false);
                if (item >= 0) drawItem(item, true);
                if (gear) drawSettingsButton(true);
                hlItem = item;
                hlGear = gear;
                sys::display::flush();
            }
            delay(10);
            continue;
        }

        if (hlItem >= 0 || hlGear) {
            const int selected_item = itemHit(t.x, t.y);
            const bool selected_gear = settingsButtonHit(t.x, t.y);

            if (hlItem >= 0) drawItem(hlItem, false);
            if (hlGear) drawSettingsButton(false);
            hlItem = -1;
            hlGear = false;
            sys::display::flush();

            if (selected_item >= 0) return ITEMS[selected_item].mode;
            if (selected_gear) return AppMode::SETTINGS;
        }

        delay(10);
    }
}

}  // namespace menu
}  // namespace sys
