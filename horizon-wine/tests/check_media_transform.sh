#!/bin/sh
# Requires the generated Wine PE headers, FFmpeg 7 development libraries,
# and an ffmpeg executable with libx264 for synthetic test clips.
set -eu
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
pe=${WINE_NX_PE_BUILD_DIR:-horizon-wine/build-wine-amd64-pe}
clang -fshort-wchar -DWINE_UNIX_LIB -D__WINESRC__ -D_WIN64 -D_NTSYSTEM_ \
    -DWINBASEAPI= -D_ACRTIMP= -I"$pe/include" -Iinclude -Wno-ignored-attributes \
    -O1 -g -fsanitize=address,undefined -DMEDIA_HW_TEST horizon-wine/tests/media_hw_mock.c horizon-wine/tests/media_transform.c \
    $(pkg-config --cflags --libs libavformat libavcodec libswresample libswscale libavutil) -o "$work/check"
ffmpeg -loglevel error -f lavfi -i testsrc2=s=160x96:r=24 -f lavfi -i sine=sample_rate=48000 \
    -t 1 -c:v libx264 -bf 2 -pix_fmt yuv420p -c:a aac -ac 2 "$work/sample.mp4"
ffmpeg -loglevel error -i "$work/sample.mp4" -c copy -f mpegts "$work/sample.ts"
ffmpeg -loglevel error -f lavfi -i color=red:s=2560x1440:r=24 -frames:v 3 \
    -c:v libx264 -preset ultrafast -pix_fmt yuv420p "$work/menu.mp4"
"$work/check" "$work/sample.mp4" "$work/menu.mp4"
ffmpeg -loglevel error -i "$work/menu.mp4" -c copy -f mpegts "$work/menu.ts"
"$work/check" "$work/sample.ts" "$work/menu.ts"
