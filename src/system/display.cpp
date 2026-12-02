#include "system/display.h"
#include "system/display_internal.h"
#include <Arduino.h>
#include <esp_heap_caps.h>
#include <esp_lcd_panel_rgb.h>
#include <esp_lcd_panel_ops.h>
#include <esp_err.h>

namespace {

typedef struct {
    int cmd;                
    const uint8_t *data;   
    size_t data_bytes;
} st7701_lcd_init_cmd_t;

constexpr gpio_num_t LCD_BK = GPIO_NUM_38;
constexpr gpio_num_t CS_PIN = GPIO_NUM_39;
constexpr gpio_num_t SCK_PIN = GPIO_NUM_48;
constexpr gpio_num_t MOSI_PIN = GPIO_NUM_47;
constexpr uint32_t PCLK_HZ = 16000000;

constexpr size_t st7701_typ9_init_op_length = 34;
static const st7701_lcd_init_cmd_t st7701_typ9_init_op[st7701_typ9_init_op_length] = {
//  {cmd, { data }, data_size, delay_ms}
    {0xFF, (uint8_t[]){0x77, 0x01, 0x00, 0x00, 0x10}, 5},
    {0xC0, (uint8_t[]){0x3B, 0x00}, 2},
    {0xC1, (uint8_t[]){0x0D, 0x02}, 2},
    {0xC2, (uint8_t[]){0x31, 0x05}, 2},
    {0xCD, (uint8_t[]){0x00}, 1},
    // Positive Voltage Gamma Control
    {0xB0, (uint8_t[]){0x00, 0x11, 0x18, 0x0E, 0x11, 0x06, 0x07, 0x08, 0x07, 0x22, 0x04, 0x12, 0x0F, 0xAA, 0x31, 0x18}, 16},
    // Negative Voltage Gamma Control
    {0xB1, (uint8_t[]){0x00, 0x11, 0x19, 0x0E, 0x12, 0x07, 0x08, 0x08, 0x08, 0x22, 0x04, 0x11, 0x11, 0xA9, 0x32, 0x18}, 16},
    // PAGE1
    {0xFF, (uint8_t[]){0x77, 0x01, 0x00, 0x00, 0x11}, 5},
    {0xB0, (uint8_t[]){0x60}, 1}, // Vop=4.7375v
    {0xB1, (uint8_t[]){0x32}, 1}, // VCOM=32
    {0xB2, (uint8_t[]){0x07}, 1}, // VGH=15v
    {0xB3, (uint8_t[]){0x80}, 1},
    {0xB5, (uint8_t[]){0x49}, 1}, // VGL=-10.17v
    {0xB7, (uint8_t[]){0x85}, 1},
    {0xB8, (uint8_t[]){0x21}, 1}, // AVDD=6.6 & AVCL=-4.6
    {0xC1, (uint8_t[]){0x78}, 1},
    {0xC2, (uint8_t[]){0x78}, 1},
    
    {0xE0, (uint8_t[]){0x00, 0x1B, 0x02}, 3},
    {0xE1, (uint8_t[]){0x08, 0xA0, 0x00, 0x00, 0x07, 0xA0, 0x00, 0x00, 0x00, 0x44, 0x44}, 11},
    {0xE2, (uint8_t[]){0x11, 0x11, 0x44, 0x44, 0xED, 0xA0, 0x00, 0x00, 0xEC, 0xA0, 0x00, 0x00}, 12},
    {0xE3, (uint8_t[]){0x00, 0x00, 0x11, 0x11}, 4},
    {0xE4, (uint8_t[]){0x44, 0x44}, 2},
    {0xE5, (uint8_t[]){0x0A, 0xE9, 0xD8, 0xA0, 0x0C, 0xEB, 0xD8, 0xA0, 0x0E, 0xED, 0xD8, 0xA0, 0x10, 0xEF, 0xD8, 0xA0}, 16},
    {0xE6, (uint8_t[]){0x00, 0x00, 0x11, 0x11}, 4},
    {0xE7, (uint8_t[]){0x44, 0x44}, 2},
    {0xE8, (uint8_t[]){0x09, 0xE8, 0xD8, 0xA0, 0x0B, 0xEA, 0xD8, 0xA0, 0x0D, 0xEC, 0xD8, 0xA0, 0x0F, 0xEE, 0xD8, 0xA0}, 16},
    {0xEB, (uint8_t[]){0x02, 0x00, 0xE4, 0xE4, 0x88, 0x00, 0x40}, 7},
    {0xEC, (uint8_t[]){0x3C, 0x00}, 2},
    {0xED, (uint8_t[]){0xAB, 0x89, 0x76, 0x54, 0x02, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x20, 0x45, 0x67, 0x98, 0xBA}, 16},
    {0xFF, (uint8_t[]){0x77, 0x01, 0x00, 0x00, 0x13}, 5},
    {0xE5, (uint8_t[]){0xE4}, 1},
    {0xFF, (uint8_t[]){0x77, 0x01, 0x00, 0x00, 0x00}, 5},
    {0x3A, (uint8_t[]){0x60}, 1},
    {0x11, (uint8_t[]){0x00}, 0},
};

static void spi_delay(){ 
    ets_delay_us(10);
}

static void spi_write9(bool command, uint8_t data)
{
    spi_delay();
    gpio_set_level(MOSI_PIN, command ? LOW : HIGH);
    spi_delay();
    gpio_set_level(SCK_PIN, HIGH);
    spi_delay();
    gpio_set_level(SCK_PIN, LOW);

    uint8_t bit = 0x80;
    while (bit)
    {
        if (data & bit) {
            gpio_set_level(MOSI_PIN, HIGH);
        }
        else {
            gpio_set_level(MOSI_PIN, LOW);
        }
        spi_delay();
        gpio_set_level(SCK_PIN, HIGH);
        bit >>= 1;
        spi_delay();
        gpio_set_level(SCK_PIN, LOW);
    }
}

void sendInitCommands() {
    gpio_set_direction(CS_PIN, GPIO_MODE_OUTPUT);
    gpio_set_direction(MOSI_PIN, GPIO_MODE_OUTPUT);
    gpio_set_direction(SCK_PIN, GPIO_MODE_OUTPUT);
    gpio_set_pull_mode(CS_PIN, GPIO_FLOATING);
    gpio_set_pull_mode(MOSI_PIN, GPIO_FLOATING);
    gpio_set_pull_mode(SCK_PIN, GPIO_FLOATING);

    gpio_set_level(CS_PIN, HIGH);
    gpio_set_level(MOSI_PIN, LOW);
    gpio_set_level(SCK_PIN, LOW);
    delay(120);

    gpio_set_level(CS_PIN, LOW);
    spi_delay();


    for (int i = 0 ; i < st7701_typ9_init_op_length; i++) {
        const st7701_lcd_init_cmd_t *cmd = &st7701_typ9_init_op[i];
        
        spi_write9(true, cmd->cmd);
        for (int j = 0 ; j < cmd->data_bytes ; j++) 
        {
            spi_write9(false, ((uint8_t*)cmd->data)[j]);
        }
        spi_delay();
    }
    gpio_set_level(CS_PIN, HIGH);
    delay(120); 

    gpio_set_level(CS_PIN, LOW);
    spi_delay();
    spi_write9(true, 0x29);
    gpio_set_level(CS_PIN, HIGH);
    delay(20);
}

} // namespace


