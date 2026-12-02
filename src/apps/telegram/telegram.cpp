#include "apps/telegram/telegram.h"

#include "system/display.h"
#include "system/fs.h"
#include "system/keyboard.h"
#include "system/touch.h"
#include "system/wifi.h"

#include <Arduino.h>
#include <NetworkClientSecure.h>
#include <UniversalTelegramBot.h>
#include <cstring>
#include <ctime>

namespace apps::telegram {
namespace {

constexpr int TOKEN_BUTTON_X = 20;
constexpr int TOKEN_BUTTON_Y = 108;
constexpr int TOKEN_BUTTON_W = 440;
constexpr int TOKEN_BUTTON_H = 64;
constexpr int CHAT_BUTTON_Y = 186;
constexpr int ACTION_BUTTON_X = 20;
constexpr int SEND_BUTTON_Y = 305;
constexpr int CONFIG_BUTTON_Y = 382;
constexpr int ACTION_BUTTON_W = 440;
constexpr int ACTION_BUTTON_H = 58;
constexpr size_t CREDENTIAL_CAPACITY = 64;
constexpr size_t MESSAGE_CAPACITY = 256;
constexpr size_t STATUS_CAPACITY = 112;
constexpr time_t MIN_VALID_TIME = 1700000000;
constexpr uint32_t CLOCK_SYNC_TIMEOUT_MS = 12000;
constexpr char CREDENTIALS_FILE[] = "telegram_credentials.bin";

constexpr uint16_t BG = 0x0841;
constexpr uint16_t PANEL = 0x2145;
constexpr uint16_t BORDER = 0x4A69;
constexpr uint16_t TEXT = 0xFFFF;
constexpr uint16_t ACCENT = 0x249F;
constexpr uint16_t ACTIVE = 0x07E0;

struct Credentials {
    char bot_token[CREDENTIAL_CAPACITY];
    char chat_id[CREDENTIAL_CAPACITY];
};

bool hit(int x, int y, int rx, int ry, int rw, int rh) {
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

void copyText(char *destination, size_t capacity, const char *source) {
    if (capacity == 0) {
        return;
    }
    const size_t length = strnlen(source, capacity - 1);
    memcpy(destination, source, length);
    destination[length] = '\0';
}

void trim(char *value) {
    size_t start = 0;
    while (value[start] == ' ' || value[start] == '\t') {
        ++start;
    }
    size_t length = strlen(value);
    while (length > start &&
           (value[length - 1] == ' ' || value[length - 1] == '\t')) {
        --length;
    }
    if (start > 0) {
        memmove(value, value + start, length - start);
    }
    value[length - start] = '\0';
}

bool loadCredentials(Credentials &credentials) {
    memset(&credentials, 0, sizeof(credentials));
    if (!sys::fs::is_mounted ||
        !sys::fs::readRelative(CREDENTIALS_FILE, &credentials,
                               sizeof(credentials))) {
        return false;
    }
    credentials.bot_token[sizeof(credentials.bot_token) - 1] = '\0';
    credentials.chat_id[sizeof(credentials.chat_id) - 1] = '\0';
    return true;
}

bool saveCredentials(const Credentials &credentials) {
    return sys::fs::is_mounted &&
           sys::fs::writeRelative(CREDENTIALS_FILE, &credentials,
                                  sizeof(credentials));
}

bool credentialsReady(const Credentials &credentials) {
    return credentials.bot_token[0] != '\0' && credentials.chat_id[0] != '\0';
}

void drawButton(const char *label, int x, int y, int width, int height,
                uint16_t fill = PANEL) {
    gfx->fillRoundRect(x, y, width, height, 8, fill);
    gfx->drawRoundRect(x, y, width, height, 8, BORDER);
    gfx->setTextColor(TEXT);
    gfx->setTextSize(2);
    const int text_x =
        x + (width - static_cast<int>(strlen(label)) * 12) / 2;
    gfx->setCursor(text_x, y + (height - 16) / 2);
    gfx->print(label);
}

void drawInfoRow(const char *label, const char *value, int y) {
    gfx->fillRoundRect(20, y, 440, 64, 8, PANEL);
    gfx->drawRoundRect(20, y, 440, 64, 8, BORDER);
    gfx->setTextColor(ACCENT);
    gfx->setTextSize(1);
    gfx->setCursor(34, y + 13);
    gfx->print(label);
    gfx->setTextColor(TEXT);
    gfx->setCursor(34, y + 38);
    gfx->print(value);
}

void drawMainScreen(const Credentials &credentials, const char *status) {
    gfx->fillScreen(BG);
    sys::display::drawBackButton();

    gfx->setTextColor(ACCENT);
    gfx->setTextSize(2);
    gfx->setCursor(64, 15);
    gfx->print("TELEGRAM BOT");

    gfx->setTextColor(sys::wifi::isConnected() ? ACTIVE : TEXT);
    gfx->setTextSize(1);
    gfx->setCursor(24, 72);
    gfx->print(sys::wifi::isConnected() ? "Wi-Fi connected"
                                        : "Wi-Fi disconnected");

    drawInfoRow("BOT TOKEN",
                credentials.bot_token[0] ? "Configured" : "Not configured",
                TOKEN_BUTTON_Y);
    drawInfoRow("DESTINATION CHAT",
                credentials.chat_id[0] ? "Configured" : "Not configured",
                CHAT_BUTTON_Y);

    gfx->setTextColor(TEXT);
    gfx->setTextSize(1);
    gfx->setCursor(24, 274);
    gfx->print(status);

    drawButton("SEND MESSAGE", ACTION_BUTTON_X, SEND_BUTTON_Y,
               ACTION_BUTTON_W, ACTION_BUTTON_H,
               credentialsReady(credentials) ? ACCENT : PANEL);
    drawButton("CONFIGURE BOT", ACTION_BUTTON_X, CONFIG_BUTTON_Y,
               ACTION_BUTTON_W, ACTION_BUTTON_H);
    sys::display::flush();
}

void drawConfigScreen(const Credentials &credentials, const char *status) {
    gfx->fillScreen(BG);
    sys::display::drawBackButton();

    gfx->setTextColor(ACCENT);
    gfx->setTextSize(2);
    gfx->setCursor(64, 15);
    gfx->print("BOT SETUP");

    drawButton(credentials.bot_token[0] ? "BOT TOKEN: SET" : "SET BOT TOKEN",
               TOKEN_BUTTON_X, TOKEN_BUTTON_Y, TOKEN_BUTTON_W, TOKEN_BUTTON_H);
    drawButton(credentials.chat_id[0] ? "CHAT ID: SET" : "SET CHAT ID",
               TOKEN_BUTTON_X, CHAT_BUTTON_Y, TOKEN_BUTTON_W, TOKEN_BUTTON_H);

    gfx->setTextColor(TEXT);
    gfx->setTextSize(1);
    gfx->setCursor(24, 292);
    gfx->print(status);

    drawButton("SAVE", ACTION_BUTTON_X, CONFIG_BUTTON_Y,
               ACTION_BUTTON_W, ACTION_BUTTON_H, ACTIVE);
    sys::display::flush();
}

void editCredential(char *credential, const char *title, bool mask,
                    char *status, size_t status_capacity) {
    char edited[CREDENTIAL_CAPACITY] = {};
    copyText(edited, sizeof(edited), credential);
    if (!sys::keyboard::input(title, edited, sizeof(edited), mask)) {
        copyText(status, status_capacity, "Edit canceled.");
        return;
    }
    trim(edited);
    copyText(credential, CREDENTIAL_CAPACITY, edited);
    copyText(status, status_capacity, "Edited. Tap SAVE to store on device.");
}

bool configureBot(Credentials &saved, char *status, size_t status_capacity) {
    Credentials candidate = saved;
    while (true) {
        drawConfigScreen(candidate, status);

        sys::touch::Point point = {0, 0};
        if (!sys::touch::getTouch(point)) {
            delay(10);
            continue;
        }
        while (sys::touch::isTouched()) {
            delay(10);
        }

        if (sys::display::backButtonTapped(point.x, point.y)) {
            copyText(status, status_capacity, "Setup canceled.");
            return false;
        }
        if (hit(point.x, point.y, TOKEN_BUTTON_X, TOKEN_BUTTON_Y,
                TOKEN_BUTTON_W, TOKEN_BUTTON_H)) {
            editCredential(candidate.bot_token, "TELEGRAM BOT TOKEN", true,
                           status, status_capacity);
            continue;
        }
        if (hit(point.x, point.y, TOKEN_BUTTON_X, CHAT_BUTTON_Y,
                TOKEN_BUTTON_W, TOKEN_BUTTON_H)) {
            editCredential(candidate.chat_id, "TELEGRAM CHAT ID", false,
                           status, status_capacity);
            continue;
        }
        if (!hit(point.x, point.y, ACTION_BUTTON_X, CONFIG_BUTTON_Y,
                 ACTION_BUTTON_W, ACTION_BUTTON_H)) {
            continue;
        }

        if (!sys::fs::is_mounted) {
            copyText(status, status_capacity,
                     "Storage unavailable; credentials were not saved.");
            continue;
        }
        if (saveCredentials(candidate)) {
            saved = candidate;
            copyText(status, status_capacity, "Credentials saved on device.");
            return true;
        }
        copyText(status, status_capacity,
                 "Could not save credentials to LittleFS.");
    }
}

bool waitForClock(char *status, size_t status_capacity) {
    if (time(nullptr) >= MIN_VALID_TIME) {
        return true;
    }

    copyText(status, status_capacity, "Waiting for network time sync...");
    sys::wifi::startTimeSync();
    const uint32_t started_at = millis();
    while (static_cast<uint32_t>(millis() - started_at) <
           CLOCK_SYNC_TIMEOUT_MS) {
        if (!sys::wifi::isConnected()) {
            copyText(status, status_capacity, "Wi-Fi disconnected.");
            return false;
        }
        if (time(nullptr) >= MIN_VALID_TIME) {
            return true;
        }
        delay(200);
    }

    copyText(status, status_capacity,
             "Clock not synchronized; check Wi-Fi and NTP.");
    return false;
}

bool sendMessage(const Credentials &credentials, const char *message,
                 char *status, size_t status_capacity) {
    if (!sys::wifi::isConnected()) {
        copyText(status, status_capacity,
                 "Connect Wi-Fi in Settings before sending.");
        return false;
    }
    if (!credentialsReady(credentials)) {
        copyText(status, status_capacity,
                 "Configure a bot token and chat ID first.");
        return false;
    }
    if (!waitForClock(status, status_capacity)) {
        return false;
    }

    NetworkClientSecure client;
    client.useBuiltinCACertBundle();
    UniversalTelegramBot bot(String(credentials.bot_token), client);
    bot.maxMessageLength = 4096;
    bot.waitForResponse = 7000;

    if (!bot.sendMessage(String(credentials.chat_id), String(message))) {
        copyText(status, status_capacity,
                 "Telegram send failed. Check bot token, chat ID, and Wi-Fi.");
        return false;
    }

    copyText(status, status_capacity, "Telegram message sent.");
    return true;
}

}  // namespace

void run() {
    Credentials credentials = {};
    loadCredentials(credentials);
    char status[STATUS_CAPACITY] = {};
    copyText(status, sizeof(status),
             sys::fs::is_mounted ? "Ready to send a bot message."
                                 : "LittleFS is unavailable.");

    while (true) {
        drawMainScreen(credentials, status);
        sys::touch::Point point = {0, 0};
        if (!sys::touch::getTouch(point)) {
            delay(10);
            continue;
        }
        while (sys::touch::isTouched()) {
            delay(10);
        }

        if (sys::display::backButtonTapped(point.x, point.y)) {
            return;
        }
        if (hit(point.x, point.y, ACTION_BUTTON_X, CONFIG_BUTTON_Y,
                ACTION_BUTTON_W, ACTION_BUTTON_H)) {
            configureBot(credentials, status, sizeof(status));
            continue;
        }
        if (!hit(point.x, point.y, ACTION_BUTTON_X, SEND_BUTTON_Y,
                 ACTION_BUTTON_W, ACTION_BUTTON_H)) {
            continue;
        }

        char message[MESSAGE_CAPACITY] = {};
        if (!sys::keyboard::input("TELEGRAM MESSAGE", message,
                                 sizeof(message))) {
            copyText(status, sizeof(status), "Message entry canceled.");
            continue;
        }
        if (message[0] == '\0') {
            copyText(status, sizeof(status), "Enter a message before sending.");
            continue;
        }

        copyText(status, sizeof(status), "Sending securely to Telegram...");
        drawMainScreen(credentials, status);
        sendMessage(credentials, message, status, sizeof(status));
    }
}

}  // namespace apps::telegram
