# Optional local recording

Recording keeps both RTSP encoders running. The detector consumes the
second VIN channel **before** H.264 compression. Do not use `-S 0` with persond:
it disables that channel as well. Clients need not subscribe to either stream
for the recorder to work.

## Storage contract

Keep the existing boot partition and bootloader intact. Back up the card
before partitioning it. Use a dedicated FAT32 second primary partition on
the same MBR card, visible as /dev/mmcblk0p2. The firmware never partitions
or formats devices. Do not treat an existing data volume as scratch space.
To opt in, create a plain text file ENABLE.REC on the second partition
containing exactly `Y623-CIRCULAR-V1` with an optional LF ending. Remove the
marker while powered down to disable recording at next boot.

Only the dedicated /Y623 directory is managed. Names R0000001.TS through
R9999999.TS are reserved for the recorder. Do not store other files matching
that pattern there. When free space falls below 256 MiB the recorder deletes
the lowest numbered old segment first. File numbers, not wall time, determine
order so an unsynchronised clock cannot reorder captures. Back up wanted
clips before they rotate. Video is not encrypted at rest.

The main encoder supplies Annex B H.264 to an MPEG-TS writer. The microphone
is recorded too, as 8 kHz mono G.711 A-law in a private stream (PID 0x102) that
ordinary players ignore. Live RTSP audio is unchanged. Segments roll at the next
keyframe after `segment_s` (300 seconds by default) or 1 GiB; interrupted segments may be shorter. Periodic fsync
limits but does not eliminate FAT damage on power loss. Use an orderly
poweroff before removing the card. The boot LED alone does not indicate
that the recording volume is safe to remove.

The writer runs separately from the RTSP event loop. Its frame allocation
budget is 640 KiB, excluding runtime, stack and filesystem cache. On overflow
the recorder skips to a new IDR rather than blocking the live stream.
Storage errors trigger a retry on a keyframe after 30 seconds.

## Acceptance checks on the actual board

1. Boot locally without the marker first. Verify SSH, both RTSP paths and the
   person detector. Keep a known-good boot image on the host for rollback.
2. Check the partition map before any card changes. With the marker enabled,
   verify /record is mounted, two successive files grow and rotate, and the
   first completed clip plays independently. Confirm recording without Wi-Fi.
3. Mobile profile: supply a private wg0.conf and a hotspot subnet different
   from the home LAN. Include the server tunnel address as a /32 in AllowedIPs
   if it source-translates LAN clients. Test a hotspot outage, DHCP renewal,
   endpoint changes and a reboot. Retry on the board if DNS or time is slow.
4. Run `sh /bin/soak 24` in a detached shell on the camera. Inspect
   /tmp/soak.log before reboot. Verify uptime, free memory, WG error counts,
   clip progress, client teardown and detector operation. No video subscription
   is required. Repeat under motion and while viewing the main stream.

Run `tools/test-record.sh` on a development host with a C compiler, FFmpeg,
libx264 and ffprobe. This checks media rotation and a simulated low-space
condition in a temporary folder, not real flash performance.