namespace sys {
namespace display {

constexpr int BACK_BTN_X = 4;
constexpr int BACK_BTN_Y = 4;
constexpr int BACK_BTN_W = 44;
constexpr int BACK_BTN_H = 44;

struct PanelJob {
    bool create;                    // false: delete `handle`
    bool direct;                    // create a framebuffer-less panel
    const esp_lcd_rgb_panel_event_callbacks_t *callbacks;  // optional, registered before the panel starts
    void *callbackCtx;
    esp_lcd_panel_handle_t handle;
    SemaphoreHandle_t done;
};

esp_lcd_panel_handle_t panelHandle = nullptr;
bool initCommandsSent = false;

// The RGB driver installs its interrupt (bounce-buffer fills + vsync) on the core that creates the panel,
// and it must be freed on that core too.
// - Framebuffer mode stays on the app's core, as before direct mode existed: the interrupt then never reads
//   PSRAM at the same moment as app code writing to the framebuffer, so heavy drawing can't starve it.
// - Direct mode runs on core 0: its interrupt reads only internal RAM, and the app keeps core 1 to itself.
void panelJobTask(void *arg) {
    PanelJob *job = (PanelJob *)arg;

    if (!job->create) {
        ESP_ERROR_CHECK(esp_lcd_panel_del(job->handle));
        xSemaphoreGive(job->done);
        vTaskDelete(NULL);
        return;
    }

    esp_lcd_rgb_panel_config_t panelConfig = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .timings = {
            .pclk_hz = PCLK_HZ,
            .h_res = 480,
            .v_res = 480,
      
            .hsync_pulse_width = 8, 
            .hsync_back_porch = 50, // can be optimalized
            .hsync_front_porch = 10,

            .vsync_pulse_width = 8,
            .vsync_back_porch = 20, // can be optimalized
            .vsync_front_porch = 10,
            .flags = {
                .hsync_idle_low = 0,
                .vsync_idle_low = 0,
                .de_idle_high = 0,
                .pclk_active_neg = 0,
                .pclk_idle_high = 0,
            },
        },
        .data_width = 16, // RGB565
        .in_color_format = LCD_COLOR_FMT_RGB565,
        .out_color_format = LCD_COLOR_FMT_RGB565,
        .num_fbs = job->direct ? 0u : 2u,
        .bounce_buffer_size_px = 480*20, // can be optimalized
        .dma_burst_size = 64,
        .hsync_gpio_num = GPIO_NUM_16,
        .vsync_gpio_num = GPIO_NUM_17,
        .de_gpio_num = GPIO_NUM_18,
        .pclk_gpio_num = GPIO_NUM_21,
        .disp_gpio_num = GPIO_NUM_NC,
        .data_gpio_nums = {
            GPIO_NUM_4,  GPIO_NUM_5,  GPIO_NUM_6,  GPIO_NUM_7,  GPIO_NUM_15,
            GPIO_NUM_8,  GPIO_NUM_20, GPIO_NUM_3,  GPIO_NUM_46, GPIO_NUM_9, GPIO_NUM_10,
            GPIO_NUM_11, GPIO_NUM_12, GPIO_NUM_13, GPIO_NUM_14, GPIO_NUM_0
        },
        .flags = {
            .disp_active_low = false,
            .refresh_on_demand = false,
            .fb_in_psram = !job->direct,
            .double_fb = !job->direct,
            .no_fb = job->direct,
            .bb_invalidate_cache = false,
        }
    };

