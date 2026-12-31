/* Engine sound playback of the sound only version for ESP32-C3

   Same calculations as in "variablePlaybackTimer()" and "fixedPlaybackTimer()" of the original ESP32 version (src.ino), but:
   - the engine sound can be changed while running (the original one is selected with "#include" in "1_Vehicle.h")
   - the available sounds depend on the vehicle class, see "soundClassesC3.h". They are compressed in CLASS_ALL, see "soundCacheC3.h"
   The vehicle in "1_Vehicle.h" is still used for the driving simulation (gears, acceleration etc.)
*/

#include "soundClassesC3.h"
#include "soundCacheC3.h"

// =======================================================================================================
// SOUND PLAYER (8 bit samples)
// =======================================================================================================

struct SoundPlayer
{
  const int8_t *data = NULL;
  uint32_t count = 0;
  uint32_t position = 0;
  uint16_t number = 0;

  void start(uint16_t newNumber)
  {
    number = newNumber;
    position = 0;
    reload();
  }

  // The sound may be at another place now, see "soundCacheC3.h"
  void reload()
  {
    data = soundData(number);
    count = data ? c3Sounds[number].count : 0;
  }

  bool finished() const
  {
    return position >= count;
  }

  // Returns the next sample (-128 to 127), or the last one, if the sound is finished
  int32_t next()
  {
    if (position < count)
      return data[position++];
    return count ? data[count - 1] : 0;
  }

  // -32768 to 32512
  int32_t next16()
  {
    return next() * 256;
  }
};

// =======================================================================================================
// ENGINE SELECTION
// =======================================================================================================

// CLASS_ALL contains all vehicle classes, otherwise there is only one
#define C3_CLASS_COUNT (sizeof(c3Classes) / sizeof(c3Classes[0]))
#if VEHICLE_CLASS == CLASS_ALL
static volatile uint8_t selectedClass = DEFAULT_CLASS;
static_assert(DEFAULT_CLASS < C3_CLASS_COUNT, "Unknown DEFAULT_CLASS, see 0_generalSettings.h");
#define classNumber(index) (index) // CLASS_...
#else
static constexpr uint8_t selectedClass = 0;
#define classNumber(index) VEHICLE_CLASS
#endif

static volatile uint8_t selectedEngine = 1; // Number in the selected class, 1 = first
static volatile uint8_t selectedHorn = 1;
static volatile uint8_t engineRow = 1; // Number in c3Engines, see "updateSelection()"
static volatile uint8_t hornRow = 1;   // Number in c3Horns

static uint8_t engineRowOf(uint8_t number)
{
  const C3Class &group = c3Classes[selectedClass];
  return group.engines ? group.engines[number - 1] : number;
}

static uint8_t hornRowOf(uint8_t number)
{
  const C3Class &group = c3Classes[selectedClass];
  return group.horns ? group.horns[number - 1] : number;
}

// Engine and horn of the selected class
static inline const C3Engine &engineOfClass(uint8_t number)
{
  return c3Engines[engineRowOf(number) - 1];
}

static inline const C3Horn &hornOfClass(uint8_t number)
{
  return c3Horns[hornRowOf(number) - 1];
}

// Has to be called after changing the class, the engine or the horn
static void updateSelection()
{
  selectedEngine = constrain(selectedEngine, 1, c3Classes[selectedClass].engineCount);
  selectedHorn = constrain(selectedHorn, 1, c3Classes[selectedClass].hornCount);
  engineRow = engineRowOf(selectedEngine);
  hornRow = hornRowOf(selectedHorn);
}

static volatile bool engineRestartRequest = false; // Play the start sound, if the engine is on
static volatile bool enginePreviewRequest = false; // Switch the engine on without throttle, see "engineOnOff()"
static uint8_t activeEngine = 0;                   // Number in c3Engines, only used in i2sAudioTask, 0 = not initialized
static C3Engine activeSounds;                      // Selected engine, including the settings of the extra sounds
static const C3Engine *currentEngine = &c3Engines[0];

// Extra sounds, which can be switched on or off for all engines. "Original" = only, if the vehicle file of the selected engine contains the sound
enum ExtraSoundMode : uint8_t
{
  EXTRA_ORIGINAL,
  EXTRA_ON,
  EXTRA_OFF
};

