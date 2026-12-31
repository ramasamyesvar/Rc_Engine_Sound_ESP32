# Sound only version for ESP32-C3 Super Mini and MAX98357A

This version reads the throttle PWM signal of the receiver and plays the engine sound via I2S. It does **not** control the ESC, servos, lights, shaker, trailer or dashboard. It is selected automatically (`SOUND_ONLY_C3`), as soon as an ESP32-C3 board is selected. The original ESP32 version is not affected.

## Wiring

![Wiring diagram](pictures/C3wiring.svg)

| From | To | Note |
|---|---|---|
| Receiver throttle signal | GPIO7 | via 1 kΩ in series, 3.3 V signal only |
| Horn pin: any button or switch channel of the receiver | GPIO8 | optional. Via 1 kΩ in series, 3.3 V signal only |
| GPIO4 | MAX98357A BCLK | |
| GPIO5 | MAX98357A LRC (WS) | |
| GPIO6 | MAX98357A DIN | |
| Regulated 3.3 V | ESP32-C3 3V3 and MAX98357A VIN | 100 µF / 25 V capacitor across amplifier VIN (+) and GND (−, striped side), close to the amplifier |
| GND | receiver, ESP32-C3, amplifier and 3.3 V regulator | common ground |

- Set the 3.3 V converter to 3.3 V and measure it, **before** you connect the boards.
- The receiver stays connected directly to the ESC and to everything else. The ESP32-C3 is only listening.
- **Never** connect the receiver / BEC voltage (5 - 6 V) to 3V3 or VIN, and check that the throttle signal is not higher than 3.3 V. The ESP32-C3 inputs are not 5 V tolerant and the 1 kΩ resistor alone is not a level shifter.
- GPIO8 is a boot configuration (strapping) pin and the blue LED of the board is connected to it, so the LED may glow or flicker. GPIO8 has to be high in upload mode: **if an upload fails, unplug the horn wire first**. If the horn signal is not detected (type `i` in the test menu), use GPIO3 instead and change `HORN_PWM_PIN` in `src/0_generalSettings.h`.
- The 3.3 V regulator has to supply the current peaks of the amplifier as well. If the ESP32 is rebooting while the sound is loud, use a stronger regulator or a lower volume. WiFi needs additional current as well. The serial monitor shows "Brownout detector was triggered" in this case. Test it with full throttle (type `100`) and with the start of the Jeep Rubicon engines, which have the loudest start sounds.
- Do not power the 3V3 pin externally while USB is connected, unless you are sure that your board allows it.
- **No sound?** Connect the SD pin of the amplifier to 3.3 V. Many modules only have a 1 MΩ pull-up resistor on SD. With a 3.3 V supply, this results in about 0.3 V, while the shutdown threshold is 0.16 V typical, but up to 0.355 V according to the datasheet.

## Build

Required: Espressif ESP32 board definition v3.x (compiled with v3.3.12). No additional libraries are required.

Arduino IDE: open `src/src.ino`, then select in the "Tools" menu:

- Board: "Nologo ESP32C3 Super Mini"
- CPU Frequency: 160 MHz
- Partition Scheme: "Huge APP (3MB No OTA/1MB SPIFFS)". The SPIFFS part is used for unpacking the sounds. The error "text section exceeds available space in board" means, that this setting is wrong

Or with arduino-cli:

```
arduino-cli compile --fqbn esp32:esp32:nologo_esp32c3_super_mini:PartitionScheme=huge_app,CPUFreq=160 src
```

`platformio.ini` still builds the original ESP32 version only.

## Settings

| Setting | File |
|---|---|
| Pins, default engine, horn and volumes, `SPEAKER_TYPE`, `I2S_PEAK_PERCENTAGE` (4 Ω 2 W speaker), `WIFI_CONFIG`, WiFi name and password, `pwmFailsafeTimeout` | `src/0_generalSettings.h` |
| Vehicle for the driving simulation (automatic transmission, acceleration). **Not** the engine sound | `src/1_Vehicle.h` |
| Included vehicle classes, `DEFAULT_CLASS`, `VOICE_COMMENTS`, `VOICE_VOLUME_PERCENTAGE`, `WINCH_SOUND`, `WINCH_VOLUME_PERCENTAGE` | `src/0_generalSettings.h` |
| Throttle direction, neutral range and span (profile `THROTTLE_PWM_ONLY`) | `src/2_Remote.h` |

The remote and receiver protocol selections in `2_Remote.h` are ignored. Don't select an excavator in `1_Vehicle.h`, because it needs more channels.

## Operation

