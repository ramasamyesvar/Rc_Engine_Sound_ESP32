/* Sound only version for ESP32-C3: I2S audio output (MAX98357A) and throttle PWM input

   The pins are defined in "0_generalSettings.h". See documentation/ESP32-C3_sound_only.md

   Why is this different from the original ESP32?
   - The ESP32-C3 has no DAC, so the sound is going out via I2S.
   - The MAX98357A does not support 22.05kHz (the sampling rate of most sound files), so the I2S bus is running @ 44.1kHz.
   - The ESP32-C3 RMT has only two receive channels and the legacy RMT driver is deprecated, so the throttle pulse
     is measured with a pin change interrupt (same principle as "readPpm()").
*/

#if ESP_ARDUINO_VERSION_MAJOR < 3
#error "The sound only ESP32-C3 version requires the Espressif ESP32 board definition v3.x"
#endif

#include "driver/i2s_std.h"
#include "esp_system.h" // esp_reset_reason()
#include <Preferences.h>
#include "enginePlaybackC3.h"
#if VEHICLE_CLASS == CLASS_ALL
#include "voiceC3.h"
#endif
#if defined WIFI_CONFIG
#include "songPlayerC3.h"
#endif

// =======================================================================================================
// I2S AUDIO OUTPUT
// =======================================================================================================

#define I2S_SAMPLE_RATE 44100
#define I2S_FRAMES 128 // Frames per DMA buffer (2.9ms)
#define I2S_BUFFERS 8  // Number of DMA buffers (23.2ms in total)

// The playback timers of the original ESP32 are running @ 4MHz. In order to be able to calculate with integers, the time unit used
// below is 1 / (4MHz * 44.1kHz): an I2S sample is taking 4000000 units and a timer tick is taking 44100 units.
#define UNITS_PER_I2S_SAMPLE 4000000
#define UNITS_PER_TIMER_TICK I2S_SAMPLE_RATE
#define MIN_TIMER_TICKS 40 // = 100kHz. Prevents an endless loop, if the interval is 0

#define I2S_BUFFER_MICROS (1000000 * I2S_FRAMES / I2S_SAMPLE_RATE)
#define TEST_TONE_PERIOD 44 // I2S samples = 1kHz

static i2s_chan_handle_t i2sTxChannel;

#define MAX_VOLUME 400
static volatile uint16_t soundEngineVolume = ENGINE_VOLUME_PERCENTAGE;
static volatile uint16_t soundHornVolume = HORN_VOLUME_PERCENTAGE;
static volatile uint32_t testToneSamples = 0; // Remaining length of the test tone

// Horn playback. The horn is started and stopped in i2sAudioTask only
static volatile int16_t hornRequest = -1; // Number in c3Horns, 0 = stop, -1 = no change
static uint32_t hornVolume = 0;  // 0 = silent

// Converts the sampling rate of a sound to the I2S sampling rate (cubic interpolation)
struct RateConverter
{
  uint32_t rate = 0;             // Hz, has to be lower than the I2S sampling rate
  uint32_t phase = 0;            // Position between two samples (0 to I2S_SAMPLE_RATE)
  int32_t s[4] = {0, 0, 0, 0};   // Last 4 samples, the output is between number 1 and 2

  void start(uint32_t newRate)
  {
    rate = newRate;
    phase = 0;
    memset(s, 0, sizeof(s));
  }

  // Calculates the next I2S sample (-32768 to 32767). Returns false, if the sound is finished
  template <class Player>
  bool next(Player &player, int32_t &sample)
  {
    phase += rate;
    if (phase >= I2S_SAMPLE_RATE)
    {
      phase -= I2S_SAMPLE_RATE;
      if (player.finished())
        return false;
      s[0] = s[1];
      s[1] = s[2];
      s[2] = s[3];
      s[3] = player.next16();
    }
    int32_t x = phase * 4096 / I2S_SAMPLE_RATE;
    sample = (3 * (s[1] - s[2]) + s[3] - s[0]) / 2;
    sample = sample * x / 4096 + (2 * s[0] - 5 * s[1] + 4 * s[2] - s[3]) / 2;
    sample = sample * x / 4096 + (s[2] - s[0]) / 2;
    sample = sample * x / 4096 + s[1];
    return true;
  }
};
static RateConverter hornConverter;

static void updateHorn()
{
  int16_t request = hornRequest;
  if (request < 0)
    return;
  hornRequest = -1;
  hornVolume = 0;
  if (request > 0)
  {
    const C3Horn &horn = c3Horns[request - 1];
    hornPlayer.start(horn.sound);
    hornVolume = horn.volume;
    hornConverter.start(c3Sounds[horn.sound].rate);
  }
}

// Returns the next I2S sample of the horn
static inline int32_t renderHorn()
{
  if (hornVolume == 0)
    return 0;

  int32_t sample;
  if (!hornConverter.next(hornPlayer, sample))
  {
    hornVolume = 0;
    return 0;
  }
  return sample * 51 / 128 * (int32_t)hornVolume / 100; // 80% level, same as in "fixedPlaybackTimer()"
}

#if VEHICLE_CLASS == CLASS_ALL
static volatile uint16_t soundVoiceVolume = VOICE_VOLUME_PERCENTAGE;
static VoicePlayer voicePlayer;
static RateConverter voiceConverter;
static bool voiceActive = false;

static void updateVoice()
{
  int16_t request = voiceRequest;
  if (request < 0)
    return;
  voiceRequest = -1;
  uint16_t number = c3Voices[request].sound;
  voiceActive = voicePlayer.start(number);
  voiceConverter.start(c3Sounds[number].rate);
}

static inline int32_t renderVoice()
{
  int32_t sample;
  if (!voiceActive)
    return 0;
  voiceActive = voiceConverter.next(voicePlayer, sample);
  return voiceActive ? sample * 51 / 128 : 0;
}
#endif

#if defined WIFI_CONFIG
static volatile uint16_t soundSongVolume = SONG_VOLUME_PERCENTAGE;
static SongPlayer songPlayer;
static RateConverter songConverter;

static inline int32_t renderSong()
{
  int32_t sample;
  if (songState != SONG_PLAYING)
    return 0;
  if (songConverter.next(songPlayer, sample))
    return sample * 51 / 128;
  songState = songPlayed >= songLength ? SONG_IDLE : SONG_BUFFERING; // Finished, or WiFi is too slow
  return 0;
}
#endif

// Diagnostics, see serial test menu
static volatile uint32_t audioRenderMicros = 0;    // Average calculation time per buffer
static volatile uint32_t audioRenderMicrosMax = 0; // Longest calculation time per buffer
static volatile uint32_t audioGaps = 0;            // Sound was interrupted, because the next buffer was not ready in time

