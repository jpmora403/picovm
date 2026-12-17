#!/usr/bin/env bash
# Attach the running Pico's USB serial to WSL (via usbipd-win) and open picocom.
# Exit picocom with Ctrl-A Ctrl-X.
set -euo pipefail
BAUD=${BAUD:-115200}
dev=$(bash "$(dirname "$0")/attach.sh")
echo "Opening $dev at $BAUD baud (exit: Ctrl-A Ctrl-X)"
exec picocom -b "$BAUD" --imap lfcrlf "$dev"
