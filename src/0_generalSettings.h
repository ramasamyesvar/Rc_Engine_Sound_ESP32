#include <Arduino.h>

// Sound only version for ESP32-C3 (selected automatically, if an ESP32-C3 board is selected, see documentation/ESP32-C3_sound_only.md) -------------
#if defined CONFIG_IDF_TARGET_ESP32C3
#define SOUND_ONLY_C3 // Throttle PWM signal in, I2S sound out. No ESC, servo, light, shaker, trailer, dashboard, battery and WiFi support

// Vehicle classes. CLASS_ALL contains all of them, the class can be selected on the WiFi page. The sounds are compressed, so the selected engine and
// horn have to be unpacked first. This takes a few seconds, but only, if they were not used recently.
// The other ones only contain the engines and horns of one class, but with the original, uncompressed sounds and without waiting.
#define CLASS_ALL 0      // All vehicles
#define CLASS_OFFROAD 1  // Crawler, 4x4, pickup, military truck, tank
#define CLASS_BASHER 2   // Monster truck, muscle car, pickup. Tires are squealing, if you accelerate hard
#define CLASS_DRIFTER 3  // Sports car, muscle car. Tires are squealing at high throttle as well
#define CLASS_TRUCK 4    // US and European trucks
#define CLASS_MACHINE 5  // Excavator, wheel loader, dozer, tractor, locomotive

#if not defined VEHICLE_CLASS
#define VEHICLE_CLASS CLASS_ALL // <------- Included vehicles: all of them, or only one class
#endif
#define DEFAULT_CLASS CLASS_OFFROAD // CLASS_ALL only: selected class, until another one is saved

#define THROTTLE_PWM_PIN 7 // Receiver throttle signal (max. 3.3V!), connected via 1kOhm resistor in series
#define HORN_PWM_PIN 8     // Horn pin: any button or switch channel of the receiver (max. 3.3V!), connected via 1kOhm resistor in series. Optional, can stay unconnected
#define I2S_BCLK_PIN 4     // MAX98357A BCLK
#define I2S_LRC_PIN 5      // MAX98357A LRC (WS)
#define I2S_DOUT_PIN 6     // MAX98357A DIN

// Default values, valid until other settings are saved with the WiFi configuration page or the serial test menu (type "reset" to go back to them)
#define ENGINE_VOLUME_PERCENTAGE 200 // 0 - 400%
#define HORN_VOLUME_PERCENTAGE 200   // 0 - 400%
#define SPEAKER_TYPE SPEAKER_SMALL   // SPEAKER_SMALL = up to 2W, SPEAKER_BIG = 3 to 5W, SPEAKER_ORIGINAL = sound is not adapted to the speaker
#define ENGINE_NUMBER 1 // Default engine sound of the class, list see "src/soundClassesC3.h". The vehicle in "1_Vehicle.h" is only used for the driving simulation
#define HORN_NUMBER 1   // Default horn of the class, list see "src/soundClassesC3.h"
#define I2S_PEAK_PERCENTAGE 62    // Loud peaks are softly limited to this digital level. 62% = 3.1V = max. 1.2W (sine) @ 4 Ohm, if the GAIN pin
// of the MAX98357A is not connected (9dB). OK for a 4 Ohm 2W speaker. The amplifier would be clipping above 65%, if it is supplied with 3.3V
const uint32_t pwmFailsafeTimeout = 102; // Throttle failsafe is triggered after this timeout in milliseconds (same as "sbusFailsafeTimeout")

// Engine start / stop (there is no channel for it)
const uint16_t engineStartThrottle = 25;   // The engine starts above this throttle position (0 - 500). 25 = about 50 microseconds from neutral, 100 = original value
const uint32_t engineOffDelay = 15000;     // The engine stops after this time in neutral in milliseconds

// Horn button (horn pin): quickly press and release it, or quickly switch it on and off. A longer press is ignored, so the channel can still be used for
// something else. It also receives the quick press, because it is connected directly to the receiver!
const uint16_t hornTapTime = 400;      // Max. duration (ms). Longer = no horn
const uint16_t hornTapRest = 500;      // The button has to be released for this time before (ms)
const uint16_t hornTapThreshold = 200; // Button is detected above this distance from 1500 microseconds

// Voice comments (CLASS_ALL only), for example at the engine start, full throttle or while reversing. Own recordings: see "tools/makeVoices.py"
#define VOICE_COMMENTS VOICE_OFF    // Default value: VOICE_OFF, VOICE_SOMETIMES or VOICE_OFTEN. Easier: change it with the WiFi configuration page
#define VOICE_VOLUME_PERCENTAGE 200 // 0 - 400%

// Optional winch sound, played while the horn button is held. For vehicles with a winch on the same channel
#define WINCH_SOUND false          // Default value. Easier: switch it on with the WiFi configuration page, or type c1 in the serial test menu
#define WINCH_VOLUME_PERCENTAGE 50 // 0 - 200%

// Horn sequence without additional channel: stand still, then flick the throttle shortly forward - reverse - forward - reverse and release it.
// Also working, if you start with reverse. WARNING: the ESC is receiving these pulses as well, so your vehicle will twitch!
#define HORN_SEQUENCE // Comment it out, if you don't want it
const uint16_t hornSequenceRest = 1000;    // Throttle has to be in neutral for this time before the sequence (ms)
const uint16_t hornSequenceThreshold = 80; // A flick is detected above this distance from neutral (microseconds, 80 = about 11% throttle)
const uint16_t hornSequenceFlick = 500;    // Max. duration of every flick and every pause in between (ms)
const uint16_t hornSequenceTime = 3000;    // Max. duration of the entire sequence (ms)

