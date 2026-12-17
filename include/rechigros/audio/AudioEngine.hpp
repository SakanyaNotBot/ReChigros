#pragma once

#include "rechigros/audio/Decoder.hpp"
#include "rechigros/audio/OutputPreparation.hpp"
#include "rechigros/audio/SkinSoundEffects.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace rechigros::game { class Chart; struct HitSoundEvent; }

namespace rechigros::audio {

/// Music and effect voices share one device callback. Manual chords are published
/// together so that all of their attacks use the same writable output sample.
/// File decoding and output preparation run outside the device callback.
class AudioEngine final {
public:
  AudioEngine();
  ~AudioEngine();
  AudioEngine(const AudioEngine&) = delete;
  AudioEngine& operator=(const AudioEngine&) = delete;
  AudioEngine(AudioEngine&&) noexcept;
  AudioEngine& operator=(AudioEngine&&) noexcept;

  /// Opens the output device. Safe to call repeatedly; returns true when a device
  /// is usable. Decoding music or effects also initialises the device implicitly.
  bool initialize();
  /// Prepares a game output on the device thread, reusing a compatible healthy stream.
  OutputPreparation::Ticket requestPlaybackOutputPreparation(bool liveHits = false);
  /// Returns this request's negotiated sample rate, or zero on failure or cancellation.
  std::uint32_t preparePlaybackOutput(OutputPreparation::Ticket ticket);
  [[nodiscard]] OutputPreparation::State playbackOutputState(OutputPreparation::Ticket ticket) const;
  /// Binds note indices to PCM on the gameplay thread before the run starts.
  void bindLiveHitBanks(const game::Chart& chart);
  void releasePlaybackOutput(OutputPreparation::Ticket ticket);
  /// Releases the device and every decoded buffer.
  void shutdown();

  /// Decodes the effect assets below `assetRoot`, preferring files in `skinDirectory` when it
  /// names a directory. For every bank the skin's click/drag/flick file replaces the built-in
  /// asset; a missing or undecodable file falls back to the built-in asset and then to a
  /// synthesised tone. Each call replaces every bank, so a skin choice never survives into the
  /// next load. Missing assets fall back to synthesised tones so effects still trigger.
  bool loadSoundEffects(const std::filesystem::path& assetRoot,
      const std::filesystem::path& skinDirectory = {});

  /// Decodes the effect bank for `skinDirectory` on a worker thread and keeps the result.
  /// The decode is the expensive half of loadSoundEffects; a loading screen calls this when
  /// the run starts and polls soundEffectsPrefetchDone() while it animates, so the frame
  /// that installs the bank only swaps buffers. A request for a different skin while the
  /// previous worker is still decoding is deferred to a later poll, never waited on here.
  void beginSoundEffectPrefetch(const std::filesystem::path& assetRoot,
      const std::filesystem::path& skinDirectory);
  /// True when no prefetch is running. A completed or failed prefetch both count as done.
  [[nodiscard]] bool soundEffectsPrefetchDone() const;

  /// Installs hit-sound buffers decoded by a chart-load worker. Each path is installed once;
  /// a buffer already present is left alone. The swap takes the same exclusive window as
  /// loadSoundEffects, so it is real-time safe.
  void installHitSounds(std::vector<std::pair<std::string, AudioBuffer>> buffers);

  /// Decodes `path` as the current music track. Replaces any previous track and
  /// rewinds the playhead.
  bool loadMusic(const std::filesystem::path& path);

  /// Installs music already decoded with `Decoder::decodeFile` for this engine's output
  /// rate. Decoding a track takes hundreds of milliseconds, so a caller that wants the
  /// screen to keep drawing decodes on its own thread and hands the buffer over here;
  /// the swap takes an exclusive window and is real-time safe. An empty buffer is
  /// rejected and leaves the current track alone.
  bool installDecodedMusic(AudioBuffer decoded, const std::filesystem::path& source = {});
  [[nodiscard]] bool hasMusicFile(const std::filesystem::path& path) const;

  /// Starts or resumes playback from the current playhead.
  void play();
  /// Freezes the playhead and silences output. `play()` resumes from that position.
  void pause();
  /// Stops output and rewinds the playhead.
  void stop();
  /// Releases the device while keeping the playhead, for application suspension.
  void suspend();
  /// Reopens the device after `suspend()` and resumes playback when it was running.
  void resume();
  /// Releases invalidated platform objects while retaining PCM; playback needs a new play().
  void invalidateOutputDevice();

  /// Moves the playhead to `second`. Works while playing and while paused.
  void seek(double second);
  /// Rewinds to the start and plays.
  void restart();
  /// Rewinds to the start but stays paused until `play()` or `resume()`.
  void restartPaused();

