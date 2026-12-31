/* Encoder for the compressed sounds of CLASS_ALL (sound only version for ESP32-C3), see src/src/soundCodecC3.h
   Compiled and started by makeC3SoundBank.py

   soundEncoder input output maxBytes

   input:  uint32 number of sounds, then for every sound: uint32 number of samples, int8 samples
   output: start values of the probabilities, then for every sound: uint32 number of bytes, uint32 checksum of the decoded samples, bytes

   All sounds are using the same quality. The best quality, which is not exceeding maxBytes in total, is selected.
*/

#include "../src/src/soundCodecC3.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

using namespace SoundCodec;
using std::max;
using std::min;
using std::vector;

static const double shapeExponent = 0.6;  // Noise of a frequency band = (its energy)^shapeExponent
static const double blockExponent = 0.7;  // Noise of a block = (its energy)^blockExponent
static const double bitCost = 0.12;       // Compromise between noise and bits

class RangeEncoder
{
public:
  vector<uint8_t> output;

  void bit(Probability &p, int value)
  {
    uint32_t bound = (range >> 15) * p.get();
    if (value)
    {
      range = bound;
    }
    else
    {
      low += bound;
      range -= bound;
    }
    p.update(value);
    normalize();
  }
  void plainBit(int value)
  {
    range >>= 1;
    if (value)
      low += range;
    normalize();
  }
  void finish()
  {
    for (int i = 0; i < 5; i++)
      shift();
    output.erase(output.begin()); // always 0
    while (output.size() > 1 && output.back() == 0)
      output.pop_back(); // the next sound is starting here, so 4 bytes are needed below
    output.insert(output.end(), 4, 0);
  }

private:
  uint64_t low = 0;
  uint32_t range = 0xFFFFFFFF;
  uint8_t cache = 0;
  uint64_t pending = 1;

  void normalize()
  {
    while (range < (1u << 24))
    {
      range <<= 8;
      shift();
    }
  }
  void shift()
  {
    if ((uint32_t)low < 0xFF000000u || (low >> 32))
    {
      uint8_t carry = low >> 32;
      do
      {
        output.push_back(cache + carry);
        cache = 0xFF;
      } while (--pending);
      cache = (uint8_t)(low >> 24);
    }
    pending++;
    low = (low & 0x00FFFFFF) << 8;
  }
};

struct Sound
{
  vector<int8_t> samples;
  vector<vector<float>> spectrum[3]; // for every block size
  double energy = 0;
};
struct Result
{
  vector<uint8_t> data;
  vector<int8_t> decoded;
};
struct Counter
{ // For the start values of the probabilities
  double ones[PROBABILITIES] = {0}, all[PROBABILITIES] = {0};
};

static vector<float> cosines[3];

static void parallel(int count, const std::function<void(int)> &function)
{
  std::atomic<int> next{0};
  vector<std::thread> threads;
  for (unsigned i = 0; i < max(1u, std::thread::hardware_concurrency() - 1); i++)
    threads.emplace_back([&] { for (int n; (n = next++) < count;) function(n); });
  for (auto &thread : threads)
    thread.join();
}

static void analyze(Sound &sound)
{
  const int count = sound.samples.size();
  for (int8_t sample : sound.samples)
    sound.energy += (double)sample * sample / count;
  for (int size = 0; size < 3; size++)
  {
    const int hop = 128 << size;
    const int blocks = (count + hop - 1) / hop + 1;
    vector<float> window(2 * hop);
    for (int block = 0; block < blocks; block++)
    {
      for (int i = 0; i < 2 * hop; i++)
      { // Mirrored at the beginning and the end
        int position = (block - 1) * hop + i;
        while (position < 0 || position >= count)
          position = position < 0 ? -1 - position : 2 * count - 1 - position;
        window[i] = sound.samples[position] * sin(M_PI * (i + 0.5) / (2 * hop));
      }
      vector<float> spectrum(hop);
      for (int k = 0; k < hop; k++)
      {
        const float *c = &cosines[size][k * 2 * hop];
        float sum = 0;
        for (int i = 0; i < 2 * hop; i++)
          sum += window[i] * c[i];
        spectrum[k] = sum;
      }
      sound.spectrum[size].push_back(spectrum);
    }
  }
}

