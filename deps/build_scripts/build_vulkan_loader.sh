#!/bin/bash
set -e

ARCH="x86_64-w64-mingw32"
INSTALL_DIR="$(cd ../ && pwd)/vulkan-static"
SRC_DIR="$(pwd)/src"
MAKE_FLAGS="-j$(nproc)"

mkdir -p "$SRC_DIR" "$INSTALL_DIR"

echo ">>> Building Vulkan Loader (static)..."
VULKAN_VER="v1.3.261"

if [ ! -d "$SRC_DIR/Vulkan-Loader" ]; then
    echo "Downloading Vulkan Loader $VULKAN_VER..."
    wget -q "https://github.com/KhronosGroup/Vulkan-Loader/archive/refs/tags/$VULKAN_VER.tar.gz" -O "$SRC_DIR/vulkan-loader.tar.gz"
    tar xzf "$SRC_DIR/vulkan-loader.tar.gz" -C "$SRC_DIR"
    # Автоматически находим распакованную папку (имя может отличаться)
    mv "$SRC_DIR"/Vulkan-Loader-* "$SRC_DIR/Vulkan-Loader"
    rm "$SRC_DIR/vulkan-loader.tar.gz"
fi

cd "$SRC_DIR/Vulkan-Loader"

# Очищаем предыдущую сборку
rm -rf build
mkdir -p build && cd build

echo "Configuring with CMake..."
cmake .. \
    -G "MinGW Makefiles" \
    -DCMAKE_SYSTEM_NAME=Windows \
    -DCMAKE_C_COMPILER=$ARCH-gcc \
    -DCMAKE_CXX_COMPILER=$ARCH-g++ \
    -DCMAKE_RC_COMPILER=$ARCH-windres \
    -DCMAKE_INSTALL_PREFIX="$INSTALL_DIR" \
    -DBUILD_SHARED_LIBS=OFF \
    -DBUILD_TESTS=OFF \
    -DBUILD_WSI_XCB_SUPPORT=OFF \
    -DBUILD_WSI_XLIB_SUPPORT=OFF \
    -DBUILD_WSI_WAYLAND_SUPPORT=OFF \
    -DBUILD_WSI_SCREEN_QNX_SUPPORT=OFF \
    -DENABLE_WERROR=OFF \
    -DUSE_GAS=OFF \
    -DCMAKE_C_FLAGS="-DVK_USE_PLATFORM_WIN32_KHR -DWIN32 -D_CRT_SECURE_NO_WARNINGS" \
    -DCMAKE_CXX_FLAGS="-DVK_USE_PLATFORM_WIN32_KHR -DWIN32 -D_CRT_SECURE_NO_WARNINGS"

echo "Building..."
make $MAKE_FLAGS

echo "Installing..."
make install

echo ">>> Vulkan Loader built successfully"
echo ">>> Contents of $INSTALL_DIR/lib:"
ls -lh "$INSTALL_DIR/lib" 2>/dev/null || echo "(no lib dir)"
echo ">>> Contents of $INSTALL_DIR/include:"
ls "$INSTALL_DIR/include" 2>/dev/null || echo "(no include dir)"