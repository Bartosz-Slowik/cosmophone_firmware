#include "meshtastic.h"

#include "system/chat_view.h"
#include "system/display.h"
#include "system/keyboard.h"
#include "system/text.h"
#include "system/touch.h"

#include <Arduino.h>
#include <algorithm>
#include <cstring>
#include <vector>

namespace apps::meshtastic {

namespace {

constexpr int W = SCREEN_W;

// ---- Radio link: H1 pin 3 = GPIO40 (RX), pin 7 = GPIO1 (TX). Shared with the I2S audio lines. ----
constexpr int UART_RX_PIN = 40;
constexpr int UART_TX_PIN = 1;
constexpr uint32_t UART_BAUD = 38400;
constexpr size_t UART_RX_BUFFER = 2048;
constexpr size_t MAX_LINE = 256;
constexpr size_t MAX_SEND = 200;         // the radio sends a packet per 233 bytes or 250 ms idle
constexpr uint32_t LINE_IDLE_MS = 1000;  // a line without '\n' is complete after this much silence
constexpr size_t MAX_MESSAGES = 100;

// ---- Layout ----
constexpr int HEADER_H = 56;
constexpr int HELP_X = 404, HELP_Y = 8, HELP_W = 64, HELP_H = 40;
constexpr int STATUS_Y = 62;
constexpr int LIST_TOP = 80, LIST_BOTTOM = 414;
constexpr int WRITE_X = 12, WRITE_Y = 422, WRITE_W = W - 24, WRITE_H = 50;
constexpr int SCROLL_MIN = 10;

constexpr uint16_t COL_BG = 0x0841;
constexpr uint16_t COL_HEADER = 0x1082;
constexpr uint16_t COL_ACCENT = 0x07FF;
constexpr uint16_t COL_BTN = 0x18E3;
constexpr uint16_t COL_SEND = 0x0410;
constexpr uint16_t COL_TEXT = 0xFFFF;
constexpr uint16_t COL_SUB = 0x7BEF;
constexpr uint16_t COL_OK = 0x07E0;
constexpr uint16_t COL_WARN = 0xFD20;

struct Message {
    bool mine;
    char from[24];
    char text[MAX_LINE];
};

// The UART stays open after the first visit, so messages that arrive while another app is open
// are kept. Everything here is guarded by `lock`; the receive callback runs in the UART event task.
struct Shared {
    SemaphoreHandle_t lock = nullptr;
    std::vector<Message> messages;
    uint32_t version = 0;
    char line[MAX_LINE];
    size_t lineLen = 0;
    uint32_t lastByteMs = 0;
    uint32_t lastLineMs = 0;  // 0 = nothing received since boot
};
Shared shared;

struct Guard {
    Guard() { xSemaphoreTake(shared.lock, portMAX_DELAY); }
    ~Guard() { xSemaphoreGive(shared.lock); }
};

// Caller holds the lock.
void addMessageLocked(bool mine, const char *from, const char *text) {
    Message m;
    m.mine = mine;
    sys::text::toAscii(from, m.from, sizeof(m.from));
    sys::text::toAscii(text, m.text, sizeof(m.text));
    shared.messages.push_back(m);
    if (shared.messages.size() > MAX_MESSAGES) shared.messages.erase(shared.messages.begin());
    shared.version++;
}

// TEXTMSG prints received messages as "<ShortName>: <text>". Caller holds the lock.
void finishLineLocked() {
    shared.line[shared.lineLen] = 0;
    shared.lineLen = 0;
    if (!shared.line[0]) return;
    shared.lastLineMs = millis();
    const char *sep = strstr(shared.line, ": ");
    if (sep && sep - shared.line > 0 && sep - shared.line < 16) {
        char from[24];
        const size_t n = std::min<size_t>(sep - shared.line, sizeof(from) - 1);
        memcpy(from, shared.line, n);
        from[n] = 0;
        addMessageLocked(false, from, sep + 2);
    } else {
        addMessageLocked(false, "radio", shared.line);
    }
}

void onReceive() {
    Guard g;
    while (Serial1.available() > 0) {
        const int c = Serial1.read();
        if (c < 0) break;
        shared.lastByteMs = millis();
        if (c == '\r') continue;
        if (c == '\n') {
            finishLineLocked();
        } else if (shared.lineLen + 1 < MAX_LINE) {
            shared.line[shared.lineLen++] = (char)c;
        } else {
            finishLineLocked();  // overlong line: show what fits, continue with the rest
            shared.line[shared.lineLen++] = (char)c;
        }
    }
}

void startUart() {
    if (shared.lock) return;
    shared.lock = xSemaphoreCreateMutex();
    Serial1.setRxBufferSize(UART_RX_BUFFER);
    Serial1.begin(UART_BAUD, SERIAL_8N1, UART_RX_PIN, UART_TX_PIN);
    Serial1.onReceive(onReceive);
}

void send(const char *text) {
    // A single write; the radio turns it into one packet after 250 ms of idle line.
    Serial1.write((const uint8_t *)text, strlen(text));
    Serial1.write('\n');
    Guard g;
    addMessageLocked(true, "", text);
}

// =============================================================================================
// UI
// =============================================================================================

bool inRect(int x, int y, int rx, int ry, int rw, int rh) {
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

void drawButton(int x, int y, int w, int h, const char *label, uint16_t bg = COL_BTN) {
    gfx->fillRoundRect(x, y, w, h, 8, bg);
    gfx->drawRoundRect(x, y, w, h, 8, COL_ACCENT);
    gfx->setTextSize(2);
    gfx->setTextColor(COL_TEXT);
    gfx->setCursor(x + (w - (int)strlen(label) * 12) / 2, y + (h - 16) / 2);
    gfx->print(label);
}

// Seconds since the radio last sent a line, or -1 if it never did.
int secondsSinceRadio() {
    Guard g;
    return shared.lastLineMs ? (int)((millis() - shared.lastLineMs) / 1000) : -1;
}

int draw(int scroll) {
    gfx->fillScreen(COL_BG);
    int total;
    {
        Guard g;
        std::vector<sys::chat::Bubble> bubbles;
        bubbles.reserve(shared.messages.size());
        for (const Message &m : shared.messages) {
            bubbles.push_back({m.mine, m.mine ? nullptr : m.from, COL_ACCENT, m.text});
        }
        total = sys::chat::draw(bubbles.data(), bubbles.size(), LIST_TOP, LIST_BOTTOM, scroll);
        if (bubbles.empty()) {
            gfx->setTextSize(2);
            gfx->setTextColor(COL_SUB);
            gfx->setCursor(110, (LIST_TOP + LIST_BOTTOM) / 2 - 8);
            gfx->print("No messages yet");
        }
    }

    gfx->fillRect(0, 0, W, LIST_TOP, COL_BG);
    gfx->fillRect(0, 0, W, HEADER_H, COL_HEADER);
    gfx->drawFastHLine(0, HEADER_H, W, COL_ACCENT);
    sys::display::drawBackButton();
    gfx->setTextColor(COL_ACCENT);
    gfx->setTextSize(3);
    gfx->setCursor(64, 16);
    gfx->print("Meshtastic");
    drawButton(HELP_X, HELP_Y, HELP_W, HELP_H, "?");

    const int since = secondsSinceRadio();
    char status[80];
    if (since < 0) snprintf(status, sizeof(status), "Nothing received yet. Tap ? for wiring and radio setup.");
    else if (since < 120) snprintf(status, sizeof(status), "Radio OK - last message %d s ago", since);
    else snprintf(status, sizeof(status), "Last message %d min ago", since / 60);
    gfx->setTextSize(1);
    gfx->setTextColor(since < 0 ? COL_WARN : COL_OK);
    gfx->setCursor(12, STATUS_Y + 2);
    gfx->print(status);

    gfx->fillRect(0, LIST_BOTTOM + 1, W, SCREEN_H - LIST_BOTTOM - 1, COL_BG);
    drawButton(WRITE_X, WRITE_Y, WRITE_W, WRITE_H, "SEND TO MESH", COL_SEND);
    sys::display::endFrame();
    return total;
}

void showHelp() {
    static const char *const LINES[] = {
        "Wire the radio to header H1:",
        "  H1 pin 1 (GND)        -> radio GND",
        "  H1 pin 3 (GPIO40, RX) -> radio TX",
        "  H1 pin 7 (GPIO1, TX)  -> radio RX",
        "3.3 V logic. Power the radio separately.",
        "",
        "Radio settings (Meshtastic app / CLI):",
        "  serial.enabled = true",
        "  serial.mode    = TEXTMSG",
        "  serial.baud    = 38400",
        "  serial.rxd/txd = pins wired above",
        "  serial.echo    = false",
        "",
        "Messages go to the default channel.",
        "H1 pins 3/7 are shared with audio I2S.",
    };
    gfx->fillScreen(COL_BG);
    gfx->setTextSize(2);
    gfx->setTextColor(COL_ACCENT);
    gfx->setCursor(20, 20);
    gfx->print("Radio setup");
    gfx->setTextSize(1);
    gfx->setTextColor(COL_TEXT);
    int y = 60;
    for (const char *line : LINES) {
        gfx->setCursor(20, y);
        gfx->print(line);
        y += 16;
    }
    drawButton(20, 410, W - 40, 50, "OK");
    sys::display::endFrame();

    sys::touch::Point p;
    while (sys::touch::getTouch(p)) delay(10);
    while (!(sys::touch::getTouch(p) && inRect(p.x, p.y, 20, 410, W - 40, 50))) delay(10);
    while (sys::touch::getTouch(p)) delay(10);
}

}  // namespace

void run() {
    startUart();

    int scroll = 0, total = 0, scrollAtStart = 0;
    uint32_t shownVersion = UINT32_MAX;
    int shownSince = -2;
    sys::touch::Point p, start = {0, 0}, last = {0, 0};
    bool wasDown = false;
    while (sys::touch::getTouch(p)) delay(10);

    while (true) {
        const bool down = sys::touch::getTouch(p);
        if (down) {
            if (!wasDown) {
                start = p;
                scrollAtStart = scroll;
            }
            last = p;
            const int dy = p.y - start.y;
            if (start.y >= LIST_TOP && start.y < LIST_BOTTOM && abs(dy) >= SCROLL_MIN) {
                const int s = std::clamp(scrollAtStart + dy, 0, std::max(0, total - (LIST_BOTTOM - LIST_TOP)));
                if (s != scroll) {
                    scroll = s;
                    total = draw(scroll);
                }
            }
        } else if (wasDown && abs(last.y - start.y) < SCROLL_MIN) {
            if (sys::display::backButtonTapped(last.x, last.y)) return;
            if (inRect(last.x, last.y, HELP_X, HELP_Y, HELP_W, HELP_H)) {
                showHelp();
                shownVersion = UINT32_MAX;
            } else if (inRect(last.x, last.y, WRITE_X, WRITE_Y, WRITE_W, WRITE_H)) {
                static char text[MAX_SEND + 1] = "";  // kept if the keyboard is cancelled
                if (sys::keyboard::edit("Message to mesh", text, sizeof(text)) && text[0]) {
                    send(text);
                    text[0] = 0;
                    scroll = 0;
                }
                shownVersion = UINT32_MAX;
            }
        }
        wasDown = down;

        // A line without '\n' counts as complete once the radio has gone quiet.
        uint32_t version;
        {
            Guard g;
            if (shared.lineLen && millis() - shared.lastByteMs > LINE_IDLE_MS) finishLineLocked();
            version = shared.version;
        }
        const int since = secondsSinceRadio();
        const int sinceBucket = since < 0 ? -1 : since < 120 ? since : 120 + since / 60;
        if (!down && (version != shownVersion || sinceBucket != shownSince)) {
            shownVersion = version;
            shownSince = sinceBucket;
            total = draw(scroll);
        }
        delay(20);
    }
}

}  // namespace apps::meshtastic
