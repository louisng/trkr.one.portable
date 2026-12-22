#!/bin/sh
# USB-MIDI packets from a controller -> MIDI messages.
#   test/host/run_usbmidi.sh
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="$(mktemp -d)"
g++ -std=c++17 -O1 -Wall -o "$WORK/usbmidi_test" "$HERE/usbmidi_test.cpp"
"$WORK/usbmidi_test"
