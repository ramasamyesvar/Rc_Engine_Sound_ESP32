#!/usr/bin/env python3
"""Generates the sound tables of the sound only ESP32-C3 version (requires Python 3, numpy and a C++ compiler).

You only need to run it, if you want to change the available engines or horns:

    python3 tools/makeC3SoundBank.py

Add --no-voices to leave out the voice comments in tools/voices.

All sound files of this project need about 11MB, but the ESP32-C3 Super Mini only has 4MB flash memory. So there are two possibilities,
selected with VEHICLE_CLASS in src/0_generalSettings.h:

- CLASS_ALL: all vehicles and horns. They are compressed to about 2.5 bit per sample (src/src/soundBankC3.h, see tools/soundEncoder.cpp).
  The selected engine and horn are unpacked to the unused data partition. The vehicle class can be selected on the WiFi page
- One class only: the original, unchanged files in src/vehicles/sounds are used (src/src/soundClassesC3.h, one table per class)

Sounds, which are used by more than one vehicle, are stored only once. The engine settings (volumes, knock pattern, rpm range etc.)
are read from the vehicle files in src/vehicles.
"""

import re
import shutil
import struct
import subprocess
import sys
import tempfile
import wave
from pathlib import Path

import numpy as np

SRC = Path(__file__).resolve().parent.parent / "src"
SOUNDS = SRC / "vehicles" / "sounds"
OUTPUT = SRC / "src" / "soundBankC3.h"
CLASS_OUTPUT = SRC / "src" / "soundClassesC3.h"
CODEC = SRC / "src" / "soundCodecC3.h"
ENCODER = Path(__file__).resolve().parent / "soundEncoder.cpp"
VOICES = Path(__file__).resolve().parent / "voices"
APP_BYTES = 3145728       # "Huge APP" partition
FIRMWARE_BYTES = 1052000  # approximately, without sounds

PACKED_BYTES = 2040000    # CLASS_ALL: size of all compressed sounds. The quality depends on it
CACHE_SECTORS = 224       # CLASS_ALL: size of the data partition for the unpacked sounds (4096 bytes each)
CACHE_HEADER = 16         # Bytes per sound

MAX_HORN_SECONDS = 16.0   # CLASS_ALL: a siren and a melody are longer
HORN_RMS = 55.0           # all horns are about equally loud
VOICE_RATE = 16000        # Hz
VOICE_RMS = 34.0          # all voice comments are about equally loud
VOICE_EVENTS = ["start", "launch", "fast", "cruise", "brake", "reverse", "climb", "stuck", "free", "idle", "horn", "stop"]  # same order as VoiceEvent in voiceC3.h

# Number 1 is the default engine of CLASS_ALL. New engines have to be added at the end, because the selected number is saved in the ESP32
ENGINES = [
    # group, name, vehicle file
    ("Off-road", "Defender V8 crawler", "DefenderV8CrawlerAutomatic"),
    ("Off-road", "Defender V8", "DefenderV8Automatic"),
    ("Off-road", "Defender V8 open pipes", "DefenderV8OpenPipeAutomatic"),
    ("Off-road", "Defender Td5 Diesel", "DefenderTd5"),
    ("Off-road", "Defender LS3 V8", "Defender62LS3"),
    ("Off-road", "Jeep Rubicon 392 V8", "JeepWranglerRubicon392V8"),
    ("Off-road", "Jeep Rubicon 392 V8, more bass", "JeepWranglerRubicon392V8_2"),
    ("Off-road", "Jeep Trackhawk V8", "JeepGrandCherokeeTrackhawk"),
    ("Off-road", "Landcruiser FJ40 petrol", "LandcruiserFJ40"),
    ("Off-road", "Landcruiser FJ40 Diesel", "LandcruiserFJ40Diesel"),
    ("Off-road", "Landcruiser / Hilux Diesel", "LandcruiserFJ40Diesel2"),
    ("Off-road", "Unimog U1000", "UnimogU1000"),
    ("Cars and pickups", "Ford Mustang V8 1965", "1965FordMustangV8"),
    ("Cars and pickups", "Ford Powerstroke Diesel", "FordPowerstroke"),
    ("Cars and pickups", "RAM 2500 Cummins 12V", "RAM2500_Cummins12V"),
    ("Cars and pickups", "GMC Sierra V8", "GMCsierra"),
    ("Cars and pickups", "Chevy 468 big block V8", "Chevy468"),
    ("Cars and pickups", "Chevy Nova V8", "ChevyNovaCoupeV8"),
    ("Cars and pickups", "Chevy Nova V8, version 2", "ChevyNovaCoupeV8_P407"),
    ("Cars and pickups", "VW Beetle", "VwBeetle"),
    ("Cars and pickups", "Jaguar XJS V12", "JaguarXJS"),
    ("Cars and pickups", "MGB GT V8", "MGBGtV8"),
    ("Cars and pickups", "Ferrari LaFerrari V12", "LaFerrari"),
    ("Cars and pickups", "Harley Davidson V2", "HarleyDavidsonFXSB"),
    ("US trucks", "Kenworth CAT 3408", "KenworthW900ACAT3408"),
    ("US trucks", "Kenworth CAT 3408, more bass", "KenworthW900ACAT3408new"),
    ("US trucks", "Kenworth CAT 3408 open pipes", "CAT3408OpenPipes"),
    ("US trucks", "Kenworth Detroit 8V71", "KenworthW900ADetroit8V71"),
    ("US trucks", "Kenworth Cummins 335", "KenworthCummins335"),
    ("US trucks", "Peterbilt Detroit 8V92", "PeterbiltDetroit8v92"),
    ("US trucks", "Freightliner Cummins 350", "FreightlinerCummins350"),
    ("US trucks", "Mack Super Liner", "MackSuperLiner"),
    ("US trucks", "Cabover CAT 3408", "CaboverCAT3408"),
    ("US trucks", "US fire truck", "US_Firetruck"),
    ("European trucks", "Scania 143 V8", "Scania143"),
    ("European trucks", "Scania V8", "ScaniaV8"),
    ("European trucks", "Scania V8 1000 hp", "1000HpScaniaV8"),
    ("European trucks", "Scania V8 50 ton", "ScaniaV8_50ton"),
    ("European trucks", "Volvo FH16 750", "VolvoFH16_750"),
    ("European trucks", "Volvo FH16 open pipes", "VolvoFH16_OpenPipe"),
    ("European trucks", "Mercedes Actros 1836", "MercedesActros1836"),
    ("European trucks", "Mercedes Actros V6 race", "MercedesActrosV6"),
    ("European trucks", "Mercedes SK 1838 V8", "MercedesSK_1838_V8"),
    ("European trucks", "Mercedes SK 1935 V8", "MercedesSK_1935_V8"),
    ("European trucks", "MAN TGX V8", "ManTgx"),
    ("European trucks", "Magirus Deutz 256 V8", "MagirusDeutz256"),
    ("European trucks", "Magirus Mercur V6", "MagirusMercur125"),
    ("European trucks", "Saurer 2DM", "Saurer2DM"),
    ("Military", "M35 deuce and a half", "M35"),
    ("Military", "MAN KAT V8", "ManKat"),
    ("Military", "Tatra 813 V12", "Tatra813new"),
    ("Military", "Tatra 813 V12, old version", "Tatra813"),
    ("Military", "Ural 4320 Diesel", "Ural4320"),
    ("Military", "Ural 375D V8", "Ural375D"),
    ("Military", "Ural 375D V8, new version", "URAL375"),
    ("Military", "GAZ-66 V8", "GAZ66"),
    ("Military", "IS-3 tank V12", "IS3"),
    ("Tractors and machines", "CAT 980 wheel loader", "CAT980"),
    ("Tractors and machines", "Volvo L120H wheel loader", "VolvoL120H"),
    ("Tractors and machines", "Rough terrain crane Cummins", "RoughTerrainCrane_Cummins"),
    ("Tractors and machines", "CAT 323 excavator", "Caterpillar323Excavator"),
    ("Tractors and machines", "CAT 323 excavator, new version", "Caterpillar323ExcavatorNew"),
    ("Tractors and machines", "Volvo EC550EL excavator", "Volvo_EC550ElExcavator"),
    ("Tractors and machines", "Pingon 14C excavator", "Pingon14CExcavator"),
    ("Tractors and machines", "Benford 3 ton dumper", "Benford3TonDumper"),
    ("Tractors and machines", "Kirovets K700 tractor", "KirovetsK700"),
    ("Tractors and machines", "Ferguson TEA20 tractor", "FergusonTEA20"),
    ("Tractors and machines", "Generic 6 cylinder Diesel", "generic6zylDiesel"),
    ("Others", "Union Pacific Diesel locomotive", "UnionPacific2002"),
    ("Others", "Adler steam locomotive", "Adler"),
    ("Others", "Messerschmitt Bf 109", "MesserschmittBf109"),
]