// Speaker setting. Small speakers can't reproduce deep bass: it only moves the membrane, heats the voice coil and needs about half of the
// power. So it is removed, and everything else is louder instead
enum SpeakerType : uint8_t
{
  SPEAKER_ORIGINAL,
  SPEAKER_SMALL,
  SPEAKER_BIG,
  SPEAKER_TYPES
};
static const char *const speakerNames[SPEAKER_TYPES] = {"original sound", "small, up to 2 W", "bigger, 3 to 5 W"};
static volatile uint8_t speakerType = SPEAKER_TYPE;

struct SpeakerFilter
{
  int32_t gain;       // %
  int32_t b, a1, a2;  // Second order high pass (Butterworth), x 2^28. 0 = not active
  uint32_t maxSquare; // Max. average of the squared samples, 0 = not limited
};
#define SQUARE_OF_WATT(watt) (uint32_t)((watt) * 4 / (5.08 * 5.08) * 32768 * 32768) // 4 Ohm, 5.08V at 100% level (GAIN pin not connected)
static const SpeakerFilter speakerFilters[SPEAKER_TYPES] = {
    {100, 0, 0, 0, 0},
    {160, 263080837, -526054851, 257833039, SQUARE_OF_WATT(1.8)}, // 200 Hz
    {125, 266280655, -532544012, 264143151, 0}};                   // 80 Hz

static inline int32_t filterSpeaker(int32_t sample, const SpeakerFilter &filter)
{
  static int32_t s1 = 0, s2 = 0; // x 2^10
  const int64_t round = 1 << 27;
  if (filter.b == 0)
    return sample;
  int32_t input = sample * 1024;
  int64_t product = (int64_t)filter.b * input;
  int32_t output = (int32_t)((product + round) >> 28) + s1;
  s1 = (int32_t)((-2 * product - (int64_t)filter.a1 * output + round) >> 28) + s2;
  s2 = (int32_t)((product - (int64_t)filter.a2 * output + round) >> 28);
  return output / 1024 * filter.gain / 100;
}

// Protects the speaker: reduces the volume slowly, if the average power during the last seconds is too high. Returns the level in 1/256
static int32_t limitPower(uint32_t bufferSquare, const SpeakerFilter &filter)
{
  static uint32_t average = 0;
  static int32_t level = 256;
  static uint8_t counter = 0;
  average += (int32_t)(bufferSquare - average) / 512; // about 1.5s
  if (++counter % 16 == 0)
  {
    if (filter.maxSquare && average > filter.maxSquare)
      level = max(level - 1, (int32_t)64);
    else if (level < 256 && (filter.maxSquare == 0 || average < filter.maxSquare / 10 * 9))
      level++;
  }
  return level;
}

// Quiet sounds are not changed, loud ones are softly limited to I2S_PEAK_PERCENTAGE
static inline int32_t limitPeaks(int32_t sample)
{
  const int32_t maxLevel = 32767 * I2S_PEAK_PERCENTAGE / 100;
  const int32_t knee = maxLevel * 6 / 10;
  const int32_t range = maxLevel - knee;
  int32_t level = abs(sample);

  if (level <= knee)
    return sample;

  level = min(level, (int32_t)100000) - knee; // prevents an overflow below
  level = knee + level * range / (level + range);
  return sample < 0 ? -level : level;
}

// Emulates a playback timer: calls the playback function as often as the timer would have done it during one I2S sample.
// The result is the average of the playback output during this time (-16384 to 16256).
static inline int32_t renderPlayback(uint32_t &unitsLeft, volatile uint32_t &timerTicks, volatile int16_t &output, void (*playback)())
{
  uint32_t sampleUnits = UNITS_PER_I2S_SAMPLE;
  int32_t sum = 0;

  while (unitsLeft <= sampleUnits)
  { // The timer expires during this I2S sample
    sum += output * (int32_t)unitsLeft;
    sampleUnits -= unitsLeft;
    playback();
    uint32_t ticks = timerTicks; // may have been changed by the playback function
    unitsLeft = (ticks < MIN_TIMER_TICKS ? MIN_TIMER_TICKS : ticks) * UNITS_PER_TIMER_TICK;
  }
  sum += output * (int32_t)sampleUnits;
  unitsLeft -= sampleUnits;

  return sum / (UNITS_PER_I2S_SAMPLE / 128);
}

