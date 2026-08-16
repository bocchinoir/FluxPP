cmake_minimum_required(VERSION 3.15)
project(FluxPP LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# --- UNIFIED OUTPUT DIRECTORY ---
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

# --- LIBRARY SOURCE FILES ---
add_library(fluxpp_shared SHARED 
    src/fluxpp.cpp
    src/audio_decoder.cpp
)

target_compile_definitions(fluxpp_shared PRIVATE FLUXPP_EXPORTS)

# --- INCLUDE SEARCH PATHS ---
target_include_directories(fluxpp_shared PUBLIC 
    include
    third_party/livekit/include
    third_party/ffmpeg/include
    third_party/nlohmann/include
    third_party/boost/include
    third_party/openssl/include
)

if(WIN32)
    target_compile_definitions(fluxpp_shared PRIVATE 
        _WIN32_WINNT=0x0A00     # Target Windows 10/11 for Boost.Asio
        WIN32_LEAN_AND_MEAN     # Prevents Windows.h macro bloat
    )

    # --- LINK IMPORT LIBRARIES (.lib) ---
    target_link_libraries(fluxpp_shared PRIVATE 
        # LiveKit
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/livekit/lib/livekit.lib"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/livekit/lib/livekit_ffi.dll.lib"
        
        # FFmpeg
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffmpeg/lib/avcodec.lib"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffmpeg/lib/avformat.lib"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffmpeg/lib/swresample.lib"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffmpeg/lib/avutil.lib"

        # OpenSSL
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/openssl/lib/libssl.lib"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/openssl/lib/libcrypto.lib"
    )
    
    # --- COPY RUNTIME LIBRARIES (.dll) TO BUILD OUTPUT ---
    add_custom_command(TARGET fluxpp_shared POST_BUILD
        # Copy LiveKit DLLs
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/livekit/bin/livekit.dll"
        $<TARGET_FILE_DIR:fluxpp_shared>
        
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/livekit/bin/livekit_ffi.dll"
        $<TARGET_FILE_DIR:fluxpp_shared>

        # Copy all FFmpeg DLLs
        COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffmpeg/bin"
        $<TARGET_FILE_DIR:fluxpp_shared>

        # Copy all OpenSSL DLLs
        COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/openssl/bin"
        $<TARGET_FILE_DIR:fluxpp_shared>
    )
elseif(UNIX AND NOT APPLE)
    target_link_libraries(fluxpp_shared PRIVATE 
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/livekit/lib/liblivekit_ffi.so"
        avcodec avformat swresample avutil ssl crypto
    )
    set_target_properties(fluxpp_shared PROPERTIES INSTALL_RPATH "$ORIGIN")
endif()

add_subdirectory(test_bot)