// WiFi configuration page (engine, horn, volume). Network name and password see "default_ssid" and "default_password" below. The page opens
// automatically on most phones. Otherwise open http://4.3.2.1
// WiFi is using the same 2.4GHz band as your RC system and needs additional current. So it is only on for a short time after switching on.
#define WIFI_CONFIG // Comment it out, if you don't want it
const uint32_t wifiConfigTimeout = 180000; // WiFi is switched off, if the page was not open for this time (ms)
const uint32_t wifiDisconnectTimeout = 30000; // ... or if all phones are disconnected for this time (ms). Not before the first one was connected
#define WIFI_CONFIG_POWER WIFI_POWER_8_5dBm // Low transmission power is enough for a few meters
#define SONG_VOLUME_PERCENTAGE 150 // 0 - 400%. Songs are streamed by the browser of your phone
#define WIFI_CONFIG_IP 4, 3, 2, 1 // Address of the page. Some phones don't open it automatically with a local address like 192, 168, 4, 1

// The ESC is connected directly to the receiver, so your vehicle has no simulated inertia. The engine sound is following the throttle directly
// as well, if defined (always "crawler mode", see "8_Sound.h"). Comment it out, if you want the sound of a slowly accelerating, heavy vehicle.
#define DIRECT_ESC_RESPONSE
#if defined DIRECT_ESC_RESPONSE
#define HYDROSTATIC_MODE // allows to change the direction without waiting in neutral, see "3_ESC.h"
#endif
#endif

#if not defined SOUND_ONLY_C3
#include <WiFi.h>
#endif

/* GENERAL SETTINGS *********************************************************************************************************************************
 *  Have a look at the serial monitor in order to check the current settings of your vehicle!
 *  The required login informations for the browser based configuration via 192.186.4.1 can also be found there.
 */

// Hardware settings -------------------------------------------------------------------------------------------------------------------------------
 #define WEMOS_D1_MINI_ESP32 // Software is running on ESP32 RC Trailer controller, if defined (Headlights on GPIO 22 instead of 3, no cab lights support)

// Debug settings -----------------------------------------------------------------------------------------------------------------------------------
// DEBUG options can slow down the playback loop! Only uncomment them for debugging, may slow down your system!
//#define DEBUG // More infos such as EEPROM dump on serial monitor, if defined
//#define CHANNEL_DEBUG // uncomment it for input signal & general debugging informations
//#define ESC_DEBUG // uncomment it to debug the ESC
//#define AUTO_TRANS_DEBUG // uncomment it to debug the automatic transmission
//#define MANUAL_TRANS_DEBUG // uncomment it to debug the manual transmission
//#define TRACKED_DEBUG // debugging tracked vehicle mode
//#define SERVO_DEBUG // uncomment it for servo calibration in BUS communication mode
//#define ESPNOW_DEBUG  // uncomment for additional ESP-NOW messages
//#define CORE_DEBUG // Don't use this!

// EEPROM settings ---------------------------------------------------------------------------------------------------------------------------------
uint8_t eeprom_id = 6; // change this id (between 1 and 255, compare with serial monitor), if you want to restore EEPROM defaults (executed if different) <<------------- NOTE!
//#define ERASE_EEPROM_ON_BOOT // EEPROM is completely overwritten, if defined! Never define it, vehicle will not work!
// only define it in order to clean up junk from old projects in your EEPROM

// Wireless settings -------------------------------------------------------------------------------------------------------------------------------
// #define ENABLE_WIRELESS // Define this, if you want to use an ESP-Now wireless trailer or the WiFi configuration via 192.168.4.1

/* Wifi & ESP-Now and ESP-Now transmission power: less power = less speaker noise & longer battery life. Valid options are:
WIFI_POWER_19_5dBm = 78     // full power
WIFI_POWER_19dBm = 76
WIFI_POWER_18_5dBm = 74
WIFI_POWER_17dBm = 68
WIFI_POWER_15dBm = 60
WIFI_POWER_13dBm = 52
WIFI_POWER_11dBm = 44
WIFI_POWER_8_5dBm = 34
WIFI_POWER_7dBm = 28         // recommended setting
WIFI_POWER_5dBm = 20
WIFI_POWER_2dBm = 8          // lowest setting, WiFi may become weak
*/ 
#if not defined SOUND_ONLY_C3
wifi_power_t cpType = WIFI_POWER_7dBm; // Only use values from above!
#endif

// WiFi settings (for vehicle configuration website, open 192.168.4.1 in your browser)--------------------------------------------------------------
// Note: if these credentials were changed, using the configuration website, 
// you can find the current ones in the serial monitor!
String default_ssid = "My_Truck"; // Select this network
String default_password = "123456789"; // Then enter this password

// Configuration website settings -------------------------------------------------------------------------------------------------------------------
#define USE_CSS // Simple, unformatted Website style is used, if not defined
#define MODERN_CSS // Use modern CSS with scaling for better adaption between different devices

// How to read Flash Memory (ignore it, for testing only): ------------------------------------------------------------------------------------------
// Read firmware from ESP32 in terminal below:
// ~/.platformio/packages/tool-esptoolpy/esptool.py -p /dev/cu.SLAB_USBtoUART -b 115200 read_flash 0x00000 0x400000 flash_dump.bin
// export PATH=$PATH:/path/to/python