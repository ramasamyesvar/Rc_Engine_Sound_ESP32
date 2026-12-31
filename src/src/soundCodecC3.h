/* Decoder for the compressed sounds of CLASS_ALL (sound only version for ESP32-C3)

   - Input: 8 bit samples, compressed to about 2.5 bit per sample by "tools/soundEncoder.cpp"
   - Principle: modified discrete cosine transform (MDCT) with 128, 256 or 512 frequencies, quantized with a different accuracy for
     every frequency band and stored with an adaptive range coder. Similar to MP3 or AAC, but without additional samples at the
     beginning and the end, so that engine sounds can be repeated without gaps
   - Only integers are used, so the result is exactly the same on the ESP32-C3 and on the computer (verified with a checksum)

   This file is used by the encoder as well and doesn't depend on Arduino.
*/

#pragma once

#include <stdint.h>
#include <string.h>

namespace SoundCodec
{
constexpr int MAX_HOP = 512;     // Samples per block
constexpr int BANDS = 25;        // Frequency bands
constexpr int LEVELS = 9;        // The probabilities depend on the magnitude of the neighbours (LEVELS x LEVELS)
constexpr int MAGNITUDES = 14;   // Larger ones are using an escape code
constexpr int ESCAPES = 16;
constexpr int GAINS = 24;
constexpr int PROBABILITIES = LEVELS * LEVELS * MAGNITUDES + ESCAPES + 2 + 2 * GAINS;
constexpr int FIRST_GAIN = 12;   // Expected gain of the first block
constexpr int MAX_STEP = 35;
constexpr int HEADER_BYTES = 3 + BANDS;

// First frequency of every band, for 512 frequencies
constexpr uint16_t bandEdges[BANDS + 1] = {0, 2, 4, 6, 8, 10, 12, 15, 18, 22, 27, 33, 40, 48, 58, 70, 85, 103, 125, 152, 184, 223, 270, 327, 396, 512};

inline int bandEdge(int band, int hop)
{
  return (bandEdges[band] * hop + MAX_HOP / 2) / MAX_HOP;
}

// sin(0 to 90 degrees) x 2^30, calculated by the compiler
struct SineTable
{
  int32_t value[2 * MAX_HOP + 1];
  constexpr SineTable() : value()
  {
    for (int i = 0; i <= 2 * MAX_HOP; i++)
    {
      double x = 1.5707963267948966 * i / (2 * MAX_HOP);
      double term = x, sum = x;
      for (int n = 1; n < 12; n++)
      {
        term = -term * x * x / ((2 * n) * (2 * n + 1));
        sum += term;
      }
      value[i] = (int32_t)(sum * 1073741824.0 + 0.5);
    }
  }
};
static constexpr SineTable sineTable;

// Angle: 0 to 4 * MAX_HOP (= 180 degrees)
inline int32_t sine(int angle)
{
  return sineTable.value[angle <= 2 * MAX_HOP ? angle : 4 * MAX_HOP - angle];
}
inline int32_t cosine(int angle)
{
  return angle <= 2 * MAX_HOP ? sineTable.value[2 * MAX_HOP - angle] : -sineTable.value[angle - 2 * MAX_HOP];
}
inline int32_t multiply(int32_t a, int32_t b)
{
  return (int32_t)(((int64_t)a * b) >> 30);
}

inline int levelOf(int sum)
{
  static constexpr uint8_t levels[16] = {0, 1, 2, 3, 4, 4, 5, 5, 6, 6, 6, 7, 7, 7, 7, 7};
  return sum < 16 ? levels[sum] : 8;
}

// Probability of a 1, average of a fast and a slow adaptation
struct Probability
{
  uint16_t fast, slow;

  void init(uint8_t value)
  {
    fast = slow = value * 257;
  }
  uint32_t get() const
  { // 15 bit
    uint32_t p = ((uint32_t)fast + slow) >> 2;
    return p < 64 ? 64 : (p > 32704 ? 32704 : p);
  }
  void update(int bit)
  {
    if (bit)
    {
      fast += (65535 - fast) >> 4;
      slow += (65535 - slow) >> 7;
    }
    else
    {
      fast -= fast >> 4;
      slow -= slow >> 7;
    }
  }
};

struct Model
{
  Probability magnitude[LEVELS * LEVELS][MAGNITUDES];
  Probability escape[ESCAPES];
  Probability gainChange[2]; // changed, lower
  Probability gain[2][GAINS];

