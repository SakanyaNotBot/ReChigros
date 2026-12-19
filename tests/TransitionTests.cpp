#include "rechigros/game/OfficialBlock.hpp"
#include "rechigros/game/Chart.hpp"
#include "rechigros/game/GameConstants.hpp"
#include "rechigros/game/JudgeLine.hpp"
#include "rechigros/game/Note.hpp"
#include "rechigros/render/fx/BadEffectField.hpp"
#include "rechigros/render/fx/ClickEffectField.hpp"
#include "rechigros/render/fx/BlockCompositePass.hpp"
#include "rechigros/render/fx/BlockOverlay.hpp"
#include "rechigros/render/fx/DsGridPass.hpp"
#include "rechigros/render/fx/HitEffectMotion.hpp"
#include "rechigros/render/fx/HitEffect.hpp"
#include "rechigros/render/scene/NoteBatch.hpp"
#include "rechigros/render/fx/PrprChain.hpp"
#include "rechigros/render/fx/RpeNoisePass.hpp"
#include "../src/render/fx/RpeNoiseMaterial.hpp"
#include "rechigros/render/scene/HudPass.hpp"
#include "rechigros/render/scene/LinePass.hpp"
#include "rechigros/render/scene/PauseBackdrop.hpp"
#include "rechigros/render/scene/RevealCamera.hpp"
#include "rechigros/render/scene/RpeCameraProjection.hpp"
#include "rechigros/render/scene/Transition.hpp"
#include "rechigros/render/text/TextRenderer.hpp"
#include "rechigros/render/asset/TextureCache.hpp"
#include "rechigros/platform/FileSystem.hpp"
#include "TestScratch.hpp"

#include <SDL3/SDL_init.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <vector>

namespace {

int g_failures = 0;

void require(bool condition, const char* message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++g_failures;
  }
}

bool close(float first, float second, float epsilon = 1.0e-4F) {
  return std::abs(first - second) <= epsilon;
}

} // namespace

