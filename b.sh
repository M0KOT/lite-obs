cd lite-obs/
rm -rf build && mkdir build && cd build

cmake .. \
    -DCMAKE_TOOLCHAIN_FILE="../toolchain-mingw.cmake" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_FLAGS_RELEASE="-O3 -DNDEBUG" \
    -DCMAKE_MAKE_PROGRAM=/usr/bin/make

make -j$(nproc)
cd ..

i686-w64-mingw32-g++ -O3 -shared src/game_hook.cpp -o build/game_hook32.dll \
    -lopengl32 -lgdi32 -luser32 -ld3d9 -ld3d11 -ldxgi -ldxguid \
    -static-libgcc -static-libstdc++ -static

i686-w64-mingw32-g++ -O2 src/inject32.cpp -o build/inject32.exe \
    -static-libgcc -static-libstdc++ -static

rm -rf dist && mkdir -p dist
cp build/lite_obs.exe build/game_hook.dll build/game_hook32.dll build/inject32.exe dist/
ls -lh dist/
zip -r LiteOBS_Win7_FullStatic.zip dist/
