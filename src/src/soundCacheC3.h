/* Unpacks the sounds of CLASS_ALL (sound only version for ESP32-C3)

   All sounds are stored compressed in the program memory, see "soundCodecC3.h". The selected engine and horn are unpacked to the unused
   data partition ("SPIFFS") and played directly from there. This takes a few seconds without sound. Sounds, which were used before, are
   still available, until their memory is needed for other ones. So switching back, or switching on again, doesn't take any time.

   The other classes are using the original, uncompressed sound files. Nothing has to be unpacked.
*/

#if VEHICLE_CLASS == CLASS_ALL

#include "esp_partition.h"
#include "soundCodecC3.h"
#include <new>

#define C3_SOUND_COUNT (sizeof(c3Sounds) / sizeof(c3Sounds[0])) // Number 0 = no sound
#define CACHE_SECTOR 4096                                      // Every sound is starting in a new flash sector
#define CACHE_MAX_SECTORS 256
#define CACHE_MAGIC 0x31533343 // "C3S1"
#define CACHE_WRITE_SIZE 2048

// Beginning of every unpacked sound. It is written last, so an interrupted sound is never used
struct CacheHeader
{
  uint32_t magic;
  uint32_t checksum;
  uint32_t count;
  uint32_t inverted; // ~checksum
};

static volatile bool soundLoading = false;  // Set by i2sAudioTask, if a sound is missing. Reset, if all of them are available
static volatile bool soundLoadReady = false; // The output is silent, so the flash memory can be changed
static const int8_t *unpackedSounds[C3_SOUND_COUNT]; // NULL = not unpacked
static bool unpackFailed[C3_SOUND_COUNT];            // Don't try it again

static const esp_partition_t *cachePartition = NULL;
static const uint8_t *cacheMemory = NULL;
static uint16_t cacheSectors = 0;
static uint16_t cacheOwner[CACHE_MAX_SECTORS]; // Number of the sound, which is using this sector, 0 = free
static uint16_t cacheNext = 0;                 // The next sound is unpacked here, if possible

static inline const int8_t *soundData(uint16_t number)
{
  return unpackedSounds[number];
}

static inline bool soundAvailable(uint16_t number)
{
  return number == 0 || unpackedSounds[number] != NULL || unpackFailed[number];
}

static inline uint16_t soundSectors(uint16_t number)
{
  return (sizeof(CacheHeader) + c3Sounds[number].count + CACHE_SECTOR - 1) / CACHE_SECTOR;
}

static void invalidateHeader(uint16_t sector)
{
  static const CacheHeader empty = {0, 0, 0, 0}; // Bits can be changed to 0 without erasing
  esp_partition_write(cachePartition, sector * CACHE_SECTOR, &empty, sizeof(empty));
}

static void removeSound(uint16_t number)
{
  if (unpackedSounds[number] == NULL)
    return;
  uint16_t sector = ((const uint8_t *)unpackedSounds[number] - cacheMemory) / CACHE_SECTOR;
  invalidateHeader(sector);
  unpackedSounds[number] = NULL;
  for (uint16_t i = sector; i < sector + soundSectors(number); i++)
    cacheOwner[i] = 0;
}

// Finds the sounds, which are already unpacked
static void setupSoundCache()
{
  esp_partition_mmap_handle_t handle;
  const void *memory;
  cachePartition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, NULL);
  if (cachePartition == NULL || esp_partition_mmap(cachePartition, 0, cachePartition->size, ESP_PARTITION_MMAP_DATA, &memory, &handle) != ESP_OK)
  {
    Serial.printf("No memory for unpacking the sounds! Select Tools > Partition Scheme > Huge APP\n");
    return; // cacheSectors = 0
  }
  cacheMemory = (const uint8_t *)memory;
  cacheSectors = min((int)(cachePartition->size / CACHE_SECTOR), CACHE_MAX_SECTORS);

  uint16_t sector = 0;
  while (sector < cacheSectors)
  {
    const CacheHeader *header = (const CacheHeader *)(cacheMemory + sector * CACHE_SECTOR);
    uint16_t length = 1;
    if (header->magic == CACHE_MAGIC && header->checksum == ~header->inverted)
    {
      uint16_t number = C3_SOUND_COUNT - 1;
      while (number > 0 && (c3Sounds[number].checksum != header->checksum || c3Sounds[number].count != header->count))
        number--;
      if (number > 0 && unpackedSounds[number] == NULL && sector + soundSectors(number) <= cacheSectors)
      {
        length = soundSectors(number);
        unpackedSounds[number] = (const int8_t *)(header + 1);
        for (uint16_t i = sector; i < sector + length; i++)
          cacheOwner[i] = number;
      }
      else
      { // From another firmware version
        invalidateHeader(sector);
      }
    }
    sector += length;
  }
}