struct ExtraSound
{
  const char *name;
  uint16_t C3Engine::*sound;
  uint16_t C3Engine::*settings[3]; // Volume etc., belonging to this sound
};

// The order is used for the saved settings, so add new ones at the end
static const ExtraSound extraSounds[] = {
    {"Air brake", &C3Engine::brake, {&C3Engine::brakeVolume}},
    {"Parking brake", &C3Engine::parkingBrake, {&C3Engine::parkingBrakeVolume}},
    {"Jake brake", &C3Engine::jakeBrake, {&C3Engine::jakeBrakeVolume, &C3Engine::jakeBrakeIdleVolume, &C3Engine::jakeBrakeMinRpm}},
    {"Gear shifting", &C3Engine::shifting, {&C3Engine::shiftingVolume}},
    {"Reverse beep", &C3Engine::reversing, {&C3Engine::reversingVolume}},
    {"Turbo", &C3Engine::turbo, {&C3Engine::turboVolume, &C3Engine::turboIdleVolume}},
    {"Turbo blow-off", &C3Engine::wastegate, {&C3Engine::wastegateVolume, &C3Engine::wastegateIdleVolume}},
    {"Fan", &C3Engine::fan, {&C3Engine::fanVolume, &C3Engine::fanIdleVolume, &C3Engine::fanStartPoint}},
    {"Supercharger", &C3Engine::charger, {&C3Engine::chargerVolume, &C3Engine::chargerIdleVolume, &C3Engine::chargerStartPoint}},
    {"Tire squeal", &C3Engine::squeal, {&C3Engine::squealVolume}}};
#define EXTRA_SOUND_COUNT (sizeof(extraSounds) / sizeof(extraSounds[0]))

static volatile uint8_t extraSoundMode[EXTRA_SOUND_COUNT]; // see ExtraSoundMode
static volatile bool extraSoundsChanged = false;

static bool extraSoundAvailable(uint8_t number)
{
  return c3AlwaysOn.*extraSounds[number].sound != 0;
}

static SoundPlayer idlePlayer, revPlayer, startPlayer, turboPlayer, fanPlayer, chargerPlayer;     // Variable speed
static SoundPlayer knockPlayer, wastegatePlayer, brakePlayer, parkingBrakePlayer, reversingPlayer; // Fixed speed
static SoundPlayer jakeBrakePlayer;                                                               // Variable speed
static SoundPlayer shiftingPlayer, squealPlayer, tracksPlayer, trackRattlePlayer, hydraulicPumpPlayer, hydraulicFlowPlayer, winchPlayer; // Fixed speed
static SoundPlayer hornPlayer; // see "soundOnlyC3.h"

// Volume of the additional sounds (0 - 100%), calculated in "vehicleSounds()"
static volatile uint16_t squealLevel = 0;
static volatile uint16_t tracksLevel = 0;
static volatile uint16_t hydraulicPumpLevel = 0;
static volatile uint16_t hydraulicFlowLevel = 0;
static volatile uint16_t winchLevel = 0;
static volatile boolean trackRattleStart = false;
static volatile bool winchSoundEnabled = WINCH_SOUND;

// Settings of an engine, with the extra sounds switched on or off
static void selectExtraSounds(C3Engine &engine, const C3Engine &original)
{
  engine = original;
  for (uint8_t i = 0; i < EXTRA_SOUND_COUNT; i++)
  {
    const ExtraSound &extra = extraSounds[i];
    if (extraSoundMode[i] == EXTRA_OFF)
    {
      engine.*extra.sound = 0;
    }
    else if (extraSoundMode[i] == EXTRA_ON && engine.*extra.sound == 0 && extraSoundAvailable(i))
    {
      engine.*extra.sound = c3AlwaysOn.*extra.sound;
      for (auto setting : extra.settings)
      {
        if (setting)
          engine.*setting = c3AlwaysOn.*setting;
      }
    }
  }
  if (engine.brake && !original.brake)
  { // Not the same air brake for every engine
    engine.brake = engine.otherBrake;
    engine.brakeVolume = engine.otherBrakeVolume;
  }
}

