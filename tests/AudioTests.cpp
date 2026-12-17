#include "rechigros/audio/AudioEngine.hpp"
#include "rechigros/audio/BufferAccess.hpp"
#include "rechigros/audio/Decoder.hpp"
#include "rechigros/audio/Mixer.hpp"
#include "rechigros/audio/MusicBlock.hpp"
#include "rechigros/audio/OutputAnchorState.hpp"
#include "rechigros/audio/OutputClockSnapshot.hpp"
#include "rechigros/audio/PlaybackSeek.hpp"
#include "rechigros/audio/PlaybackTimeline.hpp"
#include "rechigros/audio/ScheduledEffects.hpp"
#include "rechigros/audio/OutputTiming.hpp"
#include "rechigros/audio/EventQueue.hpp"
#include "rechigros/audio/LiveHitQueue.hpp"
#include "rechigros/audio/SkinSoundEffects.hpp"

#include "rechigros/game/GameConstants.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include "TestScratch.hpp"
#include "AudioCodecFixtures.hpp"
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace {
void require(bool condition, const char* message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
  }
}

bool close(double first, double second, double epsilon = 1e-5) {
  return std::abs(first - second) <= epsilon;
}

constexpr double kTwoPi = 6.283185307179586;

/// Serialises a 16-bit stereo PCM WAV file into memory.
std::vector<std::uint8_t> makeWav(const std::vector<float>& interleavedStereo,
    std::uint32_t sampleRate) {
  const auto frameCount = interleavedStereo.size() / 2;
  const auto dataBytes = static_cast<std::uint32_t>(frameCount * 2 * sizeof(std::int16_t));
  const auto riffSize = 36U + dataBytes;

  std::vector<std::uint8_t> out;
  out.reserve(riffSize + 8);

  auto pushU32 = [&out](std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFF));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFF));
  };
  auto pushU16 = [&out](std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFF));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
  };
  auto pushTag = [&out](const char* tag) {
    for (int index = 0; index < 4; ++index) {
      out.push_back(static_cast<std::uint8_t>(tag[index]));
    }
  };

  pushTag("RIFF");
  pushU32(riffSize);
  pushTag("WAVE");
  pushTag("fmt ");
  pushU32(16);
  pushU16(1);                                     // PCM
  pushU16(2);                                     // stereo
  pushU32(sampleRate);
  pushU32(sampleRate * 2 * sizeof(std::int16_t)); // byte rate
  pushU16(2 * sizeof(std::int16_t));              // block align
  pushU16(16);                                    // bits per sample
  pushTag("data");
  pushU32(dataBytes);

  for (const float sample : interleavedStereo) {
    const auto scaled = static_cast<int>(std::lround(
        std::clamp(static_cast<double>(sample), -1.0, 1.0) * 32767.0));
    pushU16(static_cast<std::uint16_t>(static_cast<std::int16_t>(scaled)));
  }
  return out;
}

std::vector<float> makeSine(float frequencyHz, std::uint32_t sampleRate, std::uint32_t frameCount,
    float amplitude) {
  std::vector<float> out(static_cast<std::size_t>(frameCount) * 2);
  for (std::uint32_t frame = 0; frame < frameCount; ++frame) {
    const auto value = static_cast<float>(
        std::sin(kTwoPi * static_cast<double>(frequencyHz) * static_cast<double>(frame)
            / static_cast<double>(sampleRate))) * amplitude;
    out[static_cast<std::size_t>(frame) * 2 + 0] = value;
    out[static_cast<std::size_t>(frame) * 2 + 1] = value;
  }
  return out;
}

double rms(const float* frames, std::int64_t frameCount) {
  if (frames == nullptr || frameCount <= 0) return 0.0;
  double sum = 0.0;
  for (std::int64_t index = 0; index < frameCount * 2; ++index) {
    sum += static_cast<double>(frames[index]) * static_cast<double>(frames[index]);
  }
  return std::sqrt(sum / static_cast<double>(frameCount * 2));
}

/// Counts zero crossings on the left channel to recover the signal frequency.
double measureFrequency(const float* frames, std::int64_t frameCount, std::uint32_t sampleRate) {
  if (frames == nullptr || frameCount < 2) return 0.0;
  std::int64_t crossings = 0;
  float previous = frames[0];
  for (std::int64_t frame = 1; frame < frameCount; ++frame) {
    const float current = frames[frame * 2];
    if ((previous <= 0.0F && current > 0.0F) || (previous >= 0.0F && current < 0.0F)) ++crossings;
    previous = current;
  }
  const double seconds = static_cast<double>(frameCount) / static_cast<double>(sampleRate);
  return seconds > 0.0 ? static_cast<double>(crossings) / (2.0 * seconds) : 0.0;
}

std::filesystem::path temporaryWavPath(const char* name) {
  return rechigros::test::scratchDirectory("audio") / name;
}

void testWavDecoding() {
  constexpr std::uint32_t kRate = 44100;
  constexpr std::uint32_t kFrames = 4410; // 100 ms
  constexpr float kFrequency = 440.0F;
  constexpr float kAmplitude = 0.5F;

  const auto pcm = makeSine(kFrequency, kRate, kFrames, kAmplitude);
  const auto wav = makeWav(pcm, kRate);
  const auto path = temporaryWavPath("rechigros_audio_sine.wav");
  {
    std::ofstream output{path, std::ios::binary | std::ios::trunc};
    require(output.good(), "write temporary WAV");
    output.write(reinterpret_cast<const char*>(wav.data()),
        static_cast<std::streamsize>(wav.size()));
    require(output.good(), "flush temporary WAV");
  }

  const auto decoded = rechigros::audio::Decoder::decodeFile(path, kRate);
  std::error_code ignored;
  std::filesystem::remove(path, ignored);

  require(!decoded.empty(), "WAV decode produced samples");
  require(decoded.frameCount() == static_cast<std::int64_t>(kFrames), "WAV frame count");
  require(decoded.sampleRate() == kRate, "WAV sample rate");
  require(close(decoded.durationSeconds(), 0.1, 1e-6), "WAV duration");

  // 16-bit quantisation keeps the amplitude within one LSB of the source.
  const double measuredRms = rms(decoded.data(), decoded.frameCount());
  const double expectedRms = static_cast<double>(kAmplitude) / std::sqrt(2.0);
  require(std::abs(measuredRms - expectedRms) < 0.01, "WAV RMS matches the source amplitude");

  const double measuredFrequency = measureFrequency(decoded.data(), decoded.frameCount(), kRate);
  require(std::abs(measuredFrequency - kFrequency) < 5.0, "WAV frequency recovered");

  const auto unicodePath = temporaryWavPath("audio") /
      std::filesystem::path(u8"音效/回放.wav");
  std::filesystem::create_directories(unicodePath.parent_path());
  {
    std::ofstream output(unicodePath, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(wav.data()),
        static_cast<std::streamsize>(wav.size()));
  }
  const auto unicodeDecoded = rechigros::audio::Decoder::decodeFile(unicodePath, kRate);
  require(unicodeDecoded.frameCount() == static_cast<std::int64_t>(kFrames),
      "a UTF-8 audio path decodes without changing its samples");
  std::filesystem::remove_all(unicodePath.parent_path(), ignored);
}

void testWavResampling() {
  constexpr std::uint32_t kSourceRate = 22050;
  constexpr std::uint32_t kTargetRate = 44100;
  constexpr std::uint32_t kFrames = 2205; // 100 ms

  const auto pcm = makeSine(300.0F, kSourceRate, kFrames, 0.4F);
  const auto wav = makeWav(pcm, kSourceRate);
  const auto path = temporaryWavPath("rechigros_audio_resample.wav");
  {
    std::ofstream output{path, std::ios::binary | std::ios::trunc};
    output.write(reinterpret_cast<const char*>(wav.data()),
        static_cast<std::streamsize>(wav.size()));
    require(output.good(), "write resample WAV");
  }

  const auto decoded = rechigros::audio::Decoder::decodeFile(path, kTargetRate);
  std::error_code ignored;
  std::filesystem::remove(path, ignored);

  require(!decoded.empty(), "resampled decode produced samples");
  require(decoded.sampleRate() == kTargetRate, "resampled decode reports the target rate");
  require(std::abs(decoded.durationSeconds() - 0.1) < 0.005, "resampling preserves duration");

  const double measuredFrequency = measureFrequency(decoded.data(), decoded.frameCount(), kTargetRate);
  require(std::abs(measuredFrequency - 300.0) < 8.0, "resampling preserves pitch");
}

