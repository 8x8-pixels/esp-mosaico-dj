#include <inttypes.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <stdatomic.h>
#include "driver/gpio.h"
#include "djlink_audio_output.h"
#include "djlink_transport.h"
#include "djlink_common_link.h"
#include "djlink_probe.h"
#include "djlink_storage_probe.h"
#include "djlink_gui.h"
#include "djlink_gui_model.h"
#include "djlink_settings.h"
#include "djlink_boot_mode.h"
#include "djlink_diagnostics.h"
#include "esp_chip_info.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *tag = "sync_probe";

#if DJLINK_CENTRAL
static atomic_bool stream_console_ready;
static atomic_bool stream_startup_finished;
static bool stream_gui_started;

#ifndef CONFIG_DJLINK_STORAGE_FORMAT_ON_BOOT
/* Only ordinary GUI/common-link boot owns this reader. Legacy Deck firmware
 * has its own console task. Bounded nonblocking poll on existing main loop. */
static void gui_diagnostics_poll(void)
{
    static char line[80];
    static size_t length;
    static bool overflow;
    for(unsigned i=0;i<96;i++) {
        int c=getchar();
        if(c==EOF) {clearerr(stdin);break;}
        if(c=='\r' || c=='\n') {
            if(overflow) ESP_LOGW("djlink_console","diagnostic line too long (max80 bytes), discarded");
            else if(length) {
                if(length==11 && !memcmp(line,"diag memory",11)) esp_log_level_set("djlink_memory",ESP_LOG_WARN);
                if(!djlink_diagnostics_command(line,length))
                    ESP_LOGW("djlink_console","use diag cpu / diag memory / diag cache");
            }
            length=0;overflow=false;
        } else if(c==8 || c==127) {
            if(!overflow && length) length--;
        } else if(!overflow && length<sizeof(line)) line[length++]=(char)c;
        else overflow=true;
    }
}
#endif

static bool stream_console_line(const char *line, size_t length)
{
    if (length > 0 && line[length - 1] == '\r') length--;
    if (length == 1 && (line[0] == 'd' || line[0] == 'D') && stream_gui_started) {
        djlink_gui_leave_msc();
        return true;
    }
    if (djlink_diagnostics_command(line, length)) return true;
    if (length >= 3 && !memcmp(line, "gui", 3)) {
        unsigned scene = djlink_gui_mock_command(line, length);
        esp_err_t result = ESP_ERR_INVALID_ARG;
        esp_log_level_set("djlink_gui", ESP_LOG_INFO);
        if (!atomic_load(&stream_startup_finished)) result = ESP_ERR_INVALID_STATE;
        else if (scene) result = djlink_gui_show_mock(scene);
        if (result == ESP_OK) stream_gui_started = true;
        ESP_LOGW("djlink_gui", "console mock scene=%u result=%s (gui mock deck | browser | cues; static, no touch)",
            scene, esp_err_to_name(result));
        return true;
    }
    if (length < 5 || memcmp(line, "audio", 5) != 0) return false;
    if (length >= 13 && memcmp(line, "audio scratch", 13) == 0) {
        esp_err_t result = ESP_ERR_INVALID_ARG;
        if (!atomic_load(&stream_console_ready) || stream_gui_started) result = ESP_ERR_INVALID_STATE;
        else if (length == 19 && memcmp(line + 13, " begin", 6) == 0) {
            result = djlink_audio_output_scratch_begin();
        }
        else if (length == 17 && memcmp(line + 13, " end", 4) == 0) result = djlink_audio_output_scratch_end();
        else if (length > 20 && length <= 25 && memcmp(line + 13, " speed ", 7) == 0) {
            size_t digit = 20;
            int sign = 1, speed = 0;
            if (line[digit] == '-') { sign = -1; ++digit; }
            bool valid_speed = digit < length;
            for (; valid_speed && digit < length; ++digit) {
                if (line[digit] < '0' || line[digit] > '9') valid_speed = false;
                else speed = speed * 10 + line[digit] - '0';
            }
            if (valid_speed) result = djlink_audio_output_scratch_speed(sign * speed);
        }
        ESP_LOGW("djlink_audio", "console scratch result=%s (headless p mode only; GUI owns touch JOG)", esp_err_to_name(result));
        return true;
    }
    unsigned rate = 0;
    bool valid = (length == 14 || length == 15) && memcmp(line, "audio rate ", 11) == 0;
    for (size_t index = 11; valid && index < length; index++) {
        if (line[index] < '0' || line[index] > '9') valid = false;
        else rate = rate * 10 + (unsigned)(line[index] - '0');
    }
    if (!valid || rate < 840 || rate > 1160) {
        ESP_LOGW("djlink_audio", "console: use audio rate 840..1160 (permille; 1000=100%%)");
        return true;
    }
    esp_err_t result = atomic_load(&stream_console_ready) ? djlink_audio_output_set_stream_rate(rate) : ESP_ERR_INVALID_STATE;
    ESP_LOGW("djlink_audio", "console rate requested=%u result=%s", rate, esp_err_to_name(result));
    return true;
}
#endif

