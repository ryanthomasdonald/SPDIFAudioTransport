#include "AudioEngine.h"
#include "../../src/ui/main/DisplayUI.h"
#include "../../src/ui/menu/LibraryCommon.h"
#include <SD.h>

// =============================================================================
// 🚀 ARCHITECTURE OVERVIEW
// -----------------------------------------------------------------------------
// The engine behaves like the anti-skip memory of a portable CD player:
//
//   SD card --(loop(), 16KB slices)--> 8MB PSRAM ring buffer --(audio ISR)--> S/PDIF
//
// * PRODUCER (loop context): reads raw PCM from the SD card into the ring buffer,
//   concatenating consecutive tracks back-to-back with no gaps, and keeps the ring
//   topped up whenever there is room.
// * CONSUMER (audio interrupt): AudioRingSource::update() is called by the Teensy
//   Audio Library every 128 samples (~2.9ms), driven by the S/PDIF hardware clock.
//   It pulls exactly one 512-byte stereo block out of the ring and hands it to the
//   S/PDIF output. Because this runs in an interrupt, long screen redraws in loop()
//   can no longer starve the output (that was the menu-navigation dropout).
//
// The two sides only share two free-running byte counters (ringWriteCount and
// ringReadCount). Each counter is written by exactly one side, so no locking is
// needed. The ring size is a power of two, so the counters wrap cleanly.
// =============================================================================

// CD audio format constants
#define BYTES_PER_FRAME 4  // 16-bit stereo
#define BYTES_PER_SECOND 176400
#define BLOCK_BYTES (AUDIO_BLOCK_SAMPLES * BYTES_PER_FRAME)  // 512

// 8MB circular buffer in external PSRAM (~47.5 seconds of audio)
#define RING_SIZE_BYTES (8UL * 1024UL * 1024UL)
#define RING_MASK (RING_SIZE_BYTES - 1)
#define REFILL_SLICE_BYTES 16384     // Max SD read per loop() pass
#define PRIME_BYTES (1024UL * 1024UL)  // ~6s buffered before audio starts; rest fills in background

EXTMEM uint8_t circularAudioBuffer[RING_SIZE_BYTES] __attribute__((aligned(32)));

// Standard paths retain their boundary tracking definitions
char currentArtistFolder[PATH_BUFFER_SIZE] = "";
char currentAlbumFolder[PATH_BUFFER_SIZE] = "";

int totalTracks = 0;
bool isMediaPlaying = false;
bool isMediaPaused = false;

volatile int activePlaybackTrackIndex = 0;
volatile bool uiTrackWindowNeedsRefresh = false;

// -----------------------------------------------------------------------------
// Shared producer/consumer state
// -----------------------------------------------------------------------------
enum TransportState : uint8_t {
  TRANSPORT_STOPPED,
  TRANSPORT_PLAYING,
  TRANSPORT_PAUSED,
  TRANSPORT_FINISHED  // Set by the ISR once the final sample has been sent
};
static volatile uint8_t transportState = TRANSPORT_STOPPED;

static volatile uint32_t ringWriteCount = 0;  // Written only by loop()
static volatile uint32_t ringReadCount = 0;   // Written only by the audio ISR
static volatile bool loaderFinished = true;   // No more album data will be written
static volatile uint32_t underrunCount = 0;

// Per-track metadata, parsed from each WAV header when an album is selected
struct TrackInfo {
  uint32_t dataOffset;  // Byte offset of the first PCM sample in the file
  uint32_t dataBytes;   // Length of the PCM payload ("data" chunk only)
  bool valid;
};
static TrackInfo trackInfo[MAX_TRACKS_PER_ALBUM];

// Stream position (in ringWriteCount units) where each track's first byte lives.
// Entries are published by the loader before loaderOpenedThrough is advanced.
static volatile uint32_t trackStreamStart[MAX_TRACKS_PER_ALBUM];
static volatile int loaderOpenedThrough = -1;

// Loader (loop-context) private state
static File loaderFile;
static int loaderTrackIndex = -1;
static uint32_t loaderBytesRemaining = 0;

// =============================================================================
// 🚀 THE CONSUMER: Custom Audio Library source fed straight from PSRAM
// =============================================================================
class AudioRingSource : public AudioStream {
public:
  AudioRingSource()
    : AudioStream(0, NULL) {}
  virtual void update(void);
};

