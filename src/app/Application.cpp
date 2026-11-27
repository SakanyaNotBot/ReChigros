#include "Application.hpp"

#include "rechigros/app/AppContext.hpp"
#include "rechigros/app/CaptureHarness.hpp"
#include "ImportDialogs.hpp"
#include "rechigros/app/ScreenCommon.hpp"
#include "rechigros/app/Screens.hpp"
#include "rechigros/app/TriGridBackdrop.hpp"
#include "rechigros/app/UiLayout.hpp"
#include "rechigros/app/UiStyle.hpp"
#include "rechigros/app/UiText.hpp"
#include "rechigros/audio/AudioEngine.hpp"
#include "rechigros/game/OfficialLevelEffects.hpp"
#include "rechigros/platform/AssetManager.hpp"
#include "rechigros/platform/FileDialog.hpp"
#include "rechigros/platform/FileSystem.hpp"
#include "rechigros/render/GameRenderer.hpp"
#include "rechigros/render/gl/Gl.hpp"
#include "rechigros/render/gl/GlDebug.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <backends/imgui_impl_opengl3.h>
#include <backends/imgui_impl_sdl3.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <system_error>
#include <unordered_set>
#include <vector>

#include <stb_image.h>
#include <stb_image_write.h>

namespace rechigros::app {
namespace {

// A drop or picker answer waits for this many rendered frames before its import starts, so
// the platform window has settled and the import does not run during the launch transition.
constexpr int kDropStableFrames = 45;

std::filesystem::path pathFromUtf8(const char* value) {
  if (value == nullptr || *value == '\0') return {};
  std::u8string utf8;
  while (*value) utf8.push_back(static_cast<char8_t>(static_cast<unsigned char>(*value++)));
  return std::filesystem::path(utf8);
}

#ifdef RECHIGROS_GLES
// GLES has no core timer query: the elapsed-time query is an extension whose entry points
// have to be resolved at run time. The desktop path uses the core GL 3.3 query directly.
#ifndef GL_TIME_ELAPSED_EXT
#define GL_TIME_ELAPSED_EXT 0x88BF
#endif
#ifndef GL_GPU_DISJOINT_EXT
#define GL_GPU_DISJOINT_EXT 0x8FBB
#endif
struct GpuTimerApi {
  void (*genQueries)(int, unsigned int*){};
  void (*deleteQueries)(int, const unsigned int*){};
  void (*beginQuery)(unsigned int, unsigned int){};
  void (*endQuery)(unsigned int){};
  void (*getQueryObjectuiv)(unsigned int, unsigned int, unsigned int*){};
  void (*getQueryObjectui64v)(unsigned int, unsigned int, unsigned long long*){};
  bool available{};
};

GpuTimerApi& gpuTimerApi() {
  static GpuTimerApi api;
  return api;
}
#endif

} // namespace

#if (defined(__APPLE__) && TARGET_OS_IPHONE) || defined(__OHOS__)
// Defined below; registered as an SDL event watcher during initialization. Both platforms
// deliver the app-level lifecycle events to watchers only, never to the polled queue.
static bool SDLCALL mobileLifecycleWatch(void* userdata, SDL_Event* event);
#endif

Application::Application(int argc, char** argv) {
  for (int index = 1; index < argc; ++index) {
    const std::string argument = argv[index] != nullptr ? argv[index] : "";
    if (argument == "--frames") {
      if (index + 1 < argc && argv[index + 1] != nullptr) {
        frameLimit_ = std::max(0, std::atoi(argv[++index]));
        batchMode_ = frameLimit_ > 0;
      }
    } else if (argument == "--expect-result") {
      expectResult_ = true;
    } else if (argument == "--expect-pause") {
      expectPause_ = true;
    } else if (argument == "--practice") {
      practiceOverride_ = true;
    } else if (argument == "--challenge") {
      challengeOverride_ = true;
    } else if (argument == "--mirror") {
      mirrorOverride_ = true;
    } else if (argument == "--autoplay") {
      autoplayOverride_ = true;
    } else if (argument == "--mistime") {
      if (index + 1 < argc && argv[index + 1] != nullptr) {
        batchMistimeMs_ = std::atof(argv[++index]);
      }
    } else if (argument == "--practice-perfect") {
      if (index + 1 < argc && argv[index + 1] != nullptr) {
        practicePerfectMs_ = std::atof(argv[++index]);
      }
    } else if (argument == "--practice-good") {
      if (index + 1 < argc && argv[index + 1] != nullptr) {
        practiceGoodMs_ = std::atof(argv[++index]);
      }
    } else if (argument == "--practice-seek") {
      if (index + 1 < argc && argv[index + 1] != nullptr) {
        practiceSeekSec_ = std::atof(argv[++index]);
        practiceOverride_ = true;
      }
    } else if (argument == "--replay-playback") {
      if (index + 1 < argc && argv[index + 1] != nullptr) {
        replayPlaybackPath_ = pathFromUtf8(argv[++index]);
      }
    } else if (argument == "--record-replay") {
      if (index + 1 < argc && argv[index + 1] != nullptr) {
        recordReplayPath_ = pathFromUtf8(argv[++index]);
      }
    } else if (argument == "--capture-frame") {
      if (index + 1 < argc && argv[index + 1] != nullptr) {
        capturePath_ = pathFromUtf8(argv[++index]);
      }
    } else if (argument == "--capture-time") {
      if (index + 1 < argc && argv[index + 1] != nullptr) {
        captureTimeSec_ = std::atof(argv[++index]);
      }
    } else if (argument == "--capture-at-frame") {
      // A capture usually waits for the opening animation to finish; this pins the exact
      // frame, which is what a screen comparison of a late gameplay state needs.
      if (index + 1 < argc && argv[index + 1] != nullptr) {
        captureAtFrame_ = std::max(0, std::atoi(argv[++index]));
      }
    } else if (argument == "--frame-stats") {
      // Records the wall interval and the pre-swap time of every frame, which separates a
      // slow renderer from a stalled presentation path.
      if (index + 1 < argc && argv[index + 1] != nullptr) {
        frameStatsPath_ = pathFromUtf8(argv[++index]);
      }
    } else if (argument == "--aspect") {
      // Overrides the stage aspect ratio a capture screen shows; a narrow value reproduces
      // the letterboxed play field with its blurred side columns.
      if (index + 1 < argc && argv[index + 1] != nullptr) {
        aspectRatioOverride_ = static_cast<float>(std::atof(argv[++index]));
      }
    } else if (argument == "--data-root") {
      if (index + 1 < argc && argv[index + 1] != nullptr) {
        dataRootOverride_ = pathFromUtf8(argv[++index]);
      }
    } else if (argument == "--swap-interval") {
      // Present pacing experiment: 0 disables vsync, 1 keeps the normal pacing, -1 selects
      // adaptive vsync where the platform supports it.
      if (index + 1 < argc && argv[index + 1] != nullptr) {
        swapInterval_ = std::atoi(argv[++index]);
      }
    } else if (argument == "--no-imgui-skip") {
      imguiSkipIdle_ = false;
    } else if (argument == "--imgui-skip") {
      imguiSkipIdle_ = true;
    } else if (argument == "--screen") {
      if (index + 1 < argc && argv[index + 1] != nullptr) {
        screenSetup_ = argv[++index];
      }
    } else if (argument == "--record") {
      // Records the chart argument to this path and exits, so a recording can be produced without
      // driving the interface. The same code path the button uses runs; only the trigger differs.
      if (index + 1 < argc && argv[index + 1] != nullptr) {
        recordOutputPath_ = pathFromUtf8(argv[++index]);
      }
    } else if (argument == "--fixed-delta") {
      fixedDelta_ = true;
    } else if (argument == "--gl-debug") {
      glDebug_ = true;
    } else if (argument == "--window") {
      if (index + 1 < argc && argv[index + 1] != nullptr) {
        int width = 0;
        int height = 0;
        if (std::sscanf(argv[++index], "%dx%d", &width, &height) == 2 && width >= 160
            && height >= 90) {
          windowWidthOverride_ = width;
          windowHeightOverride_ = height;
        }
      }
    } else if (!argument.empty() && argument[0] != '-' && initialPath_.empty()) {
      initialPath_ = pathFromUtf8(argument.c_str());
    }
  }
}

Application::~Application() {
  shutdown();
}

namespace {
// Wall-clock marker for the launch path. Android shows the window before the first frame
// is drawn, so every millisecond spent between creating the window and presenting frame
// one is a black screen the player sees.
std::uint64_t launchMark() { return SDL_GetPerformanceCounter(); }

// Total milliseconds the printed launch stages account for, so the tail of the launch path
// cannot hide in the gap between the stages and the reported total.
double launchAccountedMs = 0.0;

void reportLaunchStage(const char* stage, std::uint64_t from, std::uint64_t frequency) {
  if (frequency == 0) return;
  const std::uint64_t now = SDL_GetPerformanceCounter();
  const double elapsedMs =
      static_cast<double>(now - from) * 1000.0 / static_cast<double>(frequency);
  std::printf("launch: %-22s %7.1f ms\n", stage, elapsedMs);
  // A packaged build has no console, and the launch stages are the only way to attribute the time
  // between the window appearing and the first frame, so they also go to the platform log.
  SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "launch: %s %.1f ms", stage, elapsedMs);
  if (std::string_view(stage) != "total to first frame") launchAccountedMs += elapsedMs;
}
} // namespace

void Application::publishScreenFramebuffer() noexcept {
  unsigned int framebuffer = 0;
#if defined(RECHIGROS_GLES) && defined(__APPLE__)
  // On iOS the UIKit OpenGL view renders into a framebuffer object it creates; the
  // renderbuffer the layer presents is attached to that object, not to zero.
  if (window_ != nullptr) {
    const Sint64 reported = SDL_GetNumberProperty(SDL_GetWindowProperties(window_),
        SDL_PROP_WINDOW_UIKIT_OPENGL_FRAMEBUFFER_NUMBER, 0);
    if (reported > 0) framebuffer = static_cast<unsigned int>(reported);
  }
#endif
  render::gl::setScreenFramebuffer(framebuffer);
}

bool Application::initialize() {
  const std::uint64_t launchFrequency = SDL_GetPerformanceFrequency();
  const std::uint64_t launchStart = launchMark();
  if (!replayPlaybackPath_.empty() && initialPath_.empty()) {
    std::cerr << "--replay-playback needs a chart path argument\n";
    return false;
  }
#if defined(__APPLE__) && TARGET_OS_IPHONE
  // The play field is a wide stage and every screen is laid out for it, so the interface
  // must not follow the device into portrait. SDL derives the view controller's supported
  // orientations from this hint; the bundle declares the same two, and the intersection is
  // what the system enforces.
  SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
  // The interface pointer is fed straight from the finger events (feedTouchToImGui). SDL's own
  // touch-to-mouse synthesis is turned off so the two cannot double-feed ImGui: that synthetic
  // path depends on a process-wide finger latch and the mouse focus, and a tap whose release it
  // misses leaves every immediate-mode button dead while gameplay keeps working.
  SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
#endif
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) {
    std::cerr << "SDL_Init: " << SDL_GetError() << '\n';
    return false;
  }
#if (defined(__APPLE__) && TARGET_OS_IPHONE) || defined(__OHOS__)
  // The app-level lifecycle events reach watchers only, never the polled queue, so this is what
  // runs suspend/resume and the graphics recovery on the packaged platforms.
  SDL_AddEventWatch(mobileLifecycleWatch, this);