# Same engine sound as the CAT 980
MORE_ENGINES = [("Tractors and machines", "CAT D6 dozer", "CaterpillarD6Dozer")]

# New horns have to be added at the end, because the selected number is saved in the ESP32
HORNS = [
    # group, name, sound file
    ("Melodies", "La Cucaracha", "la_cucaracha_1"),
    ("Melodies", "Dixie", "DixieHorn"),
    ("Melodies", "Cavalry charge", "la_carica_1"),
    ("Melodies", "River Kwai march", "river_kwai_1"),
    ("Melodies", "Tequila", "Tequila_1"),
    ("Melodies", "Oh Susannah", "susannah_1"),
    ("Melodies", "Star Trek", "startrek_1"),
    ("Car horns", "Jeep horn", "JEEP_HORN_2_1"),
    ("Train and truck horns", "Train horn", "HornblastersOUTLAWTrainHornLong"),
    ("Train and truck horns", "Two tone truck horn", "2ToneTruckHorn"),
    ("Train and truck horns", "American truck horn", "westinghouseHorn"),
    ("Car horns", "Old car horn", "OldCarHorn"),
    ("Car horns", "Car horn", "CarHorn"),
    ("Melodies", "Brasil", "brasil_1"),
    ("Melodies", "In the summertime", "in_the_summertime_1"),
    ("Melodies", "Marseillaise", "marseillaise_1"),
    ("Melodies", "Swiss psalm", "SwissPsalm"),
    ("Melodies", "British anthem", "BritishNationalAnthemSiren"),
    ("Melodies", "Bond", "Bond"),
    ("Melodies", "Post bus horn", "PostAutoHorn"),
    ("Melodies", "Alphorn", "Alphorn"),
    ("Train and truck horns", "Train horn 2", "TrainHorn"),
    ("Train and truck horns", "Train horn, short", "HornblastersOUTLAWTrainHornShort"),
    ("Train and truck horns", "Scania train horn", "ScaniaV8trainHorn"),
    ("Train and truck horns", "Truck horn", "TruckHorn"),
    ("Train and truck horns", "Peterbilt horn", "PeterbiltHorn"),
    ("Train and truck horns", "Mack horn", "MackSuperLinerHorn"),
    ("Train and truck horns", "Freightliner horn", "FreightlinerCummins350CaboverHorn"),
    ("Train and truck horns", "Cabover CAT horn", "CaboverCAThorn"),
    ("Train and truck horns", "MAN TGE horn", "ManTgeHorn"),
    ("Train and truck horns", "MAN KAT horn", "ManKatHorn"),
    ("Train and truck horns", "M35 horn", "M35horn"),
    ("Train and truck horns", "Steam whistle", "AdlerWhistle2"),
    ("Train and truck horns", "Ship horn Luzern", "StadtLuzernHorn"),
    ("Sirens", "US police siren", "UsPoliceSiren"),
    ("Sirens", "Martinshorn", "FeuerwehrMartinshorn"),
    ("Sirens", "Fire truck air horn", "FireTruckAirHorn"),
    ("Sirens", "Fire truck siren", "FireTruckAirSiren"),
    ("Sirens", "Fire truck siren 2", "FireTruckAirSiren2"),
    ("Sirens", "Irish fire engine", "IrishFireEngineHorn"),
    ("Sirens", "Norwegian siren", "siren01norskere22"),
    ("Others", "KITT scanner", "kittScanner"),
    ("Others", "75 mm cannon", "75mm"),
]

