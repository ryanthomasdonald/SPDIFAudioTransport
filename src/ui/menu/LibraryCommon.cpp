#include "LibraryCommon.h"
#include <SD.h>

// 🚀 THE HYBRID DOUBLE-POINTER ENGINE:
// Host our lean master lookup table root pointer inside the ultra-fast internal RAM block!
ArtistEntry* library = NULL;
int libraryArtistCount = 0;

int selectedArtistIndex = -1;
int selectedAlbumIndex = -1;

extern int totalTracks;

char currentAlbumAbsolutePath[256] = { 0 };
const char* trackQueue[MAX_TRACKS_PER_ALBUM] = { NULL };

const char* trackTitleAt(int index) {
  if (index < 0 || index >= totalTracks || trackQueue[index] == NULL) return "";
  return trackQueue[index];
}

void initLibrarySystem() {
  // Dynamically allocate our core artist array table pool into local internal RAM
  if (library == NULL) {
    library = (ArtistEntry*)malloc(sizeof(ArtistEntry) * MAX_ARTISTS);
    if (library == NULL) {
      Serial.println("❌ RAM ERROR: Unable to allocate the library index table!");
      return;
    }
    memset(library, 0, sizeof(ArtistEntry) * MAX_ARTISTS);
  }
}

// 🚀 RETAIN EXTERNAL STRING STORAGE: Keep the filename strings on the external chips
// so your internal heap capacity stays open and safe on the 512GB card!
char* allocateString(const char* src) {
  if (src == NULL) return NULL;
  char* dst = (char*)extmem_malloc(strlen(src) + 1);
  if (dst != NULL) {
    strcpy(dst, src);
  } else {
    Serial.println("❌ PSRAM ERROR: extmem_malloc out of bounds string memory space!");
  }
  return dst;
}

void buildLibraryIndex() {
  // 1. Physically construct the lean root table pointer layout inside internal memory
  initLibrarySystem();
  libraryArtistCount = 0;
  if (library == NULL) return;

  Serial.println("INDEXER: Commencing deep dynamic scan of 512GB SD storage...");

  File root = SD.open("/");
  if (!root) {
    Serial.println("INDEXER ERROR: Cannot access root directory.");
    return;
  }

  while (true) {
    File artistFolder = root.openNextFile();
    if (!artistFolder) break;  // Finished scanning root directory

    if (artistFolder.isDirectory()) {
      String folderName = String(artistFolder.name());
      String upperFolderName = folderName;
      upperFolderName.toUpperCase();

      // Robust case-insensitive check safely strips out hidden system directories
      if (upperFolderName == "SYSTEM VOLUME INFORMATION" || upperFolderName.startsWith(".")) {
        artistFolder.close();
        continue;
      }

      if (libraryArtistCount >= MAX_ARTISTS) {
        artistFolder.close();
        break;
      }

      ArtistEntry* currentArtist = &library[libraryArtistCount];
      currentArtist->name = allocateString(artistFolder.name());
      currentArtist->albumCount = 0;

      // Open the Artist's folder directory to look up Albums
      File artistDir = SD.open(("/" + String(currentArtist->name)).c_str());
      if (artistDir) {
        while (true) {
          File albumFolder = artistDir.openNextFile();
          if (!albumFolder) break;

          if (albumFolder.isDirectory()) {
            if (currentArtist->albumCount >= MAX_ALBUMS_PER_ARTIST) {
              albumFolder.close();
              break;
            }

            AlbumEntry* currentAlbum = &currentArtist->albums[currentArtist->albumCount];
            currentAlbum->name = allocateString(albumFolder.name());
            currentAlbum->trackCount = 0;
            currentAlbum->artworkFilename = allocateString("FOLDER.BMP");

            // Open the Album folder directory to extract audio files
            String fullAlbumPath = "/" + String(currentArtist->name) + "/" + String(currentAlbum->name);
            File albumDir = SD.open(fullAlbumPath.c_str());

            if (albumDir) {
              while (true) {
                File trackFile = albumDir.openNextFile();
                if (!trackFile) break;
                if (!trackFile.isDirectory()) {
                  String fname = String(trackFile.name());
                  String upperFName = fname;
                  upperFName.toUpperCase();
                  if (upperFName.endsWith(".WAV") && (fname[0] >= '0' && fname[0] <= '9')) {
                    if (currentAlbum->trackCount >= MAX_TRACKS_PER_ALBUM) {
                      trackFile.close();
                      break;
                    }
                    TrackEntry* currentTrack = &currentAlbum->tracks[currentAlbum->trackCount];
                    currentTrack->filename = allocateString(trackFile.name());
                    currentAlbum->trackCount++;
                  }
                }
                trackFile.close();
              }
              albumDir.close();
            }
            currentArtist->albumCount++;
          }
          albumFolder.close();
        }
        artistDir.close();
      }
      libraryArtistCount++;
    }
    artistFolder.close();
  }
  root.close();

  // =========================================================================
  // 🚀 ALPHABETICAL POINTER SORT ENGINES (A-Z)
  // =========================================================================
  Serial.println("INDEXER: Alphabetizing memory pointer maps for Artists...");
  for (int i = 0; i < libraryArtistCount - 1; i++) {
    for (int j = i + 1; j < libraryArtistCount; j++) {
      if (strcasecmp(library[i].name, library[j].name) > 0) {
        ArtistEntry temp = library[i];
        library[i] = library[j];
        library[j] = temp;
      }
    }
  }

  Serial.println("INDEXER: Alphabetizing memory pointer maps for Albums...");
  for (int a = 0; a < libraryArtistCount; a++) {
    for (int i = 0; i < library[a].albumCount - 1; i++) {
      for (int j = i + 1; j < library[a].albumCount; j++) {
        if (strcasecmp(library[a].albums[i].name, library[a].albums[j].name) > 0) {
          AlbumEntry tempAlbum = library[a].albums[i];
          library[a].albums[i] = library[a].albums[j];
          library[a].albums[j] = tempAlbum;
        }
      }
    }
  }

  Serial.println("INDEXER: Alphabetizing memory pointer maps for Tracks...");
  for (int a = 0; a < libraryArtistCount; a++) {
    for (int b = 0; b < library[a].albumCount; b++) {
      AlbumEntry* tgtAlbum = &library[a].albums[b];
      for (int i = 0; i < tgtAlbum->trackCount - 1; i++) {
        for (int j = i + 1; j < tgtAlbum->trackCount; j++) {
          if (strcasecmp(tgtAlbum->tracks[i].filename, tgtAlbum->tracks[j].filename) > 0) {
            TrackEntry tempTrack = tgtAlbum->tracks[i];
            tgtAlbum->tracks[i] = tgtAlbum->tracks[j];
            tgtAlbum->tracks[j] = tempTrack;
          }
        }
      }
    }
  }

  Serial.printf("INDEXER SUCCESS: Dynamic scan complete. Alphabetized %d Artists and all sub-tracks.\n", libraryArtistCount);
}