    const esp_err_t err = esp_lcd_new_rgb_panel(&panelConfig, &job->handle);
    if (err != ESP_OK) {
        // Without the framebuffer panel there is nothing to show at all; a direct panel is optional
        // and the caller falls back to framebuffer mode.
        if (!job->direct) ESP_ERROR_CHECK(err);
        Serial0.printf("[display] direct mode unavailable (%s); free DMA RAM %u, largest block %u\n",
                       esp_err_to_name(err), (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL),
                       (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
        job->handle = nullptr;
        xSemaphoreGive(job->done);
        vTaskDelete(NULL);
        return;
    }
    if (job->callbacks) {
        // Must be registered before panel_init starts DMA, which immediately asks for the first lines.
        ESP_ERROR_CHECK(esp_lcd_rgb_panel_register_event_callbacks(job->handle, job->callbacks, job->callbackCtx));
    }
    ESP_ERROR_CHECK(esp_lcd_panel_reset(job->handle));
    if (!initCommandsSent) {
        // The ST7701 keeps its configuration while powered, so only the first panel needs it.
        sendInitCommands();
        initCommandsSent = true;
    }
    ESP_ERROR_CHECK(esp_lcd_panel_init(job->handle));

    xSemaphoreGive(job->done);
    vTaskDelete(NULL);
}

constexpr BaseType_t DIRECT_CORE = 0;

esp_lcd_panel_handle_t runPanelJob(PanelJob job, BaseType_t core) {
    job.done = xSemaphoreCreateBinary();
    xTaskCreatePinnedToCore(panelJobTask, "lcd_panel", 4096, &job, configMAX_PRIORITIES - 1, nullptr, core);
    xSemaphoreTake(job.done, portMAX_DELAY);
    vSemaphoreDelete(job.done);
    return job.handle;
}

BaseType_t panelCore = 0;

namespace detail {

bool recreatePanel(bool direct, const esp_lcd_rgb_panel_event_callbacks_t *callbacks, void *ctx) {
    // Backlight off while switching hides the brief garbage between the two panels.
    gpio_set_level(LCD_BK, LOW);
    runPanelJob({false, false, nullptr, nullptr, panelHandle, nullptr}, panelCore);
    panelCore = direct ? DIRECT_CORE : xPortGetCoreID();
    panelHandle = runPanelJob({true, direct, callbacks, ctx, nullptr, nullptr}, panelCore);
    const bool ok = panelHandle != nullptr;
    if (!ok) {
        // Direct panel failed (out of internal RAM): go back to the framebuffer panel.
        direct = false;
        panelCore = xPortGetCoreID();
        panelHandle = runPanelJob({true, false, nullptr, nullptr, nullptr, nullptr}, panelCore);
    }
    delay(40);  // let at least one full frame scan out
    gpio_set_level(LCD_BK, HIGH);
    if (!direct) gfx->rebind(panelHandle);
    return ok;
}

}  // namespace detail

void init() {
    gpio_set_direction(LCD_BK, GPIO_MODE_OUTPUT);
    gpio_set_level(LCD_BK, LOW); // safety: set to low unit init is done 

    panelCore = xPortGetCoreID();
    panelHandle = runPanelJob({true, false, nullptr, nullptr, nullptr, nullptr}, panelCore);

    gpio_set_level(LCD_BK, HIGH);
   
    // begin() must run on the app task: it registers that task for vsync notifications.
    GFX *rgb_display = new GFX(panelHandle);
    rgb_display->begin();

    gfx = rgb_display;
}




void drawBackButton(uint16_t bg, uint16_t border, uint16_t textColor) {
    gfx->fillRoundRect(BACK_BTN_X, BACK_BTN_Y, BACK_BTN_W, BACK_BTN_H, 8, bg);
    gfx->drawRoundRect(BACK_BTN_X, BACK_BTN_Y, BACK_BTN_W, BACK_BTN_H, 8, border);
    gfx->setTextColor(textColor);
    gfx->setTextSize(3);
    gfx->setCursor(BACK_BTN_X + 12, BACK_BTN_Y + 10);
    gfx->print("<");
}

bool backButtonTapped(int tx, int ty) {
    return tx >= BACK_BTN_X && tx < BACK_BTN_X + BACK_BTN_W &&
           ty >= BACK_BTN_Y && ty < BACK_BTN_Y + BACK_BTN_H;
}

bool startFrame(bool block) {
    return gfx->startFrame(block);
}

uint16_t *getFramebuffer() {
    return gfx->getCurrentFramebuffer();
}

void endFrame() {
    gfx->endFrame();
}

}  // namespace display
}  // namespace sys

// Convenience: global gfx pointer for drawing.
sys::display::GFX *gfx = nullptr;