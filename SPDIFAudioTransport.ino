#include <SPI.h>
#include <SD.h>
#include <Wire.h>
#include "src/engine/AudioEngine.h"
#include "src/ui/main/DisplayUI.h"
#include "src/ui/menu/LibraryCommon.h"

#define FT6336U_ADDR 0x38

uint32_t lastTouchCheckTime = 0;
uint32_t lastUICheckTime = 0;

void setup() {
  delay(1200);
  Serial.begin(115200);

  // Retry a few times: a card can need a moment (or a re-handshake) after a warm reset
  bool sdReady = false;
  for (int attempt = 1; attempt <= 5 && !sdReady; attempt++) {
    sdReady = SD.begin(BUILTIN_SDCARD);
    if (!sdReady) {
      Serial.printf("SD DIAG: begin() attempt %d failed. sdErrorCode=0x%02X sdErrorData=0x%02X\n",
                    attempt, (unsigned)SD.sdfs.sdErrorCode(), (unsigned)SD.sdfs.sdErrorData());
      delay(250);
    }
  }

  if (!sdReady) {
    Serial.println("CRITICAL: Built-in 512GB SD Card hardware initialization failed!");
    initDisplaySystem();
    tft.fillScreen(COLOR_RAMS_BG);
    tft.setCursor(20, 150);
    tft.setTextColor(COLOR_RAMS_ORANGE);
    tft.print("SD CARD ERROR");
    while (1) { delay(100); }
  }
  Serial.println("SYSTEM: 512GB SD Card hardware initialized successfully.");

  initDisplaySystem();
  initAudioSystem();

  drawBootLoadingScreen();

  Serial.println("SYSTEM: Polling touch controller availability...");
  bool touchReady = false;
  uint32_t touchTimeoutStart = millis();

  while (!touchReady && (millis() - touchTimeoutStart < 2000)) {
    Wire.beginTransmission(FT6336U_ADDR);
    if (Wire.endTransmission(true) == 0) {
      touchReady = true;
      Serial.println("SYSTEM: Touch panel acknowledged I2C bus cleanly.");
    }
    delay(20);
  }

  buildLibraryIndex();

  tft.fillScreen(COLOR_RAMS_BG);
  refreshDisplayHardwareState();

  currentUIState = STATE_MENU;
  currentMenuLevel = LEVEL_ARTISTS;
  menuScrollOffset = 0;

  extern int browseArtistIndex;
  extern int browseAlbumIndex;
  browseArtistIndex = 0;
  browseAlbumIndex = 0;

  drawMenuScreen();

  lastTouchCheckTime = millis();
  lastUICheckTime = millis();
}

void loop() {
  // 🚀 TIER 1: KEEP THE RING BUFFER TOPPED UP FROM THE SD CARD
  // (Samples are delivered to S/PDIF by the audio interrupt, so nothing below
  // can starve the output, no matter how long a screen redraw takes.)
  updateAudioEngine();

  // 🚀 THE INSULATION SHIELD: If a track handoff just happened in the background,
  // paint the new 6-line text rows here outside of the audio interrupt!
  if (uiTrackWindowNeedsRefresh && currentUIState == STATE_PLAYER) {
    uiTrackWindowNeedsRefresh = false;  // Clear the flag instantly

    int playingIndex = activePlaybackTrackIndex;
    resetProgressTrackers();
    updateTrackWindow(playingIndex + 1, trackTitleAt(playingIndex));
  }

  // TIER 2: NON-BLOCKING TRANSPORT CONTROLS TIME-SLICE
  uint32_t currentMillis = millis();
  if (currentMillis - lastTouchCheckTime >= 15) {
    lastTouchCheckTime = currentMillis;
    processTouchControls();
  }

  // TIER 3: NON-BLOCKING DISPLAY GRAPHICS TIME-SLICE
  if ((isMediaPlaying || isMediaPaused) && currentUIState == STATE_PLAYER) {
    if (currentMillis - lastUICheckTime >= 250) {
      lastUICheckTime = currentMillis;
      handleLiveTimeAndProgressBar();
    }
  }
}
