#include "apps/meshtastic/meshtastic.h"

#include "system/display.h"
#include "system/keyboard.h"
#include "system/touch.h"

#include <Arduino.h>
#include <cstring>

namespace apps::meshtastic {
namespace {

constexpr int DISPLAY_WIDTH = 480;
constexpr int SEND_X = 318;
constexpr int SEND_Y = 420;
constexpr int SEND_W = 150;
constexpr int SEND_H = 48;
constexpr int MESSAGE_X = 12;
constexpr int MESSAGE_Y = 102;
constexpr int MESSAGE_W = DISPLAY_WIDTH - 2 * MESSAGE_X;
constexpr int MESSAGE_H = 42;
constexpr int MESSAGE_GAP = 5;
constexpr size_t MAX_MESSAGES = 6;
constexpr size_t MESSAGE_CAPACITY = 120;
constexpr size_t INPUT_CAPACITY = 64;
constexpr size_t RX_LINE_CAPACITY = 256;
constexpr int UART_RX_PIN = 40;
constexpr int UART_TX_PIN = 1;
constexpr uint32_t UART_BAUD = 38400;

constexpr uint16_t BG = 0x0841;
constexpr uint16_t PANEL = 0x2145;
constexpr uint16_t BORDER = 0x07FF;
constexpr uint16_t TEXT = 0xFFFF;
constexpr uint16_t ACCENT = 0x07E0;

struct Message {
    char text[MESSAGE_CAPACITY];
    bool outgoing;
};

struct ChatState {
    Message messages[MAX_MESSAGES] = {};
    size_t message_count = 0;
    char rx_line[RX_LINE_CAPACITY] = {};
    size_t rx_length = 0;
    bool rx_overflow = false;
};

bool hit(int x, int y, int rx, int ry, int rw, int rh) {
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

void appendMessage(ChatState &state, const char *text, bool outgoing) {
    if (text == nullptr || text[0] == '\0') {
        return;
    }

    if (state.message_count == MAX_MESSAGES) {
        memmove(&state.messages[0], &state.messages[1],
                sizeof(state.messages[0]) * (MAX_MESSAGES - 1));
        --state.message_count;
    }

    Message &message = state.messages[state.message_count++];
    size_t length = strlen(text);
    if (length >= sizeof(message.text)) {
        length = sizeof(message.text) - 1;
    }
    memcpy(message.text, text, length);
    message.text[length] = '\0';
    message.outgoing = outgoing;
}

bool readMessages(ChatState &state, const char *&status) {
    bool changed = false;
    while (Serial1.available() > 0) {
        const int value = Serial1.read();
        if (value < 0) {
            break;
        }

        const char character = static_cast<char>(value);
        if (character == '\r') {
            continue;
        }
        if (character == '\n') {
            if (state.rx_overflow) {
                appendMessage(state, "Incoming message too long", false);
                status = "Received an oversized serial message.";
                changed = true;
            } else if (state.rx_length > 0) {
                state.rx_line[state.rx_length] = '\0';
                appendMessage(state, state.rx_line, false);
                status = "Received a Meshtastic text message.";
                changed = true;
            }
            state.rx_length = 0;
            state.rx_overflow = false;
            continue;
        }

        if (state.rx_length + 1 < sizeof(state.rx_line)) {
            state.rx_line[state.rx_length++] = character;
        } else {
            state.rx_overflow = true;
        }
    }
    return changed;
}

void drawButton(const char *label, int x, int y, int width, int height) {
    gfx->fillRoundRect(x, y, width, height, 8, PANEL);
    gfx->drawRoundRect(x, y, width, height, 8, BORDER);
    gfx->setTextColor(TEXT);
    gfx->setTextSize(2);
    const int text_x =
        x + (width - static_cast<int>(strlen(label)) * 12) / 2;
    gfx->setCursor(text_x, y + 15);
    gfx->print(label);
}

void drawMessage(const Message &message, size_t index) {
    const int y = MESSAGE_Y + static_cast<int>(index) *
                                  (MESSAGE_H + MESSAGE_GAP);
    const uint16_t border = message.outgoing ? ACCENT : BORDER;
    gfx->fillRoundRect(MESSAGE_X, y, MESSAGE_W, MESSAGE_H, 7, PANEL);
    gfx->drawRoundRect(MESSAGE_X, y, MESSAGE_W, MESSAGE_H, 7, border);
    gfx->setTextColor(TEXT);
    gfx->setTextSize(1);
    gfx->setCursor(MESSAGE_X + 10, y + 17);
    for (const char *character = message.text;
         *character != '\0' && gfx->getCursorX() + 6 < MESSAGE_X + MESSAGE_W - 8;
         ++character) {
        gfx->write(static_cast<uint8_t>(*character));
    }
}

void drawScreen(const ChatState &state, const char *status) {
    gfx->fillScreen(BG);
    sys::display::drawBackButton();

    gfx->setTextColor(ACCENT);
    gfx->setTextSize(2);
    gfx->setCursor(64, 15);
    gfx->print("MESHTASTIC");

    gfx->setTextColor(TEXT);
    gfx->setTextSize(1);
    gfx->setCursor(16, 62);
    gfx->print(status);

    if (state.message_count == 0) {
        gfx->setTextColor(TEXT);
        gfx->setCursor(24, MESSAGE_Y + 18);
        gfx->print("Waiting for Meshtastic text...");
    } else {
        for (size_t i = 0; i < state.message_count; ++i) {
            drawMessage(state.messages[i], i);
        }
    }

    drawButton("SEND", SEND_X, SEND_Y, SEND_W, SEND_H);
    sys::display::flush();
}

class SerialSession {
public:
    SerialSession() {
        Serial1.begin(UART_BAUD, SERIAL_8N1, UART_RX_PIN, UART_TX_PIN);
    }

    ~SerialSession() {
        Serial1.end();
    }
};

}  // namespace

void run() {
    SerialSession serial_session;
    ChatState state = {};
    const char *status = "UART1 38400 baud; radio must use TEXTMSG mode.";
    drawScreen(state, status);

    while (true) {
        if (readMessages(state, status)) {
            drawScreen(state, status);
        }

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
        if (!hit(point.x, point.y, SEND_X, SEND_Y, SEND_W, SEND_H)) {
            continue;
        }

        char outgoing[INPUT_CAPACITY] = {};
        if (!sys::keyboard::input("MESHTASTIC MESSAGE", outgoing,
                                 sizeof(outgoing))) {
            status = "Message entry canceled.";
        } else if (outgoing[0] == '\0') {
            status = "Enter a message before sending.";
        } else {
            const size_t length = strlen(outgoing);
            if (Serial1.write(
                    reinterpret_cast<const uint8_t *>(outgoing), length) !=
                length) {
                status = "UART write failed.";
            } else {
                char displayed[MESSAGE_CAPACITY] = {};
                snprintf(displayed, sizeof(displayed), "You: %s", outgoing);
                appendMessage(state, displayed, true);
                status = "Queued for the Meshtastic node.";
            }
        }
        drawScreen(state, status);
    }
}

}  // namespace apps::meshtastic