# Vehicle classes. The first engine and the first horn are the default ones. New ones have to be added at the end as well
MELODIES = ["la_cucaracha_1", "DixieHorn", "la_carica_1", "river_kwai_1", "Tequila_1", "susannah_1", "startrek_1"]
TRUCK_HORNS = ["HornblastersOUTLAWTrainHornLong", "2ToneTruckHorn", "westinghouseHorn", "TrainHorn", "HornblastersOUTLAWTrainHornShort",
               "ScaniaV8trainHorn", "TruckHorn", "M35horn", "ManKatHorn"]
CLASSES = [
    # define, name, vehicle files, sound files of the horns
    ("CLASS_OFFROAD", "Off-road",
     ["DefenderV8CrawlerAutomatic", "DefenderV8Automatic", "DefenderV8OpenPipeAutomatic", "DefenderTd5", "Defender62LS3", "JeepWranglerRubicon392V8",
      "JeepWranglerRubicon392V8_2", "JeepGrandCherokeeTrackhawk", "LandcruiserFJ40", "LandcruiserFJ40Diesel", "LandcruiserFJ40Diesel2", "UnimogU1000",
      "FordPowerstroke", "RAM2500_Cummins12V", "GMCsierra", "M35", "ManKat", "Tatra813new", "Tatra813", "Ural4320", "Ural375D", "URAL375", "GAZ66", "IS3"],
     MELODIES + ["JEEP_HORN_2_1", "OldCarHorn", "CarHorn"] + TRUCK_HORNS + ["75mm"]),
    ("CLASS_BASHER", "Basher",
     ["JeepGrandCherokeeTrackhawk", "JeepWranglerRubicon392V8_2", "JeepWranglerRubicon392V8", "Defender62LS3", "DefenderV8OpenPipeAutomatic", "1965FordMustangV8",
      "Chevy468", "ChevyNovaCoupeV8", "ChevyNovaCoupeV8_P407", "GMCsierra", "FordPowerstroke", "RAM2500_Cummins12V", "CAT3408OpenPipes", "KirovetsK700"],
     MELODIES + ["JEEP_HORN_2_1", "OldCarHorn", "CarHorn"] + TRUCK_HORNS + ["75mm", "kittScanner", "UsPoliceSiren", "in_the_summertime_1", "brasil_1"]),
    ("CLASS_DRIFTER", "Drifter",
     ["1965FordMustangV8", "Chevy468", "ChevyNovaCoupeV8", "ChevyNovaCoupeV8_P407", "LaFerrari", "JaguarXJS", "MGBGtV8", "VwBeetle", "JeepGrandCherokeeTrackhawk",
      "Defender62LS3", "HarleyDavidsonFXSB", "MercedesActrosV6"],
     MELODIES + ["CarHorn", "OldCarHorn", "JEEP_HORN_2_1", "kittScanner", "UsPoliceSiren", "FeuerwehrMartinshorn", "in_the_summertime_1", "brasil_1",
                 "marseillaise_1", "HornblastersOUTLAWTrainHornShort", "TrainHorn"]),
    ("CLASS_TRUCK", "Truck",
     ["KenworthW900ACAT3408", "KenworthW900ACAT3408new", "CAT3408OpenPipes", "KenworthW900ADetroit8V71", "KenworthCummins335", "PeterbiltDetroit8v92",
      "FreightlinerCummins350", "MackSuperLiner", "CaboverCAT3408", "US_Firetruck", "Scania143", "ScaniaV8", "1000HpScaniaV8", "ScaniaV8_50ton", "VolvoFH16_750",
      "VolvoFH16_OpenPipe", "MercedesActros1836", "MercedesActrosV6", "MercedesSK_1838_V8", "MercedesSK_1935_V8", "ManTgx", "MagirusDeutz256", "MagirusMercur125",
      "Saurer2DM"],
     TRUCK_HORNS[:3] + MELODIES[:3] + TRUCK_HORNS[3:] + ["PeterbiltHorn", "MackSuperLinerHorn", "FreightlinerCummins350CaboverHorn", "CaboverCAThorn", "ManTgeHorn",
                                                      "FireTruckAirHorn", "FeuerwehrMartinshorn", "UsPoliceSiren", "PostAutoHorn"]),
    ("CLASS_MACHINE", "Machines and locomotives",
     ["CAT980", "CaterpillarD6Dozer", "VolvoL120H", "RoughTerrainCrane_Cummins", "Caterpillar323Excavator", "Caterpillar323ExcavatorNew", "Volvo_EC550ElExcavator",
      "Pingon14CExcavator", "Benford3TonDumper", "KirovetsK700", "FergusonTEA20", "generic6zylDiesel", "UnionPacific2002", "Adler"],
     TRUCK_HORNS + ["AdlerWhistle2", "StadtLuzernHorn", "CarHorn", "OldCarHorn"] + MELODIES[:3]),
]

# Additional sounds, which are not available in every vehicle file: sound file, volume
TIRE_SQUEAL = ("TireSqueal2.h", 100)
WINCH_FILE = "Caterpillar323Hydraulic2.h"

