#ifndef LIBRARY_COMMON_H
#define LIBRARY_COMMON_H

#include <Arduino.h>
#include "../main/DisplayUI.h"

#define MAX_TRACKS_PER_ALBUM 30
#define MAX_ALBUMS_PER_ARTIST 20
#define MAX_ARTISTS 150

// 🚀 DYNAMIC DATA STRUCTURES: We store strings as lean heap pointers (char*)
// instead of massive static character arrays (char[64])
struct TrackEntry {
  char* filename;  // Dynamically allocated on boot
};

struct AlbumEntry {
  char* name;
  char* artworkFilename;
  TrackEntry tracks[MAX_TRACKS_PER_ALBUM];
  int trackCount;
};

struct ArtistEntry {
  char* name;
  AlbumEntry albums[MAX_ALBUMS_PER_ARTIST];
  int albumCount;
};

extern ArtistEntry* library;
extern int libraryArtistCount;

extern int selectedArtistIndex;
extern int selectedAlbumIndex;
extern int totalTracks;

// Bounded global path caches
extern char currentAlbumAbsolutePath[256];

// Active album play queue: points straight at the full-length filenames in the
// library index (no truncation). Entries may be NULL; use trackTitleAt() for display.
extern const char* trackQueue[MAX_TRACKS_PER_ALBUM];

// Master Function Pipeline Declarations
void initLibrarySystem();
void buildLibraryIndex();
void populateTrackQueue();
void cacheActiveAlbumArtwork(String path);
const char* trackTitleAt(int index);  // Never returns NULL

#endif