#if VEHICLE_CLASS == CLASS_ALL
// Sounds of the selected engine and horn, see "soundCacheC3.h"
static uint8_t neededSounds(uint16_t *numbers)
{
  static constexpr uint16_t C3Engine::*const fields[] = {
      &C3Engine::idle, &C3Engine::rev, &C3Engine::start, &C3Engine::knock, &C3Engine::turbo, &C3Engine::charger, &C3Engine::fan, &C3Engine::wastegate,
      &C3Engine::brake, &C3Engine::parkingBrake, &C3Engine::reversing, &C3Engine::jakeBrake, &C3Engine::shifting, &C3Engine::squeal, &C3Engine::tracks,
      &C3Engine::trackRattle, &C3Engine::hydraulicPump, &C3Engine::hydraulicFlow};
  static_assert(sizeof(fields) / sizeof(fields[0]) + 2 <= MAX_NEEDED_SOUNDS, "MAX_NEEDED_SOUNDS is too small");

  C3Engine engine;
  uint8_t count = 0;
  selectExtraSounds(engine, c3Engines[engineRow - 1]);
  for (auto field : fields)
  {
    if (engine.*field)
      numbers[count++] = engine.*field;
  }
  numbers[count++] = c3Horns[hornRow - 1].sound;
  if (winchSoundEnabled)
    numbers[count++] = C3_WINCH_SOUND;
  return count;
}

// Called in i2sAudioTask before every buffer. Returns false, if sounds have to be unpacked
static bool soundsAvailable()
{
  static uint64_t lastSelection = 0; // Everything has to be checked again after changes only
  uint64_t selection = engineRow << 16 | hornRow << 8 | (winchSoundEnabled ? 1 : 0);
  for (uint8_t i = 0; i < EXTRA_SOUND_COUNT; i++)
    selection = selection << 2 | extraSoundMode[i];
  if (selection == lastSelection)
    return true;
  lastSelection = 0;

  uint16_t numbers[MAX_NEEDED_SOUNDS];
  uint8_t count = neededSounds(numbers);
  for (uint8_t i = 0; i < count; i++)
  {
    if (!soundAvailable(numbers[i]))
      return false;
  }
  lastSelection = selection;
  return true;
}
#endif

// Selected engine, with the extra sounds switched on or off
static void updateExtraSounds()
{
  selectExtraSounds(activeSounds, c3Engines[activeEngine - 1]);
  currentEngine = &activeSounds;
  const C3Engine &engine = *currentEngine;

  // These variables are used in "mapThrottle()" as well
  turboIdleVolumePercentage = engine.turboIdleVolume;
  chargerIdleVolumePercentage = engine.chargerIdleVolume;
  chargerStartPoint = engine.chargerStartPoint;
  fanIdleVolumePercentage = engine.fanIdleVolume;
  fanStartPoint = engine.fanStartPoint;
  wastegateIdleVolumePercentage = engine.wastegateIdleVolume;
  jakeBrakeIdleVolumePercentage = engine.jakeBrakeIdleVolume;

  turboPlayer.start(engine.turbo);
  fanPlayer.start(engine.fan);
  chargerPlayer.start(engine.charger);
  wastegatePlayer.start(engine.wastegate);
  brakePlayer.start(engine.brake);
  parkingBrakePlayer.start(engine.parkingBrake);
  reversingPlayer.start(engine.reversing);
  jakeBrakePlayer.start(engine.jakeBrake);
  shiftingPlayer.start(engine.shifting);
  squealPlayer.start(engine.squeal);
}

#if VEHICLE_CLASS == CLASS_ALL
// Called in i2sAudioTask, after sounds were unpacked
static void reloadPlayers()
{
  static SoundPlayer *const players[] = {&idlePlayer, &revPlayer, &startPlayer, &turboPlayer, &fanPlayer, &chargerPlayer, &knockPlayer, &wastegatePlayer,
                                         &brakePlayer, &parkingBrakePlayer, &reversingPlayer, &jakeBrakePlayer, &shiftingPlayer, &squealPlayer, &tracksPlayer,
                                         &trackRattlePlayer, &hydraulicPumpPlayer, &hydraulicFlowPlayer, &winchPlayer, &hornPlayer};
  for (SoundPlayer *player : players)
    player->reload();
}
#endif