# Sounds for the setting "always on" of engines, which don't have them: field of C3Engine, sound file, array, settings of C3Engine
ALWAYS_ON = [
    ("brake", "TruckAirBrakes2.h", "brakeSamples", {"brakeVolume": 150}),
    ("parkingBrake", "ParkingBrake.h", "parkingBrakeSamples", {"parkingBrakeVolume": 200}),
    ("reversing", "TruckReversingBeep.h", "reversingSamples", {"reversingVolume": 70}),
    ("turbo", "TurboWhistle.h", "turboSamples", {"turboVolume": 60, "turboIdleVolume": 0}),
    ("wastegate", "UnimogU1000TurboWastegate.h", "wastegateSamples", {"wastegateVolume": 100, "wastegateIdleVolume": 1}),
    ("fan", "GenericFan.h", "fanSamples", {"fanVolume": 100, "fanIdleVolume": 0, "fanStartPoint": 250}),
    ("charger", "supercharger.h", "chargerSamples", {"chargerVolume": 90, "chargerIdleVolume": 10, "chargerStartPoint": 10}),
]
# Air brake sounds with the same loudness: file, volume. Engines without air brake are using them for "always on". Every engine of a class has another
# combination of sound and speed, because most of the vehicle files are using the same sound. The first engine with a sound keeps the original speed
AIR_BRAKES = [("TruckAirBrakes2.h", 225), ("ManKatBrake.h", 120), ("Mercedes_SK_AirBrakes.h", 185), ("AirBrakeSqueak.h", 150), ("TruckAirBrakes.h", 105),
              ("UralBrakeSqueak.h", 155), ("Saurer2DMbrake.h", 175), ("AirBrakeSqueak2.h", 150), ("TruckAirBrakesLong.h", 125)]
BRAKE_SPEEDS = [100, 84, 119, 76, 138, 92, 109, 80, 128, 88, 114, 133, 96, 104, 123, 144, 78, 90, 111, 150, 82, 86, 94, 98, 102, 106, 116, 121]
BRAKE_SECONDS = 0.7  # max. duration, because the engine doesn't accelerate during this time
BRAKE_FIELDS = ["brakeSpeed", "otherBrake", "otherBrakeVolume"]

ALWAYS_ON += [
    ("jakeBrake", "JakeBrake.h", "jakeBrakeSamples", {"jakeBrakeVolume": 200, "jakeBrakeIdleVolume": 0, "jakeBrakeMinRpm": 200}),
    ("shifting", "ClunkingGearShifting.h", "shiftingSamples", {"shiftingVolume": 100}),
    ("squeal", TIRE_SQUEAL[0], "tireSquealSamples", {"squealVolume": TIRE_SQUEAL[1]}),
]
TRACKED = ["IS3", "CaterpillarD6Dozer", "Caterpillar323Excavator", "Caterpillar323ExcavatorNew", "Volvo_EC550ElExcavator", "Pingon14CExcavator"]
TRACKS = "Caterpillar323Excavator"  # for tracked vehicles without track sound
NO_TIRES = TRACKED + ["UnionPacific2002", "Adler", "MesserschmittBf109"]

KNOCK_PATTERNS = ["V8", "V8_MEDIUM", "V8_468", "V2", "R6", "R6_2"]


def strip_comments(text):
    return re.sub(r"//[^\n]*|/\*.*?\*/", "", text, flags=re.S)


def read(path):
    return strip_comments(path.read_text(encoding="utf-8", errors="replace"))


def read_sounds(name):
    """Returns {array name: (samples, sampling rate, file name)} of a sound file"""
    text = read(SOUNDS / name)
    result = {}
    for match in re.finditer(r"(\w+)\[\]\s*=\s*\{(.*?)\}", text, re.S):
        array = match.group(1)
        rate_name = "sampleRate" if array == "samples" else array[:-7] + "SampleRate"
        rate = re.search(r"\b" + rate_name + r"\s*=\s*(\d+)", text)
        samples = np.array(re.findall(r"-?\d+", match.group(2)), dtype=float)
        result[array] = (samples, int(rate.group(1)) if rate else 22050, name)
    return result


def read_vehicle(name):
    """Returns values, defines and sounds, which are active in a vehicle file"""
    conditions, defines, values, sounds = [], set(), {}, {}
    for line in read(SRC / "vehicles" / (name + ".h")).splitlines():
        line = line.strip()
        directive = re.match(r"#\s*(ifdef|ifndef|if|else|elif|endif)\b(.*)", line)
        if directive:
            kind, expression = directive.group(1), directive.group(2).strip()
            if kind == "ifdef":
                conditions.append(expression in defines)
            elif kind == "ifndef":
                conditions.append(expression not in defines)
            elif kind == "else":
                conditions[-1] = not conditions[-1]
            elif kind == "endif":
                conditions.pop()
            else:
                sys.exit(f"{name}: '{line}' is not supported")
            continue
        if not all(conditions):
            continue
        if match := re.match(r"#\s*define\s+(\w+)", line):
            defines.add(match.group(1))
        elif match := re.match(r'#\s*include\s+"sounds/([^"]+)"', line):
            sounds.update(read_sounds(match.group(1)))
        elif match := re.match(r"(?:(?:volatile|const|int|uint\w+_t|int\w+_t)\s+)+(\w+)\s*=\s*(-?\d+)\s*;", line):
            values[match.group(1)] = int(match.group(2))
    return values, defines, sounds


def horn_sound(samples, rate):
    """The end of very long horns is faded out"""
    count = int(MAX_HORN_SECONDS * rate)
    if len(samples) <= count:
        return samples
    fade = int(0.4 * rate)
    samples = samples[:count].copy()
    samples[-fade:] *= np.linspace(1, 0, fade)
    return np.round(samples)


