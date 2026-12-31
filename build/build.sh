#!/bin/sh
# Builds build/out/kino for NextUI (tg5040 and h700) in a Debian bullseye container: cross-compiling on x86_64
# with Docker, or native with Apple's container tool.
# The first run also builds FFmpeg, libass and libmpv as static libraries (build/deps.sh); later runs reuse them.
# SDL2_ttf is linked statically too, so the binary needs only the device's SDL2, ALSA, zlib and libc.
set -e
cd "$(dirname "$0")/.."
sh build/fetch.sh
mkdir -p build/out
if command -v container >/dev/null 2>&1; then   # Apple's container tool: native arm64
  IMG=nextui-kino-build:$(shasum -a 256 build/Dockerfile.arm64 | cut -c1-12)   # a changed Dockerfile gets a new image
  container image inspect "$IMG" >/dev/null 2>&1 || container build --progress plain -t "$IMG" -f build/Dockerfile.arm64 build
  run() { container run --rm -c 10 -m 10G -v "$PWD:/w" -w /w "$IMG" "$@"; }
else
  docker build -q -t nextui-kino-build build >/dev/null
  run() { docker run --rm -u "$(id -u):$(id -g)" -v "$PWD:/w" -w /w nextui-kino-build "$@"; }
fi
run sh -c '
set -e
dep() { sh build/deps.sh $1 >build/out/$1.log 2>&1 || { tail -40 build/out/$1.log; exit 1; }; }
dep text & T=$!
dep ffmpeg & F=$!
wait $T; wait $F
dep mpv
sh build/cedarc.sh
export PKG_CONFIG_PATH=/w/build/out/prefix/lib/pkgconfig
aarch64-linux-gnu-gcc -O2 -Wall -fPIE -pie -fstack-protector-strong -D_FORTIFY_SOURCE=2 -Wl,-z,relro,-z,now -Wl,--gc-sections -o build/out/kino src/*.c src/vendor/cJSON.c ui/dot/src/dot.c \
  -Iui/dot/src -Ibuild/out/prefix/include $(pkg-config --cflags sdl2) \
  -Lbuild/out/prefix/lib -lmpv -lass -lharfbuzz -lfribidi \
  -l:libSDL2_ttf.a -lfreetype \
  -lplacebo -lavfilter -lavformat -lavcodec -lswresample -lswscale -lavutil \
  $(pkg-config --libs sdl2) -lasound -lz -lstdc++ -latomic -lpthread -ldl -lrt -lm
# only android_guard in cedardec.c may be thread-local: more moves it, and the TrimUIs fall back to software decoding
tls=$(aarch64-linux-gnu-readelf -lW build/out/kino | awk "/ TLS /{print \$6}")
[ "$tls" = 0x000020 ] || { echo "thread-local data is $tls bytes, not 0x000020: the video engine would not load (src/cedar/cedardec.c)"; exit 1; }
cp build/out/kino build/out/kino.debug; aarch64-linux-gnu-strip build/out/kino
ls -la build/out/kino
echo needs: $(aarch64-linux-gnu-objdump -p build/out/kino | grep NEEDED | tr -s " " | cut -d" " -f3 | tr "\n" " ")
'
