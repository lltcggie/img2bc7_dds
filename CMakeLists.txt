cmake_minimum_required(VERSION 3.15)
project(img2bc7_dds CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

add_executable(img2bc7_dds
    src/img2bc7_dds.cpp
    third_party/basis_universal/transcoder/basisu_transcoder.cpp
)

target_include_directories(img2bc7_dds PRIVATE third_party/stb third_party/basis_universal/transcoder)

# bc7f does not need KTX2 / Zstd support; disabling it avoids the external
# zstd dependency that basisu_transcoder.cpp would otherwise #include.
target_compile_definitions(img2bc7_dds PRIVATE
    BASISD_SUPPORT_KTX2=0
    BASISD_SUPPORT_KTX2_ZSTD=0
)

if(MSVC)
    target_compile_definitions(img2bc7_dds PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(img2bc7_dds PRIVATE /MP)
endif()
