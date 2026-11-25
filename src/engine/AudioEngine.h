#ifndef AUDIO_ENGINE_H
#define AUDIO_ENGINE_H

#include <Arduino.h>
#include <Audio.h>
#include <SD.h>
#include "../../src/ui/main/DisplayUI.h"
#include "../../src/ui/menu/LibraryCommon.h"

// Global Audio Configuration Footprints
#define PATH_BUFFER_SIZE 256
extern char currentArtistFolder[PATH_BUFFER_SIZE];
extern char currentAlbumFolder[PATH_BUFFER_SIZE];

// Master Transport Control States (owned by the engine, read by the UI)
//   playing: isMediaPlaying=true,  isMediaPaused=false
//   paused:  isMediaPlaying=false, isMediaPaused=true
//   stopped: isMediaPlaying=false, isMediaPaused=false
extern bool isMediaPlaying;
extern bool isMediaPaused;

// The track the listener is ACTUALLY hearing right now. Advanced sample-accurately
// by the audio interrupt as the stream crosses track boundaries. When stopped, this
// is the track that the PLAY button will start from.
extern volatile int activePlaybackTrackIndex;

// Raised by the audio interrupt when the audible track changes; serviced by loop().
extern volatile bool uiTrackWindowNeedsRefresh;

// Core Gateway Operational Directives
void initAudioSystem();
void engineLoadAlbum();               // Parse WAV headers for every entry in trackQueue
void enginePlayFromTrack(int index);  // Flush the ring buffer and start streaming at a track
void enginePause();
void engineResume();
void engineStop();
void updateAudioEngine();             // Call continuously from loop(): SD top-up + end-of-album

// Playback position helpers for the UI
uint32_t engineElapsedBytes();             // PCM bytes heard so far in the active track
uint32_t engineTrackDurationBytes(int i);  // PCM byte length of a track (0 if unplayable)

#endif
