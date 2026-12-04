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

// One profile per format applies on every platform. Release builds with
// OpenMP and Qt 6.12 were measured on a 15-core Apple M5 Pro (Cocoa, DPR 2)
// and a 12-core Intel i7-12700KF (Windows 11, DPR 1).
// - GUI submit p95 (setup, ms/MP) takes the larger of the two fits for each
//   term. For 8-bit Bayer both terms are the Windows fit. For packed Mono12
//   the setup term is the M5 Pro fit and the per-MP term the Windows fit of
//   the grouped unpack with pooled output.
// - The (tile - full) presented p95 terms and margins are the M5 Pro fit.
//   The Windows full-frame advantage was larger in every measured case, so
//   these terms are the conservative choice.
inline constexpr Profile kBayer8{0.15, 0.217, 0.3396, 1.8009, 0.08616, 1.35, 1.30, false};
inline constexpr Profile kMono12Packed{0.3314, 0.292, 0.2714, 2.4689, 0.20948, 2.10, 1.90, true};

/** Storage budget for two frames of adaptive full-frame conversion output. */
inline constexpr std::uint64_t kConversionBudgetBytes = 24ULL * 1024 * 1024;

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
    const auto alignedRow = [](std::uint64_t bytes) { return (bytes + 3) & ~std::uint64_t{3}; };
    const auto width = std::uint64_t(size.width());
    const auto row = profile.unpackedMono
        ? alignedRow(width * 2) + alignedRow(width)
        : alignedRow(width * 3);
    return std::uint64_t(size.height()) <= kConversionBudgetBytes / 2 / row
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