#endif
  reportLaunchStage("SDL_Init", launchStart, launchFrequency);
  std::uint64_t launchStage = launchMark();
  // The menu backdrop's artwork is decoded on a worker from here on, so the first frame
  // only uploads it and the interface never appears without its real background.
  {
    const char* disableBackdrop = std::getenv("RECHIGROS_DISABLE_BACKDROP");
    if (disableBackdrop == nullptr || *disableBackdrop == '\0') {
      backdrop_ = std::make_unique<TriGridBackdrop>();
      backdrop_->beginPrepare(platform::assetRoot());
    } else {
      std::cerr << "GPU backdrop disabled by environment; using the fallback background\n";
    }
  }
  // The diagnostic switch has to be on before the first draw so the first failing pass
  // is the one reported, rather than one inherited from an earlier frame.
  render::gl::setErrorLoggingEnabled(glDebug_);
#ifdef RECHIGROS_GLES
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
#else
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
#endif
  SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
  SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
  SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);

  SDL_WindowFlags windowFlags = SDL_WINDOW_OPENGL | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#if defined(__ANDROID__)
  // Android locks the orientation in the manifest; the flag only matches the window the
  // initial release created.
  windowFlags |= SDL_WINDOW_RESIZABLE | SDL_WINDOW_FULLSCREEN;
#elif (defined(__APPLE__) && TARGET_OS_IPHONE) || defined(__OHOS__)
  // A packaged build owns the whole screen and the platform decides the size; a resizable
  // window would let the interface follow a device rotation that the package forbids.
  windowFlags |= SDL_WINDOW_FULLSCREEN;
#else
  windowFlags |= SDL_WINDOW_RESIZABLE;
  // Automated runs exercise the real GL context and event loop without putting a
  // window on the user's desktop.
  if (batchMode_) windowFlags |= SDL_WINDOW_HIDDEN;
#endif
  window_ = SDL_CreateWindow("ReChigros", windowWidthOverride_, windowHeightOverride_, windowFlags);
  if (window_ == nullptr) {
    std::cerr << "SDL_CreateWindow: " << SDL_GetError() << '\n';
    return false;
  }

  // Window icon, decoded straight from the application assets.
  {
    const auto iconPath = platform::assetRoot() / "app" / "icon.png";
    int width = 0;
    int height = 0;
    int channels = 0;
    auto* pixels = stbi_load(iconPath.string().c_str(), &width, &height, &channels, 4);
    if (pixels != nullptr) {
      if (auto* icon = SDL_CreateSurfaceFrom(width, height, SDL_PIXELFORMAT_RGBA32, pixels,
              width * 4)) {
        SDL_SetWindowIcon(window_, icon);
        SDL_DestroySurface(icon);
      }
      stbi_image_free(pixels);
    }
  }

  context_ = SDL_GL_CreateContext(window_);
  if (context_ == nullptr) {
    std::cerr << "SDL_GL_CreateContext: " << SDL_GetError() << '\n';
    return false;
  }
  publishScreenFramebuffer();
#ifndef RECHIGROS_GLES
  if (gladLoadGLLoader(reinterpret_cast<GLADloadproc>(SDL_GL_GetProcAddress)) == 0) {
    std::cerr << "Failed to load OpenGL entry points\n";
    return false;
  }
#endif
  // Reported for a device bring-up run: the driver and language strings decide which
  // shading features can be relied on.
  render::gl::logContextInfo();
  SDL_GL_SetSwapInterval(swapInterval_);
  {
    int appliedInterval = swapInterval_;
    SDL_GL_GetSwapInterval(&appliedInterval);
    appliedSwapInterval_ = appliedInterval;
  }
  std::cout << "present: swap interval requested=" << swapInterval_
            << " applied=" << appliedSwapInterval_ << '\n';
  initGpuTimer();

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.LogFilename = nullptr;
  ui::applyTheme();

  // The display scale has to be known before the font atlas is built: a glyph atlas
  // rasterised at a single small size and then magnified by the interface scale is the main
  // source of blurry text. Rasterising at the display density keeps the glyphs crisp at
  // every scale the layout uses.
  displayDpi_ = 380.0F;
  {
    // The play field scales some geometry by the display density, and the density is only
    // meaningful when it is a positive finite number. Each source is tried in turn so a
    // platform report of zero or a not-a-number cannot reach the renderer: the window
    // content scale first, then the drawable pixel ratio, then the reference density.
    const float scale = SDL_GetWindowDisplayScale(window_);
    if (std::isfinite(scale) && scale > 0.0F) {
      displayDpi_ = 96.0F * scale;
    } else {
      int windowWidth = 0;
      int windowHeight = 0;
      int pixelWidth = 0;
      int pixelHeight = 0;
      SDL_GetWindowSize(window_, &windowWidth, &windowHeight);
      SDL_GetWindowSizeInPixels(window_, &pixelWidth, &pixelHeight);
      if (windowWidth > 0 && windowHeight > 0 && pixelWidth > 0) {
        const float ratio = static_cast<float>(pixelWidth) / static_cast<float>(windowWidth);
        if (std::isfinite(ratio) && ratio > 0.0F) displayDpi_ = 96.0F * ratio;
      }
    }
    if (!std::isfinite(displayDpi_) || displayDpi_ <= 0.0F) displayDpi_ = 380.0F;
  }
  // Density is driven by the interface scale, not the raw display DPI: the layout grows
  // its text by the interface scale, and a glyph atlas built at the base size is then
  // magnified by that factor. Rasterising at the same factor removes the magnification.
  // Horizontal oversampling is dropped to 1 so the larger atlas keeps roughly the same
  // size as before.
  int windowWidth = 0;
  int windowHeight = 0;
  SDL_GetWindowSize(window_, &windowWidth, &windowHeight);
  const float interfaceScale = std::clamp(
      std::min(static_cast<float>(std::max(1, windowWidth)) / 731.0F,
          static_cast<float>(std::max(1, windowHeight)) / 415.0F),
      1.0F, 2.0F);
  // Interface labels are drawn through the glyph cache below, which rasterises at the final
  // pixel size. The ImGui atlas serves the immediate-mode widgets (text fields, tooltips); its
  // rasterizer density follows the drawable/window ratio so a high-density backbuffer is not
  // presented with a 1x glyph texture. The floor of 1.75 preserves the previous reference
  // density on ordinary displays.
  int fontPixelWidth = 0;
  int fontPixelHeight = 0;
  SDL_GetWindowSizeInPixels(window_, &fontPixelWidth, &fontPixelHeight);
  const float framebufferDensity = (windowWidth > 0 && windowHeight > 0)
      ? std::min(static_cast<float>(fontPixelWidth) / static_cast<float>(windowWidth),
            static_cast<float>(fontPixelHeight) / static_cast<float>(windowHeight))
      : 1.0F;
  const float fontDensity = std::max(1.75F,
      std::isfinite(framebufferDensity) ? framebufferDensity : 1.0F);
  {
    // A packaged build keeps its assets inside the package rather than on disk, so the
    // font is materialised to a readable path first.
    const auto fontPath =
        platform::AssetManager::materialize(platform::assetRoot(), "res/font.ttf");
    ImFont* font = nullptr;
    if (!fontPath.empty() && platform::fileExists(fontPath)) {
      ImFontConfig config;
      // Rasterise denser without changing the reported metrics, so the layout keeps its
      // design sizes while the glyph texture carries more detail.
      config.RasterizerDensity = fontDensity;
      config.OversampleH = 1;
      config.OversampleV = 1;
      config.PixelSnapH = false;
      // The common range covers most of the interface but leaves a few characters out. The
      // extras below are the ones the screens actually use, so they are appended rather than
      // switching to the full range, which would multiply the atlas size. A glyph range list
      // is a run of (first, last) pairs ended by a lone zero in the first slot.
      //
      // The list must outlive the atlas build: the loader keeps the pointer rather than
      // copying the values, so it is held statically.
      static std::vector<ImWchar> ranges;
      ranges.clear();
      static const ImWchar kExtraGlyphs[] = {0x8F74, 0x8F74, 0x9891, 0x9891, 0};
      const ImWchar* common = io.Fonts->GetGlyphRangesChineseSimplifiedCommon();
      for (std::size_t index = 0; common[index] != 0; index += 2) {
        ranges.push_back(common[index]);
        ranges.push_back(common[index + 1]);
      }
      for (std::size_t index = 0; kExtraGlyphs[index] != 0; index += 2) {
        ranges.push_back(kExtraGlyphs[index]);
        ranges.push_back(kExtraGlyphs[index + 1]);
      }
      ranges.push_back(0);
      font = io.Fonts->AddFontFromFileTTF(fontPath.string().c_str(), 20.0F, &config,
          ranges.data());
      const auto symbolPath = ui::findSymbolFontPath();
      if (font != nullptr && !symbolPath.empty()) {
        // The bundled text font omits pictograms and many symbol ranges. Merge the system
        // symbol face so labels containing them do not fall back to the missing-glyph box.
        static const ImWchar kSymbolRanges[] = {
            0x2190, 0x21FF, 0x2300, 0x23FF, 0x2460, 0x27BF, 0x2B00, 0x2BFF, 0};
        ImFontConfig symbol;
        symbol.MergeMode = true;
        symbol.RasterizerDensity = fontDensity;
        symbol.OversampleH = 1;
        symbol.OversampleV = 1;
        symbol.PixelSnapH = false;
        (void)io.Fonts->AddFontFromFileTTF(symbolPath.string().c_str(), 20.0F, &symbol,
            kSymbolRanges);
      }
    }
    if (font == nullptr) io.Fonts->AddFontDefault();
  }
  if (batchMode_) {
    // Reported once so a blurry-text report can be traced to the atlas resolution.
    unsigned char* atlasPixels = nullptr;
    int atlasWidth = 0;
    int atlasHeight = 0;
    io.Fonts->GetTexDataAsRGBA32(&atlasPixels, &atlasWidth, &atlasHeight);
    std::cout << "font: dpi=" << displayDpi_ << " density=" << fontDensity
              << " atlas=" << atlasWidth << "x" << atlasHeight << '\n';
  }
  if (!ImGui_ImplSDL3_InitForOpenGL(window_, context_)) {
    std::cerr << "ImGui SDL3 backend initialization failed\n";
    return false;
  }
#ifdef RECHIGROS_GLES
  ImGui_ImplOpenGL3_Init("#version 300 es");
#else
  ImGui_ImplOpenGL3_Init("#version 330 core");
