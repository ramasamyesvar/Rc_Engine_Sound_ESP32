/* Voice comments of the sound only version for ESP32-C3 (CLASS_ALL only)

   A comment is played, if something happens, see VoiceEvent and "voiceComments()".
   The comments are WAV files in "tools/voices", see "tools/makeVoices.py". They are decompressed while playing, so there is no waiting time.
*/

// Same order as VOICE_EVENTS in "tools/makeC3SoundBank.py"
enum VoiceEvent : uint8_t
{
  VOICE_START,
  VOICE_LAUNCH, // Sudden full throttle
  VOICE_FAST,
  VOICE_CRUISE,
  VOICE_BRAKE,
  VOICE_REVERSE,
  VOICE_CLIMB, // Slowly forward
  VOICE_STUCK, // Rocking forward and backward
  VOICE_FREE,  // ... and driving again
  VOICE_IDLE,
  VOICE_HORN, // Horn is finished
  VOICE_STOP,
  VOICE_EVENTS,
  VOICE_ANY = VOICE_EVENTS
};

enum VoiceMode : uint8_t
{
  VOICE_OFF,
  VOICE_SOMETIMES, // About every second time, min. 20 s in between
  VOICE_OFTEN,     // Always, min. 5 s in between
  VOICE_MODES
};
static const char *const voiceModeNames[VOICE_MODES] = {"off", "sometimes", "often"};

static volatile uint8_t voiceMode = VOICE_COMMENTS;
static volatile int16_t voiceRequest = -1; // Index in c3Voices, -1 = no request

// Decompresses the sound while playing. Only used in i2sAudioTask
struct VoicePlayer
{
  SoundCodec::Decoder *decoder = NULL;
  int8_t buffer[SoundCodec::MAX_HOP];
  uint32_t length = 0, position = 0;

  bool start(uint16_t number)
  {
    length = position = 0;
    if (decoder == NULL)
      decoder = new (std::nothrow) SoundCodec::Decoder; // Not released again
    if (decoder == NULL)
      return false;
    decoder->begin((const uint8_t *)c3Sounds[number].data, c3Sounds[number].count, c3Probabilities);
    length = decoder->read(buffer);
    return true;
  }

  bool finished() const
  {
    return position >= length;
  }

  int32_t next16()
  {
    int32_t sample = buffer[position++] * 256;
    if (position >= length)
    {
      length = decoder->read(buffer);
      position = 0;
    }
    return sample;
  }
};

static uint32_t randomValue()
{
  static uint32_t value = 0;
  value = (value + micros()) * 1664525 + 1013904223;
  return value >> 8;
}

// Selects one of the comments of an event, but not the same one again
static void playVoice(uint8_t event)
{
  static int16_t lastVoices[VOICE_EVENTS + 1]; // Index + 1
  const int16_t lastVoice = lastVoices[event] - 1;
  int16_t selected = -1, same = -1;
  uint8_t count = 0;

  for (int16_t i = 0; i < C3_VOICE_COUNT; i++)
  {
    if (event != VOICE_ANY && c3Voices[i].event != event)
      continue;
    if (i == lastVoice)
    {
      same = i;
      continue;
    }
    if (randomValue() % ++count == 0)
      selected = i;
  }
  if (selected < 0)
    selected = same; // There is only one
  if (selected < 0)
    return;
  lastVoices[event] = selected + 1;
  voiceRequest = selected;
  Serial.printf("Voice: %s\n", c3Voices[selected].text);
}

// Detects, that something is the case for a certain time. Only once, until it is not the case anymore
struct VoiceTimer
{
  unsigned long startMillis = 0;
  bool active = false, done = false;

  bool check(bool condition, unsigned long duration)
  {
    if (!condition)
    {
      active = done = false;
      return false;
    }
    if (!active)
    {
      active = true;
      startMillis = millis();
    }
    if (done || millis() - startMillis < duration)
      return false;
    done = true;
    return true;
  }
};