// This task is blocked by i2s_channel_write() most of the time
static void i2sAudioTask(void *parameters)
{
  static int16_t buffer[I2S_FRAMES * 2]; // left & right
  uint32_t variableUnitsLeft = UNITS_PER_I2S_SAMPLE;
  uint32_t fixedUnitsLeft = UNITS_PER_I2S_SAMPLE;
  uint32_t renderMicrosSum = 0;
  unsigned long lastWriteMicros = micros();
  int8_t fade = 0; // 1 = fade in, -1 = fade out during this buffer
  int32_t powerLevel = 256;
  int32_t engineLevel = 256;

  for (;;)
  {
    unsigned long startMicros = micros();
    int32_t engineVolume = soundEngineVolume;
    int32_t hornVolumePercentage = soundHornVolume;
    const SpeakerFilter &speaker = speakerFilters[speakerType];

#if VEHICLE_CLASS == CLASS_ALL
    static bool wasLoading = false;
    if (soundLoading)
    { // Silence, until the selected sounds are unpacked
      size_t written;
      memset(buffer, 0, sizeof(buffer));
      if (i2s_channel_write(i2sTxChannel, buffer, sizeof(buffer), &written, portMAX_DELAY) != ESP_OK)
        vTaskDelay(10);
      if (!wasLoading)
        soundLoadReady = true;
      wasLoading = true;
      lastWriteMicros = micros();
      continue;
    }
    fade = 0;
    if (wasLoading)
    {
      wasLoading = false;
      reloadPlayers();
      fade = 1;
    }
    bool available = soundsAvailable();
    if (!available)
      fade = fade ? 2 : -1; // 2 = silent
    if (available)
#endif
    {
      updateSelectedEngine();
      updateHorn();
#if VEHICLE_CLASS == CLASS_ALL
      updateVoice();
#endif
#if defined WIFI_CONFIG
      if (updateSong())
        songConverter.start(SONG_RATE);
#endif
    }

    bool quietEngine = false;
#if VEHICLE_CLASS == CLASS_ALL
    quietEngine = voiceActive;
#endif
#if defined WIFI_CONFIG
    quietEngine = quietEngine || songState == SONG_PLAYING;
#endif

    uint32_t squareSum = 0;
    for (uint16_t i = 0; i < I2S_FRAMES; i++)
    {
      // Same mixing ratio as with the two resistors between DAC1 & DAC2
      int32_t sample = renderPlayback(variableUnitsLeft, variableTimerTicks, variableOutput, variablePlaybackTimer);
      sample += renderPlayback(fixedUnitsLeft, fixedTimerTicks, fixedOutput, fixedPlaybackTimer);
      sample = sample * engineVolume / 100 + renderHorn() * hornVolumePercentage / 100;

      // The engine is quieter during a voice comment or a song
      if (i % 8 == 0)
      {
        if (!quietEngine)
          engineLevel = min(engineLevel + 1, (int32_t)256);
        else if (engineLevel > 128)
          engineLevel--;
      }
      sample = sample * engineLevel / 256;
#if VEHICLE_CLASS == CLASS_ALL
      sample += renderVoice() * soundVoiceVolume / 100;
#endif
#if defined WIFI_CONFIG
      sample += renderSong() * soundSongVolume / 100;
#endif
      sample = limitPeaks(filterSpeaker(sample, speaker) * powerLevel / 256);

      if (testToneSamples > 0)
      { // 1kHz triangle, 30% level, independent of engine and volume
        int32_t phase = testToneSamples % TEST_TONE_PERIOD;
        if (phase > TEST_TONE_PERIOD / 2)
          phase = TEST_TONE_PERIOD - phase;
        sample = (phase - TEST_TONE_PERIOD / 4) * 894;
        testToneSamples = testToneSamples - 1;
      }

      if (fade)
        sample = fade == 2 ? 0 : sample * (fade > 0 ? i : I2S_FRAMES - 1 - i) / I2S_FRAMES;

      squareSum += (uint32_t)(sample * sample) / I2S_FRAMES;
      buffer[i * 2] = sample; // Same signal on both channels, so the SD (channel selection) wiring of the amplifier doesn't matter
      buffer[i * 2 + 1] = sample;
    }

    powerLevel = limitPower(squareSum, speaker);

    uint32_t renderMicros = micros() - startMicros;
    renderMicrosSum += renderMicros - renderMicrosSum / 256;
    audioRenderMicros = renderMicrosSum / 256;
    if (renderMicros > audioRenderMicrosMax)
      audioRenderMicrosMax = renderMicros;

    size_t bytesWritten;
    if (i2s_channel_write(i2sTxChannel, buffer, sizeof(buffer), &bytesWritten, portMAX_DELAY) != ESP_OK)
      vTaskDelay(10); // never block the other tasks, if there is an I2S issue

    unsigned long now = micros();
    if (now - lastWriteMicros > I2S_BUFFER_MICROS * (I2S_BUFFERS - 1))
      audioGaps = audioGaps + 1;
    lastWriteMicros = now;

#if VEHICLE_CLASS == CLASS_ALL
    if (!available)
    { // see "soundLoaderTask()"
      soundLoadReady = false;
      soundLoading = true;
    }
#endif
  }
}

void setupI2sAudio()
{
  i2s_chan_config_t channelConfig = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
  channelConfig.dma_desc_num = I2S_BUFFERS;
  channelConfig.dma_frame_num = I2S_FRAMES;
  channelConfig.auto_clear = true; // silence instead of repeating the last buffer, if there is no new data

  // MAX98357A: Philips I2S format, 16 bit, BCLK = 32 x LRCLK, no MCLK
  i2s_std_config_t stdConfig = {
      .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(I2S_SAMPLE_RATE),
      .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
      .gpio_cfg = {
          .mclk = I2S_GPIO_UNUSED,
          .bclk = (gpio_num_t)I2S_BCLK_PIN,
          .ws = (gpio_num_t)I2S_LRC_PIN,
          .dout = (gpio_num_t)I2S_DOUT_PIN,
          .din = I2S_GPIO_UNUSED,
          .invert_flags = {.mclk_inv = false, .bclk_inv = false, .ws_inv = false},
      },
  };

  esp_err_t err = i2s_new_channel(&channelConfig, &i2sTxChannel, NULL);
  if (err == ESP_OK)
    err = i2s_channel_init_std_mode(i2sTxChannel, &stdConfig);
  if (err == ESP_OK)
    err = i2s_channel_enable(i2sTxChannel);
  if (err != ESP_OK)
  {
    Serial.printf("I2S setup failed: %s. No sound!\n", esp_err_to_name(err));
    return;
  }

#if VEHICLE_CLASS == CLASS_ALL
  startSoundLoader();
#endif
  // Higher priority than loop() and Task1, because the sound would stutter otherwise
  xTaskCreate(i2sAudioTask, "i2sAudio", 5120, NULL, 10, NULL);
  Serial.printf("I2S sound output active. BCLK: GPIO%i, LRC: GPIO%i, DIN: GPIO%i, %i Hz\n", I2S_BCLK_PIN, I2S_LRC_PIN, I2S_DOUT_PIN, I2S_SAMPLE_RATE);
}

// =======================================================================================================
// HORN, TRIGGERED BY THE HORN PIN OR A THROTTLE SEQUENCE
// =======================================================================================================

static volatile uint16_t hornPulseWidth = 0; // Horn pin signal, 0 = no signal
static volatile int8_t hornPressed = 0;      // Horn button: 1 = pressed (> 1500us), -1 = pressed (< 1500us), 0 = released or no signal

#if defined HORN_SEQUENCE
static volatile bool hornSequenceEnabled = true;
#else
static volatile bool hornSequenceEnabled = false;
#endif

static void stopHorn()
{
  hornRequest = 0;
}

// Plays the selected horn once
static void playHorn()
{
  hornRequest = hornRow;
  Serial.printf("Horn %i: %s\n", selectedHorn, hornOfClass(selectedHorn).name);
}

static void playEngine()
{
  engineRestartRequest = true;
  enginePreviewRequest = true;
  Serial.printf("Engine %i: %s\n", selectedEngine, engineOfClass(selectedEngine).name);
}

