idf_component_register(SRCS "main.c" "djlink_common_link.c" "djlink_phase_commit.c" "djlink_phase_driver.c" INCLUDE_DIRS "." REQUIRES djlink_audio esp_driver_gpio esp_timer efuse djlink_transport djlink_probe djlink_sync djlink_deck djlink_audio_output djlink_storage djlink_gui djlink_diagnostics djlink_settings)

set_source_files_properties(djlink_common_link.c PROPERTIES COMPILE_OPTIONS "-fstack-usage")