void testCompressedDecoding() {
  using rechigros::audio::Decoder;
  using namespace rechigros::test::audio_fixtures;
  struct Fixture {
    const char* name;
    std::span<const std::uint8_t> bytes;
    double durationTolerance;
  };
  const Fixture fixtures[] = {
      {"sine.ogg", kVorbis, 0.005},
      {"sine.mp3", kMp3, 0.08},
      {"sine.flac", kFlac, 0.005},
  };
  for (const auto& fixture : fixtures) {
    const auto path = temporaryWavPath(fixture.name);
    {
      std::ofstream output{path, std::ios::binary | std::ios::trunc};
      output.write(reinterpret_cast<const char*>(fixture.bytes.data()),
          static_cast<std::streamsize>(fixture.bytes.size()));
      require(output.good(), "write compressed audio fixture");
    }
    for (const std::uint32_t rate : {24000U, 44100U, 48000U}) {
      const auto file = Decoder::decodeFile(path, rate);
      const auto memory = Decoder::decodeMemory(fixture.bytes.data(), fixture.bytes.size(), rate);
      require(!file.empty() && !memory.empty(), "compressed file and memory decode");
      require(file.sampleRate() == rate && memory.sampleRate() == rate,
          "compressed decoder honors the requested rate");
      require(file.frameCount() == memory.frameCount(), "file and memory frame counts match");
      require(std::abs(file.durationSeconds() - 0.25) < fixture.durationTolerance,
          "compressed duration survives decoding and resampling");
      const auto start = static_cast<std::int64_t>(rate * 0.09);
      const auto count = static_cast<std::int64_t>(rate * 0.10);
      require(file.frameCount() >= start + count, "compressed tone has enough PCM");
      require(std::abs(measureFrequency(file.data() + start * 2, count, rate) - 440.0) < 12.0,
          "compressed decoding preserves pitch");
      const double level = rms(file.data() + start * 2, count);
      require(level > 0.04 && level < 0.14, "compressed tone preserves audible energy");
      for (std::int64_t frame = 0; frame < file.frameCount(); ++frame) {
        const float left = file.data()[frame * 2];
        const float right = file.data()[frame * 2 + 1];
        require(std::isfinite(left) && std::isfinite(right), "compressed PCM is finite");
        require(close(left, right, 1e-6), "mono compressed audio fills both stereo channels");
        require(close(left, memory.data()[frame * 2], 1e-6)
                && close(right, memory.data()[frame * 2 + 1], 1e-6),
            "file and memory decoding produce the same PCM");
      }
    }
    require(Decoder::decodeMemory(fixture.bytes.data(), 16, 48000).empty(),
        "truncated compressed header is rejected");
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
  }
}

void testWavMemoryAndBoundaries() {
  using rechigros::audio::Decoder;
  const auto wav = makeWav(makeSine(440.0F, 24000, 2400, 0.5F), 24000);
  const auto memory = Decoder::decodeMemory(wav.data(), wav.size(), 48000);
  require(!memory.empty() && memory.sampleRate() == 48000, "WAV memory resampling");
  require(std::abs(memory.durationSeconds() - 0.1) < 0.002, "WAV memory duration");
  require(Decoder::decodeMemory(wav.data(), wav.size(), 0).empty(),
      "zero output sample rate is rejected");
  require(Decoder::decodeMemory(wav.data(), 12, 48000).empty(), "truncated WAV header is rejected");
  const auto empty = makeWav({}, 24000);
  require(Decoder::decodeMemory(empty.data(), empty.size(), 48000).empty(),
      "empty WAV contains no PCM");
}

void testMixerSumAndClamp() {
  using namespace rechigros::audio;

  const std::vector<float> first{0.25F, -0.25F, 0.5F, -0.5F};
  const std::vector<float> second{0.25F, -0.25F, 0.75F, -0.75F};

  StereoSample mixed{};
  mixer::accumulate(mixed, first.data(), 2, 0, 1.0F);
  mixer::accumulate(mixed, second.data(), 2, 0, 1.0F);
  require(close(mixed.left, 0.5), "two voices sum on the left channel");
  require(close(mixed.right, -0.5), "two voices sum on the right channel");

  mixer::accumulate(mixed, second.data(), 2, 1, 1.0F);
  require(close(mixed.left, 1.25) && close(mixed.right, -1.25), "mixing past unity is allowed");
  require(close(mixer::clampSample(mixed.left), 1.0), "positive clamp");
  require(close(mixer::clampSample(mixed.right), -1.0), "negative clamp");

  // Reading outside the buffer must contribute nothing rather than read past the end.
  StereoSample untouched{};
  mixer::accumulate(untouched, first.data(), 2, 5, 1.0F);
  mixer::accumulate(untouched, first.data(), 2, -1, 1.0F);
  mixer::accumulate(untouched, nullptr, 2, 0, 1.0F);
  require(close(untouched.left, 0.0) && close(untouched.right, 0.0), "out-of-range reads are silent");

  // Gain scales each voice independently.
  StereoSample gained{};
  mixer::accumulate(gained, first.data(), 2, 0, 0.5F);
  require(close(gained.left, 0.125) && close(gained.right, -0.125), "voice gain scaling");

  mixer::EffectVoices voices;
  voices.start(first.data(), 2);
  voices.start(second.data(), 2);
  float block[]{0, 0, -0.5F, 0.5F};
  voices.finish(block, 2, 1.0F);
  require(block[0] == 0.5F && block[1] == -0.5F && block[2] == 0.75F && block[3] == -0.75F,
      "simultaneous effects sum into the music in stereo before clipping");
  voices.start(first.data(), 2);
  voices.clear();
  voices.finish(block, 2, 1.0F);
  require(block[0] == 0.5F && block[2] == 0.75F, "a reset drops every unfinished voice");
}

void testLiveHitBatches() {
  using namespace rechigros::audio;
  AudioBuffer a{{0.1F, -0.1F, 0.2F, -0.2F, 0.3F, -0.3F}, 48000};
  AudioBuffer b{{0.05F, 0.1F, 0.1F, 0.05F}, 48000};
  LiveHitQueue queue;
  mixer::EffectVoices voices;
  LiveHitBatch chord;
  chord.epoch = 7;
  chord.add(&a, 2); chord.add(&b, 3); chord.add(&a, 2); chord.add(&a, 4);
  require(chord.count == 3 && queue.submit(chord), "one note is admitted once; distinct notes may reuse a sample");
  unsigned started = 0;
  const auto trace = [&](const LiveHitBatch& batch) { started += batch.count; };
  float pcm[4]{};
  queue.startDue(6, voices, trace);
  voices.finish(pcm, 2, 1);
  require(!started && pcm[0] == 0, "an old callback cannot consume a new play session's chord");
  queue.startDue(7, voices, trace);
  voices.finish(pcm, 2, 1);
  require(started == 3 && close(pcm[0], .25) && close(pcm[1], -.1) && close(pcm[2], .5) && close(pcm[3], -.35),
      "all chord attacks start at sample zero and mix as independent stereo tails");
  std::fill_n(pcm, 4, 0.0F);
  queue.startDue(7, voices, trace);
  voices.finish(pcm, 2, 1);
  require(started == 3 && close(pcm[0], .6) && close(pcm[1], -.6) && pcm[2] == 0,
      "another callback continues the tails without replaying either attack");
  queue.submit(chord);
  queue.startDue(8, voices, trace);
  require(started == 3, "pause, seek or route replacement discards every old chord together");
}