// Called after every throttle measurement
void hornSequence(bool signalOk)
{
  static uint8_t flicks = 0;       // Number of detected flicks
  static int8_t lastFlick = 0;     // Direction of the last flick
  static int8_t lastPosition = 0;  // 1 = forward, 0 = neutral, -1 = reverse
  static unsigned long positionMillis = millis(); // Time of the last position change
  static unsigned long startMillis;

  unsigned long now = millis();
  int offset = (int)pulseWidth[3] - 1500;
  int8_t position = offset > hornSequenceThreshold ? 1 : (offset < -hornSequenceThreshold ? -1 : 0);

  if (!signalOk || !hornSequenceEnabled)
  {
    flicks = 0;
    lastPosition = 0;
    positionMillis = now;
    return;
  }

  if (position != lastPosition)
  {
    unsigned long duration = now - positionMillis; // of the previous position
    if (position != 0 && lastPosition == 0 && duration >= hornSequenceRest)
    { // First flick after standing still
      flicks = 1;
      startMillis = now;
    }
    else if (duration > hornSequenceFlick)
    { // Too slow, normal driving
      flicks = 0;
    }
    else if (position != 0 && flicks > 0)
    { // Next flick, needs to be in the opposite direction
      flicks = (position == -lastFlick && flicks < 4) ? flicks + 1 : 0;
      if (flicks > 1)
        Serial.printf("Horn sequence %i/4\n", flicks);
    }

    if (position != 0)
      lastFlick = position;
    lastPosition = position;
    positionMillis = now;
  }

  if (flicks > 0 && now - startMillis > hornSequenceTime)
    flicks = 0;

  if (flicks == 4 && position == 0 && now - positionMillis >= 250)
  { // Released after the last flick
    flicks = 0;
    playHorn();
  }
}

// =======================================================================================================
// SAVED SETTINGS
// =======================================================================================================

static volatile bool settingsChanged = false; // Not saved yet

// Engine and horn are saved separately for every vehicle class
static uint8_t classEngine[C3_CLASS_COUNT];
static uint8_t classHorn[C3_CLASS_COUNT];

struct ClassKey
{
  char text[10];
  ClassKey(const char *name, uint8_t index)
  { // engine, engine1 ... engine5
    uint8_t number = classNumber(index);
    snprintf(text, sizeof(text), number ? "%s%i" : "%s", name, number);
  }
};

static void selectClass(uint8_t index)
{
#if VEHICLE_CLASS == CLASS_ALL
  selectedClass = index;
#endif
  selectedEngine = classEngine[index];
  selectedHorn = classHorn[index];
  updateSelection();
}

static void selectDefaults()
{
  for (uint8_t i = 0; i < C3_CLASS_COUNT; i++)
  {
    bool isDefault = C3_CLASS_COUNT == 1 || classNumber(i) == DEFAULT_CLASS;
    classEngine[i] = isDefault ? constrain(ENGINE_NUMBER, 1, (int)c3Classes[i].engineCount) : 1;
    classHorn[i] = isDefault ? constrain(HORN_NUMBER, 1, (int)c3Classes[i].hornCount) : 1;
  }
}

void loadSettings()
{
  uint8_t savedClass = selectedClass;
  Preferences preferences;
  selectDefaults();
  if (!preferences.begin("soundC3", true))
  { // nothing saved yet
    selectClass(savedClass);
    return;
  }
  for (uint8_t i = 0; i < C3_CLASS_COUNT; i++)
  {
    classHorn[i] = constrain((int)preferences.getUChar(ClassKey("horn", i).text, classHorn[i]), 1, (int)c3Classes[i].hornCount);
    classEngine[i] = constrain((int)preferences.getUChar(ClassKey("engine", i).text, classEngine[i]), 1, (int)c3Classes[i].engineCount);
  }
#if VEHICLE_CLASS == CLASS_ALL
  savedClass = min((int)preferences.getUChar("class", savedClass), (int)C3_CLASS_COUNT - 1);
#endif
  selectClass(savedClass);
  soundEngineVolume = min((int)preferences.getUShort("engineVol", soundEngineVolume), MAX_VOLUME);
  soundHornVolume = min((int)preferences.getUShort("hornVol", soundHornVolume), MAX_VOLUME);
#if VEHICLE_CLASS == CLASS_ALL
  soundVoiceVolume = min((int)preferences.getUShort("voiceVol", soundVoiceVolume), MAX_VOLUME);
  voiceMode = min((int)preferences.getUChar("voice", voiceMode), VOICE_MODES - 1);
#endif
  speakerType = min((int)preferences.getUChar("speaker", speakerType), SPEAKER_TYPES - 1);
#if defined WIFI_CONFIG
  soundSongVolume = min((int)preferences.getUShort("songVol", soundSongVolume), MAX_VOLUME);
#endif
  hornSequenceEnabled = preferences.getBool("hornSeq", hornSequenceEnabled);
  winchSoundEnabled = preferences.getBool("winch", winchSoundEnabled);
  uint32_t extra = preferences.getUInt("extra", 0); // 2 bits per sound
  for (uint8_t i = 0; i < EXTRA_SOUND_COUNT; i++)
  {
    uint8_t mode = (extra >> (2 * i)) & 3;
    extraSoundMode[i] = mode <= EXTRA_OFF ? mode : EXTRA_ORIGINAL;
  }
  extraSoundsChanged = true;
  preferences.end();
}

static void saveSettings()
{
  Preferences preferences;
  uint32_t extra = 0;
  for (uint8_t i = 0; i < EXTRA_SOUND_COUNT; i++)
    extra |= (uint32_t)extraSoundMode[i] << (2 * i);
  bool ok = preferences.begin("soundC3", false);
  ok = ok && preferences.putUShort("engineVol", soundEngineVolume) && preferences.putUShort("hornVol", soundHornVolume);
  ok = ok && preferences.putUChar("speaker", speakerType) && preferences.putBool("hornSeq", hornSequenceEnabled);
  ok = ok && preferences.putBool("winch", winchSoundEnabled) && preferences.putUInt("extra", extra);
#if defined WIFI_CONFIG
  ok = ok && preferences.putUShort("songVol", soundSongVolume);
#endif
  for (uint8_t i = 0; i < C3_CLASS_COUNT; i++)
    ok = ok && preferences.putUChar(ClassKey("horn", i).text, classHorn[i]) && preferences.putUChar(ClassKey("engine", i).text, classEngine[i]);
#if VEHICLE_CLASS == CLASS_ALL
  ok = ok && preferences.putUChar("class", selectedClass) && preferences.putUShort("voiceVol", soundVoiceVolume) && preferences.putUChar("voice", voiceMode);
#endif
  preferences.end();
  if (ok)
    settingsChanged = false;
  Serial.printf(ok ? "Settings saved\n" : "Saving failed!\n");
}

static void resetSettings()
{
  Preferences preferences;
  if (preferences.begin("soundC3", false))
    preferences.clear();
  preferences.end();
  soundEngineVolume = ENGINE_VOLUME_PERCENTAGE;
  soundHornVolume = HORN_VOLUME_PERCENTAGE;
  speakerType = SPEAKER_TYPE;
#if defined WIFI_CONFIG
  soundSongVolume = SONG_VOLUME_PERCENTAGE;
#endif
  selectDefaults();
#if VEHICLE_CLASS == CLASS_ALL
  soundVoiceVolume = VOICE_VOLUME_PERCENTAGE;
  voiceMode = VOICE_COMMENTS;
  selectClass(DEFAULT_CLASS);
#else
  selectClass(0);
#endif
#if defined HORN_SEQUENCE
  hornSequenceEnabled = true;
#else
  hornSequenceEnabled = false;
#endif
  winchSoundEnabled = WINCH_SOUND;
  for (uint8_t i = 0; i < EXTRA_SOUND_COUNT; i++)
    extraSoundMode[i] = EXTRA_ORIGINAL;
  extraSoundsChanged = true;
  settingsChanged = false;
  Serial.printf("Default settings restored\n");
}

