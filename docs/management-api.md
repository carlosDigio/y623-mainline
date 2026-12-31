# Management API (y623d)

`y623d` lets Home Assistant read the camera state and change its settings. It
listens on TCP 8623 (LAN and WireGuard), speaks plain HTTP and requires
`Authorization: Bearer <token>`; the token (32+ characters) is read from
`/etc/y623d.token`, and without it the API stays off. The card builder copies
it from `secrets/y623d.token` (create it with `openssl rand -hex 32`). Keep the
token out of this repository. There is no TLS: use it on the home network or inside
WireGuard only, and never forward the port.

| Request | Result |
|---|---|
| `GET /api/status` | health, network, WireGuard, video, detector, SD card |
| `GET /api/config`, `POST /api/config` | runtime settings (form encoded) |
| `GET /api/phones` | known phones and seconds since each was heard (-1: never) |
| `GET /api/recordings?offset=0&limit=50` | segments, newest first |
| `GET /api/recordings/R0000001.TS` | download one segment |
| `POST /api/video/restart`, `POST /api/reboot` | restart the streamer or the camera |

## Settings

| Key | Values (default) |
|---|---|
| `privacy` | 0/1 (0): no capture, encoder, microphone, detector, recording or IR |
| `surveillance` | 0/1 (1): person detector; off stops NPU inference |
| `notify` | 0/1 (1): stored for the client; the camera still reports events |
| `recording`, `mic`, `led` | 0/1 (1); `mic=0` sends silence |
| `mic_gain` | 0..31 (codec default) |
| `lens_correction` | 0/1 (0): hardware fisheye correction; uses about 6 MB more RAM and restarts video |
| `night` | `auto`, `day`, `night` |
| `rec_mode` | `continuous`, `event` (only while a person is detected) |
| `segment_s` | 60..900 (300) |
| `fps` | 5..30 (30) |
| `quality` | `high`, `medium`, `low` (encoder QP 30/34/38; restarts video) |
| `threshold`, `interval_ms`, `frames_on`, `hold_s` | 20..95 (45), 250..2000 (250), 1..10 (2), 1..120 (10) |
| `hook` | empty, or an `http://` URL fetched with `state=1` / `state=0` |
| `phones` | empty, or up to 10 MAC or IPv4 addresses, comma separated |

Settings persist on the recording partition (`Y623-SETTINGS.TXT`), only when
the card is armed with `ENABLE.REC`. Without it they last until the next
reboot, so privacy mode is **not** restored after a power cut.

## Known phones

The camera tells whether the phones in `phones` are on its own Wi-Fi; the
client decides what to do with that (Home Assistant skips the alert). A phone
counts as heard when an ARP frame from it arrives, so entries that linger in
the neighbour table are never taken for a phone that is there. `GET
/api/phones` returns at once and keeps looking for 10 s: poll it while waiting.

- A MAC is better than an IP. On iOS set the private Wi-Fi address of that
  network to *Fixed*.
- Only the /24 around the camera is searched, and the router must let Wi-Fi
  clients see each other (no client isolation).
- Addresses can be copied: this avoids false alarms, it is not authentication.

## Limits

- Event recording has no pre-roll: a clip starts when the person is detected.
- Below 30 fps the GOP stays at 60 frames, so segments may split later.
- Snapshots are taken by the client from the RTSP stream.
- Downloads are limited to one at a time.

Host test: `sh tools/test-y623d.sh`.
