#include "djlink_gui.h"
#include "djlink_gui_cost.h"
#include "djlink_draw_profile.h"
#include <string.h>
#include "djlink_gui_runtime.h"
#include "djlink_gui_scene.h"
#include "djlink_gui_damage.h"

#include <stdatomic.h>
#include "djlink_audio_output.h"
#include "djlink_settings.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "esp_efuse.h"
#include "esp_efuse_table.h"
#include "esp_heap_caps.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch_cst9220.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "lvgl.h"

static const char *tag = "djlink_gui";
static esp_lcd_panel_handle_t panel;
static esp_lcd_panel_io_handle_t panel_io, touch_io;
static esp_lcd_touch_handle_t touch;
static i2c_master_bus_handle_t touch_bus;
static SemaphoreHandle_t flush_done;
static TaskHandle_t touch_thread, control_thread, render_thread;
static atomic_bool running, starting;
static atomic_uint requested_mock;
static atomic_uint brightness_request;
static atomic_int brightness_result;
static uint16_t *draw_buffers[2];
static bool flush_pending; // boot caller, then render task; ISR signals through flush_done
static bool spi_initialized;
static lv_display_t *gui_display;
static lv_obj_t *boot_label, *boot_fill;
static bool lv_initialized;
static bool boot_touch_attempted;
static esp_err_t boot_touch_result;

esp_err_t djlink_gui_set_brightness(unsigned percent)
{
    if (percent < 10 || percent > 100) return ESP_ERR_INVALID_ARG;
    if (!atomic_load(&running)) return ESP_ERR_INVALID_STATE;
    unsigned idle = 0;
    if (!atomic_compare_exchange_strong(&brightness_request, &idle, percent)) return ESP_ERR_INVALID_STATE;
    while (atomic_load(&brightness_request)) vTaskDelay(pdMS_TO_TICKS(10));
    return atomic_load(&brightness_result);
}

static const co5300_lcd_init_cmd_t panel_commands[] = {
    {0x11, NULL, 0, 600},
    {0xfe, (uint8_t[]){0x20}, 1, 0},
    {0x19, (uint8_t[]){0x10}, 1, 0},
    {0x1c, (uint8_t[]){0xa0}, 1, 0},
    {0xfe, (uint8_t[]){0x00}, 1, 0},
    {0xc4, (uint8_t[]){0x80}, 1, 0},
    {0x3a, (uint8_t[]){0x55}, 1, 0},
    {0x53, (uint8_t[]){0x20}, 1, 0},
    {0x51, (uint8_t[]){0xff}, 1, 0},
    {0x63, (uint8_t[]){0xff}, 1, 0},
    {0x2a, (uint8_t[]){0x00, 0x00, 0x01, 0xdf}, 4, 0},
    {0x2b, (uint8_t[]){0x00, 0x00, 0x01, 0xdf}, 4, 0},
    {0x29, NULL, 0, 600},
};

static bool lcd_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event, void *context)
{
    (void)io; (void)event; (void)context;
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR(flush_done, &wake);
    return wake == pdTRUE;
}

static void touch_irq(esp_lcd_touch_handle_t handle)
{
    (void)handle;
    BaseType_t wake = pdFALSE;
    vTaskNotifyGiveFromISR(touch_thread, &wake);
    if (wake) portYIELD_FROM_ISR();
}