void app_main(void)
{
    esp_log_level_set("*", ESP_LOG_WARN);
    esp_log_level_set("djlink_storage", ESP_LOG_INFO);
#if DJLINK_CENTRAL
    djlink_diagnostics_memory("boot");
#endif

    esp_chip_info_t chip_info;
    esp_chip_info(&chip_info);
    ESP_LOGI(tag, "board=%s chip_revision=%u sdk=%s", DJLINK_BOARD_NAME,
             chip_info.revision, esp_get_idf_version());

#if DJLINK_CENTRAL
    const char *stream_path = NULL;
    char boot_key = 0;
#ifndef CONFIG_DJLINK_STORAGE_FORMAT_ON_BOOT
    esp_err_t settings_result = djlink_settings_init();
    if (settings_result != ESP_OK) ESP_LOGE(tag, "settings load failed: %s; using defaults", esp_err_to_name(settings_result));
    djlink_audio_output_set_volume(djlink_settings_get().volume);
    esp_err_t boot_lcd_result = djlink_gui_boot_progress(5, "Waiting for boot selection...");
    bool boot_lcd = boot_lcd_result == ESP_OK;
    if (!boot_lcd) ESP_LOGE(tag, "boot LCD unavailable: %s", esp_err_to_name(boot_lcd_result));
    boot_key = djlink_boot_default(0);
    bool requested_msc = false;
    esp_err_t boot_result = djlink_settings_take_msc(&requested_msc);
    if (boot_result != ESP_OK) ESP_LOGE(tag, "MSC boot request unavailable: %s", esp_err_to_name(boot_result));
    if (requested_msc) boot_key = 'm';
    ESP_LOGW("djlink_storage",
             "boot_mode: default GUI; m=USB MSC, s=WAV, p=MP3, g=GUI, d=DJ probe on UART within 5 seconds");
    int stdin_flags = fcntl(STDIN_FILENO, F_GETFL, 0);
    fcntl(STDIN_FILENO, F_SETFL, stdin_flags | O_NONBLOCK);
    for (int attempt = 0; !requested_msc && attempt < 50; attempt++) {
        char input = 0;
        if (read(STDIN_FILENO, &input, 1) == 1 && djlink_boot_key(input)) {
            boot_key = input;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    fcntl(STDIN_FILENO, F_SETFL, stdin_flags);
    if (boot_key != 'g' && boot_key != 'm') { djlink_gui_boot_close(); boot_lcd = false; }
    if (boot_key == 's' || boot_key == 'p' || boot_key == 'g' || boot_key == 'm') {
        if (boot_lcd) djlink_gui_boot_progress(20, "Reading storage and library...");
        esp_err_t mount_result = djlink_storage_mount_for_stream();
        if (boot_lcd) djlink_gui_boot_progress(40, mount_result == ESP_OK ? "Track library ready" : "Storage unavailable");
        stream_path = mount_result == ESP_OK && boot_key != 'm' ? (boot_key != 's' ? djlink_storage_first_mp3_path() : djlink_storage_first_wave_path()) : NULL;
        if (stream_path == NULL && boot_key != 'm') {
            if (boot_lcd) djlink_gui_boot_progress(40, "Storage or track unavailable");
            ESP_LOGE(tag, "NAND stream unavailable (%s)",
                     esp_err_to_name(mount_result == ESP_OK ? ESP_ERR_NOT_FOUND : mount_result));
        }
    }
#endif
    if (boot_key != 's' && boot_key != 'p' && boot_key != 'g' && boot_key != 'm') {
        esp_err_t storage_probe_result = djlink_storage_probe_run();
        if (storage_probe_result != ESP_OK) {
            ESP_LOGE(tag, "non-destructive NAND probe failed: %s",
                     esp_err_to_name(storage_probe_result));
        }
    }
#endif

    const djlink_probe_config_t probe_config = {
        .out_gpio = GPIO_NUM_46, .in_gpio = GPIO_NUM_47, .board_name = DJLINK_BOARD_NAME,
        .master = DJLINK_CENTRAL,
#if DJLINK_CENTRAL
        .disable_gpio = boot_key == 's' || boot_key == 'p' || boot_key == 'g' || boot_key == 'm',
#endif
    };
#if DJLINK_CENTRAL && !defined(CONFIG_DJLINK_STORAGE_FORMAT_ON_BOOT)
    if (boot_lcd) djlink_gui_boot_progress(55, "Starting communication...");
#endif
    ESP_ERROR_CHECK(djlink_probe_start(&probe_config));
#if DJLINK_CENTRAL
    djlink_transport_set_console_handler(stream_console_line);
#endif
#if DJLINK_CENTRAL && !defined(CONFIG_DJLINK_STORAGE_FORMAT_ON_BOOT)
    if (boot_key == 'g' || boot_key == 'm') ESP_ERROR_CHECK(djlink_common_link_start());
    else ESP_ERROR_CHECK(djlink_transport_start(DJLINK_CENTRAL));
#else
    ESP_ERROR_CHECK(djlink_transport_start(DJLINK_CENTRAL));
#endif
#if DJLINK_CENTRAL
    djlink_diagnostics_memory("transport_initialized");
    esp_err_t stream_result = ESP_ERR_NOT_FOUND;
    if (stream_path != NULL && boot_key != 'g') {
#ifndef CONFIG_DJLINK_STORAGE_FORMAT_ON_BOOT
        if (boot_lcd) djlink_gui_boot_progress(70, "Preparing audio and analysis...");
#endif
        esp_log_level_set("djlink_audio", ESP_LOG_INFO);
        if (boot_key == 'g') {
            stream_result = djlink_audio_output_select_mp3(stream_path);
        } else if (boot_key == 's') {
            stream_result = djlink_audio_output_start_external_stream(stream_path);
        } else {
            stream_result = djlink_audio_output_start_external_mp3(stream_path);
        }
        if (stream_result != ESP_OK) {
#ifndef CONFIG_DJLINK_STORAGE_FORMAT_ON_BOOT
            if (boot_lcd) djlink_gui_boot_progress(70, "Audio preparation failed");
#endif
            ESP_LOGE(tag, "NAND stream start failed: %s",
                     esp_err_to_name(stream_result));
        }
    }
    if (stream_result != ESP_OK && boot_key != 'g' && boot_key != 'm') {
        ESP_ERROR_CHECK(djlink_audio_output_start_external_track());
    }
    if (boot_key == 'g' || boot_key == 'm') {
        esp_log_level_set("djlink_gui", ESP_LOG_INFO);
        if (boot_key == 'm') {
#ifndef CONFIG_DJLINK_STORAGE_FORMAT_ON_BOOT
            if (boot_lcd) djlink_gui_boot_progress(85, "Preparing USB storage...");
#endif
            esp_err_t msc_result = djlink_storage_msc_run();
            if (msc_result != ESP_OK) ESP_LOGE(tag, "MSC startup failed: %s", esp_err_to_name(msc_result));
        }
        esp_err_t gui_result = boot_key == 'm' ? djlink_gui_start_msc() : djlink_gui_start();
        stream_gui_started = gui_result == ESP_OK;
        if (gui_result != ESP_OK) ESP_LOGE(tag, "GUI start failed: %s", esp_err_to_name(gui_result));
        else if (stream_result == ESP_OK && djlink_settings_get().backend == 1) {
            esp_err_t output_result = djlink_audio_output_set_backend(1);
            if (output_result != ESP_OK) ESP_LOGE(tag, "saved Onboard output unavailable: %s", esp_err_to_name(output_result));
        }
    }
    atomic_store(&stream_console_ready, stream_result == ESP_OK || boot_key == 'g');
    atomic_store(&stream_startup_finished, true);
    djlink_diagnostics_memory("startup_finished");
    if (stream_result == ESP_OK) ESP_LOGW("djlink_audio", "console ready: audio rate 840..1160 / audio scratch begin");
    if (stream_gui_started) {
        // FPS investigation: keep low-frequency performance telemetry and errors.
        esp_log_level_set("*", ESP_LOG_ERROR);
        esp_log_level_set("djlink_storage", ESP_LOG_ERROR);
        esp_log_level_set("djlink_audio", ESP_LOG_ERROR);
        esp_log_level_set("djlink_gui", ESP_LOG_ERROR);
        esp_log_level_set("djlink_fps", ESP_LOG_INFO);
        esp_log_level_set("djlink_pair", ESP_LOG_ERROR);
        esp_log_level_set("djlink_pair_clock", ESP_LOG_ERROR);
        esp_log_level_set("djlink_pair_sync", ESP_LOG_ERROR);
        esp_log_level_set("djlink_perf", ESP_LOG_ERROR);
        esp_log_level_set("djlink_library", ESP_LOG_ERROR);
        esp_log_level_set("djlink_hotcue", ESP_LOG_ERROR);
    }
#ifdef CONFIG_DJLINK_LOAD_DIAGNOSTICS
    // Apply after the GUI's wildcard quiet filter; keep other diagnostics quiet.
    esp_log_level_set("djlink_load", ESP_LOG_INFO);
    ESP_LOGI("djlink_load", "load_diag,v1,enabled=1");
#endif
#endif
#if DJLINK_CENTRAL && !defined(CONFIG_DJLINK_STORAGE_FORMAT_ON_BOOT)
    bool gui_diagnostic_input=false;
    if((boot_key=='g' || boot_key=='m') && stream_gui_started) {
        esp_log_level_set("djlink_console",ESP_LOG_INFO);
        int flags=fcntl(STDIN_FILENO,F_GETFL,0);
        gui_diagnostic_input=flags>=0 && fcntl(STDIN_FILENO,F_SETFL,flags|O_NONBLOCK)>=0;
        if(gui_diagnostic_input) clearerr(stdin);
        if(gui_diagnostic_input) ESP_LOGI("djlink_console","diagnostic input ready; diag cpu + Enter (poll ~2s; no local echo)");
        else ESP_LOGE("djlink_console","cannot enable nonblocking diagnostic input");
    }
#endif
    while (true) {
#if DJLINK_CENTRAL && !defined(CONFIG_DJLINK_STORAGE_FORMAT_ON_BOOT)
        if(stream_gui_started) djlink_gui_diagnostics_poll();
        if(gui_diagnostic_input) gui_diagnostics_poll();
#endif
        ESP_LOGI(tag, "heartbeat board=%s uptime_us=%" PRId64 " in_level=%d",
                 DJLINK_BOARD_NAME, esp_timer_get_time(), gpio_get_level(GPIO_NUM_47));
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}