// Called in i2sAudioTask between two buffers, so the playback functions below are never interrupted by this function
static void updateSelectedEngine()
{
  if (engineRestartRequest)
  {
    engineRestartRequest = false;
    engineRunning = false;
    engineStart = false;
    engineStop = false;
    engineJakeBraking = false;
    engineState = OFF;
    startPlayer.start(currentEngine->start);
  }

  if (activeEngine == engineRow)
  {
    if (extraSoundsChanged)
    {
      extraSoundsChanged = false;
      updateExtraSounds();
    }
    return;
  }
  activeEngine = engineRow;
  extraSoundsChanged = false;
  updateExtraSounds();
  const C3Engine &engine = *currentEngine;

  // These variables are used in "engineMassSimulation()" and "mapThrottle()" as well
  engineIdleVolumePercentage = engine.engineIdleVolume;
  fullThrottleVolumePercentage = engine.fullThrottleVolume;
  engineRevVolumePercentage = engine.engineRevVolume;
  dieselKnockIdleVolumePercentage = engine.knockIdleVolume;
  dieselKnockStartPoint = engine.knockStartPoint;

  uint32_t engineRate = c3Sounds[engine.idle].rate;
  MAX_RPM_PERCENTAGE = min((uint32_t)engine.maxRpmPercentage, maxPwmRpmPercentage);
  maxSampleInterval = 4000000 / engineRate;
  minSampleInterval = 4000000 / engineRate * 100 / MAX_RPM_PERCENTAGE;
  setFixedTimerPeriod(4000000 / engineRate);

  idlePlayer.start(engine.idle);
  revPlayer.start(engine.rev);
  startPlayer.start(engine.start);
  tracksPlayer.start(engine.tracks);
  trackRattlePlayer.start(engine.trackRattle);
  hydraulicPumpPlayer.start(engine.hydraulicPump);
  hydraulicFlowPlayer.start(engine.hydraulicFlow);
  knockPlayer.start(0);
}

// =======================================================================================================
// VARIABLE SPEED PLAYBACK (engine, turbo, fan, supercharger)
// =======================================================================================================

// Returns the next sample of an endless loop
static inline int32_t nextLoopSample(SoundPlayer &player, uint16_t number)
{
  if (number == 0)
    return 0;
  if (player.finished())
    player.start(number);
  return player.next();
}