#if defined WIFI_CONFIG
static volatile bool wifiConfigActive = false;
static QueueHandle_t wifiCommands = NULL; // Commands from the configuration page, same as in the serial test menu
#define COMMAND_LENGTH 8
void startWifiConfig();
static void stopWifiConfig();
#endif

// =======================================================================================================
// SERIAL TEST MENU (throttle simulation without receiver, a valid receiver signal has always priority)
// =======================================================================================================

static bool serialTestActive = false; // Throttle position is coming from the serial monitor
static int serialTestThrottle = 0;    // -100 to 100%
static int serialTestDemoStep = -1;   // -1 = demo not active
static unsigned long serialTestDemoMillis;

struct SerialTestStep
{
  int throttle; // %
  uint16_t duration; // ms
};
static const SerialTestStep serialTestDemo[] = {{10, 4000}, {30, 3000}, {60, 3000}, {100, 3000}, {0, 3000}, {-30, 3000}, {0, 0}};

static void printSerialTestMenu()
{
  static const char *const lines[] = {
      "\nTest menu (throttle and demo are only working without receiver signal):",
      " t           test tone, 2 seconds (amplifier and speaker test, engine not required)",
      " h           play the selected horn",
      " h1, h2 ...  select and play another horn (used for the horn pin and the throttle sequence as well)",
      " e1, e2 ...  select and start another engine. It stops after a while without throttle",
#if VEHICLE_CLASS == CLASS_ALL
      " k           list of the vehicle classes. Select another one with k1, k2 ...",
#endif
      " l           list of all engines and horns",
      " v0 to v400  volume of engine and horn in %. Only engine: ve150, only horn: vh150",
#if VEHICLE_CLASS == CLASS_ALL
      " a0, a1, a2  voice comments: off, sometimes, often. a = play one, vv150 = volume",
#endif
      " p0, p1, p2  speaker: original sound, small (up to 2W), bigger (3 to 5W)",
      " q1 / q0     horn throttle sequence on / off",
      " c1 / c0     winch sound on / off, while the horn button is held",
      " o           list of the extra sounds (air brake, reverse beep, turbo ...)",
      " o5y / o5n   extra sound 5 always on / always off. o5a = as in the original vehicle",
      " s           save all settings. reset = back to default settings",
#if defined WIFI_CONFIG
      " w           WiFi configuration page on / off",
#endif
      " 0 to 100    throttle forward in %, for example 30. The engine starts above 5",
      " -1 to -100  throttle reverse in %",
      " d           demo: start, accelerate, idle, reverse",
      " i           show throttle signal, engine state and diagnostics",
      " x           stop test, horn and song",
      " ?           show this menu"};
  for (const char *line : lines)
  {
    Serial.printf("%s\n", line);
    delay(2); // the USB transmit buffer is small
  }
}

static void printExtraSound(uint8_t number)
{
  static const char *const modes[] = {"original", "always on", "always off"};
  bool original = engineOfClass(selectedEngine).*extraSounds[number].sound != 0;
  Serial.printf(" o%-2i %-14s %s%s\n", number + 1, extraSounds[number].name, modes[extraSoundMode[number]],
                extraSoundMode[number] != EXTRA_ORIGINAL ? "" : (original ? " (this engine has it)" : " (this engine doesn't have it)"));
  delay(2); // the USB transmit buffer is small
}

static void setSerialTestThrottle(int throttle)
{
  serialTestThrottle = throttle;
  serialTestActive = true;
  Serial.printf("Test: throttle %i%%\n", throttle);
}

static const char *resetReasonText()
{
  switch (esp_reset_reason())
  {
  case ESP_RST_POWERON:
    return "power on";
  case ESP_RST_BROWNOUT:
    return "SUPPLY VOLTAGE TOO LOW!";
  case ESP_RST_PANIC:
  case ESP_RST_INT_WDT:
  case ESP_RST_TASK_WDT:
  case ESP_RST_WDT:
    return "SOFTWARE CRASH!";
  default:
    return "reset or upload";
  }
}

static void printThrottleInfo()
{
  static const char *const states[] = {"off", "starting", "running", "stopping", "parking brake"};
  Serial.printf("Throttle signal: %s, %i us\n", failSafe ? "none" : (serialTestActive ? "test menu" : "receiver"), pulseWidthRaw[3]);
#if defined HORN_PWM_PIN
  if (hornPulseWidth)
    Serial.printf("Horn pin signal: %i us\n", hornPulseWidth);
  else
    Serial.printf("Horn pin signal: none on GPIO%i\n", HORN_PWM_PIN);
#endif
  Serial.printf("Vehicle class: %s, speaker: %s\n", c3Classes[selectedClass].name, speakerNames[speakerType]);
  Serial.printf("Engine %i: %s, horn %i: %s\n", selectedEngine, engineOfClass(selectedEngine).name, selectedHorn, hornOfClass(selectedHorn).name);
  Serial.printf("Throttle: %i/500, RPM: %i/500, engine: %s\n", (int)currentThrottle, (int)currentRpm, engineState < 5 ? states[engineState] : "?");
  Serial.printf("Volume: engine %i%%, horn %i%%, sound CPU load: %i%% (max. %i%%), sound gaps: %i\n", (int)soundEngineVolume, (int)soundHornVolume, (int)(audioRenderMicros * 100 / I2S_BUFFER_MICROS),
                (int)(audioRenderMicrosMax * 100 / I2S_BUFFER_MICROS), (int)audioGaps);
  Serial.printf("Running since %i s, reason of last restart: %s\n", (int)(millis() / 1000), resetReasonText());
}

// Called instead of the original message, which would be repeated every 500ms
void printThrottleOutOfRange()
{
  static bool printed = false;
  static unsigned long lastPrintMillis;
  if (printed && millis() - lastPrintMillis < 10000)
    return;
  printed = true;
  lastPrintMillis = millis();

  if (pulseWidthRaw[3] == 0)
    Serial.printf("No throttle signal on GPIO%i. Connect the receiver, or type ? for the test menu\n", THROTTLE_PWM_PIN);
  else
    Serial.printf("Throttle signal is %i us. Move the throttle to neutral (1350 - 1650 us)!\n", pulseWidthRaw[3]);
}