void AudioRingSource::update(void) {
  // Paused/stopped: transmit nothing. The S/PDIF output sends digital silence,
  // which keeps the DAC locked so resuming is click-free and sample-exact.
  if (transportState != TRANSPORT_PLAYING) return;

  uint32_t readCount = ringReadCount;
  uint32_t available = ringWriteCount - readCount;

  if (available < BLOCK_BYTES) {
    if (!loaderFinished) {
      underrunCount++;  // SD fell behind (should never happen with an 8MB cushion)
      return;
    }
    if (available == 0) {
      transportState = TRANSPORT_FINISHED;  // Every album sample has been sent
      return;
    }
  }

  audio_block_t* left = allocate();
  if (left == NULL) return;
  audio_block_t* right = allocate();
  if (right == NULL) {
    release(left);
    return;
  }

  // A full block, or the final partial block of the album (padded with silence)
  uint32_t frames = (available >= BLOCK_BYTES) ? AUDIO_BLOCK_SAMPLES : (available / BYTES_PER_FRAME);
  const uint32_t* stereoFrameSource = (const uint32_t*)&circularAudioBuffer[readCount & RING_MASK];

  // LITTLE-ENDIAN ALIGNMENT MATRIX: bit-exact split of interleaved L/R samples
  uint32_t i = 0;
  for (; i < frames; i++) {
    uint32_t packedWord = stereoFrameSource[i];
    left->data[i] = (int16_t)(packedWord & 0xFFFF);
    right->data[i] = (int16_t)(packedWord >> 16);
  }
  for (; i < AUDIO_BLOCK_SAMPLES; i++) {
    left->data[i] = 0;
    right->data[i] = 0;
  }

  transmit(left, 0);
  transmit(right, 1);
  release(left);
  release(right);

  readCount += frames * BYTES_PER_FRAME;
  ringReadCount = readCount;

  // Sample-accurate track boundary tracking (also steps over unplayable tracks)
  int track = activePlaybackTrackIndex;
  bool changed = false;
  while (track < loaderOpenedThrough && readCount >= trackStreamStart[track + 1]) {
    track++;
    changed = true;
  }
  if (changed) {
    activePlaybackTrackIndex = track;
    uiTrackWindowNeedsRefresh = true;  // Painted later by loop(), never from here
  }
}

// Audio graph: ring source -> S/PDIF (input 0 = left, input 1 = right)
static AudioRingSource ringSource;
AudioOutputSPDIF3 spdifOut;
AudioConnection patchCord1(ringSource, 0, spdifOut, 0);
AudioConnection patchCord2(ringSource, 1, spdifOut, 1);

void initAudioSystem() {
  AudioMemory(120);
}

