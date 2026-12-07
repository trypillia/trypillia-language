#!/bin/sh
# Run from the unpacked desktop bundle.
set -eu
source_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
binary="$HOME/.local/bin/trypillia-drive"
install -D -m 755 "$source_dir/trypillia-drive" "$binary"
if command -v systemctl >/dev/null && systemctl --user show-environment >/dev/null 2>&1; then
    units="${XDG_CONFIG_HOME:-$HOME/.config}/systemd/user"
    mkdir -p "$units"
    cat > "$units/trypillia-drive.service" <<'UNIT'
[Unit]
Description=Mount Trypillia ESP32 over USB

[Service]
ExecStart="%h/.local/bin/trypillia-drive"
Restart=on-failure

[Install]
WantedBy=default.target
UNIT
    systemctl --user daemon-reload
    systemctl --user enable trypillia-drive.service
    systemctl --user restart trypillia-drive.service
else
    autostart="${XDG_CONFIG_HOME:-$HOME/.config}/autostart"
    mkdir -p "$autostart"
    cat > "$autostart/trypillia-drive.desktop" <<'DESKTOP'
[Desktop Entry]
Name=Trypillia Drive
Type=Application
Exec=sh -c "exec \\$HOME/.local/bin/trypillia-drive"
Terminal=false
DESKTOP
    nohup "$binary" </dev/null >/dev/null 2>&1 &
fi
