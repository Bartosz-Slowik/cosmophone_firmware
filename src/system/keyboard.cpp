#include "system/keyboard.h"

#include "system/display.h"
#include "system/touch.h"

#include <Arduino.h>
#include <ctype.h>
#include <string.h>

namespace sys::keyboard {
namespace {

constexpr int DISPLAY_WIDTH = 480;
constexpr int DISPLAY_HEIGHT = 480;
constexpr size_t MAX_INPUT_CAPACITY = 256;
constexpr int PANEL_TOP = 220;
constexpr int VALUE_Y = 244;
constexpr int VALUE_H = 34;
constexpr int KEY_W = 42;
constexpr int KEY_H = 35;
constexpr int KEY_GAP = 4;
constexpr int KEY_START_Y = 284;
constexpr int ROW_STEP = 38;
constexpr int ACTION_Y = 440;
constexpr int ACTION_H = 36;

constexpr uint16_t BG = 0x0841;
constexpr uint16_t PANEL = 0x2145;
constexpr uint16_t BORDER = 0x4A69;
constexpr uint16_t TEXT = 0xFFFF;
constexpr uint16_t ACTIVE = 0x07E0;
constexpr uint16_t PRESSED = 0xFD20;

enum class Action {
    NONE,
    SHIFT,
    SYMBOLS,
    SPACE,
    DELETE,
    CANCEL,
    ACCEPT,
};

struct ActionKey {
    const char *label;
    int x;
    int width;
    Action action;
};

constexpr ActionKey ACTION_KEYS[] = {
    {"SHIFT", 8, 56, Action::SHIFT},
    {"?123", 68, 56, Action::SYMBOLS},
    {"SPACE", 128, 140, Action::SPACE},
    {"DEL", 272, 50, Action::DELETE},
    {"CANCEL", 326, 70, Action::CANCEL},
    {"OK", 400, 72, Action::ACCEPT},
};

const char *characterRow(int row, bool symbols) {
    static const char *const LETTER_ROWS[] = {
        "1234567890",
        "qwertyuiop",
        "asdfghjkl",
        "zxcvbnm,.-",
    };
    static const char *const SYMBOL_ROWS[] = {
        "1234567890",
        "!@#$%^&*()",
        "[]{}<>+=?",
        ";:'\",./\\_~",
    };
    return symbols ? SYMBOL_ROWS[row] : LETTER_ROWS[row];
}

size_t stringLength(const char *value, size_t capacity) {
    size_t length = 0;
    while (length < capacity && value[length] != '\0') {
        ++length;
    }
    return length;
}

bool characterCellAt(int x, int y, bool symbols, bool uppercase,
                     int &row_index, int &column, char &value) {
    constexpr int ROW_COUNT = 4;
    if (y < KEY_START_Y || y >= KEY_START_Y + ROW_COUNT * ROW_STEP) {
        return false;
    }

    row_index = (y - KEY_START_Y) / ROW_STEP;
    const int row_y = KEY_START_Y + row_index * ROW_STEP;
    if (y >= row_y + KEY_H) {
        return false;
    }

    const char *row = characterRow(row_index, symbols);
    const int count = static_cast<int>(strlen(row));
    const int total_width = count * KEY_W + (count - 1) * KEY_GAP;
    const int start_x = (DISPLAY_WIDTH - total_width) / 2;
    if (x < start_x) {
        return false;
    }

    const int offset = x - start_x;
    const int stride = KEY_W + KEY_GAP;
    column = offset / stride;
    if (column >= count || offset % stride >= KEY_W) {
        return false;
    }

    value = row[column];
    if (uppercase && !symbols && isalpha(static_cast<unsigned char>(value))) {
        value = static_cast<char>(toupper(static_cast<unsigned char>(value)));
    }
    return true;
}

Action findAction(int x, int y) {
    if (y < ACTION_Y || y >= ACTION_Y + ACTION_H) {
        return Action::NONE;
    }
    for (const ActionKey &key : ACTION_KEYS) {
        if (x >= key.x && x < key.x + key.width) {
            return key.action;
        }
    }
    return Action::NONE;
}

void drawCharacterKey(int x, int y, char value, bool pressed) {
    const uint16_t background = pressed ? PRESSED : PANEL;
    gfx->fillRoundRect(x, y, KEY_W, KEY_H, 5, background);
    gfx->drawRoundRect(x, y, KEY_W, KEY_H, 5, BORDER);
    gfx->setTextColor(pressed ? BG : TEXT);
    gfx->setTextSize(2);
    gfx->setCursor(x + (KEY_W - 12) / 2, y + 9);
    gfx->write(static_cast<uint8_t>(value));
}

void drawActionKey(const ActionKey &key, bool active, bool pressed) {
    const uint16_t background = pressed ? PRESSED : (active ? ACTIVE : PANEL);
    gfx->fillRoundRect(key.x, ACTION_Y, key.width, ACTION_H, 6, background);
    gfx->drawRoundRect(key.x, ACTION_Y, key.width, ACTION_H, 6, BORDER);
    gfx->setTextColor(pressed ? BG : TEXT);
    gfx->setTextSize(1);
    const int text_x =
        key.x + (key.width - static_cast<int>(strlen(key.label)) * 6) / 2;
    gfx->setCursor(text_x, ACTION_Y + 14);
    gfx->print(key.label);
}

void drawKeyboard(const char *title, const char *value, size_t capacity,
                  bool mask, bool uppercase, bool symbols,
                  int pressed_x = -1, int pressed_y = -1) {
    gfx->fillRect(0, PANEL_TOP, DISPLAY_WIDTH,
                  DISPLAY_HEIGHT - PANEL_TOP, BG);
    gfx->drawFastHLine(0, PANEL_TOP, DISPLAY_WIDTH, BORDER);

    gfx->setTextColor(ACTIVE);
    gfx->setTextSize(1);
    gfx->setCursor(14, PANEL_TOP + 7);
    gfx->print(title);

    gfx->fillRoundRect(14, VALUE_Y, DISPLAY_WIDTH - 28, VALUE_H, 6, PANEL);
    gfx->drawRoundRect(14, VALUE_Y, DISPLAY_WIDTH - 28, VALUE_H, 6, BORDER);
    gfx->setTextColor(TEXT);
    gfx->setTextSize(1);
    gfx->setCursor(24, VALUE_Y + 13);

    const size_t length = stringLength(value, capacity);
    constexpr size_t visible_characters = (DISPLAY_WIDTH - 48) / 6;
    const size_t first_visible =
        length > visible_characters
            ? length - visible_characters + 3
            : 0;
    if (first_visible > 0) {
        gfx->print("...");
    }
    for (size_t i = first_visible; i < length; ++i) {
        gfx->write(static_cast<uint8_t>(mask ? '*' : value[i]));
    }

    int pressed_row = -1;
    int pressed_column = -1;
    char pressed_character = '\0';
    const bool character_pressed =
        characterCellAt(pressed_x, pressed_y, symbols, uppercase,
                        pressed_row, pressed_column, pressed_character);
    for (int row = 0; row < 4; ++row) {
        const char *characters = characterRow(row, symbols);
        const int count = static_cast<int>(strlen(characters));
        const int total_width = count * KEY_W + (count - 1) * KEY_GAP;
        const int start_x = (DISPLAY_WIDTH - total_width) / 2;
        const int y = KEY_START_Y + row * ROW_STEP;
        for (int column = 0; column < count; ++column) {
            char character = characters[column];
            if (uppercase && !symbols &&
                isalpha(static_cast<unsigned char>(character))) {
                character =
                    static_cast<char>(toupper(static_cast<unsigned char>(character)));
            }
            drawCharacterKey(start_x + column * (KEY_W + KEY_GAP), y,
                             character,
                             character_pressed && pressed_row == row &&
                                 pressed_column == column);
        }
    }

    const Action pressed_action = findAction(pressed_x, pressed_y);
    for (const ActionKey &key : ACTION_KEYS) {
        const bool active = (key.action == Action::SHIFT && uppercase) ||
                            (key.action == Action::SYMBOLS && symbols);
        drawActionKey(key, active, key.action == pressed_action);
    }

    sys::display::flush();
}

}  // namespace

bool input(const char *title, char *value, size_t capacity, bool mask) {
    if (title == nullptr || value == nullptr || capacity < 2 ||
        capacity > MAX_INPUT_CAPACITY) {
        Serial0.println(
            "[error] Keyboard requires a value buffer of 2-256 bytes");
        return false;
    }
    value[capacity - 1] = '\0';

    while (sys::touch::isTouched()) {
        delay(10);
    }

    bool uppercase = false;
    bool symbols = false;

    while (true) {
        drawKeyboard(title, value, capacity, mask, uppercase, symbols);

        sys::touch::Point point = {0, 0};
        while (!sys::touch::getTouch(point)) {
            delay(10);
        }

        int pressed_x = point.x;
        int pressed_y = point.y;
        drawKeyboard(title, value, capacity, mask, uppercase, symbols,
                     pressed_x, pressed_y);

        while (true) {
            sys::touch::Point current = {0, 0};
            if (!sys::touch::getTouch(current)) {
                break;
            }
            if (current.x != pressed_x || current.y != pressed_y) {
                pressed_x = current.x;
                pressed_y = current.y;
                drawKeyboard(title, value, capacity, mask, uppercase, symbols,
                             pressed_x, pressed_y);
            }
            delay(10);
        }

        const Action action = findAction(pressed_x, pressed_y);
        if (action == Action::CANCEL) {
            return false;
        }
        if (action == Action::ACCEPT) {
            return true;
        }
        if (action == Action::SHIFT) {
            uppercase = !uppercase;
            continue;
        }
        if (action == Action::SYMBOLS) {
            symbols = !symbols;
            continue;
        }

        const size_t length = stringLength(value, capacity);
        if (action == Action::SPACE) {
            if (length + 1 < capacity) {
                value[length] = ' ';
                value[length + 1] = '\0';
            }
            continue;
        }
        if (action == Action::DELETE) {
            if (length > 0) {
                value[length - 1] = '\0';
            }
            continue;
        }

        int row = -1;
        int column = -1;
        char character = '\0';
        if (characterCellAt(pressed_x, pressed_y, symbols, uppercase,
                            row, column, character) &&
            length + 1 < capacity) {
            value[length] = character;
            value[length + 1] = '\0';
        }
    }
}

}  // namespace sys::keyboard