static Result encode(const Sound &sound, int size, double quality, const uint8_t *probabilities, Counter *counter)
{
  const auto &spectrum = sound.spectrum[size];
  const int hop = 128 << size, blocks = spectrum.size();
  int edges[BANDS + 1];
  for (int band = 0; band <= BANDS; band++)
    edges[band] = bandEdge(band, hop);

  // Accuracy of every frequency band and every block
  vector<double> average(BANDS), shape(BANDS), loudness(blocks);
  vector<vector<double>> energy(blocks, vector<double>(BANDS));
  double total = 0, meanLoudness = 0;
  for (int band = 0; band < BANDS; band++)
  {
    int width = edges[band + 1] - edges[band];
    for (int block = 0; block < blocks && width; block++)
    {
      for (int k = edges[band]; k < edges[band + 1]; k++)
        energy[block][band] += spectrum[block][k] * spectrum[block][k] / width;
      average[band] += energy[block][band] / blocks;
    }
    total += average[band] * width / hop;
  }
  total = max(total, 1e-3);
  for (int band = 0; band < BANDS; band++)
    shape[band] = pow(max(average[band], 1e-3) / total, shapeExponent);
  for (int block = 0; block < blocks; block++)
  {
    for (int band = 0; band < BANDS; band++)
      loudness[block] += energy[block][band] * (edges[band + 1] - edges[band]) / hop / shape[band];
    meanLoudness += loudness[block] / blocks;
  }
  meanLoudness = max(meanLoudness, 1e-6);

  uint8_t steps[BANDS];
  for (int band = 0; band < BANDS; band++)
    steps[band] = min(255L, max(0L, 128 + lround(2 * log2(shape[band]))));
  vector<int> gains(blocks);
  for (int block = 0; block < blocks; block++)
    gains[block] = lround(2 * log2(12 * quality * quality * total * pow(max(loudness[block] / meanLoudness, 1e-4), blockExponent)));
  for (int block = 1; block + 1 < blocks; block++)
  { // Saves some bits
    if (gains[block + 1] == gains[block - 1] && abs(gains[block] - gains[block - 1]) == 1)
      gains[block] = gains[block - 1];
  }

  Result result;
  RangeEncoder range;
  std::unique_ptr<Model> model(new Model);
  model->init(probabilities);
  Probability *first = &model->magnitude[0][0];
  auto writeBit = [&](Probability &p, int bit) {
    if (counter)
    {
      counter->ones[&p - first] += bit;
      counter->all[&p - first]++;
    }
    range.bit(p, bit);
  };
  static const vector<float> bits = [] {
    vector<float> table(32769);
    for (int i = 1; i <= 32768; i++)
      table[i] = -log2(i / 32768.0);
    table[0] = 15;
    return table;
  }();
  auto costOf = [&](Probability *p, int m) {
    double cost = m ? 1 : 0; // sign
    for (int i = 0; i < min(m, MAGNITUDES); i++)
      cost += bits[p[i].get()];
    if (m < MAGNITUDES)
      return cost + bits[32768 - p[m].get()];
    return cost + 2 * log2(m - MAGNITUDES + 1) + 1;
  };

  vector<uint16_t> previous(hop + 1), current(hop + 1);
  vector<vector<int>> values(blocks, vector<int>(hop));
  int lastFrequency = 0;
  // The last frequency has to be known in advance
  auto stepOf = [&](int block, int band) { return min(MAX_STEP, max(0, gains[block] + steps[band] - 128)); };
  for (int block = 0; block < blocks; block++)
    for (int band = 0; band < BANDS; band++)
      for (int k = edges[band]; k < edges[band + 1]; k++)
        if (fabs(spectrum[block][k]) / pow(2, stepOf(block, band) / 4.0) > 0.7)
          lastFrequency = max(lastFrequency, k);

  int gain = FIRST_GAIN;
  for (int block = 0; block < blocks; block++)
  {
    int change = min(GAINS - 1, max(1 - GAINS, gains[block] - gain));
    gain += change;
    gains[block] = gain;
    writeBit(model->gainChange[0], change != 0);
    if (change)
    {
      int lower = change < 0;
      writeBit(model->gainChange[1], lower);
      for (int i = 1; i < GAINS - 1; i++)
      {
        writeBit(model->gain[lower][i], abs(change) > i);
        if (abs(change) <= i)
          break;
      }
    }

    std::fill(current.begin(), current.end(), 0);
    int last = 0, secondLast = 0;
    for (int band = 0; band < BANDS; band++)
    {
      double step = pow(2, stepOf(block, band) / 4.0);
      for (int k = edges[band]; k < edges[band + 1] && k <= lastFrequency; k++)
      {
        int before = 2 * previous[k] + previous[k + 1] + (k > 0 ? previous[k - 1] : 0);
        Probability *p = model->magnitude[levelOf(2 * last + secondLast) * LEVELS + levelOf(before)];
        double value = fabs(spectrum[block][k]) / step;
        int best = 0;
        double bestCost = 1e30;
        for (int m = (int)value + 1; m >= max(0, (int)value - 1); m--)
        {
          double error = value - (m ? m - 1 / 32.0 : 0);
          double cost = error * error + bitCost * costOf(p, m);
          if (cost < bestCost)
          {
            bestCost = cost;
            best = m;
          }
        }
        for (int i = 0; i < MAGNITUDES; i++)
        {
          writeBit(p[i], best > i);
          if (best <= i)
            break;
        }
        if (best >= MAGNITUDES)
        {
          int escape = best - MAGNITUDES + 1, length = 0;
          while (escape >> (length + 1))
            length++;
          for (int i = 0; i < min(length + 1, ESCAPES - 1); i++)
            writeBit(model->escape[i], i < length);
          for (int i = length - 1; i >= 0; i--)
            range.plainBit(escape >> i & 1);
        }
        if (best)
          range.plainBit(spectrum[block][k] < 0);
        secondLast = last;
        last = best;
        current[k] = best;
      }
    }
    previous = current;
  }
  range.finish();
  result.data = {(uint8_t)size, (uint8_t)lastFrequency, (uint8_t)(lastFrequency >> 8)};
  result.data.insert(result.data.end(), steps, steps + BANDS);
  result.data.insert(result.data.end(), range.output.begin(), range.output.end());
  return result;
}

