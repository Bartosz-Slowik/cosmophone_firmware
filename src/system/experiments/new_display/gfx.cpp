#include "system/experiments/new_display/gfx.hpp"
#include "system/globals.h"
#include <esp_err.h>
#include <esp_lcd_panel_rgb.h>
#include <cstring>

namespace sys::display {

namespace {
constexpr size_t FRAMEBUFFER_BYTES = SCREEN_W * SCREEN_H * sizeof(uint16_t);
}

GFX::GFX(esp_lcd_panel_handle_t panel_handle) :
    Arduino_RGB_Display(
        SCREEN_W, SCREEN_H, nullptr, 0, false,
        nullptr, GFX_NOT_DEFINED,
        nullptr, 0, 0, 0, 0, 0),
    panel_handle(panel_handle) {
}

GFX::~GFX () {
    // send spi command to turn off?

    // LCD_BK - sync with display.cpp; maybe move init and spi to class?
    constexpr gpio_num_t LCD_BK = GPIO_NUM_38; 
    gpio_set_level(LCD_BK, HIGH);
    esp_lcd_panel_del(panel_handle);
}

bool GFX::begin(int32_t speed) {
    ESP_ERROR_CHECK(
        esp_lcd_rgb_panel_get_frame_buffer(
            panel_handle,
            2,
            (void **)&fb1,
            (void **)&fb2
        )
    );
    front_framebuffer = fb1;
    draw_framebuffer = fb2;
    _framebuffer = draw_framebuffer;

    render_task_handle = xTaskGetCurrentTaskHandle();

    esp_lcd_rgb_panel_event_callbacks_t callbacks = {};
    callbacks.on_frame_buf_complete =
        [](esp_lcd_panel_handle_t, const esp_lcd_rgb_panel_event_data_t *, void *user_ctx) -> bool {
        return static_cast<GFX *>(user_ctx)->frameBufferCompleteCallback();
    };
    ESP_ERROR_CHECK(esp_lcd_rgb_panel_register_event_callbacks(panel_handle, &callbacks, this));

    std::memset(fb1, 0, FRAMEBUFFER_BYTES);
    std::memset(fb2, 0, FRAMEBUFFER_BYTES);

    return true;
}

void GFX::startFrame(bool preserve) {
    if (frame_active) {
        return;
    }

    while (wait_for_frame_complete &&
           frame_buf_complete_count == wait_for_frame_complete_after) {
        uint32_t notification_value;
        xTaskNotifyWaitIndexed(
            MainTaskRenderNotifyIndex, 0, UINT32_MAX, &notification_value, portMAX_DELAY);
    }
    wait_for_frame_complete = false;

    if (preserve) {
        std::memcpy(draw_framebuffer, front_framebuffer, FRAMEBUFFER_BYTES);
    }
    _framebuffer = draw_framebuffer;
    frame_active = true;
}

void GFX::endFrame() {
    if (!frame_active) {
        return;
    }

    ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(
        panel_handle, 0, 0, WIDTH, HEIGHT, _framebuffer));

    front_framebuffer = draw_framebuffer;
    draw_framebuffer = (front_framebuffer == fb1) ? fb2 : fb1;
    _framebuffer = draw_framebuffer;
    frame_active = false;
    wait_for_frame_complete_after = frame_buf_complete_count;
    wait_for_frame_complete = true;
}

void GFX::flush(bool) {
    endFrame();
}

// === mock
void GFX::writePixelPreclipped(int16_t x, int16_t y, uint16_t color) {
    startFrame(true);
    _framebuffer[x + y * _width] = color;
}
void GFX::startWrite() {
    startFrame(true);
}
void GFX::endWrite() {}

bool GFX::frameBufferCompleteCallback() {
    const uint32_t count = frame_buf_complete_count + 1;
    frame_buf_complete_count = count;
    BaseType_t task_wakeup = pdFALSE;
    xTaskNotifyIndexedFromISR(
        render_task_handle,
        MainTaskRenderNotifyIndex,
        count,
        eSetValueWithOverwrite,
        &task_wakeup);
    return task_wakeup == pdTRUE;
}

// === getters

uint16_t *GFX::getCurrentFramebuffer() {
    return _framebuffer;
}

uint16_t *GFX::getFirstFramebuffers() {
    return fb1;
}

uint16_t *GFX::getSecondFramebuffers() {
    return fb2;
}

} // namespace sys::display
