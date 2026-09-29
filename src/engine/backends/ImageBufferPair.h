#pragma once

/**
 * @file ImageBufferPair.h
 * @brief Two alternating output images for per-frame display conversions.
 */

#include <QImage>
#include <QSize>

#include <array>
#include <cstddef>

/**
 * @brief Hands out a writable output image without copying a returned one.
 *
 * @details A converter writes each frame into one of two buffers and returns a
 * shallow QImage copy of it. While a consumer keeps only the latest result, the
 * other buffer is unshared, so writing it needs no copy. If both buffers are
 * still shared, the chosen one is detached so an image already returned never
 * changes. Not thread-safe; use one pair per converter.
 */
class ImageBufferPair final
{
public:
    /**
     * @brief Returns an unshared buffer of the requested size and format.
     * @return A detached image whose previous contents are unspecified.
     */
    [[nodiscard]] QImage& acquire(const QSize& size, const QImage::Format format)
    {
        std::size_t slot = m_next;
        // Prefer a buffer that must be reallocated or that no result references.
        for (std::size_t attempt = 0; attempt < m_buffers.size(); ++attempt)
        {
            const std::size_t candidate = (m_next + attempt) % m_buffers.size();
            const QImage& image = m_buffers[candidate];
            if (image.size() != size || image.format() != format || image.isDetached())
            {
                slot = candidate;
                break;
            }
        }
        m_next = (slot + 1U) % m_buffers.size();

        QImage& buffer = m_buffers[slot];
        if (buffer.size() != size || buffer.format() != format)
        {
            buffer = QImage(size, format);
        }
        buffer.detach();
        return buffer;
    }

    /** Releases both buffers. */
    void clear()
    {
        m_buffers = {};
        m_next = 0U;
    }

private:
    std::array<QImage, 2> m_buffers;
    std::size_t m_next = 0U;
};
