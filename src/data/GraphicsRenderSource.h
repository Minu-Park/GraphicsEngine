#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

struct GraphicsRenderRevision
{
    std::uint64_t generation = 0;
    std::uint64_t sequence = 0;

    friend constexpr bool operator==(GraphicsRenderRevision lhs, GraphicsRenderRevision rhs) noexcept
    {
        return lhs.generation == rhs.generation && lhs.sequence == rhs.sequence;
    }
};

/**
 * An immutable source packet shared by presentation consumers.
 *
 * The source ID scopes the revision; generation changes on source replacement
 * or retirement, while sequence is a data revision within one generation.
 * This packet does not schedule presentation, own selection, or report paint.
 *
 * Existing resource descriptors carry identity and registration. Images are
 * top-left row-major with explicit byte stride and pixel format. Ranges retain
 * calibration, validity and physical-coordinate access. Point and mesh data
 * retain XYZ and coordinate unit (and triangle indices for meshes) in their
 * source coordinate system. Nothing here changes units, projects geometry,
 * recolors pixels, uploads to a GPU, or chooses a display resource.
 *
 * Copy the packet or frame to retain it across asynchronous reads. Resource
 * views and their span data are borrowed from the retained immutable frame.
 */
class GraphicsRenderSource final
{
public:
    static constexpr unsigned contractVersion = 1;

    [[nodiscard]] static std::optional<GraphicsRenderSource> make(
        std::string sourceId, GraphicsRenderRevision revision, GraphicsFrame frame)
    {
        if (sourceId.empty() || !revision.generation || !frame.isValid())
            return std::nullopt;
        return GraphicsRenderSource(std::move(sourceId), revision, std::move(frame));
    }

    [[nodiscard]] const std::string& sourceId() const noexcept { return m_sourceId; }
    [[nodiscard]] GraphicsRenderRevision revision() const noexcept { return m_revision; }
    [[nodiscard]] const GraphicsFrame& frame() const noexcept { return m_frame; }
    [[nodiscard]] auto images() const noexcept { return m_frame.images(); }
    [[nodiscard]] auto ranges() const noexcept { return m_frame.ranges(); }
    [[nodiscard]] auto pointClouds() const noexcept { return m_frame.pointClouds(); }
    [[nodiscard]] auto surfaces() const noexcept { return m_frame.surfaces(); }

private:
    GraphicsRenderSource(std::string sourceId, GraphicsRenderRevision revision, GraphicsFrame frame)
        : m_sourceId(std::move(sourceId)), m_revision(revision), m_frame(std::move(frame))
    {
    }

    std::string m_sourceId;
    GraphicsRenderRevision m_revision;
    GraphicsFrame m_frame;
};
