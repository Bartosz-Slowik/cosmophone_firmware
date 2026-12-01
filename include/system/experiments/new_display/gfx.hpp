#pragma once

#include <display/Arduino_RGB_Display.h>

namespace sys::display {

class GFX final : public Arduino_RGB_Display {
public:
    GFX(esp_lcd_panel_handle_t panel_handle);
    ~GFX();

    bool begin(int32_t speed = GFX_NOT_DEFINED) override;

    void startFrame(bool preserve = true);
    void endFrame();

    void flush(bool force_flush = false) override;

    // === mock
    void writePixelPreclipped(int16_t x, int16_t y, uint16_t color) override;
    void startWrite() override;
    void endWrite(void) override;

    // === getters
    /** @brief Buffer should be reacquired every frame, because GFX automatically swaps buffers
     * @return buffer used to render next frame
     */
    uint16_t *getCurrentFramebuffer(); 
    uint16_t *getFirstFramebuffers(); // use getCurrentFramebuffer for rendering
    uint16_t *getSecondFramebuffers(); // use getCurrentFramebuffer for rendering 

private:
    bool frameBufferCompleteCallback();

    esp_lcd_panel_handle_t panel_handle;
    uint16_t *fb1 = nullptr;
    uint16_t *fb2 = nullptr;
    uint16_t *front_framebuffer = nullptr;
    uint16_t *draw_framebuffer = nullptr;
    TaskHandle_t render_task_handle = nullptr;
    volatile uint32_t frame_buf_complete_count = 0;
    uint32_t wait_for_frame_complete_after = 0;
    bool wait_for_frame_complete = false;
    bool frame_active = false;

}; // class GFX 

} // namespace sys::display 