#endif
  imguiReady_ = true;
  // Build the interface font atlas before the first frame. Leaving it for the frame after the
  // first swap made that first frame lay its text out with the ImGui fallback and then jump to
  // the real metrics, which is the "preparing" frame visible on a cold start.
  ui::fontCache().initialize(platform::assetRoot());

  reportLaunchStage("GL context + ImGui", launchStage, launchFrequency);
  launchStage = launchMark();
  const auto assetRoot = platform::assetRoot();
  // A packaged platform keeps its assets inside the application package, so the level-effect
  // table has to be read through the platform's asset access rather than a file stream. This
  // is installed before anything can load a chart.
  game::OfficialLevelEffects::setAssetReader(
      [](const std::filesystem::path& root, std::string_view relative) {
        return platform::AssetManager::readBinary(root, relative);
      });
  audio_ = std::make_unique<audio::AudioEngine>();

  app_ = std::make_unique<AppContext>(
      dataRootOverride_.empty() ? platform::userDataRoot() / "app" : dataRootOverride_);
  app_->audio = audio_.get();
  // The gameplay renderer is created on demand: the home screen does not need its shaders or
  // note textures, so launch no longer pays for them before the first frame.
  app_->renderer = nullptr;
  app_->displayDpi = displayDpi_;
  app_->settingsDirty = false;
  // An explicit record path asks for a replay regardless of the stored preference.
  app_->recordRequested = !recordReplayPath_.empty();
  // A verification run can pin the play mode regardless of the stored settings.
  app_->playOverrides.practice = practiceOverride_;
  app_->playOverrides.challenge = challengeOverride_;
  app_->playOverrides.mirrorX = mirrorOverride_;
  app_->playOverrides.autoplay = autoplayOverride_;
  app_->captureGameplayRequested = !capturePath_.empty();
  app_->ensureRenderer = [this]() { ensureRenderer(); };
  app_->advanceRenderer = [this]() { return advanceRenderer(); };
  // The home screen's own artwork decodes on the cache worker from here on. Requesting it
  // during launch means the first frame already draws it instead of a placeholder.
  app_->textures.prefetch(platform::assetRoot() / "res/meow.png", 320);
  app_->textures.prefetch(platform::assetRoot() / "res/github.png", 128);
  // Every interface icon is requested during launch as well. The shared cache decodes them on
  // its worker and uploads a couple per frame, so a screen opened for the first time already
  // has its button artwork instead of showing the placeholder for a frame or two. The sizes
  // match the ones the screens ask for, because the cache keys include the target size.
  {
    const char* const kIconAssets[] = {"res/start.png", "res/settings.png", "res/render.png",
        "res/detail.png", "res/exit.png", "res/restart.png", "res/continue.png", "res/edit.png",
        "res/import.png", "res/delete.png", "res/all.png", "res/cancel.png", "res/refresh.png",
        "res/next.png", "res/last.png", "res/return.png"};
    for (const char* asset : kIconAssets) {
      app_->textures.prefetch(platform::assetRoot() / asset, 128);
      app_->textures.prefetch(platform::assetRoot() / asset, 96);
    }
    app_->textures.prefetch(platform::assetRoot() / "res/checked.png", 64);
    app_->textures.prefetch(platform::assetRoot() / "res/click.png", 512);
    // res/hit_fx.png is a 4095x4914 effect sheet. Uploading it at launch costs a large texture
    // allocation for an image only the calibration screen and gameplay use; those paths request
    // it when they open, where a few extra frames of decode are expected.
    for (const char* grade : {"F", "C", "B", "A", "S", "V", "FC", "AP"}) {
      app_->textures.prefetch(platform::assetRoot() / "grades" / (std::string(grade) + ".png"),
          128);
    }
  }
  updateAudioFromSettings();
  // Scanning the pack directory reads and parses every pack's metadata. Doing it here rather
  // than on demand keeps it off the first frame that shows a screen needing the library,
  // which is otherwise the single most expensive frame in the session.
  // The pack list is not needed by the first screen, and building it reads and parses every
  // installed package. Warming it on a worker thread keeps that cost off the launch path;
  // any screen that does need the list joins the warm-up through records().
  app_->library.warmUpAsync();
  // Decode the effect bank for the selected skin on a worker. The loading screen waits for
  // this prefetch (and starts one for a newly selected skin), so the first run installs the
  // finished set instead of decoding on the frame that enters gameplay.
  audio_->beginSoundEffectPrefetch(assetRoot, installedSkinDirectory(*app_));
  reportLaunchStage("app context + library warm-up", launchStage, launchFrequency);
  launchStage = launchMark();

  // A capture run can open a specific screen with representative state, so a single
  // screen can be inspected and compared without walking the interface by hand.
  if (!screenSetup_.empty()) {
    setupCaptureScreen(*app_, screenSetup_, aspectRatioOverride_);
    reportLaunchStage("capture screen setup", launchStage, launchFrequency);
    launchStage = launchMark();
  }

  SDL_SetEventEnabled(SDL_EVENT_DROP_FILE, true);
  SDL_SetEventEnabled(SDL_EVENT_DROP_TEXT, true);
  syncWindowMetrics();

  if (!initialPath_.empty()) {
    if (!replayPlaybackPath_.empty()) {
      startAdhocReplay(*app_, initialPath_, replayPlaybackPath_);
    } else {
      handleIncomingPath(*app_, initialPath_);
    }
    reportLaunchStage("chart load", launchStage, launchFrequency);
    launchStage = launchMark();
  }
  if (!recordOutputPath_.empty()) {
    // The path and the name come from the command line, so the encode can be set up here; the
    // frames are produced in the run loop. Encoding the whole video inside initialization leaves
    // the process unable to answer the window manager for minutes, which the system reports as a
    // hung window, and prints nothing until it is over.
    if (!beginCommandLineRecording(*app_)) recordOutputPath_.clear();
  }
  // The backdrop artwork decodes on a worker from SDL_Init onward; finish its GPU half before
  // the first frame. Doing it here means the first presented frame already carries the real
  // grid instead of switching over a frame or two later, and the first scan never pauses on a
  // shader compile or texture upload that lands in the middle of the animation.
  if (backdrop_ != nullptr) {
    (void)backdrop_->finishPrepare();
    ui::setBackdropSuppressed(backdrop_->ready());
  }
  reportLaunchStage("total to first frame", launchStart, launchFrequency);
  // Whatever the reported stages do not account for is the library scan a screen setup joins.
  // Printing the join explicitly keeps the black-screen budget honest instead of hiding it in
  // the difference between the total and the sum of the stages.
  {
    const std::uint64_t now = SDL_GetPerformanceCounter();
    const double totalMs = static_cast<double>(now - launchStart) * 1000.0 /
        static_cast<double>(launchFrequency);
    std::printf("launch: %-22s %7.1f ms\n", "unattributed",
        std::max(0.0, totalMs - launchAccountedMs));
  }
  return true;
}

bool Application::beginCommandLineRecording(AppContext& context) {
  // A command-line recording is a scripted run: the chart comes from the argument list and the
  // encode must finish before the process exits. Only the setup happens here; the frames are
  // produced from the run loop so the window keeps answering while the video is written.
  if (!context.game.loaded || context.game.chart == nullptr || context.renderer == nullptr) {
    std::cerr << "record: no chart is loaded\n";
    return false;
  }
  RecordSession::Settings settings;
  settings.outputDirectory = recordOutputPath_.parent_path();
  settings.fileName = recordOutputPath_.stem().string();
  if (settings.outputDirectory.empty()) settings.outputDirectory = std::filesystem::current_path();
  const bool h265 = recordOutputPath_.extension() == ".265";
  settings.codec = h265 ? VideoEncoder::Codec::H265 : VideoEncoder::Codec::H264;

  std::string error;
  if (!context.recording.start(context, settings, error)) {
    std::cerr << "record: " << error << '\n';
    return false;
  }
  commandLineRecording_ = true;
  return true;
}

bool Application::stepRecording(AppContext& context) {
  if (!commandLineRecording_) return false;
  // A bounded slice per frame keeps the process interactive for the whole encode.
  if (context.recording.step(context)) return true;
  if (context.recording.state() == RecordSession::State::Finished) {
    // The console decodes this stream with the host code page, not UTF-8, so the path is printed in
    // the narrow form the console expects; the encoder itself is given UTF-8.
    std::cout << "RECORD PASS path=" << context.recording.outputPath().string()
              << " frames=" << context.recording.renderedFrames() << '\n';
    batchOk_ = true;
  } else {
    std::cout << "RECORD FAIL reason=" << context.recording.error() << '\n';
    batchOk_ = false;
  }
  commandLineRecording_ = false;
  return false;
}

// Drops judgement touches whose finger SDL no longer tracks. The event stream is the primary
// source of touch lifetimes, but a platform is allowed to lose a release (a cancelled gesture,
// a window transition, an id reused while the old press was still latched). Reconciling
// against SDL's own finger table keeps such a contact from judging and from lighting the noise
// field a frame longer than the finger really exists.
static void reconcileGameTouches(AppContext& context) {
  if (context.screen != Screen::Game || context.heldPointers.empty()) return;
  // Replay touches are synthesised from the file, not from SDL fingers.
  if (context.game.replayPlayback) return;
  auto& session = context.game.session;
  const auto touches = session.liveTouches();
  bool hasDeviceTouch = false;
  for (const auto& touch : touches) {
    if (touch.id >= 0) {
      hasDeviceTouch = true;
      break;
    }
  }
  if (!hasDeviceTouch) return;

  std::unordered_set<std::int64_t> alive;
  int deviceCount = 0;
  SDL_TouchID* devices = SDL_GetTouchDevices(&deviceCount);
  if (deviceCount <= 0) {
    SDL_free(devices);
    return;
  }
  for (int index = 0; index < deviceCount; ++index) {
    int fingerCount = 0;
    SDL_Finger** fingers = SDL_GetTouchFingers(devices[index], &fingerCount);
    for (int finger = 0; finger < fingerCount; ++finger) {
      if (fingers[finger] != nullptr) alive.insert(static_cast<std::int64_t>(fingers[finger]->id));
    }
    SDL_free(fingers);
  }
  SDL_free(devices);

  for (const auto& touch : touches) {
    if (touch.id >= 0 && !alive.contains(touch.id)) gamePointerUp(context, touch.id);
  }
}

