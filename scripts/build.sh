#!/usr/bin/env bash
# Native build entry point for Linux, WSL and macOS.
set -euo pipefail

ROOT=$(CDPATH= cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
HOST=$(uname -s)
TARGET=desktop
CONFIGURATION=Release
JOBS=${RECHIGROS_JOBS:-2}
SKIP_TESTS=false
PROXY=${RECHIGROS_PROXY:-${HTTPS_PROXY:-${https_proxy:-}}}
POSITIONAL=0

fail() { printf 'Build failed: %s\n' "$*" >&2; exit 1; }
step() { printf '\n==> %s\n' "$*"; }
usage() {
    printf '%s\n' 'Usage: ./build.sh [desktop|core|android|ios|all|clean] [Release|Debug|RelWithDebInfo|MinSizeRel]' \
        '       [-Target target] [-Configuration configuration] [-Jobs count] [-SkipTests] [-Proxy URL]'
}

while (($#)); do
    case "$1" in
        -Target|--target) (($# >= 2)) || fail 'Missing target'; TARGET=$2; shift 2 ;;
        -Configuration|--configuration) (($# >= 2)) || fail 'Missing configuration'; CONFIGURATION=$2; shift 2 ;;
        -Jobs|--jobs|-j) (($# >= 2)) || fail 'Missing job count'; JOBS=$2; shift 2 ;;
        -Proxy|--proxy) (($# >= 2)) || fail 'Missing proxy URL'; PROXY=$2; shift 2 ;;
        -SkipTests|--skip-tests) SKIP_TESTS=true; shift ;;
        -h|--help) usage; exit 0 ;;
        -*) fail "Unknown option: $1" ;;
        *)
            case "$POSITIONAL" in
                0) TARGET=$1 ;;
                1) CONFIGURATION=$1 ;;
                *) fail "Unexpected argument: $1" ;;
            esac
            POSITIONAL=$((POSITIONAL + 1)); shift ;;
    esac
done
case "$TARGET" in desktop|core|android|ios|all|clean) ;; *) fail "Unknown target: $TARGET" ;; esac
case "$CONFIGURATION" in Release|Debug|RelWithDebInfo|MinSizeRel) ;; *) fail "Unknown configuration: $CONFIGURATION" ;; esac
[[ "$JOBS" =~ ^[1-9][0-9]*$ ]] || fail 'Jobs must be a positive integer'
case "$HOST" in Linux) HOST_TAG=linux ;; Darwin) HOST_TAG=macos ;; *) fail "Unsupported native build host: $HOST" ;; esac

export PATH="$HOME/.local/bin:/usr/local/bin:/usr/bin:/bin:$PATH"
if [[ -z "$PROXY" && "$(uname -r)" == *microsoft* ]]; then PROXY=http://127.0.0.1:7899; fi
if [[ -n "$PROXY" ]]; then
    export HTTPS_PROXY="$PROXY" HTTP_PROXY="$PROXY" https_proxy="$PROXY" http_proxy="$PROXY"
fi
BUILD_ROOT=${RECHIGROS_BUILD_ROOT:-$ROOT/build/$HOST_TAG}
BUILD_ROOT=$(realpath -m "$BUILD_ROOT" 2>/dev/null || printf '%s' "$BUILD_ROOT")
[[ -n "$BUILD_ROOT" && "$BUILD_ROOT" != / && "$BUILD_ROOT" != "$ROOT" && "$BUILD_ROOT" != "$HOME" ]] || fail 'Choose a dedicated build output directory'
MARKER=$BUILD_ROOT/.rechigros-build-root
if [[ "$TARGET" == clean ]]; then
    [[ -f "$MARKER" && "$(<"$MARKER")" == "$ROOT" ]] || fail "Not a build directory owned by this project: $BUILD_ROOT"
    step "Cleaning $BUILD_ROOT"
    rm -rf -- "$BUILD_ROOT"
    exit 0
fi
mkdir -p "$BUILD_ROOT"
if [[ -f "$MARKER" && "$(<"$MARKER")" != "$ROOT" ]]; then fail "Build directory belongs to another checkout: $BUILD_ROOT"; fi
printf '%s\n' "$ROOT" > "$MARKER"
CONFIG_TAG=$(printf '%s' "$CONFIGURATION" | tr '[:upper:]' '[:lower:]')
CMAKE=${RECHIGROS_CMAKE:-$(command -v cmake || true)}
NINJA=${RECHIGROS_NINJA:-$(command -v ninja || true)}
[[ -x "$CMAKE" ]] || fail 'CMake was not found; set RECHIGROS_CMAKE'
[[ -x "$NINJA" ]] || fail 'Ninja was not found; set RECHIGROS_NINJA'
SDL_SOURCE=$ROOT/third_party/SDL3-3.4.20
NDK_VERSION=27.0.12077973
SDK_CMAKE_VERSION=3.22.1

