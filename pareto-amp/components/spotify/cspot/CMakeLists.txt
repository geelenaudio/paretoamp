cmake_minimum_required(VERSION 3.16)

project(cspot)

# Configurable options
set(CSPOT_EXTERNAL_BELL "" CACHE STRING "External bell library target name, optional")

if(MSVC)
    add_compile_definitions(NOMINMAX _WINSOCK_DEPRECATED_NO_WARNINGS _CRT_SECURE_NO_WARNINGS)
    add_definitions(/wd4068 /wd4244 /wd4018 /wd4101 /wd4102 /wd4142 /wd4996)
endif()

# Main library sources
file(GLOB SOURCES "src/*.cpp" "src/*.c")

# Use externally specified bell library or the submodule
if(CSPOT_EXTERNAL_BELL)
    list(APPEND EXTRA_LIBS ${CSPOT_EXTERNAL_BELL})
else()
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/bell)
    list(APPEND EXTRA_LIBS bell)
endif()

# Pre-generated nanopb sources checked into protobuf/*.pb.{c,h}
file(GLOB PROTO_SRCS "protobuf/*.pb.c")
file(GLOB PROTO_HDRS "protobuf/*.pb.h")

add_library(cspot STATIC ${SOURCES} ${PROTO_SRCS})
target_compile_features(cspot PUBLIC cxx_std_20)
target_compile_options(cspot PRIVATE
    -Wno-unused-variable
    -Wno-unused-const-variable
    -Wno-missing-field-initializers
    -Wno-maybe-uninitialized
)

# PUBLIC to propagate includes from bell to cspot dependents
target_compile_definitions(bell PUBLIC PB_ENABLE_MALLOC PB_FIELD_32BIT)
target_link_libraries(cspot PUBLIC ${EXTRA_LIBS})
target_include_directories(cspot PUBLIC
    "include"
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/bell/external/nanopb"
    ${EXTRA_INCLUDES}
)