int Application::run() {
  if (!initialize()) return 1;
  bool running = true;
  const auto frequency = SDL_GetPerformanceFrequency();
  runFrequency_ = frequency;
  auto previous = SDL_GetPerformanceCounter();
  runStartCounter_ = previous;
  double elapsed = 0.0;

  while (running) {
    const auto counter = SDL_GetPerformanceCounter();
    // The raw interval is measured before the fixed-step override, so pacing samples keep
    // their meaning in deterministic runs too.
    const double intervalMs = static_cast<double>(counter - previous) * 1000.0
        / static_cast<double>(frequency);
    float delta = static_cast<float>(static_cast<double>(counter - previous)
        / static_cast<double>(frequency));
    previous = counter;
    if (frameClockReset_) {
      delta = 0.0F;
      frameClockReset_ = false;
    }
    if (fixedDelta_) delta = 1.0F / 60.0F;
    // Upper bound only. A zero interval still has to reach the gameplay update so it can
    // substitute one reference frame; clamping the low end here would erase the difference
    // between "no time passed" and "one frame passed" before the chart ever sees it.
    delta = std::min(delta, 0.25F);
    elapsed += static_cast<double>(delta);
    if (delta > 0.0F) {
      smoothedFps_ = smoothedFps_ * 0.92F + (1.0F / delta) * 0.08F;
    }
    app_->deltaSec = static_cast<double>(delta);
    app_->nowSec = elapsed;
    app_->fps = smoothedFps_;

    processEvents(running);
    // A touch the platform cancelled without an UP is released here, before this frame judges.
    reconcileGameTouches(*app_);
    // Time spent in event dispatch is otherwise invisible: it sits between the frame start
    // and the swap, so a stall there is attributed to neither the scene nor the present.
    if (!frameStatsPath_.empty()) {
      const auto afterEvents = SDL_GetPerformanceCounter();
      lastEventMs_ = static_cast<double>(afterEvents - counter) * 1000.0
          / static_cast<double>(frequency);
      eventCounter_ = afterEvents;
    }
    if (!running) break;
    if (suspended_) {
      SDL_Delay(10);
      continue;
    }

#if defined(__OHOS__)
    // OHAudio reports route changes, interruptions and stream errors through an atomic queue
    // owned by the backend. Draining it here, on the control thread and outside the audio
    // callback, is what lets the backend rebuild the device without touching it from the
    // real-time callback. Every screen shares this loop, so the poll covers the home screen,
    // the library and gameplay alike.
    if (audio_ != nullptr) audio_->pollDeviceEvents();
#endif

    syncWindowMetrics();
    // Move decoded images to the GPU once per frame. Prewarmed screen artwork therefore
    // finishes uploading while the previous screen is still up instead of arriving after the
    // new screen has already drawn its first frames.
    app_->textures.pump();
    if (!libraryCoversPrewarmed_ && app_->library.ready()) {
      libraryCoversPrewarmed_ = true;
      int requested = 0;
      for (const auto& record : app_->library.records()) {
        if (requested >= 16) break;
        if (record.bgFile.empty()) continue;
        app_->textures.prefetch(record.bgFile, 320);
        ++requested;
      }
    }
    // An asynchronous picker answers through its own queue instead of blocking the UI. Its
    // answer is consumed here, after the launch surface has settled, so opening a package
    // never runs inside the draw that opened the picker.
    if (renderedFrames_ >= kDropStableFrames) {
      while (auto picked = platform::takePickerResult()) {
        const std::string payload =
            picked->tag + "|" + platform::pathToUtf8(picked->path);
        if (!handlePickerResult(*app_, payload)) {
          handleIncomingPath(*app_, picked->path);
        }
      }
    }
    // A drop or picker answer can start an import that takes a moment. During the launch
    // transition the platform window surface is still being resized, so the import waits for
    // the first stable frames instead of extending the transition.
    if (!pendingDrops_.empty() && renderedFrames_ >= kDropStableFrames) {
      std::vector<std::string> pending;
      pending.swap(pendingDrops_);
      std::vector<std::filesystem::path> handled;
      for (const std::string& payload : pending) {
        // The platform reports a launch document twice in some configurations (once tagged by
        // the in-app picker layer, once by the base activity). Only the first answer for a
        // path starts an import.
        const auto separator = payload.find('|');
        const std::filesystem::path dropPath = separator == std::string::npos
            ? pathFromUtf8(payload.c_str())
            : pathFromUtf8(payload.substr(separator + 1).c_str());
        if (std::find(handled.begin(), handled.end(), dropPath) != handled.end()) continue;
        handled.push_back(dropPath);
        if (!handlePickerResult(*app_, payload)) {
          handleIncomingPath(*app_, dropPath);
        }
      }
    }
    pollGpuTimer();
    beginGpuTimer();

    const auto beforeUpdate = SDL_GetPerformanceCounter();
    // A command-line encode owns the chart clock itself: it renders offscreen and steps the same
    // session. Letting the interactive gameplay update run on top would advance the run a second
    // time and finish it, tearing the chart down while the recorder is still using it.
    if (app_->screen == Screen::Game && !commandLineRecording_) {
      gameUpdate(*app_, delta);
    }
    const auto afterUpdate = SDL_GetPerformanceCounter();
    // Split the frame so a stall can be attributed: the update phase, the interface phase and
    // the scene draw are separate costs and only their sum was measured before.
    const auto toMs = [frequency](std::uint64_t from, std::uint64_t to) {
      return static_cast<double>(to - from) * 1000.0 / static_cast<double>(frequency);
    };
    updateMs_ = toMs(beforeUpdate, afterUpdate);

    // The decision is made after the update: a gameplay frame can change screen (result
    // transition) or open a menu, and this flag must never suppress a frame that will draw
    // an interface.
    // The interface scale is a user preference, so it is published before any screen lays
    // out this frame. Doing it here rather than at the settings screen keeps the value live
    // for every screen that reads density units, including the pause menu and the HUD.
    ui::setInterfaceScale(app_->settings.uiScale);
    const bool imguiFrame = !(imguiSkipIdle_ && gameplayImGuiIdle());
    if (imguiFrame) {
      ImGui_ImplOpenGL3_NewFrame();
      ImGui_ImplSDL3_NewFrame();
      ImGui::NewFrame();
    }

    if (app_->screen == Screen::Game && !commandLineRecording_) {
      gameRender(*app_);
      if (imguiFrame) {
        // Gameplay draws its own scene, so the page announcement the other screens get from
        // the screen dispatch is made here, before the overlay lays out its controls.
        ui::beginPage(static_cast<int>(Screen::Game));
        drawGameOverlay(*app_);
      }
    } else {
      render::gl::bindScreenFramebuffer();
      glViewport(0, 0, app_->drawableWidth, app_->drawableHeight);
      // The decode started before the window existed. Finishing it here means the first
      // presented frame already carries the real backdrop instead of the fallback that the
      // final picture would replace a frame or two later.
      if (backdrop_ != nullptr && !backdrop_->prepareSettled()) (void)backdrop_->finishPrepare();
      if (backdrop_ != nullptr && !backdrop_->ready() && backdrop_->prepareSettled()) {
        std::cerr << "GPU backdrop unavailable; using the fallback background\n";
        backdrop_.reset();
      }
      ui::setBackdropSuppressed(backdrop_ != nullptr && backdrop_->ready());
      if (backdrop_ != nullptr && backdrop_->ready()) {
        // The chart detail page supplies its own artwork behind the grid.
        unsigned int source = 0;
        bool hasSource = false;
        int sourceWidth = 0;
        int sourceHeight = 0;
        if (app_->screen == Screen::Detail && !app_->activeChartId.empty()) {
          if (const auto record = app_->library.find(app_->activeChartId)) {
            const std::uint64_t texture = coverTexture(*app_, *record, 1024);
            if (texture != 0) {
              source = static_cast<unsigned int>(texture);
              hasSource = true;
              sourceWidth = app_->textures.width(texture);
              sourceHeight = app_->textures.height(texture);
            }
          }
        }
        // A capture run may pin the animation clock so the moving band is visible
        // on a frame-count-bounded hidden run.
        const double backdropTime = captureTimeSec_ >= 0.0 ? captureTimeSec_ : app_->nowSec;
        backdrop_->render(app_->drawableWidth, app_->drawableHeight, backdropTime, source,
            hasSource, sourceWidth, sourceHeight);
      } else {
        glClearColor(0.05F, 0.06F, 0.08F, 1.0F);
        glClear(GL_COLOR_BUFFER_BIT);
      }
      drawCurrentScreen();
    }
    if (imguiFrame) drawToast(*app_);
    // A command-line encode advances a bounded slice per frame instead of running to completion
    // before the loop starts, so the process keeps answering the window manager throughout. It
    // keeps the window hidden and repaints nothing while it runs, so an idle interface frame in
    // the same process is one the user never sees.
    if (commandLineRecording_) {
      if (!stepRecording(*app_)) running = false;
    }
    // A recording advances outside the gameplay loop: it owns its own chart clock and renders
    // offscreen, so it must not also run through the interactive path. The overlay is drawn on top
    // of whatever screen is up, and it carries the cancel action.
    if (imguiFrame) {
      (void)updateRecording(*app_);
      drawRecordingProgress(*app_);
    }

    // The draw phase is measured on its own so a stall there is distinguishable from one in
    // the update phase.
    drawMs_ = toMs(afterUpdate, SDL_GetPerformanceCounter());

    if (app_->quitRequested) running = false;

    ++renderedFrames_;
    const int screenIndex = static_cast<int>(app_->screen);
    if (screenIndex >= 0 && screenIndex < 7) ++screenFrameCounts_[screenIndex];
    if (batchMode_) {
      updateBatchMode();
      if (renderedFrames_ >= frameLimit_) running = false;
    }

    // A focused text field needs the platform text input running, otherwise the on-screen
    // keyboard never appears and no character events are produced. Without an immediate-mode
    // frame there cannot be a focused field.
    const bool wantsText = imguiFrame && ImGui::GetIO().WantTextInput;
    if (wantsText != textInputActive_) {
      if (wantsText) {
        SDL_StartTextInput(window_);
      } else {
        SDL_StopTextInput(window_);
      }
      textInputActive_ = wantsText;
    }

    if (imguiFrame) {
      ImGui::Render();
      ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    }
    endGpuTimer();
    // The capture happens after the interface pass, so the saved frame shows the
    // composed result (GPU backdrop or its fallback) exactly as presented. Gameplay is
    // included so a run can be inspected without depending on the presentation path.
    captureFramebufferIfRequested();
    // The frame's own work ends here; the swap waits for presentation, so the two times
    // together separate a slow frame from a stalled compositor. The swap itself is timed
    // separately: on a present-bound device the wait happens there, not in the frame.
    const auto preSwapCounter = SDL_GetPerformanceCounter();
    const double cpuMs = static_cast<double>(preSwapCounter - counter) * 1000.0
        / static_cast<double>(frequency);
    SDL_GL_SwapWindow(window_);
    auto& loadingGame = app_->game;
    const auto presentedAt = std::chrono::steady_clock::now();
    const auto milliseconds = [presentedAt](const auto from) {
      return std::chrono::duration<double, std::milli>(presentedAt - from).count();
    };
    if (loadingGame.loadingPanelDrawn && !loadingGame.loadingPanelPresented
        && loadingGame.loadingStartedAt.time_since_epoch().count() != 0) {
      loadingGame.loadingPanelPresented = true;
      loadingGame.loadingPanelPresentedAt = presentedAt;
      SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "run-loading: press_to_panel=%.1f ms",
          milliseconds(loadingGame.loadingStartedAt));
    }
    if (loadingGame.gameplayFrameDrawn && !loadingGame.gameplayFramePresented
        && loadingGame.loadingPanelPresented) {
      loadingGame.gameplayFramePresented = true;
      SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
          "run-loading: panel_to_game=%.1f ms total=%.1f ms",
          milliseconds(loadingGame.loadingPanelPresentedAt), milliseconds(loadingGame.loadingStartedAt));
    }
    // One deferred step per presented frame: the home screen is already visible before the
    // glyph atlas and the GPU backdrop are built.
    runDeferredInitialization();
    const auto postSwapCounter = SDL_GetPerformanceCounter();
    const double swapMs = static_cast<double>(postSwapCounter - preSwapCounter) * 1000.0
        / static_cast<double>(frequency);
    if (!frameStatsPath_.empty() && frameSamples_.size() < 2000000) {
      FrameSample sample;
      sample.intervalMs = intervalMs;
      sample.cpuMs = cpuMs;
      sample.screen = static_cast<int>(app_->screen);
      sample.nowSec = app_->nowSec;
      sample.swapMs = swapMs;
      sample.eventMs = lastEventMs_;
      sample.updateMs = updateMs_;
      sample.drawMs = drawMs_;
      sample.wallSec = static_cast<double>(postSwapCounter - runStartCounter_)
          / static_cast<double>(runFrequency_);
      frameSamples_.push_back(sample);
    }
  }

  writeFrameStats();
  commitSettings(*app_);
  if (!recordReplayPath_.empty() && app_ != nullptr) {
    // A saved replay records what the run scored, not the values it started with.
    ReplayData recorded = app_->game.recorded;
    applyResultToReplayMeta(recorded, app_->lastResult);
    const bool saved = writeReplayFile(recordReplayPath_, recorded);
    std::cout << "REPLAY-RECORDED " << (saved ? "PASS" : "FAIL")
              << " path=" << recordReplayPath_.string()
              << " entries=" << (recorded.judgements.size() + recorded.entries.size())
              << " judgements=" << recorded.judgements.size()
              << " notes=" << recorded.meta.totalNotes
              << " score=" << recorded.meta.score
              << " accuracy=" << recorded.meta.accuracy << '\n';
    if (!saved) batchOk_ = false;
  }
  if (batchMode_) {
    printBatchSummary();
    return batchOk_ ? 0 : 1;
  }
  // A --record run is a batch job in its own right even without a frame limit: its exit code
  // reports whether the video was produced.
  if (!recordOutputPath_.empty()) return batchOk_ ? 0 : 1;
  return 0;
}