  void init(const uint8_t *values)
  {
    Probability *p = &magnitude[0][0];
    for (int i = 0; i < PROBABILITIES; i++)
      p[i].init(values ? values[i] : 128);
  }
};
static_assert(sizeof(Model) == PROBABILITIES * sizeof(Probability), "The model has to be a simple list of probabilities");

class RangeDecoder
{
public:
  void begin(const uint8_t *data)
  {
    input = data;
    range = 0xFFFFFFFF;
    code = 0;
    for (int i = 0; i < 4; i++)
      code = (code << 8) | *input++;
  }
  int readBit(Probability &p)
  {
    uint32_t bound = (range >> 15) * p.get();
    int result = code < bound;
    if (result)
    {
      range = bound;
    }
    else
    {
      code -= bound;
      range -= bound;
    }
    p.update(result);
    normalize();
    return result;
  }
  int readPlainBit()
  {
    range >>= 1;
    int result = code >= range;
    if (result)
      code -= range;
    normalize();
    return result;
  }

private:
  void normalize()
  {
    while (range < (1u << 24))
    {
      range <<= 8;
      code = (code << 8) | *input++;
    }
  }
  const uint8_t *input;
  uint32_t range, code;
};

// About 14kB, so it should not be on the stack
class Decoder
{
public:
  // "probabilities" are the start values, see "c3Probabilities"
  void begin(const uint8_t *data, uint32_t sampleCount, const uint8_t *probabilities)
  {
    hop = 128 << data[0];
    lastFrequency = data[1] | data[2] << 8;
    memcpy(steps, data + 3, BANDS);
    range.begin(data + HEADER_BYTES);
    model.init(probabilities);
    gain = FIRST_GAIN;
    remaining = sampleCount;
    memset(magnitudes, 0, sizeof(magnitudes));
    memset(overlap, 0, sizeof(overlap));
    block(NULL);
  }

  // Writes the next samples (max. MAX_HOP). Returns their number, 0 = finished
  uint32_t read(int8_t *output)
  {
    if (remaining == 0)
      return 0;
    return block(output);
  }

private:
  RangeDecoder range;
  Model model;
  int hop, lastFrequency, gain;
  uint32_t remaining;
  uint8_t steps[BANDS];
  uint16_t magnitudes[2][MAX_HOP + 1]; // previous and current block, the last one is always 0
  int32_t spectrum[MAX_HOP];
  int32_t real[MAX_HOP / 2], imaginary[MAX_HOP / 2];
  int32_t overlap[MAX_HOP]; // second half of the previous block

  int readMagnitude(Probability *p)
  {
    int m = 0;
    while (m < MAGNITUDES && range.readBit(p[m]))
      m++;
    if (m == MAGNITUDES)
    {
      int bits = 0;
      while (bits < ESCAPES - 1 && range.readBit(model.escape[bits]))
        bits++;
      int value = 1;
      for (int i = 0; i < bits; i++)
        value = value << 1 | range.readPlainBit();
      m += value - 1;
    }
    return m;
  }

  void readSpectrum()
  {
    static constexpr int32_t powers[4] = {16384, 19484, 23170, 27554}; // 2^(0, 1/4, 2/4, 3/4)

    if (range.readBit(model.gainChange[0]))
    {
      int lower = range.readBit(model.gainChange[1]);
      int change = 1;
      while (change < GAINS - 1 && range.readBit(model.gain[lower][change]))
        change++;
      gain += lower ? -change : change;
    }

    const uint16_t *previous = magnitudes[0];
    uint16_t *current = magnitudes[1];
    memset(spectrum, 0, sizeof(spectrum));
    memset(current, 0, sizeof(magnitudes[1]));
    int k = 0;
    int last = 0, secondLast = 0;
    for (int band = 0; band < BANDS && k <= lastFrequency; band++)
    {
      int end = bandEdge(band + 1, hop);
      int step = gain + (int)steps[band] - 128;
      step = step < 0 ? 0 : (step > MAX_STEP ? MAX_STEP : step);
      for (; k < end && k <= lastFrequency; k++)
      {
        int before = 2 * previous[k] + previous[k + 1] + (k > 0 ? previous[k - 1] : 0);
        int m = readMagnitude(model.magnitude[levelOf(2 * last + secondLast) * LEVELS + levelOf(before)]);
        secondLast = last;
        last = m;
        current[k] = m;
        if (m)
        { // x 2^10
          int32_t value = (int32_t)(((int64_t)(m * 32 - 1) * powers[step & 3] << (step >> 2)) >> 9);
          spectrum[k] = range.readPlainBit() ? -value : value;
        }
      }
    }
    memcpy(magnitudes[0], magnitudes[1], sizeof(magnitudes[0]));
  }

