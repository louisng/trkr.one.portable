#pragma once
// USB host: read a USB-MIDI controller (keyboard / pads) plugged into the Cardputer's USB-C port,
// directly or through a powered USB hub. Used when the port is set to "controller" (Setup), instead
// of being a USB MIDI device for a computer. The two can't run at once: it is chosen at start-up.
#include <stdint.h>

#include "UsbMidiParse.h"

namespace usbhost {

bool begin();                 // install the host stack; false if it couldn't
bool running();
bool connected();             // a MIDI device is open
const char* deviceName();     // its product name ("" if none)
// Next message from the controller, if any (call from the app loop).
bool read(usbmidi::Msg* out);

}  // namespace usbhost