void Application::updateBatchMode() {
  forwardedPointerEvents_ = app_->forwardedPointerEvents;
  auto& game = app_->game;
  if (app_->screen != Screen::Game) return;
  const int gameFrames = screenFrameCounts_[static_cast<int>(Screen::Game)];
  const auto& judgement = game.session.judgement();
  app_->totalNotesJudgedForBatch = judgement.counts()[0] + judgement.counts()[1]
      + judgement.counts()[2] + judgement.counts()[3];

  if (batchMode_ && practiceSeekSec_ >= 0.0) {
    if (practiceSeekStartFrame_ < 0 && game.loaded && !game.inIntro && !game.inOutro
        && !game.finished) {
      practiceSeekStartFrame_ = gameFrames;
    }
    if (practiceSeekStartFrame_ >= 0) {
      const int step = gameFrames - practiceSeekStartFrame_;
      const double firstTarget = std::min(practiceSeekSec_,
          std::max(0.0, game.chart->chartEndTimeSec - 0.1));
      const double secondTarget = std::max(0.0, firstTarget * 0.25);
      if (step == 2 || step == 222) gameTogglePause(*app_);
      if ((step == 12 || step == 232) && game.pause == GameRuntime::Pause::Menu) {
        game.seekRequestSec = step == 12 ? firstTarget : secondTarget;
      }
      if (step == 20 || step == 240) gameTogglePause(*app_);
      const auto observe = [&](int slot, double target) {
        if (practiceSeekObserved_[slot] >= 0.0 || game.pause != GameRuntime::Pause::None) return;
        practiceSeekObserved_[slot] = game.chartTimeSec;
        if (std::abs(game.chartTimeSec - target) <= 0.35) ++practiceSeekVerified_;
      };
      if (step >= 210 && step < 222) observe(0, firstTarget);
      if (step >= 430) observe(1, secondTarget);
    }
  }

  // Pause state machine verification: escape opens the menu, escape again starts
  // the resume countdown, and the countdown releases the game automatically.
  if (batchMode_ && expectPause_) {
    const auto pushEscape = [&]() {
      SDL_Event down{};
      down.type = SDL_EVENT_KEY_DOWN;
      down.key.windowID = SDL_GetWindowID(window_);
      down.key.down = true;
      down.key.repeat = false;
      down.key.key = SDLK_ESCAPE;
      down.key.scancode = SDL_SCANCODE_ESCAPE;
      SDL_PushEvent(&down);
      SDL_Event up = down;
      up.type = SDL_EVENT_KEY_UP;
      up.key.down = false;
      SDL_PushEvent(&up);
    };
    // The pause cycle runs as soon as the opening transition has finished rather than at a
    // fixed frame number. Charts differ in length, and a short fixture reaches its exit
    // animation before a late frame, which would leave the pause untested.
    if (pauseCycleStartFrame_ < 0 && game.loaded && !game.inIntro && !game.inOutro
        && !game.finished) {
      pauseCycleStartFrame_ = gameFrames;
    }
    if (pauseCycleStartFrame_ >= 0) {
      const int step = gameFrames - pauseCycleStartFrame_;
      if (step == 2) pushEscape();
      if (step == 12 && game.pause == GameRuntime::Pause::Menu) pauseMenuSeen_ = true;
      if (step == 20) pushEscape();
      if (step == 30 && game.pause == GameRuntime::Pause::Countdown) {
        pauseCountdownSeen_ = true;
      }
      if (step > 60 && game.pause == GameRuntime::Pause::None) pauseResumedSeen_ = true;
    }
  }

  // Replay playback drives the touch pipeline from the recorded events, so the
  // harness must not inject synthetic input on top of it.
  if (game.replayPlayback) return;

  if (!game.loaded || game.chart == nullptr || game.inIntro) return;
  if (game.pause != GameRuntime::Pause::None) return;
  if (game.chart->allNotesSorted.empty()) return;
  if (batchNoteIndex_ >= game.chart->allNotesSorted.size() || batchNoteIndex_ >= 4) return;

  const auto pushButton = [&](Uint32 type, float x, float y, bool pressed) {
    SDL_Event event{};
    event.type = type;
    event.button.windowID = SDL_GetWindowID(window_);
    event.button.which = 0;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.down = pressed;
    event.button.clicks = 1;
    event.button.x = x;
    event.button.y = y;
    SDL_PushEvent(&event);
  };
  const auto pushMotion = [&](float x, float y) {
    SDL_Event event{};
    event.type = SDL_EVENT_MOUSE_MOTION;
    event.motion.windowID = SDL_GetWindowID(window_);
    event.motion.which = 0;
    event.motion.state = SDL_BUTTON_LMASK;
    event.motion.x = x;
    event.motion.y = y;
    SDL_PushEvent(&event);
  };

  // The play field centre is the judge line centre for the synthetic test chart.
  const float centerX = static_cast<float>(app_->windowWidth) * 0.5F;
  const float centerY = static_cast<float>(app_->windowHeight) * 0.5F + 6.0F;
  // A practice run may change the window before the notes are pressed. The value is
  // clamped by the window rules, so it can only narrow the perfect window.
  if (game.practice) {
    // The perfect window is narrowed first: the good window is clamped to stay above it.
    if (practicePerfectMs_ > 0.0) {
      game.practiceWindows.setPerfectMs(static_cast<float>(practicePerfectMs_));
    }
    if (practiceGoodMs_ > 0.0) game.practiceWindows.setGoodMs(static_cast<float>(practiceGoodMs_));
  }
  while (batchNoteIndex_ < game.chart->allNotesSorted.size()
      && game.chart->allNotesSorted[batchNoteIndex_]->judgeResult >= 0) {
    ++batchNoteIndex_;
  }
  if (batchNoteIndex_ >= game.chart->allNotesSorted.size() || batchNoteIndex_ >= 4) return;
  // A positive mistime presses late by that many milliseconds.
  const double hitTime = game.chart->allNotesSorted[batchNoteIndex_]->sect
      + batchMistimeMs_ / 1000.0;
  if (batchInputStage_ == 0 && game.chartTimeSec >= hitTime - 0.05) {
    pushButton(SDL_EVENT_MOUSE_BUTTON_DOWN, centerX, centerY, true);
    batchInputStage_ = 1;
  } else if (batchInputStage_ == 1) {
    pushMotion(centerX + 4.0F, centerY);
    batchInputStage_ = 2;
  } else if (batchInputStage_ == 2) {
    pushButton(SDL_EVENT_MOUSE_BUTTON_UP, centerX, centerY, false);
    batchInputStage_ = 0;
    ++batchNoteIndex_;
  }
}

void Application::printBatchSummary() {
  static const char* kScreenNames[7] = {"Home", "Library", "Detail", "Game", "Result",
      "Calibration", "Settings"};
  const int gameFrames = screenFrameCounts_[static_cast<int>(Screen::Game)];
  const int resultFrames = screenFrameCounts_[static_cast<int>(Screen::Result)];
  const bool homeOnly = initialPath_.empty();
  const bool replayRun = !replayPlaybackPath_.empty();
  // A run that judges from input proves the synthetic presses reached the judgement. An
  // autoplay run plays itself and a replay re-applies recorded judgements, so neither forwards
  // a press into the session and neither has one to count.
  const bool manualRun = !app_->game.autoplay && !app_->game.replayPlayback;
  bool chartRunPass = gameFrames >= 30 && app_->totalNotesJudgedForBatch >= 1
      && (!manualRun || app_->forwardedPointerEvents >= 3);
  // A run that plays itself must not take a press into the judgement. The count is the only
  // observable that separates "the press was ignored" from "the press was swallowed by a zone
  // later on", so it is checked rather than inferred.
  if (!manualRun && app_->forwardedPointerEvents != 0) {
    std::cout << "autoplay: " << app_->forwardedPointerEvents
              << " press(es) reached the judgement\n";
    chartRunPass = false;
  }
  if (expectPause_) {
    chartRunPass = chartRunPass && pauseMenuSeen_ && pauseCountdownSeen_ && pauseResumedSeen_;
  }
  if (expectResult_) {
    chartRunPass = chartRunPass && resultFrames > 0 && app_->lastResult.totalNotes > 0;
  }
  if (practiceSeekSec_ >= 0.0) chartRunPass = chartRunPass && practiceSeekVerified_ == 2;
  if (replayRun) {
    // The recorded metadata is the reference. A judgement-entry replay takes its settlement
    // result FROM that metadata, so the comparison has to read the live judgement result:
    // re-applying the entries must reproduce every recorded judgement.
    const auto& recorded = app_->game.playback.meta;
    const auto played = app_->game.session.judgement().result();
    const bool scoreMatch = played.score == recorded.score;
    const bool accuracyMatch = std::abs(played.accuracy - recorded.accuracy) <= 1.0e-6;
    const bool countsMatch = played.perfect == recorded.perfect && played.good == recorded.good
        && played.bad == recorded.bad && played.miss == recorded.miss
        && played.totalNotes == recorded.totalNotes;
    replayMatch_ = resultFrames > 0 && scoreMatch && accuracyMatch && countsMatch;
    chartRunPass = replayMatch_;
    std::cout << "replay: recorded score=" << recorded.score
              << " accuracy=" << recorded.accuracy << " P/G/B/M=" << recorded.perfect << '/'
              << recorded.good << '/' << recorded.bad << '/' << recorded.miss
              << " | playback score=" << played.score << " accuracy=" << played.accuracy
              << " P/G/B/M=" << played.perfect << '/' << played.good << '/' << played.bad << '/'
              << played.miss << " | match=" << (replayMatch_ ? 1 : 0) << '\n';
  }
  batchOk_ = batchMode_ && renderedFrames_ >= frameLimit_ && (homeOnly ? true : chartRunPass);
  if (!capturePath_.empty() && (!captureDone_ || captureFailed_)) batchOk_ = false;
  std::cout << "BATCH-RUN " << (batchOk_ ? "PASS" : "FAIL") << " frames=" << renderedFrames_
            << " requested=" << frameLimit_ << " fps=" << smoothedFps_;
  if (audio_ != nullptr) std::cout << " audioHz=" << audio_->outputSampleRate();
  std::cout << " pointerEvents=" << app_->forwardedPointerEvents << '\n';
  if (audio_ != nullptr) {
    std::cout << "sound-effects: " << audio_->soundEffectSourcesLabel() << '\n';
  }
  std::cout << "backdrop: module=" << (backdrop_ != nullptr && backdrop_->ready() ? 1 : 0)
            << " captured=" << (captureDone_ && !captureFailed_ ? 1 : 0) << '\n';
  std::cout << "screens:";
  for (int index = 0; index < 7; ++index) {
    if (screenFrameCounts_[index] > 0) {
      std::cout << ' ' << kScreenNames[index] << '=' << screenFrameCounts_[index];
    }
  }
  std::cout << '\n';
  if (expectPause_) {
    std::cout << "pause: menu=" << (pauseMenuSeen_ ? 1 : 0)
              << " countdown=" << (pauseCountdownSeen_ ? 1 : 0)
              << " resumed=" << (pauseResumedSeen_ ? 1 : 0) << '\n';
  }
  if (practiceSeekSec_ >= 0.0) {
    std::cout << "practice-seek: first=" << practiceSeekObserved_[0]
              << " second=" << practiceSeekObserved_[1]
              << " verified=" << practiceSeekVerified_ << '\n';
  }
  if (!initialPath_.empty()) {
    std::cout << "chart: " << app_->play.songName << " / " << app_->play.difficulty << '\n';
    // The level effect a chart resolves to decides the HUD suppression and the scene extras,
    // so it is reported for verification runs: a chart whose effect fails to select looks
    // ordinary in a screenshot apart from the missing effect.
    if (app_->game.chart != nullptr) {
      const auto& effects = app_->game.chart->levelEffects;
      std::cout << "level-effect: "
                << (effects != nullptr ? effects->effectName() : std::string("none"))
                << " hideHud=" << (effects != nullptr && effects->hideHud() ? 1 : 0)
                << " lowPassOnBlock=" << (effects != nullptr && effects->lowPassOnBlock() ? 1 : 0)
                << " passes=" << app_->game.chart->prprEffects.size() << '\n';
    }
    std::cout << "practice: enabled=" << (app_->game.practice ? 1 : 0)
              << " perfectMs=" << app_->game.practiceWindows.perfectMs()
              << " active=" << (app_->game.practiceWindows.active(app_->game.practice, app_->game.challenge) ? 1 : 0) << '\n';
    // The mode a run actually used, so a verification run can assert it was applied.
    std::cout << "mode: practice=" << (app_->play.practice ? 1 : 0)
              << " challenge=" << (app_->play.challenge ? 1 : 0)
              << " mirror=" << (app_->play.mirrorX ? 1 : 0)
              << " autoplay=" << (app_->play.autoplay ? 1 : 0) << '\n';
    if (app_->game.loaded) {
      const auto& judgement = app_->game.session.judgement();
      std::cout << "game: chartTime=" << app_->game.chartTimeSec
                << " combo=" << judgement.combo() << " score=" << judgement.score()
                << " judged=" << app_->totalNotesJudgedForBatch << '\n';
    }
    if (resultFrames > 0) {
      const auto& result = app_->lastResult;
      std::cout << "result: score=" << result.score << " accuracy=" << result.accuracy
                << " maxCombo=" << result.maxCombo << " perfect=" << result.perfect
                << " good=" << result.good << " bad=" << result.bad
                << " miss=" << result.miss << " total=" << result.totalNotes << '\n';
    }
  }
}

