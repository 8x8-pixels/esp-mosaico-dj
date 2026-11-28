idf_component_register(SRCS "rekordbox_pdb.c" "rekordbox_anlz.c" "djlink_rekordbox_catalog.c" "djlink_rekordbox_analysis.c"
    INCLUDE_DIRS "include" PRIV_INCLUDE_DIRS "." REQUIRES log heap freertos esp_timer)
