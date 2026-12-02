#include "memes.h"

#include "system/display.h"
#include "system/touch.h"
#include "system/wifi.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <JPEGDEC.h>
// JPEGDEC and PNGdec define the same byte-order helper macros.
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
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <lowzag.h>

#include <algorithm>
#include <cstring>
#include <new>
#include <vector>

namespace apps::memes {

namespace {

constexpr int W = SCREEN_W;
constexpr int H = SCREEN_H;

// ---- Layout: image on top, caption strip with controls below ----
constexpr int IMAGE_H = 420;
constexpr int STRIP_Y = IMAGE_H;
constexpr int BACK_X = 8, BACK_Y = STRIP_Y + 8, BACK_W = 44, BACK_H = 44;
constexpr int SOURCE_W = 88, SOURCE_X = W - SOURCE_W - 8, SOURCE_Y = STRIP_Y + 10, SOURCE_H = 40;
constexpr int CAPTION_X = BACK_X + BACK_W + 10, CAPTION_MAX_X = SOURCE_X - 8;
constexpr int SWIPE_MIN_DX = 60;

constexpr uint16_t COL_BG = 0x0841;
constexpr uint16_t COL_STRIP = 0x1082;
constexpr uint16_t COL_ACCENT = 0x07FF;
constexpr uint16_t COL_BTN = 0x2145;
constexpr uint16_t COL_TEXT = 0xFFFF;
constexpr uint16_t COL_SUB = 0x7BEF;
constexpr uint16_t COL_ERR = 0xF800;

// ---- Fetching ----
constexpr int AHEAD = 2;   // slides prepared ahead of the one shown
constexpr int BEHIND = 3;  // slides kept for swiping back
constexpr size_t MAX_IMAGE_BYTES = 1536 * 1024;
constexpr size_t MAX_JSON_BYTES = 16 * 1024;
constexpr size_t MAX_LISTING_BYTES = 512 * 1024;
constexpr uint32_t HTTP_TIMEOUT_MS = 12000;
constexpr uint32_t RETRY_DELAY_MS = 3000;
constexpr int MAX_DECODE_DIMENSION = 4096;
constexpr size_t LOWZAG_PSRAM_RESERVE = 512 * 1024;
constexpr int MAX_REDDIT_PREVIEW_WIDTH = 960;
constexpr size_t RECENT_URLS = 48;  // remembered to avoid showing the same meme twice

constexpr char REDDIT_API_URL[] = "https://meme-api.com/gimme/ProgrammerHumor";
constexpr char REDDIT_PREVIEW_PREFIX[] = "https://preview.redd.it/";
constexpr char JBZD_LISTING_URL[] = "https://jbzd.com.pl/humor-memy";
constexpr char JBZD_IMAGE_PREFIX[] = "https://i1.jbzd.com.pl/contents/";
constexpr char USER_AGENT[] = "Mozilla/5.0 (compatible; CosmoPhone/1.0; ESP32)";

enum class Source : uint8_t { REDDIT, JBZD };

struct Slide {
    uint16_t *pixels;  // W x IMAGE_H RGB565, PSRAM
    char title[160];
    Source source;
};

// Shared between the UI and the worker; guarded by `lock` unless noted.
struct State {
    SemaphoreHandle_t lock;
    std::vector<Slide *> slides;  // history, the current slide, then prefetched ones
    int current = -1;             // index into slides, -1 while nothing has loaded
    Source source = Source::REDDIT;
    uint32_t generation = 0;      // bumped when the source changes; stale results are dropped
    bool stop = false;            // set by the UI on exit; the worker frees everything
    char status[96] = "Starting...";
    bool error = false;
    int progress = -1;            // download progress 0-100, -1 if unknown
    TaskHandle_t worker = nullptr;
};

struct Guard {
    SemaphoreHandle_t l;
    explicit Guard(SemaphoreHandle_t lock) : l(lock) { xSemaphoreTake(l, portMAX_DELAY); }
    ~Guard() { xSemaphoreGive(l); }
};

void setStatus(State *s, const char *text, bool error = false, int progress = -1) {
    Guard g(s->lock);
    strlcpy(s->status, text, sizeof(s->status));
    s->error = error;
    s->progress = progress;
}

void freeSlide(Slide *slide) {
    if (!slide) return;
    heap_caps_free(slide->pixels);
    delete slide;
}

// =============================================================================================
// Worker side: everything below runs only in the worker task.
// =============================================================================================

// ---- HTTP into a bounded PSRAM buffer ----

struct Buffer {
    uint8_t *data = nullptr;
    size_t size = 0;
    size_t capacity = 0;
    ~Buffer() { heap_caps_free(data); }
};

class BufferStream final : public Stream {
public:
    BufferStream(Buffer &buf, size_t expected, State *state, bool reportProgress)
        : buf_(buf), expected_(expected), state_(state), report_(reportProgress) {}

    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override {}
    size_t write(uint8_t b) override { return write(&b, 1); }
    size_t write(const uint8_t *data, size_t len) override {
        const size_t room = buf_.capacity - buf_.size;
        if (len > room) {
            overflow_ = true;
            setWriteError();
            len = room;
        }
        memcpy(buf_.data + buf_.size, data, len);
        buf_.size += len;
        if (report_ && expected_ > 0) {
            const int pct = (int)std::min<size_t>(100, buf_.size * 100 / expected_);
            if (pct >= lastPct_ + 5) {
                lastPct_ = pct;
                Guard g(state_->lock);
                state_->progress = pct;
            }
        }
        return len;
    }
    bool overflowed() const { return overflow_; }

private:
    Buffer &buf_;
    size_t expected_;
    State *state_;
    bool report_;
    bool overflow_ = false;
    int lastPct_ = 0;
};

// Returns the HTTP status (200 on success), or a negative HTTPClient error.
int httpGet(State *s, const char *url, Buffer &out, size_t maxBytes, bool reportProgress) {
    NetworkClientSecure client;
    client.useBuiltinCACertBundle();
    HTTPClient http;
    if (!http.begin(client, url)) return -1;
    http.setConnectTimeout(HTTP_TIMEOUT_MS);
    http.setTimeout(HTTP_TIMEOUT_MS);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    http.setUserAgent(USER_AGENT);
    http.addHeader("Cache-Control", "no-cache");

    const int code = http.GET();
    if (code != HTTP_CODE_OK) {
        http.end();
        return code;
    }
    const int length = http.getSize();  // -1 for chunked responses
    if (length > (int)maxBytes) {
        http.end();
        return HTTP_CODE_PAYLOAD_TOO_LARGE;
    }
    out.capacity = length > 0 ? (size_t)length : maxBytes;
    out.size = 0;
    heap_caps_free(out.data);
    out.data = (uint8_t *)heap_caps_malloc(out.capacity + 1, MALLOC_CAP_SPIRAM);
    if (!out.data) {
        http.end();
        return HTTPC_ERROR_TOO_LESS_RAM;
    }
    BufferStream sink(out, length > 0 ? (size_t)length : 0, s, reportProgress);
    const int written = http.writeToStream(&sink);
    http.end();
    if (sink.overflowed()) return HTTP_CODE_PAYLOAD_TOO_LARGE;
    if (written < 0) return written;
    out.data[out.size] = 0;  // lets text responses be used as C strings
    return HTTP_CODE_OK;
}

// ---- Decoding into a slide (fit inside W x IMAGE_H, letterboxed) ----

struct Fit {
    int srcW, srcH, dstW, dstH, ox, oy;
};

Fit fitInto(int srcW, int srcH) {
    Fit f{srcW, srcH, W, IMAGE_H, 0, 0};
    if ((int64_t)srcW * IMAGE_H > (int64_t)srcH * W) {
        f.dstH = std::max(1, (int)((int64_t)srcH * W / srcW));
    } else {
        f.dstW = std::max(1, (int)((int64_t)srcW * IMAGE_H / srcH));
    }
    f.ox = (W - f.dstW) / 2;
    f.oy = (IMAGE_H - f.dstH) / 2;
    return f;
}

// Nearest-neighbour resampling of one source row into every target row it covers.
struct RowSink {
    uint16_t *canvas;
    Fit fit;
    uint16_t line[W];