// Called in loop() every 4 ms, see "vehicleSounds()"
static void voiceComments(bool hornPlaying)
{
  static uint8_t lastState = OFF;
  static bool lastHorn = false;
  static unsigned long commentMillis = 0; // Last comment
  static VoiceTimer fast, cruise, climb, reverse, idle, freed;
  static uint16_t maxThrottle = 0; // Highest throttle within the last 0.5 s
  static unsigned long maxThrottleMillis, lowThrottleMillis;
  static bool launched = false;
  static int8_t lastDirection = 0; // 1 = forward, -1 = reverse
  static unsigned long directionMillis;
  static uint8_t directionChanges = 0;
  static unsigned long stuckMillis = 0; // 0 = not stuck

  const unsigned long now = millis();
  const uint8_t state = engineState;
  const bool running = state == RUNNING;
  const uint16_t throttle = running ? currentThrottle : 0; // 0 - 500, forward and reverse
  const bool forward = !escInReverse;
  int8_t event = -1;

  if (idle.check(running && throttle <= engineStartThrottle, 9000))
    event = VOICE_IDLE;
  if (cruise.check(forward && throttle >= 170 && throttle < 400, 8000))
    event = VOICE_CRUISE;
  if (climb.check(forward && throttle >= 40 && throttle < 170, 8000))
    event = VOICE_CLIMB;
  if (reverse.check(!forward && throttle >= 40, 700))
    event = VOICE_REVERSE;
  if (fast.check(throttle >= 400, 2000))
    event = VOICE_FAST;

  // Horn is finished
  if (lastHorn && !hornPlaying)
    event = VOICE_HORN;
  lastHorn = hornPlaying;

  // From neutral to high throttle within 0.4 s
  if (throttle < 60)
  {
    lowThrottleMillis = now;
    launched = false;
  }
  else if (throttle >= 400 && !launched)
  {
    launched = true;
    if (now - lowThrottleMillis < 400)
      event = VOICE_LAUNCH;
  }

  // Throttle suddenly released, or full brake
  if (throttle >= maxThrottle || now - maxThrottleMillis > 500)
  {
    maxThrottle = throttle;
    maxThrottleMillis = now;
  }
  if (running && maxThrottle > 300 && throttle < 50)
  {
    maxThrottle = 0;
    event = VOICE_BRAKE;
  }

  // Stuck: rocking forward and backward, at least 0.5 s in every direction (the horn sequence is faster)
  const int16_t offset = (int16_t)pulseWidth[3] - 1500;
  const int8_t direction = !running ? 0 : (offset > 80 ? 1 : (offset < -80 ? -1 : 0));
  if (direction != 0 && direction != lastDirection)
  {
    unsigned long duration = now - directionMillis;
    directionChanges = (lastDirection != 0 && duration >= 500 && duration < 3500) ? directionChanges + 1 : 0;
    lastDirection = direction;
    directionMillis = now;
    if (directionChanges >= 3)
    {
      event = VOICE_STUCK;
      stuckMillis = now;
    }
  }
  if (!running)
    stuckMillis = 0;
  // ... and moving in one direction for some time afterwards
  if (freed.check(stuckMillis != 0 && direction != 0 && now - directionMillis >= 3500, 1))
  {
    if (now - stuckMillis < 20000)
      event = VOICE_FREE;
    stuckMillis = 0;
  }

  if (state == RUNNING && lastState == STARTING)
    event = VOICE_START;
  else if (state == STOPPING && lastState == RUNNING)
    event = VOICE_STOP;
  lastState = state;

  if (event < 0 || voiceMode == VOICE_OFF)
    return;
  const bool often = voiceMode == VOICE_OFTEN;
  unsigned long pause = event == VOICE_FREE ? 2500 : (often ? 5000 : 20000);
  if (commentMillis != 0 && now - commentMillis < pause)
    return;
  if (!often && event != VOICE_FREE && randomValue() % 2 == 0)
    return;
  commentMillis = now;
  playVoice(event);
}