static esp_err_t lcd_start(void)
{
    uint16_t version = 0;
    esp_err_t result = esp_efuse_read_field_blob(ESP_EFUSE_USER_DATA, &version, 16);
    if (result != ESP_OK) return result;
    bool legacy = version == 0x0100;
    if (!legacy && version != 0x0101 && version != 0x0102) {
        ESP_LOGE(tag, "unsupported board eFuse=0x%04x", version);
        return ESP_ERR_NOT_SUPPORTED;
    }
    ESP_LOGI(tag, "board eFuse=0x%04x LCD=SPI2 touch_int=6", version);
    gpio_config_t rail = {.pin_bit_mask = 1ULL << 60, .mode = GPIO_MODE_OUTPUT};
    result = gpio_set_level(GPIO_NUM_60, 0);
    if (result != ESP_OK) return result;
    result = gpio_config(&rail);
    if (result != ESP_OK) return result;
    spi_bus_config_t spi = CO5300_PANEL_BUS_QSPI_CONFIG(legacy ? 44 : 42, 36, 51, 35, 9, DJLINK_GUI_DRAW_BYTES);
    result = spi_bus_initialize(SPI2_HOST, &spi, SPI_DMA_CH_AUTO);
    if (result != ESP_OK) return result;
    spi_initialized = true;
    const gpio_num_t drive_pins[] = {legacy ? 44 : 42, 36, 51, 35, 9};
    for (size_t index = 0; index < sizeof(drive_pins) / sizeof(drive_pins[0]); index++) {
        result = gpio_set_drive_capability(drive_pins[index], GPIO_DRIVE_CAP_0);
        if (result != ESP_OK) return result;
    }
    esp_lcd_panel_io_spi_config_t io = CO5300_PANEL_IO_QSPI_CONFIG(50, lcd_done, NULL);
    io.flags.psram_dma_direct = true;
    result = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io, &panel_io);
    if (result != ESP_OK) return result;
    co5300_vendor_config_t vendor = {.flags.use_qspi_interface = true,
        .init_cmds = panel_commands, .init_cmds_size = sizeof(panel_commands) / sizeof(panel_commands[0])};
    esp_lcd_panel_dev_config_t lcd = {.reset_gpio_num = legacy ? 42 : 44,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB, .bits_per_pixel = 16, .vendor_config = &vendor};
    result = esp_lcd_new_panel_co5300(panel_io, &lcd, &panel);
    if (result != ESP_OK) return result;
    if ((result = esp_lcd_panel_reset(panel)) != ESP_OK ||
        (result = esp_lcd_panel_init(panel)) != ESP_OK ||
        (result = esp_lcd_panel_disp_on_off(panel, true)) != ESP_OK) return result;
    result = esp_lcd_panel_co5300_set_brightness(panel, (uint8_t)djlink_settings_get().brightness);
    if (result != ESP_OK) return result;
    return ESP_OK;
}

static esp_err_t touch_start(void)
{
    uint16_t version = 0;
    esp_err_t result = esp_efuse_read_field_blob(ESP_EFUSE_USER_DATA, &version, 16);
    if (result != ESP_OK) return result;
    bool legacy = version == 0x0100;
    i2c_master_bus_config_t bus = {.i2c_port = I2C_NUM_0, .sda_io_num = legacy ? 0 : 56,
        .scl_io_num = legacy ? 1 : 3, .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = true};
    result = i2c_new_master_bus(&bus, &touch_bus);
    if (result != ESP_OK) return result;
    esp_lcd_panel_io_i2c_config_t touch_config = ESP_LCD_TOUCH_IO_I2C_CST9220_CONFIG();
    touch_config.scl_speed_hz = 400000;
    touch_config.transaction_timeout_ms = 100;
    result = esp_lcd_new_panel_io_i2c(touch_bus, &touch_config, &touch_io);
    if (result != ESP_OK) return result;
    esp_lcd_touch_config_t input = {.x_max = 479, .y_max = 479,
        .rst_gpio_num = GPIO_NUM_NC, .int_gpio_num = GPIO_NUM_6};
    return esp_lcd_touch_new_i2c_cst9220(touch_io, &input, &touch);
}

static void touch_task(void *argument)
{
    (void)argument;
    while (!atomic_load(&running)) ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    bool polling = false;
    _Static_assert(CONFIG_ESP_LCD_TOUCH_MAX_POINTS >= 2, "Pinch needs two touch points");
    for (;;) {
        ulTaskNotifyTake(pdTRUE, polling ? pdMS_TO_TICKS(20) : portMAX_DELAY);
        esp_err_t result = esp_lcd_touch_read_data(touch);
        esp_lcd_touch_point_data_t point[2] = {0};
        uint8_t points = 0;
        if (result == ESP_OK) result = esp_lcd_touch_get_data(touch, point, &points, 2);
        if (result != ESP_OK) {
            djlink_gui_runtime_cancel_touch();
            polling = true;
            ESP_LOGW(tag, "touch read failed: %s", esp_err_to_name(result));
            continue;
        }
        djlink_ui_point_t input[2] = {0};
        for (unsigned index = 0; index < points; index++)
            input[index] = (djlink_ui_point_t){point[index].x, point[index].y, point[index].track_id};
        polling = djlink_gui_runtime_points(input, points, (uint32_t)(esp_timer_get_time() / 1000));
    }
}