ensure_sdl() {
    local header=$SDL_SOURCE/include/SDL3/SDL_version.h
    if [[ -f "$header" && -f "$SDL_SOURCE/CMakeLists.txt" ]]; then
        grep -Eq '^#define SDL_MAJOR_VERSION[[:space:]]+3$' "$header" &&
            grep -Eq '^#define SDL_MINOR_VERSION[[:space:]]+4$' "$header" &&
            grep -Eq '^#define SDL_MICRO_VERSION[[:space:]]+20$' "$header" || fail "Unexpected SDL version at $SDL_SOURCE"
        return
    fi
    [[ ! -e "$SDL_SOURCE" ]] || fail "Incomplete SDL source directory: $SDL_SOURCE"
    step 'Downloading verified SDL3 source'
    mkdir -p "$ROOT/third_party"
    local staging archive actual
    staging=$(mktemp -d "$ROOT/third_party/.sdl-download.XXXXXX")
    archive=$staging/SDL3-3.4.20.tar.gz
    curl --fail --location --retry 2 'https://github.com/libsdl-org/SDL/releases/download/release-3.4.20/SDL3-3.4.20.tar.gz' --output "$archive"
    if command -v sha256sum >/dev/null; then actual=$(sha256sum "$archive"); else actual=$(shasum -a 256 "$archive"); fi
    actual=${actual%% *}
    [[ "$actual" == f3bb06f55bed9557227a700af2ea62e49497ebdf58037732a731a5fb3ef8581f ]] || fail "SDL3 checksum mismatch: $archive"
    tar -xzf "$archive" -C "$staging"
    [[ -f "$staging/SDL3-3.4.20/CMakeLists.txt" ]] || fail "Unexpected SDL archive layout: $staging"
    mv -- "$staging/SDL3-3.4.20" "$SDL_SOURCE"
    rm -rf -- "$staging"
}

find_sdk() {
    SDK_ROOT=
    local candidate
    for candidate in "${ANDROID_SDK_ROOT:-}" "${ANDROID_HOME:-}" "$HOME/android-sdk" "$HOME/Android/Sdk" "$HOME/Library/Android/sdk"; do
        if [[ -n "$candidate" && -d "$candidate/platforms" ]]; then SDK_ROOT=$candidate; break; fi
    done
    [[ -n "$SDK_ROOT" ]] || fail 'Android SDK was not found; set ANDROID_SDK_ROOT'
    export ANDROID_SDK_ROOT="$SDK_ROOT" ANDROID_HOME="$SDK_ROOT"
    NDK_ROOT=${RECHIGROS_NDK:-$SDK_ROOT/ndk/$NDK_VERSION}
    [[ -f "$NDK_ROOT/build/cmake/android.toolchain.cmake" ]] || fail "Install ndk;$NDK_VERSION in $SDK_ROOT, or set RECHIGROS_NDK"
}

