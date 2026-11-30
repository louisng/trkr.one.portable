#pragma once
// User settings, persisted to NVS flash.
#include <stdint.h>

struct Settings {
  bool bleMidi = true;
  bool usbMidi = true;
  bool speaker = true;     // play a simple preview tone on the built-in speaker
  uint8_t volume = 96;     // speaker volume 0-255
  uint8_t velocity = 100;
  uint8_t root = 0;        // key root pitch class, 0 = C
  uint8_t scale = 0;       // theory::SCALE index
  bool pianoScaleMode = false;  // false: chromatic piano; true: white keys = scale degrees
  int8_t octave = 4;       // piano octave (C4 = 60); chords play one octave lower
  uint8_t metronome = 1;   // 0 off, 1 while recording, 2 always
  bool quantize = true;    // snap live-recorded notes to steps
  uint8_t topMode = 0;     // top two rows: 0 drums+chords, 1 piano, 2 chord bank (fn+p)
  char lastSong[17] = "";  // song loaded at power-on
  bool clockOut = true;    // send MIDI clock + start/stop while playing
  bool lastSongOnSd = false;  // lastSong lives on the SD card
  // Bluetooth MIDI device we connect out to (Connect screen), reconnected
  // automatically while btAuto is on.
  char btAddr[18] = "";
  char btName[24] = "";
  uint8_t btAddrType = 0;
  bool btAuto = true;
  // trkr.one: WiFi and the account token. Kept here (the settings file) so
  // flashing a new version doesn't erase them.
  char wifiSsid[33] = "";
  char wifiPass[65] = "";
  char cloudToken[64] = "";
  char cloudEmail[64] = "";
  // Generated mode
  uint8_t genGenre = 0;    // genre for the next songs
  uint8_t genAlong = 1;    // play-along filter: 0 free, 1 chord tones, 2 snap to chord, 3 scale
  // New fields go at the end: older saved settings still load (the new
  // fields keep their defaults).
  // The live arpeggiator (fn+a, the Arp screen): play/Arp.h. Appended: older settings files load fine.
  uint8_t arpMode = 0, arpRate = 3, arpOctaves = 1, arpGate = 50, arpSwing = 50;
  bool arpHold = false;
  // The USB-C port: false = a USB MIDI device for a computer, true = read a USB MIDI controller
  // plugged into it (USB host). Takes effect at start-up.
  bool usbHost = false;
};

extern Settings settings;

void settingsLoad();
void settingsSave();  // only writes when something changed
