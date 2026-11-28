idf_component_register(SRCS "djlink_audio_timeline.c" "djlink_audio_wav.c"
    "djlink_audio_phase_seek.c"
    "djlink_audio_phase_block.c"
    "djlink_audio_sync_metadata.c" "djlink_audio_sync_store.c"
    "djlink_audio_pcm_cache.c" "djlink_audio_pcm_supply.c" "djlink_audio_pcm_trace.c" "djlink_audio_beat_jump.c"
    "djlink_audio_pcm_cached_view.c" "djlink_audio_pcm_cached_engine.c" "djlink_audio_pcm_prefetch.c"
    "djlink_audio_picola_stream.c" "djlink_audio_picola_search.c" "djlink_audio_mono.c"
    "djlink_audio_resample.c" "djlink_audio_seek.c" "djlink_audio_mp3_index.c" "djlink_audio_mp3_build.c" "djlink_audio_hotcue.c"
    "djlink_audio_scratch_envelope.c" "djlink_audio_mp3_pvbr.c" INCLUDE_DIRS "include" REQUIRES djlink_common)

# The device caller supplies CRC scratch; prevent a large automatic frame returning.
set_source_files_properties("djlink_audio_mp3_build.c" PROPERTIES COMPILE_OPTIONS "-Werror=frame-larger-than=512")
set_source_files_properties("djlink_audio_sync_metadata.c" "djlink_audio_sync_store.c"
    PROPERTIES COMPILE_OPTIONS "-Werror=frame-larger-than=256")

# Real-time DSP loops: host checks already use -O2; do not size-optimize these.
set_source_files_properties("djlink_audio_picola_search.c" "djlink_audio_picola_stream.c"
    PROPERTIES COMPILE_OPTIONS "-O2;-Werror=frame-larger-than=256")