def engine_fields(vehicle, add, class_name=None):
    """Returns [(field of the struct C3Engine, value)]. "add" returns the number of a sound"""
    values, defines, sounds = read_vehicle(vehicle)
    v = lambda key, default=0: values.get(key, default)

    def sound(array, volume=None):
        return 0 if array not in sounds or (volume and v(volume, 100) == 0) else add(*sounds[array], array)

    fields = [
        ("idle", sound("samples")),
        ("rev", sound("revSamples") if "REV_SOUND" in defines else 0),
        ("start", sound("startSamples")),
        ("knock", sound("knockSamples", "dieselKnockVolumePercentage")),
        ("turbo", sound("turboSamples", "turboVolumePercentage")),
        ("charger", sound("chargerSamples", "chargerVolumePercentage")),
        ("fan", sound("fanSamples", "fanVolumePercentage")),
        ("wastegate", sound("wastegateSamples", "wastegateVolumePercentage")),
        ("brake", sound("brakeSamples", "brakeVolumePercentage")),
        ("parkingBrake", sound("parkingBrakeSamples", "parkingBrakeVolumePercentage")),
        ("reversing", sound("reversingSamples", "reversingVolumePercentage")),
        ("startVolume", v("startVolumePercentage", 100)),
        ("idleVolume", v("idleVolumePercentage", 100)),
        ("engineIdleVolume", v("engineIdleVolumePercentage", 40)),
        ("fullThrottleVolume", v("fullThrottleVolumePercentage", 100)),
        ("revVolume", v("revVolumePercentage", 100)),
        ("engineRevVolume", v("engineRevVolumePercentage", 40)),
        ("revSwitchPoint", v("revSwitchPoint")),
        ("idleEndPoint", v("idleEndPoint", 500)),
        ("idleVolumeProportion", v("idleVolumeProportionPercentage", 100)),
        ("knockVolume", v("dieselKnockVolumePercentage")),
        ("knockIdleVolume", v("dieselKnockIdleVolumePercentage")),
        ("knockStartPoint", v("dieselKnockStartPoint")),
        ("knockInterval", max(1, v("dieselKnockInterval", 8))),
        ("knockAdaptiveVolume", v("dieselKnockAdaptiveVolumePercentage", 100)),
        ("knockPattern", next((i for i, p in enumerate(KNOCK_PATTERNS, 1) if p in defines), 0)),
        ("knockRpmDependent", 1 if "RPM_DEPENDENT_KNOCK" in defines else 0),
        ("minKnockVolume", v("minKnockVolumePercentage")),
        ("knockStartRpm", v("knockStartRpm")),
        ("turboVolume", v("turboVolumePercentage")),
        ("turboIdleVolume", v("turboIdleVolumePercentage")),
        ("chargerVolume", v("chargerVolumePercentage")),
        ("chargerIdleVolume", v("chargerIdleVolumePercentage")),
        ("chargerStartPoint", v("chargerStartPoint")),
        ("fanVolume", v("fanVolumePercentage")),
        ("fanIdleVolume", v("fanIdleVolumePercentage")),
        ("fanStartPoint", v("fanStartPoint")),
        ("wastegateVolume", v("wastegateVolumePercentage")),
        ("wastegateIdleVolume", v("wastegateIdleVolumePercentage")),
        ("brakeVolume", v("brakeVolumePercentage", 100)),
        ("parkingBrakeVolume", v("parkingBrakeVolumePercentage", 100)),
        ("reversingVolume", v("reversingVolumePercentage")),
        ("maxRpmPercentage", v("MAX_RPM_PERCENTAGE", 300))]

    extra = dict.fromkeys(["jakeBrake", "shifting", "squeal", "tracks", "trackRattle", "hydraulicPump", "hydraulicFlow", "jakeBrakeVolume", "jakeBrakeIdleVolume",
                           "jakeBrakeMinRpm", "shiftingVolume", "squealVolume", "tracksVolume", "trackRattleVolume", "trackIntervalMin", "trackIntervalMax",
                           "hydraulicPumpVolume", "hydraulicFlowVolume"], 0)
    if class_name:
        def more(field, array, volume, source=sounds):
            """Sound of the vehicle, or of another file. All of them have to have the same sampling rate"""
            if volume > 0 and array in source and (number := add(*source[array], array)):
                if source[array][1] != 22050:
                    sys.exit(f"{vehicle}: the sampling rate of {array} has to be 22050 Hz")
                extra[field], extra[field + "Volume"] = number, volume

        if "JAKE_BRAKE_SOUND" in defines:
            jake_brake = sound("jakeBrakeSamples", "jakeBrakeVolumePercentage")
            extra.update(jakeBrake=jake_brake, jakeBrakeVolume=v("jakeBrakeVolumePercentage"), jakeBrakeIdleVolume=v("jakeBrakeIdleVolumePercentage"),
                         jakeBrakeMinRpm=v("jakeBrakeMinRpm", 200))
        more("shifting", "shiftingSamples", v("shiftingVolumePercentage", 100))
        if vehicle not in NO_TIRES:
            more("squeal", "tireSquealSamples", v("tireSquealVolumePercentage", TIRE_SQUEAL[1]), read_sounds(TIRE_SQUEAL[0]))
        if class_name == "CLASS_MACHINE":
            more("hydraulicPump", "hydraulicPumpSamples", v("hydraulicPumpVolumePercentage"))
            more("hydraulicFlow", "hydraulicFlowSamples", v("hydraulicFlowVolumePercentage"))
        if vehicle in TRACKED:
            track_values, _, track_sounds = (values, defines, sounds) if "trackRattle2Samples" in sounds else read_vehicle(TRACKS)
            more("tracks", "trackRattleSamples", track_values["trackRattleVolumePercentage"], track_sounds)
            more("trackRattle", "trackRattle2Samples", track_values.get("trackRattle2VolumePercentage", 0), track_sounds)
            extra.update(trackIntervalMin=track_values["trackRattleIntervalMin"], trackIntervalMax=track_values["trackRattleIntervalMax"])
        elif "STEAM_LOCOMOTIVE_MODE" in defines:
            more("tracks", "trackRattleSamples", v("trackRattleVolumePercentage"))
    return fields + list(extra.items())


