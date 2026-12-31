# y623-mainline (fork)

**English** | [Español](README.es.md)

Mainline Linux and a small, blob-free userspace for the **Yi 2K Pro home
camera (model Y623, Allwinner V831, 64 MiB DRAM)**. It boots from the SD card,
leaving the camera's SPI flash untouched.

This is a fork of [k0tletki/y623-mainline](https://github.com/k0tletki/y623-mainline),
which did the hard part: the kernel port, the drivers, the RTSP and ONVIF
servers and the detector on the NPU. This fork turns it into an unattended
security camera that works behind a mobile router and is managed from Home
Assistant, without any cloud.

## What this fork adds

| Area | Original | This fork |
|---|---|---|
| Remote access | Local network | Optional **WireGuard** tunnel in the kernel. The camera dials out, so it works behind CGNAT (4G/5G) |
| Recording | None | **Circular recording** on the SD card with sound; the oldest files are deleted first. Continuous, or only while a person is there |
| Management | `camera.conf` and SSH | **HTTP API** (`y623d`) with a key: status, settings, recordings, restart |
| Home Assistant | Generic RTSP/ONVIF | API designed for a **dedicated integration** (see below) |
| Privacy | None | **Privacy mode**: no capture, encoder, microphone, detector, recording or IR light |
| Person alerts | One HTTP request | **Retried** for up to 5 minutes from a separate thread, so an outage does not lose the alert |
| Known phones | None | Tells whether up to 10 listed phones are on the camera's Wi-Fi, to **skip alerts** when someone from home arrives |
| Date and time | None | Burned into the main stream and the recordings |
| Lens correction | Set in `camera.conf` | Setting that can be changed while running; **off by default** to save RAM |
| Network | DHCP gives up | Endless DHCP retries, Wi-Fi and tunnel supervision, power save really off |
| Detector | People and cats | **People only** |

### WireGuard

One `wg0.conf` in wg-quick syntax. The name of the server is resolved again
when there is no handshake, so dynamic DNS works. See [docs/wireguard.md](docs/wireguard.md).

### Recording

MPEG-TS files on a dedicated second partition. It is off until you create the
`ENABLE.REC` marker, and the firmware never partitions or formats a card.
Recording goes on without a network. See [docs/recording.md](docs/recording.md).

### Management API

`y623d` listens on port 8623 only if a key is installed. It reports health,
memory, Wi-Fi, WireGuard, video, detector and card, and changes these settings
while running: privacy, detector, recording mode, microphone and gain, LED,
night mode, fps, quality, lens correction and detector thresholds. It is plain
HTTP: use it at home or through WireGuard and never forward the port.
See [docs/management-api.md](docs/management-api.md).

### Home Assistant

A custom integration built on this API provides the camera, sensors, switches,
modes (privacy, normal, surveillance, silent), person alerts with a picture,
known phones and the recordings in the media browser. It lives in a separate
repository that is **not public yet**. Meanwhile the API is documented, and the
RTSP stream works with the standard Home Assistant camera integrations.

### Known phones

The camera sends ARP requests and only counts a phone that answers, so stale
entries are never taken for somebody who is there. The router must let Wi-Fi
clients see each other. It avoids false alarms; it is not authentication,
because an address can be copied.

## Inherited from the original

- Linux 7.3.4 with drivers for the V831 clock/pin controllers, the GC3003
  sensor, the VIN/ISP capture pipeline, the H.264 encoder (cedrus-enc), the EISE
  lens-correction engine, the NPU and the audio codec. RTL8189FS Wi-Fi uses the
  external driver.
- **camrtsp**: RTSP server streaming 1920x1080 H.264 at 30 fps (`/main`) plus a
  640x360 sub-stream (`/sub`), with L16/G.711 microphone audio and hardware
  fisheye correction. It also handles auto exposure, white balance and
  day/night with the IR LEDs. Camera to decoded frame takes about 0.2 s.
- **onvifd**: ONVIF Profile S (discovery, media, imaging, PullPoint events).
- **persond**: person detection with YOLOv5n on the NPU. It runs at
  ~50 ms per frame on the sub-stream and reports through ONVIF events, HTTP
  hooks (e.g. homebridge-camera-ffmpeg motion URLs) and `/tmp/person.state`.
- **Userspace**: static musl binaries of busybox, wpa_supplicant (WPA2-PSK)
  and dropbear (key-only SSH).

No vendor binaries are used or shipped. The only data taken from the stock
firmware is the GC3003 colour matrices (see the notice in
`kernel/patches/0008-*`).

## Limits

- RAM is tight: about 11 MB available with lens correction off and 5-6 MB with
  it on.
- Event recording has no pre-roll: the file starts when the person is detected.
- Recordings are not encrypted, and neither are the keys on the SD card.
- Settings, privacy mode included, only survive a reboot on a card with
  recording enabled.
- The time zone of the burned-in clock is Spain (peninsula) by default.

## Layout

| Path | Contents | License |
|---|---|---|
| `kernel/` | patch series against linux-7.3.4 (+ Bootlin Cedrus overlay) | GPL-2.0 (DT: GPL-2.0+ OR MIT) |
| `u-boot/` | patch against OpenIPC U-Boot: SD boot, no autoboot delay | GPL-2.0+ |
| `userspace/` | camrtsp, onvifd, persond + NPU runtime, y623d, small tools | 0BSD, except files marked GPL-2.0 |
| `tools/` | host tests, Wi-Fi configuration helper | 0BSD |
| `ml/` | YOLOv5n -> NPU program compiler, int8 calibration data | 0BSD |
| `rootfs/` | init, scripts, `camera.conf` | 0BSD |
| `configs/` | busybox, wpa_supplicant, dropbear build configuration | 0BSD |
| `upstream.lock` | every third-party source, pinned by revision/hash | - |

Third-party code is fetched at build time and is not part of this repository;
see `upstream.lock` for each source and its license. Note when distributing
builds:

- persond includes NVIDIA's NVDLA firmware code (BSD-3-Clause; keep its notice).
- The YOLOv5n weights, and the `.nnp` program compiled from them, are
  AGPL-3.0 (Ultralytics).

## Building

    nix build                     # ./result: SD card files without secrets + U-Boot
    nix build .#kernel            # zImage, DTB, modules (incl. rtl8189fs), uAPI headers
    nix build .#userspace         # camrtsp onvifd persond busybox wpa_supplicant dropbear tools
    nix build .#model             # yolov5n.nnp
    nix run .#sd-image -- secrets/ sd.img            # full 64 MiB card image
    nix run .#sd-image -- --files secrets/ boot/     # only the FAT files, for an existing card
    nix develop                   # toolchains for working on the sources

Secrets never go into the repo or the Nix store: `sd-image` reads them from a
git-ignored directory and adds them to the initramfs outside the store.

- `wpa_supplicant.conf` (see `rootfs/etc/wpa_supplicant.conf.example`)
- `authorized_keys`
- `dropbear_ed25519_host_key` (generated on first use if missing)
- `wg0.conf` (optional WireGuard tunnel, see `docs/wireguard.md`)
- `y623d.token` (optional, turns the management API on, see `docs/management-api.md`)

The card image puts U-Boot at 8 KiB and one 32 MiB FAT16 partition at 1 MiB
holding zImage, initramfs.uImage, the DTB, 8189fs.ko and yolov5n.nnp. All
third-party sources are fetched by the hashes in `nix/sources.nix` and
`nix/files.nix` (the same pins as `upstream.lock`). `docs/building.md` has the
equivalent manual commands.

## Tests

On a computer with a C compiler, Python 3, curl and FFmpeg:

    sh tools/test-y623d.sh     # management API
    sh tools/test-record.sh    # recorder
    sh tools/test-hook.sh      # alert retries

## Status

Personal project, not upstream-quality code and not supported. Use it at your own
risk (see LICENSE).

Version 5.9.4 of the firmware runs on a real camera, but that image was put
together with other scripts: the Nix build has **not been tested** with the
additions of this fork.
