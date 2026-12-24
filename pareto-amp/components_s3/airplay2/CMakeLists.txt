set(AP2_SRCS
    "src/pareto_ap2_shim.c"
    "src/alac_magic_cookie.c"
    "src/hap/hap.c"
    "src/hap/hap_crypto.c"
    "src/hap/hap_pair_setup.c"
    "src/hap/hap_pair_verify.c"
    "src/hap/srp.c"
    "src/hap/tlv8.c"
    "src/plist/base64.c"
    "src/plist/bplist_builder.c"
    "src/plist/bplist_parser.c"
    "src/plist/plist_xml.c"
    "src/rtsp/rtsp_conn.c"
    "src/rtsp/rtsp_crypto.c"
    "src/rtsp/rtsp_fairplay.c"
    "src/rtsp/rtsp_handlers.c"
    "src/rtsp/rtsp_message.c"
    "src/rtsp/rtsp_rsa.c"
    "src/rtsp/rtsp_server.c"
    "src/network/mdns_airplay.c"
    "src/network/ptp_clock.c"
    "src/network/ntp_clock.c"
    "src/network/socket_utils.c"
    "src/audio/audio_receiver.c"
    "src/audio/audio_stream.c"
    "src/audio/audio_stream_realtime.c"
    "src/audio/audio_stream_buffered.c"
    "src/audio/rtp_resend.c"
    "src/audio/audio_decoder.c"
    "src/audio/audio_decode_worker.c"
    "src/audio/audio_buffer.c"
    "src/audio/audio_timing.c"
    "src/audio/audio_epoch.c"
    "src/audio/audio_clock_map.c"
    "src/audio/audio_timeline.c"
    "src/audio/audio_scheduler.c"
    "src/audio/audio_engine_v2.c"
    "src/audio/audio_crypto.c"
)

idf_build_get_property(build_components BUILD_COMPONENTS)

if(libsodium IN_LIST build_components)
    set(AP2_SODIUM_REQ libsodium)
else()
    set(AP2_SODIUM_REQ espressif__libsodium)
endif()

if(esp_audio_codec IN_LIST build_components)
    set(AP2_CODEC_REQ esp_audio_codec)
else()
    set(AP2_CODEC_REQ espressif__esp_audio_codec)
endif()

if(mdns IN_LIST build_components)
    set(AP2_MDNS_REQ mdns)
else()
    set(AP2_MDNS_REQ espressif__mdns)
endif()

idf_component_register(
    SRCS ${AP2_SRCS}
    INCLUDE_DIRS
        "include"
    PRIV_INCLUDE_DIRS
        "shim_inc"
        "src"
        "src/hap"
        "src/plist"
        "src/rtsp"
        "src/network"
        "src/audio"
    PRIV_REQUIRES
        ${AP2_SODIUM_REQ}
        ${AP2_CODEC_REQ}
        ${AP2_MDNS_REQ}
        nvs_flash
        lwip
        esp_timer
        esp_netif
        esp_wifi
        mbedtls
        esp_app_format
)