static void serialTestCommand(const char *command)
{
  char *end;
  long throttle = strtol(command, &end, 10);
  bool isNumber = (end != command && (*end == 0 || *end == '%'));
  bool isDemo = (strcmp(command, "d") == 0 || strcmp(command, "D") == 0);

  if (isNumber || isDemo)
  {
    if (!failSafe && !serialTestActive)
    {
      Serial.printf("Receiver signal detected, test not possible\n");
    }
    else if (isDemo)
    {
      serialTestDemoStep = 0;
      serialTestDemoMillis = millis();
      setSerialTestThrottle(serialTestDemo[0].throttle);
    }
    else if (throttle < -100 || throttle > 100)
    {
      Serial.printf("Throttle has to be between -100 and 100\n");
    }
    else
    {
      serialTestDemoStep = -1;
      setSerialTestThrottle(throttle);
    }
  }
  else if (strcmp(command, "t") == 0 || strcmp(command, "T") == 0)
  {
    testToneSamples = 2 * I2S_SAMPLE_RATE;
    Serial.printf("Test tone 1 kHz, 2 s\n");
  }
  else if (strcmp(command, "l") == 0 || strcmp(command, "L") == 0)
  {
    for (uint8_t i = 1; i <= c3Classes[selectedClass].engineCount; i++)
    {
      Serial.printf(" e%i %s%s\n", i, engineOfClass(i).name, i == selectedEngine ? " (selected)" : "");
      delay(2); // the USB transmit buffer is small
    }
    for (uint8_t i = 1; i <= c3Classes[selectedClass].hornCount; i++)
    {
      Serial.printf(" h%i %s%s\n", i, hornOfClass(i).name, i == selectedHorn ? " (selected)" : "");
      delay(2); // the USB transmit buffer is small
    }
  }
  else if (command[0] == 'e' || command[0] == 'E')
  {
    long number = strtol(command + 1, &end, 10);
    if (command[1] == 0)
    {
      playEngine();
    }
    else if (end != command + 1 && *end == 0 && number >= 1 && number <= (long)c3Classes[selectedClass].engineCount)
    {
      selectedEngine = classEngine[selectedClass] = number;
      updateSelection();
      settingsChanged = true;
      playEngine();
    }
    else
    {
      Serial.printf("Engine number has to be between 1 and %i\n", (int)c3Classes[selectedClass].engineCount);
    }
  }
  else if (command[0] == 'h' || command[0] == 'H')
  {
    long number = strtol(command + 1, &end, 10);
    if (command[1] == 0)
    {
      playHorn();
    }
    else if (end != command + 1 && *end == 0 && number >= 1 && number <= (long)c3Classes[selectedClass].hornCount)
    {
      selectedHorn = classHorn[selectedClass] = number;
      updateSelection();
      settingsChanged = true;
      playHorn();
    }
    else
    {
      Serial.printf("Horn number has to be between 1 and %i\n", (int)c3Classes[selectedClass].hornCount);
    }
  }
#if VEHICLE_CLASS == CLASS_ALL
  else if (command[0] == 'k' || command[0] == 'K')
  {
    long number = strtol(command + 1, &end, 10);
    if (end != command + 1 && *end == 0 && number >= 0 && number < (long)C3_CLASS_COUNT)
    {
      selectClass(number);
      settingsChanged = true;
      Serial.printf("Vehicle class %i: %s\n", selectedClass, c3Classes[selectedClass].name);
      playEngine();
    }
    else
    {
      for (uint8_t i = 0; i < C3_CLASS_COUNT; i++)
      {
        Serial.printf(" k%i %s, %i engines, %i horns%s\n", i, c3Classes[i].name, c3Classes[i].engineCount, c3Classes[i].hornCount, i == selectedClass ? " (selected)" : "");
        delay(2); // the USB transmit buffer is small
      }
    }
  }
#endif
#if VEHICLE_CLASS == CLASS_ALL
  else if (command[0] == 'a' || command[0] == 'A')
  {
    if (C3_VOICE_COUNT == 0)
    {
      Serial.println("No voice comments included, see tools/voices");
      return;
    }
    if (command[1] == 0)
    {
      playVoice(VOICE_ANY);
      return;
    }
    if (command[1] >= '0' && command[1] < '0' + VOICE_MODES && command[2] == 0)
    {
      voiceMode = command[1] - '0';
      settingsChanged = true;
    }
    Serial.printf("Voice comments: %s. Select it with a0 (off), a1 (sometimes) or a2 (often)\n", voiceModeNames[voiceMode]);
  }
#endif
  else if (command[0] == 'p' || command[0] == 'P')
  {
    if (command[1] >= '0' && command[1] < '0' + SPEAKER_TYPES && command[2] == 0)
    {
      speakerType = command[1] - '0';
      settingsChanged = true;
    }
    Serial.printf("Speaker: %s. Select it with p0 (original sound), p1 (small, up to 2W) or p2 (bigger, 3 to 5W)\n", speakerNames[speakerType]);
  }
  else if (command[0] == 'v' || command[0] == 'V')
  {
    char type = command[1] | 0x20; // lower case
    bool voice = (type == 'v');
    bool song = (type == 's');
    bool engine = (type != 'h' && !voice && !song);
    bool horn = (type != 'e' && !voice && !song);
    const char *number = command + (engine && horn ? 1 : 2);
    long volume = strtol(number, &end, 10);
    if (end != number && *end == 0 && volume >= 0 && volume <= MAX_VOLUME)
    {
      if (engine)
        soundEngineVolume = volume;
      if (horn)
        soundHornVolume = volume;
#if VEHICLE_CLASS == CLASS_ALL
      if (voice)
        soundVoiceVolume = volume;
#endif
#if defined WIFI_CONFIG
      if (song)
        soundSongVolume = volume;
#endif
      settingsChanged = true;
    }
#if VEHICLE_CLASS == CLASS_ALL
    if (voice)
      Serial.printf("Volume: voice %i%%\n", (int)soundVoiceVolume);
    else
#endif
#if defined WIFI_CONFIG
    if (song)
      Serial.printf("Volume: song %i%%\n", (int)soundSongVolume);
    else
#endif
    Serial.printf("Volume: engine %i%%, horn %i%% (0 to %i). Type s to save it\n", (int)soundEngineVolume, (int)soundHornVolume, MAX_VOLUME);
  }
  else if (strcmp(command, "q0") == 0 || strcmp(command, "q1") == 0)
  {
    hornSequenceEnabled = (command[1] == '1');
    settingsChanged = true;
    Serial.printf("Horn throttle sequence %s\n", hornSequenceEnabled ? "on" : "off");
  }
  else if (strcmp(command, "c0") == 0 || strcmp(command, "c1") == 0)
  {
    winchSoundEnabled = (command[1] == '1');
    settingsChanged = true;
    Serial.printf("Winch sound %s\n", winchSoundEnabled ? "on" : "off");
  }
  else if (command[0] == 'o' || command[0] == 'O')
  {
    long number = strtol(command + 1, &end, 10);
    char mode = *end | 0x20; // lower case
    if (command[1] == 0)
    {
      for (uint8_t i = 0; i < EXTRA_SOUND_COUNT; i++)
      {
        if (extraSoundAvailable(i))
          printExtraSound(i);
      }
    }
    else if (end != command + 1 && number >= 1 && number <= (long)EXTRA_SOUND_COUNT && extraSoundAvailable(number - 1) &&
             (mode == 'y' || mode == 'n' || mode == 'a') && end[1] == 0)
    {
      extraSoundMode[number - 1] = mode == 'y' ? EXTRA_ON : (mode == 'n' ? EXTRA_OFF : EXTRA_ORIGINAL);
      extraSoundsChanged = true;
      settingsChanged = true;
      printExtraSound(number - 1);
    }
    else
    {
      Serial.printf("Unknown extra sound. Type o for the list, then for example o5y (always on), o5n (always off) or o5a (original)\n");
    }
  }
  else if (strcmp(command, "s") == 0 || strcmp(command, "S") == 0)
  {
    saveSettings();
  }
  else if (strcmp(command, "reset") == 0)
  {
    resetSettings();
  }
#if defined WIFI_CONFIG
  else if (strcmp(command, "w") == 0 || strcmp(command, "W") == 0)
  {
    if (wifiConfigActive)
      stopWifiConfig();
    else
      startWifiConfig();
  }
#endif
  else if (strcmp(command, "i") == 0 || strcmp(command, "I") == 0)
  {
    printThrottleInfo();
  }
  else if (strcmp(command, "x") == 0 || strcmp(command, "X") == 0)
  {
    serialTestActive = false;
    serialTestDemoStep = -1;
    stopHorn();
#if defined WIFI_CONFIG
    songStopRequest = true;
#endif
    Serial.printf("Test stopped\n");
  }
  else
  {
    printSerialTestMenu();
  }
}

