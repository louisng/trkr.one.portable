// USB-MIDI packets -> MIDI messages (what a controller sends over USB).
#include <stdio.h>
#include <vector>
#include "../../src/midi/UsbMidiParse.h"

static int failures = 0;
#define CHECK(c, m) do { if (!(c)) { printf("  FAIL %s\n", m); failures++; } } while (0)

int main() {
  const uint8_t buf[] = {
      0x09, 0x90, 60, 100,   // note on C4
      0x08, 0x80, 60, 0,     // note off
      0x09, 0x99, 36, 0,     // note on vel 0 on ch 10 -> note off
      0x0B, 0xB0, 1, 64,     // mod wheel
      0x0E, 0xE0, 0, 64,     // pitch bend centre
      0x0C, 0xC0, 5, 0,      // program change
      0x04, 0xF0, 0x47, 0x7F,  // sysex start: ignored
      0x0F, 0xF8, 0, 0,      // clock: ignored (not a channel message)
      0, 0, 0, 0,            // padding
      0x19, 0x91, 64, 90,    // cable 1, note on ch 2
  };
  std::vector<usbmidi::Msg> got;
  int n = usbmidi::parse(buf, sizeof(buf), [&](const usbmidi::Msg& m) { got.push_back(m); });
  CHECK(n == 7 && got.size() == 7, "7 channel messages");
  CHECK(got[0].status == 0x90 && got[0].d1 == 60 && got[0].d2 == 100, "note on");
  CHECK(got[1].status == 0x80 && got[1].d1 == 60, "note off");
  CHECK(got[2].status == 0x89 && got[2].d1 == 36, "velocity 0 is a note off");
  CHECK(got[3].status == 0xB0 && got[3].d1 == 1 && got[3].d2 == 64, "CC");
  CHECK(got[4].status == 0xE0 && got[4].d2 == 64, "pitch bend");
  CHECK(got[5].status == 0xC0 && got[5].d1 == 5, "program change");
  CHECK(got[6].status == 0x91 && got[6].d1 == 64, "another cable, channel 2");
  CHECK(usbmidi::parse(buf, 3, [](const usbmidi::Msg&) {}) == 0, "a short buffer is ignored");
  printf("%s\n", failures ? "FAILED" : "usb midi: all ok");
  return failures != 0;
}
