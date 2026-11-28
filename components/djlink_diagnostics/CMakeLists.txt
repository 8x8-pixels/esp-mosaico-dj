idf_component_register(SRCS "djlink_diagnostics.c" "djlink_cpu_usage.c" "djlink_cache_stats.c" "djlink_cache_usage.c"
    INCLUDE_DIRS "include" REQUIRES heap freertos log esp_timer esp_hw_support PRIV_REQUIRES djlink_gui)
