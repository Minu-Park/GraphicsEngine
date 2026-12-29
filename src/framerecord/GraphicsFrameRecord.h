#pragma once

/**
 * @file GraphicsFrameRecord.h
 * @brief A GraphicsFrame as a tagged record, for a module or a process with another version of the frame types.
 *
 * The record holds everything of the frame except the samples. It names the place of each sample array as a storage
 * index and an offset; both sides must know the same storages. docs/architecture/frame-record.md of the GraphicsEngine
 * repository lists the fields.
 */

#include "engine/GraphicsFrameInternals.h"

#include <cstddef>
#include <cstdint>
#include <vector>

/** @brief The place of a sample array. */
struct GraphicsStoragePlace
{
    std::uint32_t storage = 0;
    std::uint64_t offset = 0;
};

/** @brief Tells the writer of a record where samples lie. */
class GraphicsSampleLocator
{
public:
    virtual ~GraphicsSampleLocator() = default;
    [[nodiscard]] virtual GraphicsResult<GraphicsStoragePlace> locate(
        const void* data, std::size_t bytes, std::size_t alignment) const noexcept = 0;
};

/** @brief Gives the reader the samples at a place with the requested alignment, or refuses it.
 * The reader checks the returned span against that requirement, including original byte parts
 * referenced by a typed view.
 */
class GraphicsSampleProvider
{
public:
    virtual ~GraphicsSampleProvider() = default;
    [[nodiscard]] virtual GraphicsResult<GraphicsSpan<std::uint8_t>> samples(
        const GraphicsStoragePlace& place, std::uint64_t bytes, std::size_t alignment) const noexcept = 0;
};

/**
 * @brief Appends the record of @p frame and returns its size. A refused frame leaves @p output as it was.
 *
 * It refuses a frame with a text that is not UTF-8 or too long, because no reader would take it.
 */
[[nodiscard]] GraphicsResult<std::size_t> writeGraphicsFrameRecord(
    const GraphicsFrame& frame, const GraphicsSampleLocator& locator, std::vector<std::uint8_t>& output);

/**
 * @brief Publishes the frame of a record on @p context. Its samples are those of @p provider, not copies.
 *
 * All @p size bytes must belong to the record. The content comes from the pool of the context.
 */
[[nodiscard]] GraphicsResult<GraphicsFrame> readGraphicsFrameRecord(
    const void* data, std::size_t size, const GraphicsSampleProvider& provider, GraphicsFrameContext& context);

/**
 * @brief Applies every rule of readGraphicsFrameRecord() except those that need the samples themselves.
 *
 * The provider may return addresses that cannot be read. The rule left out is that the triangles of a surface refer to
 * existing points.
 */
[[nodiscard]] GraphicsFrameError checkGraphicsFrameRecord(
    const void* data, std::size_t size, const GraphicsSampleProvider& provider, GraphicsFrameContext& context);

/** Writes the canonical source layout record, without storage references or sample bytes. */
[[nodiscard]] GraphicsResult<std::size_t> writeGraphicsSampleLayoutRecord(
    const GraphicsSampleComponentLayout& layout, std::vector<std::uint8_t>& output);

/** Reads the same layout record used inside frame records. The caller supplies the actual part spans. */
[[nodiscard]] GraphicsResult<GraphicsSampleComponentLayout> readGraphicsSampleLayoutRecord(
    const void* data, std::size_t size);

/**
 * Writes a Range, a point cloud or a surface as frame records hold it: its description and the channels that it refers
 * to. None of them has samples of its own, so the record is complete without the storages of a frame.
 */
template <typename Payload>
[[nodiscard]] GraphicsResult<std::size_t> writeGraphicsPayloadRecord(
    const Payload& payload, std::vector<std::uint8_t>& output);

/** Reads the same record. Only the frame can check that the channels exist. */
template <typename Payload>
[[nodiscard]] GraphicsResult<Payload> readGraphicsPayloadRecord(const void* data, std::size_t size);

/** Source relationships decoded independently of the containing resource descriptor. */
struct GraphicsSourceRelationsRecord
{
    std::vector<GraphicsSampleAlias> sampleAliases;
    std::vector<GraphicsSourceReference> derivedFromSources;
};

/** Encodes the same typed aliases and derived source references as a self-contained container record. */
[[nodiscard]] GraphicsResult<std::size_t> writeGraphicsSourceRelationsRecord(
    const GraphicsResourceDescriptor& descriptor, std::vector<std::uint8_t>& output);
[[nodiscard]] GraphicsResult<GraphicsSourceRelationsRecord> readGraphicsSourceRelationsRecord(
    const void* data, std::size_t size);

/** Maximum canonical coverage record size, including optional wrapper and nested fields.
 * A tagged field header is 8 bytes and a numeric field is 16 bytes including its header.
 * Reserve the wrapper, schema, optional part, complete flag and five fields per region.
 */
inline constexpr std::size_t kGraphicsRasterCoverageRecordMaximumBytes =
    8U + 16U + 24U + 16U + (8U + 5U * 16U) * GraphicsRasterCoverageReport::kMaximumRegions;

/** Standalone optional coverage record; no sample locations or bytes. */
[[nodiscard]] GraphicsResult<std::size_t> writeGraphicsRasterCoverageRecord(
    const std::optional<GraphicsRasterCoverageReport>& coverage, std::vector<std::uint8_t>& output);

/** Reads the same value. Absence is retained and is not explicit complete coverage. */
[[nodiscard]] GraphicsResult<std::optional<GraphicsRasterCoverageReport>> readGraphicsRasterCoverageRecord(
    const void* data, std::size_t size);
