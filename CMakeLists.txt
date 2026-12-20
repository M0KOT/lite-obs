cmake_minimum_required(VERSION 3.10)
project(LiteOBS LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(DEPS_DIR "${CMAKE_SOURCE_DIR}/deps")

# ============================================================
# Поиск SDL2 (x64)
# ============================================================
set(SDL_INCLUDE_DIR "")
set(SDL_LIB_DIR "")

if(EXISTS "${DEPS_DIR}/sdl2/x86_64-w64-mingw32/include/SDL2/SDL.h")
    set(SDL_INCLUDE_DIR "${DEPS_DIR}/sdl2/x86_64-w64-mingw32/include/SDL2")
    set(SDL_LIB_DIR "${DEPS_DIR}/sdl2/x86_64-w64-mingw32/lib")
elseif(EXISTS "${DEPS_DIR}/sdl2/include/SDL2/SDL.h")
    set(SDL_INCLUDE_DIR "${DEPS_DIR}/sdl2/include/SDL2")
    set(SDL_LIB_DIR "${DEPS_DIR}/sdl2/lib/x64")
else()
    message(FATAL_ERROR "SDL2 headers not found in deps/sdl2")
endif()

# ============================================================
# Поиск STATIC FFmpeg
# ============================================================
set(FFMPEG_INC "")
set(FFMPEG_LIB "")

if(EXISTS "${DEPS_DIR}/ffmpeg-static/include/libavcodec/avcodec.h")
    set(FFMPEG_INC "${DEPS_DIR}/ffmpeg-static/include")
    set(FFMPEG_LIB "${DEPS_DIR}/ffmpeg-static/lib")
elseif(EXISTS "${DEPS_DIR}/ffmpeg-static/libavcodec/avcodec.h")
    set(FFMPEG_INC "${DEPS_DIR}/ffmpeg-static")
    set(FFMPEG_LIB "${DEPS_DIR}/ffmpeg-static/lib")
elseif(EXISTS "${DEPS_DIR}/ffmpeg-static/x86_64-w64-mingw32/include/libavcodec/avcodec.h")
    set(FFMPEG_INC "${DEPS_DIR}/ffmpeg-static/x86_64-w64-mingw32/include")
    set(FFMPEG_LIB "${DEPS_DIR}/ffmpeg-static/x86_64-w64-mingw32/lib")
else()
    message(FATAL_ERROR "FFmpeg headers not found in deps/ffmpeg-static")
endif()

# ============================================================
# Поиск CURL, OpenSSL и JSON
# ============================================================
set(CURL_OPENSSL_DIR "${DEPS_DIR}/curl-openssl-static-x64")

if(NOT EXISTS "${CURL_OPENSSL_DIR}/lib/libcurl.a")
    message(FATAL_ERROR "libcurl.a not found. Run build_deps.sh first.")
endif()

# ============================================================
# Проверка наличия Vulkan заголовков
# ============================================================
set(HAS_VULKAN 0)
if(EXISTS "${CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES}/vulkan/vulkan.h")
    set(HAS_VULKAN 1)
elseif(EXISTS "/usr/x86_64-w64-mingw32/include/vulkan/vulkan.h")
    set(HAS_VULKAN 1)
endif()

message(STATUS "FFmpeg Include: ${FFMPEG_INC}")
message(STATUS "FFmpeg Lib: ${FFMPEG_LIB}")
message(STATUS "SDL Include: ${SDL_INCLUDE_DIR}")
message(STATUS "SDL Lib: ${SDL_LIB_DIR}")
message(STATUS "CURL/OpenSSL: ${CURL_OPENSSL_DIR}")
message(STATUS "Vulkan support: ${HAS_VULKAN}")

# ============================================================
# Include / Link директории
# ============================================================
include_directories(
    ${FFMPEG_INC}
    ${SDL_INCLUDE_DIR}
    ${CURL_OPENSSL_DIR}/include
    ${DEPS_DIR}/json
    ${DEPS_DIR}/imgui
    ${DEPS_DIR}/imgui/backends
    ${CMAKE_SOURCE_DIR}/x264/install/include
)

link_directories(
    ${FFMPEG_LIB}
    ${SDL_LIB_DIR}
    ${CURL_OPENSSL_DIR}/lib
    ${CURL_OPENSSL_DIR}/lib64
    ${CMAKE_SOURCE_DIR}/x264/install/lib
)

# ============================================================
# Основной исполняемый файл lite_obs.exe
# ============================================================
set(SOURCES
    src/main.cpp
    src/capture.cpp
    src/audio.cpp
    src/streamer.cpp
    src/chat_client.cpp
    src/youtube_api.cpp
    src/youtube_oauth.cpp
)

set(IMGUI_SOURCES
    ${DEPS_DIR}/imgui/imgui.cpp
    ${DEPS_DIR}/imgui/imgui_demo.cpp
    ${DEPS_DIR}/imgui/imgui_draw.cpp
    ${DEPS_DIR}/imgui/imgui_tables.cpp
    ${DEPS_DIR}/imgui/imgui_widgets.cpp
    ${DEPS_DIR}/imgui/backends/imgui_impl_sdl2.cpp
    ${DEPS_DIR}/imgui/backends/imgui_impl_sdlrenderer2.cpp
)

add_executable(lite_obs WIN32 ${SOURCES} ${IMGUI_SOURCES})
target_compile_definitions(lite_obs PRIVATE SDL_MAIN_HANDLED)

target_link_libraries(lite_obs
    -static
    -static-libgcc
    -static-libstdc++
    
    mingw32 SDL2main SDL2
    
    avformat avcodec swscale swresample avutil
    
    ${CMAKE_SOURCE_DIR}/x264/install/lib/libx264.a
    
    curl ssl crypto
    
    ws2_32 crypt32 wldap32 normaliz iphlpapi bcrypt advapi32
    
    mfuuid strmiids secur32 winmm ole32 oleaut32 uuid gdi32 user32 mmdevapi propsys imm32 version setupapi dxguid pthread m
)

# ============================================================
# game_hook.dll — инжектируемая DLL для захвата игр
# Поддерживает: OpenGL, DX9, DX11, Vulkan (если есть заголовки)
# ============================================================
add_library(game_hook SHARED src/game_hook.cpp)

if(HAS_VULKAN)
    target_compile_definitions(game_hook PRIVATE LITEOBS_HAS_VULKAN=1)
endif()

target_link_libraries(game_hook 
    opengl32 gdi32 user32 
    d3d9 d3d11 dxgi dxguid
    -static-libgcc -static-libstdc++ -static
)
set_target_properties(game_hook PROPERTIES PREFIX "" OUTPUT_NAME "game_hook")

# ============================================================
# inject32.exe — инжектор для 32-битных игр
# ============================================================
add_executable(inject32 src/inject32.cpp)
target_link_libraries(inject32 -static-libgcc -static-libstdc++ -static)