void testMusicBlocks() {
  using namespace rechigros::audio;
  const auto pcm = makeSine(713, 48000, 193, 0.75F);
  constexpr std::uint32_t counts[]{1, 191, 8, 257, 480, 17, 1024};
  for (const auto rate : {44100U, 48000U}) {
    for (const auto speed : {0.05F, 0.73F, 1.0F, 1.0001F, 1.5F, 2.0F, 4.0F}) {
      for (const auto start : {0.0, 0.375, 192.0, 192.75, 747.0}) {
        for (const bool looping : {false, true}) {
          auto actualPosition = start;
          auto expectedPosition = start;
          LowPassFilter expected, actual;
          expected.setSampleRate(rate);
          actual.setSampleRate(rate);
          for (const auto count : counts) {
            const float cutoff = count < 200 ? LowPassFilter::kOpenCutoffHz : LowPassFilter::kClosedCutoffHz;
            const float delta = static_cast<float>(1.0 / rate) * speed;
            constexpr float gain = 0.75F;
            expected.setTargetCutoff(cutoff);
            actual.setTargetCutoff(cutoff);
            std::vector<float> output(count * 2 + 2, 9.0F);
            actualPosition = mixer::renderMusicBlock(output.data(), count, pcm.data(),
                193, actualPosition, speed, looping, gain, actual, delta);
            for (std::uint32_t i = 0; i < count; ++i) {
              auto sample = mixer::sampleMusic(pcm.data(), 193, expectedPosition, looping);
              sample.left *= gain;
              sample.right *= gain;
              expected.advance(delta);
              expected.process(sample.left, sample.right);
              expectedPosition = mixer::advancePosition(expectedPosition, speed);
              require(output[i * 2] == sample.left && output[i * 2 + 1] == sample.right,
                  "block output preserves each stereo sample and the filter history");
            }
            require(output[count * 2] == 9.0F && output[count * 2 + 1] == 9.0F,
                "the mixer writes only the requested device frames");
            require(actualPosition == expectedPosition, "variable block sizes preserve the unwrapped music cursor");
          }
        }
      }
    }
  }
}

void testGainAndSpeedClamping() {
  using namespace rechigros::audio;
  require(close(mixer::clampGain(-1.0F), 0.0), "negative gain clamps to zero");
  require(close(mixer::clampGain(2.5F), 2.5), "gain above unity is preserved");
  require(close(mixer::clampGain(9.0F), mixer::kMaxGain), "excessive gain clamps to the maximum");
  require(close(mixer::clampSpeed(0.0F), mixer::kMinPlaybackSpeed), "zero speed clamps to the minimum");
  require(close(mixer::clampSpeed(9.0F), mixer::kMaxPlaybackSpeed), "excessive speed clamps");
  require(close(mixer::clampSpeed(1.5F), 1.5), "in-range speed is preserved");
}

void testPlayheadAdvance() {
  using namespace rechigros::audio;

  double position = 0.0;
  for (int frame = 0; frame < 480; ++frame) position = mixer::advancePosition(position, 1.0F);
  require(close(position, 480.0), "playhead advances one frame per output frame");

  position = 0.0;
  for (int frame = 0; frame < 100; ++frame) position = mixer::advancePosition(position, 1.5F);
  require(close(position, 150.0), "playhead advances by the playback speed");

  // Half speed must consume half as much music for the same output duration.
  double halfSpeed = 0.0;
  double fullSpeed = 0.0;
  for (int frame = 0; frame < 1000; ++frame) {
    halfSpeed = mixer::advancePosition(halfSpeed, 0.5F);
    fullSpeed = mixer::advancePosition(fullSpeed, 1.0F);
  }
  require(close(halfSpeed * 2.0, fullSpeed), "half speed consumes half the music");
}

void testLoopWrap() {
  using namespace rechigros::audio;

  require(mixer::wrapFrameIndex(-1, 10) == 9, "negative index wraps from the end");
  require(mixer::wrapFrameIndex(10, 10) == 0, "index past the end wraps to the start");
  require(mixer::wrapFrameIndex(25, 10) == 5, "index wraps multiple times");
  require(mixer::wrapFrameIndex(3, 0) == 0, "empty buffer wraps to zero");

  require(close(mixer::wrapPosition(-0.25, 10), 9.75), "negative fractional position wraps");
  require(close(mixer::wrapPosition(10.5, 10), 0.5), "fractional position past the end wraps");
  require(close(mixer::wrapPosition(1234.75, 10), 4.75), "large position wraps");
  require(close(mixer::wrapPosition(3.5, 0), 0.0), "empty buffer position wraps to zero");

  // Sampling with looping enabled must stay inside the buffer forever.
  const std::vector<float> ramp{0.0F, 0.0F, 0.5F, 0.5F, 1.0F, 1.0F};
  double position = 0.0;
  for (int step = 0; step < 100; ++step) {
    const auto sample = mixer::sampleMusic(ramp.data(), 3, position, true);
    require(sample.left >= -0.01F && sample.left <= 1.01F, "looped sample stays in range");
    position = mixer::advancePosition(position, 0.7);
  }

  // Without looping, positions past the end read as silence.
  const auto past = mixer::sampleMusic(ramp.data(), 3, 3.0, false);
  require(close(past.left, 0.0) && close(past.right, 0.0), "unlooped read past the end is silent");

  const auto negative = mixer::sampleMusic(ramp.data(), 3, -1.0, false);
  require(close(negative.left, 0.0), "unlooped read before the start is silent");

  // Interpolation between neighbouring frames: the left channel holds the frames
  // 0.0, 0.5 and 1.0, so a position halfway between the first two reads 0.25.
  const auto midpoint = mixer::sampleMusic(ramp.data(), 3, 0.5, false);
  require(close(midpoint.left, 0.25), "linear interpolation between frames");

  // The last frame interpolates towards the first only when looping.
  const auto lastFrame = mixer::sampleMusic(ramp.data(), 3, 2.5, false);
  require(close(lastFrame.left, 1.0), "final frame holds without looping");
  const auto wrappedLastFrame = mixer::sampleMusic(ramp.data(), 3, 2.5, true);
  require(close(wrappedLastFrame.left, 0.5), "final frame interpolates to the start when looping");
}

void testPlaybackTimeline() {
  using rechigros::audio::PlaybackTimeline;
  for (const double rate : {44100.0, 48000.0}) {
    const double secondsPerTick = 125.0 / 3.0 * 1.0e-9;
    const double output = PlaybackTimeline::renderOutputFrame(5000.0, 100000000, 124000000,
        secondsPerTick, rate, 1.001, 0.02);
    require(close(output, 5000.0 + 0.98 * rate / 1.001),
        "CoreAudio host ticks include rate scalar and downstream latency exactly once");
    const double future = PlaybackTimeline::renderOutputFrame(5000.0, 100240000, 100000000,
        secondsPerTick, rate, 1.0, 0.02);
    require(close(future, 5000.0 - 0.03 * rate),
        "a future CoreAudio render deadline is not treated as already audible");
  }
  require(!std::isfinite(PlaybackTimeline::renderOutputFrame(0, 1, 2, 1.0e-9, 48000, 0, 0)),
      "an invalid CoreAudio rate scalar cannot poison the presentation clock");
  require(close(PlaybackTimeline::extrapolateOutputFrame(2400.0, 10.025, 10.0, 48000.0), 1200.0),
      "a future output timestamp is projected backwards to the frame audible now");
  require(close(PlaybackTimeline::extrapolateOutputFrame(2205.0, 9.975, 10.0, 44100.0), 3307.5),
      "a past output timestamp advances at the native sample rate");
  for (const auto rate : {44100U, 48000U}) {
    for (const auto period : {128U, 256U, 480U}) {
      require(close(PlaybackTimeline::estimateOutputFrame(4096, period,
              0.5 * period / rate, rate, 1024.0), 4096.0 + 0.5 * period - 1024.0),
          "the fallback keeps the client prefetch separate from the device queue");
      for (const auto speed : {0.5F, 1.0F, 2.0F}) {
        PlaybackTimeline timeline;
        double music = 0.0;
        require(!timeline.position(0.0, 1, music), "an empty device timeline has no position");
        for (unsigned index = 0; index < 20; ++index) {
          timeline.publish(index * period, period, index * period * speed, speed, 1);
        }
        const double heard = 15.5 * period;
        require(timeline.position(heard, 1, music) && close(music, heard * speed),
            "the device position selects the heard callback rather than the newest mix");
        require(close(music / rate, heard / rate * speed), "device frames preserve sample rate and speed");
        timeline.publish(20 * period, period, 20 * period * speed, 0.0F, 1);
        require(timeline.position(20.5 * period, 1, music) && close(music, 20 * period * speed),
            "paused silence does not advance the music cursor");
        timeline.publish(21 * period, period, 5.0 * rate, speed, 2);
        require(timeline.position(20.0 * period, 2, music) && close(music, 5.0 * rate),
            "a seek holds its new position until the new samples reach the output");
        require(timeline.position(21.5 * period, 2, music)
                && close(music, 5.0 * rate + 0.5 * period * speed),
            "a seek resumes at the device's position inside the new callback");
        require(!timeline.position(21.5 * period, 3, music), "device reopen rejects old stream generations");
      }
    }
  }
  PlaybackTimeline timeline;
  for (std::size_t index = 0; index < PlaybackTimeline::kCapacity * 3; ++index) {
    timeline.publish(index * 128, 128, static_cast<double>(index * 128), 1.0F, 1);
  }
  double music = 0.0;
  const double position = static_cast<double>((PlaybackTimeline::kCapacity * 3 - 10) * 128 + 64);
  require(timeline.position(position, 1, music) && music == position,
      "the bounded output timeline survives ring-buffer wraparound");
}

