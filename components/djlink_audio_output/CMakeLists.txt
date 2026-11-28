idf_component_register(SRCS "djlink_audio_output.c" "djlink_audio_phase_resources.c" "djlink_audio_onboard.c" "djlink_audio_picola_pie.c" "djlink_audio_picola_pie.S" "djlink_audio_mp3.c" "djlink_audio_pcm_supply_mp3.c" "djlink_audio_grid.c" INCLUDE_DIRS "include"
    REQUIRES esp_driver_gpio esp_driver_i2c esp_driver_i2s esp_timer heap esp_psram espressif__esp_codec_dev espressif__esp_audio_codec djlink_audio djlink_transport djlink_storage djlink_rekordbox
    PRIV_REQUIRES efuse
    EMBED_FILES "assets/p4_track.wav")
set_source_files_properties("djlink_audio_picola_pie.c" PROPERTIES COMPILE_OPTIONS "-O2")