find_java() {
    local candidate version
    local candidates=("${RECHIGROS_JAVA_HOME:-}" /usr/lib/jvm/java-17-openjdk-amd64 /usr/lib/jvm/java-17-openjdk-arm64 "${JAVA_HOME:-}")
    if [[ "$HOST" == Darwin ]]; then candidates+=("$(/usr/libexec/java_home -v 17 2>/dev/null || true)"); fi
    for candidate in "${candidates[@]}"; do
        [[ -n "$candidate" && -x "$candidate/bin/java" && -x "$candidate/bin/javac" ]] || continue
        version=$("$candidate/bin/java" -version 2>&1)
        if [[ "$version" =~ version[[:space:]]+\"([0-9]+) ]]; then
            if ((BASH_REMATCH[1] >= 17 && BASH_REMATCH[1] <= 23)); then
                export JAVA_HOME="$candidate"
                export PATH="$JAVA_HOME/bin:$PATH"
                return
            fi
        fi
    done
    fail 'Gradle 8.13 needs a supported JDK (17–23); install JDK 17 or set RECHIGROS_JAVA_HOME'
}

build_desktop() {
    step "Desktop $CONFIGURATION ($HOST_TAG)"
    ensure_sdl
    local directory=$BUILD_ROOT/desktop-$CONFIG_TAG
    "$CMAKE" -S "$ROOT" -B "$directory" -G Ninja -DCMAKE_BUILD_TYPE="$CONFIGURATION" \
        -DCMAKE_MAKE_PROGRAM="$NINJA" -DRECHIGROS_SDL_SOURCE="$SDL_SOURCE" \
        -DRECHIGROS_BUILD_TESTS=ON -DRECHIGROS_WITH_OMVC=ON
    "$CMAKE" --build "$directory" --parallel "$JOBS"
    if [[ "$SKIP_TESTS" == false ]]; then
        local ctest
        ctest=$(dirname -- "$CMAKE")/ctest
        [[ -x "$ctest" ]] || ctest=$(command -v ctest || true)
        [[ -x "$ctest" ]] || fail 'CTest was not found'
        "$ctest" --test-dir "$directory" --output-on-failure
    fi
    printf 'Application: %s/src/app/ReChigros\n' "$directory"
}

build_core() {
    step "Core $CONFIGURATION (Android x86_64)"
    find_sdk
    local directory=$BUILD_ROOT/android-core-$CONFIG_TAG
    "$CMAKE" -S "$ROOT" -B "$directory" -G Ninja -DCMAKE_BUILD_TYPE="$CONFIGURATION" \
        -DCMAKE_MAKE_PROGRAM="$NINJA" -DCMAKE_TOOLCHAIN_FILE="$NDK_ROOT/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI=x86_64 -DANDROID_PLATFORM=android-24 -DANDROID_STL=c++_shared \
        -DRECHIGROS_BUILD_APP=OFF -DRECHIGROS_BUILD_TESTS=OFF
    "$CMAKE" --build "$directory" --target rechigros_core --parallel "$JOBS"
}

groovy_path() {
    local value=$1
    value=${value//\\/\\\\}
    value=${value//\'/\\\'}
    printf '%s' "$value"
}

build_android() {
    step "Android $CONFIGURATION ($HOST_TAG)"
    [[ "$CONFIGURATION" == Release || "$CONFIGURATION" == Debug ]] || fail 'Android supports Release or Debug'
    ensure_sdl
    find_sdk
    find_java
    [[ -x "$SDK_ROOT/cmake/$SDK_CMAKE_VERSION/bin/cmake" ]] || fail "Install cmake;$SDK_CMAKE_VERSION in $SDK_ROOT"
    local project=$ROOT/platform/android
    local workspace=$BUILD_ROOT/android/gradle
    mkdir -p "$workspace"
    # The SDK locator reads the root project's local.properties. Keeping a separate root
    # lets Windows and Linux share the application sources without rewriting each other's SDK.
    cp "$project/build.gradle" "$project/settings.gradle" "$project/gradle.properties" "$workspace/"
    {
        printf "\nproject(':app').projectDir = new File('%s')\n" "$(groovy_path "$project/app")"
        printf "gradle.beforeProject { p -> if (p.path == ':app') p.layout.buildDirectory.set(new File('%s')) }\n" \
            "$(groovy_path "$BUILD_ROOT/android/app")"
    } >> "$workspace/settings.gradle"
    printf 'sdk.dir=%s\n' "$SDK_ROOT" > "$workspace/local.properties"
    local arguments=(--project-dir "$workspace" --no-daemon --console=plain --max-workers "$JOBS"
        '-Dorg.gradle.jvmargs=-Xmx2g -Dfile.encoding=UTF-8'
        "-PrechigrosNativeBuildDir=$BUILD_ROOT/android/cxx"
        ":app:assemble$CONFIGURATION")
    if [[ -n "$PROXY" ]]; then
        local endpoint=${PROXY#*://} host port
        endpoint=${endpoint%%/*}
        host=${endpoint%:*}
        port=${endpoint##*:}
        [[ "$host" != "$port" && "$port" =~ ^[0-9]+$ ]] || fail 'Gradle proxy requires a host and port'
        arguments=("-Dhttp.proxyHost=$host" "-Dhttp.proxyPort=$port" "-Dhttps.proxyHost=$host" "-Dhttps.proxyPort=$port" "${arguments[@]}")
    fi
    sh "$project/gradlew" "${arguments[@]}"
    printf 'Package: %s/android/app/outputs/apk/%s/app-%s.apk\n' "$BUILD_ROOT" "$CONFIG_TAG" "$CONFIG_TAG"
}

build_ios() {
    [[ "$HOST" == Darwin ]] || fail 'The iOS target requires macOS and Xcode'
    step "iOS $CONFIGURATION"
    ensure_sdl
    local directory=$BUILD_ROOT/ios
    "$CMAKE" -S "$ROOT" -B "$directory" -G Xcode -DCMAKE_SYSTEM_NAME=iOS \
        -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0 -DCMAKE_OSX_ARCHITECTURES=arm64 \
        -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=NO -DRECHIGROS_BUILD_TESTS=OFF \
        -DRECHIGROS_SDL_SOURCE="$SDL_SOURCE"
    "$CMAKE" --build "$directory" --config "$CONFIGURATION" --parallel "$JOBS"
}

case "$TARGET" in
    desktop) build_desktop ;;
    core) build_core ;;
    android) build_android ;;
    ios) build_ios ;;
    all) build_desktop; build_core; build_android; if [[ "$HOST" == Darwin ]]; then build_ios; fi ;;
esac
printf '\nReChigros build finished: target=%s configuration=%s\n' "$TARGET" "$CONFIGURATION"