void testOutputClockSnapshot() {
  using namespace rechigros::audio;
  OutputClockSnapshot snapshot;
  require(!snapshot.read().rate, "a new output has no device clock");
  snapshot.publish({2304, 384, 2208, 1'000'000'000, 17, 48000, true});
  const auto first = snapshot.read();
  require(first.freshAt(1'008'000'000, 17) && close(first.frameAt(1'008'000'000), 2688),
      "the device cursor advances from its sampled frame at the negotiated rate");
  require(!first.freshAt(1'000'000'000, 18) && !first.freshAt(1'051'000'000, 17),
      "a seek or a stalled output invalidates the cached timestamp");
  snapshot.publish({});
  require(!snapshot.read().rate, "closing a stream revokes its samples");
  snapshot.publish({3000, 256, 19, 2'000'000'000, 18, 44100, false});
  const auto recovered = snapshot.read();
  require(recovered.rate == 44100 && recovered.generation == 18 && !recovered.deviceClock
          && recovered.bufferFrames == 256 && recovered.lastMusicFrame == 19,
      "recovery publishes the replacement rate, buffer, source and position together");

  PlaybackSeek seek;
  std::atomic<std::uint64_t> effects{1};
  const auto oldSeek = seek.read();
  seek.publish(2.125, effects);
  const auto newSeek = seek.read();
  require(newSeek.generation == oldSeek.generation + 1 && newSeek.seconds == 2.125 && effects == 2,
      "a seek invalidates pending effects and publishes a new position in rate-independent seconds");
}

void testOutputAnchorState() {
  using rechigros::audio::OutputAnchorState;

  OutputAnchorState anchor;
  const auto first = anchor.begin();
  require(first != 0, "a new output instance has a nonzero token");
  require(!anchor.ready(first) && !anchor.lost(first),
      "a started instance is not ready before its first callback");
  anchor.pulled(first);
  require(anchor.ready(first) && !anchor.lost(first),
      "the first callback marks the instance ready");
  anchor.failed(first);
  require(!anchor.ready(first) && anchor.lost(first),
      "a reported error overrides a ready instance");

  const auto second = anchor.begin();
  anchor.failed(second);
  anchor.pulled(second);
  require(!anchor.ready(second) && anchor.lost(second),
      "a callback after failure cannot make the instance ready again");

  const auto third = anchor.begin();
  anchor.pulled(second);
  anchor.failed(second);
  require(!anchor.ready(third) && !anchor.lost(third),
      "old-token callbacks and errors cannot contaminate a replacement stream");
  anchor.pulled(third);
  require(anchor.ready(third) && !anchor.lost(third),
      "the replacement stream still becomes ready from its own callback");

  const auto retired = anchor.begin();
  anchor.pulled(retired);
  anchor.retire();
  require(!anchor.ready(retired) && !anchor.lost(retired),
      "a retired instance is neither ready nor failed");
  anchor.pulled(retired);
  anchor.failed(retired);
  require(!anchor.ready(retired) && !anchor.lost(retired),
      "late callbacks after retirement have no effect");

  const auto next = anchor.begin();
  anchor.pulled(retired);
  anchor.failed(retired);
  require(!anchor.ready(next) && !anchor.lost(next),
      "a retired token cannot be reported into the next stream");
  anchor.pulled(next);
  require(anchor.ready(next) && !anchor.lost(next),
      "the next stream waits for its own first callback");
}

void testEffectContinuity() {
  using rechigros::audio::mixer::EffectVoices;
  const auto makeSamples = [](std::size_t frames, int phase) {
    std::vector<float> pcm(frames * 2);
    for (std::size_t i = 0; i < frames; ++i) {
      pcm[2 * i] = static_cast<float>(1 + (i + phase) % 23) / 128.0F;
      pcm[2 * i + 1] = -static_cast<float>(1 + (i * 3 + phase) % 29) / 128.0F;
    }
    return pcm;
  };
  const auto tap = makeSamples(6017, 0);
  const auto custom = makeSamples(3793, 5);
  // Two presses reuse the same bank without restarting the voice that's already playing.
  struct Strike { std::size_t start; const std::vector<float>& pcm; };
  const Strike strikes[]{{0, tap}, {192, custom}, {1153, tap}};
  constexpr std::uint32_t blocks[]{192, 1, 960, 257, 512, 37, 2048};
  constexpr float left = 0.125F, right = -0.125F, gain = 0.5F;
  std::vector<float> output(2048 * 2);
  EffectVoices voices;
  std::size_t position = 0;
  for (std::size_t i = 0; position <= strikes[2].start + tap.size() / 2; ++i) {
    const auto count = blocks[i % std::size(blocks)];
    for (const auto& strike : strikes) {
      if (strike.start == position) voices.start(strike.pcm.data(), strike.pcm.size() / 2);
    }
    for (std::size_t frame = 0; frame < count; ++frame) {
      output[2 * frame] = left;
      output[2 * frame + 1] = right;
    }
    voices.finish(output.data(), count, gain);
    for (std::size_t frame = 0; frame < count; ++frame) {
      float expectedLeft = left, expectedRight = right;
      const auto offset = position + frame;
      for (const auto& strike : strikes) {
        if (offset < strike.start) continue;
        const auto sample = (offset - strike.start) * 2;
        if (sample >= strike.pcm.size()) continue;
        expectedLeft += strike.pcm[sample] * gain;
        expectedRight += strike.pcm[sample + 1] * gain;
      }
      require(output[2 * frame] == expectedLeft && output[2 * frame + 1] == expectedRight,
          "overlapping hits mix every stereo sample from attack to tail across uneven callbacks");
    }
    position += count;
  }
}

void testScheduledEffects() {
  using namespace rechigros::audio;
  constexpr unsigned rate = 48000;
  for (const auto delay : {0.050, 0.200}) {
    // A held finger primes a drag 100 ms before its beat. The speaker still has time
    // to place it; the Bluetooth mix has already passed it and must preserve the attack.
    const auto first = static_cast<unsigned>(std::lround((0.900 + delay) * rate));
    ScheduledEffects<int, 2> pending;
    require(pending.push(1, 1.0, 7), "a confirmed gesture is admitted ahead of presentation");
    mixer::EffectVoices voices;
    const float pcm[]{0.75F, -0.75F, 0.5F, -0.5F};
    const auto expected = std::max(first, rate);
    unsigned onsets = 0;
    for (unsigned window = first; window <= expected + 256; window += 257) {
      std::array<float, 257 * 2> block{};
      unsigned begin = 0;
      pending.consume(7, window, rate, 1, 257, [&](int id, unsigned offset, double beat) {
        require(id == 1 && beat == 1.0 && window + offset == expected,
            "a primed sound starts on the music sample or the first still-writable sample");
        voices.finish(block.data(), offset, 1);
        begin = offset;
        voices.start(pcm, 2);
        ++onsets;
      });
      voices.finish(block.data() + begin * 2, 257 - begin, 1);
      for (unsigned i = 0; i < 257; ++i) {
        const float value = window + i == expected ? 0.75F : window + i == expected + 1 ? 0.5F : 0.0F;
        require(block[i * 2] == value && block[i * 2 + 1] == -value,
            "a scheduled or late hit plays its full waveform exactly once");
      }
    }
    require(onsets == 1, "an admitted effect cannot repeat at commit");
  }

  ScheduledEffects<int, 3> pending;
  require(pending.push(1, 1006.0 / rate, 1) && pending.push(2, 1004.0 / rate, 1)
          && pending.push(3, 1004.0 / rate, 1) && !pending.push(4, 1002.0 / rate, 1),
      "a full schedule declines the reservation without evicting another sound");
  std::vector<std::pair<int, unsigned>> released;
  const auto capture = [&](int id, unsigned offset, double) { released.emplace_back(id, offset); };
  pending.consume(1, 1000, rate, 0.5F, 8, capture);
  require(released.empty(), "an onset at the callback end belongs to the next block");
  pending.consume(1, 1004, rate, 2.0F, 8, capture);
  require(released == std::vector<std::pair<int, unsigned>>{{2, 0}, {3, 0}, {1, 1}},
      "a speed change preserves beat order and simultaneous custom sounds");
  released.clear();
  require(pending.push(1, 1.0, 2) && pending.push(2, 1.0, 3), "old and new output requests coexist");
  pending.consume(1, rate, rate, 1, 256, capture);
  pending.consume(3, rate, rate, 1, 256, capture);
  require(released == std::vector<std::pair<int, unsigned>>{{2, 0}},
      "a stale callback leaves new reservations alone; a new route or seek drops old ones");
}

void testOutputTiming() {
  using namespace rechigros::audio;
  for (const auto frames : {1U, 96U, 256U, 960U, 4096U}) {
    mixer::EffectVoices voices;
    const float pulse[]{-0.5F, 0.5F, -0.25F, 0.25F};
    std::vector<float> block(frames * 2, 1.25F);
    voices.start(pulse, 2);
    voices.finish(block.data(), frames, 1.0F);
    require(block[0] == 0.75F && block[1] == 1.0F,
        "an admitted hit starts at the first writable stereo sample before final clipping");
    std::fill(block.begin(), block.end(), 0.0F);
    voices.finish(block.data(), frames, 1.0F);
    require(block[0] == (frames == 1 ? -0.25F : 0.0F),
        "a voice continues across a callback boundary without replaying its attack");
  }
  require(outputRefillFrames(1056, 480, 0) == 480,
      "device capacity does not become an extra prefilled audio queue");
  require(outputRefillFrames(1056, 480, 96) == 384,
      "only the missing frames of the next period are generated");
  require(outputRefillFrames(1056, 480, 600) == 0,
      "buffered audio is consumed before more is generated");
  require(outputRefillFrames(128, 480, 32) == 96,
      "refill stays inside a smaller negotiated device buffer");
  OutputBufferTuner tuner;
  constexpr std::int64_t second = 1'000'000'000;
  require(tuner.update(256, 4096, 4096, 0, 0, false) == 512,
      "a stream starts with two native bursts");
  require(tuner.update(256, 4096, 512, 80, second, false) == 512,
      "cold-start underruns do not increase the gameplay buffer");
  require(tuner.update(256, 4096, 512, 80, 2 * second, true) == 512,
      "playback establishes a new underrun baseline");
  require(tuner.update(256, 4096, 512, 81, 3 * second, true) == 768,
      "an active underrun adds only one burst");
  require(tuner.update(256, 4096, 768, 81, 4 * second, true) == 768,
      "the enlarged buffer is retained until output stabilizes");
  require(tuner.update(256, 4096, 768, 81, 5 * second, true) == 512,
      "stable playback recovers the smaller buffer");
  require(tuner.update(256, 4096, 512, 82, 6 * second, true) == 768,
      "a later real underrun can still increase buffering");
  require(tuner.update(256, 4096, 768, 82, 12 * second, true) == 768,
      "a failed reduction keeps the last stable queue instead of retrying the same depth");
  require(tuner.update(256, 4096, 768, 82, 13 * second, false) == 768 &&
      tuner.update(256, 4096, 768, 82, 14 * second, true) == 768 &&
      tuner.update(256, 4096, 768, 82, 20 * second, true) == 768,
      "pause and resume keep the active queue and the learned minimum");
  require(tuner.update(256, 4096, 768, 83, 21 * second, true) == 1024 &&
      tuner.update(256, 4096, 1024, 83, 24 * second, true) == 768,
      "a transient underrun at a larger depth can still recover to the learned minimum");
  tuner.reset();
  require(tuner.update(512, 600, 0, 0, 0, true) == 0,
      "an unknown active size is not used to guess a new queue");
  require(tuner.update(512, 600, 600, 0, 0, true) == 600,
      "native bursts are clamped to the actual capacity");
  require(tuner.update(0, 600, 600, 1, second, true) == 600,
      "invalid device sizes do not alter the buffer");
  tuner.reset();
  for (const int burst : {96, 192, 256, 960}) {
    for (const int offered : {burst, 2 * burst, 8 * burst}) {
      tuner.reset();
      const int normal = 2 * burst, capacity = 8 * burst;
      require(tuner.update(burst, capacity, offered, 0, 0, false) == normal &&
          tuner.update(burst, capacity, normal, 0, second, true) == normal &&
          tuner.update(burst, capacity, normal, 0, 60 * second, true) == normal,
          "the normal hit output uses the second native burst tier even after stable playback");
      require(tuner.update(burst, capacity, normal, 1, 61 * second, true) == 3 * burst &&
          tuner.update(burst, capacity, 3 * burst, 1, 64 * second, true) == normal &&
          tuner.update(burst, capacity, normal, 1, 80 * second, true) == normal,
          "an underrun can add headroom and recover to two bursts, never one");
    }
  }
  tuner.reset();
  require(tuner.update(192, 192, 192, 0, 0, true) == 192 &&
      tuner.update(192, 192, 192, 1, 3 * second, true) == 192,
      "a device with only one burst of capacity is never asked for an impossible size");
  tuner.reset();
  require(tuner.update(192, 1536, 192, -1, 0, true) == 384 &&
      tuner.update(192, 1536, 192, -1, 9 * second, true) == 192,
      "a rejected increase from the minimum tier is not forced or retried on every frame");
  tuner.reset();
  require(tuner.update(192, 1536, 1536, 0, 0, true) == 384, "request two 192-frame bursts");
  tuner.acceptGrant(384, 576);
  require(tuner.update(192, 1536, 576, 0, 9 * second, true) == 576,
      "a larger hardware minimum replaces a refused two-burst request");
  tuner.reset();
  require(tuner.update(960, 3840, 1440, 0, 0, true) == 1920 &&
      tuner.update(960, 3840, 1920, 0, 5 * second, true) == 1920,
      "a partial native tier is rounded up to the second tier when it fits");
  tuner.reset();
  require(tuner.update(192, 1536, 768, 0, 0, false, 256) == 512,
      "a shorter notification does not override a matched hardware period");
  tuner.reset();
  require(tuner.update(2052, 4104, 4104, 0, 0, false, 1024) == 2048,
      "two hardware periods, not two legacy notification intervals, size a matched speaker");
  tuner.acceptGrant(2048, 2052);
  require(tuner.update(2052, 4104, 2052, 0, second, true, 1024) == 2052 &&
      tuner.update(2052, 4104, 2052, 0, 30 * second, true, 1024) == 2052 &&
      tuner.update(2052, 4104, 2052, 1, 31 * second, true, 1024) == 3076 &&
      tuner.update(2052, 4104, 3076, 1, 34 * second, true, 1024) == 2052,
      "respect the stream clamp while adding or removing only one speaker period on xruns");
  tuner.reset();
  require(tuner.update(2886, 5772, 1920, 0, 0, false, 192) == 1920,
      "a smaller existing grant is not accidentally raised by the legacy setter's lower bound");
  tuner.reset();
  require(tuner.update(2886, 5772, 1920, 0, 0, false) == 1920 &&
      tuner.update(2886, 5772, 1920, 0, second, true) == 1920 &&
      tuner.update(2886, 5772, 1920, 0, 4 * second, true) == 1920,
      "a non-FAST device already granting 1920 frames is not inflated to 5772 frames");
  require(tuner.update(2886, 5772, 1920, 1, 5 * second, true) == 4806 &&
      tuner.update(2886, 5772, 4806, 1, 9 * second, true) == 4806,
      "an underrun grows a smaller native grant without repeatedly retrying its failed size");
  tuner.reset();
  require(tuner.update(256, 4096, 4096, -1, 0, true) == 4096 &&
      tuner.update(256, 4096, 4096, 0, 10 * second, true) == 4096,
      "an unavailable underrun counter and its recovery are not used as evidence to shrink");
}

void testEffectQueue() {
  using rechigros::audio::EventQueue;
  struct Event { int type{}; const float* buffer{}; };
  EventQueue<Event, 8> queue;
  const float sample = 0.5F;
  Event event;
  for (int lap = 0; lap < 100; ++lap) {
    for (int index = 0; index < 7; ++index) {
      require(queue.push({index, &sample}), "simultaneous effects fit in the queue");
    }
    require(!queue.push({99, nullptr}), "a full effect queue does not block or overwrite");
    for (int index = 0; index < 7; ++index) {
      require(queue.pop(event) && event.type == index && event.buffer == &sample,
          "effects preserve order and custom buffers across ring wraparound");
    }
    require(!queue.pop(event), "each effect is consumed exactly once");
  }
  queue.push({1, &sample});
  queue.clear();
  require(!queue.pop(event), "buffer replacement discards stale effect references");
  require(queue.push({2, &sample}) && queue.pop(event) && event.type == 2,
      "new effects are ready immediately after a queue reset");
  std::atomic<bool> ordered{true};
  std::thread producer([&] {
    for (int index = 0; index < 100000; ++index) {
      while (!queue.push({index, &sample})) std::this_thread::yield();
    }
  });
  for (int index = 0; index < 100000; ++index) {
    while (!queue.pop(event)) std::this_thread::yield();
    if (event.type != index || event.buffer != &sample) ordered.store(false);
  }
  producer.join();
  require(ordered.load(), "audio and input threads exchange complete ordered effects");
}

void testPlayheadInterpolation() {
  using namespace rechigros::audio;

  // Before any callback has run, the reported position is the stored one.
  require(close(mixer::estimatePlayheadFrames(123.0, 0, 1.0F, 0.0, 48000.0), 123.0),
      "no callback history holds the callback start");

  // Half of a 256-frame callback at normal speed lands mid-window.
  const double halfway = mixer::estimatePlayheadFrames(
      1000.0, 256, 1.0F, 128.0 / 48000.0, 48000.0);
  require(close(halfway, 1128.0, 1e-6), "playhead interpolates within a callback");

  // Interpolation must never run past the frames the callback produced.
  const double overshoot = mixer::estimatePlayheadFrames(
      1000.0, 256, 1.0F, 10.0, 48000.0);
  require(close(overshoot, 1256.0), "playhead is bounded by the callback end");

  // A callback is mixed before its audio reaches the device, so the published counter still
  // holds the start while the estimate may run to the end of the window being produced.
  // Pinning it to the published value would freeze the clock for the whole callback.
  const double producing = mixer::estimatePlayheadFrames(
      1000.0, 256, 1.0F, 128.0 / 48000.0, 48000.0);
  require(producing > 1000.0, "playhead dead-reckons across the callback being mixed");

  // At double speed the playhead advances twice as fast.
  const double fast = mixer::estimatePlayheadFrames(
      0.0, 256, 2.0F, 128.0 / 48000.0, 48000.0);
  require(close(fast, 256.0, 1e-6), "playhead interpolation follows playback speed");

  // Negative elapsed time cannot rewind the reported position.
  const double negative = mixer::estimatePlayheadFrames(
      500.0, 256, 1.0F, -1.0, 48000.0);
  require(close(negative, 500.0), "negative elapsed time clamps at the callback start");
}

void testLowPass() {
  using namespace rechigros::audio;

  LowPassFilter filter;
  filter.setSampleRate(48000.0);
  filter.reset();

  // An open filter passes a low-frequency signal essentially unchanged. The peak
  // amplitude is tracked across the whole run; the last sample alone is meaningless
  // because the 200 Hz period does not end on a crest.
  float openPeak = 0.0F;
  for (int frame = 0; frame < 48000; ++frame) {
    const auto value = static_cast<float>(
        std::sin(kTwoPi * 200.0 * static_cast<double>(frame) / 48000.0)) * 0.5F;
    float left = value;
    float right = value;
    filter.process(left, right);
    openPeak = std::max(openPeak, std::max(std::abs(left), std::abs(right)));
  }
  require(openPeak > 0.3F, "open low-pass keeps a 200 Hz tone");

  // Once the cutoff has ramped down, the same tone is strongly attenuated.
  filter.reset();
  filter.setSampleRate(48000.0);
  filter.setTargetCutoff(LowPassFilter::kClosedCutoffHz);
  // Skip the ramp itself so the measurement reflects the settled filter.
  for (int frame = 0; frame < static_cast<int>(LowPassFilter::kRampSeconds * 48000.0F) + 4800; ++frame) {
    filter.advance(1.0F / 48000.0F);
    const auto value = static_cast<float>(
        std::sin(kTwoPi * 5000.0 * static_cast<double>(frame) / 48000.0)) * 0.5F;
    float left = value;
    float right = value;
    filter.process(left, right);
  }

  float closedPeak = 0.0F;
  for (int frame = 0; frame < 4800; ++frame) {
    filter.advance(1.0F / 48000.0F);
    const auto value = static_cast<float>(
        std::sin(kTwoPi * 5000.0 * static_cast<double>(frame) / 48000.0)) * 0.5F;
    float left = value;
    float right = value;
    filter.process(left, right);
    closedPeak = std::max(closedPeak, std::max(std::abs(left), std::abs(right)));
  }
  require(closedPeak < 0.05F, "closed low-pass attenuates a 5 kHz tone");
  require(close(filter.cutoff(), LowPassFilter::kClosedCutoffHz, 1.0), "cutoff reaches the target");

  // The ramp must complete in roughly kRampSeconds rather than instantly.
  LowPassFilter ramp;
  ramp.setSampleRate(48000.0);
  ramp.reset();
  ramp.setTargetCutoff(LowPassFilter::kClosedCutoffHz);
  const auto steps = static_cast<int>(LowPassFilter::kRampSeconds * 48000.0F) / 2;
  for (int frame = 0; frame < steps; ++frame) ramp.advance(1.0F / 48000.0F);
  const float midway = ramp.cutoff();
  require(midway < LowPassFilter::kOpenCutoffHz && midway > LowPassFilter::kClosedCutoffHz,
      "cutoff ramps gradually");
}

void testSynthesizedTone() {
  using namespace rechigros::audio;

  constexpr std::uint32_t kRate = 48000;
  const auto tone = synthesizeTone(880.0F, 0.05F, kRate, 0.35F);
  require(!tone.empty(), "synthesised tone has samples");

  const auto frameCount = static_cast<std::int64_t>(tone.size() / 2);
  require(frameCount == static_cast<std::int64_t>(kRate * 0.05), "synthesised tone length");

  // Fades must start and end at silence so triggering cannot click.
  require(std::abs(tone.front()) < 1e-4F, "tone starts at silence");
  require(std::abs(tone[static_cast<std::size_t>(frameCount - 1) * 2]) < 1e-3F,
      "tone ends at silence");

  const double measured = measureFrequency(tone.data(), frameCount, kRate);
  require(std::abs(measured - 880.0) < 20.0, "synthesised tone frequency");

  const auto peak = *std::max_element(tone.begin(), tone.end());
  require(peak <= 0.36F && peak > 0.3F, "synthesised tone amplitude");

  require(synthesizeTone(440.0F, 0.0F, kRate, 0.5F).empty(), "zero-length tone is empty");
  require(synthesizeTone(440.0F, 0.1F, 0, 0.5F).empty(), "zero-rate tone is empty");
}

void testDecoderRejectsInvalidInput() {
  using namespace rechigros::audio;

  require(Decoder::decodeFile({}, 48000).empty(), "empty path decodes to nothing");
  require(Decoder::decodeFile(std::filesystem::path{"rechigros-missing-file.wav"}, 48000).empty(),
      "missing file decodes to nothing");

  const std::vector<std::uint8_t> garbage(64, 0x7F);
  require(Decoder::decodeMemory(garbage.data(), garbage.size(), 48000).empty(),
      "garbage input decodes to nothing");
  require(Decoder::decodeMemory(nullptr, 0, 48000).empty(), "null input decodes to nothing");

  require(Decoder::isSupportedExtension(".wav"), "wav extension supported");
  require(Decoder::isSupportedExtension(".MP3"), "mp3 extension is case-insensitive");
  require(Decoder::isSupportedExtension(".flac"), "flac extension supported");
  require(!Decoder::isSupportedExtension("wav"), "extension requires a leading dot");
  require(!Decoder::isSupportedExtension(".txt"), "unknown extension rejected");
  require(Decoder::supportsVorbis() == Decoder::isSupportedExtension(".ogg"),
      "ogg support matches the compiled decoder set");
}

void testResampleStereo() {
  using namespace rechigros::audio;

  const std::vector<float> input{0.0F, 0.0F, 1.0F, 1.0F};
  const auto upsampled = mixer::resampleStereo(input.data(), 2, 24000, 48000);
  require(upsampled.size() == 8, "upsampling doubles the frame count");
  require(close(upsampled.front(), 0.0), "upsampling keeps the first sample");
  require(std::abs(upsampled.back() - 1.0F) < 1e-6F, "upsampling keeps the last sample");

  const auto downsampled = mixer::resampleStereo(input.data(), 2, 48000, 24000);
  require(downsampled.size() == 2, "downsampling halves the frame count");

  const auto unchanged = mixer::resampleStereo(input.data(), 2, 48000, 48000);
  require(unchanged == input, "matching rates copy the input");

  require(mixer::resampleStereo(nullptr, 0, 48000, 44100).empty(), "null input resamples to nothing");
}

void testCachedPcmRateChange() {
  using rechigros::audio::AudioBuffer;
  for (const auto sourceRate : {44100U, 48000U, 96000U}) {
    for (const auto targetRate : {44100U, 48000U, 96000U}) {
      const auto source = makeSine(400.0F, sourceRate, sourceRate / 10, 0.4F);
      AudioBuffer buffer{source, sourceRate};
      const auto* original = buffer.data();
      buffer.resample(sourceRate);
      require(buffer.data() == original && buffer.frameCount() == sourceRate / 10,
          "a cached bank at the negotiated rate is reused without copying");
      buffer.resample(targetRate);
      require(buffer.sampleRate() == targetRate
              && close(buffer.durationSeconds(), 0.1, 1.0 / targetRate),
          "a new output rate preserves the duration of prefetched PCM");
      require(std::abs(measureFrequency(buffer.data(), buffer.frameCount(), targetRate) - 400.0) < 6.0,
          "a new output rate preserves cached music and effect pitch");
      require(std::abs(rms(buffer.data(), buffer.frameCount()) - 0.4 / std::sqrt(2.0)) < 0.002,
          "a new output rate preserves the effect gain");
      buffer.resample(sourceRate);
      require(buffer.sampleRate() == sourceRate
              && close(buffer.durationSeconds(), 0.1, 1.0 / sourceRate),
          "returning to the original route preserves PCM duration");
    }
  }
  AudioBuffer onset{std::vector<float>(960, 0.5F), 48000};
  onset.resample(44100);
  require(close(onset.data()[0], 0.5) && close(onset.data()[1], 0.5),
      "cached effect conversion does not prepend silence");
  const auto* samples = onset.data();
  onset.resample(0);
  require(onset.sampleRate() == 44100 && onset.data() == samples,
      "a failed route negotiation leaves cached PCM intact");
  AudioBuffer empty;
  empty.resample(48000);
  require(empty.empty() && empty.sampleRate() == 0, "an empty bank stays empty");
}

constexpr std::uint32_t kEffectRate = 48000;

void writeEffectWav(const std::filesystem::path& path, float frequencyHz, float seconds) {
  const auto frameCount = static_cast<std::uint32_t>(
      std::lround(static_cast<double>(seconds) * static_cast<double>(kEffectRate)));
  const auto wav = makeWav(makeSine(frequencyHz, kEffectRate, frameCount, 0.4F), kEffectRate);
  std::ofstream output{path, std::ios::binary | std::ios::trunc};
  require(output.good(), "write effect WAV");
  output.write(reinterpret_cast<const char*>(wav.data()),
      static_cast<std::streamsize>(wav.size()));
  require(output.good(), "flush effect WAV");
}

void writeDamagedEffect(const std::filesystem::path& path) {
  std::ofstream output{path, std::ios::binary | std::ios::trunc};
  require(output.good(), "write damaged effect file");
  const char bytes[32] = {'n', 'o', 't', ' ', 'a', 'u', 'd', 'i', 'o'};
  output.write(bytes, static_cast<std::streamsize>(sizeof(bytes)));
  require(output.good(), "flush damaged effect file");
}

std::filesystem::path freshEffectDirectory(const char* name) {
  auto path = rechigros::test::scratchDirectory(std::string("audio-effects/") + name);
  std::error_code error;
  std::filesystem::remove_all(path, error);
  std::filesystem::create_directories(path, error);
  return path;
}

void requireEffectFrequency(const rechigros::audio::AudioBuffer& buffer, double expected,
    const char* message) {
  require(!buffer.empty(), message);
  const double measured =
      measureFrequency(buffer.data(), buffer.frameCount(), buffer.sampleRate());
  require(std::abs(measured - expected) < 6.0, message);
}

void testSkinSoundEffects() {
  using namespace rechigros::audio;
  using namespace rechigros::game;

  const auto assetRoot = freshEffectDirectory("assets");
  std::filesystem::create_directories(assetRoot / "audio");
  writeEffectWav(assetRoot / "audio" / "tap.wav", 300.0F, 0.2F);
  writeEffectWav(assetRoot / "audio" / "drag.wav", 400.0F, 0.2F);
  writeEffectWav(assetRoot / "audio" / "flick.wav", 500.0F, 0.2F);

  // Without a skin every bank comes from the shipped asset set.
  const auto builtIn = resolveSoundEffects(assetRoot, {}, kEffectRate);
  require(builtIn.anyLoaded(), "built-in effects resolve");
  requireEffectFrequency(builtIn.bankFor(NOTE_TAP), 300.0, "built-in tap");
  requireEffectFrequency(builtIn.bankFor(NOTE_DRAG), 400.0, "built-in drag");
  requireEffectFrequency(builtIn.bankFor(NOTE_FLICK), 500.0, "built-in flick");
  require(builtIn.statusFor(NOTE_TAP).source == SoundEffectSource::BuiltIn,
      "built-in source is reported");
  require(builtIn.statusFor(NOTE_TAP).label.rfind("built-in:", 0) == 0,
      "built-in label names the asset");

  // Hold reads the tap bank rather than carrying its own samples.
  require(soundEffectBankFor(NOTE_HOLD) == soundEffectBankFor(NOTE_TAP), "hold maps to tap");
  require(&builtIn.bankFor(NOTE_HOLD) == &builtIn.bankFor(NOTE_TAP),
      "hold shares the tap samples");
  require(builtIn.statusFor(NOTE_HOLD).label == builtIn.statusFor(NOTE_TAP).label,
      "hold shares the tap label");

  // A full skin overrides every bank with its own files.
  const auto skin = freshEffectDirectory("skin-full");
  writeEffectWav(skin / "click.wav", 900.0F, 0.2F);
  writeEffectWav(skin / "click.ogg", 700.0F, 0.2F);
  writeEffectWav(skin / "drag.wav", 950.0F, 0.2F);
  writeEffectWav(skin / "flick.wav", 1000.0F, 0.2F);
  const auto skinned = resolveSoundEffects(assetRoot, skin, kEffectRate);
  requireEffectFrequency(skinned.bankFor(NOTE_TAP), 900.0, "skin click overrides tap");
  requireEffectFrequency(skinned.bankFor(NOTE_DRAG), 950.0, "skin drag overrides drag");
  requireEffectFrequency(skinned.bankFor(NOTE_FLICK), 1000.0, "skin flick overrides flick");
  requireEffectFrequency(skinned.bankFor(NOTE_HOLD), 900.0, "hold follows the skin click");
  require(skinned.statusFor(NOTE_TAP).source == SoundEffectSource::Skin, "skin source is reported");
  require(skinned.statusFor(NOTE_TAP).label.rfind("skin:", 0) == 0,
      "skin label names the file");
  require(skinned.statusFor(NOTE_TAP).label.find("click.wav") != std::string::npos,
      "skin label names the chosen extension");

  // Resolving again without a skin returns to the built-in set: no skin survives a reload.
  const auto restored = resolveSoundEffects(assetRoot, {}, kEffectRate);
  requireEffectFrequency(restored.bankFor(NOTE_TAP), 300.0, "reload restores the built-in tap");
  require(restored.statusFor(NOTE_DRAG).source == SoundEffectSource::BuiltIn,
      "reload restores every built-in source");

  // A damaged click falls through to the next extension while a missing drag falls back to
  // the built-in bank, so one bad skin file cannot silence a whole run.
  const auto partial = freshEffectDirectory("skin-partial");
  writeDamagedEffect(partial / "click.wav");
  writeEffectWav(partial / "click.ogg", 1200.0F, 0.2F);
  writeEffectWav(partial / "flick.wav", 1300.0F, 0.2F);
  const auto partialSet = resolveSoundEffects(assetRoot, partial, kEffectRate);
  requireEffectFrequency(partialSet.bankFor(NOTE_TAP), 1200.0,
      "damaged wav falls through to ogg");
  requireEffectFrequency(partialSet.bankFor(NOTE_DRAG), 400.0, "missing skin drag falls back");
  requireEffectFrequency(partialSet.bankFor(NOTE_FLICK), 1300.0, "skin flick still applies");

  // With no decodable built-in file either, a synthesised tone keeps every bank audible.
  const auto emptyAssets = freshEffectDirectory("assets-empty");
  std::filesystem::create_directories(emptyAssets / "audio");
  writeDamagedEffect(emptyAssets / "audio" / "tap.wav");
  writeDamagedEffect(emptyAssets / "audio" / "drag.wav");
  writeDamagedEffect(emptyAssets / "audio" / "flick.wav");
  const auto synthesized = resolveSoundEffects(emptyAssets, {}, kEffectRate);
  require(synthesized.statusFor(NOTE_TAP).source == SoundEffectSource::Synthesized,
      "damaged built-in falls back to a synthesised tone");
  require(synthesized.statusFor(NOTE_TAP).label.rfind("synthesized:", 0) == 0,
      "synthesised label reports the tone");
  require(!synthesized.bankFor(NOTE_TAP).empty(), "synthesised tap has samples");
}

void testOutputOwnership() {
  using namespace rechigros::audio;
  BufferAccess pcm;
  pcm.requestSwap();
  require(pcm.trySwap(), "installing PCM between callbacks does not wait for a hardware wakeup");
  require(!pcm.tryMix(), "the real-time callback cannot enter half-installed banks");
  pcm.endSwap();
  require(pcm.tryMix(), "the next callback immediately sees the installed bank");
  pcm.requestSwap();
  require(!pcm.trySwap(), "a bank that is being mixed cannot be freed");
  pcm.endMix();
  require(!pcm.tryMix() && pcm.trySwap(), "a pending swap drains only the active mixer");
  pcm.endSwap();

  OutputPreparation preparation;
  const auto old = preparation.request();
  const auto stale = preparation.current();
  std::atomic<bool> admitted{true};
  std::thread loader([&] { admitted = preparation.wait(old); });
  const auto next = preparation.request(true);
  loader.join();
  require(!stale.liveHits && preparation.current().liveHits,
      "manual output preparation belongs to its run and not to a cancelled load");
  require(!admitted && !preparation.release(old) && !preparation.complete(stale, 48000),
      "a retired loading worker cannot deliver or close a newer game stream");
  const auto beforeRouteChange = preparation.current();
  preparation.refresh(next);
  require(!preparation.complete(beforeRouteChange, 48000) && preparation.current().liveHits &&
      preparation.state(next) == OutputPreparation::State::Pending,
      "a new route requires its own callback before it is ready");
  require(preparation.current().reopen && preparation.current().start &&
      preparation.complete(preparation.current(), 44100) && preparation.wait(next) == 44100,
      "only a fresh stream can complete a route change");
  const auto healthy = preparation.current();
  preparation.setStart(next, true);
  require(preparation.current().revision == healthy.revision,
      "play reuses a warmed stream without invalidating the ready ticket");
  preparation.recover(beforeRouteChange);
  require(preparation.state(next) == OutputPreparation::State::Ready,
      "a late recovery signal cannot invalidate a newer stream revision");
  preparation.recover(healthy);
  require(preparation.state(next) == OutputPreparation::State::Pending,
      "device loss makes the active revision pending until another pull");
  require(preparation.complete(preparation.current(), 48000) && preparation.wait(next) == 48000,
      "resume hands back the new route's rate rather than the previous route's cached rate");
  require(preparation.release(next) && !preparation.wait(next), "leaving revokes the prepared output");
  const auto failed = preparation.request();
  preparation.complete(preparation.current(), 0);
  require(!preparation.wait(failed), "failed output cannot be handed to playback");
  const auto suspended = preparation.request();
  std::thread waiting([&] { admitted = preparation.wait(suspended); });
  preparation.shutdown();
  waiting.join();
  require(!admitted, "shutdown wakes even a suspended loading worker");

  const auto assets = freshEffectDirectory("offline-prefetch");
  std::filesystem::create_directories(assets / "audio");
  const auto wav = makeWav(makeSine(500, 22050, 4410, 0.4F), 22050);
  {
    std::ofstream file(assets / "audio" / "tap.wav", std::ios::binary);
    file.write(reinterpret_cast<const char*>(wav.data()), static_cast<std::streamsize>(wav.size()));
  }
  AudioEngine engine;
  engine.beginSoundEffectPrefetch(assets, {});
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!engine.soundEffectsPrefetchDone() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  require(engine.soundEffectsPrefetchDone() && engine.outputSampleRate() == 0 && !engine.isPlaying(),
      "menu prefetch finishes without negotiating any output device");
  const auto native = resolveSoundEffects(assets, {}, 0);
  require(native.bankFor(rechigros::game::NOTE_TAP).sampleRate() == 22050 &&
      close(native.bankFor(rechigros::game::NOTE_TAP).durationSeconds(), 0.2), "offline decoding labels PCM with the actual source rate");
}

void testSoundEffectDiagnostics() {
  using namespace rechigros::audio;
  using namespace rechigros::game;

  AudioEngine engine;
  require(engine.soundEffectSource(NOTE_TAP) == SoundEffectSource::None,
      "unloaded tap source is none");
  require(engine.soundEffectSource(NOTE_HOLD) == engine.soundEffectSource(NOTE_TAP),
      "unloaded hold reports the tap source");
  require(engine.soundEffectSourceLabel(NOTE_TAP) == "none", "unloaded tap label");
  require(engine.soundEffectSourcesLabel() == "tap=none drag=none flick=none",
      "unloaded batch label lists every bank");
}
} // namespace

int main() {
  testWavDecoding();
  testWavResampling();
  testCompressedDecoding();
  testWavMemoryAndBoundaries();
  testMixerSumAndClamp();
  testLiveHitBatches();
  testMusicBlocks();
  testGainAndSpeedClamping();
  testPlayheadAdvance();
  testLoopWrap();
  testPlaybackTimeline();
  testOutputClockSnapshot();
  testOutputAnchorState();
  testEffectContinuity();
  testScheduledEffects();
  testOutputTiming();
  testEffectQueue();
  testPlayheadInterpolation();
  testLowPass();
  testSynthesizedTone();
  testDecoderRejectsInvalidInput();
  testResampleStereo();
  testCachedPcmRateChange();
  testSkinSoundEffects();
  testOutputOwnership();
  testSoundEffectDiagnostics();

  std::cout << "All ReChigros audio tests passed\n";
  return 0;
}