// Called in loop()
void serialTestMenu()
{
  static char command[8];
  static uint8_t length = 0;
  static unsigned long lastCharMillis;

  while (Serial.available() > 0)
  {
    char c = Serial.read();
    lastCharMillis = millis();
    if (c == '\n' || c == '\r')
    {
      lastCharMillis -= 1000; // command is complete
      break;
    }
    if (c != ' ' && length < sizeof(command) - 1)
      command[length++] = c;
    if (length == 1 && strchr("tTlLdDiIxXsSwW?", c))
    {
      lastCharMillis -= 1000; // single character commands don't need enter
      break;
    }
  }

  // Also works, if the terminal is sending every character immediately, or without line ending
  if (length > 0 && millis() - lastCharMillis >= 1000)
  {
    command[length] = 0;
    length = 0;
    serialTestCommand(command);
  }

#if defined WIFI_CONFIG
  char wifiCommand[COMMAND_LENGTH];
  while (wifiCommands != NULL && xQueueReceive(wifiCommands, wifiCommand, 0) == pdTRUE)
    serialTestCommand(wifiCommand);
#endif

  if (serialTestDemoStep >= 0 && millis() - serialTestDemoMillis > serialTestDemo[serialTestDemoStep].duration)
  {
    serialTestDemoMillis = millis();
    serialTestDemoStep++;
    setSerialTestThrottle(serialTestDemo[serialTestDemoStep].throttle);
    if (serialTestDemo[serialTestDemoStep].duration == 0)
    {
      serialTestDemoStep = -1;
      Serial.printf("Demo done, the engine stops after %i s\n", (int)(engineOffDelay / 1000));
    }
  }
}

// Returns false, if the test is not active
static bool readSerialTestThrottle(uint16_t &width)
{
  if (!serialTestActive)
    return false;

  int offset = 0;
  if (autoZeroDone && serialTestThrottle != 0) // always neutral during auto zero calibration
  {
    offset = pulseNeutral + abs(serialTestThrottle) * (pulseSpan - pulseNeutral) / 100;
    if (serialTestThrottle < 0)
      offset = -offset;
  }
  width = 1500 + offset;
  return true;
}

// =======================================================================================================
// PWM INPUTS (throttle and horn button)
// =======================================================================================================

struct PwmInput
{
  uint8_t pin;
  volatile uint16_t pulseMicros;        // Width of the last valid pulse
  volatile unsigned long pulseMillis;   // Time of the last valid pulse
  volatile unsigned long risingEdgeMicros;
  volatile bool risingEdgeValid;
};

static PwmInput throttleInput = {THROTTLE_PWM_PIN};
#if defined HORN_PWM_PIN
static PwmInput hornInput = {HORN_PWM_PIN};
#endif

static void IRAM_ATTR pwmInterrupt(void *parameter)
{
  PwmInput *input = (PwmInput *)parameter;
  unsigned long now = micros();

  if (digitalRead(input->pin))
  {
    input->risingEdgeMicros = now;
    input->risingEdgeValid = !soundLoading; // The time is wrong, if the interrupt was delayed by writing to the flash memory
  }
  else
  {
    unsigned long width = now - input->risingEdgeMicros;
    if (width > 500 && width < 2500 && input->risingEdgeValid && !soundLoading)
    { // Only take valid signals! (same range as in the original PWM mode)
      input->pulseMicros = width;
      input->pulseMillis = millis();
    }
  }
}

// Returns the pulse width, or 0, if there was no valid pulse within "pwmFailsafeTimeout"
static uint16_t readPwmInput(PwmInput &input)
{
  noInterrupts();
  uint16_t pulse = input.pulseMicros;
  unsigned long pulseMillis = input.pulseMillis;
  interrupts();
  return millis() - pulseMillis > pwmFailsafeTimeout ? 0 : pulse;
}

void setupPwmInputs()
{
  pinMode(THROTTLE_PWM_PIN, INPUT_PULLDOWN); // no random pulses, if the wire is disconnected
  attachInterruptArg(digitalPinToInterrupt(THROTTLE_PWM_PIN), pwmInterrupt, &throttleInput, CHANGE);
  Serial.printf("Throttle PWM input: GPIO%i\n", THROTTLE_PWM_PIN);
#if defined HORN_PWM_PIN
  pinMode(HORN_PWM_PIN, INPUT_PULLUP); // GPIO8 has to be high, if the ESP32-C3 is in upload mode
  attachInterruptArg(digitalPinToInterrupt(HORN_PWM_PIN), pwmInterrupt, &hornInput, CHANGE);
  Serial.printf("Horn pin PWM input: GPIO%i\n", HORN_PWM_PIN);
#endif
}

