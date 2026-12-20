#!/bin/bash
set -e

# Настройки для 64-бит
ARCH="x86_64-w64-mingw32"
INSTALL_DIR="$(cd ../ && pwd)/curl-openssl-static-x64"
SRC_DIR="$(pwd)/src"
MAKE_FLAGS="-j$(nproc)"

mkdir -p "$SRC_DIR"
mkdir -p "$INSTALL_DIR"

echo ">>> Building OpenSSL for MinGW (64-bit)..."
OPENSSL_VER="openssl-3.1.4"
if [ ! -d "$SRC_DIR/openssl" ]; then
    wget -q https://github.com/openssl/openssl/archive/refs/tags/$OPENSSL_VER.tar.gz -O $SRC_DIR/openssl.tar.gz
    tar xzf $SRC_DIR/openssl.tar.gz -C $SRC_DIR
    mv $SRC_DIR/openssl-$OPENSSL_VER $SRC_DIR/openssl
    rm $SRC_DIR/openssl.tar.gz
fi

cd "$SRC_DIR/openssl"
make clean || true
rm -f configdata.pm Makefile include/openssl/configuration.h

export CROSS_COMPILE="${ARCH}-"
export CFLAGS=""
export LDFLAGS=""

# Убрали no-docs — его нет в OpenSSL 3.1.4
./Configure mingw64 \
    no-shared \
    no-tests \
    --prefix="$INSTALL_DIR" \
    --openssldir="$INSTALL_DIR/ssl"

make $MAKE_FLAGS
# install_sw устанавливает только библиотеки и заголовки, без документации
make install_sw

# Создаем симлинк lib -> lib64 для совместимости с curl
if [ -d "$INSTALL_DIR/lib64" ] && [ ! -d "$INSTALL_DIR/lib" ]; then
    ln -s lib64 "$INSTALL_DIR/lib"
fi

unset CROSS_COMPILE

echo ">>> Building libcurl with OpenSSL support (64-bit)..."
CURL_VER="curl-8_4_0"
CURL_TAG="curl-8_4_0"
if [ ! -d "$SRC_DIR/curl" ]; then
    wget -q https://github.com/curl/curl/archive/refs/tags/$CURL_TAG.tar.gz -O $SRC_DIR/curl.tar.gz
    tar xzf $SRC_DIR/curl.tar.gz -C $SRC_DIR
    mv $SRC_DIR/curl-$CURL_VER $SRC_DIR/curl
    rm $SRC_DIR/curl.tar.gz
fi

cd "$SRC_DIR/curl"

if [ ! -f configure ]; then
    echo "Generating configure script..."
    autoreconf -fi
fi

# ВАЖНО: Добавляем LIBS с системными библиотеками Windows, 
# которые требуются для линковки статического OpenSSL
./configure \
    --host=$ARCH \
    --enable-static \
    --disable-shared \
    --with-openssl="$INSTALL_DIR" \
    --without-libssh2 \
    --without-nghttp2 \
    --without-zstd \
    --without-brotli \
    --without-zlib \
    --prefix="$INSTALL_DIR" \
    CPPFLAGS="-I$INSTALL_DIR/include" \
    LDFLAGS="-L$INSTALL_DIR/lib64" \
    LIBS="-lws2_32 -lgdi32 -lcrypt32 -ladvapi32 -luser32"

make $MAKE_FLAGS
make install

echo ">>> Dependencies built successfully in $INSTALL_DIR"
ls -lh "$INSTALL_DIR/lib64"