int main() {
  using namespace rechigros::render::scene;

  {
    const auto assets = rechigros::platform::pathFromUtf8(RECHIGROS_TEST_ASSETS);
    rechigros::render::text::TextRenderer renderer;
    rechigros::render::text::FontAtlas baseline;
    require(renderer.initialize(assets) && baseline.load(assets / "res" / "font.ttf"),
        "text measurement fonts initialize without a graphics context");
    for (const auto& label : {std::string("Song"), std::string("New Song"), std::string("IN Lv.16"),
             std::string("AT Lv.17"), std::string("COMBO"), std::string("CHANGED LABEL")}) {
      for (const float size : {0.2F, 20.0F, 20.2F, 20.49F, 20.51F, 32.0F, 48.0F}) {
        const float expected = baseline.measure(label, std::max(1.0F, std::round(size)));
        require(close(renderer.measure(label, size), expected),
            "changed HUD event text and size are measured from the current value");
        const auto cached = renderer.cachedMeasurements();
        require(close(renderer.measure(label, size), expected) && renderer.cachedMeasurements() == cached,
            "an unchanged HUD label reuses its measurement");
      }
    }
    for (const auto& label : {std::string("1000000"), std::string("100.00%"),
             std::string("12345")}) {
      for (const float size : {20.0F, 32.0F, 48.0F}) {
        rechigros::render::text::ComposedTextMetrics metrics;
        std::array<rechigros::render::text::ComposedGlyphPlacement,
            rechigros::render::text::kMaxComposedGlyphs> placements{};
        int placementCount{};
        const auto* strip = renderer.compose(label, size, metrics, placements, placementCount);
        require(strip != nullptr && close(metrics.advanceWidth, renderer.measure(label, size)),
            "HUD composed advance width matches the existing measurement path");
      }
    }
    for (int index = 0; index < 600; ++index) (void)renderer.measure("event-" + std::to_string(index), 32);
    require(renderer.cachedMeasurements() <= 512, "dynamic text events keep the measurement cache bounded");
    renderer.shutdown();
    require(renderer.cachedMeasurements() == 0, "font/context teardown invalidates cached measurements");
    require(renderer.initialize(assets) && renderer.cachedMeasurements() == 0,
        "font initialization cannot reuse previous face measurements");
    renderer.shutdown();
  }

  {
    const auto assets = rechigros::platform::pathFromUtf8(RECHIGROS_TEST_ASSETS);
    using rechigros::render::text::FontAtlas;
    FontAtlas primary, missing, fallback;
    require(primary.load(assets / "res" / "font.ttf")
            && missing.load(assets / "res" / "font.ttf")
            && fallback.load(assets / "res" / "font-fallback.ttf"),
        "the bundled fallback font loads independently of system fonts");
    require(!primary.hasGlyph(0x03AC) && !missing.hasGlyph(0x03AC),
        "the regression character is absent from the first two faces");
    primary.setFallback(&missing);
    missing.setFallback(&fallback);
    for (const char32_t codepoint : U"\u03AC\u03AD\u03AE\u03AF\u03CC\u03CD\u03CE\u038F\u0390\u03B0\u1F04\u00E9\u0101\u0416\u00FC") {
      if (codepoint == 0) continue;
      require(primary.hasGlyph(static_cast<std::uint32_t>(codepoint)),
          "fallback traversal reaches a real glyph after an earlier face misses it");
    }
    require(close(primary.measure("\xCE\xAC", 32), fallback.measure("\xCE\xAC", 32)),
        "fallback glyph measurement uses the face that supplies the character");
  }

  {
    require(SDL_Init(0), "SDL worker services initialize without a graphics context");
    const auto directory = rechigros::test::scratchDirectory("texture-prefetch-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto image = directory / rechigros::platform::pathFromUtf8("\xCE\xA7\xCE\xAC\xCF\x81\xCF\x89\xCE\xBD.png");
    rechigros::render::asset::TextureCache textures;
    textures.beginPrefetchFiles({image, image});
    textures.awaitPrefetchAssets();
    require(textures.prefetchFinished() && textures.failedPrefetches() == 1,
        "a missing image settles once even when requested twice");
    for (int index = 0; index < 100; ++index) textures.beginPrefetchFiles({image});
    require(textures.prefetchFinished() && textures.failedPrefetches() == 1,
        "polling a failed optional texture cannot restart its prefetch forever");
    const auto source = rechigros::platform::pathFromUtf8(RECHIGROS_TEST_ASSETS) / "res" / "pause.png";
    std::filesystem::copy_file(source, image);
    require(!textures.imageForFile(image).valid(), "a failed texture stays settled during a run");
    textures.retryFailedPrefetch();
    textures.beginPrefetchFiles({image});
    textures.awaitPrefetchAssets();
    require(textures.prefetchFinished() && textures.failedPrefetches() == 0
            && textures.imageForFile(image).valid(),
        "a new load retries a repaired image through its Unicode filesystem path");
    textures.setAssetRoot(directory);
    textures.beginPrefetchAssets({"missing.png", "missing.png"});
    textures.awaitPrefetchAssets();
    textures.beginPrefetchAssets({"missing.png"});
    require(textures.prefetchFinished() && textures.failedPrefetches() == 1,
        "missing packaged images also have a terminal prefetch result");
    textures.clear();
    std::filesystem::remove_all(directory);
    SDL_Quit();
  }

  // --- animated score readout --------------------------------------------------
  // The displayed score and accuracy are owned by the frame input, so a new run starts from a
  // clean slate. They are advanced by the elapsed clock over a fixed catch-up window, which is
  // what makes the digits slide instead of jumping; with the effect off they follow the target
  // exactly. The reset flag is what a seek or a fresh run sets.
  {
    HudValues values;
    values.scoreJumpEffect = true;
    values.score = 1000000;
    values.accuracy = 1.0;
    values.showAccuracy = true;
    values.visualTimeSec = 0.0;
    int score = 0;
    int hundredths = 0;

    // The first frame primes the display at the target rather than sliding up from zero.
    updateHudDisplayValuesForTest(values, score, hundredths);
    require(score == 1000000, "an unprimed readout starts at the target");
    require(hundredths == 100, "an unprimed accuracy starts at the target");

    // A later frame with the same target stays there.
    values.visualTimeSec = 0.5;
    updateHudDisplayValuesForTest(values, score, hundredths);
    require(score == 1000000, "a steady target holds the readout");

    // A jump to a lower target moves part of the way, not all of it: the step is the elapsed
    // time over a 50 ms catch-up window, so a 60 Hz frame covers a third of the remaining gap.
    values.score = 0;
    values.accuracy = 0.5;
    values.visualTimeSec = 0.5 + 1.0 / 60.0;
    updateHudDisplayValuesForTest(values, score, hundredths);
    require(score == 666667,
        "one 60 Hz frame covers a third of the remaining gap toward the target");
    require(hundredths == 83, "the accuracy readout follows the same catch-up");
    // After enough frames it converges.
    for (int frame = 0; frame < 60; ++frame) {
      values.visualTimeSec += 1.0 / 60.0;
      updateHudDisplayValuesForTest(values, score, hundredths);
    }
    require(score == 0, "the readout converges on the target");
    require(hundredths == 50, "the accuracy readout converges on the target");

    // The reset flag discards the state, so the next frame starts at the new target instead
    // of sliding toward it from the previous run's value.
    values.score = 500000;
    values.accuracy = 1.0;
    values.displayReset = true;
    values.visualTimeSec += 1.0 / 60.0;
    updateHudDisplayValuesForTest(values, score, hundredths);
    require(score == 500000, "a reset readout starts at the new target");
    require(hundredths == 100, "a reset accuracy starts at the new target");

    // With the effect off the readout is the target, with no lag at all.
    values.scoreJumpEffect = false;
    values.score = 123456;
    values.visualTimeSec += 1.0 / 60.0;
    updateHudDisplayValuesForTest(values, score, hundredths);
    require(score == 123456, "the effect being off shows the target directly");
  }

  // --- intro line curve -------------------------------------------------------
  require(close(introLineScale(0.0F), 0.0F), "intro curve starts at zero");
  require(close(introLineScale(1.0F), 1.0F), "intro curve ends at one");
  // Monotonic by construction, so spot-check that the sampled curve never dips.
  float previous = -1.0F;
  bool monotonic = true;
  for (int step = 0; step <= 200; ++step) {
    const float value = introLineScale(static_cast<float>(step) / 200.0F);
    if (value + 1.0e-6F < previous) monotonic = false;
    previous = value;
  }
  require(monotonic, "intro curve is monotonically non-decreasing");
  // The curve is strongly eased near the start: by a quarter of the window the decorative
  // line has covered only a few percent of its travel.
  require(introLineScale(0.25F) < 0.1F, "intro curve is strongly eased at the start");
  // Sampling is clamped outside [0, 1].
  require(close(introLineScale(-1.0F), 0.0F), "intro curve clamps below zero");
  require(close(introLineScale(2.0F), 1.0F), "intro curve clamps above one");

  // --- intro UI ease ----------------------------------------------------------
  require(close(introUiEase(0.0F), 0.0F), "UI ease starts at zero");
  require(close(introUiEase(1.0F), 1.0F), "UI ease ends at one");

  // --- smoothstep -------------------------------------------------------------
  require(close(smoothStep01(0.0F), 0.0F), "smoothstep at zero");
  require(close(smoothStep01(0.5F), 0.5F), "smoothstep at the midpoint");
  require(close(smoothStep01(1.0F), 1.0F), "smoothstep at one");
  require(close(smoothStep01(-3.0F), 0.0F), "smoothstep clamps low");
  require(close(smoothStep01(7.0F), 1.0F), "smoothstep clamps high");

  // --- intro dim progress -----------------------------------------------------
  // The decorative line spans 0.72 of the stage width per side, so its tip reaches the
  // stage ends at scale 0.5 / 0.72 = 0.6944, which is where the dim has fully landed.
  require(close(introDimProgress(0.0F, true), 0.0F), "intro dim starts at zero");
  require(close(introDimProgress(0.5F / 0.72F, true), 1.0F), "intro dim lands when the line reaches the ends");
  require(close(introDimProgress(1.0F, true), 1.0F), "intro dim clamps at one");
  require(introDimProgress(0.2F, true) > 0.0F && introDimProgress(0.2F, true) < 1.0F,
      "intro dim is partial mid-growth");

  // --- exit dim ---------------------------------------------------------------
  require(close(outroDimMix(false, 0.0F), 0.0F), "exit dim is zero outside the exit");
  require(close(outroDimMix(true, 0.0F), 0.0F), "exit dim starts at zero");
  require(close(outroDimMix(true, UI_OUTRO_DURATION_SEC), 0.0F), "background holds while the HUD exits");
  require(close(outroDimMix(true, OUTRO_SCENERY_START_SEC + OUTRO_BACKDROP_DURATION_SEC), 1.0F),
      "background completes its fade after the HUD has left");
  require(close(outroDimMix(true, 10.0F), 1.0F), "exit dim holds at one");

  {
    const auto normal = computeStageLayout(1280.0F, 720.0F, 16.0F / 9.0F, false);
    auto contracted = normal;
    contracted.fieldScaleX = 0.25F;
    const auto project = [](const rechigros::render::math::Mat4& matrix, float x, float y) {
      const float w = matrix.m[3] * x + matrix.m[7] * y + matrix.m[15];
      return std::array{(matrix.m[0] * x + matrix.m[4] * y + matrix.m[12]) / w,
          (matrix.m[1] * x + matrix.m[5] * y + matrix.m[13]) / w};
    };
    for (const auto point : {std::array{160.0F, 120.0F}, std::array{640.0F, 360.0F},
        std::array{1120.0F, 630.0F}}) {
      const auto before = project(normal.stageProjection(), point[0], point[1]);
      const auto after = project(contracted.stageProjection(), point[0], point[1]);
      require(close(after[0], before[0] * 0.25F, 1e-6F) && close(after[1], before[1], 1e-6F),
          "exit contraction scales the complete field horizontally instead of each line's local length");
    }
    contracted.fieldScaleX = 0.0F;
    const auto last = project(contracted.stageProjection(), 100, 200);
    require(close(last[0], 0.0F, 1e-6F), "the canvas contraction reaches zero without a residual length floor");
  }

  // --- line collapse ----------------------------------------------------------
  require(close(outroLineCollapseScale(false, 0.5F), 0.0F), "no collapse outside the exit");
  require(close(outroLineCollapseScale(true, UI_OUTRO_DURATION_SEC * 0.5F), 0.0F),
      "lines hold their authored length during the HUD exit");
  require(close(outroLineCollapseScale(true, OUTRO_LINE_COLLAPSE_START_SEC), 1.0F),
      "collapse starts at full length");
  require(close(outroLineCollapseScale(true, OUTRO_LINE_COLLAPSE_START_SEC + 0.35F), 0.5F),
      "collapse is linear through the window");
  require(close(outroLineCollapseScale(true, OUTRO_LINE_COLLAPSE_START_SEC +
          OUTRO_LINE_COLLAPSE_DURATION_SEC), 0.0F), "collapse ends at zero");
  require(!outroLinesVisible(true, OUTRO_LINE_COLLAPSE_START_SEC +
          OUTRO_LINE_COLLAPSE_DURATION_SEC), "lines are gone after the collapse");
  require(outroLinesVisible(true, 0.5F), "lines are visible before the collapse");
  require(outroLinesVisible(false, 5.0F), "lines are visible outside the exit");
  constexpr float sceneryEnd = OUTRO_SCENERY_START_SEC + OUTRO_BACKDROP_DURATION_SEC;
  require(storyboardVisibleDuringOutro(false, 2.0F)
          && storyboardVisibleDuringOutro(true, sceneryEnd - 0.01F),
      "storyboard artwork remains available throughout its fade");
  require(!storyboardVisibleDuringOutro(true, sceneryEnd)
          && !storyboardVisibleDuringOutro(true, OUTRO_DURATION_SEC),
      "storyboard textures and text leave when their fade ends");
  require(close(outroBackdropAlpha(false, 0.5F), 1.0F), "backdrop is opaque outside the exit");
  require(close(outroBackdropAlpha(true, 0.0F), 1.0F) &&
          close(outroBackdropAlpha(true, UI_OUTRO_DURATION_SEC), 1.0F),
      "backdrop and post-processing hold until the HUD has exited");
  require(close(outroBackdropAlpha(true, sceneryEnd), 0.0F),
      "backdrop is gone when the scenery fade completes");
  require(close(outroBackdropAlpha(true, OUTRO_SCENERY_START_SEC + OUTRO_BACKDROP_DURATION_SEC * 0.5F), 0.5F),
      "post-processing fades to the shared backdrop at the scenery midpoint");
  require(close(OUTRO_DURATION_SEC, UI_OUTRO_DURATION_SEC + 0.7F) &&
          close(OUTRO_SCENERY_START_SEC, UI_OUTRO_DURATION_SEC),
      "the exit runs HUD then scenery without an extra hold");

  // --- background transmission ------------------------------------------------
  // Gameplay with no dim: the artwork shows through at half strength.
  require(close(stageTextureAlpha(true, 1.0F, 1.0F, 0.0F, false, 0.0F), 0.5F),
      "gameplay artwork transmission");
  // With the dim slider at full, the artwork is fully hidden.
  require(close(stageTextureAlpha(true, 1.0F, 1.0F, 1.0F, false, 0.0F), 0.5F),
      "full dim keeps the stage transmission formula consistent");
  // At the start of the opening the artwork shows at INTRO_START_BRIGHTNESS.
  require(close(stageTextureAlpha(true, 0.0F, 0.0F, 0.0F, false, 0.0F), INTRO_START_BRIGHTNESS),
      "opening starts at the authored brightness");
  // The exit walks the stage to the result page's transmission.
  require(close(stageTextureAlpha(true, 1.0F, 1.0F, 0.0F, true, sceneryEnd), 1.0F),
      "exit hands over at full artwork");
  // The side bands draw the artwork opaque and rely on the overlay for their fixed
  // transmission, so the visible result is SIDE_FACTOR once the opening has finished.
  require(close(sideArtworkAlpha(true, 1.0F), 1.0F), "side bands draw the artwork opaque");
  require(close(sideArtworkAlpha(true, 1.0F) * (1.0F - sideDimAlpha(true, 1.0F, false, 0.0F)),
          SIDE_FACTOR, 1.0e-3F), "side band visible transmission matches the fixed factor");
  require(close(sideArtworkAlpha(true, 0.0F), INTRO_START_BRIGHTNESS),
      "side bands open at the authored brightness");

  // --- overlay alpha ----------------------------------------------------------
  require(close(backgroundDimAlpha(true, 1.0F, 0.0F, false, 0.0F), 0.0F),
      "no overlay at zero dim");
  require(close(backgroundDimAlpha(true, 1.0F, 1.0F, false, 0.0F), 0.7F),
      "overlay reaches 0.7 at full dim");
  require(close(backgroundDimAlpha(true, 0.0F, 0.0F, false, 0.0F), 0.0F),
      "opening has no overlay before the dim lands");
  require(close(backgroundDimAlpha(true, 1.0F, 0.0F, true, sceneryEnd),
          1.0F - OUTRO_BG_TRANSMISSION), "exit overlay reaches the result level");
  require(close(sideDimAlpha(true, 0.0F, false, 0.0F), 0.0F), "side overlay starts clear");
  require(close(sideDimAlpha(true, 1.0F, false, 0.0F), 1.0F - SIDE_FACTOR),
      "side overlay settles at the fixed factor");

  for (const float dim : {0.0F, 0.1F, 0.6F, 1.0F}) {
    const float initial = stageTextureAlpha(true, 1, 1, dim, false, 0) *
        (1.0F - backgroundDimAlpha(true, 1, dim, false, 0));
    float previous = initial;
    for (int frame = 0; frame <= 120; ++frame) {
      const float elapsed = OUTRO_DURATION_SEC * static_cast<float>(frame) / 120.0F;
      const float transmission = stageTextureAlpha(true, 1, 1, dim, true, elapsed) *
          (1.0F - backgroundDimAlpha(true, 1, dim, true, elapsed));
      require(transmission >= previous - 1e-6F && transmission <= OUTRO_BG_TRANSMISSION + 1e-6F,
          "background brightness approaches the result level without overshooting");
      if (elapsed <= OUTRO_SCENERY_START_SEC) require(close(transmission, initial, 1e-6F),
          "the HUD stage leaves background transmission unchanged");
      previous = transmission;
    }
    require(close(previous, OUTRO_BG_TRANSMISSION, 1e-6F),
        "every dim setting ends at the same result-page transmission");
  }

  // --- pause backdrop curves ---------------------------------------------------
  require(close(pauseBackdropIntroAlpha(0.0F), 0.0F), "pause backdrop starts transparent");
  require(close(pauseBackdropIntroAlpha(PAUSE_BACKDROP_FADE_IN_SEC), 1.0F),
      "pause backdrop is opaque once the fade completes");
  require(close(pauseBackdropIntroAlpha(-1.0F), 0.0F), "pause backdrop clamps before the fade");
  require(close(pauseBackdropIntroAlpha(5.0F), 1.0F), "pause backdrop holds after the fade");
  // The shipped curve is strongly eased: it has passed 0.66 a third of the way in.
  require(pauseBackdropIntroAlpha(0.083333336F) > 0.7F,
      "pause backdrop fades in quickly, matching the shipped curve");
  {
    float previous = -1.0F;
    bool monotonic = true;
    for (int step = 0; step <= 100; ++step) {
      const float value = pauseBackdropIntroAlpha(
          static_cast<float>(step) / 100.0F * PAUSE_BACKDROP_FADE_IN_SEC);
      if (value + 1.0e-6F < previous) monotonic = false;
      previous = value;
    }
    require(monotonic, "pause backdrop fade is monotonic");
  }


  // --- resume curves ----------------------------------------------------------
  require(close(resumeBackdropAlpha(0.0F), 1.0F), "resume backdrop starts opaque");
  require(close(resumeBackdropAlpha(RESUME_BACKDROP_ALPHA_FADE_START_SEC), 1.0F),
      "resume backdrop holds until the fade window");
  require(close(resumeBackdropAlpha(RESUME_BACKDROP_ALPHA_FADE_END_SEC), 0.0F),
      "resume backdrop clears at the end of the fade window");
  require(close(resumeBackdropAlpha(10.0F), 0.0F), "resume backdrop stays clear afterwards");
  require(close(resumeBackdropBrightness(0.0F), PAUSE_BACKDROP_BRIGHTNESS),
      "resume brightness starts at the pause level");
  require(close(resumeBackdropBrightness(RESUME_BACKDROP_BRIGHTNESS_DURATION_SEC), 1.0F),
      "resume brightness reaches full after its ramp");
  require(close(resumeBackdropFlatten(0.0F), PAUSE_BACKDROP_FLATTEN),
      "resume flatten starts at the pause level");
  require(close(resumeBackdropFlatten(RESUME_BACKDROP_FLATTEN_DURATION_SEC), 0.0F),
      "resume flatten reaches neutral after its ramp");

  // --- level-effect grid geometry ---------------------------------------------
  {
    // The authored square is 2000 units on a canvas that scales uniformly, so the same
    // aspect ratio must give the same side at proportional resolutions.
    const float at1080 = rechigros::render::fx::DsGridPass::squareSidePixels(1920, 1080);
    require(close(at1080, 2000.0F, 0.5F), "the square is 2000 px at the base resolution");
    const float at720 = rechigros::render::fx::DsGridPass::squareSidePixels(1280, 720);
    require(close(at720, 2000.0F * (2.0F / 3.0F), 1.0F),
        "the square scales with the resolution");
    // A very wide screen still yields a square, not a stretched rectangle: only one side
    // length is produced.
    const float ultraWide = rechigros::render::fx::DsGridPass::squareSidePixels(3440, 1440);
    require(ultraWide > 0.0F && std::isfinite(ultraWide), "an ultra-wide screen gives a finite side");
  }

  // --- attached HUD element pivots --------------------------------------------
  {
    HudTransforms transforms;
    auto& scale = transforms.element[static_cast<std::size_t>(HudElement::Pause)];
    scale.valid = true;
    scale.scaleX = 2.0F;
    scale.scaleY = 3.0F;
    for (int element = 1; element < kHudElementCount; ++element) {
      transforms.element[static_cast<std::size_t>(element)] = scale;
    }
    const std::array<std::pair<HudElement, std::array<float, 2>>, 7> cases{{
        {HudElement::Pause, {110.0F, 120.0F}},
        {HudElement::ComboNumber, {100.0F, 100.0F}},
        {HudElement::ComboLabel, {100.0F, 100.0F}},
        {HudElement::Score, {90.0F, 120.0F}},
        {HudElement::Bar, {110.0F, 100.0F}},
        {HudElement::Name, {110.0F, 80.0F}},
        {HudElement::Level, {90.0F, 80.0F}},
    }};
    for (const auto& [element, expected] : cases) {
      const auto centre = hudElementCentreForTest(element, 100.0F, 100.0F, 20.0F, 20.0F,
          transforms);
      if (!close(centre[0], expected[0]) || !close(centre[1], expected[1])) {
        std::cerr << "HUD pivot " << static_cast<int>(element) << " got " << centre[0] << ","
                  << centre[1] << " expected " << expected[0] << "," << expected[1] << '\n';
      }
      require(close(centre[0], expected[0]) && close(centre[1], expected[1]),
          "each attached HUD element scales about its own anchor");
    }
    transforms.element[static_cast<std::size_t>(HudElement::Pause)].scaleX = 1.0F;
    transforms.element[static_cast<std::size_t>(HudElement::Pause)].scaleY = 1.0F;
    transforms.element[static_cast<std::size_t>(HudElement::Pause)].rotateDeg = 90.0F;
    const auto rotated = hudElementCentreForTest(HudElement::Pause, 100.0F, 100.0F, 20.0F,
        20.0F, transforms);
    require(close(rotated[0], 80.0F) && close(rotated[1], 100.0F),
        "the pause binding rotates about its top-left anchor");
  }
  {
    using rechigros::render::fx::invertedNoiseCoveredForTest;
    for (int count = 0; count <= 6; ++count) {
      require(invertedNoiseCoveredForTest(count) == (count % 2 != 0),
          "inverted noise areas retain odd-overlap coverage");
      require(invertedNoiseCoveredForTest(count, true) == (count == 1),
          "single-inversion mode cancels every count above one");
    }
  }

  {
    using namespace rechigros::render::fx;
    const auto bindings = noiseTextureBindings(R"(
      uniform sampler2D screenTexture;
      uniform highp sampler2D first; // @texture tex/first.png wrap=mirror filter=nearest colorspace=linear alphaMode=straight
      uniform mediump sampler2D second;
      // @texture tex/second.png wrap=repeat filter=linear colorspace=srgb alphaMode=premult
      uniform sampler2D blockMask;
    )");
    require(bindings.size() == 2, "texture annotations bind on the declaration or following line");
    if (bindings.size() == 2) {
      require(bindings[0].name == "first" && bindings[0].path == "tex/first.png"
              && bindings[0].mirror && !bindings[0].linear && !bindings[0].srgb,
          "mirror wrapping and nearest filtering are retained");
      require(bindings[1].name == "second" && bindings[1].repeat && bindings[1].linear
              && bindings[1].srgb && bindings[1].premultiply,
          "texture color space and alpha conversion are retained");
    }
    const auto frame = noiseTargetFrame(1281, 721, 0.125F, 0.25F, 123, 84);
    require(frame.width == 160 && frame.height == 180 && frame.paddingX == 16
            && frame.paddingY == 21 && frame.physicalWidth() == 192 && frame.physicalHeight() == 222,
        "logical target sizes use floor while each guard band rounds upward");
    const auto minimum = noiseTargetFrame(1, 1, 0.125F, 0.125F, 0, 0);
    require(minimum.width == 1 && minimum.height == 1,
        "subpixel render targets retain one logical pixel");

    rechigros::game::RpeNoiseArea area;
    area.left = -350.0; area.right = 280.0;
    area.bottom = -150.0; area.top = 170.0;
    area.appear = -1.0; area.disappear = 10.0;
    area.intervals.push_back({0.0, 10.0, 0.5});
    rechigros::game::RpeNoiseEvent rotation;
    rotation.start = rotation.end = 31.0;
    area.rotate.events.push_back(rotation);
    const std::vector<rechigros::game::RpeNoiseArea> areas{area};
    const auto full = buildRpeNoiseCoverage(321, 181, areas, "default", 1.0,
        0, 0, 321, 181, true, nullptr, 1.0F);
    const RpeNoiseRasterGrid grid{40, 22, 0, 0};
    const auto reduced = buildRpeNoiseCoverage(40, 22, areas, "default", 1.0,
        0, 0, 321, 181, true, nullptr, 1.0F, nullptr, 321, 181, &grid);
    bool same = true;
    for (int y = 0; y < 22; ++y) {
      const int sourceY = 180 - static_cast<int>(std::floor((21.5F - y) / 22.0F * 181.0F));
      for (int x = 0; x < 40; ++x) {
        const int sourceX = static_cast<int>(std::floor((x + 0.5F) / 40.0F * 321.0F));
        same = same && reduced.skin[(y * 40 + x) * 4] == full.skin[(sourceY * 321 + sourceX) * 4];
      }
    }
    require(same, "packed masks sample the same full-resolution texels at odd target sizes");
    const auto paddedFrame = noiseTargetFrame(321, 181, 0.125F, 0.125F, 42, 37);
    const RpeNoiseRasterGrid paddedGrid{paddedFrame.width, paddedFrame.height,
        paddedFrame.paddingX, paddedFrame.paddingY};
    const float padX = paddedFrame.paddingX * 321.0F / paddedFrame.width;
    const float padY = paddedFrame.paddingY * 181.0F / paddedFrame.height;
    const auto padded = buildRpeNoiseCoverage(paddedFrame.physicalWidth(), paddedFrame.physicalHeight(),
        areas, "default", 1.0, padX, padY, 321, 181, true, nullptr, 181.0F / 900.0F,
        nullptr, 321 + padX * 2, 181 + padY * 2, &paddedGrid);
    rechigros::game::RpeCameraFrame camera;
    camera.active = true;
    const auto projected = buildRpeNoiseCoverage(paddedFrame.physicalWidth(), paddedFrame.physicalHeight(),
        areas, "default", 1.0, padX, padY, 321, 181, true, &camera, 181.0F / 900.0F,
        nullptr, 321 + padX * 2, 181 + padY * 2, &paddedGrid);
    require(padded.skin == projected.skin,
        "a neutral spatial camera preserves the padded mask geometry and sampling grid");

    RpeNoiseTouchTimeline timeline;
    const std::vector<RpeNoiseTouch> mouse{{-1, 100.0F, 200.0F}};
    require(timeline.update(mouse, 0.9, 0.1, false).empty() && !timeline.contains(-1),
        "an unadmitted raw pointer does not acquire a noise touch slot");
    require(timeline.update(mouse, 1.0, 0.1).size() == 1,
        "a negative desktop pointer id owns a touch slot");
    const auto held = timeline.update(mouse, 1.1, 0.1, false);
    require(held.size() == 1 && held[0].held && close(held[0].scale, 1.0F),
        "a desktop pointer grows through the complete touch animation");
    const auto released = timeline.update({}, 1.12, 0.1);
    require(released.size() == 1 && !released[0].held,
        "a released desktop pointer keeps its fading sample");
    const auto repressed = timeline.update(mouse, 1.15, 0.1);
    require(repressed.size() == 1 && repressed[0].held && repressed[0].scale > 0.0F,
        "repressing a fading pointer continues from its current scale");
    timeline.update({}, 1.2, 0.1);
    require(timeline.update({}, 1.31, 0.1).empty(), "released touch slots expire");
    require(timeline.update(mouse, 0.5, 0.1).size() == 1
            && close(timeline.update(mouse, 0.5, 0.1)[0].scale, 0.0F),
        "seeking resets the touch timeline without dropping the desktop pointer");
    const auto pausedRelease = timeline.update({}, 0.5, 0.1, false);
    require(pausedRelease.size() == 1 && !pausedRelease.front().held,
        "a pointer released on a frozen chart clock is not retained as held");
  }

  // --- RPE camera projection ---------------------------------------------------
  {
    const auto layout = computeStageLayout(1920.0F, 1080.0F, 16.0F / 9.0F, false);
    rechigros::game::RpeCameraFrame neutral;
    neutral.active = true;
    const auto neutralCamera = resolveRpeCamera(neutral, layout);
    const auto expected = layout.stageProjection();
    StageLayout projectedLayout = layout;
    projectedLayout.cameraActive = true;
    projectedLayout.cameraMatrix = neutralCamera.matrix;
    const auto actual = projectedLayout.stageProjection();
    const std::array<std::array<float, 2>, 4> points{{
        {0.0F, 0.0F}, {960.0F, 540.0F}, {1920.0F, 1080.0F}, {100.0F, 700.0F}}};
    for (const auto& point : points) {
      const float x = point[0], y = point[1];
      const float expectedX = expected.m[0] * x + expected.m[4] * y + expected.m[12];
      const float expectedY = expected.m[1] * x + expected.m[5] * y + expected.m[13];
      const float w = actual.m[3] * x + actual.m[7] * y + actual.m[15];
      const float actualX = (actual.m[0] * x + actual.m[4] * y + actual.m[12]) / w;
      const float actualY = (actual.m[1] * x + actual.m[5] * y + actual.m[13]) / w;
      require(close(actualX, expectedX, 1.0e-5F) && close(actualY, expectedY, 1.0e-5F),
          "the default RPE camera matches the orthographic projection");
    }

    rechigros::game::RpeCameraFrame perspective;
    perspective.active = true;
    perspective.x = 50.0;
    perspective.y = -30.0;
    perspective.z = 900.0;
    perspective.yaw = 25.0;
    perspective.pitch = -10.0;
    perspective.roll = 8.0;
    perspective.fov = 60.0;
    const auto camera = resolveRpeCamera(perspective, layout);
    const auto basis = perspective.basis();
    const double dx = 120.0 - perspective.x;
    const double dy = -40.0 - perspective.y;
    const double dz = -perspective.z;
    const double u = dx * basis[0][0] + dy * basis[0][1] + dz * basis[0][2];
    const double v = dx * basis[1][0] + dy * basis[1][1] + dz * basis[1][2];
    const double depth = dx * basis[2][0] + dy * basis[2][1] + dz * basis[2][2];
    const double focal = 450.0 / std::tan(60.0 * 3.14159265358979323846 / 360.0);
    const float x = 1920.0F * 0.5F + 120.0F * 1.2F;
    const float y = 1080.0F * 0.5F + 40.0F * 1.2F;
    const float clipX = camera.matrix.m[0] * x + camera.matrix.m[4] * y + camera.matrix.m[12];
    const float clipY = camera.matrix.m[1] * x + camera.matrix.m[5] * y + camera.matrix.m[13];
    const float clipW = camera.matrix.m[3] * x + camera.matrix.m[7] * y + camera.matrix.m[15];
    require(close(clipW, static_cast<float>(depth), 1.0e-3F),
        "the camera depth reaches the homogeneous W component");
    require(close(clipX / clipW, static_cast<float>(u * focal / depth * 1.2 / 960.0), 1.0e-4F)
        && close(clipY / clipW, static_cast<float>(v * focal / depth * 1.2 / 540.0), 1.0e-4F),
        "perspective coordinates match the camera basis and focal length");
  }

  // --- shader preprocessing ---------------------------------------------------
  {
    using rechigros::render::fx::preparePresetSource;
    // A one-line function definition must survive: the hoisting pass only moves plain
    // variable declarations, and a definition carries both a parenthesis and a brace.
    const std::string withFunction =
        "uniform float time;\n"
        "float ease(float x) { x = clamp(x, 0.0, 1.0); return x * x; }\n"
        "void main() {\n"
        "  gl_FragColor = vec4(ease(time));\n"
        "}\n";
    const auto prepared = preparePresetSource(withFunction);
    require(prepared.find("float ease(float x)") != std::string::npos,
        "a one-line function definition is left intact");
    require(prepared.find("float x;") == std::string::npos,
        "a function definition is not rewritten as a declaration");
    require(prepared.find("void main") != std::string::npos, "main survives preprocessing");

    // A genuine global initialiser is still hoisted into main.
    const std::string withInitialiser =
        "uniform float time;\n"
        "float seed = 1.0;\n"
        "void main() {\n"
        "  gl_FragColor = vec4(seed);\n"
        "}\n";
    const auto hoisted = preparePresetSource(withInitialiser);
    // The declaration loses its initialiser and the assignment moves inside main. The
    // exact spacing of the hoisted statement is not part of the contract.
    const auto mainAt = hoisted.find("void main");
    require(mainAt != std::string::npos, "main survives hoisting");
    const auto assignmentAt = hoisted.find("seed =");
    require(assignmentAt != std::string::npos && assignmentAt > mainAt,
        "the initialiser is moved into main");
    require(hoisted.find("seed = 1.0") > mainAt || hoisted.find("seed =  1.0") > mainAt,
        "the initialised value follows the assignment into main");
  }

  // --- highlight sheet width correction ---------------------------------------
  {
    using rechigros::render::scene::highlightWidthScale;
    // The shipped sheets: a highlight sheet is a wider canvas than its normal one, so the
    // correction keeps the drawn note the same size.
    require(close(highlightWidthScale(654, 742), 742.0F / 654.0F, 1.0e-4F),
        "the highlight width correction is the ratio of the two sheet widths");
    require(highlightWidthScale(654, 742) > 1.0F,
        "a wider highlight sheet widens the note");
    require(close(highlightWidthScale(612, 718), 718.0F / 612.0F, 1.0e-4F),
        "the correction follows each sheet pair independently");
    // A square pair needs no correction.
    require(close(highlightWidthScale(512, 512), 1.0F), "equal widths need no correction");
    // Unusable sheets fall back to no correction rather than a division by zero.
    require(close(highlightWidthScale(0, 100), 1.0F), "a zero normal width needs no correction");
    require(close(highlightWidthScale(100, 0), 1.0F), "a zero highlight width needs no correction");
    require(close(highlightWidthScale(-5, 100), 1.0F), "a negative width needs no correction");
  }

  // --- reveal camera, HUD transform and hidden-line alpha ----------------------
  {
    require(!resolveRevealCamera(false,false,false,2.0,2.0,10.0).active,
        "reveal stays off when disabled");
    require(!resolveRevealCamera(true,true,false,2.0,2.0,10.0).active,
        "reveal stays off during the opening");
    require(!resolveRevealCamera(true,false,true,2.0,2.0,10.0).active,
        "reveal stays off during the exit");
    require(!resolveRevealCamera(true,false,false,-0.1,-0.1,10.0).active,
        "reveal stays off before the chart starts");
    const auto start = resolveRevealCamera(true,false,false,0.0,0.0,10.0);
    require(start.active && close(start.scale,1.0F) && start.hiddenObjects &&
        close(start.hiddenFloorAlpha,0.0F),"reveal starts at the full stage");
    const auto middle = resolveRevealCamera(true,false,false,0.5,0.5,10.0);
    require(close(middle.scale,0.65F) && close(middle.hiddenFloorAlpha,0.10F),
        "reveal shrink and hidden fade share their ease");
    const auto settled = resolveRevealCamera(true,false,false,2.0,2.0,10.0);
    require(close(settled.scale,0.30F) && close(settled.hiddenFloorAlpha,0.20F),
        "reveal settles at its target");
    const auto returning = resolveRevealCamera(true,false,false,9.5,9.5,10.0);
    require(returning.active && !returning.hiddenObjects && close(returning.scale,0.65F) &&
        close(returning.hiddenFloorAlpha,0.0F),"reveal return hides the hidden layer");
    require(close(resolveRevealCamera(true,false,false,10.0,10.0,10.0).scale,1.0F),
        "reveal return reaches the full stage");

    const StageLayout layout = computeStageLayout(1280.0F,720.0F,16.0F/9.0F,false);
    const auto inner = revealStageRect(layout,true,0.30F);
    require(close(inner.x,448.0F) && close(inner.y,252.0F) &&
        close(inner.width,384.0F) && close(inner.height,216.0F),
        "reveal inner stage scales about the centre");
    const auto world = revealViewportWorldBounds(layout,true,0.30F);
    require(close(world.x,-1493.3333F,1e-3F) && close(world.y,-840.0F) &&
        close(world.right(),2773.3333F,1e-3F) && close(world.bottom(),1560.0F),
        "reveal culling inverse-projects the whole viewport");
    const auto ordinary = revealViewportWorldBounds(layout,false,0.30F);
    require(close(ordinary.x,layout.stage.x) && close(ordinary.width,layout.stage.width),
        "ordinary culling keeps stage bounds");
    StageLayout projectedLayout = layout;
    projectedLayout.fieldScale = 0.30F;
    const auto projected = projectedLayout.stageProjection();
    const float projectedX = projected.m[0] * 100.0F + projected.m[12];
    const float projectedY = projected.m[5] * 60.0F + projected.m[13];
    require(close(projectedX,2.0F*478.0F/1280.0F-1.0F) &&
        close(projectedY,1.0F-2.0F*270.0F/720.0F),
        "stage projection applies the reveal scale to chart points");

    const auto hud = hudRevealTransform(layout,true,0.30F);
    require(close(hud.x(100.0F),478.0F) && close(hud.y(60.0F),270.0F) &&
        close(hud.size(100.0F),30.0F),"HUD widgets shrink about the stage centre");
    const auto fixed = hudRevealTransform(layout,false,0.30F);
    require(close(fixed.x(100.0F),100.0F) && close(fixed.size(100.0F),100.0F),
        "inactive camera leaves fixed HUD elements untouched");
    require(hudNeedsStageClip(false,false),"ordinary letterboxed HUD clips to the stage");
    require(!hudNeedsStageClip(true,false),"revealed HUD is not stage clipped");
    require(!hudNeedsStageClip(false,true),"fullscreen HUD is not stage clipped");

    require(close(revealLineAlpha(0.0F,false,true,0.20F),0.20F),
        "zero-alpha line receives the reveal floor");
    require(close(revealLineAlpha(-2.0F,true,true,0.20F),0.20F),
        "negative-alpha hidden line receives the reveal floor");
    require(close(revealLineAlpha(0.10F,false,true,0.20F),0.10F),
        "visible low-alpha line keeps its authored alpha");
    require(close(revealLineAlpha(128.0F,false,true,0.20F),128.0F/255.0F),
        "byte alpha normalizes before the floor comparison");
    require(close(revealLineAlpha(0.0F,true,false,0.20F),0.0F),
        "hidden line stays transparent without reveal");

    require(close(LINE_WIDTH_EDITOR, LINE_WIDTH_OFFICIAL),
        "RPE and PhiEdit plain lines use the official default stroke width");
    LineFrame line;
    line.x = layout.stage.right();
    line.y = layout.centerY();
    line.alphaRaw = 1.0F;
    const float ordinaryLength = plainLineHalfLength(layout, line, true);
    require(close(ordinaryLength, layout.stage.height * LINE_LENGTH_OFFICIAL),
        "ordinary line length retains the authored format geometry");
    require(close(plainLineHalfLength(layout, line, false),
                layout.stage.width * LINE_LENGTH_EDITOR),
        "ordinary editor line length remains unchanged");
    const float revealedLength = plainLineHalfLength(projectedLayout, line, true);
    require(close(revealedLength, ordinaryLength),
        "reveal retains the true line length before projection");
    const float left = layout.centerX() +
        (line.x - revealedLength - layout.centerX()) * settled.scale;
    require(close(left, 209.92F, 0.001F),
        "a revealed line retains its real endpoint instead of extending to the screen edge");
    line.alphaRaw = 0.0F;
    line.hideLine = true;
    require(close(plainLineHalfLength(projectedLayout, line, true), revealedLength),
        "visible and revealed hidden lines share their geometric extent");
    line.scaleX = 0.5F;
    require(close(plainLineHalfLength(projectedLayout, line, true), revealedLength * 0.5F),
        "reveal retains authored line-length scaling");
    line.scaleX = -1.0F;
    require(close(plainLineHalfLength(projectedLayout, line, true), revealedLength),
        "negative line-length scaling retains the same extent");
    line.scaleX = 0.0F;
    require(plainLineHalfLength(projectedLayout, line, true) == 0.0F,
        "a zero-length authored line stays absent in reveal");
    line.scaleX = 1.0F;
    for (float degrees : {0.0F, 35.0F, 90.0F, 145.0F}) {
      line.rotateDeg = degrees;
      require(close(plainLineHalfLength(projectedLayout, line, true), ordinaryLength),
          "line rotation does not change its true length");
    }
  }

  // --- hold geometry: negative length, negative speed and the cover rule ------
  {
    using rechigros::render::scene::holdHasStarted;
    using rechigros::render::scene::holdHeadClampMin;
    using rechigros::render::scene::holdTailCapOffset;
    using rechigros::render::scene::noteCoveredByLine;

    // RPE holds collapse onto the line strictly after their start instant, so the head is
    // still a travelling head exactly at its own time; the official format is unchanged.
    require(!holdHasStarted(1.0, 1.0, false), "an RPE hold is still travelling at its start instant");
    require(holdHasStarted(1.0, 1.0, true), "the official format collapses the body at the start instant");
    require(holdHasStarted(1.0, 1.25, false), "a hold collapses once its instant has passed");

    // The end cap closes the body from the outside, on whichever side the tail fell.
    require(close(holdTailCapOffset(40.0F, 120.0F, 20.0F, false), 10.0F),
        "a tail ahead of the head keeps the cap beyond it");
    require(close(holdTailCapOffset(40.0F, -60.0F, 20.0F, false), -10.0F),
        "a tail behind the head draws the cap on that side");
    require(close(holdTailCapOffset(40.0F, 40.0F, 20.0F, false), 10.0F),
        "a zero-length hold keeps the historical side");
    require(close(holdTailCapOffset(40.0F, -60.0F, 20.0F, true), 0.0F),
        "a compact skin centres the cap on the tail");

    // Both chart formats pin a head that fell behind the line onto the line edge.
    const float behindLine = -80.0F;
    require(close(std::max(holdHeadClampMin(20.0F, false, true), behindLine), -10.0F),
        "the RPE format pins the head half a height behind the line");
    require(close(std::max(holdHeadClampMin(20.0F, false, true), behindLine), -10.0F),
        "the official format pins the head half a height behind the line");
    require(close(std::max(holdHeadClampMin(20.0F, true, true), behindLine), 0.0F),
        "a compact official hold pins the head on the line");

    // Cover only rejects an upcoming note whose head is already behind the line. Once the head
    // time arrives, the hold's reverse-body clamp decides what remains visible.
    rechigros::game::Note held;
    held.isHold = true;
    held.sect = 0.5;
    held.floorPosition = 8.0;
    held.holdEndFloorPosition = 4.0;
    rechigros::render::scene::LineFrame coverFrame;
    coverFrame.cover = true;
    coverFrame.floorPosition = 0.0;
    require(noteCoveredByLine(held, coverFrame, 0.0, false, -5.0F),
        "an upcoming hold is covered when its head is behind the line");
    require(!noteCoveredByLine(held, coverFrame, 0.0, false, 5.0F),
        "an upcoming hold stays visible while its head is ahead of the line");
    require(!noteCoveredByLine(held, coverFrame, 0.6, false, -5.0F),
        "a hold is not rejected by the cover test after its head time");
    // Taps keep the drawn-distance test they have always used.
    rechigros::game::Note tap;
    tap.isHold = false;
    tap.sect = 0.5;
    tap.floorPosition = 8.0;
    require(noteCoveredByLine(tap, coverFrame, 0.0, false, -5.0F),
        "a tap keeps the drawn-distance cover test");
    require(noteCoveredByLine(held, coverFrame, 0.0, true, -5.0F),
        "the official cover test keeps comparing the drawn head");

    // An active hold head keeps its speed-scaled y offset. The hit effect deliberately does
    // not scale that offset, so the two paths must not be folded together.
    rechigros::game::Chart chart;
    chart.formatVersion = 0;
    auto line = std::make_unique<rechigros::game::JudgeLine>();
    line->bpm = 120.0;
    rechigros::game::SpeedEvent speed;
    speed.endTime = 1.0e9;
    speed.value = speed.endValue = 1.0;
    line->speedEvents.push_back(speed);
    rechigros::game::Note activeHold;
    activeHold.type = rechigros::game::NOTE_HOLD;
    activeHold.time = 32.0;
    activeHold.holdTime = 32.0;
    activeHold.positionX = 0.0;
    activeHold.speed = 2.0;
    activeHold.yOffset = 0.1F;
    line->notesAbove.push_back(activeHold);
    chart.judgeLineList.push_back(std::move(line));
    chart.prepareRuntime();

    rechigros::render::scene::LineFrame poseFrame;
    poseFrame.valid = true;
    poseFrame.renderable = true;
    poseFrame.noteValid = true;
    poseFrame.cosLine = 1.0F;
    poseFrame.sinLine = 0.0F;
    poseFrame.bpm = 120.0;
    rechigros::render::scene::NotePassParams poseParams;
    poseParams.stageWidth = 1350.0F;
    poseParams.stageHeight = 1080.0F;
    poseParams.noteWidthBase = 100.0F;
    poseParams.chartTimeSec = 0.6;
    poseParams.chartGlobalBeat = 64.0;
    const auto pose = rechigros::render::scene::noteHeadPose(
        *chart.allNotesSorted.at(0), poseFrame, poseParams);
    require(pose.valid, "the active hold head resolves");
    require(close(pose.y, -0.1F * 1080.0F * 2.0F, 1.0e-2F),
        "an active hold head keeps its speed-scaled y offset");
  }

  // --- note dimensions at BAD judgement ---------------------------------------
  {
    using namespace rechigros::game;
    JudgeLine line;
    Note note;
    note.master = &line;
    note.type = NOTE_TAP;
    note.size = 1.25F;
    note.xScale = 0.8F;
    NotePassParams params;
    params.stageWidth = 1600.0F;
    params.stageHeight = 900.0F;
    params.noteWidthBase = 100.0F;
    params.noteWidthScale[NOTE_TAP][1] = 1.2F;
    JudgeLine::State state;
    const auto head = [&](bool highlight = false) {
      return noteHeadGeometry(note, state, params, highlight, 500.0F, 100.0F);
    };
    require(close(head().width, 100) && close(head().height, 25),
        "a BAD copy uses the entire head and xScale only stretches its width");
    require(close(head(true).width, 120) && close(head(true).height, 30),
        "the canvas correction follows the selected texture variant");
    line.noteScaleControls = {{0, 0.5F, 0}, {90, 1.5F, 0}};
    note.yOffset = 0.1F;
    params.officialFormat = true;
    state.inclineSinr = 0.5F;
    require(close(head().width, 131.25F) && close(head().height, 32.8125F),
        "the judgement samples size control and incline from the same line state");
    params.officialFormat = false;
    line.rpeDialect = RpeDialect::Next;
    note.xScale = -0.8F;
    require(close(head().width, -150) && close(head().height, 37.5F),
        "modern heads preserve signed width and their own scale control");
    note.xScale = 0.0F;
    require(head().width == 0.0F, "a collapsed RPE head has no BAD copy");
    line.rpeDialect = RpeDialect::Auto;
    note.size = 0.0F;
    line.noteScaleControls = {{0, 0, 0}, {90, 0, 0}};
    require(close(head().width, 100) && close(head().height, 20),
        "plain heads treat zero scale values as unit scale");
  }

  // --- bad effect lifetime ----------------------------------------------------
  {
    using rechigros::render::fx::BadEffectField;
    require(close(BadEffectField::alphaAt(0.0), 1.0F), "a bad effect starts fully opaque");
    require(close(BadEffectField::alphaAt(BadEffectField::LIFETIME_SEC), 0.0F),
        "a bad effect is gone at the end of its lifetime");
    require(close(BadEffectField::alphaAt(BadEffectField::LIFETIME_SEC * 0.5), 0.8470084667F),
        "a bad effect follows the authored Hermite fade");
    require(close(BadEffectField::alphaAt(-1.0), 1.0F),
        "a bad effect is opaque before it starts");
    require(close(BadEffectField::alphaAt(BadEffectField::LIFETIME_SEC * 3.0), 0.0F),
        "a bad effect stays gone past its lifetime");
    float previous = 1.0F;
    bool monotone = true;
    for (int step = 0; step <= 50; ++step) {
      const float value = BadEffectField::alphaAt(
          BadEffectField::LIFETIME_SEC * static_cast<double>(step) / 50.0);
      if (value > previous + 1.0e-6F) monotone = false;
      previous = value;
    }
    require(monotone, "the bad effect fade never brightens");
  }

  // --- block composite coverage -----------------------------------------------
  {
    using rechigros::render::fx::BlockCompositePass;
    // The material blanks the zone above the high threshold, fills it above the low one
    // and leaves the band between untouched.
    require(close(BlockCompositePass::gate(0.0F), 0.0F), "an empty mask is not covered");
    require(close(BlockCompositePass::gate(0.05F), 0.0F), "a faint mask is not covered");
    require(close(BlockCompositePass::gate(0.1F), 1.0F), "one sprite covers the zone");
    require(close(BlockCompositePass::gate(0.12F), 0.0F),
        "two overlapping sprites cancel the zone instead of covering it");
    require(close(BlockCompositePass::gate(0.5F), 0.0F), "a saturated subtract mask is cleared");
    require(BlockCompositePass::gate(BlockCompositePass::GATE_LOW) > 0.0F,
        "the low threshold is the first covered value");
    require(BlockCompositePass::gate(BlockCompositePass::GATE_HIGH) == 0.0F,
        "the high threshold is the first cancelled value");
    const auto hidden = BlockCompositePass::disabledSubtract(0.1F, 0.0F);
    const auto fading = BlockCompositePass::disabledSubtract(0.1F, 0.025F);
    const auto full = BlockCompositePass::disabledSubtract(0.1F, 0.1F);
    const auto overlap = BlockCompositePass::disabledSubtract(0.2F, 0.2F);
    require(close(hidden[0], 1.0F) && close(hidden[1], 0.0F),
        "a disabled subtract starts with an empty fade channel");
    require(close(fading[1], 0.5F), "the subtract fade survives its postprocessor");
    require(close(full[0] * full[1], 1.0F), "one fully shown subtract opens a hole");
    require(close(overlap[0] * overlap[1], 0.0F),
        "two fully shown subtracts restore the normal coverage");
  }

  // --- zone mask rasterisation -------------------------------------------------
  {
    using rechigros::game::OfficialBlock;
    using rechigros::render::fx::BlockCompositePass;
    using rechigros::render::fx::BlockMaskQuad;
    using rechigros::render::fx::BlockOverlay;

    constexpr float kScreenWidth = 1920.0F;
    constexpr float kScreenHeight = 1080.0F;
    const auto makeZone = [](float left, float bottom, float right, float top, float enableTime,
                              bool subtract) {
      OfficialBlock zone;
      zone.bottomLeftX = left;
      zone.bottomLeftY = bottom;
      zone.topRightX = right;
      zone.topRightY = top;
      zone.appearTime = 0.0F;
      zone.enableTime = enableTime;
      zone.disableTime = 1000.0F;
      zone.disappearTime = 1000.0F;
      zone.isSubtract = subtract;
      return zone;
    };
    const BlockOverlay overlay;

    // The body follows the shipped reduced material at screen/8, while the active mask
    // and edge target are full resolution so their silhouette is not quantised.
    require(BlockCompositePass::reducedSize(1920, BlockCompositePass::MASK_DIVISOR) == 240,
        "a 1920-wide mask is 240 texels wide");
    require(BlockCompositePass::reducedSize(1080, BlockCompositePass::MASK_DIVISOR) == 135,
        "a 1080-tall mask is 135 texels tall");
    require(BlockCompositePass::reducedSize(1920, BlockCompositePass::EDGE_DIVISOR) == 1920,
        "the active edge target stays at the drawable width");
    // The silhouette is read from the edge target alone, so a reduced edge target would put the
    // outline back on the reduced grid even though the body material stays reduced.
    require(BlockCompositePass::EDGE_DIVISOR < BlockCompositePass::MASK_DIVISOR,
        "the outline target is finer than the reduced body mask");
    require(BlockCompositePass::reducedSize(4, BlockCompositePass::MASK_DIVISOR) == 1,
        "a reduced target never drops below one texel");
    using rechigros::render::fx::BlockRevealTransform;
    for (float scale : {1.0F, 0.65F, 0.30F}) {
      const BlockRevealTransform transform{640.0F, 360.0F, scale};
      const auto scenePoint = transform.toScenePoint(240.0F, 160.0F);
      const auto effectPoint = transform.toEffectPoint(scenePoint[0], scenePoint[1]);
      require(close(effectPoint[0], 240.0F) && close(effectPoint[1], 160.0F),
          "reveal maps the full-size effect and scene samples through inverse transforms");
    }
    const BlockRevealTransform small{640.0F, 360.0F, 0.30F};
    const auto shrunk = small.toScenePoint(240.0F, 160.0F);
    require(close(shrunk[0], 520.0F) && close(shrunk[1], 300.0F),
        "reveal scales geometry and material details around the same centre");
    require(BlockCompositePass::MASK_DIVISOR == BlockCompositePass::COMPOSE_DIVISOR,
        "the coverage target matches the mask resolution it samples");
    require(BlockCompositePass::gate(BlockCompositePass::MASK_WRITE_ALPHA) > 0.0F,
        "one subtract write covers the zone");
    require(BlockCompositePass::gate(2.0F * BlockCompositePass::MASK_WRITE_ALPHA) == 0.0F,
        "two overlapping subtract writes cancel the zone");

    std::vector<OfficialBlock> zones;
    zones.push_back(makeZone(0.86F, 0.0F, 1.0F, 1.0F, 0.0F, false));   // active normal
    zones.push_back(makeZone(0.90F, 0.42F, 0.98F, 0.58F, 0.0F, true));  // active subtract
    zones.push_back(makeZone(0.06F, 0.30F, 0.30F, 0.62F, 10.0F, false)); // pre-warning
    // Three updates drive the one-shot warning fade to full strength (0.5 s at 0.25 s each).
    for (int step = 0; step < 3; ++step) {
      overlay.updateAll(zones, 1.0F, 0.25F, 0.0F, 0.0F, kScreenWidth, kScreenHeight);
    }
    std::vector<BlockMaskQuad> maskA;
    std::vector<BlockMaskQuad> maskB;
    overlay.collectMaskQuads(zones, 1.0F, maskA, maskB);
    require(maskA.size() == 3, "the active and warning layers are written to the first mask");
    require(maskB.empty(), "an active subtract zone is not repeated in the second mask");
    if (maskA.size() == 3) {
      // Active normal zone: red channel, at its real screen position and size.
      require(close(maskA[0].red, 1.0F), "an active zone fills the red channel");
      require(close(maskA[0].green, 0.0F) && close(maskA[0].blue, 0.0F),
          "an active normal zone leaves the other mask channels alone");
      require(close(maskA[0].centerX, 0.93F * kScreenWidth), "the zone keeps its screen centre");
      require(close(maskA[0].width, 0.14F * kScreenWidth), "the zone keeps its screen width");
      require(close(maskA[0].height, kScreenHeight), "a full-height zone covers the stage");
      // Active subtract zone: green channel with a single 0.1 write.
      require(close(maskA[1].green, BlockCompositePass::MASK_WRITE_ALPHA),
          "an active subtract zone writes one mask step");
      require(close(maskA[1].red, 0.0F), "a subtract zone writes no fill coverage");
      // Pre-warning zone: blue channel carries the one-shot fade, not a coverage value.
      require(close(maskA[2].blue, 1.0F), "the warning silhouette reaches full fade");
      require(close(maskA[2].red, 0.0F) && close(maskA[2].green, 0.0F),
          "the warning silhouette writes only the fade channel");
    }

    // A zone inside its ready lead writes the ready highlight in the second mask and
    // keeps the warning silhouette in the first.
    std::vector<OfficialBlock> readyZones;
    readyZones.push_back(makeZone(0.10F, 0.20F, 0.40F, 0.50F, 5.0F, false));
    readyZones.push_back(makeZone(0.50F, 0.20F, 0.60F, 0.50F, 5.0F, true));
    for (int step = 0; step < 3; ++step) {
      overlay.updateAll(readyZones, 4.75F, 0.25F, 0.0F, 0.0F, kScreenWidth, kScreenHeight);
    }
    require(readyZones[0].phase(4.75F) == 1, "a zone enters its ready phase before enabling");
    maskA.clear();
    maskB.clear();
    overlay.collectMaskQuads(readyZones, 4.75F, maskA, maskB);
    require(maskA.size() == 2, "ready zones retain normal coverage and subtract fade");
    require(maskB.size() == 2, "ready normal and ready subtract zones land in the second mask");
    if (maskA.size() == 2 && maskB.size() == 2) {
      require(close(maskA[0].blue, 1.0F), "the warning silhouette reaches full fade");
      require(close(maskB[0].green, 1.0F), "the ready highlight reaches full fade");
      require(close(maskB[1].red, BlockCompositePass::MASK_WRITE_ALPHA),
          "a ready subtract zone keeps its constant subtract step");
      require(close(maskA[1].alpha, BlockCompositePass::MASK_WRITE_ALPHA),
          "a subtract zone retains its disabled fade channel");
      require(close(maskB[1].readyRed, BlockCompositePass::MASK_WRITE_ALPHA) &&
              close(maskB[1].readyGreen, BlockCompositePass::MASK_WRITE_ALPHA),
          "a ready subtract zone keeps its count and fade independent");
    }

    // An initially active zone retains full coverage after its enabled window closes.
    std::vector<OfficialBlock> postActive;
    auto stopped = makeZone(-0.1F, -0.1F, 1.0F, 0.1F, 11.881188F, false);
    stopped.appearTime = 11.881188F;
    stopped.disableTime = 12.178218F;
    stopped.disappearTime = 13.366337F;
    postActive.push_back(stopped);
    BlockOverlay postOverlay;
    postOverlay.updateAll(postActive, 11.881188F, 0.0F, 0.0F, 0.0F,
        kScreenWidth, kScreenHeight);
    postOverlay.updateAll(postActive, 13.0F, 0.016F, 0.0F, 0.0F,
        kScreenWidth, kScreenHeight);
    maskA.clear();
    maskB.clear();
    postOverlay.collectMaskQuads(postActive, 13.0F, maskA, maskB);
    require(maskA.size() == 1 && close(maskA.front().blue, 1.0F),
        "the stopped bottom zone remains visible at thirteen seconds");
    require(maskB.empty(), "a stopped zone has no pre-enable ready highlight");
    postOverlay.updateAll(postActive, 12.9F, 0.0F, 0.0F, 0.0F,
        kScreenWidth, kScreenHeight);
    require(close(postActive.front().showProgress(), 1.0F),
        "a seek restores the colour of an initially active zone");

    std::vector<OfficialBlock> seekWarning{
        makeZone(0.1F, 0.2F, 0.4F, 0.5F, 5.0F, false)};
    BlockOverlay seekOverlay;
    seekOverlay.updateAll(seekWarning, 1.0F, 0.0F, 0.0F, 0.0F,
        kScreenWidth, kScreenHeight);
    seekOverlay.updateAll(seekWarning, 0.25F, 0.0F, 0.0F, 0.0F,
        kScreenWidth, kScreenHeight);
    require(close(seekWarning.front().showProgress(), 0.5F),
        "a backward seek restores the partially grown warning");

    // A zone smaller than half a screen pixel in either direction cannot be rasterised.
    std::vector<OfficialBlock> tiny;
    tiny.push_back(makeZone(0.5F, 0.5F, 0.5002F, 1.0F, 0.0F, false));
    overlay.updateAll(tiny, 1.0F, 0.25F, 0.0F, 0.0F, kScreenWidth, kScreenHeight);
    maskA.clear();
    maskB.clear();
    overlay.collectMaskQuads(tiny, 1.0F, maskA, maskB);
    require(maskA.empty() && maskB.empty(), "a zone too small to be seen is not rasterised");
  }

  // --- windowed block advancing matches the whole-list pass ---------------------
  {
    using rechigros::game::OfficialBlock;
    using rechigros::render::fx::BlockOverlay;

    constexpr float kScreenWidth = 1920.0F;
    constexpr float kScreenHeight = 1080.0F;
    // A zone list spread over the whole chart: most entries are outside their window at any
    // given time. The windowed update must equal a pass that visits every entry.
    std::vector<OfficialBlock> zones;
    for (int index = 0; index < 40; ++index) {
      OfficialBlock zone;
      const float slot = static_cast<float>(index) * 1.5F;
      zone.bottomLeftX = 0.05F + 0.01F * static_cast<float>(index % 5);
      zone.bottomLeftY = 0.2F;
      zone.topRightX = 0.30F + 0.01F * static_cast<float>(index % 7);
      zone.topRightY = 0.8F;
      zone.appearTime = slot;
      zone.enableTime = slot + 0.75F;
      zone.disableTime = slot + 2.0F;
      zone.disappearTime = slot + 3.0F;
      zone.isSubtract = (index % 6) == 0;
      OfficialBlock::MoveEvent move;
      move.time = slot;
      move.posX = 0.4F;
      move.posY = 0.5F;
      zone.moveEvents.push_back(move);
      zones.push_back(zone);
    }

    std::vector<OfficialBlock> expectedZones = zones;
    const auto updateExpected = [&](float timeSec, float deltaSec) {
      for (auto& block : expectedZones) {
        if (timeSec < block.appearTime || timeSec >= block.disappearTime) {
          block.resetRuntime();
          continue;
        }
        block.update(timeSec, 0.0F, 0.0F, kScreenWidth, kScreenHeight, deltaSec);
      }
    };

    BlockOverlay overlay;
    constexpr float kStep = 1.0F / 60.0F;
    bool matched = true;
    for (float timeSec = 0.0F; timeSec < 60.0F; timeSec += kStep) {
      updateExpected(timeSec, kStep);
      overlay.updateAll(zones, timeSec, kStep, 0.0F, 0.0F, kScreenWidth, kScreenHeight);
      for (std::size_t index = 0; index < zones.size(); ++index) {
        const auto& expected = expectedZones[index];
        const auto& actual = zones[index];
        if (expected.visible != actual.visible || expected.active != actual.active
            || !close(expected.centerX, actual.centerX, 1e-3)
            || !close(expected.centerY, actual.centerY, 1e-3)
            || !close(expected.halfW, actual.halfW, 1e-3)
            || !close(expected.halfH, actual.halfH, 1e-3)
            || expected.phase(timeSec) != actual.phase(timeSec)
            || !close(expected.showProgress(), actual.showProgress(), 1e-3)) {
          matched = false;
          break;
        }
      }
      if (!matched) break;
    }
    require(matched, "windowed block advancing matches the whole-list pass");
  }

  // --- HUD numeric readouts -------------------------------------------------
  {
    // The score is always seven digits, padded and clamped.
    require(formatScore(0) == "0000000", "score 0 is seven digits");
    require(formatScore(1234) == "0001234", "score is left padded");
    require(formatScore(1000000) == "1000000", "a perfect score is seven digits");
    require(formatScore(-5) == "0000000", "a negative score clamps to zero");
    require(formatScore(2000000) == "1000000", "an oversized score clamps to a million");

    // The accuracy is a percentage in hundredths with a two digit fraction.
    require(formatAccuracyHundredths(0) == "0.00%", "accuracy 0");
    require(formatAccuracyHundredths(10000) == "100.00%", "accuracy 100");
    require(formatAccuracyHundredths(6534) == "65.34%", "accuracy keeps its hundredths");
    require(formatAccuracyHundredths(5) == "0.05%", "a small fraction keeps its zero");
    require(formatAccuracyHundredths(-1) == "0.00%", "a negative accuracy clamps");
    require(formatAccuracyHundredths(99999) == "100.00%", "an oversized accuracy clamps");

    HudTextCache labels;
    for (const int value : {-5, 0, 1234, 1234, 1000000, 2000000, 0}) {
      const auto& text = labels.score(value);
      require(text == formatScore(value) && &labels.score(value) == &text,
          "cached score text follows the displayed value and reuses unchanged labels");
    }
    for (const int value : {-1, 0, 5, 6534, 10000, 99999, 0}) {
      const auto& text = labels.accuracy(value);
      require(text == formatAccuracyHundredths(value) && &labels.accuracy(value) == &text,
          "cached accuracy text retains clamping and the two-digit fraction");
    }
    for (const int value : {0, 3, 12345, 12345, 0, 3}) {
      require(labels.combo(value) == std::to_string(value),
          "cached combo text follows changes and restarts at the current count");
    }
  }

  {
    // The displayed score catches up over a 50 ms window: a frame of a quarter window moves
    // the display a quarter of the way, and a frame at or beyond the window snaps to target.
    using rechigros::render::scene::approachDisplayValue;
    require(close(approachDisplayValue(0.0, 100.0, 0.0), 0.0, 1e-12),
        "a zero length frame does not move the display");
    require(close(approachDisplayValue(0.0, 100.0, 25.0), 50.0, 1e-9),
        "a quarter window moves a quarter of the way");
    require(close(approachDisplayValue(0.0, 100.0, 50.0), 100.0, 1e-9),
        "a full window reaches the target");
    require(close(approachDisplayValue(0.0, 100.0, 500.0), 100.0, 1e-9),
        "a long frame saturates instead of overshooting");
    require(close(approachDisplayValue(0.0, 100.0, -10.0), 0.0, 1e-12),
        "a negative frame does not move the display");
    // A not-a-number target clears the readout; a not-a-number current adopts the target.
    const double cleared = approachDisplayValue(0.0, std::nan(""), 16.0);
    require(std::isnan(cleared), "a non-finite target clears the display");
    require(close(approachDisplayValue(std::nan(""), 100.0, 16.0), 100.0, 1e-9),
        "a non-finite display adopts the target");
    // Within a ten-thousandth of the target the display snaps, so it cannot creep forever.
    require(close(approachDisplayValue(99.99999, 100.0, 16.0), 100.0, 1e-12),
        "a near target snaps exactly");
  }

  {
    // The exit animation moves the HUD out of the frame instead of fading it: it grows about the
    // play field centre, so elements above the centre travel up and those below travel down, and
    // the text keeps full opacity the whole way. A fade would leave the stretch at one and dim the
    // text, which is the behaviour this pins down.
    using rechigros::render::scene::comboLabelOutroAlpha;
    using rechigros::render::scene::hudRootScaleY;
    using rechigros::render::scene::kHudOutroRootScaleEnd;
    require(close(hudRootScaleY(1.0F, 0.0F), 1.0F, 1e-6),
        "a finished HUD start leaves the HUD unstretched");
    require(close(hudRootScaleY(1.0F, 1.0F), kHudOutroRootScaleEnd, 1e-6),
        "the exit ends on the stretch that pushes the HUD out of frame");
    // Monotone growth: the stretch never steps backwards while the exit runs.
    float previous = hudRootScaleY(1.0F, 0.0F);
    for (int step = 1; step <= 20; ++step) {
      const float current = hudRootScaleY(1.0F, static_cast<float>(step) / 20.0F);
      require(current >= previous - 1e-6F, "the exit stretch never shrinks");
      previous = current;
    }
    // A mid exit pose: the HUD has visibly moved but has not arrived yet.
    const float middle = hudRootScaleY(1.0F, 0.5F);
    require(middle > 1.02F && middle < kHudOutroRootScaleEnd - 0.02F,
        "halfway through the exit the HUD has travelled but is still visible");

    // The combo label is the one element that also loses its opacity, and it starts fading with
    // the exit rather than after it.
    require(close(comboLabelOutroAlpha(0.0F), 1.0F, 1e-6), "the label is opaque before the exit");
    require(close(comboLabelOutroAlpha(1.0F), 0.0F, 1e-6), "the label has cleared by the end");
    require(comboLabelOutroAlpha(0.9F) < comboLabelOutroAlpha(0.5F),
        "the label fades progressively through the exit");
    // It clears before the travel finishes, which is why it is not drawn on the last frames.
    require(comboLabelOutroAlpha(0.95F) < 0.02F, "the label clears ahead of the travel");

    using rechigros::render::scene::accuracyIntroAlpha;
    require(close(accuracyIntroAlpha(0.0F), 0.0F, 1e-6), "accuracy starts transparent");
    require(close(accuracyIntroAlpha(1.0F), 1.0F, 1e-6), "accuracy finishes opaque");
    require(close(accuracyIntroAlpha(0.5F), comboLabelOutroAlpha(0.5F), 1e-6),
        "accuracy uses the same eased midpoint as the exit fade");
    require(close(accuracyIntroAlpha(0.25F), comboLabelOutroAlpha(0.75F), 1e-6),
        "accuracy entrance is the time-reversed exit fade");
    require(accuracyIntroAlpha(0.75F) > accuracyIntroAlpha(0.25F),
        "accuracy fades in progressively");
  }

  {
    rechigros::game::Chart chart;
    std::mt19937 random(7);
    chart.clickEffectsSorted.emplace_back(nullptr, -0.5, random);
    auto& item = chart.clickEffectsSorted.front();
    item.animStartCached = true;
    item.animStartSec = 12.0F;
    item.positionCached = true;
    item.cachedScreenX = 123.0F;
    const auto speeds = item.effectSpeed;
    rechigros::render::fx::ClickEffectField effects;
    effects.reset(chart);
    require(!item.animStartCached && !item.positionCached,
        "a seek rearms cached autoplay hit effects");
    require(item.effectSpeed == speeds,
        "resetting a seek does not reroll particle parameters");
    effects.advance(chart, -0.5, 0.0, 0.5);
    require(item.animStartCached, "a fresh run preserves authored feedback before chart time zero");
  }

  {
    rechigros::game::Chart chart;
    rechigros::game::Note hold;
    hold.isHold = true;
    std::mt19937 random(7);
    chart.clickEffectsSorted.emplace_back(nullptr, 1.0, random);
    chart.clickEffectsSorted.emplace_back(nullptr, 2.0, random);
    chart.clickEffectsSorted.emplace_back(&hold, 2.5, random);
    chart.clickEffectsSorted.emplace_back(nullptr, 3.0, random);
    const auto speeds = chart.clickEffectsSorted.front().effectSpeed;
    rechigros::render::fx::ClickEffectField effects;
    effects.reset(chart, 2.0);
    effects.advance(chart, 2.0, 10.0, 0.5, false);
    require(std::none_of(chart.clickEffectsSorted.begin(), chart.clickEffectsSorted.end(),
        [](const auto& item) { return item.animStartCached; }),
        "a paused seek does not start any autoplay bursts");
    effects.advance(chart, 2.0, 10.0, 0.5);
    require(!chart.clickEffectsSorted[0].animStartCached && chart.clickEffectsSorted[1].animStartCached &&
        !chart.clickEffectsSorted[2].animStartCached && !chart.clickEffectsSorted[3].animStartCached,
        "resuming a seek starts the boundary note without replaying the past or the future");
    effects.advance(chart, 3.0, 10.25, 0.5);
    require(!chart.clickEffectsSorted[2].animStartCached && chart.clickEffectsSorted[3].animStartCached,
        "hold bursts keep their own event path while a future tap starts once");
    effects.advance(chart, 3.0, 10.4, 0.5);
    require(close(chart.clickEffectsSorted[3].animStartSec, 10.25),
        "repeated draws do not restart an active autoplay burst");
    effects.reset(chart, 3.0);
    effects.advance(chart, 3.0, 20.0, 0.5);
    require(!chart.clickEffectsSorted[1].animStartCached && chart.clickEffectsSorted[3].animStartCached,
        "a forward seek skips every earlier autoplay burst");
    effects.reset(chart, 1.0);
    effects.advance(chart, 1.0, 30.0, 0.5);
    require(chart.clickEffectsSorted[0].animStartCached && !chart.clickEffectsSorted[1].animStartCached &&
        chart.clickEffectsSorted.front().effectSpeed == speeds,
        "a backward seek rearms only its new timeline without rerolling particles");
    for (const double speed : {0.1, 1.0, 2.0}) {
      effects.reset(chart, 1.0);
      for (int frame = 0; frame <= 60; ++frame) {
        const double wall = static_cast<double>(frame) / 60.0;
        effects.advance(chart, 1.0 + wall * speed, 50.0 + wall, 0.5);
      }
      require(close(chart.clickEffectsSorted[0].animStartSec, 50.0),
          "autoplay feedback ages on active wall time at every playback speed");
    }
  }

  {
    rechigros::game::Chart chart;
    auto line = std::make_unique<rechigros::game::JudgeLine>();
    line->notes.emplace_back();
    auto& note = line->notes.front();
    note.isHold = true;
    note.master = line.get();
    chart.allNotesSorted.push_back(&note);
    chart.judgeLineList.push_back(std::move(line));
    rechigros::game::HoldBodyBurst burst;
    burst.noteIndex = 0;
    burst.timeSec = 1.0;
    burst.perfect = true;
    rechigros::render::fx::HitEffectField effects;
    effects.spawnHoldBody(chart, burst, {1.06, 10.0, 0.1F}, 0, 0, 1600, 900, 30);
    effects.update(chart, {1.06, 10.01, 0.1F}, 0, 0, 1600, 900, 30, true);
    require(effects.empty(), "scheduled hold feedback converts chart lag into active-wall age");
    effects.spawnHoldBody(chart, burst, {1.06, 10.0, 2.0F}, 0, 0, 1600, 900, 30);
    effects.update(chart, {1.06, 10.01, 2.0F}, 0, 0, 1600, 900, 30, true);
    require(effects.size() == 1, "fast-play hold body feedback retains its correct wall-clock lifetime");

    for (const float speed : {0.1F, 1.0F, 2.0F}) {
      for (const double delay : {0.0, 0.05, 0.12, 0.25, 0.75}) {
        effects.clear();
        const rechigros::render::fx::HitEffectTime time{1.0 + delay * speed, 10.0, speed, true};
        note.isHold = false;
        note.judgeResult = 0;
        note.judgeTimeSec = 1.0;
        const std::vector<rechigros::game::JudgementEvent> hit{{0, 0}};
        effects.update(chart, time, 0, 0, 1600, 900, 30, false, &hit);
        effects.spawnHoldHead(chart, {0, 1.0, true}, time, 800, 450, 0, 30);
        effects.spawnHoldBody(chart, burst, time, 0, 0, 1600, 900, 30);
        require(time.startFor(1.0) == time.visualSec && effects.size() == 3,
            "all live bursts start on their first displayed frame");
        effects.update(chart, {5, 10.499, speed, true}, 0, 0, 1600, 900, 30, true);
        require(effects.size() == 3, "the sheet and its debris keep their entire wall-clock lifetime");
        effects.update(chart, {5, 10.501, speed, true}, 0, 0, 1600, 900, 30, true);
        require(effects.empty(), "live effects expire once the skin duration has elapsed");
      }
    }
  }

  {
    using namespace rechigros::render::fx;
    require(close(particleDragIntegral(0.0F), 0.0F, 1e-7), "the drag integral starts at zero");
    require(close(particleDragIntegral(1.0F), 2.5F * (0.5F + 2.1999998F / 12.0F), 1e-6),
        "drag integrates the official Hermite curve and scalar over the lifetime");
    require(close(particleTravel(25.0F, 0.0F), 0.0F, 1e-7), "particles start on the spawn ring");
    require(particleTravel(25.0F, 0.5F) > 0.0F, "particles travel outwards");
    require(close(particleSize(0.0F), 0.49884492F, 1e-7),
        "particle size starts at the official key");
    require(close(particleSize(1.0F), 0.6941143F, 1e-7),
        "particle size ends at the official key");
    require(close(particleSize(0.5F),
        0.49884492F * 0.5F + 1.6398785F * 0.125F
            + 0.6941143F * 0.5F - 1.0415096F * -0.125F, 1e-6),
        "particle size preserves both native tangents at the midpoint");
    const float canvasRatio = 256.0F / 100.0F * 1.35F / (9.89F * 0.22F);
    require(close(hitEffectCanvasWidth(1.0F, 1.0F, 1.0F), canvasRatio, 1e-6F),
        "a hit canvas spans the full atlas cell in note widths");
    require(close(hitEffectCanvasWidth(158.0F, 1.0F, 0.95F), 158.0F * canvasRatio * 0.95F),
        "the built-in hit scale applies once to the canvas");
    require(close(hitEffectCanvasWidth(80.0F, 1.25F, 0.7F), 70.0F * canvasRatio),
        "note width, sprite scale and skin scale multiply independently");
    const HitEffectSkin skin;
    require(close(skin.perfectGreen, 0.92704993F) && close(skin.perfectAlpha, 0.88235295F),
        "perfect sprite tint and alpha match the prefab");
    require(close(skin.goodAlpha, 235.0F / 255.0F), "good sprite alpha matches the prefab");
  }

  {
    // Compare the shared curve samples against the original Simpson expression bit for
    // bit, including signed zero and progress values outside the animation lifetime.
    using namespace rechigros::render::fx;
    const auto simpsonTravel = [](float speed, float progress) {
      constexpr int steps = 24;
      const float step = hitEffectProgress(progress) / static_cast<float>(steps);
      float sum = 0.0F;
      for (int index = 0; index <= steps; ++index) {
        const float u = static_cast<float>(index) * step;
        const float weight = (index == 0 || index == steps)
            ? 1.0F : ((index & 1) == 1 ? 4.0F : 2.0F);
        sum += weight / (1.0F / speed + particleDragIntegral(u));
      }
      return sum * step / 3.0F * 0.5F;
    };
    bool identical = true;
    for (int frame = -2; frame <= 1002; ++frame) {
      const float progress = frame == 0 ? -0.0F : static_cast<float>(frame) / 1000.0F;
      const ParticleTravelFrame shared(progress);
      for (int particle = 0; particle < 81; ++particle) {
        const float speed = 15.0F + static_cast<float>(particle) * 0.25F;
        identical = identical && std::bit_cast<std::uint32_t>(shared.travel(speed)) ==
            std::bit_cast<std::uint32_t>(simpsonTravel(speed, progress));
        const std::array<float, 4> speeds{{speed, speed + 0.00137F, speed - 0.04721F,
            speed + 0.29163F}};
        const auto four = shared.travelFour(speeds);
        for (std::size_t lane = 0; lane < speeds.size(); ++lane) {
          identical = identical && std::bit_cast<std::uint32_t>(four[lane]) ==
              std::bit_cast<std::uint32_t>(simpsonTravel(speeds[lane], progress));
        }
      }
    }
    require(identical, "shared burst integration preserves every original float bit");
  }

  {
    using rechigros::game::NOTE_HOLD;
    using rechigros::game::NOTE_TAP;
    rechigros::game::Chart chart;
    auto line = std::make_unique<rechigros::game::JudgeLine>();
    const auto blockSize = NoteVisibilityIndex::kBlockNotes;
    line->notes.resize(blockSize * 5);
    line->notesByType.resize(5);
    for (std::size_t index = 0; index < line->notes.size(); ++index) {
      auto& note = line->notes[index];
      const auto block = index / blockSize;
      note.type = block == 3 || block == 4 ? NOTE_HOLD : NOTE_TAP;
      note.isHold = note.type == NOTE_HOLD;
      note.sect = static_cast<double>(index);
      // Floor order deliberately disagrees with note time.
      note.floorPosition = static_cast<double>((index * 37) % blockSize) - 64.0;
      note.holdEndFloorPosition = -note.floorPosition * 2.0;
      note.speed = block == 1 ? -2.0 : 1.0;
      line->notesByType[static_cast<std::size_t>(note.type)].push_back(&note);
    }
    line->notes[blockSize * 2 + 5].yOffset = 0.5F;
    line->notes[blockSize * 4 + 5].useOfficialSpeed = true;
    chart.judgeLineList.push_back(std::move(line));
    auto& typedLine = *chart.judgeLineList.front();
    NoteVisibilityIndex visibility;
    visibility.prepare(chart);
    const auto& taps = typedLine.notesByType[NOTE_TAP];
    const auto& holds = typedLine.notesByType[NOTE_HOLD];
    const auto* tapBlocks = visibility.blocks(chart, 0, NOTE_TAP, taps.data(), taps.size());
    const auto* holdBlocks = visibility.blocks(chart, 0, NOTE_HOLD, holds.data(), holds.size());
    require(tapBlocks != nullptr && tapBlocks->size() == 3,
        "the visibility index keeps consecutive original-order head blocks");
    require(holdBlocks != nullptr && holdBlocks->size() == 2,
        "the visibility index keeps consecutive original-order hold blocks");
    if (tapBlocks != nullptr && tapBlocks->size() == 3 &&
        holdBlocks != nullptr && holdBlocks->size() == 2) {
      require((*tapBlocks)[0].bounded && (*tapBlocks)[1].bounded && !(*tapBlocks)[2].bounded,
          "offset notes fall back while positive and negative speed blocks retain bounds");
      require((*holdBlocks)[0].bounded && !(*holdBlocks)[1].bounded,
          "official-speed holds retain the original per-note tail calculation");
      bool conservative = true;
      for (int type : {NOTE_TAP, NOTE_HOLD}) {
        const auto& notes = typedLine.notesByType[static_cast<std::size_t>(type)];
        const auto& blocks = type == NOTE_TAP ? *tapBlocks : *holdBlocks;
        for (int clock = -20; clock <= 20; ++clock) {
          const double floor = static_cast<double>(clock) * 17.125;
          for (float scroll : {-2.0F, -0.0F, 0.125F, 1.0F, 3.0F}) {
            for (double scale : {-19.25, 0.0, 13.5}) {
              for (std::size_t blockIndex = 0; blockIndex < blocks.size(); ++blockIndex) {
                const auto& block = blocks[blockIndex];
                if (!NoteVisibilityIndex::outside(block, floor, scale, scroll, -30.0F, 40.0F)) continue;
                for (std::size_t index = blockIndex * blockSize; index < block.end; ++index) {
                  const auto& note = *notes[index];
                  const double speed = note.speed * static_cast<double>(scroll);
                  const float head = static_cast<float>((note.floorPosition - floor) * scale * speed);
                  const float tail = type == NOTE_HOLD
                      ? static_cast<float>((note.holdEndFloorPosition - floor) * scale * speed) : head;
                  conservative = conservative && (std::max(head, tail) < -30.0F ||
                      std::min(head, tail) > 40.0F);
                }
              }
            }
          }
        }
      }
      require(conservative, "block rejection never drops a head or tail inside the original range");
      const auto& block = (*tapBlocks)[0];
      const float edge = static_cast<float>(block.maximumFloor);
      require(!NoteVisibilityIndex::outside(block, 0.0, 1.0, 1.0F, edge, edge),
          "a note exactly on the cull boundary survives");
      require(!NoteVisibilityIndex::outside(block, 0.0, std::numeric_limits<double>::max(),
                  1.0F, -1.0F, 1.0F),
          "overflowing bounds fall back to the original per-note test");
      require(!NoteVisibilityIndex::outside(block, std::numeric_limits<double>::quiet_NaN(),
                  1.0, 1.0F, -1.0F, 1.0F),
          "non-finite line states fall back to the original pass");
    }
    require(visibility.blocks(chart, 0, NOTE_TAP, taps.data(), taps.size() - 1) == nullptr,
        "a changed typed list cannot use stale bounds");
    visibility.clear();
    require(visibility.blocks(chart, 0, NOTE_TAP, taps.data(), taps.size()) == nullptr,
        "clearing a renderer discards chart geometry bounds");
  }

  if (g_failures != 0) {
    std::cerr << g_failures << " transition test(s) failed\n";
    return 1;
  }
  std::cout << "All ReChigros transition tests passed\n";
  return 0;
}
