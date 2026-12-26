#!/bin/sh
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
${CC:-cc} -Wall -Werror -pthread "$(dirname "$0")/test-record.c" -o "$tmp/test"
${CC:-cc} -Wall -Werror -pthread "$(dirname "$0")/test-record-pause.c" -o "$tmp/test-pause"
cd "$tmp"
./test-pause
mkdir test-clips
touch test-clips/OTHER.TS test-clips/R9999999.TS.bak
ffmpeg -loglevel error -f lavfi -i testsrc2=size=320x180:rate=30 -t 5 -c:v libx264 -preset ultrafast -x264-params aud=1:keyint=30:scenecut=0 -f h264 - | ./test
for file in test-clips/R*.TS; do
    count=$(ffprobe -loglevel error -count_frames -select_streams v:0 -show_entries stream=nb_read_frames -of csv=p=0 "$file" | head -1)
    echo "$file: $count frames"
    case "$file" in
        *3.TS) test "$count" = 30 ;;
        *) test "$count" = 60 ;;
    esac
    ffmpeg -xerror -loglevel error -i "$file" -f null -
done
