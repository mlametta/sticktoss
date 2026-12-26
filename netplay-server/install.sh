#!/bin/sh
# Installs or updates the sticktoss server on Debian or Ubuntu (a Proxmox container, for example).
# Run as root in the folder with sticktoss_server.py:   sh install.sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
[ "$(id -u)" = 0 ] || { echo "Please run this as root."; exit 1; }
command -v systemctl >/dev/null || { echo "This script needs a system with systemd (Debian, Ubuntu)."; exit 1; }
command -v python3 >/dev/null || { apt-get update && apt-get install -y python3; }
python3 -c 'import sys; sys.exit(sys.version_info < (3, 9))' || { echo "Python 3.9 or newer is needed."; exit 1; }

mkdir -p /opt/sticktoss-server
install -m 644 "$here/sticktoss_server.py" /opt/sticktoss-server/
install -m 644 "$here/sticktoss-server.service" /etc/systemd/system/

settings=/etc/sticktoss-server.env
if [ ! -f "$settings" ]; then   # an update keeps the settings
    password=$(python3 -c 'import secrets; print("-".join("".join(secrets.choice("abcdefghjkmnpqrstuvwxyz23456789") for _ in range(4)) for _ in range(3)))')
    umask 077
    printf 'STICKTOSS_PASSWORD=%s\nSTICKTOSS_PORT=42130\n' "$password" > "$settings"
fi
systemctl daemon-reload
systemctl enable sticktoss-server >/dev/null 2>&1
systemctl restart sticktoss-server
sleep 2
systemctl is-active --quiet sticktoss-server || { journalctl -u sticktoss-server -n 20 --no-pager; echo "It did not start, see above."; exit 1; }
echo
echo "The sticktoss server is running."
sed -n 's/^STICKTOSS_PASSWORD=/  Server password: /p; s/^STICKTOSS_PORT=/  Port (TCP and UDP): /p' "$settings"
echo "  Address inside your network: $(hostname -I 2>/dev/null | cut -d" " -f1)"
echo "Change the settings in $settings, then: systemctl restart sticktoss-server"
