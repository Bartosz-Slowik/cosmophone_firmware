#include "chat_view.h"

#include "display.h"

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

namespace sys::chat {

namespace {

constexpr int W = SCREEN_W;
constexpr int MAX_CHARS = 28;  // per line at text size 2 (12 px per char)
constexpr int LINE_H = 20, HEADER_H = 12, PAD = 8, GAP = 8, MARGIN = 12;
constexpr uint16_t COL_MINE = 0x0410;
constexpr uint16_t COL_THEIRS = 0x2145;
constexpr uint16_t COL_TEXT = 0xFFFF;

// Lines as (start, length), breaking at spaces where possible.
std::vector<std::pair<int, int>> wrap(const char *text) {
    std::vector<std::pair<int, int>> lines;
    const int len = (int)strlen(text);
    int i = 0;
    while (i < len) {
        int n = std::min(MAX_CHARS, len - i);
        if (i + n < len) {
            for (int j = n; j > MAX_CHARS / 2; j--) {
                if (text[i + j] == ' ') {
                    n = j;
                    break;
                }
            }
        }
        lines.push_back({i, n});
        i += n;
        while (i < len && text[i] == ' ') i++;
    }
    if (lines.empty()) lines.push_back({0, 0});
    return lines;
}

}  // namespace

int draw(const Bubble *bubbles, size_t count, int top, int bottom, int scroll) {
    int y = bottom + scroll;  // bottom edge of the next (older) bubble
    int total = 0;
    for (int i = (int)count - 1; i >= 0; i--) {
        const Bubble &b = bubbles[i];
        const auto lines = wrap(b.text ? b.text : "");
        const int h = PAD * 2 + (int)lines.size() * LINE_H + (b.header ? HEADER_H : 0);
        total += h + GAP;
        const int by = y - h;
        y = by - GAP;
        if (by > bottom || by + h < top) continue;

        int widest = b.header ? (int)strlen(b.header) / 2 : 0;  // header is half-width text
        for (const auto &l : lines) widest = std::max(widest, l.second);
        const int bw = std::max(widest * 12, 80) + PAD * 2;
        const int bx = b.mine ? W - MARGIN - bw : MARGIN;
        gfx->fillRoundRect(bx, by, bw, h, 10, b.mine ? COL_MINE : COL_THEIRS);

        int ty = by + PAD;
        if (b.header) {
            gfx->setTextSize(1);
            gfx->setTextColor(b.headerColor);
            gfx->setCursor(bx + PAD, ty);
            gfx->print(b.header);
            ty += HEADER_H;
        }
        gfx->setTextSize(2);
        gfx->setTextColor(COL_TEXT);
        for (const auto &l : lines) {
            gfx->setCursor(bx + PAD, ty);
            for (int c = 0; c < l.second; c++) gfx->write((uint8_t)b.text[l.first + c]);
            ty += LINE_H;
        }
    }
    return total;
}

}  // namespace sys::chat