def assign_brakes(vehicles):
    """Returns (speed, file and volume of the sound for "always on", or None) for every vehicle"""
    def own_brake(vehicle):
        values, _, sounds = read_vehicle(vehicle)
        samples, _, file = sounds.get("brakeSamples", ((), 0, ""))
        return file if len(samples) >= 20 and values.get("brakeVolumePercentage", 100) else None

    used = {file: 0 for file, _ in AIR_BRAKES}

    def next_speed(file):
        samples, rate, _ = read_sounds(file)["brakeSamples"]
        while True:
            speed = BRAKE_SPEEDS[used[file]]
            used[file] += 1
            if speed == 100 or len(samples) / rate * 100 / speed <= BRAKE_SECONDS:
                return speed

    own = [own_brake(vehicle) for vehicle in vehicles]
    speeds = [next_speed(file) if file else 0 for file in own]
    result = []
    for file, speed in zip(own, speeds):
        other = None
        if not file:  # least used sound
            other = min(AIR_BRAKES, key=lambda brake: used[brake[0]])
            speed = next_speed(other[0])
        result.append((speed, other))
    return result


def brake_fields(brake, add):
    speed, other = brake
    return list(zip(BRAKE_FIELDS, (speed, add(*read_sounds(other[0])["brakeSamples"], "brakeSamples") if other else 0, other[1] if other else 0)))


def field_names():
    """Fields of the struct C3Engine"""
    return [name for name, _ in engine_fields(ENGINES[0][2], lambda *_: 0)] + BRAKE_FIELDS


def always_on_sounds(add, sounds):
    """Same struct as an engine, but only with the sounds for "always on". All of them have to have the same sampling rate"""
    values = dict.fromkeys(field_names(), 0)
    for field, file, array, settings in sounds:
        samples, rate, _ = read_sounds(file)[array]
        if rate != 22050:
            sys.exit(f"{file}: the sampling rate has to be 22050 Hz")
        values[field] = add(samples, rate, file, array)
        for key, value in settings.items():
            if key not in values:
                sys.exit(f"ALWAYS_ON: unknown setting {key}")
            values[key] = value
    return f"""// Sounds for engines, which don't have them ("always on")
static const C3Engine c3AlwaysOn = {{"", "", {", ".join(map(str, values.values()))}}};
"""


def resample(samples, rate, new_rate):
    """Windowed sinc interpolation, incl. low pass filter"""
    if rate == new_rate:
        return samples
    count = int(len(samples) * new_rate / rate)
    cutoff = min(1.0, new_rate / rate) * 0.95
    half = 24
    padded = np.concatenate([np.full(half, samples[0]), samples, np.full(half + 1, samples[-1])])
    positions = np.arange(count) * rate / new_rate
    base = np.floor(positions).astype(int)
    fraction = positions - base
    result, weights = np.zeros(count), np.zeros(count)
    for k in range(-half + 1, half + 1):
        distance = fraction - k
        weight = np.sinc(distance * cutoff) * (0.5 + 0.5 * np.cos(np.pi * distance / half))
        result += padded[base + k + half] * weight
        weights += weight
    return result / weights


def read_voices():
    """Returns [(event number, text, samples)] of the files "event - text.wav" """
    result = []
    if "--no-voices" in sys.argv[1:]:
        return result
    for path in sorted(VOICES.glob("*.wav")):
        event, _, text = path.stem.partition(" - ")
        if event not in VOICE_EVENTS or not text:
            sys.exit(f'{path.name}: the name has to be "event - text.wav". Events: {", ".join(VOICE_EVENTS)}')
        with wave.open(str(path)) as file:
            if file.getsampwidth() != 2:
                sys.exit(f"{path.name}: 16 bit are required")
            samples = np.frombuffer(file.readframes(file.getnframes()), "<i2").reshape(-1, file.getnchannels()).mean(axis=1)
            samples = resample(samples, file.getframerate(), VOICE_RATE)
        loud = np.nonzero(np.abs(samples) > np.max(np.abs(samples)) * 0.02)[0]
        samples = samples[max(0, loud[0] - 100):loud[-1] + 800]
        samples = samples / np.sqrt(np.mean(samples ** 2)) * VOICE_RMS
        samples = 127 * np.tanh(samples / 127)  # loud peaks are softly limited
        samples[-160:] *= np.linspace(1, 0, 160)
        result.append((VOICE_EVENTS.index(event), text.replace('"', "'"), np.round(samples)))
    return result


def horn_volume(samples):
    return min(250, round(HORN_RMS / np.sqrt(np.mean(samples ** 2)) * 10) * 10)


def read_horn(file):
    return next(value for key, value in read_sounds(file + ".h").items() if key in ("hornSamples", "sirenSamples"))


def engine_line(name, group, fields, comment):
    return f'    {{"{name}", "{group}", {", ".join(str(value) for _, value in fields)}}}, // {comment}\n'


