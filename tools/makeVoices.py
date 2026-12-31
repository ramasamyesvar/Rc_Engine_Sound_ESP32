#!/usr/bin/env python3
"""Creates the voice comments in tools/voices with the speech model Qwen3-TTS, which follows acting directions like "yell like a cowboy".
It has the Apache 2.0 license, so the comments may be published. This script requires a Mac with Apple chip and Python 3.11 or later.

    python3 -m pip install mlx-audio
    python3 tools/makeVoices.py takes            creates 4 takes of every comment in the folder "takes" (downloads 4.5 GB when used first)
    python3 tools/makeVoices.py takes aiden      the same with another speaker. English speakers: ryan, aiden

Every take sounds different and some are not usable. Listen to them, copy the best ones to tools/voices and remove the number of the take:

    takes/launch - Yeehaw.2.wav  ->  tools/voices/launch - Yeehaw.wav

Then add them to the firmware:

    python3 tools/makeC3SoundBank.py

You can also replace or add own recordings (16 bit WAV files), without this script. The file name defines, when it is played:

    event - text.wav

Events: start, launch (sudden full throttle), fast, cruise, brake, reverse, climb, stuck (rocking forward and backward), free, idle,
horn, stop (see src/src/voiceC3.h)
"""

import sys
import wave
from pathlib import Path

import numpy as np

MODEL = "mlx-community/Qwen3-TTS-12Hz-1.7B-CustomVoice-bf16"
TAKES = 4
RATE = 16000  # Hz
LONGEST = 36  # 1/12 s, a take which is longer went wrong
YELL = "Yelling at the top of his lungs, wildly excited, "
COMMENTS = [
    # event, name, spoken text, direction
    ("start", "Let's roll", "Let's roll!", YELL + "like a rally driver starting the race."),
    ("start", "Rise and shine", "Rise and shine.", "Soft, warm and relaxed, gently waking somebody up, with a smile."),
    ("start", "Wakey wakey", "Wakey, wakey!", "Playful sing-song voice, teasing a sleeping friend, cheeky."),
    ("launch", "Yeehaw", "Yeehaw!", YELL + "like a cowboy."),
    ("launch", "Hold on tight", "Hold on tight!", YELL + "warning the passengers on a roller coaster."),
    ("launch", "Here we go", "Here we gooo!", YELL + "rising, the last word is long and loud."),
    ("fast", "Woohoo", "Woohoo!", YELL + "cheering with joy."),
    ("fast", "Wow", "Wooow!", "Completely amazed and thrilled, loud, long drawn out."),
    ("fast", "Faster, faster", "Faster! Faster!", YELL + "urging the driver, impatient and thrilled."),
    ("cruise", "What a ride", "What a ride!", "Very happy and excited, laughing while speaking."),
    ("cruise", "Oh yeah", "Ohhh yeah!", "Cool, deep and very satisfied, relaxed, enjoying the moment."),
    ("brake", "Whoa", "Whoa!", "Shocked and scared, shouting loudly."),
    ("brake", "That was close", "That was close!", "Very relieved, breathing out, nervous laugh."),
    ("brake", "Oopsie", "Oopsie!", "Embarrassed, cute and giggling, high pitched, like a little accident happened."),
    ("reverse", "Beep beep, backing up", "Beep, beep! Backing up!", "Playful, imitating the warning beeper of a truck, cheerful."),
    ("reverse", "Watch your toes", "Watch your toes!", "Cheeky and teasing warning, amused."),
    ("climb", "Easy does it", "Easy does it.", "Very calm, quiet, slow and concentrated, almost whispering."),
    ("climb", "Come on, baby", "Come on, baby.", "Low and gentle, softly encouraging, tense, hoping it works."),
    ("climb", "Almost there", "Almost there.", "Quiet, tense and strained, holding his breath."),
    ("stuck", "Uh oh", "Uh-oh!", "Worried, comical, something went wrong."),
    ("stuck", "Wiggle wiggle", "Wiggle, wiggle!", "Silly and playful, bouncing voice."),
    ("stuck", "Give me a push", "Give me a push!", "Shouting for help, exhausted and desperate, comical."),
    ("free", "Gotcha", "Gotcha!", "Triumphant and cheeky, quick, laughing."),
    ("free", "Yes, made it", "Yes! Made it!", YELL + "triumphant, like after winning a championship."),
    ("idle", "Hello, anybody driving", "Hellooo? Anybody driving?", "Calling into an empty house, puzzled and a bit impatient, comical."),
    ("idle", "I'm getting rusty", "I'm getting rusty.", "Extremely bored, tired and monotone, sighing."),
    ("idle", "Are we there yet", "Are we there yet?", "Whining like an annoyed and bored child on the back seat, long drawn out."),
    ("horn", "Coming through", "Coming through!", "Shouting loudly over a noisy crowd, in a hurry, confident."),
    ("horn", "Out of my way", "Out of my way!", "Furious, shouting loudly and aggressively at other drivers."),
    ("stop", "Nap time", "Nap time.", "Very sleepy and yawning, slow, quiet and cosy."),
    ("stop", "That was fun", "That was fun!", "Happy, out of breath and satisfied, laughing a little."),
]


def finish(samples, rate):
    """Without silence at the beginning and at the end, 16 kHz, full volume"""
    spectrum = np.fft.rfft(np.concatenate([samples.astype(float), np.zeros(rate // 10)]))
    spectrum[int(7600 / rate * 2 * len(spectrum)):] = 0  # 16 kHz can't contain more
    samples = np.fft.irfft(spectrum)
    samples = np.interp(np.arange(0, len(samples) - 1, rate / RATE), np.arange(len(samples)), samples)
    level = np.convolve(np.abs(samples), np.ones(321) / 321, "same")
    loud = np.flatnonzero(level > 0.03 * level.max())
    samples = samples[max(0, loud[0] - 160):loud[-1] + 640]
    samples[:80] *= np.linspace(0, 1, 80)
    samples[-480:] *= np.linspace(1, 0, 480)
    return samples * 0.9 / np.max(np.abs(samples))


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    import mlx.core as mx
    from mlx_audio.tts.utils import load_model

    output = Path(sys.argv[1])
    speaker = sys.argv[2] if len(sys.argv) > 2 else "ryan"
    model = load_model(MODEL)
    output.mkdir(parents=True, exist_ok=True)
    for event, name, text, direction in COMMENTS:
        for take in range(1, TAKES + 1):
            mx.random.seed(take)
            parts = model.generate_custom_voice(text=text, speaker=speaker, language="English", instruct=direction, max_tokens=LONGEST)
            samples = finish(np.concatenate([np.array(part.audio) for part in parts]), model.sample_rate)
            with wave.open(str(output / f"{event} - {name}.{take}.wav"), "wb") as file:
                file.setparams((1, 2, RATE, 0, "NONE", ""))
                file.writeframes(np.round(samples * 32767).astype("<i2").tobytes())
        print(f"{event} - {name}")


if __name__ == "__main__":
    main()