    void put(int srcY, const uint16_t *row) {
        const int y0 = (int)((int64_t)srcY * fit.dstH / fit.srcH);
        const int y1 = (int)((int64_t)(srcY + 1) * fit.dstH / fit.srcH);
        if (y1 <= y0) return;
        for (int x = 0; x < fit.dstW; x++) line[x] = row[(int64_t)x * fit.srcW / fit.dstW];
        for (int y = y0; y < y1 && y < fit.dstH; y++) {
            memcpy(canvas + (fit.oy + y) * W + fit.ox, line, fit.dstW * sizeof(uint16_t));
        }
    }
};

// All decoder state (~100 KB) lives in PSRAM and only while the worker runs, so it doesn't take
// internal RAM from Wi-Fi or other apps.
struct LowzagRows {
    bool started;
    bool failed;
    uint16_t row[MAX_DECODE_DIMENSION];
};

struct Decoders {
    JPEGDEC jpeg;
    PNG png;
    RowSink sink;
    uint16_t pngLine[8192];
    LowzagRows lz;
};
Decoders *dec = nullptr;

struct JpegTarget {
    uint16_t *pixels;
    int w, h;
};
JpegTarget jpegTarget;

int onJpegBlock(JPEGDRAW *d) {
    // Blocks can extend past the image edge (MCU padding); clip them.
    for (int y = 0; y < d->iHeight && d->y + y < jpegTarget.h; y++) {
        const int n = std::min(d->iWidth, jpegTarget.w - d->x);
        if (n > 0) memcpy(jpegTarget.pixels + (d->y + y) * jpegTarget.w + d->x, d->pPixels + y * d->iWidth, n * 2);
    }
    return 1;
}

bool decodeBaselineJpeg(const Buffer &img, int w, int h, const char *&error) {
    // Let JPEGDEC downscale by 2/4/8 while the result still covers the target size.
    int scale = 1;
    const Fit full = fitInto(w, h);
    while (scale < 8 && w / (scale * 2) >= full.dstW && h / (scale * 2) >= full.dstH) scale *= 2;
    const int sw = (w + scale - 1) / scale, sh = (h + scale - 1) / scale;
    jpegTarget = {(uint16_t *)heap_caps_malloc((size_t)sw * sh * 2, MALLOC_CAP_SPIRAM), sw, sh};
    if (!jpegTarget.pixels) {
        error = "Not enough memory for this image";
        return false;
    }
    if (!dec->jpeg.openRAM(img.data, (int)img.size, onJpegBlock)) {
        heap_caps_free(jpegTarget.pixels);
        error = "Unsupported JPEG";
        return false;
    }
    dec->jpeg.setPixelType(RGB565_LITTLE_ENDIAN);
    const int option = scale == 2 ? JPEG_SCALE_HALF : scale == 4 ? JPEG_SCALE_QUARTER : scale == 8 ? JPEG_SCALE_EIGHTH : 0;
    const bool ok = dec->jpeg.decode(0, 0, option) != 0;
    dec->jpeg.close();
    if (ok) {
        dec->sink.fit = fitInto(sw, sh);
        for (int y = 0; y < sh; y++) dec->sink.put(y, jpegTarget.pixels + y * sw);
    } else {
        error = "Couldn't decode JPEG";
    }
    heap_caps_free(jpegTarget.pixels);
    return ok;
}

// Progressive JPEG via lowzag.
struct LowzagSource {
    const Buffer *img;
    size_t pos;
};

int lowzagRead(void *ctx, uint8_t *dst, size_t len) {
    auto *src = (LowzagSource *)ctx;
    const size_t n = std::min(len, src->img->size - src->pos);
    memcpy(dst, src->img->data + src->pos, n);
    src->pos += n;
    return (int)n;
}

void *lowzagAlloc(void *, size_t size) {
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

void lowzagFree(void *, void *p) {
    heap_caps_free(p);
}

void lowzagRow(void *ctx, int y, int width, const uint8_t *rgb) {
    auto *info = (lowzag_info_t *)ctx;
    if (!rgb || width != info->out_w || width > MAX_DECODE_DIMENSION || y < 0 || y >= info->out_h) {
        dec->lz.failed = true;
        return;
    }
    if (!dec->lz.started) {
        dec->sink.fit = fitInto(info->out_w, info->out_h);
        dec->lz.started = true;
    }
    for (int x = 0; x < width; x++, rgb += 3) {
        dec->lz.row[x] = (uint16_t)(((rgb[0] >> 3) << 11) | ((rgb[1] >> 2) << 5) | (rgb[2] >> 3));
    }
    dec->sink.put(y, dec->lz.row);
}

bool decodeProgressiveJpeg(const Buffer &img, int w, int h, const char *&error) {
    const Fit target = fitInto(w, h);
    LowzagSource src{&img, 0};
    lowzag_info_t info = {};
    info.struct_size = sizeof(info);

    lowzag_cfg_t cfg = {};
    cfg.struct_size = sizeof(cfg);
    cfg.read = lowzagRead;
    cfg.read_ctx = &src;
    cfg.row = lowzagRow;
    cfg.row_ctx = &info;
    cfg.alloc = lowzagAlloc;
    cfg.free = lowzagFree;
    cfg.target_w = target.dstW;
    cfg.target_h = target.dstH;
    const size_t freePsram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    cfg.mem_limit = freePsram > LOWZAG_PSRAM_RESERVE ? freePsram - LOWZAG_PSRAM_RESERVE : freePsram / 2;

    void *state = heap_caps_aligned_calloc(lowzag_state_align(), 1, lowzag_state_size(), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!state) {
        error = "Not enough memory for this image";
        return false;
    }
    cfg.state = state;
    dec->lz.started = dec->lz.failed = false;
    const lowzag_err_t rc = lowzag_decode(&cfg, &info);
    heap_caps_free(state);
    if (rc != LOWZAG_OK || dec->lz.failed || !dec->lz.started) {
        Serial0.printf("[memes] progressive JPEG failed: %s\n", lowzag_strerror(rc));
        error = "Couldn't decode progressive JPEG";
        return false;
    }
    return true;
}

int onPngLine(PNGDRAW *d) {
    if (d->iWidth > (int)(sizeof(dec->pngLine) / sizeof(dec->pngLine[0]))) return 0;
    dec->png.getLineAsRGB565(d, dec->pngLine, PNG_RGB565_LITTLE_ENDIAN, COL_BG);
    dec->sink.put(d->y, dec->pngLine);
    return 1;
}

bool decodePng(const Buffer &img, const char *&error) {
    if (dec->png.openRAM(img.data, (int)img.size, onPngLine) != PNG_SUCCESS) {
        error = "Unsupported PNG";
        return false;
    }
    const int w = dec->png.getWidth(), h = dec->png.getHeight();
    if (w <= 0 || h <= 0 || w > (int)(sizeof(dec->pngLine) / sizeof(dec->pngLine[0])) || h > MAX_DECODE_DIMENSION) {
        dec->png.close();
        error = "PNG is too large";
        return false;
    }
    dec->sink.fit = fitInto(w, h);
    const bool ok = dec->png.decode(nullptr, PNG_FAST_PALETTE) == PNG_SUCCESS;
    dec->png.close();
    if (!ok) error = "Couldn't decode PNG";
    return ok;
}

// Decodes an image (detected from its bytes, not the URL) into a new slide.
Slide *decodeSlide(const Buffer &img, const char *title, Source source, const char *&error) {
    Slide *slide = new Slide();
    slide->pixels = (uint16_t *)heap_caps_malloc(W * IMAGE_H * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    if (!slide->pixels) {
        delete slide;
        error = "Out of memory";
        return nullptr;
    }
    for (int i = 0; i < W * IMAGE_H; i++) slide->pixels[i] = COL_BG;
    strlcpy(slide->title, title, sizeof(slide->title));
    slide->source = source;
    dec->sink.canvas = slide->pixels;

    bool ok = false;
    const uint8_t *b = img.data;
    if (img.size > 4 && b[0] == 0xFF && b[1] == 0xD8) {
        if (!dec->jpeg.openRAM(img.data, (int)img.size, onJpegBlock)) {
            error = "Unsupported JPEG";
        } else {
            const int w = dec->jpeg.getWidth(), h = dec->jpeg.getHeight(), type = dec->jpeg.getJPEGType();
            dec->jpeg.close();
            if (w <= 0 || h <= 0 || w > MAX_DECODE_DIMENSION || h > MAX_DECODE_DIMENSION) {
                error = "Image is too large";
            } else if (type == JPEG_MODE_PROGRESSIVE) {
                ok = decodeProgressiveJpeg(img, w, h, error);
            } else {
                ok = decodeBaselineJpeg(img, w, h, error);
            }
        }
    } else if (img.size > 8 && memcmp(b, "\x89PNG", 4) == 0) {
        ok = decodePng(img, error);
    } else {
        error = "Not a JPEG or PNG (GIF/video?)";
    }
    if (!ok) {
        freeSlide(slide);
        return nullptr;
    }
    return slide;
}

// ---- Sources ----

uint32_t recentUrls[RECENT_URLS];
size_t recentNext = 0;

uint32_t hashUrl(const char *url) {
    uint32_t h = 2166136261u;  // FNV-1a
    while (*url) h = (h ^ (uint8_t)*url++) * 16777619u;
    return h;
}

bool seenRecently(const char *url) {
    const uint32_t h = hashUrl(url);
    return std::find(std::begin(recentUrls), std::end(recentUrls), h) != std::end(recentUrls);
}

void markSeen(const char *url) {
    recentUrls[recentNext++ % RECENT_URLS] = hashUrl(url);
}

struct Candidate {
    char title[160];
    char url[384];
};

// Picks a meme from r/ProgrammerHumor. Returns false with `error` set on failure; sets `skip` for
// results that should silently be retried (NSFW, repeats, ...).
bool redditCandidate(State *s, Candidate &out, bool &skip, const char *&error) {
    Buffer json;
    const int code = httpGet(s, REDDIT_API_URL, json, MAX_JSON_BYTES, false);
    if (code != HTTP_CODE_OK) {
        Serial0.printf("[memes] meme-api HTTP %d\n", code);
        error = "Meme service unavailable";
        return false;
    }
    JsonDocument doc;
    if (deserializeJson(doc, (const char *)json.data, json.size)) {
        error = "Bad response from meme service";
        return false;
    }
    const char *title = doc["title"] | "";
    const char *url = doc["url"] | "";
    if (doc["nsfw"] | false || doc["spoiler"] | false || strncmp(url, "https://", 8) != 0) {
        skip = true;
        return false;
    }
    // Prefer a Reddit preview close to the screen size: much smaller downloads than the original.
    const char *best = url;
    long bestWidth = 0;
    for (JsonVariantConst preview : doc["preview"].as<JsonArrayConst>()) {
        const char *p = preview | "";
        const char *wp = strstr(p, "width=");
        if (strncmp(p, REDDIT_PREVIEW_PREFIX, sizeof(REDDIT_PREVIEW_PREFIX) - 1) != 0 || !wp) continue;
        const long width = strtol(wp + 6, nullptr, 10);
        if (width >= W && width <= MAX_REDDIT_PREVIEW_WIDTH && (bestWidth == 0 || width < bestWidth)) {
            best = p;
            bestWidth = width;
        }
    }
    if (strlen(best) >= sizeof(out.url) || seenRecently(best)) {
        skip = true;
        return false;
    }
    strlcpy(out.title, title, sizeof(out.title));
    strlcpy(out.url, best, sizeof(out.url));
    return true;
}

// JBZD has no API; memes are read from the listing page's <article> images.
struct JbzdFeed {
    std::vector<Candidate> queue;
    char page[160] = "";
    char nextPage[160] = "";
};
JbzdFeed jbzd;

// Value of attribute `name` inside the tag [tag, tagEnd), unescaping &amp;.
bool htmlAttr(const char *tag, const char *tagEnd, const char *name, char *out, size_t cap) {
    char needle[24];
    snprintf(needle, sizeof(needle), " %s=\"", name);
    const char *a = strstr(tag, needle);
    if (!a || a >= tagEnd) return false;
    a += strlen(needle);
    const char *end = strchr(a, '"');
    if (!end || end > tagEnd) return false;
    size_t n = 0;
    for (const char *p = a; p < end && n + 1 < cap; p++) {
        if (strncmp(p, "&amp;", 5) == 0) {
            out[n++] = '&';
            p += 4;
        } else if (strncmp(p, "&quot;", 6) == 0) {
            out[n++] = '"';
            p += 5;
        } else {
            out[n++] = *p;
        }
    }
    out[n] = 0;
    return true;
}

void parseJbzd(const char *html) {
    std::vector<Candidate> found;
    for (const char *art = strstr(html, "<article"); art; art = strstr(art + 8, "<article")) {
        const char *artEnd = strstr(art, "</article>");
        if (!artEnd) break;
        for (const char *img = strstr(art, "<img"); img && img < artEnd; img = strstr(img + 4, "<img")) {
            const char *imgEnd = strchr(img, '>');
            if (!imgEnd || imgEnd > artEnd) break;
            Candidate c;
            if (!htmlAttr(img, imgEnd, "src", c.url, sizeof(c.url))) continue;
            if (strncmp(c.url, JBZD_IMAGE_PREFIX, sizeof(JBZD_IMAGE_PREFIX) - 1) != 0) continue;
            if (!htmlAttr(img, imgEnd, "alt", c.title, sizeof(c.title))) c.title[0] = 0;
            if (!seenRecently(c.url)) found.push_back(c);
        }
    }
    // Shuffle so repeated visits don't always start with the same memes.
    for (size_t i = found.size(); i > 1; i--) std::swap(found[i - 1], found[esp_random() % i]);
    jbzd.queue = std::move(found);

    jbzd.nextPage[0] = 0;
    const char *next = strstr(html, "pagination-modern-next");
    if (next) {
        const char *tag = next;
        while (tag > html && *tag != '<') tag--;
        const char *tagEnd = strchr(next, '>');
        char href[128];
        if (tagEnd && strncmp(tag, "<a", 2) == 0 && htmlAttr(tag, tagEnd, "href", href, sizeof(href)) &&
            strncmp(href, "/humor-memy/", 12) == 0) {
            snprintf(jbzd.nextPage, sizeof(jbzd.nextPage), "https://jbzd.com.pl%s", href);
        }
    }
    Serial0.printf("[memes] JBZD: %u memes on %s\n", (unsigned)jbzd.queue.size(), jbzd.page);
}

bool jbzdCandidate(State *s, Candidate &out, const char *&error) {
    if (jbzd.queue.empty()) {
        // Next page, or back to the first page after the last one.
        strlcpy(jbzd.page, jbzd.nextPage[0] ? jbzd.nextPage : JBZD_LISTING_URL, sizeof(jbzd.page));
        setStatus(s, "Loading JBZD...");
        Buffer html;
        const int code = httpGet(s, jbzd.page, html, MAX_LISTING_BYTES, false);
        if (code != HTTP_CODE_OK) {
            Serial0.printf("[memes] JBZD listing HTTP %d\n", code);
            jbzd.nextPage[0] = 0;
            error = "JBZD unavailable";
            return false;
        }
        parseJbzd((const char *)html.data);
        if (jbzd.queue.empty()) {
            error = "No memes found on JBZD (site changed?)";
            return false;
        }
    }
    out = jbzd.queue.back();
    jbzd.queue.pop_back();
    return true;
}

// Fetches and decodes one meme. Returns nullptr with `error` set on failure.
Slide *fetchOne(State *s, Source source, const char *&error) {
    Candidate c;
    for (int attempt = 0; attempt < 5; attempt++) {
        bool skip = false;
        const bool ok = source == Source::REDDIT ? redditCandidate(s, c, skip, error) : jbzdCandidate(s, c, error);
        if (!ok) {
            if (skip) continue;
            return nullptr;
        }
        markSeen(c.url);

        setStatus(s, "Downloading...", false, 0);
        Buffer img;
        const int code = httpGet(s, c.url, img, MAX_IMAGE_BYTES, true);
        if (code != HTTP_CODE_OK) {
            Serial0.printf("[memes] image HTTP %d: %s\n", code, c.url);
            continue;  // broken or oversized image: try another meme
        }
        setStatus(s, "Decoding...");
        const char *decodeError = nullptr;
        if (Slide *slide = decodeSlide(img, c.title, source, decodeError)) return slide;
        Serial0.printf("[memes] %s: %s\n", decodeError, c.url);
        error = decodeError;
    }
    if (!error) error = "Couldn't find a meme to show";
    return nullptr;
}

void worker(void *arg) {
    State *s = (State *)arg;
    // Decoders, the JBZD feed and the recent-URL list are global, so only one worker may run. A worker
    // from a previous visit can still be finishing a download; wait for it.
    static SemaphoreHandle_t slot = xSemaphoreCreateMutex();
    xSemaphoreTake(slot, portMAX_DELAY);

    void *decMem = heap_caps_malloc(sizeof(Decoders), MALLOC_CAP_SPIRAM);
    dec = decMem ? new (decMem) Decoders() : nullptr;
    if (!dec) setStatus(s, "Out of memory", true);

    while (dec) {
        Source source;
        uint32_t generation;
        bool need;
        {
            Guard g(s->lock);
            if (s->stop) break;
            source = s->source;
            generation = s->generation;
            need = (int)s->slides.size() - 1 - s->current < AHEAD;
        }
        if (!need) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
            continue;
        }
        if (!sys::wifi::isConnected()) {
            setStatus(s, "Waiting for Wi-Fi... (connect in Settings)");
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
            continue;
        }
        if (!sys::wifi::timeValid()) {
            setStatus(s, "Syncing clock...");
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
            continue;
        }

        setStatus(s, "Loading...");
        const char *error = nullptr;
        Slide *slide = fetchOne(s, source, error);

        Guard g(s->lock);
        if (s->stop || generation != s->generation) {
            freeSlide(slide);  // the user left or switched source meanwhile
            continue;
        }
        if (!slide) {
            snprintf(s->status, sizeof(s->status), "%s. Retrying...", error ? error : "Error");
            s->error = true;
            s->progress = -1;
            xSemaphoreGive(s->lock);
            vTaskDelay(pdMS_TO_TICKS(RETRY_DELAY_MS));
            xSemaphoreTake(s->lock, portMAX_DELAY);
            continue;
        }
        s->slides.push_back(slide);
        if (s->current < 0) s->current = 0;
        while (s->current > BEHIND) {
            freeSlide(s->slides.front());
            s->slides.erase(s->slides.begin());
            s->current--;
        }
    }

    // Only free shared state once the UI has left (this loop ends immediately unless the decoder
    // allocation failed above).
    while (true) {
        {
            Guard g(s->lock);
            if (s->stop) break;
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
    }

    // The UI has left: clean up everything, including the shared state.
    if (dec) {
        dec->~Decoders();
        heap_caps_free(dec);
        dec = nullptr;
    }
    for (Slide *slide : s->slides) freeSlide(slide);
    vSemaphoreDelete(s->lock);
    delete s;
    xSemaphoreGive(slot);
    vTaskDelete(nullptr);
}

// =============================================================================================
// UI side
// =============================================================================================

bool inRect(int x, int y, int rx, int ry, int rw, int rh) {
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

const char *sourceLabel(Source s) {
    return s == Source::REDDIT ? "REDDIT" : "JBZD";
}

// Word-wrapped caption, text size 1, up to `maxLines` lines.
void drawWrapped(const char *text, int x, int y, int maxX, int maxLines) {
    const int perLine = (maxX - x) / 6;
    int line = 0;
    while (*text && line < maxLines) {
        int n = (int)strlen(text);
        if (n > perLine) {
            n = perLine;
            for (int i = perLine; i > perLine / 2; i--) {
                if (text[i] == ' ') {
                    n = i;
                    break;
                }
            }
        }
        const bool last = line == maxLines - 1 && (int)strlen(text) > n;
        gfx->setCursor(x, y + line * 12);
        for (int i = 0; i < n - (last ? 3 : 0); i++) gfx->write((uint8_t)text[i]);
        if (last) gfx->print("...");
        text += n;
        while (*text == ' ') text++;
        line++;
    }
}

void drawStrip(const char *title, Source source, bool showingSlide, int position, int total) {
    gfx->fillRect(0, STRIP_Y, W, H - STRIP_Y, COL_STRIP);
    gfx->drawFastHLine(0, STRIP_Y, W, COL_ACCENT);

    gfx->fillRoundRect(BACK_X, BACK_Y, BACK_W, BACK_H, 8, COL_BTN);
    gfx->drawRoundRect(BACK_X, BACK_Y, BACK_W, BACK_H, 8, COL_ACCENT);
    gfx->setTextColor(COL_TEXT);
    gfx->setTextSize(3);
    gfx->setCursor(BACK_X + 13, BACK_Y + 11);
    gfx->print("<");

    gfx->fillRoundRect(SOURCE_X, SOURCE_Y, SOURCE_W, SOURCE_H, 8, COL_BTN);
    gfx->drawRoundRect(SOURCE_X, SOURCE_Y, SOURCE_W, SOURCE_H, 8, COL_ACCENT);
    gfx->setTextSize(2);
    const char *label = sourceLabel(source);
    gfx->setCursor(SOURCE_X + (SOURCE_W - (int)strlen(label) * 12) / 2, SOURCE_Y + 12);
    gfx->print(label);

    gfx->setTextSize(1);
    gfx->setTextColor(COL_TEXT);
    if (showingSlide) {
        drawWrapped(title[0] ? title : "(untitled)", CAPTION_X, STRIP_Y + 10, CAPTION_MAX_X, 3);
        char pos[24];
        snprintf(pos, sizeof(pos), "swipe < >   %d/%d", position, total);
        gfx->setTextColor(COL_SUB);
        gfx->setCursor(CAPTION_X, STRIP_Y + 46);
        gfx->print(pos);
    }
}

void drawLoading(const char *status, bool error, int progress, Source source) {
    gfx->fillRect(0, 0, W, IMAGE_H, COL_BG);
    gfx->setTextSize(2);
    gfx->setTextColor(error ? COL_ERR : COL_TEXT);
    const int perLine = (W - 40) / 12;
    const int len = (int)strlen(status);
    for (int i = 0, line = 0; i < len && line < 3; i += perLine, line++) {
        const int n = std::min(perLine, len - i);
        gfx->setCursor((W - n * 12) / 2, IMAGE_H / 2 - 30 + line * 22);
        for (int j = 0; j < n; j++) gfx->write((uint8_t)status[i + j]);
    }
    if (progress >= 0) {
        const int bx = 60, by = IMAGE_H / 2 + 50, bw = W - 120, bh = 16;
        gfx->drawRoundRect(bx, by, bw, bh, 6, COL_ACCENT);
        gfx->fillRoundRect(bx + 2, by + 2, (bw - 4) * progress / 100, bh - 4, 4, COL_ACCENT);
    }
    drawStrip("", source, false, 0, 0);
    sys::display::endFrame();
}

void drawSlide(const Slide *slide, int position, int total) {
    uint16_t *fb = sys::display::getFramebuffer();
    memcpy(fb, slide->pixels, W * IMAGE_H * sizeof(uint16_t));
    drawStrip(slide->title, slide->source, true, position, total);
    sys::display::endFrame();
}

}  // namespace

void run() {
    State *s = new State();
    s->lock = xSemaphoreCreateMutex();
    // The worker decodes into PSRAM. In framebuffer mode the display interrupt also reads PSRAM, on the
    // app's core; running the worker on that same core means the two never access PSRAM at the same
    // moment, which would starve the display and glitch the screen. Same priority as the UI loop so they
    // share the core and touch stays responsive while decoding.
    if (xTaskCreatePinnedToCore(worker, "memes", 16384, s, uxTaskPriorityGet(nullptr), &s->worker, xPortGetCoreID()) !=
        pdPASS) {
        vSemaphoreDelete(s->lock);
        delete s;
        return;
    }

    // What's on screen, to redraw only on change.
    const Slide *shown = nullptr;
    char shownStatus[96] = "";
    int shownProgress = -2, shownTotal = 0;
    Source shownSource = Source::REDDIT;
    bool forceRedraw = true;

    sys::touch::Point p, start = {0, 0}, last = {0, 0};
    bool wasDown = false;
    while (sys::touch::getTouch(p)) delay(10);

    while (true) {
        const bool down = sys::touch::getTouch(p);
        if (down) {
            if (!wasDown) start = p;
            last = p;
        }

        if (!down && wasDown) {
            const int dx = last.x - start.x;
            Guard g(s->lock);
            if (inRect(last.x, last.y, BACK_X, BACK_Y, BACK_W, BACK_H)) {
                s->stop = true;
                xTaskNotifyGive(s->worker);
                return;  // the worker frees the state
            }
            if (inRect(last.x, last.y, SOURCE_X, SOURCE_Y, SOURCE_W, SOURCE_H)) {
                // Switch source: keep history, drop prefetched slides of the old source.
                s->source = s->source == Source::REDDIT ? Source::JBZD : Source::REDDIT;
                s->generation++;
                while ((int)s->slides.size() - 1 > s->current) {
                    freeSlide(s->slides.back());
                    s->slides.pop_back();
                }
                if (s->current >= 0) s->current = (int)s->slides.size();  // move past the history
                strlcpy(s->status, "Loading...", sizeof(s->status));
                s->error = false;
            } else if (dx >= SWIPE_MIN_DX) {
                if (s->current > 0) s->current--;
            } else if (last.y < IMAGE_H && s->current >= 0 && s->current < (int)s->slides.size()) {
                // Swipe left or tap: next meme (shows the loading screen if it isn't ready yet).
                s->current++;
            }
            xTaskNotifyGive(s->worker);
            forceRedraw = true;
        }
        wasDown = down;

        if (!down) {
            Guard g(s->lock);
            const bool haveSlide = s->current >= 0 && s->current < (int)s->slides.size();
            const Slide *slide = haveSlide ? s->slides[s->current] : nullptr;
            if (slide) {
                if (forceRedraw || slide != shown || (int)s->slides.size() != shownTotal) {
                    drawSlide(slide, s->current + 1, (int)s->slides.size());
                    shown = slide;
                    shownTotal = (int)s->slides.size();
                }
            } else if (forceRedraw || shown || strcmp(shownStatus, s->status) != 0 || shownProgress != s->progress ||
                       shownSource != s->source) {
                drawLoading(s->status, s->error, s->progress, s->source);
                shown = nullptr;
                strlcpy(shownStatus, s->status, sizeof(shownStatus));
                shownProgress = s->progress;
                shownSource = s->source;
            }
            forceRedraw = false;
        }
        delay(20);
    }
}

}  // namespace apps::memes
