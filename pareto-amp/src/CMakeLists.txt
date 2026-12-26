# TinyUSB UAC gadget (espressif/usb_device_uac) exists only on S3. WROVER
# USB is a UART bridge; HAL_HAS_USB_AUDIO=0 collapses idf_usb_audio.cpp.
# Hard REQUIRES (not optional) so a missing managed component fails cmake
# instead of compiling idf_usb_audio.cpp without usb_device_uac.h.
set(GEELEN_USB_AUDIO_REQUIRES)
set(GEELEN_AIRPLAY_REQUIRES raop)
if(IDF_TARGET STREQUAL "esp32s3")
  list(APPEND GEELEN_USB_AUDIO_REQUIRES usb_device_uac)
  set(GEELEN_AIRPLAY_REQUIRES airplay2)
endif()

idf_component_register(
  SRCS
    "idf_main.cpp"
    "audio_engine.cpp"
    "audio_meters.cpp"
    "eq_coeffs.cpp"
    "audio_util.cpp"
    "idf_config_manager.cpp"
    "idf_wifi_manager.cpp"
    "idf_http_server.cpp"
    "idf_api.cpp"
    "idf_cpu_sampler.cpp"
    "idf_logs.cpp"
    "idf_dlna.cpp"
    "idf_mp3_streamer.cpp"
    "idf_voice_feedback.cpp"
    "idf_test_tone.cpp"
    "idf_a2dp_sink.cpp"
    "idf_airplay.cpp"
    "idf_spotify.cpp"
    "idf_usb_audio.cpp"
    "idf_snapclient.cpp"
    "snapcast_protocol.cpp"
    "idf_audio_arbitrator.cpp"
    "idf_volume.cpp"
    "idf_events.cpp"
    "idf_supervisor.cpp"
    "idf_voice_cache.cpp"
    "idf_state_stream.cpp"
    "idf_mode_manager.cpp"
    "idf_led.cpp"
    "idf_encoder.cpp"
    "idf_identity.cpp"
    "idf_mdns.cpp"
    # Hardware Abstraction Layer sources. Both DAC backends are always compiled;
    # each one is empty when `HAL_HAS_I2C_DAC` doesn't match the board (the
    # `#if` gates inside the .cpp collapse the file to nothing on the wrong
    # board so we don't need per-env `build_src_filter` gymnastics here).
    "hal/dac_none.cpp"
    "hal/dac_tas5825m.cpp"
    "hal/led_ws2812.cpp"
  INCLUDE_DIRS
    "."
    "../include"
  REQUIRES
    nvs_flash
    spiffs
    esp_wifi
    esp_netif
    esp_event
    esp_http_server
    esp_app_format
    esp_timer
    lwip
    mdns
    bt
    json
    libhelix-mp3
    driver
    tas5805m
    led_strip
    ${GEELEN_AIRPLAY_REQUIRES}
    spotify
    ${GEELEN_USB_AUDIO_REQUIRES}
)


