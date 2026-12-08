#!/bin/sh
set -eu
cd "$(dirname "$0")"
[ "$(uname -s)" = FreeBSD ] || { echo "FreeBSD required"; exit 1; }
[ "$(id -u)" -eq 0 ] || { echo "Run as root"; exit 1; }
make
if [ -x /usr/local/etc/rc.d/pi_display ]; then
    service pi_display onestop || true
fi
install -d /usr/local/sbin /usr/local/etc/rc.d /usr/local/src/pi-display
install -m 755 pi-display /usr/local/sbin/pi-display
install -m 755 pi_display /usr/local/etc/rc.d/pi_display
install -m 644 pi_display.c pi_alarms.h oled_fonts.h Makefile convert_font.awk spleen-8x16.bdf README.md LICENSE LICENSE.spleen /usr/local/src/pi-display/
sysrc pi_display_enable=YES
if [ -c /dev/iic0 ]; then
    service pi_display start
    sleep 2
    service pi_display status
else
    echo "I2C device absent: follow README hardware setup and reboot."
fi
