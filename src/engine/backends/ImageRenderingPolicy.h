#pragma once

#include <QSize>

#include <cstdint>

namespace ImageRenderingPolicy
{
enum class Path { DirectView, FullFrame, FitSampling, NativeTile };

struct Profile
{
    double guiSetupMs;
    double guiMsPerMegapixel;
    double tileLeadSetupMs;
    double tileMsPerMegapixel;
    double fullMsPerMegapixel;
    double enterMarginMs;
    double retainMarginMs;
    bool unpackedMono;
};

// Cocoa at DPR 2, Qt 6.12, 15-core M5 Pro, Release with OpenMP.
// The fitted quantities are GUI submit p95 and (tile - full) presented p95.
inline constexpr Profile kBayerRG8{0.1443, 0.11216, 0.3396, 1.8009, 0.08616, 1.35, 1.30, false};
inline constexpr Profile kMono12Packed{0.3314, 0.23109, 0.2714, 2.4689, 0.20948, 2.10, 1.90, true};

struct Work
{
    QSize sourceSize;
    QSize tileSize;
    const Profile* profile = nullptr;
    bool fit = false;
    bool fitDownsamples = false;
    bool directView = false;
    bool tileSupported = false;
    bool retainingFullFrame = false;
};

[[nodiscard]] inline std::uint64_t pixelCount(const QSize size)
{
    return size.isEmpty() ? 0 : std::uint64_t(size.width()) * std::uint64_t(size.height());
}

[[nodiscard]] inline bool fullFrameFits(const QSize size, const Profile& profile)
{
    const auto pixels = pixelCount(size);
    if (pixels == 0)
        return false;

    // Budget two frames of conversion storage, including the 16-bit unpacked
    // source and 8-bit window for packed Mono. Qt rounds each row to 4 bytes.
    constexpr std::uint64_t kConversionBudget = 24ULL * 1024 * 1024;
    const auto alignedRow = [](std::uint64_t bytes) { return (bytes + 3) & ~std::uint64_t{3}; };
    const auto width = std::uint64_t(size.width());
    const auto row = profile.unpackedMono
        ? alignedRow(width * 2) + alignedRow(width)
        : alignedRow(width * 3);
    return std::uint64_t(size.height()) <= kConversionBudget / 2 / row
        && profile.guiSetupMs + profile.guiMsPerMegapixel * (double(pixels) / 1e6) <= 1.0;
}

[[nodiscard]] inline Path choose(const Work& work)
{
    if (work.fit && work.fitDownsamples)
        return Path::FitSampling;
    if (work.directView)
        return Path::DirectView;
    if (work.fit || !work.tileSupported)
        return Path::FullFrame;
    if (!work.profile || !fullFrameFits(work.sourceSize, *work.profile)
        || work.tileSize.isEmpty()
        || work.tileSize.boundedTo(work.sourceSize) != work.tileSize)
        return Path::NativeTile;

    const Profile& profile = *work.profile;
    const auto fullMP = double(pixelCount(work.sourceSize)) / 1e6;
    const auto tileMP = double(pixelCount(work.tileSize)) / 1e6;
    const double advantage = profile.tileLeadSetupMs
        + profile.tileMsPerMegapixel * tileMP - profile.fullMsPerMegapixel * fullMP;
    const double margin = work.retainingFullFrame ? profile.retainMarginMs : profile.enterMarginMs;
    return advantage >= margin ? Path::FullFrame : Path::NativeTile;
}
}