def compress(sounds):
    """Returns the start values of the probabilities and (bytes, checksum) of every sound"""
    compiler = next((path for name in ("c++", "g++", "clang++") if (path := shutil.which(name))), None)
    if not compiler:
        sys.exit("A C++ compiler is required")
    with tempfile.TemporaryDirectory() as folder:
        encoder, source, target = (str(Path(folder) / name) for name in ("encoder", "input", "output"))
        subprocess.run([compiler, "-std=c++17", "-O2", "-pthread", str(ENCODER), "-o", encoder], check=True)
        with open(source, "wb") as file:
            file.write(struct.pack("<I", len(sounds)))
            for samples in sounds:
                file.write(struct.pack("<I", len(samples)) + samples.astype(np.int8).tobytes())
        subprocess.run([encoder, source, target, str(PACKED_BYTES)], check=True)
        data = Path(target).read_bytes()
    codec = CODEC.read_text(encoding="utf-8")
    constants = {name: int(re.search(rf"constexpr int {name} = (\d+);", codec).group(1)) for name in ("LEVELS", "MAGNITUDES", "ESCAPES", "GAINS")}
    position = constants["LEVELS"] ** 2 * constants["MAGNITUDES"] + constants["ESCAPES"] + 2 + 2 * constants["GAINS"]
    probabilities, result = data[:position], []
    for _ in sounds:
        size, checksum = struct.unpack_from("<II", data, position)
        result.append((data[position + 8:position + 8 + size], checksum))
        position += 8 + size
    assert position == len(data)
    return probabilities, result


def c_array(values):
    return ",\n".join(",".join(map(str, values[i:i + 48])) for i in range(0, len(values), 48))


