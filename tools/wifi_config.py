"""Prepare one WPA2 network for the minimal ARM supplicant."""
import hashlib
import re
import sys
from pathlib import Path


def wifi_config(data):
    fields = {}
    for line in data.splitlines():
        line = line.strip()
        if not line or line.startswith(b"#") or line in (b"network={", b"}"):
            continue
        key, sep, value = line.partition(b"=")
        key = key.strip()
        if key == b"ctrl_interface":
            continue
        if not sep or key in fields or key not in (b"ssid", b"psk", b"key_mgmt", b"proto", b"pairwise"):
            raise SystemExit("Expected a single WPA2 network using the supplied template.")
        fields[key] = value.strip()
    name = fields.get(b"ssid", b"")
    if not re.fullmatch(b'"[^"]{1,32}"', name):
        raise SystemExit("Expected a quoted SSID (1-32 bytes).")
    password = fields.get(b"psk", b"")
    if re.fullmatch(b'".{8,63}"', password):
        password = hashlib.pbkdf2_hmac("sha1", password[1:-1], name[1:-1], 4096, 32).hex().encode()
    elif not re.fullmatch(b"[0-9a-fA-F]{64}", password):
        raise SystemExit("Expected a quoted WPA2 passphrase (8-63 bytes) or a 64-digit hex PSK.")
    return (b"network={\nssid=" + name + b"\npsk=" + password +
            b"\nkey_mgmt=WPA-PSK\nproto=RSN\npairwise=CCMP\n}\n")


if __name__ == "__main__":
    sys.stdout.buffer.write(wifi_config(Path(sys.argv[1]).read_bytes()))
