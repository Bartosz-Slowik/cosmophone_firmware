#include "telegram.h"

#include "system/display.h"
#include "system/keyboard.h"
#include "system/touch.h"
#include "system/wifi.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>

#include <algorithm>
#include <cstring>
#include <ctime>
#include <vector>

namespace apps::telegram {

namespace {

constexpr int W = SCREEN_W;

// ---- Layout ----
constexpr int HEADER_H = 56;
constexpr int SETUP_X = 372, SETUP_Y = 8, SETUP_W = 96, SETUP_H = 40;
constexpr int STATUS_Y = 62;
constexpr int LIST_TOP = 80, LIST_BOTTOM = 414;
constexpr int WRITE_X = 12, WRITE_Y = 422, WRITE_W = W - 24, WRITE_H = 50;
constexpr int BUBBLE_MAX_CHARS = 28;  // text size 2 (12 px per char)
constexpr int LINE_H = 20, PAD = 8, BUBBLE_GAP = 8;
constexpr int SCROLL_STEP_MIN = 10;

constexpr uint16_t COL_BG = 0x0841;
constexpr uint16_t COL_HEADER = 0x1082;
constexpr uint16_t COL_ACCENT = 0x07FF;
constexpr uint16_t COL_BTN = 0x18E3;
constexpr uint16_t COL_MINE = 0x0410;
constexpr uint16_t COL_THEIRS = 0x2145;
constexpr uint16_t COL_TEXT = 0xFFFF;
constexpr uint16_t COL_SUB = 0x7BEF;
constexpr uint16_t COL_ERR = 0xF800;
constexpr uint16_t COL_OK = 0x07E0;

// ---- Bot API ----
constexpr char API_HOST[] = "https://api.telegram.org/bot";
constexpr uint32_t HTTP_TIMEOUT_MS = 10000;
constexpr int POLL_TIMEOUT_S = 2;     // long-poll wait; also bounds how long a new outgoing message waits
constexpr uint32_t IDLE_MS = 300;
constexpr uint32_t ERROR_BACKOFF_MS = 5000;
constexpr uint32_t DETECT_TIMEOUT_MS = 60000;
constexpr size_t MAX_MESSAGES = 60;
constexpr size_t MAX_TEXT = 256;
constexpr size_t MAX_TOKEN = 64;
constexpr size_t MAX_CHAT_ID = 24;
constexpr char NVS_NAMESPACE[] = "telegram";

enum class MsgState : uint8_t { RECEIVED, SENDING, SENT, FAILED };

struct Message {
    MsgState state;
    char from[32];
    char text[MAX_TEXT];  // already converted to the ASCII font
    time_t time;
};

// Shared between the UI and the worker; guarded by `lock`. Kept between visits so the chat history
// survives leaving the app (until reboot).
struct Shared {
    SemaphoreHandle_t lock = nullptr;
    std::vector<Message> messages;
    char token[MAX_TOKEN + 1] = "";
    char chatId[MAX_CHAT_ID + 1] = "";
    char status[80] = "";
    bool statusError = false;
    uint32_t version = 0;  // bumped on every visible change
    bool stop = true;
    bool workerRunning = false;
    TaskHandle_t worker = nullptr;
    // Chat ID detection
    bool detecting = false;
    uint32_t detectStarted = 0;
    char detectedChat[MAX_CHAT_ID + 1] = "";
    char detectedName[32] = "";
    int64_t nextUpdate = 0;  // getUpdates offset
};
Shared shared;

struct Guard {
    Guard() { xSemaphoreTake(shared.lock, portMAX_DELAY); }
    ~Guard() { xSemaphoreGive(shared.lock); }
};

// Caller holds the lock.
void setStatusLocked(const char *text, bool error) {
    if (strcmp(shared.status, text) != 0 || shared.statusError != error) {
        strlcpy(shared.status, text, sizeof(shared.status));
        shared.statusError = error;
        shared.version++;
    }
}

void setStatus(const char *text, bool error = false) {
    Guard g;
    setStatusLocked(text, error);
}

// Converts UTF-8 to the display's ASCII font: Polish letters lose their diacritics, other
// non-ASCII characters become '?'.
void toAscii(const char *in, char *out, size_t cap) {
    static const struct {
        uint16_t cp;
        char c;
    } MAP[] = {
        {0x0105, 'a'}, {0x0107, 'c'}, {0x0119, 'e'}, {0x0142, 'l'}, {0x0144, 'n'}, {0x00F3, 'o'},
        {0x015B, 's'}, {0x017A, 'z'}, {0x017C, 'z'}, {0x0104, 'A'}, {0x0106, 'C'}, {0x0118, 'E'},
        {0x0141, 'L'}, {0x0143, 'N'}, {0x00D3, 'O'}, {0x015A, 'S'}, {0x0179, 'Z'}, {0x017B, 'Z'},
    };
    size_t n = 0;
    const uint8_t *p = (const uint8_t *)in;
    while (*p && n + 1 < cap) {
        uint32_t cp;
        int len;
        if (*p < 0x80) cp = *p, len = 1;
        else if ((*p & 0xE0) == 0xC0) cp = *p & 0x1F, len = 2;
        else if ((*p & 0xF0) == 0xE0) cp = *p & 0x0F, len = 3;
        else cp = *p & 0x07, len = 4;
        for (int i = 1; i < len; i++) {
            if ((p[i] & 0xC0) != 0x80) {
                len = i;
                break;
            }
            cp = (cp << 6) | (p[i] & 0x3F);
        }
        p += len;
        char c = '?';
        if (cp == '\n' || cp == '\t') c = ' ';
        else if (cp >= 0x20 && cp < 0x7F) c = (char)cp;
        else for (const auto &m : MAP) if (m.cp == cp) c = m.c;
        out[n++] = c;
    }
    out[n] = 0;
}

void addMessage(MsgState state, const char *from, const char *text) {
    Message m;
    m.state = state;
    toAscii(from, m.from, sizeof(m.from));
    toAscii(text, m.text, sizeof(m.text));
    m.time = time(nullptr);
    Guard g;
    shared.messages.push_back(m);
    if (shared.messages.size() > MAX_MESSAGES) shared.messages.erase(shared.messages.begin());
    shared.version++;
}

void loadCredentials() {
    Preferences prefs;
    if (!prefs.begin(NVS_NAMESPACE, true)) return;
    prefs.getString("token", shared.token, sizeof(shared.token));
    prefs.getString("chat", shared.chatId, sizeof(shared.chatId));
    prefs.end();
}

void saveCredentials(const char *token, const char *chatId) {
    {
        Guard g;
        strlcpy(shared.token, token, sizeof(shared.token));
        strlcpy(shared.chatId, chatId, sizeof(shared.chatId));
        shared.version++;
    }
    Preferences prefs;
    if (!prefs.begin(NVS_NAMESPACE, false)) return;
    prefs.putString("token", token);
    prefs.putString("chat", chatId);
    prefs.end();
}

// =============================================================================================
// Worker (core 0)
// =============================================================================================

// Calls a Bot API method. `body` is JSON for POST, nullptr for GET. Parses the reply into `doc`.
bool callApi(const char *token, const char *method, const char *query, const char *body, JsonDocument &doc,
             const char *&error) {
    String url = String(API_HOST) + token + "/" + method + (query ? query : "");
    NetworkClientSecure client;
    client.useBuiltinCACertBundle();
    HTTPClient http;
    if (!http.begin(client, url)) {
        error = "Couldn't start request";
        return false;
    }
    http.setConnectTimeout(HTTP_TIMEOUT_MS);
    http.setTimeout(HTTP_TIMEOUT_MS + POLL_TIMEOUT_S * 1000);
    int code;
    if (body) {
        http.addHeader("Content-Type", "application/json");
        code = http.POST((uint8_t *)body, strlen(body));
    } else {
        code = http.GET();
    }
    if (code <= 0) {
        http.end();
        error = "No connection to Telegram";
        return false;
    }
    const String reply = http.getString();
    http.end();
    if (deserializeJson(doc, reply)) {
        error = "Bad reply from Telegram";
        return false;
    }
    if (!(doc["ok"] | false)) {
        // Don't log the URL: it contains the bot token.
        Serial0.printf("[telegram] %s failed: HTTP %d %s\n", method, code, (const char *)(doc["description"] | ""));
        error = code == 401 || code == 404 ? "Invalid bot token (tap SETUP)"
              : code == 400 || code == 403 ? "Bot can't use this chat (check chat ID)"
                                           : "Telegram error";
        return false;
    }
    return true;
}

bool sendNext(const char *token, const char *chatId) {
    size_t index = SIZE_MAX;
    char text[MAX_TEXT];
    {
        Guard g;
        for (size_t i = 0; i < shared.messages.size(); i++) {
            if (shared.messages[i].state == MsgState::SENDING) {
                index = i;
                strlcpy(text, shared.messages[i].text, sizeof(text));
                break;
            }
        }
    }
    if (index == SIZE_MAX) return false;

    JsonDocument body;
    body["chat_id"] = chatId;
    body["text"] = text;
    String json;
    serializeJson(body, json);
    JsonDocument reply;
    const char *error = nullptr;
    const bool ok = callApi(token, "sendMessage", nullptr, json.c_str(), reply, error);

    Guard g;
    // The list may have shifted (old messages trimmed); find the message again by its text.
    for (Message &m : shared.messages) {
        if (m.state == MsgState::SENDING && strcmp(m.text, text) == 0) {
            m.state = ok ? MsgState::SENT : MsgState::FAILED;
            break;
        }
    }
    shared.version++;
    if (!ok) setStatusLocked(error, true);
    return true;
}

// Fetches new updates. In detect mode, remembers the chat of the latest message instead.
bool poll(const char *token, const char *chatId, bool detect, const char *&error) {
    int64_t offset;
    {
        Guard g;
        offset = shared.nextUpdate;
    }
    char query[96];
    snprintf(query, sizeof(query), "?offset=%lld&timeout=%d&limit=20&allowed_updates=%%5B%%22message%%22%%5D",
             (long long)offset, detect ? 0 : POLL_TIMEOUT_S);
    JsonDocument doc;
    if (!callApi(token, "getUpdates", query, nullptr, doc, error)) return false;

    for (JsonObjectConst update : doc["result"].as<JsonArrayConst>()) {
        const int64_t id = update["update_id"] | (int64_t)0;
        {
            Guard g;
            shared.nextUpdate = std::max(shared.nextUpdate, id + 1);
        }
        JsonObjectConst msg = update["message"];
        if (msg.isNull()) continue;
        char chat[MAX_CHAT_ID + 1];
        snprintf(chat, sizeof(chat), "%lld", (long long)(msg["chat"]["id"] | (int64_t)0));
        const char *name = msg["from"]["first_name"] | (const char *)nullptr;
        if (!name) name = msg["chat"]["title"] | "?";
        if (detect) {
            Guard g;
            strlcpy(shared.detectedChat, chat, sizeof(shared.detectedChat));
            toAscii(name, shared.detectedName, sizeof(shared.detectedName));
            shared.version++;
        } else if (strcmp(chat, chatId) == 0) {
            const char *text = msg["text"] | (const char *)nullptr;
            if (!text) text = msg["caption"] | "[photo/sticker]";
            addMessage(MsgState::RECEIVED, name, text);
        }
    }
    return true;
}

void worker(void *) {
    while (true) {
        char token[MAX_TOKEN + 1], chatId[MAX_CHAT_ID + 1];
        bool detect;
        {
            Guard g;
            if (shared.stop) {
                shared.workerRunning = false;
                break;
            }
            strlcpy(token, shared.token, sizeof(token));
            strlcpy(chatId, shared.chatId, sizeof(chatId));
            detect = shared.detecting;
            if (detect && millis() - shared.detectStarted > DETECT_TIMEOUT_MS) {
                shared.detecting = detect = false;
                shared.version++;
            }
        }

        const char *error = nullptr;
        if (!token[0]) {
            setStatus("Tap SETUP to connect your bot");
        } else if (!sys::wifi::isConnected()) {
            setStatus("Waiting for Wi-Fi (connect in Settings)");
        } else if (!sys::wifi::timeValid()) {
            setStatus("Syncing clock...");
        } else if (detect) {
            setStatus("Waiting for a message to your bot...");
            if (!poll(token, chatId, true, error)) setStatus(error, true);
        } else if (!chatId[0]) {
            setStatus("Tap SETUP to choose a chat", true);
        } else if (sendNext(token, chatId)) {
            continue;  // keep sending queued messages before polling again
        } else if (poll(token, chatId, false, error)) {
            setStatus("Online");
            vTaskDelay(pdMS_TO_TICKS(IDLE_MS));
            continue;
        } else {
            setStatus(error, true);
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(ERROR_BACKOFF_MS));
            continue;
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
    }
    vTaskDelete(nullptr);
}

void wakeWorker() {
    if (shared.worker) xTaskNotifyGive(shared.worker);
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

// Splits `text` into lines of at most BUBBLE_MAX_CHARS, breaking at spaces where possible.
std::vector<std::pair<int, int>> wrap(const char *text) {
    std::vector<std::pair<int, int>> lines;
    const int len = (int)strlen(text);
    int i = 0;
    while (i < len) {
        int n = std::min(BUBBLE_MAX_CHARS, len - i);
        if (i + n < len) {
            for (int j = n; j > BUBBLE_MAX_CHARS / 2; j--) {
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

int bubbleHeight(const Message &m, const std::vector<std::pair<int, int>> &lines) {
    // Received messages show the sender; own messages show "sending..." / "not sent" until delivered.
    const bool header = m.state != MsgState::SENT;
    return PAD * 2 + (int)lines.size() * LINE_H + (header ? 12 : 0);
}

// Draws messages from the bottom up; `scroll` pixels moves the view toward older messages.
// Returns the total content height (for clamping the scroll).
int drawMessages(const std::vector<Message> &messages, int scroll) {
    int bottom = LIST_BOTTOM + scroll;
    int total = 0;
    for (int i = (int)messages.size() - 1; i >= 0; i--) {
        const Message &m = messages[i];
        const auto lines = wrap(m.text);
        const int h = bubbleHeight(m, lines);
        total += h + BUBBLE_GAP;
        const int top = bottom - h;
        bottom = top - BUBBLE_GAP;
        if (top > LIST_BOTTOM || top + h < LIST_TOP - 40) continue;

        int widest = 0;
        for (const auto &l : lines) widest = std::max(widest, l.second);
        const bool mine = m.state != MsgState::RECEIVED;
        const int bw = std::max(widest * 12, 80) + PAD * 2;
        const int bx = mine ? W - 12 - bw : 12;
        gfx->fillRoundRect(bx, top, bw, h, 10, mine ? COL_MINE : COL_THEIRS);

        int ty = top + PAD;
        gfx->setTextSize(1);
        if (m.state == MsgState::RECEIVED) {
            gfx->setTextColor(COL_ACCENT);
            gfx->setCursor(bx + PAD, ty);
            gfx->print(m.from);
            ty += 12;
        } else if (m.state != MsgState::SENT) {
            gfx->setTextColor(m.state == MsgState::FAILED ? COL_ERR : COL_SUB);
            gfx->setCursor(bx + PAD, ty);
            gfx->print(m.state == MsgState::FAILED ? "not sent" : "sending...");
            ty += 12;
        }
        gfx->setTextSize(2);
        gfx->setTextColor(COL_TEXT);
        for (const auto &l : lines) {
            gfx->setCursor(bx + PAD, ty);
            for (int c = 0; c < l.second; c++) gfx->write((uint8_t)m.text[l.first + c]);
            ty += LINE_H;
        }
    }
    return total;
}

int draw(int scroll) {
    gfx->fillScreen(COL_BG);
    int total;
    char status[80];
    bool error;
    {
        Guard g;
        total = drawMessages(shared.messages, scroll);
        strlcpy(status, shared.status, sizeof(status));
        error = shared.statusError;
        if (shared.messages.empty()) {
            gfx->setTextSize(2);
            gfx->setTextColor(COL_SUB);
            gfx->setCursor(110, (LIST_TOP + LIST_BOTTOM) / 2 - 8);
            gfx->print("No messages yet");
        }
    }

    // Header, status and the write button are drawn last so they cover scrolled bubbles.
    gfx->fillRect(0, 0, W, LIST_TOP, COL_BG);
    gfx->fillRect(0, 0, W, HEADER_H, COL_HEADER);
    gfx->drawFastHLine(0, HEADER_H, W, COL_ACCENT);
    sys::display::drawBackButton();
    gfx->setTextColor(COL_ACCENT);
    gfx->setTextSize(3);
    gfx->setCursor(64, 16);
    gfx->print("Telegram");
    drawButton(SETUP_X, SETUP_Y, SETUP_W, SETUP_H, "SETUP");

    gfx->setTextSize(1);
    gfx->setTextColor(error ? COL_ERR : strcmp(status, "Online") == 0 ? COL_OK : COL_SUB);
    gfx->setCursor(12, STATUS_Y + 2);
    gfx->print(status);

    gfx->fillRect(0, LIST_BOTTOM + 1, W, SCREEN_H - LIST_BOTTOM - 1, COL_BG);
    drawButton(WRITE_X, WRITE_Y, WRITE_W, WRITE_H, "WRITE A MESSAGE", COL_MINE);
    sys::display::endFrame();
    return total;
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

void drawPanel(const char *title, const char *line1, const char *line2, const char *const *buttons, int count) {
    gfx->fillScreen(COL_BG);
    gfx->setTextSize(2);
    gfx->setTextColor(COL_ACCENT);
    gfx->setCursor(20, 60);
    gfx->print(title);
    gfx->setTextSize(1);
    gfx->setTextColor(COL_TEXT);
    gfx->setCursor(20, 110);
    gfx->print(line1);
    gfx->setCursor(20, 130);
    gfx->print(line2);
    for (int i = 0; i < count; i++) drawButton(20, 300 + i * 60, W - 40, 50, buttons[i]);
    sys::display::endFrame();
}

int panelChoice(int count) {
    while (true) {
        const sys::touch::Point p = waitTap();
        for (int i = 0; i < count; i++) {
            if (inRect(p.x, p.y, 20, 300 + i * 60, W - 40, 50)) return i;
        }
    }
}

// Waits for the worker to see a message to the bot. Returns false if cancelled or timed out.
bool detectChat(char *chatId, size_t cap) {
    {
        Guard g;
        shared.detectedChat[0] = 0;
        shared.detecting = true;
        shared.detectStarted = millis();
    }
    wakeWorker();
    const char *const cancel[] = {"CANCEL"};
    uint32_t shownVersion = UINT32_MAX;
    while (true) {
        char status[80];
        bool detecting, redraw = false;
        {
            Guard g;
            if (shared.detectedChat[0]) {
                strlcpy(chatId, shared.detectedChat, cap);
                shared.detecting = false;
                return true;
            }
            detecting = shared.detecting;
            strlcpy(status, shared.status, sizeof(status));
            if (shared.version != shownVersion) {
                shownVersion = shared.version;
                redraw = true;
            }
        }
        if (!detecting) return false;  // timed out
        if (redraw) drawPanel("Detecting chat", "Send any message to your bot in Telegram now.", status, cancel, 1);
        sys::touch::Point p;
        if (sys::touch::getTouch(p) && inRect(p.x, p.y, 20, 300, W - 40, 50)) {
            Guard g;
            shared.detecting = false;
            return false;
        }
        delay(50);
    }
}

void setup() {
    char token[MAX_TOKEN + 1], chatId[MAX_CHAT_ID + 1];
    {
        Guard g;
        strlcpy(token, shared.token, sizeof(token));
        strlcpy(chatId, shared.chatId, sizeof(chatId));
    }
    if (!sys::keyboard::edit("Bot token from @BotFather", token, sizeof(token), {.password = true}) || !token[0]) return;
    saveCredentials(token, chatId);

    const char *const options[] = {"DETECT AUTOMATICALLY", "TYPE CHAT ID", "KEEP CURRENT"};
    drawPanel("Which chat?", "Detect: send a message to your bot and the chat is picked up.",
              chatId[0] ? "Keep: continue with the chat set before." : "", options, chatId[0] ? 3 : 2);
    switch (panelChoice(chatId[0] ? 3 : 2)) {
        case 0: {
            char detected[MAX_CHAT_ID + 1];
            if (detectChat(detected, sizeof(detected))) strlcpy(chatId, detected, sizeof(chatId));
            break;
        }
        case 1: sys::keyboard::edit("Chat ID", chatId, sizeof(chatId)); break;
        default: break;
    }
    saveCredentials(token, chatId);
    wakeWorker();
}

}  // namespace

void run() {
    if (!shared.lock) {
        shared.lock = xSemaphoreCreateMutex();
        loadCredentials();
    }
    {
        Guard g;
        shared.stop = false;
        // A worker from the previous visit may still be finishing a request; it simply continues.
        if (!shared.workerRunning) {
            shared.workerRunning = true;
            xTaskCreatePinnedToCore(worker, "telegram", 12288, nullptr, 3, &shared.worker, 0);
        }
    }
    wakeWorker();

    int scroll = 0, total = 0;
    uint32_t shownVersion = UINT32_MAX;
    sys::touch::Point p, start = {0, 0}, last = {0, 0};
    int scrollAtStart = 0;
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
            // Drag the message list (down shows older messages).
            const int dy = p.y - start.y;
            if (start.y >= LIST_TOP && start.y < LIST_BOTTOM && abs(dy) >= SCROLL_STEP_MIN) {
                const int maxScroll = std::max(0, total - (LIST_BOTTOM - LIST_TOP));
                const int s = std::min(std::max(scrollAtStart + dy, 0), maxScroll);
                if (s != scroll) {
                    scroll = s;
                    total = draw(scroll);
                }
            }
        } else if (wasDown && abs(last.y - start.y) < SCROLL_STEP_MIN) {
            if (sys::display::backButtonTapped(last.x, last.y)) {
                Guard g;
                shared.stop = true;
                break;
            }
            if (inRect(last.x, last.y, SETUP_X, SETUP_Y, SETUP_W, SETUP_H)) {
                setup();
                shownVersion = UINT32_MAX;
            } else if (inRect(last.x, last.y, WRITE_X, WRITE_Y, WRITE_W, WRITE_H)) {
                static char text[MAX_TEXT] = "";  // kept if the keyboard is cancelled
                if (sys::keyboard::edit("Message", text, sizeof(text)) && text[0]) {
                    addMessage(MsgState::SENDING, "", text);
                    text[0] = 0;
                    scroll = 0;
                    wakeWorker();
                }
                shownVersion = UINT32_MAX;
            }
        }
        wasDown = down;

        uint32_t version;
        {
            Guard g;
            version = shared.version;
        }
        if (!down && version != shownVersion) {
            shownVersion = version;
            total = draw(scroll);
        }
        delay(20);
    }
    wakeWorker();
}

}  // namespace apps::telegram
