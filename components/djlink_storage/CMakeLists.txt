set(storage_requires esp_driver_gpio esp_driver_spi esp_blockdev fatfs espressif__spi_nand_flash espressif__esp_tinyusb djlink_rekordbox djlink_audio nvs_flash mbedtls esp_timer heap)
idf_component_register(
    SRCS "djlink_storage_probe.c" "djlink_storage_commit.c" "djlink_library.c" "djlink_storage_library.c"
    INCLUDE_DIRS "include"
    REQUIRES ${storage_requires}
)

# Keep filesystem/NAND nesting room on gui_loader's fixed 6 KiB stack.
set_source_files_properties("djlink_library.c" PROPERTIES COMPILE_OPTIONS "-Werror=frame-larger-than=1536")