void IRAM_ATTR variablePlaybackTimer()
{
  static uint32_t attenuatorMillis = 0;
  static uint32_t lastDieselKnockSample = 0;
  static uint16_t attenuator = 1;
  static uint16_t speedPercentage = 100;
  static int32_t a = 0, c = 0, d = 0, e = 0; // engine, turbo, fan, supercharger
  const C3Engine &engine = *currentEngine;

  switch (engineState)
  {
  case OFF: // Engine off -----------------------------------------------------------------------
    setVariableTimerPeriod(4000000 / c3Sounds[engine.start].rate);
    a = c = d = e = 0;
    if (engineOn)
    {
      engineState = STARTING;
      engineStart = true;
    }
    break;

  case STARTING: // Engine start --------------------------------------------------------------------
    setVariableTimerPeriod(4000000 / c3Sounds[engine.start].rate);

    if (!startPlayer.finished())
    {
      // Engines, which are silent without throttle (steam locomotive), still have a start sound
      a = startPlayer.next() * (engine.engineIdleVolume ? throttleDependentVolume : 100) / 100 * engine.startVolume / 100;
    }
    else
    {
      startPlayer.start(engine.start);
      engineState = RUNNING;
      engineStart = false;
      engineJakeBraking = false;
      engineRunning = true;
      airBrakeTrigger = true;
    }
    break;

  case RUNNING: // Engine running ------------------------------------------------------------------
    setVariableTimerPeriod(engineSampleRate); // depending on RPM

    if (engineJakeBraking && engine.jakeBrake)
    { // Replaces the engine sound, always played until the end
      a = jakeBrakePlayer.next() * rpmDependentJakeBrakeVolume / 100 * engine.jakeBrakeVolume / 100;
      if (jakeBrakePlayer.finished())
      {
        jakeBrakePlayer.start(engine.jakeBrake);
        engineJakeBraking = jakeBrakeRequest;
      }
    }
    else if (!idlePlayer.finished())
    {
      int32_t a1 = idlePlayer.next() * throttleDependentVolume / 100 * engine.idleVolume / 100;

      if (engine.rev)
      { // Mixing idle and rev sound according to the engine RPM
        int32_t a2 = revPlayer.next() * throttleDependentRevVolume / 100 * engine.revVolume / 100;
        int32_t proportion = engine.idleVolumeProportion;
        if (currentRpm > engine.idleEndPoint)
          proportion = 0;
        else if (currentRpm > engine.revSwitchPoint)
          proportion = map(currentRpm, engine.idleEndPoint, engine.revSwitchPoint, 0, engine.idleVolumeProportion);
        a = a1 * proportion / 100 + a2 * (100 - proportion) / 100;
      }
      else
      {
        a = a1;
      }

      // Trigger Diesel ignition "knock" (played in "fixedPlaybackTimer()")
      if (idlePlayer.position - lastDieselKnockSample > idlePlayer.count / engine.knockInterval)
      {
        dieselKnockTrigger = true;
        dieselKnockTriggerFirst = false;
        lastDieselKnockSample = idlePlayer.position;
      }
    }
    else
    { // Both sounds contain the same number of ignition cycles and are starting together
      idlePlayer.start(engine.idle);
      revPlayer.start(engine.rev);
      lastDieselKnockSample = 0;
      dieselKnockTrigger = true;
      dieselKnockTriggerFirst = true;
      engineJakeBraking = jakeBrakeRequest;
    }

    c = nextLoopSample(turboPlayer, engine.turbo) * throttleDependentTurboVolume / 100 * engine.turboVolume / 100;
    d = nextLoopSample(fanPlayer, engine.fan) * throttleDependentFanVolume / 100 * engine.fanVolume / 100;
    e = nextLoopSample(chargerPlayer, engine.charger) * throttleDependentChargerVolume / 100 * engine.chargerVolume / 100;

    if (!engineOn)
    {
      speedPercentage = 100;
      attenuator = 1;
      engineState = STOPPING;
      engineStop = true;
      engineRunning = false;
    }
    break;

  case STOPPING: // Engine stop --------------------------------------------------------------------
    setVariableTimerPeriod(4000000 / c3Sounds[engine.idle].rate * speedPercentage / 100);

    a = nextLoopSample(idlePlayer, engine.idle) * throttleDependentVolume / 100 * engine.idleVolume / 100 / attenuator;
    c = d = e = 0;

    if (millis() - attenuatorMillis > 100)
    { // Fade the engine sound out and make it slower
      attenuatorMillis = millis();
      attenuator++;
      speedPercentage += 20;
    }

    if (attenuator >= 50 || speedPercentage >= 500)
    {
      a = 0;
      speedPercentage = 100;
      parkingBrakeTrigger = true;
      engineState = PARKING_BRAKE;
      engineStop = false;
      idlePlayer.start(engine.idle);
      revPlayer.start(engine.rev);
      lastDieselKnockSample = 0;
    }
    break;

  case PARKING_BRAKE: // Parking brake bleeding air sound after the engine is off ----------------------------
    if (!parkingBrakeTrigger)
      engineState = OFF;
    break;
  }

  variableOutput = constrain((a * 8 / 10 + c / 5 + d / 5 + e / 5) * masterVolume / 100, -128, 127);
}

// =======================================================================================================
// FIXED SPEED PLAYBACK (Diesel knock, blow-off, air brakes, reversing beep, gear shifting, tires, tracks, hydraulics)
// =======================================================================================================

// Endless loop with variable volume (0 - 100%). It always starts with the beginning of the sound
static inline int32_t playLevel(SoundPlayer &player, uint16_t number, int32_t level, int32_t volume)
{
  if (level > 0)
    return nextLoopSample(player, number) * volume / 100 * level / 100;
  if (player.position > 0)
    player.start(number);
  return 0;
}

// Plays a sound once, if triggered
static inline int32_t playOnce(SoundPlayer &player, uint16_t number, volatile boolean &trigger, int32_t volume)
{
  if (!trigger)
    return 0;
  if (number == 0 || player.finished())
  {
    trigger = false;
    player.start(number); // ready for the next time
    return 0;
  }
  return player.next() * volume / 100;
}

