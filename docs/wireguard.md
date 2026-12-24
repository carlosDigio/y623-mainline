# WireGuard

Optional. With `secrets/wg0.conf` present the camera dials a WireGuard server
at boot, so its RTSP/ONVIF/SSH services are reachable through the tunnel even
when it sits behind CGNAT (e.g. an LTE router). Without that file nothing
changes.

1. Create a key pair for the camera and add its public key as a peer on the
   server, with `AllowedIPs = <camera tunnel IP>/32`.
2. Copy `rootfs/etc/wg0.conf.example` to `secrets/wg0.conf` and fill it in.
3. Build the card with `nix run .#sd-image` as usual.

The stream is then `rtsp://<camera tunnel IP>/main` (or `/sub`).

Notes:

- wg-quick syntax, but only one `[Peer]`, IPv4 only, no default route, and
  `DNS`/`PostUp`-style options are ignored.
- The home LAN and the LAN the camera is on must use different subnets.
- `wg-up` resolves the endpoint again whenever there has been no handshake for
  3 minutes, so a dynamic-DNS name is fine.
- The camera has no battery-backed clock. A server that already knows the
  camera may reject its handshakes until ntpd has set the time.
- Default MTU is 1280, safe on LTE.
- The private key is stored unencrypted on the SD card. Give the camera's peer
  access only to what it needs on the server side.
- Log: `/tmp/wg.log`; status: `wg show` over SSH.
