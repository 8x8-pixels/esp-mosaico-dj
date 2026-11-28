#include "djlink_gui.h"
#include "djlink_gui_link.h"

bool djlink_gui_link_publish(const djlink_gui_link_view_t *view) { (void)view; return false; }
bool djlink_gui_link_decision(djlink_gui_link_decision_t *decision) { (void)decision; return false; }
bool djlink_gui_deck_view(djlink_gui_deck_view_t *view) { (void)view; return false; }

esp_err_t djlink_gui_boot_progress(unsigned percent, const char *stage)
{ (void)percent; (void)stage; return ESP_ERR_NOT_SUPPORTED; }
void djlink_gui_boot_close(void) {}

esp_err_t djlink_gui_start(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t djlink_gui_start_msc(void) { return ESP_ERR_NOT_SUPPORTED; }
void djlink_gui_leave_msc(void) {}
esp_err_t djlink_gui_show_mock(unsigned scene) { (void)scene; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t djlink_gui_set_brightness(unsigned percent) { (void)percent; return ESP_ERR_NOT_SUPPORTED; }

void djlink_gui_diagnostics_poll(void) {}

bool djlink_gui_read_counters(djlink_gui_counters_t *out) { (void)out; return false; }

bool djlink_gui_sync_context_publish(const djlink_gui_sync_context_t *context) { (void)context;return false; }