- The throttle has to be in neutral (1350 - 1650 µs) while switching on. The neutral position is calibrated then. The engine can't be started before.
- The engine starts as soon as you move the throttle about 50 µs away from neutral and stops after 15 s in neutral. Adjustable with `engineStartThrottle` and `engineOffDelay` in `src/0_generalSettings.h`.
- Pulses outside of 500 - 2500 µs are ignored. If there is no valid pulse for about 0.1 s, the throttle goes to neutral (failsafe) and the engine goes to idle.
- The engine sound follows the throttle directly, because the ESC is connected to the receiver and reacts directly as well. Comment out `DIRECT_ESC_RESPONSE` in `src/0_generalSettings.h`, if you prefer the simulated inertia of a heavy vehicle.

## WiFi configuration page

1. Switch on and connect your phone to the WiFi network. Name and password: `default_ssid` and `default_password` in `src/0_generalSettings.h` (also shown in the serial monitor). **Change the password**, because the default one is public.
2. The page opens automatically on most phones and computers, or after tapping on a message like "Sign in to network". Otherwise open `http://4.3.2.1` in the browser. If this isn't working, switch mobile data and VPN off and type the address with `http://`. Stay connected, if the phone is complaining about missing internet access.
3. Select [vehicle class](#vehicle-classes), engine, horn, [voice comments](#voice-comments), [extra sounds](#extra-sounds), [speaker](#speaker) and volumes, then press "Save". A new engine starts immediately and stops after a while without throttle.

WiFi is using the same 2.4 GHz band as most RC systems, so turn it off before driving. It is switched off automatically 30 s after the last phone was disconnected, or if the page was not open for 3 minutes (`wifiDisconnectTimeout` and `wifiConfigTimeout` in `src/0_generalSettings.h`). Restart the ESP32, or type `w` in the test menu, in order to switch it on again.

The address can be changed with `WIFI_CONFIG_IP` in `src/0_generalSettings.h`. Some Android phones may not open the page automatically with a local address like `192, 168, 4, 1`.

## Vehicle classes

All vehicles are included. Select the class on the WiFi page, or with `k1`, `k2` ... in the test menu (`k` shows the list). Every class has its own list of engines and horns and remembers the selected ones. Save them afterwards.

| Class | Vehicles | Engines | Horns |
|---|---|---|---|
| Off-road (default) | Crawler, 4x4, pickup, military truck, tank | 24 | 20 |
| Basher | Monster truck, muscle car, pickup. Tires are squealing, if you accelerate hard | 14 | 24 |
| Drifter | Sports car, muscle car, race truck. Tires are squealing at high throttle as well | 12 | 18 |
| Truck | US and European trucks | 24 | 21 |
| Machines and locomotives | Excavator, wheel loader, dozer, tractor, locomotive | 14 | 16 |
| All vehicles | Everything in one list | 72 | 43 |

The sounds of all vehicles need about 7 MB, but the board only has 4 MB flash memory. So they are compressed to 2 MB, and the selected engine and horn are unpacked to the SPIFFS partition. **There is no sound for a few seconds while unpacking** (the WiFi page shows "Loading sounds..."). The time is shown in the serial monitor. Recently used sounds are still available, so switching back, or switching the vehicle on again, doesn't take any time. Two very long horns (Bond and fire truck siren 2) are shortened to 16 s.

### Only one class

The sounds are not compressed and never have to be unpacked, if only one class is included. But voice comments are not available then. Select it in `src/0_generalSettings.h` and upload again:

```
#define VEHICLE_CLASS CLASS_OFFROAD // <------- Included vehicles: all of them, or only one class
```

| `VEHICLE_CLASS` | Flash |
|---|---|
| `CLASS_ALL` (default) | 99% |
| `CLASS_OFFROAD` | 98% |
| `CLASS_BASHER` | 92% |
| `CLASS_DRIFTER` | 91% |
| `CLASS_TRUCK` | 94% |
| `CLASS_MACHINE` | 95% |

In order to move vehicles or horns to another class, edit `CLASSES` in `tools/makeC3SoundBank.py` and run it (requires Python 3, numpy and a C++ compiler). It shows the required flash memory.

## Speaker

| Setting | Test menu | Function |
|---|---|---|
| Small, up to 2 W (default) | `p1` | Deep bass below 200 Hz is removed. A small speaker can't reproduce it, but it needs about half of the power. Everything else is 4 dB louder instead. The volume is slowly reduced, if the average power is higher than 1.8 W |
| Bigger, 3 to 5 W | `p2` | Only bass below 80 Hz is removed, everything else is 2 dB louder |
| Original sound | `p0` | Not changed |

- **Mount the speaker in a small, closed box** or behind a panel with a hole. The sound of the back side is canceling the sound of the front side otherwise. This is more important than the power of the speaker, especially for the bass.
- The amplifier delivers max. about 1.4 W (sine) to a 4 Ω speaker, if it is supplied with 3.3 V. So a 5 W speaker doesn't get more power, but it is usually bigger and therefore louder and with more bass.

## Voice comments

The truck comments on what you do, for example "Yeehaw!", "Whoa!" or "Are we there yet?". It is **off by default**: select "Sometimes" (min. 20 s in between) or "Often" (min. 5 s) on the WiFi page, or `a1` / `a2` in the test menu, then save. There is a separate volume (`vv150`). The engine is quieter during a comment. Not available, if only one vehicle class is included.

| Event | Played |
|---|---|
| start | Engine is running |
| launch | From neutral to high throttle within 0.4 s |
| fast | High throttle for 2 s |
| cruise | Medium throttle for 8 s |
| brake | Throttle suddenly released, or full brake |
| reverse | Driving in reverse |
| climb | Slowly forward for 8 s |
| stuck | Rocking forward and backward, at least 0.5 s in every direction |
| free | ... and then driving in one direction for 3.5 s |
| idle | Waiting for 9 s with the engine running |
| horn | Horn is finished |
| stop | Engine is switched off |

**Own comments:** record WAV files (16 bit) and save them as `event - text.wav` in `tools/voices`, for example `launch - Yeehaw.wav`. Delete the ones you don't like. Then run `tools/makeC3SoundBank.py` and upload again. More comments are reducing the quality of all sounds a little bit, because the available memory is always the same.

The included comments were made with `tools/makeVoices.py` and the speech model [Qwen3-TTS](https://huggingface.co/Qwen/Qwen3-TTS-12Hz-1.7B-CustomVoice) (Apache 2.0 license). Every comment has an acting direction in this file, for example "Yelling like a cowboy". Change the texts or directions to make your own ones, see the description there. Without comments: `python3 tools/makeC3SoundBank.py --no-voices`. The voice section on the WiFi page is hidden then.

## Songs

The WiFi page plays songs, which are saved on your phone or computer (every format, which the browser can play, for example MP3, M4A or WAV):

1. Open `http://4.3.2.1` in Chrome or Safari. The page, which opens automatically, usually can't open files.
2. Choose one or more files in the section "Song" and press "Play".
3. Keep the page open and the screen on. The song stops, if the browser is paused.

The song is **streamed**: the browser is decoding it and sending it in small parts, and the ESP32 only stores the next 2 - 3 s. So the length doesn't matter. Mono, 24 kHz. The engine is quieter meanwhile. Separate volume on the page, or `vs150`.

WiFi has to stay on for this, and it is using the same 2.4 GHz band as most RC systems. So only use it while parked. Streaming services like Spotify and Bluetooth audio are not possible: the ESP32-C3 only supports Bluetooth Low Energy, but phones are sending music via Bluetooth Classic.

## Extra sounds

Every extra sound can be switched on the WiFi page, or in the test menu:

| Setting | Test menu | Function |
|---|---|---|
| Original (default) | `o5a` | Only if the vehicle file of the selected engine contains this sound. The WiFi page shows "on" or "off" for the selected engine |
| Always on | `o5y` | Every engine is playing it. Engines without this sound are using a standard one |
| Always off | `o5n` | Never played |

The settings are used for all engines and vehicle classes. Save them with "Save", or `s`. `o` shows the list. There are no channels for these sounds, so they are derived from the throttle:

| Number | Sound | Played |
|---|---|---|
| 1 | Air brake | After starting the engine, and after braking |
| 2 | Parking brake | After the engine has stopped |
| 3 | Jake brake | Throttle released or braking, while the engine is still fast. Replaces the engine sound during this time |
| 4 | Gear shifting | Simulated gear change, or changing the direction |
| 5 | Reverse beep | Driving in reverse |
| 6 | Turbo | Louder with increasing engine speed |
| 7 | Turbo blow-off | Throttle suddenly released |
| 8 | Fan | High engine speed |
| 9 | Supercharger | Louder with increasing throttle |
| 10 | Tire squeal | Braking: more than half throttle in the opposite direction while driving. Basher and drifter: hard acceleration as well. Drifter: high throttle as well |

The standard sounds and their volumes can be changed with `ALWAYS_ON` in `tools/makeC3SoundBank.py`.

**Air brake:** every engine of a class sounds different. Most of the vehicle files are using the same air brake sound, so it is played with another speed for every engine. Engines without air brake are using 9 different sounds, if it is always on.

These sounds can't be switched, because they are belonging to the vehicle:

| Sound | Played | Vehicles |
|---|---|---|
| Tracks | Driving, volume and rattling depending on speed | IS-3 tank, dozer, excavators |
| Hydraulics | While the horn button is held and the engine is running. The direction below 1500 µs is playing the hydraulic flow sound as well | Machines with hydraulic sounds in the vehicle file |

Trailer coupling, indicator and bucket sounds are not included.

## Horn pin

Connect any button or switch channel of your receiver. **A quick press plays the horn** (shorter than 0.4 s), a longer press doesn't. The button has to be released for 0.5 s before.

| Button type | Horn |
|---|---|
| Returns to the center, both directions are working | Quickly press and release it |
| Returns to one end | Quickly press and release it |
| On / off button or switch, which stays in its position | Quickly switch it on and off again (press twice) |

Switch on the transmitter first: if the channel has no center position, the position after switching on is the released one. Adjustable with `hornTapTime`, `hornTapRest` and `hornTapThreshold` in `src/0_generalSettings.h`.

If something else is connected to the same channel, it **receives the quick press as well**, because it is connected directly to the receiver.

### Winch sound (optional)

For vehicles with a winch on the same channel: a winch sound is played, while the horn button is held. It is **off by default**. Switch it on with "Winch sound while the horn button is held" on the WiFi page, or with `c1` in the test menu, then save. The default value is `WINCH_SOUND`, the volume `WINCH_VOLUME_PERCENTAGE` in `src/0_generalSettings.h`. It works with stopped engine as well, but not with machines, which are already using the horn pin for their hydraulics.

## Horn sequence

The horn can also be triggered with the throttle. Switch it off on the WiFi page, or with `q0`, if you are using the horn pin:

1. Stand still, throttle in neutral for at least 1 s
2. Flick the throttle briefly and lightly: **forward - reverse - forward - reverse** (every flick shorter than 0.5 s, everything within 3 s)
3. Release it. The horn plays after 0.25 s in neutral

The ESC receives these flicks as well, so the **vehicle will twitch**. The serial monitor shows the progress ("Horn sequence 2/4"). The timing can be adjusted in `src/0_generalSettings.h` (`hornSequence...`), or comment out `HORN_SEQUENCE`.

## Test menu (without receiver)

Open the serial monitor (115200) and type a command, followed by enter:

| Command | Function |
|---|---|
| `t` | Test tone, 2 s. Tests amplifier and speaker without engine |
| `h` | Play the selected horn |
| `h1`, `h2` ... | Select and play another horn |
| `e` | Start the selected engine |
| `e1`, `e2` ... | Select and start another engine |
| `l` | List of all engines and horns of the selected class |
| `k` | List of the [vehicle classes](#vehicle-classes). `k1`, `k2` ... selects another one |
| `v0` to `v400` | Volume of engine and horn in %. Only engine: `ve150`, only horn: `vh150`, voice comments: `vv150`, songs: `vs150` |
| `p0` / `p1` / `p2` | [Speaker](#speaker): original sound / small / bigger |
| `a0` / `a1` / `a2` | [Voice comments](#voice-comments) off / sometimes / often. `a` plays one |
| `q1` / `q0` | Horn throttle sequence on / off |
| `c1` / `c0` | Winch sound on / off, while the horn button is held |
| `o` | List of the [extra sounds](#extra-sounds) |
| `o5y` / `o5n` / `o5a` | Extra sound 5 always on / always off / as in the original vehicle |
| `s` | Save all settings |
| `reset` | Back to the default settings |
| `w` | WiFi configuration page on / off |
| `0` to `100` | Throttle forward in %. The engine starts above 5 |
| `-1` to `-100` | Throttle reverse in % |
| `d` | Demo: start, accelerate, idle, reverse |
| `i` | Show throttle and horn pin signal, engine state and diagnostics (sound CPU load, sound gaps, reason of last restart) |
| `x` | Stop test, horn and song |
| `?` | Show the menu |

Throttle and demo are only working without receiver signal. A valid receiver signal always has priority and stops the test. Restart the ESP32 after connecting the receiver, because the neutral position is calibrated only once.

## First test

1. Without amplifier: uncomment `CHANNEL_DEBUG` in `src/0_generalSettings.h` and open the serial monitor (115200). "CH3" has to follow the throttle.
2. Unplug the throttle signal: "Failsafe state" has to change to true. Comment out `CHANNEL_DEBUG` again.
3. Connect the amplifier and type `t` in the test menu. You should hear a 1 kHz tone. Adjust the volume with `v`.
4. Do this with the wheels off the ground.