void Application::writeFrameStats() const {
  if (frameStatsPath_.empty()) return;
  if (frameSamples_.empty()) {
    std::cout << "FRAME-STATS empty\n";
    return;
  }
  std::vector<double> intervals;
  std::vector<double> cpu;
  std::vector<double> swap;
  std::vector<double> gpu;
  intervals.reserve(frameSamples_.size());
  cpu.reserve(frameSamples_.size());
  swap.reserve(frameSamples_.size());
  gpu.reserve(frameSamples_.size());
  for (const FrameSample& sample : frameSamples_) {
    intervals.push_back(sample.intervalMs);
    cpu.push_back(sample.cpuMs);
    swap.push_back(sample.swapMs);
    gpu.push_back(sample.gpuMs);
  }
  const auto percentile = [](std::vector<double> values, double fraction) {
    std::sort(values.begin(), values.end());
    if (values.empty()) return 0.0;
    const auto index = static_cast<std::size_t>(
        std::clamp(fraction, 0.0, 1.0) * static_cast<double>(values.size() - 1));
    return values[index];
  };
  const auto mean = [](const std::vector<double>& values) {
    if (values.empty()) return 0.0;
    double sum = 0.0;
    for (const double value : values) sum += value;
    return sum / static_cast<double>(values.size());
  };
  std::size_t over16 = 0;
  std::size_t over33 = 0;
  std::size_t over100 = 0;
  double worst = 0.0;
  for (const double value : intervals) {
    if (value > 16.7) ++over16;
    if (value > 33.3) ++over33;
    if (value > 100.0) ++over100;
    worst = std::max(worst, value);
  }
  if (!frameStatsPath_.parent_path().empty()) {
    std::error_code error;
    std::filesystem::create_directories(frameStatsPath_.parent_path(), error);
  }
  std::ofstream csv(frameStatsPath_);
  if (csv) {
    csv << "index,interval_ms,cpu_ms,screen,now_sec,gpu_ms,swap_ms,wall_sec,event_ms,update_ms,draw_ms\n";
    for (std::size_t index = 0; index < frameSamples_.size(); ++index) {
      const FrameSample& sample = frameSamples_[index];
      csv << index << ',' << sample.intervalMs << ',' << sample.cpuMs << ','
          << sample.screen << ',' << sample.nowSec << ',' << sample.gpuMs << ','
          << sample.swapMs << ',' << sample.wallSec << ',' << sample.eventMs << ','
          << sample.updateMs << ',' << sample.drawMs << '\n';
    }
  }
  std::cout << "FRAME-STATS frames=" << frameSamples_.size()
            << " interval mean=" << mean(intervals)
            << " p50=" << percentile(intervals, 0.50)
            << " p95=" << percentile(intervals, 0.95)
            << " p99=" << percentile(intervals, 0.99)
            << " max=" << worst
            << " over16=" << over16 << " over33=" << over33 << " over100=" << over100
            << " cpu mean=" << mean(cpu)
            << " cpu p99=" << percentile(cpu, 0.99)
            << " path=" << frameStatsPath_.string() << '\n';
  double worstSwap = 0.0;
  for (const double value : swap) worstSwap = std::max(worstSwap, value);
  double worstGpu = 0.0;
  bool anyGpu = false;
  for (const double value : gpu) {
    worstGpu = std::max(worstGpu, value);
    if (value > 0.0) anyGpu = true;
  }
  std::cout << "FRAME-STATS-PRESENT frames=" << frameSamples_.size()
            << " swap mean=" << mean(swap) << " p95=" << percentile(swap, 0.95)
            << " p99=" << percentile(swap, 0.99) << " max=" << worstSwap
            << " gpu " << (anyGpu ? "" : "unavailable ") << "mean=" << mean(gpu)
            << " p95=" << percentile(gpu, 0.95) << " p99=" << percentile(gpu, 0.99)
            << " max=" << worstGpu
            << " swap_interval=" << appliedSwapInterval_ << '\n';
}

bool Application::gameplayImGuiIdle() const {
  if (!app_ || app_->screen != Screen::Game) return false;
  const GameRuntime& game = app_->game;
  if (!game.loaded || game.finished) return false;
  if (game.pause != GameRuntime::Pause::None) return false;
  if (game.debugOverlay || app_->settings.showDebugInfo) return false;
  if (!app_->toastText.empty() && app_->nowSec <= app_->toastDeadlineSec) return false;
  return true;
}

void Application::initGpuTimer() {
  gpuTimerSupported_ = false;
  gpuQueries_[0] = 0;
  gpuQueries_[1] = 0;
  gpuActiveSlot_ = -1;
  gpuSlotFrame_[0] = -1;
  gpuSlotFrame_[1] = -1;
  if (frameStatsPath_.empty()) return;
#ifdef RECHIGROS_GLES
  auto& api = gpuTimerApi();
  api.genQueries = reinterpret_cast<decltype(api.genQueries)>(
      SDL_GL_GetProcAddress("glGenQueriesEXT"));
  api.deleteQueries = reinterpret_cast<decltype(api.deleteQueries)>(
      SDL_GL_GetProcAddress("glDeleteQueriesEXT"));
  api.beginQuery = reinterpret_cast<decltype(api.beginQuery)>(
      SDL_GL_GetProcAddress("glBeginQueryEXT"));
  api.endQuery = reinterpret_cast<decltype(api.endQuery)>(
      SDL_GL_GetProcAddress("glEndQueryEXT"));
  api.getQueryObjectuiv = reinterpret_cast<decltype(api.getQueryObjectuiv)>(
      SDL_GL_GetProcAddress("glGetQueryObjectuivEXT"));
  api.getQueryObjectui64v = reinterpret_cast<decltype(api.getQueryObjectui64v)>(
      SDL_GL_GetProcAddress("glGetQueryObjectui64vEXT"));
  api.available = api.genQueries != nullptr && api.deleteQueries != nullptr
      && api.beginQuery != nullptr && api.endQuery != nullptr
      && api.getQueryObjectuiv != nullptr;
  if (!api.available) return;
  const auto* extensions = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
  if (extensions == nullptr || std::strstr(extensions, "GL_EXT_disjoint_timer_query") == nullptr) {
    api.available = false;
    return;
  }
  api.genQueries(2, gpuQueries_);
#else
  if (!render::gl::contextAvailable()) return;
  glGenQueries(2, gpuQueries_);
#endif
  gpuTimerSupported_ = gpuQueries_[0] != 0 && gpuQueries_[1] != 0;
  if (gpuTimerSupported_) std::cout << "present: gpu timer queries enabled\n";
}

void Application::shutdownGpuTimer() noexcept {
  if (!gpuTimerSupported_) return;
#ifdef RECHIGROS_GLES
  auto& api = gpuTimerApi();
  if (api.deleteQueries != nullptr && (gpuQueries_[0] != 0 || gpuQueries_[1] != 0)) {
    api.deleteQueries(2, gpuQueries_);
  }
#else
  if (gpuQueries_[0] != 0 || gpuQueries_[1] != 0) glDeleteQueries(2, gpuQueries_);
#endif
  gpuQueries_[0] = 0;
  gpuQueries_[1] = 0;
  gpuTimerSupported_ = false;
  gpuActiveSlot_ = -1;
  gpuSlotFrame_[0] = -1;
  gpuSlotFrame_[1] = -1;
}

void Application::beginGpuTimer() {
  if (!gpuTimerSupported_ || gpuQueries_[0] == 0) return;
  // Alternate the two queries. If the chosen slot still holds a pending result the GPU is
  // more than one frame behind, so this frame is left untimed instead of stalling or
  // reusing an active query.
  const int slot = gpuNextSlot_;
  gpuNextSlot_ = (gpuNextSlot_ + 1) % 2;
  if (gpuSlotFrame_[slot] >= 0) {
    gpuActiveSlot_ = -1;
    return;
  }
  gpuActiveSlot_ = slot;
  gpuSlotFrame_[slot] = static_cast<int>(frameSamples_.size());
#ifdef RECHIGROS_GLES
  gpuTimerApi().beginQuery(GL_TIME_ELAPSED_EXT, gpuQueries_[slot]);
#else
  glBeginQuery(GL_TIME_ELAPSED, gpuQueries_[slot]);
#endif
}

void Application::endGpuTimer() {
  if (!gpuTimerSupported_ || gpuActiveSlot_ < 0 || gpuQueries_[gpuActiveSlot_] == 0) return;
#ifdef RECHIGROS_GLES
  gpuTimerApi().endQuery(GL_TIME_ELAPSED_EXT);
#else
  glEndQuery(GL_TIME_ELAPSED);
#endif
  gpuActiveSlot_ = -1;
}

