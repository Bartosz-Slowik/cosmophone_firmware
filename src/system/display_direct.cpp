#include "system/display_direct.h"
#include "system/display_internal.h"

#include <esp_attr.h>

namespace sys {
namespace display {

namespace {

struct DirectSource {
    LineFiller fill;
    void *ctx;
};

DirectSource source = {nullptr, nullptr};

bool IRAM_ATTR onBounceEmpty(esp_lcd_panel_handle_t, void *buf, int pos_px, int len_bytes, void *ctx) {
    const DirectSource *src = (const DirectSource *)ctx;
    src->fill((uint16_t *)buf, pos_px / SCREEN_W, len_bytes / (SCREEN_W * (int)sizeof(uint16_t)), src->ctx);
    return false;
}

}  // namespace

bool beginDirect(LineFiller fill, void *ctx) {
    source = {fill, ctx};
    esp_lcd_rgb_panel_event_callbacks_t callbacks = {};
    callbacks.on_bounce_empty = onBounceEmpty;
    if (detail::recreatePanel(true, &callbacks, &source)) return true;
    source = {nullptr, nullptr};
    return false;
}

void endDirect() {
    detail::recreatePanel(false, nullptr, nullptr);
    source = {nullptr, nullptr};
}

}  // namespace display
}  // namespace sys
