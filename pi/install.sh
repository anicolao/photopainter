#!/bin/sh
# Install or update the frame client on the Pi: run from this directory as root.
#   scp -r pi pi@raspberrypi.local: && ssh pi@raspberrypi.local sudo sh pi/install.sh
set -e
cd "$(dirname "$0")"
install -d /opt/photopainter /var/lib/photopainter
chmod 700 /var/lib/photopainter
install -m 644 frame.py epd5in65f.py /opt/photopainter/
install -m 644 photopainter-frame.service /etc/systemd/system/
# the 2018 boot script drove the old 7.5" panel on the same pins
if [ -e /etc/rc2.d/S*frame.sh ] 2>/dev/null || ls /etc/rc*.d/*frame.sh >/dev/null 2>&1; then
    update-rc.d frame.sh remove || true
fi
systemctl daemon-reload
systemctl enable photopainter-frame.service
systemctl restart photopainter-frame.service
systemctl --no-pager status photopainter-frame.service | head -5