def make_bank():
    """CLASS_ALL"""
    sounds, comments, keys = [], [], {}

    def add(samples, rate, file, array=None):
        """Returns the number of the sound. 0 = no sound"""
        if len(samples) < 20:
            return 0  # dummy file
        key = (rate, samples.astype(int).tobytes())
        if key not in keys:
            sounds.append((samples, rate))
            comments.append(file)
            keys[key] = len(sounds)
        return keys[key]

    vehicles = ENGINES + MORE_ENGINES
    machines = next(names for define, _, names, _ in CLASSES if define == "CLASS_MACHINE")
    brakes = assign_brakes([vehicle for _, _, vehicle in vehicles])
    engine_values = [engine_fields(vehicle, add, "CLASS_MACHINE" if vehicle in machines else "CLASS_ALL") + brake_fields(brake, add)
                     for (_, _, vehicle), brake in zip(vehicles, brakes)]
    engines = [engine_line(name, group, fields, f"{number} {vehicle}")
               for number, ((group, name, vehicle), fields) in enumerate(zip(vehicles, engine_values), 1)]
    horns, horn_numbers = [], []
    for number, (group, name, file) in enumerate(HORNS, 1):
        samples, rate, _ = read_horn(file)
        samples = horn_sound(samples, rate)
        horn_numbers.append(add(samples, rate, file))
        horns.append(f'    {{"{name}", "{group}", {horn_numbers[-1]}, {horn_volume(samples)}}}, // {number}\n')
    winch = add(*read_sounds(WINCH_FILE)["hydraulicPumpSamples"])
    voices = [(event, text, add(samples, VOICE_RATE, f"voice: {text}")) for event, text, samples in read_voices()]
    always_on_first = len(sounds)
    always_on = always_on_sounds(add, ALWAYS_ON)

    # Everything, which is used at the same time, has to fit into the data partition
    def sectors(number):
        return -(-(len(sounds[number - 1][0]) + CACHE_HEADER) // 4096) if number else 0
    sound_fields = [name for name in field_names()[:11]] + ["jakeBrake", "shifting", "squeal", "tracks", "trackRattle", "hydraulicPump", "hydraulicFlow", "otherBrake"]
    extra = {number + 1 for number in range(always_on_first, len(sounds))} | {keys[(22050, read_sounds(file)[array][0].astype(int).tobytes())] for _, file, array, _ in ALWAYS_ON}
    used = max(sum(map(sectors, {dict(fields)[field] for field in sound_fields} | extra | {winch, 0})) for fields in engine_values)
    horn = max(map(sectors, horn_numbers))
    if used + horn > CACHE_SECTORS:
        sys.exit(f"CLASS_ALL: the unpacked sounds need {used} + {horn} sectors, but only {CACHE_SECTORS} are available")

    probabilities, packed = compress([samples for samples, _ in sounds])
    lines, position = [], 0
    for number, ((samples, rate), (data, checksum), comment) in enumerate(zip(sounds, packed, comments), 1):
        lines.append(f"    {{c3Packed + {position}, {len(samples)}, {rate}, 0x{checksum:08X}}}, // {number} {comment}\n")
        position += len(data)

    # Class number, see 0_generalSettings.h
    rows = {vehicle: number for number, (_, _, vehicle) in enumerate(vehicles, 1)}
    horn_rows = {file: number for number, (_, _, file) in enumerate(HORNS, 1)}
    lists, classes = [], ['    {"All vehicles", NULL, C3_ENGINE_COUNT, NULL, C3_HORN_COUNT}, // CLASS_ALL\n']
    for number, (define, name, names, horn_files) in enumerate(CLASSES, 1):
        lists.append(f"static const uint8_t c3ClassEngines{number}[] = {{{', '.join(str(rows[vehicle]) for vehicle in names)}}};\n"
                     f"static const uint8_t c3ClassHorns{number}[] = {{{', '.join(str(horn_rows[file]) for file in horn_files)}}};\n")
        classes.append(f'    {{"{name}", c3ClassEngines{number}, {len(names)}, c3ClassHorns{number}, {len(horn_files)}}}, // {define}\n')

    count = sum(len(samples) for samples, _ in sounds)
    OUTPUT.write_text(f"""/* Sound bank of the sound only version for ESP32-C3, CLASS_ALL. Generated by tools/makeC3SoundBank.py, do not edit!
   {len(engines)} engines and {len(horns)} horns, {count // 1024}kB compressed to {position // 1024}kB. Decoder see soundCodecC3.h
*/

static const uint8_t c3Probabilities[] = {{
{c_array(probabilities)}}};
static const uint8_t c3Packed[] = {{
{c_array(b"".join(data for data, _ in packed))}}};

static const C3Sound c3Sounds[] = {{
    {{NULL, 0, 22050, 0}}, // 0 no sound
{"".join(lines)}}};

static const C3Engine c3Engines[] = {{
{"".join(engines)}}};

static const C3Horn c3Horns[] = {{
{"".join(horns)}}};

// Engines and horns of the vehicle classes (numbers of the tables above)
{"".join(lists)}
static const C3Class c3Classes[] = {{
{"".join(classes)}}};

#define C3_WINCH_SOUND {winch}

// Voice comments, see tools/makeVoices.py and voiceC3.h: text, event, sound
#define C3_VOICE_COUNT {len(voices)}
static const C3Voice c3Voices[C3_VOICE_COUNT + 1] = {{
{"".join(f'    {{"{text}", {event}, {number}}}, // {VOICE_EVENTS[event]}{chr(10)}' for event, text, number in voices)}}};

{always_on}""", encoding="utf-8")
    print(f"CLASS_ALL: {len(engines)} engines, {len(horns)} horns, {len(sounds)} sounds, {count} samples, {position} bytes. Unpacked: max. {used} + {horn} of {CACHE_SECTORS} sectors")


def make_class(define, class_name, vehicles, horn_files):
    """Table of a class, which is using the original sound files"""
    names = {vehicle: (group, name) for group, name, vehicle in ENGINES + MORE_ENGINES}
    horn_names = {file: (group, name) for group, name, file in HORNS}
    files, sounds, keys, size = {}, [], {}, 0

    def add(samples, rate, file, array):
        nonlocal size
        if len(samples) < 20:
            return 0  # dummy file
        key = (rate, samples.astype(int).tobytes())
        if key not in keys:
            namespace = files.setdefault(file, f"c3File{len(files) + 1}")
            sounds.append(f"    {{{namespace}::{array}, sizeof({namespace}::{array}), {rate}, 0}}, // {len(sounds) + 1} {file}\n")
            keys[key] = len(sounds)
            size += len(samples)
        return keys[key]

    brakes = assign_brakes(vehicles)
    engines = [engine_line(names[vehicle][1], names[vehicle][0], engine_fields(vehicle, add, define) + brake_fields(brakes[number - 1], add), f"{number} {vehicle}")
               for number, vehicle in enumerate(vehicles, 1)]
    engine_bytes, horns = size, []
    for number, file in enumerate(horn_files, 1):
        samples, rate, name = read_horn(file)
        array = next(key for key in read_sounds(name) if key in ("hornSamples", "sirenSamples"))
        horns.append(f'    {{"{horn_names[file][1]}", "{horn_names[file][0]}", {add(samples, rate, name, array)}, {horn_volume(samples)}}}, // {number}\n')

    winch = add(*read_sounds(WINCH_FILE)["hydraulicPumpSamples"], "hydraulicPumpSamples")
    always_on = always_on_sounds(add, ALWAYS_ON)

    print(f"{define}: {len(engines)} engines ({engine_bytes} bytes), {len(horns)} horns ({size - engine_bytes} bytes), about "
          f"{(FIRMWARE_BYTES + size) * 100 // APP_BYTES}% of the flash memory{'. TOO BIG!' if FIRMWARE_BYTES + size > APP_BYTES else ''}")
    includes = "".join(f'namespace {namespace}\n{{\n#include "../vehicles/sounds/{file}"\n}}\n' for file, namespace in files.items())
    return f"""if VEHICLE_CLASS == {define}
{includes}
static const C3Sound c3Sounds[] = {{
    {{NULL, 0, 22050, 0}}, // 0 no sound
{"".join(sounds)}}};

static const C3Engine c3Engines[] = {{
{"".join(engines)}}};

static const C3Horn c3Horns[] = {{
{"".join(horns)}}};

static const C3Class c3Classes[] = {{{{"{class_name}", NULL, C3_ENGINE_COUNT, NULL, C3_HORN_COUNT}}}};

#define C3_WINCH_SOUND {winch}

{always_on}
"""


def main():
    fields = field_names()
    classes = "#el".join(make_class(*entry) for entry in CLASSES)
    CLASS_OUTPUT.write_text(f"""/* Sounds of the sound only version for ESP32-C3, depending on VEHICLE_CLASS in "0_generalSettings.h"
   Generated by tools/makeC3SoundBank.py, do not edit! The available engines and horns are at the end of every class.
*/

struct C3Sound
{{
  const void *data;
  uint32_t count;    // Number of samples (8 bit)
  uint32_t rate;     // Hz
  uint32_t checksum; // Of the unpacked samples. 0 = not compressed
}};

struct C3Engine
{{
  const char *name;
  const char *group;
  // Numbers of the sounds (0 = no sound) and settings of the vehicle file
  uint16_t {(","+chr(10)+"      ").join(", ".join(fields[i:i + 6]) for i in range(0, len(fields), 6))};
}};

struct C3Horn
{{
  const char *name;
  const char *group;
  uint16_t sound;
  uint16_t volume; // %, all horns are about equally loud with these values
}};

struct C3Class
{{
  const char *name;
  const uint8_t *engines; // Numbers in c3Engines (1 = first). NULL = all of them
  uint8_t engineCount;
  const uint8_t *horns;   // Numbers in c3Horns
  uint8_t hornCount;
}};

struct C3Voice
{{
  const char *text;
  uint8_t event;
  uint16_t sound;
}};

#define C3_ENGINE_COUNT (sizeof(c3Engines) / sizeof(c3Engines[0]))
#define C3_HORN_COUNT (sizeof(c3Horns) / sizeof(c3Horns[0]))

#{classes}#elif VEHICLE_CLASS == CLASS_ALL
#include "soundBankC3.h"

#else
#error "Unknown VEHICLE_CLASS, see 0_generalSettings.h"
#endif
""", encoding="utf-8")
    make_bank()


if __name__ == "__main__":
    main()
