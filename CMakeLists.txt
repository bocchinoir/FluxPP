cmake_minimum_required(VERSION 3.15)
project(FluxerLibrary LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17) 
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# --- UNIFIED OUTPUT DIRECTORY ---
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

# --- LIBRARY SOURCE FILES ---
add_library(fluxer_shared SHARED 
    src/fluxer.cpp
    src/audio_decoder.cpp
)

target_compile_definitions(fluxer_shared PRIVATE FLUXER_EXPORTS)

# --- INCLUDE SEARCH PATHS ---
target_include_directories(fluxer_shared PUBLIC 
    include
    third_party/livekit/include
    third_party/ffmpeg/include
    third_party/nlohmann/include
    third_party/boost/include
    third_party/openssl/include
)

if(WIN32)
    target_compile_definitions(fluxer_shared PRIVATE 
        _WIN32_WINNT=0x0A00     # Target Windows 10/11 for Boost.Asio
        WIN32_LEAN_AND_MEAN     # Prevents Windows.h macro bloat
    )
    # --- LINK IMPORT LIBRARIES (.lib) ---
    target_link_libraries(fluxer_shared PRIVATE 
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
    add_custom_command(TARGET fluxer_shared POST_BUILD
        # Copy LiveKit DLLs
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/livekit/bin/livekit.dll"
        $<TARGET_FILE_DIR:fluxer_shared>
        
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/livekit/bin/livekit_ffi.dll"
        $<TARGET_FILE_DIR:fluxer_shared>

        # Copy all FFmpeg DLLs
        COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffmpeg/bin"
        $<TARGET_FILE_DIR:fluxer_shared>

        # Copy all OpenSSL DLLs
        COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/openssl/bin"
        $<TARGET_FILE_DIR:fluxer_shared>
    )
elseif(UNIX AND NOT APPLE)
    target_link_libraries(fluxer_shared PRIVATE 
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/livekit/lib/liblivekit_ffi.so"
        avcodec avformat swresample avutil ssl crypto
    )
    set_target_properties(fluxer_shared PROPERTIES INSTALL_RPATH "$ORIGIN")
endif()

add_subdirectory(test_bot)