static void control_task(void *argument)
{
    (void)argument;
    while (!atomic_load(&running)) ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    djlink_gui_runtime_control();
}

static uint32_t ticks_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
// Owned exclusively by render_task; DMA completion is consumed there, not in ISR.
static bool fps_last_band, fps_failed;
static uint32_t fps_frames;
static atomic_uint diag_scene_us, diag_refresh_us, diag_timer_us, diag_timer_calls;
static atomic_uint diag_updates, diag_frames, diag_pixels, diag_bands, diag_transfer_wait_us;

#if DJLINK_GUI_COST_SAMPLING
bool djlink_gui_read_counters(djlink_gui_counters_t *out)
{
    if (!atomic_load(&running)) return false;
    *out = (djlink_gui_counters_t){0};
    djlink_gui_runtime_read_counters(out);
#if DJLINK_GUI_COST_SAMPLING
    djlink_gui_cost_read_counters(out);
#endif
#if CONFIG_LV_USE_PROFILER
    djlink_draw_profile_t draw;
    djlink_draw_profile_read(&draw);
    out->build_us = (uint32_t)draw.build_us;
    out->raster_us = (uint32_t)draw.raster_us;
    out->build_calls = draw.build_calls;
    out->raster_calls = draw.raster_calls;
    out->draw_errors = draw.errors;
#endif
    out->scene_us = atomic_load_explicit(&diag_scene_us, memory_order_relaxed);
    out->refresh_us = atomic_load_explicit(&diag_refresh_us, memory_order_relaxed);
    out->timer_us = atomic_load_explicit(&diag_timer_us, memory_order_relaxed);
    out->timer_calls = atomic_load_explicit(&diag_timer_calls, memory_order_relaxed);
    out->updates = atomic_load_explicit(&diag_updates, memory_order_relaxed);
    out->frames = atomic_load_explicit(&diag_frames, memory_order_relaxed);
    out->pixels = atomic_load_explicit(&diag_pixels, memory_order_relaxed);
    out->bands = atomic_load_explicit(&diag_bands, memory_order_relaxed);
    out->transfer_wait_us = atomic_load_explicit(&diag_transfer_wait_us, memory_order_relaxed);
    return true;
}
#else
bool djlink_gui_read_counters(djlink_gui_counters_t *out) { (void)out; return false; }
#endif
static struct {
    uint64_t scene_us, refresh_us, timer_us, submit_us, wait_us, pixels;
    uint32_t updates, bands, errors, refresh_max_us;
} perf;

static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
#if DJLINK_GUI_COST_SAMPLING
    djlink_gui_cost_enter(DJLINK_GUI_COST_FLUSH);
#endif
    int64_t began = esp_timer_get_time();
#if DJLINK_GUI_COST_SAMPLING
    ++perf.bands;
#endif
    uint32_t pixel_count = (uint32_t)lv_area_get_size(area);
#if DJLINK_GUI_COST_SAMPLING
    perf.pixels += pixel_count;
#endif
#if DJLINK_GUI_COST_SAMPLING
    atomic_fetch_add_explicit(&diag_pixels, pixel_count, memory_order_relaxed);
#endif
#if DJLINK_GUI_COST_SAMPLING
    atomic_fetch_add_explicit(&diag_bands, 1, memory_order_relaxed);
#endif
    lv_draw_sw_rgb565_swap(pixels, (uint32_t)lv_area_get_size(area));
    flush_pending = true;
    fps_last_band = lv_display_flush_is_last(display);
    esp_err_t result = esp_lcd_panel_draw_bitmap(panel, area->x1, area->y1, area->x2 + 1, area->y2 + 1, pixels);
    if (result != ESP_OK) {
#if DJLINK_GUI_COST_SAMPLING
        ++perf.errors;
#endif
        fps_failed = true;
        ESP_LOGE(tag, "LCD flush failed: %s", esp_err_to_name(result));
        // An error might follow a queued chunk. Drain the pinned SPI IO before reusing either buffer.
        ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(panel_io, -1, NULL, 0));
        while (xSemaphoreTake(flush_done, 0) == pdTRUE) {}
        flush_pending = false;
        lv_display_flush_ready(display);
    }
#if DJLINK_GUI_COST_SAMPLING
    perf.submit_us += esp_timer_get_time() - began;
