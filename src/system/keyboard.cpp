#include "keyboard.h"

#include "display.h"
#include "touch.h"

#include <Arduino.h>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <vector>

namespace sys::keyboard {

namespace {

constexpr int W = SCREEN_W;
constexpr int H = SCREEN_H;

// ---- Layout (Gboard-like, docked at the bottom) ----
constexpr int TOP = H - PANEL_H;
constexpr int TITLE_Y = TOP + 6;
constexpr int CANCEL_W = 84, CANCEL_H = 26, CANCEL_X = W - 8 - CANCEL_W, CANCEL_Y = TOP + 2;
constexpr int FIELD_X = 8, FIELD_Y = TOP + 32, FIELD_H = 40;
constexpr int TOGGLE_W = 72;  // SHOW/HIDE next to a password field
constexpr int CHAR_W = 12, CHAR_H = 16;  // text size 2

constexpr int KEYS_Y = FIELD_Y + FIELD_H + 6;
constexpr int KEY_H = 46, ROW_STEP = 51;
constexpr int KEY_W = 44, GAP = 4;
constexpr int ROW_W = 10 * KEY_W + 9 * GAP;  // widest row; others are centred
constexpr int MARGIN = (W - ROW_W) / 2;

constexpr uint32_t DOUBLE_TAP_MS = 400;
constexpr uint32_t REPEAT_DELAY_MS = 450, REPEAT_EVERY_MS = 60;
constexpr int SPACE_DRAG_PX = 14;  // dragging along space moves the cursor one character per step

constexpr uint16_t COL_PANEL = 0x18C3;
constexpr uint16_t COL_KEY = 0x39E7;
constexpr uint16_t COL_KEY_FN = 0x2945;
constexpr uint16_t COL_KEY_ON = 0x0410;
constexpr uint16_t COL_OK = 0x0410;
constexpr uint16_t COL_PRESSED = 0x7BEF;
constexpr uint16_t COL_PREVIEW = 0x528A;
constexpr uint16_t COL_ACCENT = 0x07FF;
constexpr uint16_t COL_TEXT = 0xFFFF;
constexpr uint16_t COL_SUB = 0xA514;
constexpr uint16_t COL_FIELD = 0x0000;

enum class KeyType { CHAR, SHIFT, DEL, MODE, SPACE, OK };
enum class Shift { OFF, ONCE, LOCK };
enum class Layer { LETTERS, SYMBOLS_1, SYMBOLS_2 };

struct Key {
    int x, y, w;
    KeyType type;
    char ch;
    const char *label;
};

// Rows 1-3 per layer. Together the two symbol pages cover all printable ASCII punctuation.
const char *const ROWS[3][3] = {
    {"qwertyuiop", "asdfghjkl", "zxcvbnm"},
    {"1234567890", "@#$_&-+()/", "*\"':;!?"},
    {"~`|\\^%={}", "[]<>", "*\"':;!?"},
};

struct Editor {
    const char *title;
    bool password;
    bool reveal = false;
    std::vector<char> buf;  // NUL-terminated, sized to the caller's capacity
    size_t len = 0, cursor = 0, scroll = 0;
    Shift shift = Shift::OFF;
    uint32_t shiftTappedAt = 0;
    Layer layer = Layer::LETTERS;
};

// ---- Layout ---------------------------------------------------------------------------------

void addRow(std::vector<Key> &keys, const char *chars, int y, int sideW = 0, const char *leftLabel = nullptr) {
    const int n = (int)strlen(chars);
    int total = n * KEY_W + (n - 1) * GAP + (sideW ? 2 * (sideW + GAP) : 0);
    int x = (W - total) / 2;
    if (sideW) {
        keys.push_back({x, y, sideW, KeyType::SHIFT, 0, leftLabel});
        x += sideW + GAP;
    }
    for (int i = 0; i < n; i++, x += KEY_W + GAP) keys.push_back({x, y, KEY_W, KeyType::CHAR, chars[i], nullptr});
    if (sideW) keys.push_back({x, y, sideW, KeyType::DEL, 0, "DEL"});
}

std::vector<Key> layout(const Editor &e) {
    std::vector<Key> keys;
    keys.reserve(40);
    const int l = (int)e.layer;
    const bool letters = e.layer == Layer::LETTERS;
    addRow(keys, ROWS[l][0], KEYS_Y);
    addRow(keys, ROWS[l][1], KEYS_Y + ROW_STEP);
    addRow(keys, ROWS[l][2], KEYS_Y + 2 * ROW_STEP, 64,
           letters ? "SHIFT" : e.layer == Layer::SYMBOLS_1 ? "=\\<" : "?123");

    // Bottom row: mode, comma, space, period, OK.
    const int y = KEYS_Y + 3 * ROW_STEP;
    const int modeW = 72, okW = 88;
    const int spaceW = ROW_W - modeW - 2 * KEY_W - okW - 4 * GAP;
    int x = MARGIN;
    keys.push_back({x, y, modeW, KeyType::MODE, 0, letters ? "?123" : "ABC"});
    x += modeW + GAP;
    keys.push_back({x, y, KEY_W, KeyType::CHAR, ',', nullptr});
    x += KEY_W + GAP;
    keys.push_back({x, y, spaceW, KeyType::SPACE, 0, "space"});
    x += spaceW + GAP;
    keys.push_back({x, y, KEY_W, KeyType::CHAR, '.', nullptr});
    x += KEY_W + GAP;
    keys.push_back({x, y, okW, KeyType::OK, 0, "OK"});
    return keys;
}

const Key *keyAt(const std::vector<Key> &keys, int x, int y) {
    for (const Key &k : keys) {
        // Hit areas include half the gap, so there are no dead spots between keys.
        if (x >= k.x - GAP / 2 && x < k.x + k.w + GAP / 2 && y >= k.y - GAP / 2 && y < k.y + KEY_H + GAP / 2) {
            return &k;
        }
    }
    return nullptr;
}

bool inRect(int x, int y, int rx, int ry, int rw, int rh) {
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

int fieldWidth(const Editor &e) {
    return W - 2 * FIELD_X - (e.password ? TOGGLE_W + 6 : 0);
}

int visibleChars(const Editor &e) {
    return (fieldWidth(e) - 20) / CHAR_W;
}

char applyShift(const Editor &e, char c) {
    if (e.layer == Layer::LETTERS && e.shift != Shift::OFF && islower((unsigned char)c)) return (char)toupper(c);
    return c;
}

// ---- Drawing --------------------------------------------------------------------------------

// Darkens whatever the caller drew above the panel, once, so the keyboard reads as a modal layer.
void dimBackground() {
    uint16_t *fb = sys::display::getFramebuffer();
    for (int i = 0; i < TOP * W; i++) fb[i] = (fb[i] >> 2) & 0x39E7;
}

void drawKey(const Editor &e, const Key &k, bool pressed) {
    uint16_t bg = k.type == KeyType::CHAR || k.type == KeyType::SPACE ? COL_KEY : COL_KEY_FN;
    if (k.type == KeyType::SHIFT && e.layer == Layer::LETTERS && e.shift != Shift::OFF) bg = COL_KEY_ON;
    if (k.type == KeyType::OK) bg = COL_OK;
    if (pressed) bg = COL_PRESSED;
    gfx->fillRoundRect(k.x, k.y, k.w, KEY_H, 6, bg);
    if (k.type == KeyType::SHIFT && e.shift == Shift::LOCK && e.layer == Layer::LETTERS) {
        gfx->drawRoundRect(k.x, k.y, k.w, KEY_H, 6, COL_TEXT);
    }

    char single[2] = {0, 0};
    const char *label = k.label;
    int size = 2;
    if (k.type == KeyType::CHAR) {
        single[0] = applyShift(e, k.ch);
        label = single;
        size = 3;
    }
    gfx->setTextSize(size);
    gfx->setTextColor(k.type == KeyType::SPACE ? COL_SUB : COL_TEXT);
    gfx->setCursor(k.x + (k.w - (int)strlen(label) * 6 * size) / 2, k.y + (KEY_H - 8 * size) / 2);
    gfx->print(label);
}

// Enlarged copy of a pressed character key above the finger, like Gboard.
void drawPreview(const Editor &e, const Key &k) {
    const int pw = 56, ph = 62;
    const int px = std::clamp(k.x + k.w / 2 - pw / 2, 2, W - pw - 2);
    const int py = k.y - ph - 4;
    gfx->fillRoundRect(px, py, pw, ph, 8, COL_PREVIEW);
    gfx->drawRoundRect(px, py, pw, ph, 8, COL_TEXT);
    const char c[2] = {applyShift(e, k.ch), 0};
    gfx->setTextSize(5);
    gfx->setTextColor(COL_TEXT);
    gfx->setCursor(px + (pw - 30) / 2, py + (ph - 40) / 2);
    gfx->print(c);
}

void drawField(const Editor &e) {
    const int fw = fieldWidth(e);
    gfx->fillRoundRect(FIELD_X, FIELD_Y, fw, FIELD_H, 8, COL_FIELD);
    gfx->drawRoundRect(FIELD_X, FIELD_Y, fw, FIELD_H, 8, COL_ACCENT);

    const int vis = visibleChars(e);
    const int textX = FIELD_X + 10, textY = FIELD_Y + (FIELD_H - CHAR_H) / 2;
    gfx->setTextSize(2);
    gfx->setTextColor(COL_TEXT);
    gfx->setCursor(textX, textY);
    for (size_t i = e.scroll; i < e.len && (int)(i - e.scroll) < vis; i++) {
        gfx->write((uint8_t)(e.password && !e.reveal ? '*' : e.buf[i]));
    }
    gfx->fillRect(textX + (int)(e.cursor - e.scroll) * CHAR_W - 1, textY - 3, 2, CHAR_H + 6, COL_ACCENT);

    if (e.password) {
        const int tx = FIELD_X + fw + 6;
        gfx->fillRoundRect(tx, FIELD_Y, TOGGLE_W, FIELD_H, 8, COL_KEY_FN);
        gfx->setTextColor(COL_TEXT);
        gfx->setCursor(tx + (TOGGLE_W - 4 * CHAR_W) / 2, textY);
        gfx->print(e.reveal ? "HIDE" : "SHOW");
    }
}

void draw(const Editor &e, const std::vector<Key> &keys, const Key *pressed) {
    gfx->fillRect(0, TOP, W, PANEL_H, COL_PANEL);
    gfx->drawFastHLine(0, TOP, W, COL_ACCENT);

    gfx->setTextSize(1);
    gfx->setTextColor(COL_ACCENT);
    gfx->setCursor(FIELD_X + 2, TITLE_Y + 4);
    gfx->print(e.title);
    char count[16];
    snprintf(count, sizeof(count), "%u/%u", (unsigned)e.len, (unsigned)(e.buf.size() - 1));
    gfx->setTextColor(COL_SUB);
    gfx->setCursor(CANCEL_X - 8 - (int)strlen(count) * 6, TITLE_Y + 4);
    gfx->print(count);

    gfx->fillRoundRect(CANCEL_X, CANCEL_Y, CANCEL_W, CANCEL_H, 6, COL_KEY_FN);
    gfx->setTextSize(2);
    gfx->setTextColor(COL_TEXT);
    gfx->setCursor(CANCEL_X + (CANCEL_W - 6 * CHAR_W) / 2, CANCEL_Y + (CANCEL_H - CHAR_H) / 2);
    gfx->print("CANCEL");

    drawField(e);
    for (const Key &k : keys) drawKey(e, k, &k == pressed);
    if (pressed && pressed->type == KeyType::CHAR) drawPreview(e, *pressed);
    sys::display::endFrame();
}

// ---- Editing --------------------------------------------------------------------------------

void keepCursorVisible(Editor &e) {
    const size_t vis = (size_t)visibleChars(e);
    if (e.cursor < e.scroll) e.scroll = e.cursor;
    if (e.cursor > e.scroll + vis) e.scroll = e.cursor - vis;
}

void insertChar(Editor &e, char c) {
    if (e.len + 1 >= e.buf.size()) return;
    memmove(&e.buf[e.cursor + 1], &e.buf[e.cursor], e.len - e.cursor + 1);
    e.buf[e.cursor++] = c;
    e.len++;
}

void backspace(Editor &e) {
    if (e.cursor == 0) return;
    memmove(&e.buf[e.cursor - 1], &e.buf[e.cursor], e.len - e.cursor + 1);
    e.cursor--;
    e.len--;
}

void press(Editor &e, const Key &k) {
    switch (k.type) {
        case KeyType::CHAR:
            insertChar(e, applyShift(e, k.ch));
            if (e.shift == Shift::ONCE) e.shift = Shift::OFF;
            break;
        case KeyType::SPACE: insertChar(e, ' '); break;
        case KeyType::DEL: backspace(e); break;
        case KeyType::MODE: e.layer = e.layer == Layer::LETTERS ? Layer::SYMBOLS_1 : Layer::LETTERS; break;
        case KeyType::SHIFT:
            if (e.layer != Layer::LETTERS) {
                e.layer = e.layer == Layer::SYMBOLS_1 ? Layer::SYMBOLS_2 : Layer::SYMBOLS_1;
            } else if (e.shift == Shift::OFF) {
                e.shift = Shift::ONCE;
                e.shiftTappedAt = millis();
            } else if (e.shift == Shift::ONCE && millis() - e.shiftTappedAt < DOUBLE_TAP_MS) {
                e.shift = Shift::LOCK;
            } else {
                e.shift = Shift::OFF;
            }
            break;
        case KeyType::OK: break;
    }
    keepCursorVisible(e);
}

}  // namespace

bool edit(const char *title, char *text, size_t capacity, Options options) {
    if (!text || capacity < 2) return false;

    Editor e;
    e.title = title ? title : "";
    e.password = options.password;
    e.buf.assign(capacity, 0);
    e.len = strnlen(text, capacity - 1);
    memcpy(e.buf.data(), text, e.len);
    e.cursor = e.len;
    keepCursorVisible(e);
    // Start with a capital letter on an empty, non-password field.
    if (e.len == 0 && !e.password) e.shift = Shift::ONCE;

    // Don't treat the finger that opened the keyboard as a key press.
    sys::touch::Point p;
    while (sys::touch::getTouch(p)) delay(10);

    dimBackground();
    std::vector<Key> keys = layout(e);
    const Key *pressed = nullptr;
    bool wasDown = false, repeated = false, dragged = false;
    uint32_t nextRepeat = 0;
    int dragX = 0;
    sys::touch::Point first = {0, 0}, last = {0, 0};
    draw(e, keys, nullptr);

    while (true) {
        const bool down = sys::touch::getTouch(p);
        if (down) {
            if (!wasDown) {
                first = p;
                pressed = keyAt(keys, p.x, p.y);
                repeated = dragged = false;
                dragX = p.x;
                nextRepeat = millis() + REPEAT_DELAY_MS;
                draw(e, keys, pressed);
            } else if (pressed && pressed->type == KeyType::SPACE) {
                // Gboard-style cursor control: slide along the space bar.
                const int steps = (p.x - dragX) / SPACE_DRAG_PX;
                if (steps != 0) {
                    dragged = true;
                    dragX += steps * SPACE_DRAG_PX;
                    e.cursor = (size_t)std::clamp((int)e.cursor + steps, 0, (int)e.len);
                    keepCursorVisible(e);
                    draw(e, keys, pressed);
                }
            } else if (pressed && pressed->type == KeyType::DEL) {
                if ((int32_t)(millis() - nextRepeat) >= 0) {
                    backspace(e);
                    keepCursorVisible(e);
                    repeated = true;
                    nextRepeat += REPEAT_EVERY_MS;
                    draw(e, keys, pressed);
                }
            } else {
                // Follow the finger; the key under it when lifted is the one that counts.
                const Key *k = keyAt(keys, p.x, p.y);
                if (k != pressed) {
                    pressed = k;
                    draw(e, keys, pressed);
                }
            }
            last = p;
        } else if (wasDown) {
            const int x = last.x, y = last.y;
            if (inRect(first.x, first.y, CANCEL_X, CANCEL_Y, CANCEL_W, CANCEL_H) &&
                inRect(x, y, CANCEL_X, CANCEL_Y, CANCEL_W, CANCEL_H)) {
                return false;
            }
            if (pressed) {
                if (pressed->type == KeyType::OK) {
                    memcpy(text, e.buf.data(), e.len + 1);
                    return true;
                }
                const bool consumed = (pressed->type == KeyType::DEL && repeated) ||
                                      (pressed->type == KeyType::SPACE && dragged);
                if (!consumed) press(e, *pressed);
            } else if (inRect(x, y, FIELD_X, FIELD_Y, fieldWidth(e), FIELD_H)) {
                // Tap in the text moves the cursor to the nearest character boundary.
                const int col = (x - (FIELD_X + 10) + CHAR_W / 2) / CHAR_W;
                e.cursor = std::min(e.len, e.scroll + (size_t)std::max(col, 0));
                keepCursorVisible(e);
            } else if (e.password && inRect(x, y, FIELD_X + fieldWidth(e) + 6, FIELD_Y, TOGGLE_W, FIELD_H)) {
                e.reveal = !e.reveal;
            }
            pressed = nullptr;
            keys = layout(e);
            draw(e, keys, nullptr);
        }
        wasDown = down;
        delay(10);
    }
}

}  // namespace sys::keyboard