// =============================================================================
// 🚀 WAV HEADER PARSING
// Walks the RIFF chunk list so only the "data" chunk payload is ever streamed.
// Anything before it (fmt, LIST, etc.) and after it (trailing tags) is skipped.
// For standard EAC rips this resolves to offset 44 and length = fileSize - 44.
// =============================================================================
static uint16_t readLE16(const uint8_t* p) {
  return (uint16_t)(p[0] | (p[1] << 8));
}
static uint32_t readLE32(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool parseWavHeader(File& f, uint32_t& dataOffset, uint32_t& dataBytes) {
  uint32_t fileSize = f.size();
  uint8_t riff[12];
  if (!f.seek(0) || f.read(riff, 12) != 12) return false;
  if (memcmp(riff, "RIFF", 4) != 0 || memcmp(riff + 8, "WAVE", 4) != 0) return false;

  bool formatOk = false;
  uint32_t pos = 12;
  while (pos + 8 <= fileSize) {
    uint8_t chunk[8];
    if (!f.seek(pos) || f.read(chunk, 8) != 8) return false;
    uint32_t chunkSize = readLE32(chunk + 4);
    pos += 8;

    if (memcmp(chunk, "fmt ", 4) == 0) {
      uint8_t fmt[16];
      if (chunkSize < 16 || f.read(fmt, 16) != 16) return false;
      uint16_t audioFormat = readLE16(fmt);
      uint16_t channels = readLE16(fmt + 2);
      uint32_t sampleRate = readLE32(fmt + 4);
      uint16_t bitsPerSample = readLE16(fmt + 14);
      if ((audioFormat != 1 && audioFormat != 0xFFFE) || channels != 2 || sampleRate != 44100 || bitsPerSample != 16) {
        Serial.printf("WAV REJECTED: format=%u ch=%u rate=%lu bits=%u (need PCM 2ch 44100Hz 16-bit)\n",
                      audioFormat, channels, (unsigned long)sampleRate, bitsPerSample);
        return false;
      }
      formatOk = true;
    } else if (memcmp(chunk, "data", 4) == 0) {
      if (!formatOk) return false;
      uint32_t bytesInFile = fileSize - pos;
      if (chunkSize > bytesInFile) chunkSize = bytesInFile;  // Tolerate truncated/streamed headers
      dataOffset = pos;
      dataBytes = chunkSize & ~(uint32_t)(BYTES_PER_FRAME - 1);
      return true;
    }

    if (chunkSize > fileSize - pos) return false;
    pos += chunkSize + (chunkSize & 1);  // RIFF chunks are word-aligned
  }
  return false;
}

static bool buildTrackPath(int index, char* out, size_t outSize) {
  if (index < 0 || index >= totalTracks || trackQueue[index] == NULL) return false;
  snprintf(out, outSize, "%s/%s", currentAlbumAbsolutePath, trackQueue[index]);
  return true;
}

void engineLoadAlbum() {
  for (int i = 0; i < MAX_TRACKS_PER_ALBUM; i++) {
    trackInfo[i].dataOffset = 0;
    trackInfo[i].dataBytes = 0;
    trackInfo[i].valid = false;
  }

  for (int i = 0; i < totalTracks; i++) {
    char path[384];
    if (!buildTrackPath(i, path, sizeof(path))) continue;
    File f = SD.open(path);
    if (!f) {
      Serial.printf("❌ FILE ERROR: Failed to open path: %s\n", path);
      continue;
    }
    uint32_t offset = 0, bytes = 0;
    if (parseWavHeader(f, offset, bytes)) {
      trackInfo[i].dataOffset = offset;
      trackInfo[i].dataBytes = bytes;
      trackInfo[i].valid = true;
    } else {
      Serial.printf("⚠️ WAV SKIP: Unplayable or non-CD-format file: %s\n", path);
    }
    f.close();
  }
}

uint32_t engineTrackDurationBytes(int i) {
  if (i < 0 || i >= totalTracks) return 0;
  return trackInfo[i].dataBytes;
}

// =============================================================================
// 🚀 THE PRODUCER: SD -> ring buffer loader (loop context only)
// =============================================================================
static void closeLoaderFile() {
  if (loaderFile) loaderFile.close();
}

// Opens the first playable track at or after `index` and publishes where its audio
// begins in the stream. Unplayable tracks are published as zero-length so the
// boundary tracker in the ISR simply steps over them.
static bool loaderOpenTrack(int index) {
  closeLoaderFile();
  loaderBytesRemaining = 0;

  while (index < totalTracks) {
    trackStreamStart[index] = ringWriteCount;
    loaderOpenedThrough = index;
    loaderTrackIndex = index;

    if (trackInfo[index].valid) {
      char path[384];
      if (buildTrackPath(index, path, sizeof(path))) {
        loaderFile = SD.open(path);
        if (loaderFile && loaderFile.seek(trackInfo[index].dataOffset)) {
          loaderBytesRemaining = trackInfo[index].dataBytes;
          Serial.printf("🔀 SEAMLESS HANDOFF: Streaming track %d: %s\n", index + 1, trackQueue[index]);
          return true;
        }
        closeLoaderFile();
        Serial.printf("❌ FILE ERROR: Failed to open path: %s\n", path);
      }
    }
    index++;
  }

  loaderFinished = true;
  Serial.println("🏁 AUDIO ENGINE: Final album track fully loaded into the ring buffer.");
  return false;
}

// Moves at most one slice from the SD card into the ring. Returns bytes written.
static uint32_t loaderServiceSlice() {
  if (loaderFinished) return 0;

  if (loaderBytesRemaining == 0) {
    loaderOpenTrack(loaderTrackIndex + 1);  // Gapless: next track continues at the same write position
    return 0;
  }

  uint32_t writeCount = ringWriteCount;
  uint32_t used = writeCount - ringReadCount;
  if (RING_SIZE_BYTES - used < REFILL_SLICE_BYTES) return 0;  // Ring is full enough

  uint32_t pos = writeCount & RING_MASK;
  uint32_t n = REFILL_SLICE_BYTES;
  if (n > RING_SIZE_BYTES - pos) n = RING_SIZE_BYTES - pos;  // Don't cross the physical end
  if (n > loaderBytesRemaining) n = loaderBytesRemaining;

  int got = loaderFile.read(&circularAudioBuffer[pos], n);
  if (got <= 0) {
    Serial.printf("⚠️ AUDIO ENGINE: Short read on track %d, advancing.\n", loaderTrackIndex + 1);
    loaderBytesRemaining = 0;
    return 0;
  }

  uint32_t aligned = (uint32_t)got & ~(uint32_t)(BYTES_PER_FRAME - 1);
  if (aligned != (uint32_t)got) {
    loaderFile.seek(loaderFile.position() - ((uint32_t)got - aligned));
  }
  if (aligned == 0) {
    loaderBytesRemaining = 0;
    return 0;
  }
  loaderBytesRemaining -= aligned;

  // Make sure the PCM bytes are in memory before the ISR is allowed to see them
  asm volatile("" ::: "memory");
  ringWriteCount = writeCount + aligned;
  return aligned;
}

// =============================================================================
// 🚀 TRANSPORT CONTROLS
// =============================================================================
void enginePlayFromTrack(int index) {
  if (totalTracks <= 0 || index < 0 || index >= totalTracks) return;

  transportState = TRANSPORT_STOPPED;  // ISR goes silent on its very next block
  closeLoaderFile();

  ringReadCount = 0;
  ringWriteCount = 0;
  underrunCount = 0;
  loaderOpenedThrough = -1;
  loaderTrackIndex = -1;
  loaderBytesRemaining = 0;
  loaderFinished = false;
  activePlaybackTrackIndex = index;
  uiTrackWindowNeedsRefresh = false;

  Serial.printf("\n📥 AUDIO ENGINE: Fresh launch from track %d of %d\n", index + 1, totalTracks);

  loaderOpenTrack(index);

  // Prime a cushion so playback starts quickly; loop() fills the rest of the 8MB
  // in the background within about a second.
  while (!loaderFinished && ringWriteCount < PRIME_BYTES) {
    loaderServiceSlice();
  }

  isMediaPlaying = true;
  isMediaPaused = false;
  transportState = TRANSPORT_PLAYING;
  Serial.printf("AUDIO ENGINE: Primed %lu bytes (EOF=%d). Streaming.\n", (unsigned long)ringWriteCount, (int)loaderFinished);
}

void enginePause() {
  if (transportState != TRANSPORT_PLAYING) return;
  transportState = TRANSPORT_PAUSED;
  isMediaPlaying = false;
  isMediaPaused = true;
}

void engineResume() {
  if (transportState != TRANSPORT_PAUSED) return;
  isMediaPlaying = true;
  isMediaPaused = false;
  transportState = TRANSPORT_PLAYING;
}

void engineStop() {
  transportState = TRANSPORT_STOPPED;
  closeLoaderFile();
  loaderFinished = true;
  isMediaPlaying = false;
  isMediaPaused = false;
}

uint32_t engineElapsedBytes() {
  uint8_t state = transportState;
  if (state != TRANSPORT_PLAYING && state != TRANSPORT_PAUSED) return 0;

  // Take a consistent snapshot of ISR-owned values
  AudioNoInterrupts();
  int track = activePlaybackTrackIndex;
  uint32_t readCount = ringReadCount;
  uint32_t start = (track >= 0 && track <= loaderOpenedThrough) ? trackStreamStart[track] : readCount;
  AudioInterrupts();

  return (readCount > start) ? (readCount - start) : 0;
}

// 🚀 THE MAIN OPERATIONAL LOOP PASSTHROUGH GATEWAY
void updateAudioEngine() {
  uint8_t state = transportState;

  if (state == TRANSPORT_FINISHED) {
    transportState = TRANSPORT_STOPPED;
    closeLoaderFile();
    isMediaPlaying = false;
    isMediaPaused = false;
    uiTrackWindowNeedsRefresh = false;

    int lastTrack = activePlaybackTrackIndex;
    updatePlayPauseButtonLabel(">", COLOR_RAMS_CARD);
    updateTrackWindow(lastTrack + 1, "ALBUM FINISHED");

    // Like a CD player: once the disc ends, PLAY starts again from track 1
    activePlaybackTrackIndex = 0;
    Serial.println("AUDIO ENGINE: Full album stream completed cleanly.");
    return;
  }

  if (state == TRANSPORT_PLAYING || state == TRANSPORT_PAUSED) {
    loaderServiceSlice();
  }

  static uint32_t lastReportedUnderruns = 0;
  uint32_t underruns = underrunCount;
  if (underruns != lastReportedUnderruns) {
    lastReportedUnderruns = underruns;
    if (underruns > 0) Serial.printf("⚠️ AUDIO ENGINE: Buffer underrun count = %lu\n", (unsigned long)underruns);
  }
}
