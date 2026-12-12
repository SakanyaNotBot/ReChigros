#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace rechigros::chart {

[[nodiscard]] std::filesystem::path validatedRpePackRoot(const std::filesystem::path& chart,
    const std::filesystem::path& requestedRoot);
[[nodiscard]] std::filesystem::path rpeExtraFile(const std::filesystem::path& chart,
    const std::filesystem::path& packRoot = {});
[[nodiscard]] std::string rpeCompanionKey(const std::filesystem::path& chart,
    const std::filesystem::path& packRoot = {});

// Existing pack-relative files needed by a loose RPE chart, including skin channels and
// the resources referenced by its companion documents and shader sources.
[[nodiscard]] std::vector<std::filesystem::path> collectRpeAssets(
    const std::filesystem::path& chart);

} // namespace rechigros::chart