void populateTrackQueue() {
  if (selectedArtistIndex < 0 || selectedAlbumIndex < 0) {
    totalTracks = 0;
    return;
  }

  AlbumEntry* activeAlbum = &library[selectedArtistIndex].albums[selectedAlbumIndex];
  totalTracks = activeAlbum->trackCount;
  if (totalTracks > MAX_TRACKS_PER_ALBUM) totalTracks = MAX_TRACKS_PER_ALBUM;

  for (int i = 0; i < MAX_TRACKS_PER_ALBUM; i++) {
    trackQueue[i] = (i < totalTracks) ? activeAlbum->tracks[i].filename : NULL;
  }
}

void cacheActiveAlbumArtwork(String path) {
  activeArtworkLoaded = false;
  File bmpFile = SD.open(path.c_str());

  if (!bmpFile) {
    Serial.printf("ARTWORK DETOUR: Direct open failed for %s. Scanning folder case-insensitively...\n", path.c_str());
    int lastSlash = path.lastIndexOf('/');
    if (lastSlash != -1) {
      String dirPath = path.substring(0, lastSlash + 1);
      File dir = SD.open(dirPath.c_str());
      if (dir) {
        while (true) {
          File entry = dir.openNextFile();
          if (!entry) break;
          if (!entry.isDirectory()) {
            String testName = String(entry.name());
            String upperTest = testName;
            upperTest.toUpperCase();

            if (upperTest == "FOLDER.BMP" || upperTest.endsWith(".BMP")) {
              String realPath = dirPath + testName;
              entry.close();
              bmpFile = SD.open(realPath.c_str());
              break;
            }
          }
          entry.close();
        }
        dir.close();
      }
    }
  }

  if (!bmpFile) {
    Serial.printf("ARTWORK CRITICAL ERROR: Image asset not found at path: %s\n", path.c_str());
    return;
  }

  // Validate the BMP header before trusting it: must be a 200x200, 16-bit (RGB565) image.
  uint8_t header[30];
  if (bmpFile.read(header, sizeof(header)) != sizeof(header) || header[0] != 'B' || header[1] != 'M') {
    Serial.println("ARTWORK ERROR: File is not a valid BMP image.");
    bmpFile.close();
    return;
  }
  uint32_t dataOffset = (uint32_t)header[10] | ((uint32_t)header[11] << 8) | ((uint32_t)header[12] << 16) | ((uint32_t)header[13] << 24);
  int32_t bmpWidth = (int32_t)((uint32_t)header[18] | ((uint32_t)header[19] << 8) | ((uint32_t)header[20] << 16) | ((uint32_t)header[21] << 24));
  int32_t bmpHeight = (int32_t)((uint32_t)header[22] | ((uint32_t)header[23] << 8) | ((uint32_t)header[24] << 16) | ((uint32_t)header[25] << 24));
  uint16_t bitsPerPixel = (uint16_t)(header[28] | (header[29] << 8));
  bool topDown = bmpHeight < 0;
  if (topDown) bmpHeight = -bmpHeight;

  if (bmpWidth != 200 || bmpHeight != 200 || bitsPerPixel != 16) {
    Serial.printf("ARTWORK ERROR: Expected 200x200 16-bit BMP, got %ldx%ld %u-bit.\n", (long)bmpWidth, (long)bmpHeight, bitsPerPixel);
    bmpFile.close();
    return;
  }

  int contentRowWidthBytes = 200 * 2;
  int fileStrideBytes = 400;

  for (int y = 0; y < 200; y++) {
    int destRow = topDown ? y : (199 - y);  // BMPs are normally stored bottom-up
    if (!bmpFile.seek(dataOffset + ((uint32_t)y * fileStrideBytes)) || bmpFile.read((uint8_t*)&activeArtworkCache[destRow * 200], contentRowWidthBytes) != (size_t)contentRowWidthBytes) {
      Serial.println("ARTWORK ERROR: BMP pixel data is truncated.");
      bmpFile.close();
      return;
    }
  }

  bmpFile.close();
  activeArtworkLoaded = true;
  Serial.println("ARTWORK SUCCESS: Cache filled and oriented right-side up.");
}
