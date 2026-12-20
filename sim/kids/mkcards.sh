#!/bin/sh
# mkcards.sh -- a simulator image with test cards for kids mode.
#
#   sim/kids/mkcards.sh OUT_DIR
#
# Writes OUT_DIR/cards/ (the folder tree, with GILB.TXT set to kids=on) and OUT_DIR/internal.img
# (sim/mkimage.sh). Each card is a
# folder in KAARTEN/ with short sine-tone MP3s and, from sim/kids/covers/<name>.png, its
# cover112.rgb and cover56.rgb (tools/make_covers.py). The card "Geen cover" has none on purpose.
# Track counts cover the card screen's cases: a few dots, many dots, and more than 12 (the bar).
# Needs ffmpeg (with libmp3lame), mtools and dosfstools.
set -eu

[ $# -eq 1 ] || { echo "usage: $0 OUT_DIR" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
out=$(mkdir -p "$1" && cd "$1" && pwd)
cards="$out/cards/KAARTEN"

rm -rf "$out/cards"
mkdir -p "$cards"

# name:tracks:base frequency (Hz)
for spec in zon:3:330 boot:8:392 kat:6:440 ster:14:494 maan:4:262 muziek:5:523 "geen cover:3:294"; do
    name=${spec%%:*}
    rest=${spec#*:}
    count=${rest%%:*}
    freq=${rest#*:}
    dir="$cards/$name"
    mkdir -p "$dir"
    i=1
    while [ "$i" -le "$count" ]; do
        nr=$(printf '%02d' "$i")
        # each track a little higher, 8 seconds, tagged so the library shows something sensible
        ffmpeg -v error -nostdin -f lavfi -i "sine=frequency=$((freq + i * 20)):duration=8" \
            -c:a libmp3lame -b:a 96k -metadata title="$name $nr" -metadata album="$name" \
            -metadata track="$i" "$dir/$nr.mp3"
        i=$((i + 1))
    done
    [ -f "$here/covers/$name.png" ] && cp "$here/covers/$name.png" "$dir/cover.png"
done

# Start in kids mode. Settings go in before the image is made: editing a FAT image with mtools while a
# simulator has it open corrupts it.
printf 'kids=on\n' > "$out/cards/GILB.TXT"

python3 "$repo/tools/make_covers.py" "$out/cards" --force
sh "$repo/sim/mkimage.sh" "$out/cards" "$out/internal.img"