void Application::pollGpuTimer() {
  if (!gpuTimerSupported_) return;
  for (int slot = 0; slot < 2; ++slot) {
    const int sample = gpuSlotFrame_[slot];
    if (sample < 0 || gpuQueries_[slot] == 0) continue;
    unsigned int available = 0;
#ifdef RECHIGROS_GLES
    gpuTimerApi().getQueryObjectuiv(gpuQueries_[slot], GL_QUERY_RESULT_AVAILABLE, &available);
#else
    glGetQueryObjectuiv(gpuQueries_[slot], GL_QUERY_RESULT_AVAILABLE, &available);
#endif
    if (available == 0) continue;
    unsigned long long nanoseconds = 0;
#ifdef RECHIGROS_GLES
    auto& api = gpuTimerApi();
    GLint disjoint = 0;
    glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
    if (disjoint != 0) {
      gpuSlotFrame_[slot] = -1;
      continue;
    }
    if (api.getQueryObjectui64v != nullptr) {
      unsigned long long value = 0;
      api.getQueryObjectui64v(gpuQueries_[slot], GL_QUERY_RESULT, &value);
      nanoseconds = value;
    } else {
      unsigned int value = 0;
      api.getQueryObjectuiv(gpuQueries_[slot], GL_QUERY_RESULT, &value);
      nanoseconds = value;
    }
#else
    // GLuint64 is unsigned long on LP64 hosts and unsigned long long on Windows, so the
    // value is read through the type the GL loader declares rather than a fixed-width one.
    GLuint64 value = 0;
    glGetQueryObjectui64v(gpuQueries_[slot], GL_QUERY_RESULT, &value);
    nanoseconds = static_cast<unsigned long long>(value);
#endif
    if (sample < static_cast<int>(frameSamples_.size())) {
      frameSamples_[static_cast<std::size_t>(sample)].gpuMs =
          static_cast<double>(nanoseconds) / 1.0e6;
    }
    gpuSlotFrame_[slot] = -1;
  }
}

void Application::captureFramebufferIfRequested() {
  // A capture of gameplay waits for the opening to finish, so the frame shows the play
  // field rather than the transition into it. An explicit frame can be requested instead.
  if (captureAtFrame_ <= 0 && app_ != nullptr && app_->screen == Screen::Game &&
      (!app_->game.loaded || app_->game.inIntro)) {
    return;
  }
  const int minimumFrames = captureAtFrame_ > 0
      ? captureAtFrame_
      : (app_ != nullptr && app_->screen == Screen::Game ? 140 : 20);
  if (capturePath_.empty() || captureDone_ || app_ == nullptr || renderedFrames_ < minimumFrames) {
    return;
  }
  const int width = app_->drawableWidth;
  const int height = app_->drawableHeight;
  if (width <= 0 || height <= 0) return;
  captureDone_ = true;

  const auto rowBytes = static_cast<std::size_t>(width) * 4;
  std::vector<std::uint8_t> pixels(rowBytes * static_cast<std::size_t>(height));
  const bool offscreen = app_->screen == Screen::Game &&
      captureGameplayFrame(*app_, width, height, pixels);
  if (!offscreen) {
    render::gl::bindScreenFramebuffer();
#ifdef RECHIGROS_GLES
# if defined(__APPLE__)
    // The UIKit drawable is a framebuffer object, whose colour attachment is the read
    // source; GL_BACK only names a buffer of the default framebuffer.
    glReadBuffer(GL_COLOR_ATTACHMENT0);
# else
    glReadBuffer(GL_BACK);
# endif
#else
    glReadBuffer(GL_BACK);
#endif
    glFinish();
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    render::gl::logErrors("application.capture");
  }

  // Colour statistics prove the shaders produced content, not a flat clear.
  std::unordered_set<std::uint32_t> colours;
  colours.reserve(4096);
  std::uint64_t sumRed = 0;
  std::uint64_t sumGreen = 0;
  std::uint64_t sumBlue = 0;
  std::uint64_t samples = 0;
  const auto stride = static_cast<std::size_t>(std::max(1, (width * height) / 4096));
  const auto pixelCount = pixels.size() / 4;
  for (std::size_t index = 0; index < pixelCount; index += stride) {
    const std::uint8_t* pixel = pixels.data() + index * 4;
    const std::uint32_t quantised = (static_cast<std::uint32_t>(pixel[0]) >> 2) << 12
        | (static_cast<std::uint32_t>(pixel[1]) >> 2) << 6
        | (static_cast<std::uint32_t>(pixel[2]) >> 2);
    colours.insert(quantised);
    sumRed += pixel[0];
    sumGreen += pixel[1];
    sumBlue += pixel[2];
    ++samples;
  }

  std::vector<std::uint8_t> flipped;
  if (offscreen) {
    flipped = std::move(pixels);
  } else {
    // Readback rows are bottom-up; flip them for the PNG writer.
    flipped.resize(rowBytes * static_cast<std::size_t>(height));
    for (int row = 0; row < height; ++row) {
      std::copy_n(pixels.data() + static_cast<std::size_t>(height - 1 - row) * rowBytes, rowBytes,
          flipped.data() + static_cast<std::size_t>(row) * rowBytes);
    }
  }
  // A device capture path points into storage the caller owns; the directory is created
  // here because the package build has no shell to prepare it.
  if (!capturePath_.parent_path().empty()) {
    std::error_code error;
    std::filesystem::create_directories(capturePath_.parent_path(), error);
  }
  const bool written = stbi_write_png(capturePath_.string().c_str(), width, height, 4,
      flipped.data(), static_cast<int>(rowBytes)) != 0;
  captureFailed_ = !written;
  const unsigned meanRed = samples > 0 ? static_cast<unsigned>(sumRed / samples) : 0;
  const unsigned meanGreen = samples > 0 ? static_cast<unsigned>(sumGreen / samples) : 0;
  const unsigned meanBlue = samples > 0 ? static_cast<unsigned>(sumBlue / samples) : 0;
  std::cout << "CAPTURE " << (written ? "PASS" : "FAIL") << " path=" << capturePath_.string()
            << " size=" << width << 'x' << height << " uniqueColors=" << colours.size()
            << " meanRGB=" << meanRed << ',' << meanGreen << ',' << meanBlue
            << " chartTime=" << app_->game.chartTimeSec << '\n';
}

void Application::drawCurrentScreen() {
  // A press belongs to the page that was on screen when it went down. Announcing the page here,
  // before any screen lays out a control, keeps that rule in one place for every page, including
  // the ones whose only state is their own draw code.
  ui::beginPage(static_cast<int>(app_->screen));
  switch (app_->screen) {
    case Screen::Home: drawHomeScreen(*app_); break;
    case Screen::Library: drawLibraryScreen(*app_); break;
    case Screen::Detail: drawDetailScreen(*app_); break;
    case Screen::Settings: drawSettingsScreen(*app_); break;
    case Screen::Render: drawRenderScreen(*app_); break;
    case Screen::Calibration: drawCalibrationScreen(*app_); break;
    case Screen::Result: drawResultScreen(*app_); break;
    case Screen::Game: break;
  }
}

void Application::processEvents(bool& running) {
  SDL_Event event{};
  while (SDL_PollEvent(&event)) {
    const bool imguiConsumed = ImGui_ImplSDL3_ProcessEvent(&event);
    (void)imguiConsumed;
    handleEvent(event, running);
  }
}

void Application::ensureRenderer() {
  if (renderer_ == nullptr) {
    renderer_ = std::make_unique<render::GameRenderer>();
    const std::filesystem::path skinDirectory =
        app_ != nullptr ? installedSkinDirectory(*app_) : std::filesystem::path{};
    const auto background = app_ != nullptr ? app_->play.bgFile : std::filesystem::path{};
    if (!renderer_->initializeBegin(platform::assetRoot(), skinDirectory, background)) {
      std::cerr << "Renderer initialization failed\n";
    }
  }
  // The launch warm-up only begins the staged initialization and stops at the first frame
  // whose decode is still running; the loading panel is what advances it from there. A
  // synchronous entry (the render page, an ad-hoc chart) has no panel, so the finish happens
  // here: it waits for the decode workers and uploads what they produced. Without this the
  // renderer stays half-initialized and the offscreen capture refuses to allocate.
  if (renderer_->initializeBegun() && !renderer_->initializeFinish()) {
    std::cerr << "Renderer initialization failed\n";
  }
  if (app_ != nullptr) {
    app_->renderer = renderer_.get();
    // The offscreen targets are allocated by resize(); syncWindowMetrics only calls it on a
    // size change, so a renderer created after the window settled would keep them unallocated.
    renderer_->resize(app_->drawableWidth, app_->drawableHeight);
  }
}

bool Application::advanceRenderer() {
  if (renderer_ == nullptr) {
    renderer_ = std::make_unique<render::GameRenderer>();
    const std::filesystem::path skinDirectory =
        app_ != nullptr ? installedSkinDirectory(*app_) : std::filesystem::path{};
    const auto background = app_ != nullptr ? app_->play.bgFile : std::filesystem::path{};
    if (!renderer_->initializeBegin(platform::assetRoot(), skinDirectory, background)) {
      std::cerr << "Renderer initialization failed\n";
      return false;
    }
    if (app_ != nullptr) {
      app_->renderer = renderer_.get();
    }
  }
  if (!renderer_->initializeBegun()) return false;
  // The artwork decode has been running since the first call; only the uploads block, and
  // they run on the frame after the loading panel has already been presented.
  if (!renderer_->gameplayTexturesReady()) return false;
  return renderer_->initializeFinish(app_ != nullptr && app_->game.loading);
}

void Application::runDeferredInitialization() {
  if (!rendererWarmupDone_ && app_->advanceRenderer) {
    (void)app_->advanceRenderer();
    rendererWarmupDone_ = true;
  }
}

void Application::handleRenderDeviceReset() {
  if (app_ == nullptr) return;
  // SDL recreated the GL context (typically after a native picker or a background/foreground
  // cycle). Every GL object from the old context is now invalid: reload the renderer, the
  // backdrop, the font atlas and the cover textures instead of presenting a black frame.
  if (app_->recording.state() == RecordSession::State::Running) {
    app_->recording.cancel(*app_);
  }
  // The replacement context may own a different drawable object, so the screen target is
  // queried again before anything draws into it.
  publishScreenFramebuffer();
  app_->textures.reset();
  ui::fontCache().shutdown();
  ui::fontCache().initialize(platform::assetRoot());
  // The immediate-mode backend's shader and glyph atlas belonged to the old context too.
  // Rebuilding only the application's own caches left the interface drawing through a
  // deleted texture, which reads as a black screen until the next context reset.
  if (imguiReady_) {
    ImGui_ImplOpenGL3_Shutdown();
#ifdef RECHIGROS_GLES
    ImGui_ImplOpenGL3_Init("#version 300 es");
#else
    ImGui_ImplOpenGL3_Init("#version 330 core");
#endif
  }

  renderer_ = std::make_unique<render::GameRenderer>();
  if (!renderer_->initialize(platform::assetRoot())) {
    std::cerr << "Renderer reinitialization after device reset failed\n";
  }
  app_->renderer = renderer_.get();
  renderer_->resize(app_->drawableWidth, app_->drawableHeight);
  if (const auto skin = installedSkinDirectory(*app_); !skin.empty()) {
    renderer_->setSkinDirectory(skin);
  }
  if (!app_->play.bgFile.empty()) renderer_->setBackgroundImage(app_->play.bgFile);
  renderer_->resetJudgementEffects(app_->game.chart.get());

  if (backdrop_ != nullptr) {
    backdrop_->release();
    // The decode restarts on a worker and the next frame completes the upload, so the
    // reinitialisation does not block the frame that handles the reset.
    backdrop_->beginPrepare(platform::assetRoot());
    ui::setBackdropSuppressed(false);
  }
  frameClockReset_ = true;
}

