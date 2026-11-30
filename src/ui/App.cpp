#include <M5Cardputer.h>
#include <string.h>

#include "../app/Settings.h"
#include "../audio/Synth.h"
#include "../input/KeyInput.h"
#include "../input/KeyLayout.h"
#include "../midi/BleMidi.h"
#include "../midi/MidiOut.h"
#include "../midi/UsbHostMidi.h"
#include "../net/Cloud.h"
#include "../play/GenMode.h"
#include "../music/Theory.h"
#include "../play/Arp.h"
#include "../play/LivePlayer.h"
#include "../seq/Engine.h"
#include "Screen.h"
#include "Ui.h"

namespace ui {

static M5Canvas canvas;  // parentless; pushed to the display explicitly
static Screen* current = nullptr;
static bool dirty = true;
static uint32_t lastDraw = 0;
static uint32_t lastSave = 0;

static char toastMsg[40] = "";
static uint32_t toastUntil = 0;

// Hold ` (menu key): overlay with screen jumps + transport toggles.
// Tap ` alone: cycle Step -> Tracker -> Live.
// Hold fn + key: quick toggles (speaker, upper piano, Bluetooth, USB).
static bool menuHeld = false;
static bool menuUsed = false;
static uint32_t menuSince = 0;
static constexpr uint32_t MENU_SHOW_DELAY_MS = 180;
static uint64_t swallowed = 0;  // keys pressed inside the menu: ignore their release

static bool fnHeld = false;

// Held arrow / f / l keys repeat after a short pause.
static int8_t repeatKey = -1;
static uint8_t repeatAction = 0;
static uint32_t repeatAt = 0;
static constexpr uint32_t REPEAT_DELAY_MS = 350, REPEAT_RATE_MS = 60;

static bool repeatable(uint8_t a) {
  return a == layout::ACT_UP || a == layout::ACT_DOWN || a == layout::ACT_LEFT ||
         a == layout::ACT_RIGHT || a == layout::ACT_SHORTER || a == layout::ACT_LONGER;
}
static Screen* lastMain = nullptr;  // Step / Tracker / Live: where a tap of ` returns to
static int lastPlayStep = -2;

static midi::LinkState lastBle, lastUsb;
static bool adv = false;

// Shortcut keys, looked up by key cap so they follow the layout table.
static int8_t idxDigit[10];
static int8_t idxB = -1, idxU = -1, idxM = -1, idxP = -1, idxS = -1, idxT = -1, idxX = -1, idxC = -1, idxW = -1, idxG = -1, idxJ = -1, idxA = -1, idxE = -1;
// Play only (fn+j): the musical keys play but nothing goes into the song (no step entry, no recording).
static bool playOnly = false;

static int8_t findCap(const char* cap) {
  for (uint8_t r = 0; r < layout::ROWS; r++)
    for (uint8_t c = 0; c < layout::COLS; c++)
      if (strcmp(layout::keyCapLabel(r, c), cap) == 0) return r * layout::COLS + c;
  return -1;
}

void markDirty() { dirty = true; }
static uint32_t restartAt = 0;
void restartSoon() { restartAt = millis() + 1200; }
bool isAdv() { return adv; }

void toast(const char* msg) {
  strncpy(toastMsg, msg, sizeof(toastMsg) - 1);
  toastMsg[sizeof(toastMsg) - 1] = 0;
  toastUntil = millis() + 1500;
  dirty = true;
}

static void switchTo(Screen* s) {
  if (s == current) return;
  if (s == liveScreen() || s == stepScreen() || s == trackerScreen()) lastMain = s;
  if (current) current->onLeave();
  if (!s->musicKeys()) player::releaseAll();
  current = s;
  current->onEnter();
  settingsSave();
  dirty = true;
}

void goTo(Screen* s) { switchTo(s); }

void applyBtAuto() {
  if (settings.bleMidi && settings.btAuto && settings.btAddr[0]) {
    blemidi::Found f{};
    strncpy(f.name, settings.btName, sizeof(f.name) - 1);
    strncpy(f.addr, settings.btAddr, sizeof(f.addr) - 1);
    f.addrType = settings.btAddrType;
    blemidi::setAutoReconnect(&f);
  } else {
    blemidi::setAutoReconnect(nullptr);
  }
}

static void toggleBle() {
  if (midi::bleBusy()) {
    toast("Bluetooth is switching...");
    return;
  }
  settings.bleMidi = !settings.bleMidi;
  midi::setBleEnabled(settings.bleMidi);  // off unloads the stack (frees RAM); on loads it, if there is room
  applyBtAuto();
  toast(settings.bleMidi ? "Bluetooth MIDI on..." : "Bluetooth MIDI off (RAM freed)");
}

// Notices connections made / lost / failed on the Connect screen (or by
// auto-reconnect), remembers the device, and says what happened.
static void watchRemote() {
  static blemidi::RemoteState last = blemidi::RemoteState::Idle;
  static bool wasConnected = false;
  const blemidi::RemoteState st = blemidi::remoteState();
  const bool conn = blemidi::remoteConnected();
  char msg[48];
  if (conn && !wasConnected) {
    blemidi::Found d = blemidi::connectedDevice();
    if (strcmp(settings.btAddr, d.addr) != 0 || strcmp(settings.btName, d.name) != 0) {
      strncpy(settings.btAddr, d.addr, sizeof(settings.btAddr) - 1);
      strncpy(settings.btName, d.name, sizeof(settings.btName) - 1);
      settings.btAddrType = d.addrType;
      settingsSave();
      applyBtAuto();
    }
    snprintf(msg, sizeof(msg), "Connected to %s", d.name);
    toast(msg);
  } else if (!conn && wasConnected && st != blemidi::RemoteState::Connecting &&
             !blemidi::droppedByUser()) {
    snprintf(msg, sizeof(msg), "Lost %s", blemidi::remoteName());
    toast(msg);
  } else if (st == blemidi::RemoteState::Failed && last != blemidi::RemoteState::Failed) {
    toast(blemidi::lastError());
  }
  if (conn != wasConnected || st != last) markDirty();
  wasConnected = conn;
  last = st;
}
static void toggleUsb() {
  if (settings.usbHost) { toast("USB port reads a controller (Setup > USB port)"); return; }
  settings.usbMidi = !settings.usbMidi;
  midi::setUsbEnabled(settings.usbMidi);
  toast(settings.usbMidi ? "USB MIDI on" : "USB MIDI off");
}
static void toggleSpeaker() {
  if (cloud::busy()) {
    toast("Wait for the cloud job to finish");
    return;
  }
  const bool want = !settings.speaker;
  if (!synth::setEnabled(want)) {  // off releases the speaker driver (frees RAM); on needs room to restart it
    toast("Not enough RAM to turn sound on");
    return;
  }
  settings.speaker = want;
  toast(want ? "Sound on" : "Sound off (RAM freed)");
}

// fn+e: put the arp on the step at the cursor (Step / Tracker): its held notes and settings.
static void placeArpHere() {
  if (settings.arpMode >= arp::STEP_MODES) { toast("Chord mode stays live: pick another mode"); return; }
  uint8_t pool[16];
  seq::Lock l;
  const uint8_t n = player::arpPool(pool);
  const uint8_t code = arp::encode(settings.arpMode, settings.arpRate, settings.arpOctaves);
  if (!current->placeArp(pool, n, code)) toast("Open Step or Tracker to put the arp on a step");
}

static void toggleArp() {
  seq::Lock l;
  player::setArp(!player::arpEnabled());
  toast(player::arpEnabled() ? "Arp on: hold keys (menu+a: settings)" : "Arp off");
}

static void togglePlayOnly() {
  playOnly = !playOnly;
  player::releaseAll();
  toast(playOnly ? "Play only: keys don't write" : "Entering notes again");
}

static void toggleUpperPiano() {
  player::releaseAll();  // the keys are about to change meaning
  settings.topMode = (settings.topMode + 1) % layout::TOP_MODES;
  layout::setTopMode(settings.topMode);
  if (settings.topMode == layout::TOP_BANK) player::bankReset();
  toast(settings.topMode == layout::TOP_PIANO  ? "Top rows: piano (upper octave)"
        : settings.topMode == layout::TOP_BANK ? "Top rows: chord bank (root, then type)"
                                               : "Top rows: drums + chords");
}

// Quick save: to the open song's name, or ask for a name if it has none.
static void saveSong() {
  if (!seq::currentSongName()[0]) {
    songsStartSaveAs();
    switchTo(songsScreen());
    return;
  }
  bool ok = seq::songSave();
  if (ok) {
    strncpy(settings.lastSong, seq::currentSongName(), sizeof(settings.lastSong) - 1);
    settings.lastSong[sizeof(settings.lastSong) - 1] = 0;
    settings.lastSongOnSd = seq::currentSongStorage() == seq::Storage::Sd;
    settingsSave();  // remember it right away, not on the next periodic save
  }
  char msg[40];
  snprintf(msg, sizeof(msg), ok ? "Saved %s" : "Save failed", seq::currentSongName());
  toast(msg);
}

static void handleMenuKey(uint8_t idx) {
  if (idx == idxDigit[0]) switchTo(liveScreen());
  else if (idx == idxDigit[1]) switchTo(stepScreen());
  else if (idx == idxDigit[2]) switchTo(trackerScreen());
  else if (idx == idxDigit[3]) switchTo(scenesScreen());
  else if (idx == idxDigit[4]) switchTo(arrangeScreen());
  else if (idx == idxDigit[5]) switchTo(songsScreen());
  else if (idx == idxDigit[6]) switchTo(setupScreen());
  else if (idx == idxDigit[7]) switchTo(keyTestScreen());
  else if (idx == idxDigit[8]) switchTo(synthScreen());
  else if (idx == idxDigit[9]) switchTo(drumMidiScreen());
  else if (idx == idxC) switchTo(connectScreen());
  else if (idx == idxW) switchTo(cloudScreen());
  else if (idx == idxG) switchTo(genScreen());
  else if (idx == idxB) toggleBle();
  else if (idx == idxU) toggleUsb();
  else if (idx == idxM) toggleSpeaker();
  else if (idx == idxP) toggleUpperPiano();
  else if (idx == idxJ) togglePlayOnly();
  else if (idx == idxA) switchTo(arpScreen());
  else if (idx == idxS) saveSong();
}

// Mute / unmute a track (what the sequencer plays on it).
// fn + x: the selected track. fn + 1-8: track 1-8 (1 is the drum track by default).
static void toggleTrackMute(uint8_t t) {
  if (t >= seq::TRACKS) return;
  seq::Track& tr = seq::song.tracks[t];
  tr.mute = !tr.mute;
  if (tr.mute) seq::releaseTrack(t);  // cut anything it's still sounding
  char msg[32];
  snprintf(msg, sizeof(msg), "Track %d %s %s", t + 1, tr.name, tr.mute ? "muted" : "unmuted");
  toast(msg);
}

static void changeTempo(int d) {
  int b = seq::song.bpm + d;
  seq::song.bpm = (uint16_t)(b < seq::BPM_MIN ? seq::BPM_MIN : b > seq::BPM_MAX ? seq::BPM_MAX : b);
  char msg[20];
  snprintf(msg, sizeof(msg), "Tempo %d", seq::song.bpm);
  toast(msg);
}

static void handleFnKey(uint8_t idx) {
  const layout::KeyDef& def = layout::keyAt(idx);
  if (def.role == layout::Role::Action) {
    switch (def.value) {
      case layout::ACT_LEFT: changeTempo(-1); return;
      case layout::ACT_RIGHT: changeTempo(+1); return;
      case layout::ACT_UP: changeTempo(+10); return;
      case layout::ACT_DOWN: changeTempo(-10); return;
      default: break;
    }
  }
  for (uint8_t t = 0; t < seq::TRACKS; t++) {
    if (idx == idxDigit[t]) {  // number row keys 1-8
      toggleTrackMute(t);
      return;
    }
  }
  if (idx == idxT) {
    uint8_t n = seq::tapTempo();
    char msg[24];
    if (n < 2) snprintf(msg, sizeof(msg), "Tap tempo: keep tapping");
    else snprintf(msg, sizeof(msg), "Tempo %d (tap)", seq::song.bpm);
    toast(msg);
    return;
  }
  if (idx == idxM) toggleSpeaker();
  else if (idx == idxP) toggleUpperPiano();
  else if (idx == idxJ) togglePlayOnly();
  else if (idx == idxA) toggleArp();
  else if (idx == idxE) placeArpHere();
  else if (idx == idxB) toggleBle();
  else if (idx == idxU) toggleUsb();
  else if (idx == idxS) saveSong();
  else if (idx == idxX) toggleTrackMute(seq::selectedTrack());
}

// space / enter work on every screen that plays music.
static bool handleTransport(uint8_t action) {
  if (action == layout::ACT_PLAY) {
    if (seq::playing()) seq::stop();
    else seq::play();
    return true;
  }
  if (action == layout::ACT_ENTER) {
    seq::setRecordArmed(!seq::recordArmed());
    toast(seq::recordArmed() ? "Record armed" : "Record off");
    return true;
  }
  return false;
}

static void handleEvent(const keys::Event& e) {
  dirty = true;
  current->onRawKey(e.index, e.pressed);
  const layout::KeyDef& def = layout::keyAt(e.index);
  const uint64_t bit = 1ULL << e.index;
  const bool isAction = def.role == layout::Role::Action;
  if (!e.pressed && e.index == repeatKey) repeatKey = -1;

  if (isAction && def.value == layout::ACT_MENU) {
    if (e.pressed) {
      menuHeld = true;
      menuUsed = false;
      menuSince = millis();
    } else {
      if (menuHeld && !menuUsed)
        switchTo(current == stepScreen()      ? trackerScreen()
                 : current == trackerScreen() ? liveScreen()
                 : current == liveScreen()    ? stepScreen()
                                              : (lastMain ? lastMain : stepScreen()));
      menuHeld = false;
    }
    return;
  }
  if (isAction && def.value == layout::ACT_FN) {
    fnHeld = e.pressed;
    return;
  }
  if ((menuHeld || fnHeld) && e.pressed) {
    menuUsed = true;
    swallowed |= bit;
    if (menuHeld) handleMenuKey(e.index);
    else handleFnKey(e.index);
    return;
  }
  if (!e.pressed && (swallowed & bit)) {
    swallowed &= ~bit;
    return;
  }

  if (current->consumeKey(e.index, e.pressed)) return;

  // del with the arp on lets go of the held notes (it doesn't clear the step under the cursor)
  if (e.pressed && isAction && def.value == layout::ACT_DELETE && player::arpEnabled()) {
    seq::Lock l;
    player::arpClear();
    toast("Arp: held notes cleared");
    return;
  }

  if (e.pressed && isAction && def.value == layout::ACT_PLAY && current->spaceIsPlay()) {
    handleTransport(def.value);
    return;
  }
  if (current->musicKeys()) {
    if (e.pressed && isAction && handleTransport(def.value)) return;
    player::Played played;
    if (player::onKey(e.index, e.pressed, &played)) {
      if (played.valid && !playOnly) {
        if (seq::recording()) {
          if (played.pressed)
            seq::recordPress(e.index, played.track, played.notes, played.count, settings.velocity);
          else
            seq::recordRelease(e.index);
        } else {
          current->onPlayed(e.index, played);
        }
      }
      return;
    }
  }
  if (e.pressed && isAction) {
    current->onAction(def.value);
    if (repeatable(def.value)) {
      repeatKey = (int8_t)e.index;
      repeatAction = def.value;
      repeatAt = millis() + REPEAT_DELAY_MS;
    }
  }
}

// ── Drawing ──────────────────────────────────────────────────────────────────
static void drawPill(int x, const char* label, midi::LinkState st) {
  uint16_t bg = st == midi::LinkState::Connected ? col::OK
                : st == midi::LinkState::Waiting  ? col::ACCENT
                                                  : col::FAINT;
  uint16_t fg = st == midi::LinkState::Off ? col::DIM : TFT_BLACK;
  canvas.fillRoundRect(x, 2, 24, 10, 3, bg);
  canvas.setTextColor(fg);
  canvas.setTextDatum(middle_center);
  canvas.drawString(label, x + 12, 7);
}

static void drawStatusBar() {
  canvas.fillRect(0, 0, W, STATUS_H, col::BAR);
  canvas.setFont(&fonts::Font0);
  canvas.setTextColor(col::TEXT);
  canvas.setTextDatum(middle_left);
  canvas.drawString(current->title(), 3, 7);

  // Transport: green triangle = playing, red dot = record armed (filled while recording).
  int tx = 3 + canvas.textWidth(current->title()) + 6;
  if (seq::playing()) canvas.fillTriangle(tx, 3, tx, 11, tx + 7, 7, col::OK);
  else canvas.fillRect(tx, 4, 7, 7, col::FAINT);
  tx += 11;
  if (seq::recordArmed()) {
    if (seq::recording()) canvas.fillCircle(tx + 3, 7, 4, 0xF800);
    else canvas.drawCircle(tx + 3, 7, 4, 0xF800);
  }
  if (seq::song.songMode) {  // song mode: "S" + the arrangement row playing
    char sp[8];
    int pos = seq::songPosition();
    if (pos >= 0) snprintf(sp, sizeof(sp), "S%02d", pos + 1);
    else snprintf(sp, sizeof(sp), "S");
    canvas.setTextColor(col::OK);
    canvas.setTextDatum(middle_left);
    canvas.drawString(sp, tx + 11, 7);
  }

  if (playOnly || player::arpEnabled()) {   // keys only play (JAM), or feed the arp (ARP)
    canvas.setTextColor(col::CHORD);
    canvas.setTextDatum(middle_left);
    canvas.drawString(player::arpEnabled() ? "ARP" : "JAM", tx + (seq::song.songMode ? 36 : 11), 7);
  }

  int x = W - 3 - 24;
  drawPill(x, "SPK", settings.speaker ? midi::LinkState::Connected : midi::LinkState::Off);
  x -= 27;
  if (settings.usbHost)   // the port reads a controller: CTL lights up when one is plugged in
    drawPill(x, "CTL", usbhost::connected() ? midi::LinkState::Connected : midi::LinkState::Waiting);
  else
    drawPill(x, "USB", midi::usbState());
  x -= 27;
  drawPill(x, "BLE", midi::bleState());

  char info[16];
  snprintf(info, sizeof(info), "%d O%d", seq::song.bpm, settings.octave);
  canvas.setTextColor(col::DIM);
  canvas.setTextDatum(middle_right);
  canvas.drawString(info, x - 5, 7);
}

static void drawMenu() {
  const int x = 10, y = 18, w = W - 20, h = 114;
  canvas.fillRoundRect(x, y, w, h, 6, col::BAR);
  canvas.drawRoundRect(x, y, w, h, 6, col::ACCENT);
  canvas.setFont(&fonts::Font0);
  canvas.setTextDatum(top_left);
  canvas.setTextColor(col::ACCENT);
  canvas.drawString("MENU  (hold `, press a key)", x + 8, y + 6);

  // Screens, 3 per row.
  static const char* const SCREENS[10] = {"1 Live",  "2 Step",  "3 Tracker", "4 Scenes", "5 Arrange",
                                          "6 Songs", "7 Setup", "8 Keys",    "9 Synth",  "0 Drum MIDI"};
  canvas.setTextColor(col::TEXT);
  for (int i = 0; i < 9; i++) canvas.drawString(SCREENS[i], x + 8 + (i % 3) * 68, y + 19 + (i / 3) * 10);
  canvas.drawString(SCREENS[9], x + 8, y + 49);  // fourth row
  canvas.drawString("w Cloud", x + 8 + 68, y + 49);
  canvas.drawString("c Connect BT", x + 8 + 2 * 68, y + 49);

  char buf[40];
  snprintf(buf, sizeof(buf), "s Save %.9s", seq::currentSongName()[0] ? seq::currentSongName() : "as...");
  canvas.drawString(buf, x + 8, y + 61);
  canvas.drawString("g Generate", x + 110, y + 61);
  snprintf(buf, sizeof(buf), "b BLE: %s", settings.bleMidi ? "ON" : "off");
  canvas.drawString(buf, x + 8, y + 72);
  if (settings.usbHost) snprintf(buf, sizeof(buf), "u USB: controller");
  else snprintf(buf, sizeof(buf), "u USB: %s", settings.usbMidi ? "ON" : "off");
  canvas.drawString(buf, x + 110, y + 72);
  snprintf(buf, sizeof(buf), "m Sound: %s", settings.speaker ? "ON" : "off");
  canvas.drawString(buf, x + 8, y + 82);
  snprintf(buf, sizeof(buf), "p Top: %s", settings.topMode == 1 ? "piano" : settings.topMode == 2 ? "chord bank" : "drum+chd");
  canvas.drawString(buf, x + 110, y + 82);
  snprintf(buf, sizeof(buf), "j Play only: %s", playOnly ? "ON" : "off");
  canvas.drawString(buf, x + 8, y + 94);
  snprintf(buf, sizeof(buf), "a Arp: %s", player::arpEnabled() ? "ON" : "set");
  canvas.drawString(buf, x + 110, y + 94);
  canvas.setTextColor(col::DIM);
  canvas.drawString("fn+j/a toggle  1-8 mute  t tempo", x + 8, y + 103);
}

static void drawToast() {
  canvas.setFont(&fonts::Font0);
  int tw = canvas.textWidth(toastMsg) + 16;
  int x = (W - tw) / 2, y = H - 22;
  canvas.fillRoundRect(x, y, tw, 16, 4, col::ACCENT);
  canvas.setTextColor(TFT_BLACK);
  canvas.setTextDatum(middle_center);
  canvas.drawString(toastMsg, W / 2, y + 8);
}

static bool menuDrawn = false;
static bool menuVisible() { return menuHeld && millis() - menuSince >= MENU_SHOW_DELAY_MS; }

// ── a plugged-in controller (USB host) ──
// Each held controller note gets a slot so recording can time it like a held key.
static uint8_t extSlot[16];
static bool extUsed[16];
static void handleExternal(const usbmidi::Msg& m) {
  player::Played played;
  player::externalMessage(m.status, m.d1, m.d2, &played);
  if (!played.valid || playOnly || !current->musicKeys()) return;
  const uint8_t note = played.notes[0];
  int slot = -1;
  for (int i = 0; i < 16; i++)
    if (extUsed[i] && extSlot[i] == note) slot = i;
  if (played.pressed && slot < 0)
    for (int i = 0; i < 16; i++)
      if (!extUsed[i]) { slot = i; extUsed[i] = true; extSlot[i] = note; break; }
  if (slot < 0) return;
  const uint8_t key = (uint8_t)(layout::KEY_COUNT + slot);
  if (seq::recording()) {
    if (played.pressed) seq::recordPress(key, played.track, played.notes, played.count, m.d2 ? m.d2 : settings.velocity);
    else seq::recordRelease(key);
  } else {
    current->onPlayed(key, played);
  }
  if (!played.pressed) extUsed[slot] = false;
}

// What was just played, for a moment, on every screen (the Live screen shows it big already).
static constexpr uint32_t PLAYED_MS = 1500;
static bool playedShown = false;
static void drawPlayed() {
  const uint32_t at = player::lastPlayedAt();
  playedShown = at && millis() - at < PLAYED_MS && current != liveScreen() && player::lastPlayed()[0];
  if (!playedShown) return;
  canvas.setFont(&fonts::Font0);
  const char* t = player::lastPlayed();
  const int tw = canvas.textWidth(t) + 10;
  const int x = W - tw - 2, y = STATUS_H + 2;
  canvas.fillRoundRect(x, y, tw, 13, 3, col::BAR);
  canvas.drawRoundRect(x, y, tw, 13, 3, col::HELD);
  canvas.setTextColor(col::HELD);
  canvas.setTextDatum(middle_center);
  canvas.drawString(t, x + tw / 2, y + 7);
}

static void render() {
  {
    seq::Lock l;  // the screens read the song while drawing
    canvas.fillScreen(col::BG);
    current->draw(canvas);
    drawStatusBar();
    drawPlayed();
  }
  menuDrawn = menuVisible();
  if (menuDrawn) drawMenu();
  if (millis() < toastUntil) drawToast();
  canvas.pushSprite(&M5Cardputer.Display, 0, 0);  // slow SPI transfer: outside the lock
}

// ── RAM for the cloud ────────────────────────────────────────────────────────
// WiFi plus the secure connection need ~100 KB. While a cloud job runs the
// speaker driver is released and the screen buffer drops to 8-bit colour
// (32 KB instead of 64 KB); the job itself unloads Bluetooth. All of it comes
// back afterwards, Bluetooth last.
static bool lowColor = false;
static bool jobMode = false;

static uint32_t colorRetryAt = 0;  // after a failed return to full colour, wait before trying again

static void setLowColor(bool on) {
  if (on == lowColor) return;
  canvas.deleteSprite();
  canvas.setColorDepth(on ? 8 : 16);
  if (!canvas.createSprite(W, H)) {
    // No room for full colour: stay in 8-bit rather than have no screen at all.
    canvas.setColorDepth(8);
    canvas.createSprite(W, H);
    on = true;
    colorRetryAt = millis() + 3000;
  }
  lowColor = on;
  dirty = true;
}

// Generated mode builds the next song while one plays: that needs the RAM the
// 16-bit screen buffer holds, so the screen runs in 8-bit colour meanwhile.
// Generated mode builds the next song while one plays, which needs RAM: the screen
// runs in 8-bit colour meanwhile. What else to switch off is up to you: fn+m turns the
// sound off (releasing the speaker driver), fn+b Bluetooth MIDI (unloading it).
static void genColorTick() {
  if (jobMode) return;  // a cloud job decides the colour depth
  const bool want = genmode::running();
  if (want != lowColor && (int32_t)(millis() - colorRetryAt) >= 0) setLowColor(want);
}

static void cloudMemoryTick() {
  if (cloud::needsMemory() && !jobMode) {
    jobMode = true;
    if (genmode::running()) genmode::stop();  // its song building needs the same memory
    synth::pause();
    setLowColor(true);
    cloud::memoryReady();  // the job's worker is created only now
  } else if (jobMode && cloud::finishing()) {
    setLowColor(false);
    if (settings.speaker) synth::resume();  // (if the sound is off it stays released)
    jobMode = false;
    settingsSave();  // a new login / WiFi should survive a power-off right away
    cloud::restored();
  }
}

void begin() {
  adv = M5.getBoard() == m5::board_t::board_M5CardputerADV;
  canvas.setColorDepth(16);
  canvas.createSprite(W, H);
  for (uint8_t i = 0; i < 9; i++) {
    char cap[2] = {(char)('1' + i), 0};
    idxDigit[i] = findCap(cap);
  }
  idxDigit[9] = findCap("0");
  idxB = findCap("b");
  idxU = findCap("u");
  idxM = findCap("m");
  idxP = findCap("p");
  idxS = findCap("s");
  idxT = findCap("t");
  idxX = findCap("x");
  idxC = findCap("c");
  idxW = findCap("w");
  idxG = findCap("g");
  idxJ = findCap("j");
  idxA = findCap("a");
  idxE = findCap("e");
  applyBtAuto();  // reconnect the remembered Bluetooth device
  layout::setTopMode(settings.topMode);
  lastBle = midi::bleState();
  lastUsb = midi::usbState();
  current = stepScreen();
  lastMain = current;
  current->onEnter();
  dirty = true;
}

void tick() {
  keys::Event ev[16];
  uint8_t n = keys::poll(ev, 16);
  if (n) {
    seq::Lock l;
    for (uint8_t i = 0; i < n; i++) handleEvent(ev[i]);
  }

  if (restartAt && (int32_t)(millis() - restartAt) >= 0) {
    { seq::Lock l; player::releaseAll(); midi::allNotesOff(); }
    settingsSave();
    ESP.restart();
  }
  if (usbhost::running()) {   // notes from a plugged-in controller
    usbmidi::Msg m;
    for (int i = 0; i < 32 && usbhost::read(&m); i++) {
      seq::Lock l;
      handleExternal(m);
      dirty = true;
    }
  }
  uint32_t now = millis();
  {
    seq::Lock l;
    player::previewTick();   // end a note heard after an edit
  }
  if (const char* e = midi::bleTakeError()) {  // Bluetooth couldn't be loaded (not enough RAM)
    settings.bleMidi = false;
    toast(e);
  }
  cloudMemoryTick();
  genColorTick();
  genmode::tick();
  watchRemote();
  midi::LinkState b = midi::bleState(), u = midi::usbState();
  if (b != lastBle || u != lastUsb) {
    if (b == midi::LinkState::Connected && lastBle != b) toast("Bluetooth MIDI connected");
    if (u == midi::LinkState::Connected && lastUsb != u) toast("USB MIDI connected");
    lastBle = b;
    lastUsb = u;
    dirty = true;
  }
  if (repeatKey >= 0 && (int32_t)(now - repeatAt) >= 0) {
    if (keys::isDown((uint8_t)repeatKey) && !menuHeld && !fnHeld) {
      seq::Lock l;
      current->onAction(repeatAction);
      dirty = true;
      repeatAt = now + REPEAT_RATE_MS;
    } else {
      repeatKey = -1;
    }
  }
  static uint32_t lastAnim = 0;
  if (current->animating() && now - lastAnim > 200) {
    lastAnim = now;
    dirty = true;
  }

  // Follow the playhead.
  int ps = seq::trackStep(seq::selectedTrack());
  if (ps != lastPlayStep) {
    lastPlayStep = ps;
    dirty = true;
  }
  // Menu overlay appears after a short delay; toast disappears on its own.
  if (menuVisible() != menuDrawn) dirty = true;
  if (playedShown && now - player::lastPlayedAt() >= PLAYED_MS) dirty = true;   // take the played note away
  if (!playedShown && player::lastPlayedAt() && now - player::lastPlayedAt() < PLAYED_MS && current != liveScreen()) dirty = true;
  if (toastUntil && now >= toastUntil) {
    toastUntil = 0;
    dirty = true;
  }

  // Redraw only when something changed, capped at ~30 fps, so drawing never
  // delays note handling more than it has to.
  if (dirty && now - lastDraw >= 33) {
    dirty = false;
    lastDraw = now;
    render();
  }

  if (now - lastSave >= 5000) {
    lastSave = now;
    settingsSave();
  }
}

}  // namespace ui
