#!/usr/bin/env bash
# Attach the running Pico's USB serial to WSL (via usbipd-win) and open picocom.
# Exit picocom with Ctrl-A Ctrl-X.
set -euo pipefail
BAUD=${BAUD:-115200}

# A Pico running SDK firmware (any 2e8a device except the BOOTSEL bootloaders 0003/000f)
line=$(usbipd.exe list 2>/dev/null | tr -d '\r' | grep -i ' 2e8a:' | grep -viE '2e8a:(0003|000f)' | head -1 || true)
if [ -z "$line" ]; then
    echo "No running Pico found. Is it unplugged or still in BOOTSEL mode? (make flash)" >&2
    exit 1
fi
busid=${line%% *}

case "$line" in
    *Attached*) ;;
    *)
        if [[ "$line" == *"Not shared"* ]]; then
            echo "Sharing Pico ($busid) with WSL, a one-time step. Approve the Windows admin prompt..."
            powershell.exe -NoProfile -Command \
                "Start-Process usbipd -ArgumentList 'bind','--busid','$busid' -Verb RunAs -Wait -WindowStyle Hidden"
        fi
        usbipd.exe attach --wsl --busid "$busid"
        ;;
esac

dev=""
for _ in $(seq 40); do
    dev=$(ls /dev/serial/by-id/*Raspberry_Pi* 2>/dev/null | head -1 || true)
    [ -z "$dev" ] && dev=$(ls /dev/ttyACM* 2>/dev/null | head -1 || true)
    [ -n "$dev" ] && break
    sleep 0.25
done
if [ -z "$dev" ]; then
    echo "Pico attached but no /dev/ttyACM* appeared." >&2
    exit 1
fi

echo "Opening $dev at $BAUD baud (exit: Ctrl-A Ctrl-X)"
exec picocom -b "$BAUD" --imap lfcrlf "$dev"