void Application::onEnterBackground() {
  if (suspended_) return;
  suspended_ = true;
  if (app_ != nullptr && app_->screen == Screen::Game) gameFocusLost(*app_);
  if (audio_ != nullptr) audio_->suspend();
}

void Application::onEnterForeground() {
  if (suspended_) {
    if (audio_ != nullptr) audio_->resume();
    suspended_ = false;
    frameClockReset_ = true;
  }
  // Returning from a native picker or another activity can leave the surface rebuilt without a
  // device-reset event. Making the context current here is what lets the next frame present
  // instead of leaving the window frozen until the user backgrounds it again.
  if (window_ != nullptr && context_ != nullptr && !SDL_GL_MakeCurrent(window_, context_)) {
    handleRenderDeviceReset();
  }
}

void Application::onTerminating() {
  if (app_ != nullptr && app_->screen == Screen::Game) gameFocusLost(*app_);
  if (audio_ != nullptr) audio_->suspend();
}

void Application::feedTouchToImGui(const SDL_Event& event) {
#if defined(__APPLE__) && TARGET_OS_IPHONE
  ImGuiIO& io = ImGui::GetIO();
  int width = 0;
  int height = 0;
  SDL_GetWindowSize(window_, &width, &height);
  const float x = event.tfinger.x * static_cast<float>(width);
  const float y = event.tfinger.y * static_cast<float>(height);
  const std::uint64_t finger = static_cast<std::uint64_t>(event.tfinger.fingerID);
  if (event.type == SDL_EVENT_FINGER_DOWN) {
    // The first finger down owns the interface pointer; extra fingers belong to the gameplay
    // session and must not steal the click the first one is making.
    if (!uiTouchActive_) {
      uiTouchActive_ = true;
      uiTouchFinger_ = finger;
      io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
      io.AddMousePosEvent(x, y);
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    }
  } else if (event.type == SDL_EVENT_FINGER_MOTION) {
    if (uiTouchActive_ && finger == uiTouchFinger_) {
      io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
      io.AddMousePosEvent(x, y);
    }
  } else {
    if (uiTouchActive_ && finger == uiTouchFinger_) {
      io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
      uiTouchActive_ = false;
    }
  }
#else
  (void)event;
#endif
}

#if (defined(__APPLE__) && TARGET_OS_IPHONE) || defined(__OHOS__)
// SDL hands the app-level lifecycle events to watchers synchronously rather than queueing them
// (SDL_SendAppEvent), so the polled handleEvent never sees them. This watcher is what actually
// runs the suspend/resume and graphics-recovery logic on the packaged platforms.
static bool SDLCALL mobileLifecycleWatch(void* userdata, SDL_Event* event) {
  auto* application = static_cast<Application*>(userdata);
  switch (event->type) {
    case SDL_EVENT_WILL_ENTER_BACKGROUND: application->onEnterBackground(); break;
    case SDL_EVENT_DID_ENTER_FOREGROUND: application->onEnterForeground(); break;
    case SDL_EVENT_TERMINATING: application->onTerminating(); break;
    default: break;
  }
  return true;
}
#endif

void Application::handleEvent(const SDL_Event& event, bool& running) {
  switch (event.type) {
    case SDL_EVENT_RENDER_DEVICE_RESET:
      handleRenderDeviceReset();
      return;
    case SDL_EVENT_QUIT:
      running = false;
      app_->quitRequested = true;
      return;
    case SDL_EVENT_DROP_FILE:
      if (event.drop.data != nullptr) {
        // SDL owns drop-event memory through its temporary-event list: polling copies the
        // pointer out of the queue, and the next SDL_PumpEvents frees it. Freeing it here as
        // well is a double free that shows up on the next event pump, exactly what the
        // Android intent-import path hit. The pending list owns its own std::string copy.
        pendingDrops_.emplace_back(event.drop.data);
      }
      return;
    case SDL_EVENT_KEY_DOWN:
      if (!event.key.repeat) handleKeyDown(event);
      return;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
      if (event.button.button == SDL_BUTTON_LEFT && event.button.which != SDL_TOUCH_MOUSEID
          && app_->screen == Screen::Game && !ImGui::GetIO().WantCaptureMouse) {
        gamePointerDown(*app_, -1, static_cast<float>(event.button.x),
            static_cast<float>(event.button.y));
      }
      return;
    case SDL_EVENT_MOUSE_MOTION:
      if (app_->screen == Screen::Game && event.motion.which != SDL_TOUCH_MOUSEID
          && (event.motion.state & SDL_BUTTON_LMASK) != 0) {
        gamePointerMove(*app_, -1, static_cast<float>(event.motion.x),
            static_cast<float>(event.motion.y));
      }
      return;
    case SDL_EVENT_MOUSE_BUTTON_UP:
      if (event.button.button == SDL_BUTTON_LEFT && event.button.which != SDL_TOUCH_MOUSEID
          && app_->screen == Screen::Game) {
        gamePointerUp(*app_, -1);
      }
      return;
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_MOTION:
    case SDL_EVENT_FINGER_UP:
    // A cancelled gesture (the platform took the touches over, or a finger id was reused)
    // arrives as CANCELED for every pointer and never as an UP. Treating it as anything other
    // than a release leaves those fingers latched in the session forever, which is exactly the
    // ghost contact that only a pause used to clear.
    case SDL_EVENT_FINGER_CANCELED: {
      int width = 0;
      int height = 0;
      SDL_GetWindowSize(window_, &width, &height);
      const float x = event.tfinger.x * static_cast<float>(width);
      const float y = event.tfinger.y * static_cast<float>(height);
      // The interface pointer is fed from the finger on every screen, not just gameplay: the
      // settlement, library and settings controls are immediate-mode buttons that need it.
      feedTouchToImGui(event);
      if (app_->screen == Screen::Game) {
        if (event.type == SDL_EVENT_FINGER_DOWN) {
          gamePointerDown(*app_, event.tfinger.fingerID, x, y);
        } else if (event.type == SDL_EVENT_FINGER_MOTION) {
          gamePointerMove(*app_, event.tfinger.fingerID, x, y);
        } else {
          gamePointerUp(*app_, event.tfinger.fingerID);
        }
      }
      return;
    }
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
      syncWindowMetrics();
      return;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
      // Automated runs keep the loop running even though the hidden window
      // never holds keyboard focus.
      if (!batchMode_ && app_->screen == Screen::Game) gameFocusLost(*app_);
      return;
    case SDL_EVENT_WILL_ENTER_BACKGROUND:
      onEnterBackground();
      return;
    case SDL_EVENT_DID_ENTER_FOREGROUND:
      onEnterForeground();
      return;
    case SDL_EVENT_TERMINATING:
      onTerminating();
      return;
#if defined(__APPLE__) && TARGET_OS_IPHONE
    // The queued window events mirror the watcher-only app events: SDL marks the window
    // minimized on resign-active and restored on become-active. Driving the same hooks from
    // them keeps the interface from staying suspended (or the ImGui viewport at zero size)
    // if one of the two delivery paths misses a transition, as Guided Access toggles can.
    case SDL_EVENT_WINDOW_MINIMIZED:
      onEnterBackground();
      return;
    case SDL_EVENT_WINDOW_RESTORED:
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
      onEnterForeground();
      return;
#endif
    default: break;
  }
}

void Application::handleKeyDown(const SDL_Event& event) {
  const SDL_Keycode key = event.key.key;
  if (key == SDLK_AC_BACK && app_->screen == Screen::Detail && closeDetailSettings()) return;
  if (key == SDLK_F11) {
    const SDL_WindowFlags flags = SDL_GetWindowFlags(window_);
    SDL_SetWindowFullscreen(window_, (flags & SDL_WINDOW_FULLSCREEN) == 0);
    return;
  }
  if (key == SDLK_F3 && app_->screen == Screen::Game) {
    app_->game.debugOverlay = !app_->game.debugOverlay;
    return;
  }
  if (key == SDLK_ESCAPE) {
    switch (app_->screen) {
      case Screen::Game: gameTogglePause(*app_); break;
      case Screen::Settings: {
        const Screen target = app_->settingsReturn;
        commitSettings(*app_);
        navigateTo(*app_, target == Screen::Game ? Screen::Home : target);
        break;
      }
      case Screen::Calibration: break; // Handled by the screen itself.
      case Screen::Library: navigateTo(*app_, Screen::Home); break;
      case Screen::Detail:
        if (!closeDetailSettings()) navigateTo(*app_, Screen::Library);
        break;
      case Screen::Result: gameQuitToMenu(*app_); break;
      default: break;
    }
    return;
  }
  if (key == SDLK_F5 && app_->screen == Screen::Game) {
    gameRestart(*app_);
  }
}

void Application::syncWindowMetrics() {
  if (window_ == nullptr || app_ == nullptr) return;
  int width = 0;
  int height = 0;
  SDL_GetWindowSize(window_, &width, &height);
  app_->windowWidth = std::max(1, width);
  app_->windowHeight = std::max(1, height);
  int drawableWidth = 0;
  int drawableHeight = 0;
  SDL_GetWindowSizeInPixels(window_, &drawableWidth, &drawableHeight);
  app_->drawableWidth = std::max(1, drawableWidth);
  app_->drawableHeight = std::max(1, drawableHeight);
  app_->displayDpi = displayDpi_;
  if (drawableWidth != lastDrawableWidth_ || drawableHeight != lastDrawableHeight_) {
    lastDrawableWidth_ = drawableWidth;
    lastDrawableHeight_ = drawableHeight;
    if (renderer_ != nullptr) {
      renderer_->resize(app_->drawableWidth, app_->drawableHeight);
    }
  }
}

void Application::updateAudioFromSettings() {
  if (audio_ == nullptr || app_ == nullptr) return;
  audio_->setVolume(app_->settings.musicVolume);
  audio_->setSoundEffectVolume(app_->settings.soundEffectVolume);
  audio_->setMusicLooping(false);
  audio_->setLowPassEnabled(false);
}

void Application::shutdown() noexcept {
#if (defined(__APPLE__) && TARGET_OS_IPHONE) || defined(__OHOS__)
  SDL_RemoveEventWatch(mobileLifecycleWatch, this);
#endif
  ui::fontCache().shutdown();
  if (context_ != nullptr) shutdownGpuTimer();
  if (app_ != nullptr) {
    app_->quitRequested = true;
    commitSettings(*app_);
    app_->textures.reset();
    app_->audio = nullptr;
    app_->renderer = nullptr;
    app_.reset();
  }
  if (renderer_ != nullptr) {
    if (context_ != nullptr) renderer_->shutdown();
    renderer_.reset();
  }
  ui::setBackdropSuppressed(false);
  if (backdrop_ != nullptr) {
    if (context_ != nullptr) backdrop_->release();
    backdrop_.reset();
  }
  if (audio_ != nullptr) {
    audio_->shutdown();
    audio_.reset();
  }
  if (imguiReady_) {
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    imguiReady_ = false;
  }
  if (context_ != nullptr) {
    SDL_GL_DestroyContext(context_);
    context_ = nullptr;
  }
  if (window_ != nullptr) {
    SDL_DestroyWindow(window_);
    window_ = nullptr;
  }
  SDL_Quit();
}

} // namespace rechigros::app
