#pragma once

#include "graphics/data/GraphicsRainbowRange.h"
#include "graphics/data/MeasurementIdentity.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

/** What a color scale shows. */
struct ColorQuantity
{
    RainbowRangeKey key = RainbowRangeKey::Height;
    /** The name of a named scalar field, empty for the other quantities. */
    std::string scalarField;
    /** What the numbers mean. */
    MeasurementFieldIdentity field;
};

/**
 * @brief The range of the first frame of each quantity, for `ScalarRangeMode::FirstFrame`.
 * @details A frame that lacks the selected quantity shows another one, which has its own range. Numbers with another
 *          meaning are another quantity too, also under the same name: a range in mm says nothing about values in %, and
 *          one of 8-bit codes nothing about 16-bit codes. A quantity that returns finds its range again.
 */
template <typename Range>
class FirstRanges
{
public:
    /** The range of `quantity`, or null if none was kept. */
    [[nodiscard]] const Range* find(const ColorQuantity& quantity) const
    {
        const auto entry = std::find_if(m_entries.begin(), m_entries.end(), [&](const auto& kept) {
            return kept.first.key == quantity.key && kept.first.scalarField == quantity.scalarField
                && sameMeasurementScale(kept.first.field, quantity.field);
        });
        return entry != m_entries.end() ? &entry->second : nullptr;
    }

    /** Keeps `range` if `quantity` has none yet. */
    void keep(ColorQuantity quantity, const Range& range)
    {
        if (!find(quantity)) m_entries.emplace_back(std::move(quantity), range);
    }

    void clear() noexcept { m_entries.clear(); }
    [[nodiscard]] std::size_t size() const noexcept { return m_entries.size(); }

private:
    std::vector<std::pair<ColorQuantity, Range>> m_entries;
};