#endif
#if DJLINK_GUI_COST_SAMPLING
    djlink_gui_cost_leave();
#endif
}

static void flush_wait(lv_display_t *display)
{
    if (!flush_pending) return;
    int64_t began = esp_timer_get_time();
#if DJLINK_GUI_COST_SAMPLING
    djlink_gui_cost_enter(DJLINK_GUI_COST_WAIT);
#endif
    xSemaphoreTake(flush_done, portMAX_DELAY);
#if DJLINK_GUI_COST_SAMPLING
    djlink_gui_cost_leave();
#endif
    uint32_t elapsed = (uint32_t)(esp_timer_get_time() - began);
#if DJLINK_GUI_COST_SAMPLING
    perf.wait_us += elapsed;
#endif
#if DJLINK_GUI_COST_SAMPLING
    atomic_fetch_add_explicit(&diag_transfer_wait_us, elapsed, memory_order_relaxed);
#endif
    flush_pending = false;
    if (fps_last_band) {
        if (!fps_failed) {
            ++fps_frames;
#if DJLINK_GUI_COST_SAMPLING
            atomic_fetch_add_explicit(&diag_frames, 1, memory_order_relaxed);
#endif
        }
        fps_failed = false;
    }
    lv_display_flush_ready(display);
}

void djlink_gui_boot_close(void)
{
    if (atomic_load(&running) || atomic_load(&starting)) return;
    if (gui_display) { flush_wait(gui_display); lv_display_delete(gui_display); }
    gui_display = NULL; boot_label = NULL; boot_fill = NULL;
    if (touch) esp_lcd_touch_del(touch);
    if (touch_io) esp_lcd_panel_io_del(touch_io);
    if (touch_bus) i2c_del_master_bus(touch_bus);
    touch = NULL; touch_io = NULL; touch_bus = NULL;
    boot_touch_attempted = false;
    if (panel) {
        esp_lcd_panel_disp_on_off(panel, false);
        esp_lcd_panel_del(panel);
    }
    if (panel_io) esp_lcd_panel_io_del(panel_io);
    if (spi_initialized) spi_bus_free(SPI2_HOST);
    panel = NULL; panel_io = NULL; spi_initialized = false;
    for (unsigned index = 0; index < 2; index++) {
        heap_caps_free(draw_buffers[index]); draw_buffers[index] = NULL;
    }
    if (flush_done) vSemaphoreDelete(flush_done);
    flush_done = NULL; flush_pending = false;
}

