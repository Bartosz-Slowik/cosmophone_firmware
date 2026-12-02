#include "apps/settings/settings.h"

#include "system/display.h"
#include "system/keyboard.h"
#include "system/touch.h"
#include "system/userconfig.h"
#include "system/wifi.h"

#include <Arduino.h>
#include <WiFi.h>
#include <cstring>

namespace apps::settings {
namespace {

constexpr int DISPLAY_WIDTH = 480;
constexpr int BACK_X = 12;
constexpr int BACK_Y = 10;
constexpr int BACK_W = 62;
constexpr int BACK_H = 42;
constexpr int REFRESH_X = 374;
constexpr int REFRESH_Y = 10;
constexpr int REFRESH_W = 94;
constexpr int REFRESH_H = 42;
constexpr int NETWORK_X = 18;
constexpr int NETWORK_Y = 108;
constexpr int NETWORK_W = DISPLAY_WIDTH - 2 * NETWORK_X;
constexpr int NETWORK_H = 50;
constexpr int NETWORK_STEP = 56;
constexpr size_t NETWORKS_PER_PAGE = 5;
constexpr int FOOTER_Y = 410;
constexpr int FOOTER_H = 48;
constexpr int PREVIOUS_X = 14;
constexpr int PREVIOUS_W = 68;
constexpr int OTHER_X = 92;
constexpr int OTHER_W = 166;
constexpr int NEXT_X = 398;
constexpr int NEXT_W = 68;

constexpr uint16_t BG = 0x0841;
constexpr uint16_t PANEL = 0x2145;
constexpr uint16_t BORDER = 0x4A69;
constexpr uint16_t TEXT = 0xFFFF;
constexpr uint16_t ACCENT = 0x07FF;
constexpr uint16_t ACTIVE = 0x07E0;
constexpr uint16_t BUTTON_DISABLED = 0x18E3;

size_t boundedLength(const char *value, size_t capacity) {
    size_t length = 0;
    while (length < capacity && value[length] != '\0') {
        ++length;
    }
    return length;
}

void copyText(char *destination, size_t capacity, const char *source) {
    memset(destination, 0, capacity);
    const size_t length = boundedLength(source, capacity - 1);
    memcpy(destination, source, length);
}

bool hit(int x, int y, int rx, int ry, int rw, int rh) {
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

void drawButton(const char *label, int x, int y, int width, int height,
                bool enabled = true) {
    const uint16_t background = enabled ? PANEL : BUTTON_DISABLED;
    gfx->fillRoundRect(x, y, width, height, 7, background);
    gfx->drawRoundRect(x, y, width, height, 7, BORDER);
    gfx->setTextColor(enabled ? TEXT : BORDER);
    gfx->setTextSize(1);
    const int text_x =
        x + (width - static_cast<int>(strlen(label)) * 6) / 2;
    gfx->setCursor(text_x, y + (height - 8) / 2);
    gfx->print(label);
}

void drawNetwork(const sys::wifi::AccessPoint &network, size_t index,
                 const sys::userconfig::UserConfig &config) {
    const int y = NETWORK_Y + static_cast<int>(index) * NETWORK_STEP;
    const bool saved = strcmp(config.wifi_ssid, network.ssid) == 0;
    gfx->fillRoundRect(NETWORK_X, y, NETWORK_W, NETWORK_H, 8, PANEL);
    gfx->drawRoundRect(NETWORK_X, y, NETWORK_W, NETWORK_H, 8,
                       saved ? ACCENT : BORDER);

    gfx->setTextColor(TEXT);
    gfx->setTextSize(1);
    gfx->setCursor(NETWORK_X + 12, y + 12);
    gfx->print(network.ssid);

    gfx->setTextColor(ACCENT);
    gfx->setCursor(NETWORK_X + 12, y + 32);
    if (network.name_too_long) {
        gfx->print("Name too long to save");
    } else {
        gfx->print(network.secured ? "Password required" : "Open network");
    }
    if (saved) {
        gfx->setCursor(NETWORK_X + 330, y + 32);
        gfx->print("SAVED");
    }

    gfx->setTextColor(TEXT);
    gfx->setCursor(NETWORK_X + NETWORK_W - 92, y + 12);
    gfx->print(network.rssi);
    gfx->print(" dBm");
}

void drawScreen(const char *feedback, bool scanning,
                const sys::wifi::AccessPoint *networks, size_t network_count,
                size_t page) {
    const sys::userconfig::UserConfig &config = sys::userconfig::userConfig();
    const size_t page_count =
        network_count == 0
            ? 1
            : (network_count + NETWORKS_PER_PAGE - 1) / NETWORKS_PER_PAGE;
    gfx->fillScreen(BG);

    drawButton("BACK", BACK_X, BACK_Y, BACK_W, BACK_H);
    gfx->setTextColor(ACCENT);
    gfx->setTextSize(2);
    gfx->setCursor(96, 22);
    gfx->print("WI-FI NETWORKS");
    drawButton(scanning ? "WAIT" : "SCAN", REFRESH_X, REFRESH_Y,
               REFRESH_W, REFRESH_H, !scanning);

    gfx->setTextColor(TEXT);
    gfx->setTextSize(1);
    gfx->setCursor(22, 68);
    if (sys::wifi::isConnected()) {
        gfx->print("Connected to ");
        gfx->print(WiFi.SSID());
    } else {
        gfx->print("Not connected");
    }

    gfx->setTextColor(ACCENT);
    gfx->setCursor(22, 88);
    gfx->print(feedback);

    const size_t first_network = page * NETWORKS_PER_PAGE;
    const size_t end_network =
        first_network + NETWORKS_PER_PAGE < network_count
            ? first_network + NETWORKS_PER_PAGE
            : network_count;
    for (size_t i = first_network; i < end_network; ++i) {
        drawNetwork(networks[i], i - first_network, config);
    }

    if (!scanning && network_count == 0) {
        gfx->setTextColor(TEXT);
        gfx->setCursor(22, NETWORK_Y + 18);
        gfx->print("No networks found. Try scanning again.");
    }

    drawButton("PREV", PREVIOUS_X, FOOTER_Y, PREVIOUS_W, FOOTER_H,
               page > 0);
    drawButton("OTHER", OTHER_X, FOOTER_Y, OTHER_W, FOOTER_H);
    gfx->setTextColor(TEXT);
    gfx->setTextSize(1);
    gfx->setCursor(292, FOOTER_Y + 21);
    gfx->print(page + 1);
    gfx->print(" / ");
    gfx->print(page_count);
    drawButton("NEXT", NEXT_X, FOOTER_Y, NEXT_W, FOOTER_H,
               page + 1 < page_count);
    sys::display::flush();
}

void connectToNetwork(const char *ssid, bool secured, bool name_too_long,
                      const char *&feedback, bool scanning,
                      const sys::wifi::AccessPoint *networks,
                      size_t network_count, size_t page) {
    if (name_too_long) {
        feedback = "This network name is too long to save on this device.";
        return;
    }

    sys::userconfig::UserConfig &config = sys::userconfig::userConfig();
    char password[sizeof(config.wifi_pass)] = {};
    if (secured) {
        if (strcmp(config.wifi_ssid, ssid) == 0) {
            copyText(password, sizeof(password), config.wifi_pass);
        }
        if (!sys::keyboard::input("WI-FI PASSWORD", password,
                                  sizeof(password), false)) {
            feedback = "Password entry canceled.";
            return;
        }
    }

    feedback = "Connecting...";
    drawScreen(feedback, scanning, networks, network_count, page);
    if (!sys::wifi::connect(ssid, password, 20000)) {
        feedback = "Connection failed. Check the password and try again.";
        return;
    }

    copyText(config.wifi_ssid, sizeof(config.wifi_ssid), ssid);
    copyText(config.wifi_pass, sizeof(config.wifi_pass), password);
    feedback = sys::userconfig::save()
                   ? "Connected. Network saved for next boot."
                   : "Connected, but saving settings failed.";
}

}  // namespace

void run() {
    sys::wifi::AccessPoint networks[sys::wifi::MAX_SCAN_NETWORKS] = {};
    size_t network_count = 0;
    size_t page = 0;
    bool scanning = sys::wifi::startScan();
    const char *feedback =
        scanning ? "Scanning nearby networks..." : "Scan failed. Tap SCAN to retry.";
    drawScreen(feedback, scanning, networks, network_count, page);

    while (true) {
        if (scanning) {
            const sys::wifi::ScanStatus status =
                sys::wifi::pollScan(networks, sys::wifi::MAX_SCAN_NETWORKS,
                                    network_count);
            if (status == sys::wifi::ScanStatus::COMPLETE) {
                scanning = false;
                feedback = network_count == 0
                               ? "No networks found. Tap SCAN to retry."
                               : "Tap a network to connect.";
                drawScreen(feedback, scanning, networks, network_count, page);
            } else if (status == sys::wifi::ScanStatus::FAILED) {
                scanning = false;
                feedback = "Scan failed. Tap SCAN to retry.";
                drawScreen(feedback, scanning, networks, network_count, page);
            }
        }

        sys::touch::Point point = {0, 0};
        if (!sys::touch::getTouch(point)) {
            delay(10);
            continue;
        }
        while (sys::touch::isTouched()) {
            delay(10);
        }

        if (hit(point.x, point.y, BACK_X, BACK_Y, BACK_W, BACK_H)) {
            return;
        }
        if (hit(point.x, point.y, REFRESH_X, REFRESH_Y, REFRESH_W,
                REFRESH_H)) {
            if (!scanning) {
                network_count = 0;
                page = 0;
                scanning = sys::wifi::startScan();
                feedback = scanning ? "Scanning nearby networks..."
                                    : "Scan failed. Tap SCAN to retry.";
            }
        } else if (hit(point.x, point.y, OTHER_X, FOOTER_Y, OTHER_W,
                       FOOTER_H)) {
            sys::userconfig::UserConfig &config =
                sys::userconfig::userConfig();
            char ssid[sizeof(config.wifi_ssid)] = {};
            if (sys::keyboard::input("HIDDEN WI-FI NAME", ssid,
                                     sizeof(ssid), false)) {
                if (ssid[0] == '\0') {
                    feedback = "Enter a network name.";
                } else {
                    connectToNetwork(ssid, true, false, feedback, scanning,
                                     networks, network_count, page);
                }
            } else {
                feedback = "Network entry canceled.";
            }
        } else if (hit(point.x, point.y, PREVIOUS_X, FOOTER_Y, PREVIOUS_W,
                       FOOTER_H) &&
                   page > 0) {
            --page;
        } else if (hit(point.x, point.y, NEXT_X, FOOTER_Y, NEXT_W,
                       FOOTER_H) &&
                   (page + 1) * NETWORKS_PER_PAGE < network_count) {
            ++page;
        } else {
            const size_t first_network = page * NETWORKS_PER_PAGE;
            bool selected = false;
            for (size_t i = first_network;
                 i < network_count &&
                 i < first_network + NETWORKS_PER_PAGE;
                 ++i) {
                const size_t row = i - first_network;
                if (hit(point.x, point.y, NETWORK_X,
                        NETWORK_Y + static_cast<int>(row) * NETWORK_STEP,
                        NETWORK_W, NETWORK_H)) {
                    connectToNetwork(networks[i].ssid, networks[i].secured,
                                     networks[i].name_too_long, feedback,
                                     scanning, networks, network_count, page);
                    selected = true;
                    break;
                }
            }
            if (!selected) {
                continue;
            }
        }

        drawScreen(feedback, scanning, networks, network_count, page);
    }
}

}  // namespace apps::settings
