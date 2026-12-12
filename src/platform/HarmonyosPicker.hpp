#pragma once

#include <filesystem>

namespace rechigros::platform::harmony {

// True once ArkTS has installed the picker callback through the NAPI module. Calls made
// before that point cannot show a dialog and return no path.
[[nodiscard]] bool pickerAvailable() noexcept;

// Asks ArkTS to show the document picker for one kind of import and waits for the answer.
// `kind` selects the file filters ("chart", "package", "audio", "image", "replay", "skin").
// Returns the sandbox copy ArkTS wrote below the application cache, or an empty path when the
// dialog was cancelled or the bridge is not installed.
[[nodiscard]] std::filesystem::path pickDocument(const char* kind);

} // namespace rechigros::platform::harmony