esp_err_t djlink_gui_boot_progress(unsigned percent, const char *stage)
{
    if (atomic_load(&running) || atomic_load(&starting)) return ESP_ERR_INVALID_STATE;
    if (!stage || percent > 100) return ESP_ERR_INVALID_ARG;
    if (!gui_display) {
        esp_err_t result = ESP_ERR_NO_MEM;
        flush_done = xSemaphoreCreateBinary();
        for (unsigned index = 0; index < 2; index++)
            draw_buffers[index] = heap_caps_aligned_alloc(64, DJLINK_GUI_DRAW_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
        if (!flush_done || !draw_buffers[0] || !draw_buffers[1]) goto boot_fail;
        result = lcd_start();
        if (result != ESP_OK) goto boot_fail;
        if (!lv_initialized) { lv_init(); lv_initialized = true; }
        lv_tick_set_cb(ticks_ms);
        gui_display = lv_display_create(480, 480);
        if (!gui_display) { result = ESP_ERR_NO_MEM; goto boot_fail; }
        lv_display_set_color_format(gui_display, LV_COLOR_FORMAT_RGB565);
        lv_display_set_buffers(gui_display, draw_buffers[0], draw_buffers[1], DJLINK_GUI_DRAW_BYTES, LV_DISPLAY_RENDER_MODE_PARTIAL);
        lv_display_set_flush_cb(gui_display, flush);
        lv_display_set_flush_wait_cb(gui_display, flush_wait);
        lv_display_add_event_cb(gui_display, djlink_gui_align_area, LV_EVENT_INVALIDATE_AREA, NULL);
        lv_obj_t *screen = lv_display_get_screen_active(gui_display);
        lv_obj_set_style_bg_color(screen, lv_color_hex(0x101a25), 0);
        lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
        lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t *title = lv_label_create(screen);
        lv_label_set_text(title, "MOSAICO DJ LINK");
        lv_obj_set_style_text_font(title, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_size(title, 352, 32);
        lv_obj_set_style_text_color(title, lv_color_hex(0xedf4fa), 0);
        lv_obj_set_pos(title, 64, 160);
        boot_label = lv_label_create(screen);
        lv_obj_set_style_text_font(boot_label, &lv_font_montserrat_18, 0);
        lv_obj_set_style_text_align(boot_label, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_size(boot_label, 352, 32);
        lv_obj_set_style_text_color(boot_label, lv_color_hex(0xedf4fa), 0);
        lv_obj_set_pos(boot_label, 64, 208);
        lv_obj_t *rail = lv_obj_create(screen);
        lv_obj_remove_style_all(rail);
        lv_obj_set_pos(rail, 64, 256); lv_obj_set_size(rail, 352, 12);
        lv_obj_set_style_bg_color(rail, lv_color_hex(0x263a4c), 0);
        lv_obj_set_style_bg_opa(rail, LV_OPA_COVER, 0);
        boot_fill = lv_obj_create(rail);
        lv_obj_remove_style_all(boot_fill);
        lv_obj_set_style_bg_color(boot_fill, lv_color_hex(0xffbe68), 0);
        lv_obj_set_style_bg_opa(boot_fill, LV_OPA_COVER, 0);
        goto boot_ready;
boot_fail:
        djlink_gui_boot_close();
        return result;
    }
boot_ready:
    lv_label_set_text(boot_label, stage);
    lv_obj_set_size(boot_fill, (int)(352 * percent / 100), 12);
    lv_refr_now(gui_display);
    flush_wait(gui_display);
    if (!boot_touch_attempted) {
        // Identify immediately after LCD power-up, before the UART/storage/audio delay.
        // IRQ callback and GUI tasks remain deferred until handoff.
        boot_touch_attempted = true;
        boot_touch_result = touch_start();
        if (boot_touch_result != ESP_OK)
            ESP_LOGE(tag, "boot_touch,v1,error=%s", esp_err_to_name(boot_touch_result));
    }
    return ESP_OK;
}

static void render_task(void *argument)
{
    (void)argument;
    while (!atomic_load(&running)) ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    lv_display_t *display = gui_display;
    lv_obj_t *screen = lv_display_get_screen_active(display);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    djlink_ui_snapshot_t view;

    int64_t fps_start = esp_timer_get_time();
    uint32_t last_idle_yield = ticks_ms();
    for (;;) {
        if (djlink_gui_runtime_view(&view)) {
            int64_t began = esp_timer_get_time();
            djlink_gui_scene_update(screen, &view);
            uint32_t scene_elapsed = (uint32_t)(esp_timer_get_time() - began);
#if DJLINK_GUI_COST_SAMPLING
            perf.scene_us += scene_elapsed;
#endif
#if DJLINK_GUI_COST_SAMPLING
            atomic_fetch_add_explicit(&diag_scene_us, scene_elapsed, memory_order_relaxed);
#endif
#if DJLINK_GUI_COST_SAMPLING
            djlink_gui_cost_start((perf.updates % 16) == 0);
#endif
            began = esp_timer_get_time();
            lv_refr_now(display);
#if DJLINK_GUI_COST_SAMPLING
            atomic_fetch_add_explicit(&diag_refresh_us,
                (uint32_t)(esp_timer_get_time() - began), memory_order_relaxed);
#endif
            flush_wait(display); // The final band must be visible before publishing its input frame.
#if DJLINK_GUI_COST_SAMPLING
            djlink_gui_cost_finish();
#endif
            uint32_t elapsed = (uint32_t)(esp_timer_get_time() - began);
#if DJLINK_GUI_COST_SAMPLING
            perf.refresh_us += elapsed;
#endif
#if DJLINK_GUI_COST_SAMPLING
            if (elapsed > perf.refresh_max_us) perf.refresh_max_us = elapsed;
#endif
#if DJLINK_GUI_COST_SAMPLING
            ++perf.updates;
#endif
#if DJLINK_GUI_COST_SAMPLING
            atomic_fetch_add_explicit(&diag_updates, 1, memory_order_relaxed);
#endif
            djlink_gui_runtime_visible(&view);
        }
        int64_t timer_began = esp_timer_get_time();
        lv_timer_handler();
#if DJLINK_GUI_COST_SAMPLING
        atomic_fetch_add_explicit(&diag_timer_us,
            (uint32_t)(esp_timer_get_time() - timer_began), memory_order_relaxed);
#endif
#if DJLINK_GUI_COST_SAMPLING
        atomic_fetch_add_explicit(&diag_timer_calls, 1, memory_order_relaxed);
#endif
        flush_wait(display);
#if DJLINK_GUI_COST_SAMPLING
        perf.timer_us += esp_timer_get_time() - timer_began;
#endif
        unsigned brightness = atomic_load(&brightness_request);
        if (brightness) {
            atomic_store(&brightness_result, esp_lcd_panel_co5300_set_brightness(panel, (uint8_t)brightness));
            atomic_store(&brightness_request, 0);
        }
        uint32_t now = ticks_ms();
        int64_t fps_now = esp_timer_get_time();
        if (fps_now - fps_start >= 5000000) {
            uint32_t elapsed_ms = (uint32_t)((fps_now - fps_start) / 1000);
            ESP_LOGI("djlink_fps", "ui_fps,v1,elapsed_ms=%lu,frames=%lu,fps_x100=%lu",
                (unsigned long)elapsed_ms, (unsigned long)fps_frames,
                (unsigned long)((uint64_t)fps_frames * 100000000 / (fps_now - fps_start)));
            fps_frames = 0;
#if DJLINK_GUI_COST_SAMPLING
            djlink_gui_cost_t cost = djlink_gui_cost_take();
            uint64_t known = 0;
            for (unsigned i=0; i<DJLINK_GUI_COST_COUNT; ++i) known += cost.us[i];
            if (known > cost.refresh_us) ++cost.errors;
            uint64_t event_total=0, object_total=0;
            uint32_t event_calls=0, object_calls=0;
            for (unsigned i=0; i<DJLINK_GUI_EVENT_COUNT; ++i) {
                event_total+=cost.event_us[i]; event_calls+=cost.event_calls[i];
            }
            for (unsigned i=0; i<DJLINK_GUI_OBJECT_COUNT; ++i) {
                object_total+=cost.object_us[i]; object_calls+=cost.object_calls[i];
            }
            if (event_total!=cost.us[DJLINK_GUI_COST_EVENT] || object_total!=event_total ||
                event_calls!=cost.calls[DJLINK_GUI_COST_EVENT] || object_calls!=event_calls) ++cost.errors;
            ESP_LOGI(tag, "ui_cost,v2,samples=%lu,refresh_us=%llu,wave_build_us=%llu,image_us=%llu,fill_us=%llu,label_us=%llu,arc_us=%llu,border_us=%llu,shadow_us=%llu,line_us=%llu,event_us=%llu,dispatch_us=%llu,alloc_us=%llu,flush_us=%llu,wait_us=%llu,other_us=%llu,errors=%lu",
                (unsigned long)cost.samples, (unsigned long long)cost.refresh_us,
                (unsigned long long)cost.us[0],
                (unsigned long long)cost.us[1],
                (unsigned long long)cost.us[2],
                (unsigned long long)cost.us[3],
                (unsigned long long)cost.us[4],
                (unsigned long long)cost.us[5],
                (unsigned long long)cost.us[6],
                (unsigned long long)cost.us[7],
                (unsigned long long)cost.us[8],
                (unsigned long long)cost.us[9],
                (unsigned long long)cost.us[10],
                (unsigned long long)cost.us[11],
                (unsigned long long)cost.us[12],
                (unsigned long long)(cost.refresh_us >= known ? cost.refresh_us-known : 0),
                (unsigned long)cost.errors);
            ESP_LOGI(tag, "ui_cost_calls,v1,image=%lu,fill=%lu,label=%lu,arc=%lu,border=%lu,shadow=%lu,line=%lu,event=%lu,dispatch=%lu,alloc=%lu,flush=%lu,wait=%lu",
                (unsigned long)cost.calls[1],
                (unsigned long)cost.calls[2],
                (unsigned long)cost.calls[3],
                (unsigned long)cost.calls[4],
                (unsigned long)cost.calls[5],
                (unsigned long)cost.calls[6],
                (unsigned long)cost.calls[7],
                (unsigned long)cost.calls[8],
                (unsigned long)cost.calls[9],
                (unsigned long)cost.calls[10],
                (unsigned long)cost.calls[11],
                (unsigned long)cost.calls[12]);
            ESP_LOGI(tag, "ui_event_cost,v1,main_us=%llu,cover_us=%llu,edge_us=%llu,post_us=%llu,size_us=%llu,other_us=%llu,main_calls=%lu,cover_calls=%lu,edge_calls=%lu,post_calls=%lu,size_calls=%lu,other_calls=%lu",
                (unsigned long long)cost.event_us[0],
                (unsigned long long)cost.event_us[1],
                (unsigned long long)cost.event_us[2],
                (unsigned long long)cost.event_us[3],
                (unsigned long long)cost.event_us[4],
                (unsigned long long)cost.event_us[5],
                (unsigned long)cost.event_calls[0],
                (unsigned long)cost.event_calls[1],
                (unsigned long)cost.event_calls[2],
                (unsigned long)cost.event_calls[3],
                (unsigned long)cost.event_calls[4],
                (unsigned long)cost.event_calls[5]);
            ESP_LOGI(tag, "ui_event_object,v1,wave_us=%llu,overlay_us=%llu,marker_us=%llu,jog_us=%llu,label_us=%llu,other_us=%llu,wave_calls=%lu,overlay_calls=%lu,marker_calls=%lu,jog_calls=%lu,label_calls=%lu,other_calls=%lu",
                (unsigned long long)cost.object_us[0],
                (unsigned long long)cost.object_us[1],
                (unsigned long long)cost.object_us[2],
                (unsigned long long)cost.object_us[3],
                (unsigned long long)cost.object_us[4],
                (unsigned long long)cost.object_us[5],
                (unsigned long)cost.object_calls[0],
                (unsigned long)cost.object_calls[1],
                (unsigned long)cost.object_calls[2],
                (unsigned long)cost.object_calls[3],
                (unsigned long)cost.object_calls[4],
                (unsigned long)cost.object_calls[5]);
#if CONFIG_LV_USE_PROFILER
            djlink_draw_profile_t draw = djlink_draw_profile_take();
            uint64_t refresh_total = perf.refresh_us + perf.timer_us;
            uint64_t measured = draw.build_us + draw.raster_us;
            uint64_t other_us = refresh_total >= measured ? refresh_total - measured : 0;
            if (measured > refresh_total) ++draw.errors;
            ESP_LOGI(tag, "ui_draw_profile,v1,build_us=%llu,raster_us=%llu,other_us=%llu,build_calls=%lu,raster_calls=%lu,errors=%lu",
                (unsigned long long)draw.build_us, (unsigned long long)draw.raster_us,
                (unsigned long long)other_us,
                (unsigned long)draw.build_calls, (unsigned long)draw.raster_calls, (unsigned long)draw.errors);
#endif
            ESP_LOGI(tag, "ui_render_perf,v1,updates=%lu,scene_us=%llu,refresh_us=%llu,refresh_max_us=%lu,timer_us=%llu,submit_us=%llu,wait_us=%llu,pixels=%llu,bands=%lu,errors=%lu",
                (unsigned long)perf.updates, (unsigned long long)perf.scene_us,
                (unsigned long long)perf.refresh_us, (unsigned long)perf.refresh_max_us,
                (unsigned long long)perf.timer_us, (unsigned long long)perf.submit_us,
                (unsigned long long)perf.wait_us, (unsigned long long)perf.pixels,
                (unsigned long)perf.bands, (unsigned long)perf.errors);
#endif
            memset(&perf, 0, sizeof(perf));
            fps_start = esp_timer_get_time();
        }
        // Bound continuous GUI execution without adding a 100Hz tick to every frame.
        // A yield alone cannot let lower-priority idle run; retain a periodic blocking gap.
        if ((uint32_t)(now - last_idle_yield) >= 100) {
            vTaskDelay(1);
            last_idle_yield = ticks_ms();
        }
    }
}

esp_err_t djlink_gui_show_mock(unsigned scene)
{
    if (scene < 1 || scene > 3) return ESP_ERR_INVALID_ARG;
    djlink_audio_output_status_t status;
    djlink_audio_output_stream_status(&status);
    if (status.scratching) return ESP_ERR_INVALID_STATE;
    atomic_store(&requested_mock, scene);
    if (atomic_load(&running)) { djlink_gui_runtime_mock(scene); return ESP_OK; }
    return djlink_gui_start();
}

esp_err_t djlink_gui_start_msc(void)
{
    atomic_store(&requested_mock, 4);
    return djlink_gui_start();
}

void djlink_gui_leave_msc(void) { djlink_gui_runtime_leave_msc(); }

esp_err_t djlink_gui_start(void)
{
    esp_err_t result = djlink_gui_boot_progress(95, "Starting interface...");
    if (result != ESP_OK) return result;
    if (atomic_exchange(&starting, true)) return ESP_ERR_INVALID_STATE;
    const char *stage = "touch";
    ESP_LOGI(tag, "gui_start,v1,stage=%s,begin", stage);
    result = boot_touch_result;
    if (result != ESP_OK) goto fail;
    stage = "runtime";
    ESP_LOGI(tag, "gui_start,v1,stage=%s,begin", stage);
    result = djlink_gui_runtime_init(atomic_load(&requested_mock));
    if (result != ESP_OK) goto fail;
    stage = "tasks";
    ESP_LOGI(tag, "gui_start,v1,stage=%s,begin", stage);
    if (xTaskCreatePinnedToCore(touch_task, "gui_touch", 4096, NULL, 3, &touch_thread, 0) != pdPASS ||
        xTaskCreatePinnedToCore(control_task, "gui_control", 6144, NULL, 3, &control_thread, 0) != pdPASS ||
        xTaskCreatePinnedToCore(render_task, "gui_render", 8192, NULL, 5, &render_thread, 1) != pdPASS) {
        result = ESP_ERR_NO_MEM;
        goto fail;
    }
    stage = "touch_irq";
    ESP_LOGI(tag, "gui_start,v1,stage=%s,begin", stage);
    result = esp_lcd_touch_register_interrupt_callback(touch, touch_irq);
    if (result != ESP_OK) goto fail;
    stage = "ready_flush";
    ESP_LOGI(tag, "gui_start,v1,stage=%s,begin", stage);
    lv_label_set_text(boot_label, "Ready");
    lv_obj_set_width(boot_fill, 352);
    lv_refr_now(gui_display);
    flush_wait(gui_display);
    atomic_store(&running, true);
    xTaskNotifyGive(touch_thread);
    xTaskNotifyGive(control_thread);
    xTaskNotifyGive(render_thread);
    ESP_LOGI(tag, "ready: production Deck/Browser; IRQ -> touch -> control -> loader/snapshots -> render");
    return ESP_OK;
fail:
    ESP_LOGE(tag, "gui_start,v1,stage=%s,error=%s,internal_free=%u,dma_largest=%u", stage,
             esp_err_to_name(result), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    if (touch) esp_lcd_touch_register_interrupt_callback(touch, NULL);
    if (touch_thread) vTaskDelete(touch_thread);
    if (control_thread) vTaskDelete(control_thread);
    if (render_thread) vTaskDelete(render_thread);
    djlink_gui_runtime_destroy();
    if (gui_display && boot_label) {
        lv_label_set_text_fmt(boot_label, "%s: %s", stage, esp_err_to_name(result));
        lv_refr_now(gui_display);
        flush_wait(gui_display);
    }
    if (gui_display) { flush_wait(gui_display); lv_display_delete(gui_display); }
    gui_display = NULL; boot_label = NULL; boot_fill = NULL;
    if (touch) esp_lcd_touch_del(touch);
    if (touch_io) esp_lcd_panel_io_del(touch_io);
    if (touch_bus) i2c_del_master_bus(touch_bus);
    if (panel) esp_lcd_panel_del(panel);
    if (panel_io) esp_lcd_panel_io_del(panel_io);
    if (spi_initialized) spi_bus_free(SPI2_HOST);
    for (unsigned index = 0; index < 2; index++) {
        heap_caps_free(draw_buffers[index]);
        draw_buffers[index] = NULL;
    }
    if (flush_done) vSemaphoreDelete(flush_done);
    flush_done = NULL;
    flush_pending = false;
    touch = NULL; touch_io = NULL; touch_bus = NULL; panel = NULL; panel_io = NULL;
    boot_touch_attempted = false;
    touch_thread = NULL; control_thread = NULL; render_thread = NULL;
    spi_initialized = false;
    atomic_store(&starting, false);
    return result;
}
