#!/bin/sh
# Host test for the management API: runs y623d against a fake camera tree.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
pid=
trap '[ -z "$pid" ] || kill $pid 2>/dev/null; rm -rf "$tmp"' EXIT
${CC:-cc} -Wall -Wno-format-truncation -o "$tmp/y623d" "$here/../userspace/tools/y623d.c"
r=$tmp/root
mkdir -p $r/sys/class/net/wlan0 $r/tmp $r/etc $r/bin $r/dev $r/proc/net $r/proc/100 $r/proc/101 $r/record/Y623
token=0123456789abcdef0123456789abcdef
echo $token > $r/etc/y623d.token
echo 98:03:cf:00:00:01 > $r/sys/class/net/wlan0/address
echo camrtsp > $r/proc/100/comm
echo persond > $r/proc/101/comm
echo "1000.0 900.0" > $r/proc/uptime
printf 'MemTotal: 52000 kB\nMemAvailable: 9000 kB\n' > $r/proc/meminfo
echo "cpu  10 0 10 80 0 0 0 0" > $r/proc/stat
printf 'h\nh\n wlan0: 0000   60.  -55.  -256 0 0 0 0 0 0\n' > $r/proc/net/wireless
printf '#!/bin/sh\nprintf "priv\\tpub\\t51820\\toff\\npeer\\t(none)\\t1.2.3.4:5\\t10.13.13.1/32\\t%%s\\t111\\t222\\t25\\n" $(date +%%s)\n' > $r/bin/wg
chmod +x $r/bin/wg
touch $r/dev/mmcblk0p2 $r/record/Y623/R0000001.TS $r/record/Y623/OTHER.TS
printf 'segment-two' > $r/record/Y623/R0000002.TS
printf 'clients=1\nfps=29.9\nnight=0\nrec_active=1\nrec_errors=0\nrec_segment=2\nmic_gain=20\n' > $r/tmp/camrtsp.status
printf 'person=1\nperson_last=1234\n' > $r/tmp/person.state

port=18623
Y623_ROOT=$r Y623_PORT=$port "$tmp/y623d" & pid=$!
sleep 1
req() { curl -s -H "Authorization: Bearer $token" "$@"; }
base=http://127.0.0.1:$port/api
fail() { echo "FAIL: $*"; exit 1; }
json() { python3 -c 'import json,sys; d=json.load(sys.stdin); assert eval(sys.argv[1]), d' "$1" || fail "$1"; }

[ "$(curl -s -o /dev/null -w '%{http_code}' $base/status)" = 401 ] || fail "no token accepted"
[ "$(curl -s -o /dev/null -w '%{http_code}' -H 'Authorization: Bearer 0123' $base/status)" = 401 ] || fail "short token accepted"
req $base/status | json 'd["health"]=="ok" and d["sd"]["segments"]==2 and d["sd"]["latest"]=="R0000002.TS" and d["wg"]["rx"]==111 and d["wg"]["tx"]==222 and d["wifi_dbm"]==-55 and d["person"]==1 and d["fps"]==29.9 and d["mac"]=="98:03:cf:00:00:01"'
req $base/status | json 'd["mic_gain"]==20 and d["config"]["mic_gain"]==-1'
grep -qx gain=-1 $r/tmp/y623/ctl || fail "default gain"
req -d mic_gain=25 $base/config | json 'd["mic_gain"]==25'
grep -qx gain=25 $r/tmp/y623/ctl || fail "mic gain"
[ "$(req -o /dev/null -w '%{http_code}' -d mic_gain=32 $base/config)" = 400 ] || fail "gain range"
req $base/recordings | json 'd["total"]==2 and d["items"][0]["name"]=="R0000002.TS" and d["items"][0]["active"]==1'
req "$base/recordings?offset=1&limit=1" | json 'len(d["items"])==1 and d["items"][0]["name"]=="R0000001.TS"'
[ "$(req $base/recordings/R0000002.TS)" = segment-two ] || fail download
for bad in OTHER.TS ../../etc/y623d.token R0000009.TS; do
    [ "$(req --path-as-is -o /dev/null -w '%{http_code}' $base/recordings/$bad)" = 404 ] || fail "served $bad"
done

req -d 'recording=0&threshold=60&night=night&fps=15&rec_mode=event&segment_s=120' $base/config |
    json 'd["recording"]==0 and d["threshold"]==60 and d["night"]=="night"'
