idf_component_register(SRCS "djlink_probe.c" "djlink_probe_grid.c" INCLUDE_DIRS "include"
    REQUIRES esp_driver_gpio esp_driver_gptimer esp_timer esp_hw_support djlink_sync)