static bool unpackSound(uint16_t number, uint16_t sector, SoundCodec::Decoder *decoder, uint8_t *buffer)
{
  const C3Sound &sound = c3Sounds[number];
  const uint16_t sectors = soundSectors(number);

  for (uint16_t i = sector; i < sector + sectors; i++)
    removeSound(cacheOwner[i]);

  for (uint16_t i = 0; i < sectors;)
  { // Blocks of 16 sectors are erased faster than single ones
    uint16_t count = min(16 - (sector + i) % 16, sectors - i);
    if (esp_partition_erase_range(cachePartition, (sector + i) * CACHE_SECTOR, count * CACHE_SECTOR) != ESP_OK)
      return false;
    i += count;
    vTaskDelay(1);
  }

  uint32_t address = sector * CACHE_SECTOR + sizeof(CacheHeader);
  uint32_t length = 0;
  uint32_t space = CACHE_WRITE_SIZE - sizeof(CacheHeader); // The following blocks are aligned to flash pages
  decoder->begin((const uint8_t *)sound.data, sound.count, c3Probabilities);
  for (;;)
  {
    uint32_t samples = decoder->read((int8_t *)buffer + length); // max. 512, the buffer has enough space for it
    length += samples;
    if (length < space && samples > 0)
      continue;
    uint32_t bytes = min(length, space);
    if (bytes > 0 && esp_partition_write(cachePartition, address, buffer, bytes) != ESP_OK)
      return false;
    address += bytes;
    length -= bytes;
    memmove(buffer, buffer + bytes, length);
    space = CACHE_WRITE_SIZE;
    vTaskDelay(1);
    if (samples == 0 && length == 0)
      break;
  }

  const int8_t *data = (const int8_t *)(cacheMemory + sector * CACHE_SECTOR + sizeof(CacheHeader));
  if (SoundCodec::checksum(data, sound.count) != sound.checksum)
    return false;
  const CacheHeader header = {CACHE_MAGIC, sound.checksum, sound.count, ~sound.checksum};
  if (esp_partition_write(cachePartition, sector * CACHE_SECTOR, &header, sizeof(header)) != ESP_OK)
    return false;

  for (uint16_t i = sector; i < sector + sectors; i++)
    cacheOwner[i] = number;
  unpackedSounds[number] = data;
  return true;
}

// Returns the first sector of a free area, or -1. Sounds in the list "needed" are never overwritten
static int findSectors(uint16_t sectors, const uint16_t *needed, uint8_t neededCount)
{
  uint16_t start = cacheNext + sectors <= cacheSectors ? cacheNext : 0;
  for (uint8_t round = 0; round < 2; round++)
  {
    uint16_t length = 0;
    for (uint16_t i = start; i < cacheSectors; i++)
    {
      bool used = false;
      for (uint8_t k = 0; k < neededCount && cacheOwner[i] && !used; k++)
        used = needed[k] == cacheOwner[i];
      length = used ? 0 : length + 1;
      if (length == sectors)
        return i + 1 - sectors;
    }
    start = 0;
  }
  return -1;
}

static uint8_t neededSounds(uint16_t *numbers); // see enginePlaybackC3.h
#define MAX_NEEDED_SOUNDS 24

// Unpacks all missing sounds. Returns the number of unpacked bytes
static uint32_t loadSounds(SoundCodec::Decoder *decoder, uint8_t *buffer)
{
  uint32_t bytes = 0;
  bool repeat = true;
  bool reorganized = false;
  while (repeat)
  { // Another engine may have been selected in the meantime
    repeat = false;
    uint16_t needed[MAX_NEEDED_SOUNDS];
    uint8_t count = neededSounds(needed);
    for (;;)
    {
      uint16_t number = 0; // The longest missing one
      for (uint8_t i = 0; i < count; i++)
      {
        if (!soundAvailable(needed[i]) && (number == 0 || c3Sounds[needed[i]].count > c3Sounds[number].count))
          number = needed[i];
      }
      if (number == 0)
        break;

      repeat = true;
      int sector = decoder && buffer ? findSectors(soundSectors(number), needed, count) : -1;
      if (sector < 0 && !reorganized && cacheSectors > 0 && decoder && buffer)
      { // Enough memory, but not in one piece: start again with an empty one
        reorganized = true;
        for (uint16_t i = 1; i < C3_SOUND_COUNT; i++)
          removeSound(i);
        cacheNext = 0;
        continue;
      }
      if (sector < 0 || !unpackSound(number, sector, decoder, buffer))
      {
        unpackFailed[number] = true;
        Serial.printf("Unpacking sound %i failed!\n", number);
        continue;
      }
      cacheNext = sector + soundSectors(number);
      bytes += c3Sounds[number].count;
    }
  }
  return bytes;
}

static void soundLoaderTask(void *parameters)
{
  for (;;)
  {
    if (soundLoading && soundLoadReady)
    {
      unsigned long startMillis = millis();
      vTaskDelay(pdMS_TO_TICKS(30)); // The remaining sound in the I2S buffers has to be finished
      SoundCodec::Decoder *decoder = new (std::nothrow) SoundCodec::Decoder;
      uint8_t *buffer = new (std::nothrow) uint8_t[CACHE_WRITE_SIZE + SoundCodec::MAX_HOP];
      uint32_t bytes = loadSounds(decoder, buffer);
      delete decoder;
      delete[] buffer;
      Serial.printf("Sounds unpacked: %i kB in %i ms\n", (int)(bytes / 1024), (int)(millis() - startMillis));
      soundLoadReady = false;
      soundLoading = false;
    }
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

static void startSoundLoader()
{
  setupSoundCache();
  xTaskCreate(soundLoaderTask, "soundLoader", 6144, NULL, 1, NULL);
}

#else

static constexpr bool soundLoading = false;

static inline const int8_t *soundData(uint16_t number)
{
  return (const int8_t *)c3Sounds[number].data;
}

#endif