grep -qx record=0 $r/tmp/y623/ctl && grep -qx event=1 $r/tmp/y623/ctl && grep -qx fps=15 $r/tmp/y623/ctl &&
    grep -qx segment=120 $r/tmp/y623/ctl || fail "ctl file"
grep -qx mode=night $r/tmp/camrtsp.ctl || fail "night mode"
grep -qx threshold=60 $r/tmp/y623/persond.ctl || fail "persond threshold"
req -d 'quality=low' $base/config >/dev/null
grep -qx -- '-q 38' $r/tmp/y623/camrtsp.args || fail "quality"
req $base/config | json 'd["lens_correction"]==0'
req -d 'lens_correction=1' $base/config >/dev/null
grep -qx -- '-q 38 -L f1100,0.95' $r/tmp/y623/camrtsp.args || fail "lens correction on"
req -d 'lens_correction=0' $base/config >/dev/null
grep -qx -- '-q 38' $r/tmp/y623/camrtsp.args || fail "lens correction off"
req -d 'lens_correction=1' $base/config >/dev/null

# one bad value rejects the whole request
for bad in 'threshold=5' 'mic=0&fps=999' 'night=noon' 'hook=http://a/"b' 'hook=ftp://x' 'shell=reboot' 'quality=hig'; do
    [ "$(req -o /dev/null -w '%{http_code}' -d "$bad" $base/config)" = 400 ] || fail "accepted $bad"
done
req $base/config | json 'd["mic"]==1 and d["threshold"]==60 and d["hook"]==""'

req --data-urlencode 'hook=http://192.168.1.2:8123/api/webhook/abc' $base/config >/dev/null
grep -qx 'on_url=http://192.168.1.2:8123/api/webhook/abc?state=1' $r/tmp/y623/persond.ctl || fail hook

# known phones: by MAC (any address) or by IP
req $base/status | json 'd["phones"]==[] and d["config"]["phones"]==""'
req --data-urlencode 'phones=A2:11:22:33:44:55,192.168.0.30' $base/config >/dev/null
req $base/phones | json '[p["age"] for p in d["phones"]]==[-1,-1]'
printf '192.168.0.21 a2:11:22:33:44:55\n192.168.0.31 a2:00:00:00:00:01\n' > $r/tmp/arp.test
req $base/phones >/dev/null; sleep 2
req $base/phones | json 'd["phones"][0]["ip"]=="192.168.0.21" and 0<=d["phones"][0]["age"]<=2 and d["phones"][1]["age"]==-1'
: > $r/tmp/arp.test; sleep 3
req $base/status | json 'd["phones"][0]["age"]>=2'
for bad in 'phones=a2:11:22:33:44' 'phones=1.2.3.4,' 'phones=,1.2.3.4' 'phones=1.2.3.400' 'phones="' \
    'phones=01:11:22:33:44:55' 'phones=1.1.1.1,1.1.1.2,1.1.1.3,1.1.1.4,1.1.1.5,1.1.1.6,1.1.1.7,1.1.1.8,1.1.1.9,1.1.2.1,1.1.2.2'; do
    [ "$(req -o /dev/null -w '%{http_code}' -d "$bad" $base/config)" = 400 ] || fail "accepted $bad"
done

req -d privacy=1 $base/config >/dev/null
[ -f $r/tmp/y623/privacy ] && grep -qx enabled=0 $r/tmp/y623/persond.ctl || fail "privacy on"
rm $r/proc/100/comm
req $base/status | json 'd["health"]=="privacy" and d["problems"]==[] and d["person"]==0'
req -d privacy=0 $base/config >/dev/null
[ ! -f $r/tmp/y623/privacy ] && grep -qx enabled=1 $r/tmp/y623/persond.ctl || fail "privacy off"
req $base/status | json 'd["health"]=="error" and "video_down" in d["problems"]'

# settings survive a restart
kill $pid; wait $pid 2>/dev/null || true
Y623_ROOT=$r Y623_PORT=$port "$tmp/y623d" & pid=$!
sleep 1
req $base/config | json 'd["threshold"]==60 and d["rec_mode"]=="event" and d["quality"]=="low" and d["lens_correction"]==1 and d["phones"]=="A2:11:22:33:44:55,192.168.0.30"'
echo "OK: y623d"