static void decode(Result &result, uint32_t count, const uint8_t *probabilities)
{
  std::unique_ptr<Decoder> decoder(new Decoder);
  int8_t buffer[MAX_HOP];
  decoder->begin(result.data.data(), count, probabilities);
  while (uint32_t length = decoder->read(buffer))
    result.decoded.insert(result.decoded.end(), buffer, buffer + length);
}

int main(int argc, char **argv)
{
  if (argc != 4)
    return fprintf(stderr, "soundEncoder input output maxBytes\n"), 1;
  FILE *file = fopen(argv[1], "rb");
  uint32_t count;
  if (!file || fread(&count, 4, 1, file) != 1)
    return fprintf(stderr, "can't read %s\n", argv[1]), 1;
  vector<Sound> sounds(count);
  for (Sound &sound : sounds)
  {
    uint32_t length;
    if (fread(&length, 4, 1, file) != 1)
      return 1;
    sound.samples.resize(length);
    if (fread(sound.samples.data(), 1, length, file) != length)
      return 1;
  }
  fclose(file);

  for (int size = 0; size < 3; size++)
  {
    const int hop = 128 << size;
    cosines[size].resize(2 * hop * hop);
    for (int k = 0; k < hop; k++)
      for (int i = 0; i < 2 * hop; i++)
        cosines[size][k * 2 * hop + i] = sqrt(2.0 / hop) * cos(M_PI / hop * (i + 0.5 + hop / 2.0) * (k + 0.5));
  }
  parallel(count, [&](int i) { analyze(sounds[i]); });

  uint8_t probabilities[PROBABILITIES];
  memset(probabilities, 128, sizeof(probabilities));
  vector<Result> results(count);
  vector<Counter> counters(count);
  auto encodeAll = [&](double quality) {
    parallel(count, [&](int i) {
      results[i].data.clear();
      for (int size = 0; size < 3; size++)
      {
        std::unique_ptr<Counter> counter(new Counter);
        Result result = encode(sounds[i], size, quality, probabilities, counter.get());
        if (results[i].data.empty() || result.data.size() < results[i].data.size())
        {
          results[i] = result;
          counters[i] = *counter;
        }
      }
    });
    size_t bytes = 0;
    for (const Result &result : results)
      bytes += result.data.size();
    return bytes;
  };
  auto train = [&] {
    for (int p = 0; p < PROBABILITIES; p++)
    {
      double ones = 0.5, all = 1;
      for (const Counter &counter : counters)
      { // Every sound has the same weight, because the start values are more important for short ones
        double weight = 1 / (1 + counter.all[p] / 100);
        ones += counter.ones[p] * weight;
        all += counter.all[p] * weight;
      }
      probabilities[p] = min(254L, max(1L, lround(ones / all * 255)));
    }
  };

  const double maxBytes = atof(argv[3]);
  double low = 0.01, high = 0.5; // low = best quality
  encodeAll(0.09);
  train();
  encodeAll(0.09);
  train();
  for (int i = 0; i < 9; i++)
  {
    double middle = sqrt(low * high);
    (encodeAll(middle) > maxBytes ? low : high) = middle;
  }
  size_t bytes = encodeAll(high);

  parallel(count, [&](int i) { decode(results[i], sounds[i].samples.size(), probabilities); });
  file = fopen(argv[2], "wb");
  fwrite(probabilities, 1, sizeof(probabilities), file);
  double samples = 0, energy = 0, noise = 0;
  for (uint32_t i = 0; i < count; i++)
  {
    const vector<int8_t> &original = sounds[i].samples, &decoded = results[i].decoded;
    if (decoded.size() != original.size())
      return fprintf(stderr, "sound %u: wrong length\n", i), 1;
    double soundEnergy = 0, soundNoise = 0;
    for (size_t k = 0; k < original.size(); k++)
    {
      soundEnergy += original[k] * original[k];
      soundNoise += (original[k] - decoded[k]) * (original[k] - decoded[k]);
    }
    if (soundNoise > soundEnergy * 0.2 && soundNoise > original.size())
      return fprintf(stderr, "sound %u: too much noise\n", i), 1;
    samples += original.size();
    energy += soundEnergy;
    noise += soundNoise;
    uint32_t header[2] = {(uint32_t)results[i].data.size(), checksum(decoded.data(), decoded.size())};
    fwrite(header, 4, 2, file);
    fwrite(results[i].data.data(), 1, results[i].data.size(), file);
  }
  fclose(file);
  printf("%u sounds, %.0f samples, %zu bytes, %.2f bit per sample, signal to noise ratio %.1f dB, quality %.4f\n", count, samples, bytes, bytes * 8 / samples,
         10 * log10(energy / noise), high);
  return 0;
}
