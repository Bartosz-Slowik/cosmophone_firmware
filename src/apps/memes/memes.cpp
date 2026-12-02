#include "apps/memes/memes.h"

#include "system/display.h"
#include "system/touch.h"
#include "system/wifi.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <JPEGDEC.h>
#undef INTELSHORT
#undef INTELLONG
#undef MOTOSHORT
#undef MOTOLONG
#include <NetworkClientSecure.h>
#include <PNGdec.h>
#undef INTELSHORT
#undef INTELLONG
#undef MOTOSHORT
#undef MOTOLONG
#include <lowzag.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <cstdlib>
#include <cstring>
#include <time.h>

namespace apps::memes {
namespace {

constexpr int SCREEN_WIDTH = 480;
constexpr int SCREEN_HEIGHT = 480;
constexpr int BACK_X = SCREEN_WIDTH - 8 - 76;
constexpr int BACK_Y = SCREEN_HEIGHT - 8 - 42;
constexpr int BACK_W = 76;
constexpr int BACK_H = 42;
constexpr int CAPTION_Y = 420;
constexpr int MAX_IMAGE_BYTES = 1024 * 1024;
constexpr int MAX_JBZD_IMAGE_BYTES = 256 * 1024;
constexpr size_t PROGRESS_UPDATE_BYTES = 128 * 1024;
constexpr size_t MAX_LISTING_BYTES = 96 * 1024;
constexpr size_t MAX_CANDIDATES = 12;
constexpr int MAX_IMAGE_DIMENSION = 640;
constexpr int MAX_PNG_WIDTH = 2048;
constexpr int MAX_JPEG_DIMENSION = 2048;
constexpr int MAX_REDDIT_PREVIEW_WIDTH = 640;
constexpr size_t JPEG_PSRAM_RESERVE = 512 * 1024;
constexpr int MIN_ASPECT_PERCENT = 85;
constexpr int MAX_ASPECT_PERCENT = 118;
constexpr char API_URL[] = "https://meme-api.com/gimme/ProgrammerHumor";
constexpr char REDDIT_PREVIEW_PREFIX[] = "https://preview.redd.it/";
constexpr char LISTING_URL[] = "https://jbzd.com.pl/humor-memy";
constexpr char JBZD_IMAGE_PREFIX[] = "https://i1.jbzd.com.pl/contents/";

constexpr uint16_t BG = 0x0841;
constexpr uint16_t PANEL = 0x2145;
constexpr uint16_t BORDER = 0x07FF;
constexpr uint16_t TEXT = 0xFFFF;
constexpr uint16_t ACCENT = 0xFFE0;
constexpr uint16_t NEXT_COLOR = 0x07E0;

struct Meme {
    char title[72];
    char subreddit[64];
    char image_url[768];
    bool from_jbzd;
};

struct MemeCandidate {
    char title[72];
    char image_url[768];
    int width;
    int height;
};

struct MemeFeed {
    MemeCandidate candidates[MAX_CANDIDATES];
    size_t count;
    size_t next_candidate;
    char current_page[128];
    char next_page[128];
    bool loaded;
};

struct ImageBuffer {
    uint8_t *data;
    size_t size;
    size_t capacity;
    size_t position;
};

enum class MetadataResult {
    READY,
    SKIP,
    FAILED,
};

enum class ImageFormat {
    JPEG,
    PNG,
    UNSUPPORTED,
};

enum class ImageDownloadResult {
    READY,
    SKIP,
    FAILED,
};

JPEGDEC jpeg_decoder;
PNG png_decoder;
uint16_t png_line_buffer[MAX_PNG_WIDTH];
uint16_t png_scaled_line[SCREEN_WIDTH];

struct PngRenderContext {
    int source_width;
    int source_height;
    int target_width;
    int target_height;
    int origin_x;
    int origin_y;
    int last_target_y;
};

PngRenderContext png_render = {};
MemeFeed jbzd_feed = {};
ImageBuffer image_buffer = {};
char last_displayed_image_url[768] = {};

void drawProgressBar(int percent, size_t downloaded);

class LimitedBufferStream final : public Stream {
public:
    LimitedBufferStream(ImageBuffer &buffer, size_t limit, size_t expected_size)
        : buffer_(buffer), limit_(limit), expected_size_(expected_size) {}

    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override {}

    size_t write(uint8_t value) override {
        return write(&value, 1);
    }

    size_t write(const uint8_t *buffer, size_t size) override {
        const size_t remaining = written_ < limit_ ? limit_ - written_ : 0;
        const size_t permitted = size < remaining ? size : remaining;
        if (permitted != size) {
            overflowed_ = true;
            setWriteError();
        }
        const size_t written = permitted;
        if (written > 0) {
            memcpy(buffer_.data + written_, buffer, written);
        }
        written_ += written;
        if (written_ - last_progress_update_ >= PROGRESS_UPDATE_BYTES) {
            last_progress_update_ = written_;
            const int percent =
                expected_size_ == 0
                    ? -1
                    : static_cast<int>(written_ * 100 / expected_size_);
            drawProgressBar(percent > 100 ? 100 : percent, written_);
        }
        return written;
    }

