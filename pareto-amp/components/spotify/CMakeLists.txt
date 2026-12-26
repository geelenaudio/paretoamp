idf_component_register(
    SRCS "Shim.cpp"
    INCLUDE_DIRS "." "cspot/include"
    PRIV_REQUIRES
        mbedtls
        mdns
        nvs_flash
        esp_http_server
        json
        esp_timer
        lwip
        pthread
)

target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_20)
target_compile_options(${COMPONENT_LIB} PRIVATE
    -Wno-unused-variable
    -Wno-unused-const-variable
    -Wchar-subscripts
    -Wunused-label
    -Wmaybe-uninitialized
    -Wmisleading-indentation
)

set(BELL_DISABLE_CODECS ON)
set(BELL_DISABLE_SINKS ON)
set(BELL_DISABLE_FMT ON)
set(BELL_DISABLE_REGEX ON)
set(BELL_ONLY_CJSON ON)
set(BELL_DISABLE_MQTT ON)
set(BELL_DISABLE_WEBSERVER ON)
set(CSPOT_TARGET_ESP32 ON)

set(_secret $ENV{SPOTIFY_SECRET})
if(_secret)
    separate_arguments(_secret)
    set_source_files_properties(Shim.cpp PROPERTIES COMPILE_OPTIONS "${_secret}")
endif()

# Use ESP-IDF's built-in json (cJSON) and bell's bundled tremor Vorbis decoder.
set(BELL_EXTERNAL_VORBIS "" CACHE STRING "use bundled tremor decoder" FORCE)
set(BELL_EXTERNAL_CJSON "idf::json" CACHE STRING "provide own CJSON" FORCE)

add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/cspot ${CMAKE_CURRENT_BINARY_DIR}/cspot)
target_link_libraries(${COMPONENT_LIB} PRIVATE cspot)