  /// Music gain, clamped to `[0, 5]`.
  void setVolume(float volume);
  /// Effect gain, clamped to `[0, 5]`.
  void setSoundEffectVolume(float volume);
  /// Alias of `setVolume`.
  void setMusicVolume(float volume);
  /// Alias of `setSoundEffectVolume`.
  void setSfxVolume(float volume);

  /// Playback rate, clamped to `[0.05, 4]`. 1.0 is unmodified speed.
  void setPlaybackSpeed(float speed);
  [[nodiscard]] float playbackSpeed() const;
  /// Restarts music playback at the end of the track instead of stopping.
  void setMusicLooping(bool looping);
  /// Enables the low-pass filter that muffles the music.
  void setLowPassEnabled(bool enabled);

  /// Queues one effect. `noteType` uses the note constants; hold notes reuse tap.
  /// Lock-free and allocation-free on the calling thread.
  void triggerSoundEffect(int noteType);
  /// Loads one additional effect from the chart package. An empty path or a failed decode
  /// leaves the ordinary type bank available as a fallback.
  bool loadHitSound(const std::filesystem::path& path);
  void triggerSoundEffect(int noteType, const std::string& hitSound);
  void triggerSoundEffect(int noteType, int noteIndex);
  /// Publish a manual judgement frame as one chord. The selected callback owns all its voices.
  void triggerLiveHits(std::span<const game::HitSoundEvent> hits);
#if defined(__ANDROID__)
  /// Optional bounded diagnostic of this application's own outgoing stereo f32 mix.
  void setHitPcmProbePath(std::filesystem::path path);
#endif
  /// Schedule an already confirmed hit on the music timeline. A stale output or full
  /// schedule declines the request so the judgement can still trigger it live.
  [[nodiscard]] std::uint64_t soundEpoch() const noexcept;
  bool scheduleSoundEffect(int noteType, const std::string& hitSound, double musicSec,
      std::uint64_t epoch);
  bool scheduleSoundEffect(int noteType, int noteIndex, double musicSec, std::uint64_t epoch);
  void setTimingDiagnostics(bool enabled);
  /// Drains optional timing diagnostics on the application thread.
  void drainTimingDiagnostics();

  /// Where the bank a note type reads came from. Hold notes report the tap bank; an unknown
  /// type reports `SoundEffectSource::None`. Read-only and safe from any thread.
  [[nodiscard]] SoundEffectSource soundEffectSource(int noteType) const;
  /// Diagnostic label of that bank: `skin:<path>`, `built-in:<relative path>`,
  /// `synthesized:<frequency>Hz` or `none`. Suitable for one start-up log entry.
  [[nodiscard]] std::string soundEffectSourceLabel(int noteType) const;
  /// Every bank's label on one line, for logging a run's effect setup once.
  [[nodiscard]] std::string soundEffectSourcesLabel() const;

  /// Interpolated mix position for scheduling. Gameplay follows generatedSec; output timing remains
  /// available separately for diagnostics.
  [[nodiscard]] double cursorSeconds() const;
  /// Same as `cursorSeconds`.
  [[nodiscard]] double getPlayheadSeconds() const;
  struct PlaybackPosition {
    double generatedSec{};
    double audibleSec{};
    double outputDelaySec{};
    bool deviceClock{};
  };
  /// Separates the scheduling cursor from the music currently reaching the output.
  /// Device timestamps are preferred; actual device buffering is the fallback.
  [[nodiscard]] PlaybackPosition playbackPosition() const;
  /// Duration of the loaded track in seconds, or 0 when nothing is loaded.
  [[nodiscard]] double getMusicDurationSeconds() const;

  [[nodiscard]] bool isPlaying() const;
  [[nodiscard]] bool isSuspended() const;
  [[nodiscard]] bool hasMusic() const;
  [[nodiscard]] bool musicLooping() const;

  /// Device sample rate, or 0 before the device is opened.
  [[nodiscard]] std::uint32_t outputSampleRate() const;
  /// Negotiated callback period, or the route's native burst for variable AAudio callbacks.
  [[nodiscard]] std::uint32_t outputPeriodFrames() const;
  /// Opening output queue depth in periods, rounded up for partial periods.
  [[nodiscard]] std::uint32_t outputPeriodCount() const;
  /// Actual working output buffer size in seconds, excluding downstream hardware latency.
  [[nodiscard]] double outputLatencySeconds() const;
  /// Backend and path the output currently runs on, for diagnostics.
  [[nodiscard]] std::string outputPathLabel() const;
  /// Maximum number of effects that can sound simultaneously.
  [[nodiscard]] static std::uint32_t voiceCapacity() noexcept;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace rechigros::audio