    bool overflowed() const { return overflowed_; }
    size_t bytesWritten() const { return written_; }

private:
    ImageBuffer &buffer_;
    size_t limit_;
    size_t expected_size_;
    size_t written_ = 0;
    size_t last_progress_update_ = 0;
    bool overflowed_ = false;
};

void copyText(char *destination, size_t capacity, const char *source) {
    if (capacity == 0) {
        return;
    }
    size_t length = 0;
    while (length + 1 < capacity && source[length] != '\0') {
        const char character = source[length];
        destination[length] =
            character == '\n' || character == '\r' ? ' ' : character;
        ++length;
    }
    destination[length] = '\0';
}

bool hit(int x, int y, int rx, int ry, int rw, int rh) {
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

void drawButton(const char *label, int x, int y, int width, int height,
                uint16_t background) {
    gfx->fillRoundRect(x, y, width, height, 7, background);
    gfx->drawRoundRect(x, y, width, height, 7, BORDER);
    gfx->setTextColor(TEXT);
    gfx->setTextSize(1);
    const int text_x =
        x + (width - static_cast<int>(strlen(label)) * 6) / 2;
    gfx->setCursor(text_x, y + 17);
    gfx->print(label);
}

void drawControls() {
    drawButton("BACK", BACK_X, BACK_Y, BACK_W, BACK_H, PANEL);
}

void drawCaptionText(const char *text, int x, int y, int max_x) {
    gfx->setCursor(x, y);
    while (*text != '\0' && gfx->getCursorX() + 6 <= max_x) {
        gfx->write(static_cast<uint8_t>(*text++));
    }
    if (*text != '\0' && gfx->getCursorX() + 18 <= max_x) {
        gfx->print("...");
    }
}

void drawProgressBar(int percent, size_t downloaded) {
    constexpr int BAR_X = 36;
    constexpr int BAR_Y = 286;
    constexpr int BAR_W = 408;
    constexpr int BAR_H = 18;
    constexpr int BAR_INNER_W = BAR_W - 4;
    constexpr int BAR_INNER_H = BAR_H - 4;

    gfx->fillRoundRect(BAR_X, BAR_Y, BAR_W, BAR_H, 5, PANEL);
    gfx->drawRoundRect(BAR_X, BAR_Y, BAR_W, BAR_H, 5, BORDER);
    gfx->fillRect(BAR_X + 2, BAR_Y + 2, BAR_INNER_W, BAR_INNER_H, BG);
    if (percent >= 0) {
        const int fill_width = BAR_INNER_W * percent / 100;
        if (fill_width > 0) {
            gfx->fillRect(BAR_X + 2, BAR_Y + 2, fill_width, BAR_INNER_H,
                          NEXT_COLOR);
        }
    } else {
        constexpr int SEGMENT_W = 64;
        const int travel = BAR_INNER_W - SEGMENT_W;
        const int segment_x =
            BAR_X + 2 +
            static_cast<int>((downloaded / 32768 * SEGMENT_W) % travel);
        gfx->fillRect(segment_x, BAR_Y + 2, SEGMENT_W, BAR_INNER_H,
                      NEXT_COLOR);
    }
    sys::display::flush();
}

void drawLoading(const char *message, int percent = -1) {
    gfx->fillScreen(BG);
    drawControls();
    gfx->setTextColor(ACCENT);
    gfx->setTextSize(2);
    gfx->setCursor(36, 206);
    gfx->print("MEMES");
    gfx->setTextColor(TEXT);
    gfx->setTextSize(1);
    gfx->setCursor(36, 244);
    gfx->print(message);
    if (percent >= 0) {
        drawProgressBar(percent, 0);
    }
    sys::display::flush();
}

void drawMessage(const char *message) {
    drawLoading(message);
}

bool waitForWifi() {
    constexpr uint32_t WIFI_WAIT_MS = 12000;
    const uint32_t started_at = millis();
    while (!sys::wifi::isConnected() &&
           static_cast<uint32_t>(millis() - started_at) < WIFI_WAIT_MS) {
        delay(100);
    }
    const bool connected = sys::wifi::isConnected();
    Serial0.printf("[memes] Wi-Fi %s\n", connected ? "connected" : "not connected");
    return connected;
}

bool ensureDns(const char *hostname, const char *label) {
    IPAddress address;
    if (WiFi.hostByName(hostname, address) == 1) {
        Serial0.printf("[memes] %s DNS resolved: %s -> %s\n", label, hostname,
                       address.toString().c_str());
        return true;
    }

    Serial0.printf(
        "[warning] %s DNS lookup failed for %s using resolver %s; trying public DNS\n",
        label, hostname, WiFi.dnsIP().toString().c_str());
    const IPAddress cloudflare_dns(1, 1, 1, 1);
    const IPAddress google_dns(8, 8, 8, 8);
    if (!WiFi.setDNS(cloudflare_dns, google_dns)) {
        Serial0.println("[error] Could not configure fallback DNS servers");
        return false;
    }
    delay(250);

    if (WiFi.hostByName(hostname, address) != 1) {
        Serial0.printf(
            "[error] %s DNS lookup still fails for %s with fallback DNS %s/%s\n",
            label, hostname, cloudflare_dns.toString().c_str(),
            google_dns.toString().c_str());
        return false;
    }

    Serial0.printf("[memes] %s DNS resolved with fallback: %s -> %s\n", label,
                   hostname, address.toString().c_str());
    return true;
}

bool syncClock() {
    if (time(nullptr) >= 1700000000) {
        Serial0.println("[memes] System clock already synchronized");
        return true;
    }

    if (!sys::wifi::startTimeSync()) {
        return false;
    }

    Serial0.printf("[memes] Synchronizing clock; IP=%s, gateway=%s, DNS=%s\n",
                   WiFi.localIP().toString().c_str(),
                   WiFi.gatewayIP().toString().c_str(),
                   WiFi.dnsIP().toString().c_str());
    IPAddress ntp_address;
    if (WiFi.hostByName("time.cloudflare.com", ntp_address) == 1) {
        Serial0.printf("[memes] NTP DNS resolved: time.cloudflare.com -> %s\n",
                       ntp_address.toString().c_str());
    } else {
        Serial0.println("[warning] Could not resolve time.cloudflare.com");
    }

    Serial0.println("[memes] Waiting for background NTP synchronization");
    constexpr uint32_t CLOCK_WAIT_MS = 30000;
    constexpr uint32_t LOG_INTERVAL_MS = 5000;
    const uint32_t started_at = millis();
    uint32_t last_log_at = started_at;
    while (static_cast<uint32_t>(millis() - started_at) < CLOCK_WAIT_MS) {
        if (time(nullptr) >= 1700000000) {
            Serial0.printf("[memes] System clock synchronized after %lu ms\n",
                           static_cast<unsigned long>(millis() - started_at));
            return true;
        }
        if (static_cast<uint32_t>(millis() - last_log_at) >= LOG_INTERVAL_MS) {
            Serial0.printf("[memes] Waiting for NTP (%lu seconds elapsed)\n",
                           static_cast<unsigned long>(
                               (millis() - started_at) / 1000));
            last_log_at = millis();
        }
        delay(100);
    }
    Serial0.printf("[error] NTP timed out after %lu ms; Wi-Fi status=%d, "
                   "system time=%lld\n",
                   static_cast<unsigned long>(CLOCK_WAIT_MS),
                   static_cast<int>(WiFi.status()),
                   static_cast<long long>(time(nullptr)));
    return false;
}

MetadataResult fetchMetadata(Meme &meme, const char *&error) {
    NetworkClientSecure client;
    client.useBuiltinCACertBundle();

    HTTPClient http;
    if (!http.begin(client, API_URL)) {
        Serial0.println("[memes] Could not start API request");
        error = "Could not start the meme service request.";
        return MetadataResult::FAILED;
    }
    http.setConnectTimeout(12000);
    http.setTimeout(12000);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    http.addHeader("Cache-Control", "no-cache, no-store");
    http.addHeader("Pragma", "no-cache");

    const int response_code = http.GET();
    Serial0.printf("[memes] API HTTP status: %d\n", response_code);
    if (response_code != HTTP_CODE_OK) {
        char client_error[128] = {};
        const int client_error_code =
            client.lastError(client_error, sizeof(client_error));
        Serial0.printf(
            "[error] Meme API request failed: HTTP %d, client error %d (%s)\n",
            response_code, client_error_code, client_error);
        http.end();
        error = "Meme service is unavailable. Tap anywhere to retry.";
        return MetadataResult::FAILED;
    }

    const String payload = http.getString();
    http.end();

    JsonDocument document;
    const DeserializationError parse_error =
        deserializeJson(document, payload);
    if (parse_error) {
        Serial0.printf("[error] Could not parse meme API response: %s\n",
                       parse_error.c_str());
        error = "Could not read the meme service response.";
        return MetadataResult::FAILED;
    }

    if (document["nsfw"].as<bool>() || document["spoiler"].as<bool>()) {
        Serial0.println("[memes] Skipping NSFW/spoiler result");
        return MetadataResult::SKIP;
    }

    const char *title = document["title"].as<const char *>();
    const char *subreddit = document["subreddit"].as<const char *>();
    const char *image_url = document["url"].as<const char *>();
    if (subreddit == nullptr || strcmp(subreddit, "ProgrammerHumor") != 0) {
        Serial0.printf("[memes] Skipping post from unexpected subreddit: %s\n",
                       subreddit == nullptr ? "(null)" : subreddit);
        return MetadataResult::SKIP;
    }
    if (title == nullptr || title[0] == '\0' || image_url == nullptr ||
        strncmp(image_url, "https://", 8) != 0) {
        Serial0.printf("[error] Meme metadata missing title or HTTPS URL: %s\n",
                       image_url == nullptr ? "(null)" : image_url);
        error = "Meme service returned incomplete details.";
        return MetadataResult::FAILED;
    }
    if (strlen(image_url) >= sizeof(meme.image_url)) {
        Serial0.printf("[error] Meme image URL exceeds %u bytes\n",
                       static_cast<unsigned>(sizeof(meme.image_url) - 1));
        error = "Meme service returned an invalid image URL.";
        return MetadataResult::FAILED;
    }

    const char *selected_image_url = image_url;
    int selected_preview_width = 0;
    const JsonArrayConst previews =
        document["preview"].as<JsonArrayConst>();
    for (JsonVariantConst preview : previews) {
        const char *preview_url = preview.as<const char *>();
        if (preview_url == nullptr ||
            strncmp(preview_url, REDDIT_PREVIEW_PREFIX,
                    sizeof(REDDIT_PREVIEW_PREFIX) - 1) != 0) {
            continue;
        }

        const char *width_value = strstr(preview_url, "width=");
        if (width_value == nullptr) {
            continue;
        }
        width_value += sizeof("width=") - 1;
        char *width_end = nullptr;
        const long preview_width = std::strtol(width_value, &width_end, 10);
        if (width_end == width_value || preview_width < SCREEN_WIDTH ||
            preview_width > MAX_REDDIT_PREVIEW_WIDTH ||
            strlen(preview_url) >= sizeof(meme.image_url)) {
            continue;
        }
        if (preview_width > selected_preview_width) {
            selected_image_url = preview_url;
            selected_preview_width = static_cast<int>(preview_width);
        }
    }

    copyText(meme.title, sizeof(meme.title), title);
    copyText(meme.subreddit, sizeof(meme.subreddit),
             subreddit == nullptr ? "" : subreddit);
    copyText(meme.image_url, sizeof(meme.image_url), selected_image_url);
    meme.from_jbzd = false;
    if (selected_preview_width > 0) {
        Serial0.printf("[memes] Using Reddit preview at %d px\n",
                       selected_preview_width);
    }
    Serial0.printf("[memes] Selected meme: title=\"%.70s\", subreddit=\"%.60s\"\n",
                   meme.title, meme.subreddit);
    Serial0.printf("[memes] Image URL: %s\n", meme.image_url);
    return MetadataResult::READY;
}

bool getHtmlAttribute(const String &html, int tag_start, int tag_end,
                      const char *name, char *value, size_t capacity) {
    char needle[20] = {};
    const int needle_length = snprintf(needle, sizeof(needle), " %s=", name);
    if (needle_length <= 0 ||
        static_cast<size_t>(needle_length) >= sizeof(needle)) {
        return false;
    }

    const int attribute_start = html.indexOf(needle, tag_start);
    if (attribute_start < tag_start ||
        attribute_start + needle_length >= tag_end) {
        return false;
    }

    int value_start = attribute_start + needle_length;
    const char quote = html.charAt(value_start);
    if (quote != '"' && quote != '\'') {
        return false;
    }
    ++value_start;
    const int value_end = html.indexOf(quote, value_start);
    if (value_end < value_start || value_end > tag_end) {
        return false;
    }

    const size_t length = static_cast<size_t>(value_end - value_start);
    if (length >= capacity) {
        return false;
    }
    for (size_t i = 0; i < length; ++i) {
        value[i] = html.charAt(value_start + static_cast<int>(i));
    }
    value[length] = '\0';
    return true;
}

bool hasSupportedImageExtension(const char *url) {
    const char *extension = strrchr(url, '.');
    if (extension == nullptr) {
        return false;
    }
    const char *query = strchr(extension, '?');
    const size_t length =
        query == nullptr ? strlen(extension)
                         : static_cast<size_t>(query - extension);
    char normalized[6] = {};
    if (length >= sizeof(normalized)) {
        return false;
    }
    for (size_t i = 0; i < length; ++i) {
        char character = extension[i];
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character - 'A' + 'a');
        }
        normalized[i] = character;
    }
    return strcmp(normalized, ".jpg") == 0 ||
           strcmp(normalized, ".jpeg") == 0 ||
           strcmp(normalized, ".png") == 0;
}

bool findNextJbzdPage(const String &html, char *next_page,
                      size_t capacity) {
    const int marker = html.indexOf("pagination-modern-next");
    if (marker < 0) {
        return false;
    }

    int anchor_start = marker;
    while (anchor_start > 0 && html.charAt(anchor_start) != '<') {
        --anchor_start;
    }
    const int anchor_end = html.indexOf('>', marker);
    if (anchor_start >= marker || anchor_end < marker ||
        html.charAt(anchor_start + 1) != 'a') {
        return false;
    }

    const String anchor = html.substring(anchor_start, anchor_end + 1);
    if (anchor.indexOf("disabled") >= 0) {
        return false;
    }

    char href[128] = {};
    if (!getHtmlAttribute(html, anchor_start, anchor_end, "href", href,
                          sizeof(href))) {
        return false;
    }

    if (strncmp(href, "/humor-memy/", 12) == 0) {
        snprintf(next_page, capacity, "https://jbzd.com.pl%s", href);
    } else {
        copyText(next_page, capacity, href);
    }
    return strncmp(next_page, "https://jbzd.com.pl/humor-memy/", 31) == 0;
}

void parseJbzdCandidates(const String &html, MemeFeed &feed) {
    feed.count = 0;
    feed.next_candidate = 0;
    size_t skipped_aspect = 0;
    size_t skipped_dimensions = 0;
    size_t skipped_format = 0;
    int article_start = html.indexOf("<article");

    while (article_start >= 0 && feed.count < MAX_CANDIDATES) {
        const int article_end = html.indexOf("</article>", article_start);
        if (article_end < 0) {
            break;
        }

        int image_start = article_start;
        while (feed.count < MAX_CANDIDATES) {
            image_start = html.indexOf("<img", image_start);
            if (image_start < 0 || image_start >= article_end) {
                break;
            }
            const int image_end = html.indexOf('>', image_start);
            if (image_end < 0 || image_end > article_end) {
                break;
            }

            char image_url[768] = {};
            char title[72] = {};
            char width_text[12] = {};
            char height_text[12] = {};
            const bool attributes_valid =
                getHtmlAttribute(html, image_start, image_end, "src",
                                 image_url, sizeof(image_url)) &&
                getHtmlAttribute(html, image_start, image_end, "alt", title,
                                 sizeof(title)) &&
                getHtmlAttribute(html, image_start, image_end, "width",
                                 width_text, sizeof(width_text)) &&
                getHtmlAttribute(html, image_start, image_end, "height",
                                 height_text, sizeof(height_text));

            image_start = image_end + 1;
            if (!attributes_valid ||
                strncmp(image_url, JBZD_IMAGE_PREFIX,
                        sizeof(JBZD_IMAGE_PREFIX) - 1) != 0) {
                continue;
            }
            if (!hasSupportedImageExtension(image_url)) {
                ++skipped_format;
                Serial0.printf("[memes] Skipping unsupported JBZD image: %s\n",
                               image_url);
                continue;
            }

            const int width = atoi(width_text);
            const int height = atoi(height_text);
            if (width <= 0 || height <= 0 ||
                width > MAX_IMAGE_DIMENSION ||
                height > MAX_IMAGE_DIMENSION) {
                ++skipped_dimensions;
                continue;
            }
            if (width * 100 < height * MIN_ASPECT_PERCENT ||
                width * 100 > height * MAX_ASPECT_PERCENT) {
                ++skipped_aspect;
                continue;
            }

            MemeCandidate &candidate = feed.candidates[feed.count++];
            copyText(candidate.title, sizeof(candidate.title), title);
            copyText(candidate.image_url, sizeof(candidate.image_url),
                     image_url);
            candidate.width = width;
            candidate.height = height;
        }

        article_start = html.indexOf("<article", article_end + 10);
    }

    for (size_t remaining = feed.count; remaining > 1; --remaining) {
        const size_t selected = esp_random() % remaining;
        MemeCandidate temporary = feed.candidates[remaining - 1];
        feed.candidates[remaining - 1] = feed.candidates[selected];
        feed.candidates[selected] = temporary;
    }

    Serial0.printf("[memes] JBZD page candidates: %u; skipped non-square: %u, "
                   "oversized: %u, unsupported formats: %u\n",
                   static_cast<unsigned>(feed.count),
                   static_cast<unsigned>(skipped_aspect),
                   static_cast<unsigned>(skipped_dimensions),
                   static_cast<unsigned>(skipped_format));
}

bool fetchJbzdListing(MemeFeed &feed, const char *&error) {
    if (feed.current_page[0] == '\0') {
        copyText(feed.current_page, sizeof(feed.current_page), LISTING_URL);
    }

    drawLoading("Loading JBZD memes...", 0);
    Serial0.printf("[memes] Fetching JBZD listing: %s\n", feed.current_page);
    NetworkClientSecure client;
    client.useBuiltinCACertBundle();

    HTTPClient http;
    if (!http.begin(client, feed.current_page)) {
        Serial0.println("[error] Could not start JBZD listing request");
        error = "Could not start the JBZD request.";
        return false;
    }
    http.setConnectTimeout(15000);
    http.setTimeout(15000);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    http.setUserAgent("Mozilla/5.0 (compatible; CosmoPhone/1.0; ESP32)");

    const int response_code = http.GET();
    Serial0.printf("[memes] JBZD listing HTTP status: %d\n", response_code);
    if (response_code != HTTP_CODE_OK) {
        char client_error[128] = {};
        const int client_error_code =
            client.lastError(client_error, sizeof(client_error));
        Serial0.printf(
            "[error] JBZD listing failed: HTTP %d, client error %d (%s)\n",
            response_code, client_error_code, client_error);
        http.end();
        error = "JBZD is unavailable. Check Wi-Fi and tap anywhere to retry.";
        return false;
    }

    const int content_length = http.getSize();
    if (content_length > static_cast<int>(MAX_LISTING_BYTES)) {
        Serial0.printf("[error] JBZD listing exceeds size limit: %d bytes\n",
                       content_length);
        http.end();
        error = "JBZD listing page is too large to read.";
        return false;
    }

    String html = http.getString();
    http.end();
    if (html.length() == 0 || html.length() > MAX_LISTING_BYTES) {
        Serial0.printf("[error] Invalid JBZD page size: %u bytes\n",
                       static_cast<unsigned>(html.length()));
        error = "Could not read the JBZD listing page.";
        return false;
    }

    parseJbzdCandidates(html, feed);
    feed.next_page[0] = '\0';
    findNextJbzdPage(html, feed.next_page, sizeof(feed.next_page));
    feed.loaded = true;
    Serial0.printf("[memes] JBZD listing bytes: %u; next page: %s\n",
                   static_cast<unsigned>(html.length()),
                   feed.next_page[0] == '\0' ? "none" : feed.next_page);
    return true;
}

ImageDownloadResult downloadImage(const Meme &meme, ImageFormat &format,
                                  const char *&error) {
    const size_t max_bytes = meme.from_jbzd ? MAX_JBZD_IMAGE_BYTES
                                            : MAX_IMAGE_BYTES;
    image_buffer.size = 0;
    image_buffer.position = 0;
    drawLoading("Downloading meme image...", 0);
    Serial0.printf("[memes] Downloading image: %s\n", meme.image_url);
    NetworkClientSecure client;
    client.useBuiltinCACertBundle();

    HTTPClient http;
    if (!http.begin(client, meme.image_url)) {
        Serial0.println("[error] Could not start image HTTP request");
        error = "Could not start the image download.";
        return ImageDownloadResult::FAILED;
    }
    http.setConnectTimeout(12000);
    http.setTimeout(12000);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    http.addHeader("Accept", "image/jpeg,image/png");
    const char *header_keys[] = {"Content-Type"};
    http.collectHeaders(header_keys, 1);

    const int response_code = http.GET();
    Serial0.printf("[memes] Image HTTP status: %d\n", response_code);
    if (response_code != HTTP_CODE_OK) {
        Serial0.printf("[error] Meme image request failed: HTTP %d\n",
                       response_code);
        http.end();
        if (response_code >= 400 && response_code < 500) {
            error = "Meme image is unavailable; skipping it.";
            return ImageDownloadResult::SKIP;
        }
        error = "Could not download the meme image. Tap anywhere to retry.";
        return ImageDownloadResult::FAILED;
    }

    const String content_type = http.header("Content-Type");
    const int content_length = http.getSize();
    Serial0.printf("[memes] Image Content-Type: \"%s\", Content-Length: %d\n",
                   content_type.c_str(), content_length);
    if (content_length > static_cast<int>(max_bytes)) {
        Serial0.printf("[error] Image exceeds %d-byte limit: %d bytes\n",
                       static_cast<int>(max_bytes), content_length);
        http.end();
        error = "Meme image is too large to download.";
        return ImageDownloadResult::SKIP;
    }

    const size_t expected_size =
        content_length > 0 ? static_cast<size_t>(content_length) : 0;
    const size_t buffer_capacity =
        expected_size > 0 ? expected_size : max_bytes;
    if (image_buffer.capacity < buffer_capacity) {
        if (image_buffer.data != nullptr) {
            heap_caps_free(image_buffer.data);
            image_buffer = {};
        }
        image_buffer.data = static_cast<uint8_t *>(heap_caps_malloc(
            buffer_capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (image_buffer.data == nullptr) {
            Serial0.printf(
                "[error] Could not allocate %u-byte PSRAM image buffer; "
                "free PSRAM=%u bytes\n",
                static_cast<unsigned>(buffer_capacity),
                static_cast<unsigned>(
                    heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
            http.end();
            error = "Not enough PSRAM to load this image.";
            return ImageDownloadResult::FAILED;
        }
        image_buffer.capacity = buffer_capacity;
    }

    LimitedBufferStream limited_stream(image_buffer, buffer_capacity,
                                       expected_size);
    const int downloaded = http.writeToStream(&limited_stream);
    limited_stream.flush();
    http.end();

    Serial0.printf("[memes] Image bytes received: %u\n",
                   static_cast<unsigned>(limited_stream.bytesWritten()));
    if (downloaded < 0 || limited_stream.overflowed() ||
        limited_stream.bytesWritten() == 0 ||
        (content_length >= 0 &&
         limited_stream.bytesWritten() !=
             static_cast<size_t>(content_length))) {
        Serial0.printf("[error] Image transfer incomplete: writeToStream=%d, "
                       "expected=%d, received=%u, overflow=%s\n",
                       downloaded, content_length,
                       static_cast<unsigned>(limited_stream.bytesWritten()),
                       limited_stream.overflowed() ? "yes" : "no");
        error = "Meme image download was incomplete.";
        return ImageDownloadResult::FAILED;
    }

    image_buffer.size = limited_stream.bytesWritten();
    drawProgressBar(100, limited_stream.bytesWritten());

    uint8_t signature[8] = {};
    const size_t signature_size =
        image_buffer.size < sizeof(signature) ? image_buffer.size
                                              : sizeof(signature);
    memcpy(signature, image_buffer.data, signature_size);
    if (signature_size >= 3 && signature[0] == 0xFF &&
        signature[1] == 0xD8 && signature[2] == 0xFF) {
        format = ImageFormat::JPEG;
        Serial0.println("[memes] Image signature: JPEG");
    } else if (signature_size == sizeof(signature) &&
               signature[0] == 0x89 && signature[1] == 'P' &&
               signature[2] == 'N' && signature[3] == 'G' &&
               signature[4] == 0x0D && signature[5] == 0x0A &&
               signature[6] == 0x1A && signature[7] == 0x0A) {
        format = ImageFormat::PNG;
        Serial0.println("[memes] Image signature: PNG");
    } else {
        Serial0.printf(
            "[error] Unsupported meme image: type=\"%s\", URL=%s, "
            "signature=%02X %02X %02X %02X %02X %02X %02X %02X\n",
            content_type.c_str(), meme.image_url, signature[0], signature[1],
            signature[2], signature[3], signature[4], signature[5],
            signature[6], signature[7]);
        error = "Unsupported image format. Tap anywhere to try another meme.";
        return ImageDownloadResult::SKIP;
    }

    if (content_type.length() > 0 &&
        !content_type.startsWith("image/jpeg") &&
        !content_type.startsWith("image/jpg") &&
        !content_type.startsWith("image/png") &&
        !content_type.startsWith("application/octet-stream")) {
        Serial0.printf("[memes] Warning: MIME type does not match supported "
                       "formats: \"%s\"\n",
                       content_type.c_str());
    }
    return ImageDownloadResult::READY;
}

int drawJpegBlock(JPEGDRAW *block) {
    gfx->draw16bitRGBBitmap(block->x, block->y, block->pPixels,
                            block->iWidth, block->iHeight);
    return 1;
}

int readProgressiveJpeg(void *context, uint8_t *buffer, size_t length) {
    auto *source = static_cast<ImageBuffer *>(context);
    if (source == nullptr || source->position > source->size) {
        return -1;
    }

    const size_t remaining = source->size - source->position;
    const size_t count = length < remaining ? length : remaining;
    if (count > 0) {
        memcpy(buffer, source->data + source->position, count);
        source->position += count;
    }
    return static_cast<int>(count);
}

void *allocateProgressiveJpeg(void *, size_t size) {
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

void freeProgressiveJpeg(void *, void *pointer) {
    heap_caps_free(pointer);
}

struct ProgressiveJpegRenderContext {
    lowzag_info_t *info;
    int target_width;
    int target_height;
    int origin_x;
    int last_target_y;
    bool failed;
    uint16_t line[SCREEN_WIDTH];
};

void drawProgressiveJpegRow(void *context, int y, int width,
                            const uint8_t *rgb) {
    auto *render = static_cast<ProgressiveJpegRenderContext *>(context);
    if (render == nullptr || render->info == nullptr || rgb == nullptr ||
        render->info->out_w <= 0 || render->info->out_h <= 0 ||
        width != render->info->out_w || y < 0 ||
        y >= render->info->out_h) {
        if (render != nullptr) {
            render->failed = true;
        }
        return;
    }

    if (render->target_width == 0) {
        render->target_width = render->info->out_w;
        render->target_height = render->info->out_h;
        if (render->target_width > SCREEN_WIDTH ||
            render->target_height > SCREEN_HEIGHT) {
            if (static_cast<int64_t>(render->target_width) * SCREEN_HEIGHT >=
                static_cast<int64_t>(render->target_height) * SCREEN_WIDTH) {
                render->target_height = static_cast<int>(
                    static_cast<int64_t>(render->target_height) * SCREEN_WIDTH /
                    render->target_width);
                render->target_width = SCREEN_WIDTH;
            } else {
                render->target_width = static_cast<int>(
                    static_cast<int64_t>(render->target_width) * SCREEN_HEIGHT /
                    render->target_height);
                render->target_height = SCREEN_HEIGHT;
            }
            if (render->target_width < 1) {
                render->target_width = 1;
            }
            if (render->target_height < 1) {
                render->target_height = 1;
            }
        }
        render->origin_x = (SCREEN_WIDTH - render->target_width) / 2;
    }

    const int target_y = y * render->target_height / render->info->out_h;
    if (target_y <= render->last_target_y) {
        return;
    }

    for (int target_x = 0; target_x < render->target_width; ++target_x) {
        const int source_x =
            target_x * render->info->out_w / render->target_width;
        const uint8_t *pixel = rgb + static_cast<size_t>(source_x) * 3;
        render->line[target_x] =
            static_cast<uint16_t>(((pixel[0] >> 3) << 11) |
                                  ((pixel[1] >> 2) << 5) |
                                  (pixel[2] >> 3));
    }

    gfx->draw16bitRGBBitmap(render->origin_x, target_y, render->line,
                            render->target_width, 1);
    render->last_target_y = target_y;
}

bool drawProgressiveJpeg(int image_width, int image_height,
                         const char *&error) {
    lowzag_cfg_t config = {};
    config.struct_size = sizeof(config);
    config.read = readProgressiveJpeg;
    config.read_ctx = &image_buffer;
    config.row = drawProgressiveJpegRow;
    config.alloc = allocateProgressiveJpeg;
    config.free = freeProgressiveJpeg;
    config.force_scale = 0;
    config.target_w = image_width;
    config.target_h = image_height;

    if (image_width > SCREEN_WIDTH || image_height > SCREEN_HEIGHT) {
        if (image_width * SCREEN_HEIGHT >= image_height * SCREEN_WIDTH) {
            config.target_w = SCREEN_WIDTH;
            config.target_h = static_cast<int>(
                static_cast<int64_t>(image_height) * SCREEN_WIDTH /
                image_width);
        } else {
            config.target_h = SCREEN_HEIGHT;
            config.target_w = static_cast<int>(
                static_cast<int64_t>(image_width) * SCREEN_HEIGHT /
                image_height);
        }
    }
    if (config.target_w < 1) {
        config.target_w = 1;
    }
    if (config.target_h < 1) {
        config.target_h = 1;
    }

    const size_t available_psram =
        heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    config.mem_limit = available_psram > JPEG_PSRAM_RESERVE
                           ? available_psram - JPEG_PSRAM_RESERVE
                           : available_psram;

    lowzag_estimate_t estimate = {};
    estimate.struct_size = sizeof(estimate);
    lowzag_err_t result =
        lowzag_estimate(&config, image_buffer.data, image_buffer.size,
                        &estimate);
    if (result != LOWZAG_OK) {
        Serial0.printf("[error] Progressive JPEG estimate failed: %s\n",
                       lowzag_strerror(result));
        error = "Could not size the progressive JPEG decoder.";
        return false;
    }
    if (estimate.src_w != image_width || estimate.src_h != image_height) {
        Serial0.printf(
            "[error] Progressive JPEG dimensions disagree: JPEGDEC=%dx%d, "
            "lowzag=%dx%d\n",
            image_width, image_height, estimate.src_w, estimate.src_h);
        error = "Progressive JPEG dimensions are inconsistent.";
        return false;
    }

    const size_t state_size = lowzag_state_size();
    const size_t state_alignment = lowzag_state_align();
    void *state = heap_caps_aligned_calloc(
        state_alignment, 1, state_size,
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (state == nullptr) {
        Serial0.printf(
            "[error] Could not allocate %u-byte progressive JPEG state; "
            "free internal RAM=%u bytes\n",
            static_cast<unsigned>(state_size),
            static_cast<unsigned>(
                heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
        error = "Not enough internal RAM to decode this JPEG.";
        return false;
    }

    lowzag_info_t info = {};
    info.struct_size = sizeof(info);
    ProgressiveJpegRenderContext render = {
        &info, 0, 0, 0, -1, false, {}};
    config.row_ctx = &render;
    config.state = state;
    image_buffer.position = 0;
    result = lowzag_decode(&config, &info);
    heap_caps_free(state);

    if (result != LOWZAG_OK || render.failed) {
        Serial0.printf(
            "[error] Progressive JPEG decode failed: %s (rows=%d/%d)\n",
            lowzag_strerror(result), info.rows_delivered, info.out_h);
        error = "Could not decode this progressive JPEG.";
        return false;
    }

    Serial0.printf(
        "[memes] Progressive JPEG decoded at %dx%d -> %dx%d, scale 1/%d, "
        "%u bytes\n",
        info.src_w, info.src_h, info.out_w, info.out_h, info.scale,
        static_cast<unsigned>(info.peak_alloc));
    return true;
}

size_t readImageBuffer(ImageBuffer &source, uint8_t *buffer, size_t length) {
    if (source.position > source.size) {
        return 0;
    }
    const size_t remaining = source.size - source.position;
    const size_t count = length < remaining ? length : remaining;
    if (count > 0) {
        memcpy(buffer, source.data + source.position, count);
        source.position += count;
    }
    return count;
}

bool seekImageBuffer(ImageBuffer &source, int32_t position) {
    if (position < 0 || static_cast<size_t>(position) > source.size) {
        return false;
    }
    source.position = static_cast<size_t>(position);
    return true;
}

void *openPng(const char *, int32_t *size) {
    if (image_buffer.data == nullptr ||
        image_buffer.size > static_cast<size_t>(INT32_MAX)) {
        return nullptr;
    }
    image_buffer.position = 0;
    *size = static_cast<int32_t>(image_buffer.size);
    return &image_buffer;
}

void closePng(void *) {}

int32_t readPng(PNGFILE *image, uint8_t *buffer, int32_t length) {
    if (length < 0) {
        return 0;
    }
    return static_cast<int32_t>(readImageBuffer(
        *static_cast<ImageBuffer *>(image->fHandle), buffer,
        static_cast<size_t>(length)));
}

int32_t seekPng(PNGFILE *image, int32_t position) {
    return seekImageBuffer(*static_cast<ImageBuffer *>(image->fHandle),
                           position)
               ? 1
               : 0;
}

int drawPngBlock(PNGDRAW *block) {
    if (block->iWidth > MAX_PNG_WIDTH ||
        png_render.source_height <= 0 ||
        png_render.target_height <= 0) {
        return 0;
    }

    png_decoder.getLineAsRGB565(block, png_line_buffer,
                                PNG_RGB565_LITTLE_ENDIAN, BG);
    const int target_y =
        block->y * png_render.target_height / png_render.source_height;
    if (target_y == png_render.last_target_y) {
        return 1;
    }
    png_render.last_target_y = target_y;

    for (int target_x = 0; target_x < png_render.target_width; ++target_x) {
        const int source_x =
            target_x * png_render.source_width / png_render.target_width;
        png_scaled_line[target_x] = png_line_buffer[source_x];
    }
    gfx->draw16bitRGBBitmap(png_render.origin_x,
                            png_render.origin_y + target_y,
                            png_scaled_line, png_render.target_width, 1);
    return 1;
}

bool drawImage(const Meme &meme, ImageFormat format, const char *&error) {
    gfx->fillScreen(BG);
    bool decoded = false;

    if (format == ImageFormat::JPEG) {
        if (!jpeg_decoder.openRAM(image_buffer.data,
                                  static_cast<int>(image_buffer.size),
                                  drawJpegBlock)) {
            Serial0.println("[error] JPEGDEC could not open downloaded image");
            error = "Meme image is not a supported JPEG.";
            return false;
        }
        jpeg_decoder.setPixelType(RGB565_LITTLE_ENDIAN);

        const int image_width = jpeg_decoder.getWidth();
        const int image_height = jpeg_decoder.getHeight();
        const int jpeg_type = jpeg_decoder.getJPEGType();
        Serial0.printf("[memes] JPEG dimensions: %d x %d, type=%d\n",
                       image_width, image_height, jpeg_type);
        if (image_width <= 0 || image_height <= 0 ||
            image_width > MAX_JPEG_DIMENSION ||
            image_height > MAX_JPEG_DIMENSION ||
            (meme.from_jbzd &&
             (image_width > MAX_IMAGE_DIMENSION ||
              image_height > MAX_IMAGE_DIMENSION))) {
            Serial0.printf(
                "[warning] Skipping unsupported JPEG dimensions: %d x %d "
                "(maximum %dpx)\n",
                image_width, image_height, MAX_JPEG_DIMENSION);
            jpeg_decoder.close();
            error = "Meme image dimensions are unsupported.";
            return false;
        }
        if (jpeg_type != JPEG_MODE_BASELINE &&
            jpeg_type != JPEG_MODE_PROGRESSIVE) {
            Serial0.printf(
                "[warning] Skipping unsupported JPEG type %d\n",
                jpeg_type);
            jpeg_decoder.close();
            error = "Meme image uses an unsupported JPEG type.";
            return false;
        }

        if (jpeg_type == JPEG_MODE_PROGRESSIVE) {
            jpeg_decoder.close();
            if (!drawProgressiveJpeg(image_width, image_height, error)) {
                return false;
            }
            decoded = true;
        } else {
            int scale = 1;
            while (scale < 8 &&
                   (image_width / scale > SCREEN_WIDTH ||
                    image_height / scale > SCREEN_HEIGHT)) {
                scale *= 2;
            }

            const int scaled_width = (image_width + scale - 1) / scale;
            const int scaled_height = (image_height + scale - 1) / scale;
            const int draw_x = (SCREEN_WIDTH - scaled_width) / 2;
            const int scale_option =
                scale == 2 ? JPEG_SCALE_HALF
                           : scale == 4 ? JPEG_SCALE_QUARTER
                                        : scale == 8 ? JPEG_SCALE_EIGHTH : 0;
            const int scaled_mcu_extent = 16 / scale;
            const int framebuffer_width =
                ((scaled_width + scaled_mcu_extent - 1) /
                 scaled_mcu_extent) *
                scaled_mcu_extent;
            const int framebuffer_height =
                ((scaled_height + scaled_mcu_extent - 1) /
                 scaled_mcu_extent) *
                scaled_mcu_extent;
            const size_t framebuffer_pixels =
                static_cast<size_t>(framebuffer_height - 1) * image_width +
                framebuffer_width;
            uint16_t *framebuffer = static_cast<uint16_t *>(
                heap_caps_malloc(framebuffer_pixels * sizeof(uint16_t),
                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (framebuffer == nullptr) {
                Serial0.printf(
                    "[error] Could not allocate %u-byte JPEG framebuffer; "
                    "free PSRAM=%u bytes\n",
                    static_cast<unsigned>(framebuffer_pixels *
                                          sizeof(uint16_t)),
                    static_cast<unsigned>(
                        heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
                jpeg_decoder.close();
                error = "Not enough PSRAM to decode this JPEG.";
                return false;
            }
            jpeg_decoder.setFramebuffer(framebuffer);
            const int decode_result =
                jpeg_decoder.decode(draw_x, 0, scale_option);
            decoded = decode_result != 0;
            jpeg_decoder.close();
            if (decoded) {
                for (int row = 1; row < scaled_height; ++row) {
                    memmove(framebuffer +
                                static_cast<size_t>(row) * scaled_width,
                            framebuffer +
                                static_cast<size_t>(row) * image_width,
                            static_cast<size_t>(scaled_width) *
                                sizeof(uint16_t));
                }
                gfx->draw16bitRGBBitmap(draw_x, 0, framebuffer,
                                        scaled_width, scaled_height);
            }
            heap_caps_free(framebuffer);
            if (!decoded) {
                Serial0.printf("[error] JPEG decode failed: %d\n",
                               decode_result);
            }
        }
    } else if (format == ImageFormat::PNG) {
        const int open_result = png_decoder.open(
            "", openPng, closePng, readPng, seekPng, drawPngBlock);
        if (open_result != PNG_SUCCESS) {
            Serial0.printf("[error] PNG decoder open error: %d\n",
                           png_decoder.getLastError());
            error = "PNG decoder could not open this meme.";
            return false;
        }

        const int image_width = png_decoder.getWidth();
        const int image_height = png_decoder.getHeight();
        Serial0.printf("[memes] PNG dimensions: %d x %d, %d bpp, type %d\n",
                       image_width, image_height, png_decoder.getBpp(),
                       png_decoder.getPixelType());
        if (image_width <= 0 || image_height <= 0 ||
            image_width > MAX_PNG_WIDTH ||
            (meme.from_jbzd &&
             (image_width > MAX_IMAGE_DIMENSION ||
              image_height > MAX_IMAGE_DIMENSION))) {
            Serial0.printf("[warning] PNG dimensions exceed supported limit "
                           "(max %d px): %d x %d\n",
                           MAX_IMAGE_DIMENSION, image_width, image_height);
            png_decoder.close();
            error = "PNG dimensions are not supported.";
            return false;
        }

        png_render.source_width = image_width;
        png_render.source_height = image_height;
        png_render.target_width = image_width;
        png_render.target_height = image_height;
        if (image_width > SCREEN_WIDTH || image_height > SCREEN_HEIGHT) {
            if (image_width * SCREEN_HEIGHT > image_height * SCREEN_WIDTH) {
                png_render.target_width = SCREEN_WIDTH;
                png_render.target_height =
                    image_height * SCREEN_WIDTH / image_width;
            } else {
                png_render.target_height = SCREEN_HEIGHT;
                png_render.target_width =
                    image_width * SCREEN_HEIGHT / image_height;
            }
        }
        if (png_render.target_width < 1) {
            png_render.target_width = 1;
        }
        if (png_render.target_height < 1) {
            png_render.target_height = 1;
        }
        png_render.origin_x = (SCREEN_WIDTH - png_render.target_width) / 2;
        png_render.origin_y = 0;
        png_render.last_target_y = -1;

        const int decode_result = png_decoder.decode(nullptr, PNG_FAST_PALETTE);
        decoded = decode_result == PNG_SUCCESS;
        png_decoder.close();
        if (!decoded) {
            Serial0.printf("[error] PNG decode error: %d\n", decode_result);
            error = "Could not decode this PNG meme.";
            return false;
        }
    } else {
        Serial0.println("[error] drawImage called with unsupported format");
        error = "Unsupported image format.";
        return false;
    }

    if (!decoded) {
        Serial0.println("[error] Meme image decoder returned failure");
        error = "Could not decode this meme image.";
        return false;
    }

    gfx->fillRect(0, CAPTION_Y, SCREEN_WIDTH,
                  SCREEN_HEIGHT - CAPTION_Y, BG);
    gfx->setTextColor(TEXT);
    gfx->setTextSize(1);
    drawCaptionText(meme.title, 12, CAPTION_Y + 14, BACK_X - 8);
    gfx->setTextColor(ACCENT);
    if (meme.from_jbzd) {
        drawCaptionText("JBZD", 12, CAPTION_Y + 36, BACK_X - 8);
    } else if (meme.subreddit[0] != '\0') {
        gfx->setCursor(12, CAPTION_Y + 36);
        gfx->print("r/");
        drawCaptionText(meme.subreddit, gfx->getCursorX(), CAPTION_Y + 36,
                        BACK_X - 8);
    }
    drawControls();
    sys::display::flush();
    return true;
}

bool loadNextMeme(Meme &meme, const char *&error) {
    drawLoading("Waiting for Wi-Fi...", 5);
    if (!waitForWifi()) {
        error = "Wi-Fi is not connected. Check Settings and retry.";
        return false;
    }
    drawLoading("Checking network DNS...", 12);
    if (!ensureDns("meme-api.com", "API")) {
        error = "DNS lookup failed. Check Wi-Fi DNS or captive portal.";
        return false;
    }
    drawLoading("Checking secure connection...", 15);
    if (!syncClock()) {
        error = "Could not verify secure connection time.";
        return false;
    }

    constexpr int MAX_IMAGE_ATTEMPTS = 3;
    for (int image_attempt = 0; image_attempt < MAX_IMAGE_ATTEMPTS;
         ++image_attempt) {
        drawLoading("Fetching meme details...", 25);
        MetadataResult result = MetadataResult::FAILED;
        for (int metadata_attempt = 0; metadata_attempt < 3;
             ++metadata_attempt) {
            Serial0.printf("[memes] Metadata attempt %d/3\n",
                           metadata_attempt + 1);
            result = fetchMetadata(meme, error);
            if (result != MetadataResult::SKIP) {
                break;
            }
        }
        if (result == MetadataResult::SKIP) {
            error = "No suitable meme found. Tap anywhere to try again.";
            return false;
        }
        if (result != MetadataResult::READY) {
            return false;
        }
        if (strcmp(meme.image_url, last_displayed_image_url) == 0) {
            Serial0.println("[memes] API repeated the last image; trying another");
            continue;
        }

        ImageFormat format = ImageFormat::UNSUPPORTED;
        const ImageDownloadResult download_result =
            downloadImage(meme, format, error);
        if (download_result == ImageDownloadResult::FAILED) {
            return false;
        }
        if (download_result == ImageDownloadResult::SKIP) {
            Serial0.println("[memes] Skipping unsupported image; fetching next meme");
            continue;
        }
        drawLoading("Decoding meme image...", 100);
        if (drawImage(meme, format, error)) {
            copyText(last_displayed_image_url,
                     sizeof(last_displayed_image_url), meme.image_url);
            return true;
        }
        Serial0.println("[memes] Skipping unusable image; fetching next meme");
    }
    error = "Could not decode several memes. Tap anywhere to continue.";
    return false;
}

bool loadNextJbzdMeme(Meme &meme, const char *&error) {
    drawLoading("Waiting for Wi-Fi...", 5);
    if (!waitForWifi()) {
        error = "Wi-Fi is not connected. Check Settings and retry.";
        return false;
    }
    drawLoading("Checking JBZD DNS...", 12);
    if (!ensureDns("jbzd.com.pl", "JBZD")) {
        error = "Could not resolve JBZD. Check Wi-Fi DNS or captive portal.";
        return false;
    }
    drawLoading("Checking secure connection...", 15);
    if (!syncClock()) {
        error = "Could not verify secure connection time.";
        return false;
    }

    constexpr int MAX_IMAGE_ATTEMPTS = 3;
    int image_attempts = 0;
    for (int page_attempt = 0;
         page_attempt < 8 && image_attempts < MAX_IMAGE_ATTEMPTS;
         ++page_attempt) {
        if (jbzd_feed.loaded &&
            jbzd_feed.next_candidate >= jbzd_feed.count) {
            if (jbzd_feed.next_page[0] != '\0') {
                copyText(jbzd_feed.current_page,
                         sizeof(jbzd_feed.current_page),
                         jbzd_feed.next_page);
            } else {
                copyText(jbzd_feed.current_page,
                         sizeof(jbzd_feed.current_page), LISTING_URL);
            }
            jbzd_feed.loaded = false;
        }

        if (!jbzd_feed.loaded &&
            !fetchJbzdListing(jbzd_feed, error)) {
            return false;
        }
        if (jbzd_feed.count == 0) {
            continue;
        }

        while (jbzd_feed.next_candidate < jbzd_feed.count &&
               image_attempts < MAX_IMAGE_ATTEMPTS) {
            const MemeCandidate &candidate =
                jbzd_feed.candidates[jbzd_feed.next_candidate++];
            ++image_attempts;
            copyText(meme.title, sizeof(meme.title), candidate.title);
            copyText(meme.image_url, sizeof(meme.image_url),
                     candidate.image_url);
            meme.subreddit[0] = '\0';
            meme.from_jbzd = true;
            if (strcmp(meme.image_url, last_displayed_image_url) == 0) {
                Serial0.println(
                    "[memes] JBZD repeated the last image; trying another");
                continue;
            }
            Serial0.printf("[memes] JBZD image: %dx%d, title=\"%.70s\"\n",
                           candidate.width, candidate.height, meme.title);
            Serial0.printf("[memes] JBZD image URL: %s\n", meme.image_url);

            ImageFormat format = ImageFormat::UNSUPPORTED;
            const ImageDownloadResult download_result =
                downloadImage(meme, format, error);
            if (download_result == ImageDownloadResult::FAILED) {
                return false;
            }
            if (download_result == ImageDownloadResult::SKIP) {
                Serial0.println(
                    "[memes] Skipping unsupported JBZD image; trying next");
                continue;
            }
            drawLoading("Decoding JBZD image...", 100);
            if (drawImage(meme, format, error)) {
                copyText(last_displayed_image_url,
                         sizeof(last_displayed_image_url), meme.image_url);
                return true;
            }
            Serial0.println(
                "[memes] Skipping unsupported JBZD image; trying next");
        }
    }

    if (image_attempts == 0) {
        Serial0.println("[error] No small, square-ish JBZD images found");
        error = "No small, square-ish JBZD memes found. Tap anywhere to retry.";
    } else {
        Serial0.println("[error] No decodable JBZD image found after skip attempts");
        error =
            "Could not load a suitable JBZD image. Tap anywhere to continue.";
    }
    return false;
}

void releaseImageBuffer() {
    if (image_buffer.data != nullptr) {
        heap_caps_free(image_buffer.data);
        image_buffer = {};
    }
}

}  // namespace

void run() {
    Meme meme = {};
    const char *error = nullptr;
    if (!loadNextMeme(meme, error)) {
        drawMessage(error);
    }

    while (true) {
        sys::touch::Point point = {0, 0};
        if (!sys::touch::getTouch(point)) {
            delay(10);
            continue;
        }
        while (sys::touch::isTouched()) {
            delay(10);
        }

        if (hit(point.x, point.y, BACK_X, BACK_Y, BACK_W, BACK_H)) {
            releaseImageBuffer();
            return;
        }
        if (!loadNextMeme(meme, error)) {
            drawMessage(error);
        }
    }
}

void runJbzd() {
    Meme meme = {};
    const char *error = nullptr;
    if (!loadNextJbzdMeme(meme, error)) {
        drawMessage(error);
    }

    while (true) {
        sys::touch::Point point = {0, 0};
        if (!sys::touch::getTouch(point)) {
            delay(10);
            continue;
        }
        while (sys::touch::isTouched()) {
            delay(10);
        }

        if (hit(point.x, point.y, BACK_X, BACK_Y, BACK_W, BACK_H)) {
            releaseImageBuffer();
            return;
        }
        if (!loadNextJbzdMeme(meme, error)) {
            drawMessage(error);
        }
    }
}

}  // namespace apps::memes