// Same as "playOnce()", but with a different speed for every engine, because many of them are using the same sound
static inline int32_t playAirBrake(const C3Engine &engine)
{
  static uint32_t phase = 0; // %
  static int32_t sample = 0;

  if (!airBrakeTrigger)
    return 0;
  if (engine.brake == 0 || brakePlayer.finished())
  {
    airBrakeTrigger = false;
    brakePlayer.start(engine.brake); // ready for the next time
    phase = 0;
    sample = 0;
    return 0;
  }
  for (phase += engine.brakeSpeed; phase >= 100; phase -= 100)
    sample = brakePlayer.next();
  return sample * engine.brakeVolume / 100;
}

// Some ignition pulses are louder, depending on the engine type
static inline bool isLoudKnock(uint8_t pattern, uint8_t cylinder)
{
  switch (pattern)
  {
  case 1: // V8: 1 - 5 - 4 - 2* - 6 - 3 - 7 - 8*
    return cylinder == 4 || cylinder == 8;
  case 2: // V8_MEDIUM
    return cylinder == 5 || cylinder == 1;
  case 3: // V8_468
    return cylinder == 1 || cylinder == 5 || cylinder == 9 || cylinder == 13;
  case 4: // V2
    return cylinder == 1 || cylinder == 2;
  case 5: // R6
    return cylinder == 6;
  case 6: // R6_2
    return cylinder == 6 || cylinder == 3;
  default:
    return true;
  }
}

void IRAM_ATTR fixedPlaybackTimer()
{
  static uint8_t curKnockCylinder = 0;
  int32_t knock = 0;
  const C3Engine &engine = *currentEngine;

  if (dieselKnockTriggerFirst)
  {
    dieselKnockTriggerFirst = false;
    curKnockCylinder = 0;
  }

  if (dieselKnockTrigger)
  {
    dieselKnockTrigger = false;
    curKnockCylinder++; // Count ignition sequence
    knockPlayer.start(engine.knock);
  }

  if (!knockPlayer.finished())
  {
    knock = knockPlayer.next() * engine.knockVolume / 100 * throttleDependentKnockVolume / 100;
    if (engine.knockRpmDependent)
    {
      int32_t rpmVolume = engine.minKnockVolume;
      if (currentRpm > 400)
        rpmVolume = 100;
      else if (currentRpm > engine.knockStartRpm)
        rpmVolume = map(currentRpm, engine.knockStartRpm, 500, engine.minKnockVolume, 100);
      knock = knock * rpmVolume / 100;
    }
    if (!isLoudKnock(engine.knockPattern, curKnockCylinder))
      knock = knock * engine.knockAdaptiveVolume / (engine.knockPattern == 2 ? 75 : 100);
  }

  int32_t b = knock;
  b += playOnce(wastegatePlayer, engine.wastegate, wastegateTrigger, rpmDependentWastegateVolume * engine.wastegateVolume / 100);
  b += playAirBrake(engine);
  b += playOnce(parkingBrakePlayer, engine.parkingBrake, parkingBrakeTrigger, engine.parkingBrakeVolume);

  if (engineRunning && escInReverse)
    b += nextLoopSample(reversingPlayer, engine.reversing) * engine.reversingVolume / 100;
  else if (reversingPlayer.position > 0)
    reversingPlayer.start(engine.reversing); // Always start with the beginning
  b += playOnce(shiftingPlayer, engine.shifting, shiftingTrigger, engine.shiftingVolume);

  int32_t c = playLevel(tracksPlayer, engine.tracks, tracksLevel, engine.tracksVolume);
  c += playOnce(trackRattlePlayer, engine.trackRattle, trackRattleStart, engine.trackRattleVolume * tracksLevel / 100);
  c += playLevel(hydraulicPumpPlayer, engine.hydraulicPump, hydraulicPumpLevel, engine.hydraulicPumpVolume);
  c += playLevel(hydraulicFlowPlayer, engine.hydraulicFlow, hydraulicFlowLevel, engine.hydraulicFlowVolume);
  c += playLevel(winchPlayer, C3_WINCH_SOUND, winchLevel, WINCH_VOLUME_PERCENTAGE);
  c += playLevel(squealPlayer, engine.squeal, squealLevel, engine.squealVolume);

  fixedOutput = constrain((b * 2 / 10 + c) * masterVolume / 100, -128, 127);
}
