#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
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
# audio: 99 full packets plus a short one, one TS packet each, on PID 0x102
${CC:-cc} -Wall -Werror -pthread "$here/test-record-audio.c" -o test-audio
./test-audio
python3 - <<'PY'
d = open("audio/R0000001.TS", "rb").read()
assert len(d) % 188 == 0
got = b""
for i in range(0, len(d), 188):
    p = d[i:i + 188]
    assert p[0] == 0x47
    if ((p[1] & 0x1F) << 8 | p[2]) == 0x102:
        off = 4 + (1 + p[4] if p[3] & 0x20 else 0)
        assert p[off:off + 4] == b"\0\0\1\xbd"
        got += p[off + 14:]
assert got == b"\xaa" * (99 * 160 + 100), len(got)
PY
