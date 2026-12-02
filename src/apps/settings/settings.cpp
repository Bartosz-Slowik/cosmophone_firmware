#include "settings.h"

#include "system/display.h"
#include "system/keyboard.h"
#include "system/touch.h"
#include "system/wifi.h"

#include <Arduino.h>
#include <cstring>
#include <ctime>

namespace apps::settings {

namespace {

constexpr int W = SCREEN_W;

constexpr int HEADER_H = 56;
constexpr int SCAN_X = 372, SCAN_Y = 8, SCAN_W = 96, SCAN_H = 40;
constexpr int STATUS_Y = 64, STATUS_H = 62;
constexpr int LIST_Y = 136, ROW_H = 50, ROW_GAP = 6, ROWS_PER_PAGE = 5;
constexpr int NAV_Y = 422, NAV_H = 48;
constexpr int PREV_X = 12, PREV_W = 96;
constexpr int HIDDEN_X = 120, HIDDEN_W = 240;
constexpr int NEXT_X = 372, NEXT_W = 96;

constexpr uint16_t COL_BG = 0x0841;
constexpr uint16_t COL_HEADER = 0x1082;
constexpr uint16_t COL_ACCENT = 0x07FF;
constexpr uint16_t COL_ROW = 0x2145;
constexpr uint16_t COL_BTN = 0x18E3;
constexpr uint16_t COL_BORDER = 0x4A69;
constexpr uint16_t COL_TEXT = 0xFFFF;
constexpr uint16_t COL_SUB = 0x7BEF;
constexpr uint16_t COL_OK = 0x07E0;
constexpr uint16_t COL_WARN = 0xFD20;
constexpr uint16_t COL_ERR = 0xF800;

using sys::wifi::Network;
using sys::wifi::State;

struct View {
    Network nets[sys::wifi::MAX_SCAN_RESULTS];
    size_t count = 0;
    int page = 0;
    sys::wifi::Status status;
    bool scanning = false;
    uint32_t generation = UINT32_MAX;
    int minute = -1;
};

bool inRect(int x, int y, int rx, int ry, int rw, int rh) {
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

int pageCount(const View &v) {
    return v.count == 0 ? 1 : (int)((v.count + ROWS_PER_PAGE - 1) / ROWS_PER_PAGE);
}

void printClipped(const char *text, size_t maxChars) {
    if (strlen(text) <= maxChars) {
        gfx->print(text);
        return;
    }
    for (size_t i = 0; i + 3 < maxChars; i++) gfx->write((uint8_t)text[i]);
    gfx->print("...");
}

void drawButton(int x, int y, int w, int h, const char *label, bool enabled = true) {
    gfx->fillRoundRect(x, y, w, h, 8, enabled ? COL_BTN : COL_BG);
    gfx->drawRoundRect(x, y, w, h, 8, enabled ? COL_ACCENT : COL_BORDER);
    gfx->setTextSize(2);
    gfx->setTextColor(enabled ? COL_TEXT : COL_BORDER);
    gfx->setCursor(x + (w - (int)strlen(label) * 12) / 2, y + (h - 16) / 2);
    gfx->print(label);
}

int signalBars(int8_t rssi) {
    if (rssi >= -55) return 4;
    if (rssi >= -65) return 3;
    if (rssi >= -75) return 2;
    return 1;
}

void drawSignal(int x, int y, int bars, uint16_t color) {
    for (int i = 0; i < 4; i++) {
        const int h = 6 + i * 5;
        gfx->fillRect(x + i * 7, y + 21 - h, 5, h, i < bars ? color : COL_BORDER);
    }
}

void drawLock(int x, int y, uint16_t color) {
    gfx->drawRoundRect(x + 3, y, 10, 12, 4, color);
    gfx->fillRect(x, y + 7, 16, 11, color);
}

void drawStatus(const View &v) {
    const sys::wifi::Status &s = v.status;
    uint16_t color = COL_SUB;
    char line1[64], line2[64] = "";
    switch (s.state) {
        case State::CONNECTED:
            color = COL_OK;
            snprintf(line1, sizeof(line1), "Connected: %s", s.ssid);
            snprintf(line2, sizeof(line2), "Signal %d dBm", s.rssi);
            break;
        case State::CONNECTING:
            color = COL_WARN;
            snprintf(line1, sizeof(line1), "Connecting to %s...", s.ssid);
            break;
        case State::FAILED:
            color = COL_ERR;
            snprintf(line1, sizeof(line1), "Couldn't connect to %s", s.ssid);
            snprintf(line2, sizeof(line2), "Check the password and try again");
            break;
        case State::IDLE:
            snprintf(line1, sizeof(line1), "Not connected");
            snprintf(line2, sizeof(line2), "Tap a network to connect");
            break;
    }
    if (s.state == State::CONNECTED) {
        const size_t n = strlen(line2);
        if (sys::wifi::timeValid()) {
            const time_t now = time(nullptr);
            struct tm t;
            localtime_r(&now, &t);
            snprintf(line2 + n, sizeof(line2) - n, "   Time %02d:%02d", t.tm_hour, t.tm_min);
        } else {
            snprintf(line2 + n, sizeof(line2) - n, "   Syncing time...");
        }
    }

    gfx->fillRoundRect(12, STATUS_Y, W - 24, STATUS_H, 10, COL_ROW);
    gfx->drawRoundRect(12, STATUS_Y, W - 24, STATUS_H, 10, color);
    gfx->fillCircle(34, STATUS_Y + STATUS_H / 2, 8, color);
    gfx->setTextSize(2);
    gfx->setTextColor(COL_TEXT);
    gfx->setCursor(54, STATUS_Y + 12);
    printClipped(line1, 33);
    gfx->setTextSize(1);
    gfx->setTextColor(COL_SUB);
    gfx->setCursor(54, STATUS_Y + 40);
    gfx->print(line2);
}

void drawNetworkRow(const View &v, const Network &n, int y) {
    const bool current = v.status.state == State::CONNECTED && strcmp(v.status.ssid, n.ssid) == 0;
    gfx->fillRoundRect(12, y, W - 24, ROW_H, 8, COL_ROW);
    gfx->drawRoundRect(12, y, W - 24, ROW_H, 8, current ? COL_OK : COL_BORDER);

    gfx->setTextSize(2);
    gfx->setTextColor(COL_TEXT);
    gfx->setCursor(26, y + 9);
    printClipped(n.ssid, 24);

    gfx->setTextSize(1);
    gfx->setCursor(26, y + 32);
    if (current) {
        gfx->setTextColor(COL_OK);
        gfx->print("CONNECTED");
    } else if (n.saved) {
        gfx->setTextColor(COL_ACCENT);
        gfx->print("SAVED");
    } else {
        gfx->setTextColor(COL_SUB);
        gfx->print(n.secured ? "Secured" : "Open");
    }

    if (n.secured) drawLock(W - 92, y + 16, COL_SUB);
    drawSignal(W - 62, y + 13, signalBars(n.rssi), current ? COL_OK : COL_TEXT);
}

void draw(const View &v) {
    gfx->fillScreen(COL_BG);
    gfx->fillRect(0, 0, W, HEADER_H, COL_HEADER);
    gfx->drawFastHLine(0, HEADER_H, W, COL_ACCENT);
    sys::display::drawBackButton();
    gfx->setTextColor(COL_ACCENT);
    gfx->setTextSize(3);
    gfx->setCursor(64, 16);
    gfx->print("Wi-Fi");
    drawButton(SCAN_X, SCAN_Y, SCAN_W, SCAN_H, v.scanning ? "..." : "SCAN", !v.scanning);

    drawStatus(v);

    if (v.count == 0) {
        gfx->setTextSize(2);
        gfx->setTextColor(COL_SUB);
        const char *msg = v.scanning ? "Scanning..." : "No networks found";
        gfx->setCursor((W - (int)strlen(msg) * 12) / 2, LIST_Y + 100);
        gfx->print(msg);
    }
    for (int i = 0; i < ROWS_PER_PAGE; i++) {
        const size_t idx = (size_t)v.page * ROWS_PER_PAGE + i;
        if (idx >= v.count) break;
        drawNetworkRow(v, v.nets[idx], LIST_Y + i * (ROW_H + ROW_GAP));
    }

    const int pages = pageCount(v);
    drawButton(PREV_X, NAV_Y, PREV_W, NAV_H, "<", v.page > 0);
    drawButton(HIDDEN_X, NAV_Y, HIDDEN_W, NAV_H, "HIDDEN NETWORK");
    drawButton(NEXT_X, NAV_Y, NEXT_W, NAV_H, ">", v.page < pages - 1);
    sys::display::endFrame();
}

// Refreshes the view from the Wi-Fi manager. Returns true if anything visible changed.
bool refresh(View &v) {
    bool changed = false;
    const sys::wifi::Status s = sys::wifi::status();
    if (s.state != v.status.state || s.rssi != v.status.rssi || strcmp(s.ssid, v.status.ssid) != 0) {
        v.status = s;
        changed = true;
    }
    const bool scanning = sys::wifi::scanInProgress();
    if (scanning != v.scanning) {
        v.scanning = scanning;
        changed = true;
    }
    const uint32_t gen = sys::wifi::scanGeneration();
    if (gen != v.generation) {
        v.generation = gen;
        v.count = sys::wifi::scanResults(v.nets, sys::wifi::MAX_SCAN_RESULTS);
        if (v.page >= pageCount(v)) v.page = pageCount(v) - 1;
        changed = true;
    }
    const time_t now = time(nullptr);
    struct tm t;
    localtime_r(&now, &t);
    if (t.tm_min != v.minute) {
        v.minute = t.tm_min;
        changed = true;
    }
    return changed;
}

sys::touch::Point waitTap() {
    sys::touch::Point p, last;
    while (!sys::touch::getTouch(p)) delay(10);
    last = p;
    while (sys::touch::getTouch(p)) {
        last = p;
        delay(10);
    }
    return last;
}

// Modal dialog with up to three buttons. Returns the index of the tapped button.
int dialog(const char *title, const char *message, const char *const *buttons, int count) {
    constexpr int DX = 30, DY = 140, DW = W - 60, DH = 200, BTN_H = 48;
    gfx->fillRoundRect(DX, DY, DW, DH, 14, COL_ROW);
    gfx->drawRoundRect(DX, DY, DW, DH, 14, COL_ACCENT);
    gfx->setTextSize(2);
    gfx->setTextColor(COL_ACCENT);
    gfx->setCursor(DX + 20, DY + 20);
    printClipped(title, 32);
    gfx->setTextColor(COL_TEXT);
    gfx->setTextSize(1);
    gfx->setCursor(DX + 20, DY + 56);
    gfx->print(message);

    const int bw = (DW - 20 - (count - 1) * 10) / count;
    for (int i = 0; i < count; i++) {
        drawButton(DX + 10 + i * (bw + 10), DY + DH - BTN_H - 14, bw, BTN_H, buttons[i]);
    }
    sys::display::endFrame();

    while (true) {
        const sys::touch::Point p = waitTap();
        for (int i = 0; i < count; i++) {
            if (inRect(p.x, p.y, DX + 10 + i * (bw + 10), DY + DH - BTN_H - 14, bw, BTN_H)) return i;
        }
    }
}

void askPasswordAndConnect(const char *ssid) {
    char pass[sys::wifi::MAX_PASS_LEN + 1] = "";
    sys::wifi::savedPassword(ssid, pass, sizeof(pass));
    char title[64];
    snprintf(title, sizeof(title), "Password: %s", ssid);
    if (sys::keyboard::edit(title, pass, sizeof(pass), {.password = true})) sys::wifi::connect(ssid, pass);
}

void onNetworkTapped(const View &v, const Network &n) {
    const bool current = v.status.state == State::CONNECTED && strcmp(v.status.ssid, n.ssid) == 0;
    if (current) {
        const char *const buttons[] = {"FORGET", "CANCEL"};
        if (dialog(n.ssid, "Forget this network? You'll need the password again.", buttons, 2) == 0) {
            sys::wifi::forget(n.ssid);
        }
    } else if (n.saved) {
        const char *const buttons[] = {"CONNECT", "EDIT", "FORGET"};
        switch (dialog(n.ssid, "Saved network.", buttons, 3)) {
            case 0: {
                char pass[sys::wifi::MAX_PASS_LEN + 1];
                sys::wifi::savedPassword(n.ssid, pass, sizeof(pass));
                sys::wifi::connect(n.ssid, pass);
                break;
            }
            case 1: askPasswordAndConnect(n.ssid); break;
            case 2: sys::wifi::forget(n.ssid); break;
        }
    } else if (n.secured) {
        askPasswordAndConnect(n.ssid);
    } else {
        sys::wifi::connect(n.ssid, "");
    }
}

void addHiddenNetwork() {
    char ssid[sys::wifi::MAX_SSID_LEN + 1] = "";
    if (!sys::keyboard::edit("Network name (SSID)", ssid, sizeof(ssid)) || !ssid[0]) return;
    char pass[sys::wifi::MAX_PASS_LEN + 1] = "";
    // An empty password connects to an open network.
    if (!sys::keyboard::edit("Password (empty if open)", pass, sizeof(pass), {.password = true})) return;
    sys::wifi::connect(ssid, pass);
}

}  // namespace

void run() {
    View v;
    sys::wifi::requestScan();
    refresh(v);
    draw(v);

    sys::touch::Point p, last;
    bool wasDown = false;
    while (true) {
        const bool down = sys::touch::getTouch(p);
        if (down) last = p;

        if (!down && wasDown) {
            const int x = last.x, y = last.y;
            bool redraw = true;
            if (sys::display::backButtonTapped(x, y)) return;
            if (inRect(x, y, SCAN_X, SCAN_Y, SCAN_W, SCAN_H)) {
                sys::wifi::requestScan();
            } else if (inRect(x, y, PREV_X, NAV_Y, PREV_W, NAV_H) && v.page > 0) {
                v.page--;
            } else if (inRect(x, y, NEXT_X, NAV_Y, NEXT_W, NAV_H) && v.page < pageCount(v) - 1) {
                v.page++;
            } else if (inRect(x, y, HIDDEN_X, NAV_Y, HIDDEN_W, NAV_H)) {
                addHiddenNetwork();
            } else if (y >= LIST_Y && y < LIST_Y + ROWS_PER_PAGE * (ROW_H + ROW_GAP)) {
                const int row = (y - LIST_Y) / (ROW_H + ROW_GAP);
                const size_t idx = (size_t)v.page * ROWS_PER_PAGE + row;
                if (idx < v.count && (y - LIST_Y) % (ROW_H + ROW_GAP) < ROW_H) {
                    const Network n = v.nets[idx];
                    onNetworkTapped(v, n);
                }
            } else {
                redraw = false;
            }
            refresh(v);
            if (redraw) draw(v);
        } else if (!down && refresh(v)) {
            draw(v);
        }
        wasDown = down;
        delay(20);
    }
}

}  // namespace apps::settings