  // Type 4 discrete cosine transform of "spectrum" with a complex fast Fourier transform of half the size. The result is in "spectrum" again
  void transform()
  {
    const int size = hop / 2;
    const int unit = MAX_HOP / hop; // Angle: pi / (4 * hop)

    for (int n = 0; n < size; n++)
    {
      int32_t c = cosine((4 * n + 1) * unit), s = sine((4 * n + 1) * unit);
      int32_t a = spectrum[2 * n], b = spectrum[hop - 1 - 2 * n];
      real[n] = multiply(a, c) + multiply(b, s);
      imaginary[n] = multiply(b, c) - multiply(a, s);
    }

    // Bit reversal
    for (int i = 1, j = 0; i < size; i++)
    {
      int bit = size >> 1;
      for (; j & bit; bit >>= 1)
        j ^= bit;
      j ^= bit;
      if (i < j)
      {
        int32_t t = real[i];
        real[i] = real[j];
        real[j] = t;
        t = imaginary[i];
        imaginary[i] = imaginary[j];
        imaginary[j] = t;
      }
    }

    for (int length = 2; length <= size; length <<= 1)
    {
      const int half = length / 2;
      const int angle = 8 * MAX_HOP / length; // 2 * pi / length
      for (int n = 0; n < half; n++)
      {
        int32_t c = cosine(n * angle), s = sine(n * angle);
        for (int i = n; i < size; i += length)
        {
          int32_t r = multiply(real[i + half], c) + multiply(imaginary[i + half], s);
          int32_t m = multiply(imaginary[i + half], c) - multiply(real[i + half], s);
          real[i + half] = real[i] - r;
          imaginary[i + half] = imaginary[i] - m;
          real[i] += r;
          imaginary[i] += m;
        }
      }
    }

    for (int k = 0; k < size; k++)
    {
      int32_t c = cosine((4 * k + 1) * unit), s = sine((4 * k + 1) * unit);
      spectrum[2 * k] = multiply(real[k], c) + multiply(imaginary[k], s);
      spectrum[hop - 1 - 2 * k] = multiply(real[k], s) - multiply(imaginary[k], c);
    }
  }

  uint32_t block(int8_t *output)
  {
    const int unit = MAX_HOP / hop;
    const int half = hop / 2;
    const int32_t scale = hop == 512 ? 67108864 : (hop == 256 ? 94906266 : 134217728); // sqrt(2 / hop) x 2^30

    readSpectrum();
    transform();

    // First half of the block + second half of the previous one, sine window
    uint32_t count = remaining < (uint32_t)hop ? remaining : hop;
    for (int i = 0; output && i < (int)count; i++)
    {
      int32_t value = i < half ? spectrum[i + half] : -spectrum[hop + half - 1 - i];
      value = multiply(value, sine((2 * i + 1) * unit)) + overlap[i];
      int32_t sample = (int32_t)(((int64_t)value * scale + ((int64_t)1 << 39)) >> 40);
      output[i] = sample < -128 ? -128 : (sample > 127 ? 127 : sample);
    }
    for (int i = 0; i < hop; i++)
    {
      int32_t value = i < half ? -spectrum[half - 1 - i] : -spectrum[i - half];
      overlap[i] = multiply(value, cosine((2 * i + 1) * unit));
    }

    if (!output)
      return 0;
    remaining -= count;
    return count;
  }
};

// FNV-1a
inline uint32_t checksum(const int8_t *data, uint32_t count)
{
  uint32_t hash = 2166136261u;
  for (uint32_t i = 0; i < count; i++)
    hash = (hash ^ (uint8_t)data[i]) * 16777619u;
  return hash;
}
} // namespace SoundCodec