// Called in loop(): a short press of the button on the horn pin is playing the horn, a long one is ignored
// Working with every button or switch channel: released in the center (1500us), or at one of the ends (1000 or 2000us)
void hornButton()
{
#if defined HORN_PWM_PIN
  static int8_t lastPosition = 0;      // 1 = > 1500us, 0 = center, -1 = < 1500us
  static int8_t startPosition = 0;     // Position before the button was pressed
  static int8_t pressedPosition = 0;   // End position, which was reached while pressing the button, 0 = none
  static int8_t releasedPosition = 2;  // Position of the released button, 2 = unknown
  static bool shortPress = false;      // Pressed after a pause
  static bool released = false;        // Short press done
  static unsigned long positionMillis = millis(); // Time of the last position change
  static unsigned long pressMillis = 0;           // Time, when the button was pressed

  unsigned long now = millis();
  uint16_t pulse = readPwmInput(hornInput);
  hornPulseWidth = pulse;
  if (pulse == 0)
  { // No signal
    lastPosition = 0;
    hornPressed = 0;
    shortPress = released = false;
    positionMillis = now;
    return;
  }

  int offset = (int)pulse - 1500;
  int8_t position = offset > hornTapThreshold ? 1 : (offset < -hornTapThreshold ? -1 : 0);
  unsigned long duration = now - positionMillis;

  if (position != lastPosition)
  {
    if (released)
    { // Only bouncing, still pressed
      released = false;
      shortPress = true;
    }
    if (duration >= hornTapRest)
    { // Pressed
      shortPress = true;
      startPosition = lastPosition;
      pressedPosition = 0;
      pressMillis = now;
    }
    if (shortPress && position == startPosition)
    { // Released. A single wrong pulse is ignored
      shortPress = false;
      released = (pressedPosition != 0 && now - pressMillis >= 30 && now - pressMillis <= hornTapTime);
    }
    else if (position != 0)
    {
      if (pressedPosition == -position)
        shortPress = false; // Up, then directly down
      pressedPosition = position;
    }
    lastPosition = position;
    positionMillis = now;
  }
  else
  {
    if (released && duration >= 50)
    { // Still released
      released = false;
      playHorn();
    }
    // Released position: center, or the first end position, if the channel has no center position
    if (duration >= hornTapRest && (position == 0 || releasedPosition == 2))
      releasedPosition = position;
  }
  hornPressed = (releasedPosition == 2 || position == releasedPosition) ? 0 : position;
#endif
}

// Fades in and out within 0.4s
static uint16_t fadeLevel(uint16_t level, bool on)
{
  if (on)
    return level < 100 ? level + 1 : 100;
  return level > 0 ? level - 1 : 0;
}

// Called in loop(): additional sounds, which are using other channels in the original version, are derived from throttle and horn pin
void vehicleSounds()
{
  static unsigned long lastMillis;
  static uint8_t lastGear = 0;
  static uint32_t averageThrottle = 0; // x 64
  static unsigned long rattleMillis;
  if (millis() - lastMillis < 4)
    return;
  lastMillis = millis();
  const C3Engine &engine = *currentEngine;
#if VEHICLE_CLASS == CLASS_ALL
  voiceComments(hornVolume > 0);
#endif

  // Jake brake: throttle released or braking, while the engine is still fast
  jakeBrakeRequest = engine.jakeBrake && engineRunning && currentRpm > engine.jakeBrakeMinRpm && (escIsBraking || currentThrottle < engineStartThrottle);

  // Gear shifting: simulated automatic transmission, changing the direction is triggering it as well, see "gearboxDetection()"
  if (selectedAutomaticGear != lastGear)
  {
    lastGear = selectedAutomaticGear;
    shiftingTrigger = true;
  }
  if (!engineRunning)
    shiftingTrigger = false;

  // Tire squeal: braking (full throttle in the opposite direction), see "mapThrottle()"
  int32_t squeal = tireSquealVolume;
  averageThrottle += currentThrottle - averageThrottle / 64; // reacts within 0.25s
  const uint8_t vehicleClass = classNumber(selectedClass);
  int32_t launch = (int32_t)currentThrottle - (int32_t)(averageThrottle / 64);
  if ((vehicleClass == CLASS_BASHER || vehicleClass == CLASS_DRIFTER) && launch > 200) // accelerating hard
    squeal = max(squeal, (int32_t)map(launch, 200, 450, 50, 100));
  if (vehicleClass == CLASS_DRIFTER && currentThrottle > 350) // spinning wheels
    squeal = max(squeal, (int32_t)map(currentThrottle, 350, 500, 0, 80));
  if (!engineRunning)
    squeal = 0;
  squeal = constrain(squeal, 0, 100);
  squealLevel = squeal > squealLevel ? squeal : (squealLevel > 0 ? squealLevel - 1 : 0);

  // Tracks: volume and rattling interval depending on speed
  uint16_t tracks = (engine.tracks && engineRunning && currentSpeed > 1) ? map(currentSpeed, 1, 500, 10, 100) : 0;
  tracksLevel = tracks;
  if (tracks > 0 && millis() - rattleMillis > (unsigned long)map(tracks, 0, 100, engine.trackIntervalMax, engine.trackIntervalMin))
  {
    rattleMillis = millis();
    trackRattleStart = true;
  }

  // Hydraulics (CLASS_MACHINE only): boom or bucket, while the horn button is held. The pump is driven by the engine
  hydraulicPumpLevel = fadeLevel(hydraulicPumpLevel, engineRunning && hornPressed != 0);
  hydraulicFlowLevel = fadeLevel(hydraulicFlowLevel, engineRunning && hornPressed < 0);

  // Optional winch sound, not depending on the engine. Machines with hydraulics are already using the horn pin
  winchLevel = fadeLevel(winchLevel, winchSoundEnabled && hornPressed != 0 && !engine.hydraulicPump);
}

// Returns false, if there was no valid pulse within "pwmFailsafeTimeout" and the serial test is not active (the pulse width is not changed in this case)
bool readThrottlePwm(uint16_t &width)
{
  uint16_t pulse = readPwmInput(throttleInput);
  if (pulse == 0)
    return readSerialTestThrottle(width);

  if (serialTestActive)
  {
    serialTestActive = false;
    serialTestDemoStep = -1;
    Serial.printf("Receiver signal detected, test stopped. Restart the ESP32 in order to calibrate the neutral position\n");
  }

  width = pulse;
  return true;
}

#if defined WIFI_CONFIG
#include "wifiConfigC3.h"
#endif
