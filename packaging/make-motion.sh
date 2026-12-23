#!/bin/sh
# The animated logo as files, in design/motion. Needs ffmpeg, and logo_film built:
#   cmake --build build --target logo_film && packaging/make-motion.sh
set -e
cd "$(dirname "$0")/.."
film=build/logo_film
out=design/motion
tmp=$(mktemp -d)
trap 'rm -r "$tmp"' EXIT
mkdir -p "$out"
$film svg > "$out/heapray-logo.svg"
$film frames 720 60 "$tmp/film" &
$film frames 360 25 "$tmp/small" &
wait
ffmpeg -v error -y -f image2pipe -c:v png -framerate 60 -i "$tmp/film" -pix_fmt yuv420p -movflags +faststart "$out/heapray-logo.mp4"
ffmpeg -v error -y -f image2pipe -c:v png -framerate 25 -i "$tmp/small" \
    -vf "split[a][b];[a]palettegen=max_colors=64:stats_mode=full[p];[b][p]paletteuse=dither=none" -loop 0 "$out/heapray-logo.gif"
ls -l "$out"
