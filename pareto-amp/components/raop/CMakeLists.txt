if(IDF_TARGET STREQUAL "esp32s3" OR IDF_TARGET STREQUAL "esp32")
  idf_component_register(
    SRCS
      "raop.c"
      "rtp.c"
      "util.c"
      "dmap_parser.c"
      "alac/alac_wrapper.cpp"
      "alac/ALACDecoder.cpp"
      "alac/ALACBitUtilities.c"
      "alac/EndianPortable.c"
      "alac/ag_dec.c"
      "alac/dp_dec.c"
      "alac/matrix_dec.c"
    INCLUDE_DIRS
      "."
      "alac"
    REQUIRES
      esp_timer
      esp_system
      esp_hw_support
      lwip
      mbedtls
      mdns
      freertos
      esp_netif
      esp_wifi
      log
      pthread
  )
  set_source_files_properties(raop.c PROPERTIES COMPILE_FLAGS "-Wno-misleading-indentation")
else()
  idf_component_register(INCLUDE_DIRS ".")
endif()
