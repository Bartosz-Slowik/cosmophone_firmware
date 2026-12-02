#include "text.h"

#include <stdint.h>

namespace sys::text {

void toAscii(const char *in, char *out, size_t capacity) {
    static const struct {
        uint16_t codepoint;
        char ascii;
    } MAP[] = {
        {0x0105, 'a'}, {0x0107, 'c'}, {0x0119, 'e'}, {0x0142, 'l'}, {0x0144, 'n'}, {0x00F3, 'o'},
        {0x015B, 's'}, {0x017A, 'z'}, {0x017C, 'z'}, {0x0104, 'A'}, {0x0106, 'C'}, {0x0118, 'E'},
        {0x0141, 'L'}, {0x0143, 'N'}, {0x00D3, 'O'}, {0x015A, 'S'}, {0x0179, 'Z'}, {0x017B, 'Z'},
    };
    if (!out || capacity == 0) return;
    size_t n = 0;
    const uint8_t *p = (const uint8_t *)(in ? in : "");
    while (*p && n + 1 < capacity) {
        uint32_t cp;
        int len;
        if (*p < 0x80) cp = *p, len = 1;
        else if ((*p & 0xE0) == 0xC0) cp = *p & 0x1F, len = 2;
        else if ((*p & 0xF0) == 0xE0) cp = *p & 0x0F, len = 3;
        else cp = *p & 0x07, len = 4;
        for (int i = 1; i < len; i++) {
            if ((p[i] & 0xC0) != 0x80) {  // truncated sequence
                len = i;
                break;
            }
            cp = (cp << 6) | (p[i] & 0x3F);
        }
        p += len;

        char c = '?';
        if (cp == '\n' || cp == '\r' || cp == '\t') {
            c = ' ';
        } else if (cp >= 0x20 && cp < 0x7F) {
            c = (char)cp;
        } else {
            for (const auto &m : MAP) {
                if (m.codepoint == cp) c = m.ascii;
            }
        }
        out[n++] = c;
    }
    out[n] = 0;
}

}  // namespace sys::text
