/* Song player of the sound only version for ESP32-C3

   The song is a file on the phone. The browser is decoding it and sending it in small parts to the page "/song" of "wifiConfigC3.h".
   Only the next seconds are stored here. The memory is released again, if no song is played.

   Format: 24 kHz, mono, 8 bit u-law (G.711)
*/

#include <atomic>

#define SONG_RATE 24000
#define SONG_BUFFER_MAX 65536 // 2.7 s, has to be a power of 2
#define SONG_BUFFER_MIN 16384
#define SONG_FREE_MEMORY 50000 // Has to be left for WiFi etc.
#define SONG_TIMEOUT 10000     // ms without data

enum SongState : uint8_t
{
  SONG_IDLE,
  SONG_BUFFERING,
  SONG_PLAYING
};

static std::atomic<uint8_t> songState{SONG_IDLE}; // Only i2sAudioTask is changing it back to SONG_IDLE
static std::atomic<bool> songStopRequest{false};
static std::atomic<uint32_t> songReceived{0}, songPlayed{0}; // Samples since the beginning of the song
static uint32_t songLength = 0;                              // Samples
static uint32_t songId = 0;
static volatile unsigned long songDataMillis = 0; // Last received data
static uint8_t *songBuffer = NULL;
static uint32_t songBufferSize = 0;

// Used by "RateConverter"
struct SongPlayer
{
  bool finished() const
  {
    return songPlayed.load() == songReceived.load(std::memory_order_acquire);
  }

  int32_t next16()
  {
    uint32_t position = songPlayed.load();
    uint8_t code = ~songBuffer[position & (songBufferSize - 1)];
    songPlayed.store(position + 1, std::memory_order_release);
    int32_t sample = ((((code & 15) << 3) + 132) << ((code >> 4) & 7)) - 132;
    return (code & 128) ? -sample : sample;
  }
};

// Called in i2sAudioTask before every buffer. Returns true, if the song is starting or continuing now
static bool updateSong()
{
  if (songState == SONG_IDLE)
    return false;
  if (songStopRequest)
  {
    songState = SONG_IDLE;
    return false;
  }
  if (songState == SONG_BUFFERING)
  {
    uint32_t available = songReceived - songPlayed;
    if (available >= min(songLength - songPlayed, songBufferSize / 3))
    {
      songState = SONG_PLAYING;
      return true;
    }
    if (millis() - songDataMillis > SONG_TIMEOUT)
      songState = SONG_IDLE;
  }
  return false;
}

// The following functions are only called in the WiFi task

static uint32_t songSpace()
{
  return songBuffer ? songBufferSize - (songReceived - songPlayed) : 0;
}

// Returns false, if this isn't possible at the moment
static bool startSong(uint32_t id, uint32_t length)
{
  songStopRequest = true; // Previous song
  for (uint8_t i = 0; i < 20 && songState != SONG_IDLE; i++)
    vTaskDelay(pdMS_TO_TICKS(5));
  if (songState != SONG_IDLE)
    return false;

  for (uint32_t size = SONG_BUFFER_MAX; songBuffer == NULL && size >= SONG_BUFFER_MIN; size /= 2)
  {
    if (ESP.getMaxAllocHeap() < size || ESP.getFreeHeap() < size + SONG_FREE_MEMORY)
      continue;
    songBuffer = (uint8_t *)malloc(size);
    songBufferSize = size;
  }
  if (songBuffer == NULL)
    return false;

  songId = id;
  songLength = length;
  songReceived = songPlayed = 0;
  songDataMillis = millis();
  songStopRequest = false;
  songState = SONG_BUFFERING;
  Serial.printf("Song: %i:%02i min, buffer %i kB\n", (int)(length / SONG_RATE / 60), (int)(length / SONG_RATE % 60), (int)(songBufferSize / 1024));
  return true;
}

// Returns false, if the buffer is full
static bool addSongData(uint8_t value)
{
  uint32_t received = songReceived;
  if (received >= songLength || songSpace() == 0)
    return false;
  songBuffer[received & (songBufferSize - 1)] = value;
  songReceived.store(received + 1, std::memory_order_release);
  return true;
}

static void releaseSong()
{
  if (songBuffer && songState == SONG_IDLE && millis() - songDataMillis > 2000)
  {
    free(songBuffer);
    songBuffer = NULL;
  }
}
