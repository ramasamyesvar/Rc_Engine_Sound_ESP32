# ESP32 + MAX98357A RC engine sound

**Real engine sound for RC crawlers, trucks and drifters with an ESP32-C3 Super Mini, a MAX98357A I2S amplifier and a small speaker. 72 engines and 43 horns in one upload. Set up from your phone, without an app.**

<img src="documentation/pictures/C3settingsPage.png" width="260" align="right" alt="Settings page on the phone: vehicle class, engine, horn, voice comments, song and extra sounds">

## What is special

- **The truck talks:** "Yeehaw!" at full throttle, "Whoa!" when braking hard, "Uh oh!" when it is stuck, "Are we there yet?" while waiting. 31 comments for 12 situations, or add your own voice
- **Songs from your phone:** pick a file, the truck plays it over WiFi while the engine keeps running
- **No app:** join the WiFi of the truck and the settings page pops up
- **All vehicles in one upload:** off-road, basher, drifter, truck, machines and locomotives. Switch the class on the page
- **Only one signal wire:** it just listens to the throttle. Your receiver stays connected to the ESC, so the sound board never controls the car
- **Horn without an extra channel:** flick the throttle forward, reverse, forward, reverse. Or use any free button channel
- **10 extra sounds for every engine:** air brake, turbo, blow-off, reverse beep, fan, tire squeal ...
- **Better sound from small speakers:** filter and power limit for 2 W speakers
- **Failsafe:** the engine goes to idle and stops, if the throttle signal is lost
- **Test it without a receiver:** serial menu with engine demo and test tone
- **No libraries to install**

<br clear="right">

## Wiring

![Wiring diagram: ESP32-C3 Super Mini, MAX98357A, 3.3 V converter, receiver, ESC and speaker](documentation/pictures/C3wiring.svg)

| From | To |
|---|---|
| Receiver throttle signal (Y cable, 3.3 V signal) | GPIO7 via 1 kΩ |
| GPIO4 / GPIO5 / GPIO6 | MAX98357A BCLK / LRC / DIN |
| Regulated 3.3 V, **never the 6 V of the BEC** | ESP32-C3 3V3 and MAX98357A VIN |
| 100 µF / 25 V capacitor | (+) to MAX98357A VIN, (−) to MAX98357A GND, close to the amplifier |
| GND | receiver, converter, ESP32-C3 and MAX98357A |
| Optional: any button channel of the receiver (3.3 V signal) | GPIO8 via 1 kΩ, plays the horn |

**You need:** ESP32-C3 Super Mini, MAX98357A module, 4 Ω speaker with 2 to 5 W, converter from 6 V to 3.3 V, 100 µF / 25 V capacitor, 1 kΩ resistor (two with horn button), Y cable.

## Quick start

1. Install the board definition "esp32" by Espressif (v3.x) in the Arduino IDE
2. Download this project ("Code > Download ZIP"), unzip it and open `src/src.ino`
3. Select in the "Tools" menu: board "Nologo ESP32C3 Super Mini", CPU frequency 160 MHz, partition scheme "Huge APP (3MB No OTA/1MB SPIFFS)"
4. Switch the truck off, connect USB and upload. Don't use USB and the 3.3 V converter at the same time
5. Join the WiFi `My_Truck` with the password `123456789`. The settings page opens, otherwise open `http://4.3.2.1`
6. Choose vehicle class, engine and horn, then press "Save"

No sound? Open the serial monitor (115200) and type `t` for a test tone.

**[Complete guide: all settings, wiring notes, test menu and troubleshooting](documentation/ESP32-C3_sound_only.md)**

## Included sounds

| Class | Engines | Examples |
|---|---|---|
| Off-road | 24 | Defender V8, Jeep Rubicon 392, Landcruiser FJ40, Unimog U1000, RAM 2500 Cummins, Tatra 813, IS-3 tank |
| Basher | 14 | Jeep Trackhawk, Ford Mustang V8, Chevy 468 big block, Ford Powerstroke |
| Drifter | 12 | Ferrari LaFerrari V12, Jaguar XJS V12, VW Beetle, Harley Davidson |
| Truck | 24 | Kenworth W900A, Peterbilt, Mack, Scania V8, Volvo FH16, Mercedes Actros |
| Machines and locomotives | 14 | CAT and Volvo excavators, wheel loader, dozer, Union Pacific Diesel, Adler steam locomotive |

Some vehicles are in more than one class. Horns: La Cucaracha, Dixie, train horns, truck horns, sirens and more.

**Own sounds:** make the sound files as [described in the original project](https://github.com/TheDIYGuy999/Rc_Engine_Sound_ESP32#how-to-create-new-h-sound-files), add your vehicle to `tools/makeC3SoundBank.py` and run it. For own voice comments, just save WAV files, [see the guide](documentation/ESP32-C3_sound_only.md#voice-comments).

## Status

Engine sounds, horns, extra sounds and the settings page were tested on a real board. The newest functions (all vehicles in one upload, pop-up page, songs, voice comments, speaker filter) were only tested in a simulator so far. Please [report](https://github.com/ramasamyesvar/Rc_Engine_Sound_ESP32/issues) how they work on your truck.

## Credits

This is a fork of the great [Rc_Engine_Sound_ESP32](https://github.com/TheDIYGuy999/Rc_Engine_Sound_ESP32) by TheDIYGuy999, who made the engine simulation and the vehicle files. It is based on an [example by bitluni](https://github.com/bitluni/MotionPumpkin).

Do you need lights, ESC control, servos, SBUS, a trailer or a dashboard? Use the original project with a bigger ESP32. It has no license file, so please ask its author before any commercial use.

The voice comments were made with [Qwen3-TTS](https://huggingface.co/Qwen/Qwen3-TTS-12Hz-1.7B-CustomVoice) (Apache 2.0).

If you like it, a star helps others to find it.
