#pragma once
// USB-MIDI event packets (4 bytes each: cable/code index, then up to 3 MIDI bytes) -> plain MIDI
// messages. Separate from the USB host code so it can be tested on a PC.
#include <stdint.h>

namespace usbmidi {

struct Msg {
  uint8_t status, d1, d2;   // d1 / d2 unused for 2-byte messages
};

// How many MIDI bytes a code index number carries for channel / common messages (0: none we use).
inline uint8_t lengthOf(uint8_t cin) {
  switch (cin & 0x0F) {
    case 0x8: case 0x9: case 0xA: case 0xB: case 0xE: return 3;   // note off/on, poly AT, CC, bend
    case 0xC: case 0xD: return 2;                                  // program, channel AT
    case 0xF: return 1;                                            // single byte (realtime)
    default: return 0;                                             // sysex and the rest: ignored
  }
}

// Parse a buffer of packets; calls emit(msg) for each channel message. Returns how many.
template <typename F>
int parse(const uint8_t* buf, int len, F emit) {
  int n = 0;
  for (int i = 0; i + 4 <= len; i += 4) {
    const uint8_t* p = buf + i;
    if (!(p[0] | p[1] | p[2] | p[3])) continue;   // padding
    const uint8_t l = lengthOf(p[0]);
    if (l < 2 || !(p[1] & 0x80) || p[1] >= 0xF0) continue;   // only channel messages
    Msg m{p[1], (uint8_t)(p[2] & 0x7F), (uint8_t)(l == 3 ? (p[3] & 0x7F) : 0)};
    // a note on with velocity 0 is a note off
    if ((m.status & 0xF0) == 0x90 && m.d2 == 0) m.status = (uint8_t)(0x80 | (m.status & 0x0F));
    emit(m);
    n++;
  }
  return n;
}

}  // namespace usbmidi
