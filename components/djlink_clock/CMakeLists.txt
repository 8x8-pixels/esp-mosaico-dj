idf_component_register(SRCS "djlink_clock.c" "djlink_clock_map.c" INCLUDE_DIRS "include" REQUIRES djlink_common)
set_source_files_properties("djlink_clock_map.c" PROPERTIES COMPILE_OPTIONS "-Werror=frame-larger-than=256")
