#include "ImageViewWidget.h"

#include "ImageOverlayScrollBarController.h"
#include "LineProfileOverlayController.h"

#include <QAction>
#include <QColor>
#include <QContextMenuEvent>
#include <QCursor>
#include <QDebug>
#include <QElapsedTimer>
#include <QFrame>
#include <QGraphicsItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QHBoxLayout>
#include <QIcon>
#include <QLoggingCategory>
#include <QMouseEvent>
#include <QOpenGLBuffer>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLVertexArrayObject>
#include <QOpenGLWidget>
#include <QPainter>
#include <QPaintDevice>
#include <QResizeEvent>
#include <QTimer>
#include <QString>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

namespace
{
Q_LOGGING_CATEGORY(lcImageWidgetPerf, "graphicsengine.image.widget.perf", QtWarningMsg)

constexpr qreal kMinZoomFactor = 0.05;
constexpr qreal kMaxZoomFactor = 64.0;
constexpr qreal kSceneEdgeEpsilon = 0.01;
constexpr qint64 kPointerUpdateIntervalMs = 100;

struct ImageWidgetPerfAggregate
{
    QElapsedTimer window;
    int count = 0;
    qint64 totalUpdateMs = 0;
    qint64 maxUpdateMs = 0;
};

void recordImageWidgetPerf(
    const qint64 updateMs,
    const QImage::Format format,
    const int width,
    const int height)
{
    static ImageWidgetPerfAggregate aggregate;
    if (!aggregate.window.isValid())
    {
        aggregate.window.start();
    }

    ++aggregate.count;
    aggregate.totalUpdateMs += updateMs;
    aggregate.maxUpdateMs = std::max(aggregate.maxUpdateMs, updateMs);

    if (aggregate.window.elapsed() < 1000)
    {
        return;
    }

    const double samples = static_cast<double>(aggregate.count);
    qCDebug(lcImageWidgetPerf).noquote()
        << QStringLiteral("samples=%1 avgGlItemUpdateMs=%2 maxGlItemUpdateMs=%3 format=%4 size=%5x%6")
               .arg(aggregate.count)
               .arg(aggregate.totalUpdateMs / samples, 0, 'f', 2)
               .arg(aggregate.maxUpdateMs)
               .arg(static_cast<int>(format))
               .arg(width)
               .arg(height);

    aggregate = {};
    aggregate.window.start();
}

struct DirectTextureSpec
{
    GLint internalFormat = 0;
    GLenum format = 0;
    GLenum type = 0;
    int bytesPerPixel = 0;
    bool mono = false;
    int bayerPattern = -1;
    int valueBitDepth = 0;
    bool packed = false;
    int packedComponents = 0;
    bool packedBgr = false;
};

[[nodiscard]] DirectTextureSpec directBayer8Spec(const int pattern)
{
    return DirectTextureSpec{GL_R8, GL_RED, GL_UNSIGNED_BYTE, 1, false, pattern, 8};
}

[[nodiscard]] DirectTextureSpec directPackedMonoSpec(const int bitDepth)
{
    return DirectTextureSpec{GL_R8, GL_RED, GL_UNSIGNED_BYTE, 0, true, -1, bitDepth, true, 1, false};
}

[[nodiscard]] DirectTextureSpec directPackedRgbSpec(
    const int bitDepth,
    const int components,
    const bool bgr)
{
    return DirectTextureSpec{GL_R8, GL_RED, GL_UNSIGNED_BYTE, 0, false, -1, bitDepth, true, components, bgr};
}

[[nodiscard]] DirectTextureSpec directPackedBayerSpec(const int pattern, const int bitDepth)
{
    return DirectTextureSpec{GL_R8, GL_RED, GL_UNSIGNED_BYTE, 0, false, pattern, bitDepth, true, 1, false};
}

[[nodiscard]] DirectTextureSpec directBayer16LaneSpec(const int pattern)
{
    return DirectTextureSpec{GL_R16, GL_RED, GL_UNSIGNED_SHORT, 2, false, pattern, 16};
}

[[nodiscard]] std::optional<DirectTextureSpec> directTextureSpec(
    const GraphicsImagePixelFormat format,
    const bool openGles)
{
    constexpr GLenum kGlBgr = 0x80E0;
    constexpr GLenum kGlBgra = 0x80E1;

    switch (format)
    {
    case GraphicsImagePixelFormat::Mono10Packed:
        return directPackedMonoSpec(10);
    case GraphicsImagePixelFormat::Mono12Packed:
        return directPackedMonoSpec(12);
    case GraphicsImagePixelFormat::Mono14Packed:
        return directPackedMonoSpec(14);
    case GraphicsImagePixelFormat::Mono8:
        return DirectTextureSpec{GL_R8, GL_RED, GL_UNSIGNED_BYTE, 1, true, -1, 8};
    case GraphicsImagePixelFormat::Mono16:
        return DirectTextureSpec{GL_R16, GL_RED, GL_UNSIGNED_SHORT, 2, true, -1, 16};
    case GraphicsImagePixelFormat::RGB24:
        return DirectTextureSpec{GL_RGB8, GL_RGB, GL_UNSIGNED_BYTE, 3, false, -1, 8};
    case GraphicsImagePixelFormat::RGBA32:
    case GraphicsImagePixelFormat::RGBX32:
        return DirectTextureSpec{GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 4, false, -1, 8};
    case GraphicsImagePixelFormat::RGB48:
        return DirectTextureSpec{GL_RGB16, GL_RGB, GL_UNSIGNED_SHORT, 6, false, -1, 16};
    case GraphicsImagePixelFormat::RGBA64:
    case GraphicsImagePixelFormat::RGBX64:
        return DirectTextureSpec{GL_RGBA16, GL_RGBA, GL_UNSIGNED_SHORT, 8, false, -1, 16};
    case GraphicsImagePixelFormat::RGB30:
    case GraphicsImagePixelFormat::RGB10Packed:
        return directPackedRgbSpec(10, 3, false);
    case GraphicsImagePixelFormat::RGB12Packed:
        return directPackedRgbSpec(12, 3, false);
    case GraphicsImagePixelFormat::RGB14Packed:
        return directPackedRgbSpec(14, 3, false);
    case GraphicsImagePixelFormat::BGR10Packed:
        return directPackedRgbSpec(10, 3, true);
    case GraphicsImagePixelFormat::BGR12Packed:
        return directPackedRgbSpec(12, 3, true);
    case GraphicsImagePixelFormat::BGR14Packed:
        return directPackedRgbSpec(14, 3, true);
    case GraphicsImagePixelFormat::RGBA10Packed:
    case GraphicsImagePixelFormat::RGBX10Packed:
        return directPackedRgbSpec(10, 4, false);
    case GraphicsImagePixelFormat::RGBA12Packed:
    case GraphicsImagePixelFormat::RGBX12Packed:
        return directPackedRgbSpec(12, 4, false);
    case GraphicsImagePixelFormat::RGBA14Packed:
    case GraphicsImagePixelFormat::RGBX14Packed:
        return directPackedRgbSpec(14, 4, false);
    case GraphicsImagePixelFormat::BGRA10Packed:
        return directPackedRgbSpec(10, 4, true);
    case GraphicsImagePixelFormat::BGRA12Packed:
        return directPackedRgbSpec(12, 4, true);
    case GraphicsImagePixelFormat::BGRA14Packed:
        return directPackedRgbSpec(14, 4, true);
    case GraphicsImagePixelFormat::BayerGR8:
        return directBayer8Spec(0);
    case GraphicsImagePixelFormat::BayerGR10:
        return directPackedBayerSpec(0, 10);
    case GraphicsImagePixelFormat::BayerGR12:
        return directPackedBayerSpec(0, 12);
    case GraphicsImagePixelFormat::BayerGR14:
        return directPackedBayerSpec(0, 14);
    case GraphicsImagePixelFormat::BayerGR16:
        return directBayer16LaneSpec(0);
    case GraphicsImagePixelFormat::BayerRG8:
        return directBayer8Spec(1);
    case GraphicsImagePixelFormat::BayerRG10:
        return directPackedBayerSpec(1, 10);
    case GraphicsImagePixelFormat::BayerRG12:
        return directPackedBayerSpec(1, 12);
    case GraphicsImagePixelFormat::BayerRG14:
        return directPackedBayerSpec(1, 14);
    case GraphicsImagePixelFormat::BayerRG16:
        return directBayer16LaneSpec(1);
    case GraphicsImagePixelFormat::BayerGB8:
        return directBayer8Spec(2);
    case GraphicsImagePixelFormat::BayerGB10:
        return directPackedBayerSpec(2, 10);
    case GraphicsImagePixelFormat::BayerGB12:
        return directPackedBayerSpec(2, 12);
    case GraphicsImagePixelFormat::BayerGB14:
        return directPackedBayerSpec(2, 14);
    case GraphicsImagePixelFormat::BayerGB16:
        return directBayer16LaneSpec(2);
    case GraphicsImagePixelFormat::BayerBG8:
        return directBayer8Spec(3);
    case GraphicsImagePixelFormat::BayerBG10:
        return directPackedBayerSpec(3, 10);
    case GraphicsImagePixelFormat::BayerBG12:
        return directPackedBayerSpec(3, 12);
    case GraphicsImagePixelFormat::BayerBG14:
        return directPackedBayerSpec(3, 14);
    case GraphicsImagePixelFormat::BayerBG16:
        return directBayer16LaneSpec(3);
    case GraphicsImagePixelFormat::BGR24:
        if (!openGles)
        {
            return DirectTextureSpec{GL_RGB8, kGlBgr, GL_UNSIGNED_BYTE, 3, false, -1, 8};
        }
        break;
    case GraphicsImagePixelFormat::BGRA32:
        if (!openGles)
        {
            return DirectTextureSpec{GL_RGBA8, kGlBgra, GL_UNSIGNED_BYTE, 4, false, -1, 8};
        }
        break;
    case GraphicsImagePixelFormat::BGR48:
        if (!openGles)
        {
            return DirectTextureSpec{GL_RGB16, kGlBgr, GL_UNSIGNED_SHORT, 6, false, -1, 16};
        }
        break;
    case GraphicsImagePixelFormat::BGRA64:
        if (!openGles)
        {
            return DirectTextureSpec{GL_RGBA16, kGlBgra, GL_UNSIGNED_SHORT, 8, false, -1, 16};
        }
        break;
    default:
        break;
    }
    return std::nullopt;
}

class ImageGraphicsItem final : public QGraphicsItem
{
public:
    QRectF boundingRect() const override
    {
        if (!m_displaySize.isValid())
        {
            return {};
        }
        return QRectF(0.0, 0.0, m_displaySize.width(), m_displaySize.height());
    }

    void setImage(const QImage& image)
    {
        prepareGeometryChange();
        m_image = image;
        m_nativeImage = {};
        m_displaySize = image.size();
        update();
    }

    void setImage(const GraphicsImage& image)
    {
        prepareGeometryChange();
        m_image = {};
        m_nativeImage = image;
        m_displaySize = QSize(image.width, image.height);
        update();
    }

    void setImage(const GraphicsImage& image, const QImage& fallbackImage)
    {
        prepareGeometryChange();
        m_image = fallbackImage;
        m_nativeImage = image;
        m_displaySize = image.isValid() ? QSize(image.width, image.height) : fallbackImage.size();
        update();
    }

    void paint(QPainter* painter, const QStyleOptionGraphicsItem*, QWidget*) override
    {
        if (m_displaySize.isEmpty())
        {
            return;
        }
        if (canPaintNativeYuv())
        {
            if (paintNativeYuv(painter))
            {
                return;
            }
        }
        if (canPaintNativeDirect())
        {
            if (paintNativeDirect(painter))
            {
                return;
            }
        }
        if (m_image.isNull())
        {
            return;
        }
        painter->drawImage(QPointF(0.0, 0.0), m_image);
    }

private:
    [[nodiscard]] bool canPaintNativeYuv() const noexcept
    {
        if (!m_nativeImage.isValid()
            || m_nativeImage.width <= 0
            || m_nativeImage.height <= 0
            || (m_nativeImage.width & 1) != 0
            || m_nativeImage.stride < m_nativeImage.width * 2)
        {
            return false;
        }

        return m_nativeImage.pixelFormat == GraphicsImagePixelFormat::YCbCr422_8
            || m_nativeImage.pixelFormat == GraphicsImagePixelFormat::YCbCr422_8_CbYCrY;
    }

    [[nodiscard]] bool canPaintNativeDirect() const noexcept
    {
        if (!m_nativeImage.isValid()
            || m_nativeImage.width <= 0
            || m_nativeImage.height <= 0)
        {
            return false;
        }
        const QOpenGLContext* context = QOpenGLContext::currentContext();
        const bool openGles = context != nullptr && context->isOpenGLES();
        const std::optional<DirectTextureSpec> spec =
            directTextureSpec(m_nativeImage.pixelFormat, openGles);
        if (!spec.has_value())
        {
            return false;
        }
        if (spec->packed)
        {
            const int requiredBits = m_nativeImage.width * spec->valueBitDepth * spec->packedComponents;
            return spec->valueBitDepth > 0
                && spec->packedComponents > 0
                && m_nativeImage.stride * 8 >= requiredBits;
        }
        return spec->bytesPerPixel > 0
            && m_nativeImage.stride == m_nativeImage.width * spec->bytesPerPixel;
    }

    [[nodiscard]] bool ensureYuvProgram()
    {
        if (m_yuvProgram)
        {
            return true;
        }

        m_yuvProgram = std::make_unique<QOpenGLShaderProgram>();
        static constexpr const char* kVertexShaderDesktop = R"(
            #version 150 core
            in vec2 position;
            in vec2 texCoord;
            out vec2 vTexCoord;
            void main()
            {
                vTexCoord = texCoord;
                gl_Position = vec4(position, 0.0, 1.0);
            }
        )";
        static constexpr const char* kFragmentShaderDesktop = R"(
            #version 150 core
            uniform sampler2D frameTexture;
            uniform float imageWidth;
            uniform float imageHeight;
            uniform bool cbFirst;
            in vec2 vTexCoord;
            out vec4 fragColor;

            vec3 ycbcrToRgb(float y, float cb, float cr)
            {
                float cbOffset = cb - 0.5;
                float crOffset = cr - 0.5;
                return clamp(vec3(
                    y + 1.402 * crOffset,
                    y - 0.344136 * cbOffset - 0.714136 * crOffset,
                    y + 1.772 * cbOffset), 0.0, 1.0);
            }

            void main()
            {
                int pixelX = clamp(int(floor(vTexCoord.x * imageWidth)), 0, int(imageWidth) - 1);
                int pixelY = clamp(int(floor(vTexCoord.y * imageHeight)), 0, int(imageHeight) - 1);
                int pairX = pixelX / 2;
                vec4 pair = texelFetch(frameTexture, ivec2(pairX, pixelY), 0);
                bool secondPixel = pixelX != pairX * 2;

                float y0 = cbFirst ? pair.g : pair.r;
                float cb = cbFirst ? pair.r : pair.g;
                float y1 = cbFirst ? pair.a : pair.b;
                float cr = cbFirst ? pair.b : pair.a;
                float y = secondPixel ? y1 : y0;
                fragColor = vec4(ycbcrToRgb(y, cb, cr), 1.0);
            }
        )";
        static constexpr const char* kVertexShaderGles = R"(
            #version 300 es
            in vec2 position;
            in vec2 texCoord;
            out vec2 vTexCoord;
            void main()
            {
                vTexCoord = texCoord;
                gl_Position = vec4(position, 0.0, 1.0);
            }
        )";
        static constexpr const char* kFragmentShaderGles = R"(
            #version 300 es
            precision highp float;
            uniform sampler2D frameTexture;
            uniform float imageWidth;
            uniform float imageHeight;
            uniform bool cbFirst;
            in vec2 vTexCoord;
            out vec4 fragColor;

            vec3 ycbcrToRgb(float y, float cb, float cr)
            {
                float cbOffset = cb - 0.5;
                float crOffset = cr - 0.5;
                return clamp(vec3(
                    y + 1.402 * crOffset,
                    y - 0.344136 * cbOffset - 0.714136 * crOffset,
                    y + 1.772 * cbOffset), 0.0, 1.0);
            }

            void main()
            {
                int pixelX = clamp(int(floor(vTexCoord.x * imageWidth)), 0, int(imageWidth) - 1);
                int pixelY = clamp(int(floor(vTexCoord.y * imageHeight)), 0, int(imageHeight) - 1);
                int pairX = pixelX / 2;
                vec4 pair = texelFetch(frameTexture, ivec2(pairX, pixelY), 0);
                bool secondPixel = pixelX != pairX * 2;

                float y0 = cbFirst ? pair.g : pair.r;
                float cb = cbFirst ? pair.r : pair.g;
                float y1 = cbFirst ? pair.a : pair.b;
                float cr = cbFirst ? pair.b : pair.a;
                float y = secondPixel ? y1 : y0;
                fragColor = vec4(ycbcrToRgb(y, cb, cr), 1.0);
            }
        )";

        QOpenGLContext* context = QOpenGLContext::currentContext();
        const bool gles = context != nullptr && context->isOpenGLES();
        const char* vertexShader = gles ? kVertexShaderGles : kVertexShaderDesktop;
        const char* fragmentShader = gles ? kFragmentShaderGles : kFragmentShaderDesktop;

        const bool ok =
            m_yuvProgram->addShaderFromSourceCode(QOpenGLShader::Vertex, vertexShader)
            && m_yuvProgram->addShaderFromSourceCode(QOpenGLShader::Fragment, fragmentShader)
            && m_yuvProgram->link();
        if (!ok)
        {
            qCWarning(lcImageWidgetPerf).noquote()
                << QStringLiteral("YUV shader failed: %1")
                       .arg(m_yuvProgram->log().trimmed());
            m_yuvProgram.reset();
        }
        return ok;
    }

    [[nodiscard]] bool ensureDirectProgram()
    {
        if (m_directProgram)
        {
            return true;
        }

        m_directProgram = std::make_unique<QOpenGLShaderProgram>();
        static constexpr const char* kVertexShaderDesktop = R"(
            #version 150 core
            in vec2 position;
            in vec2 texCoord;
            out vec2 vTexCoord;
            void main()
            {
                vTexCoord = texCoord;
                gl_Position = vec4(position, 0.0, 1.0);
            }
        )";
        static constexpr const char* kFragmentShaderDesktop = R"(
            #version 150 core
            uniform sampler2D frameTexture;
            uniform bool mono;
            uniform int bayerPattern;
            uniform float valueScale;
            uniform bool packedUpload;
            uniform int packedBitDepth;
            uniform int packedComponents;
            uniform bool packedBgr;
            uniform float packedTextureWidth;
            uniform float imageWidth;
            uniform float imageHeight;
            in vec2 vTexCoord;
            out vec4 fragColor;

            float byteAt(int byteIndex)
            {
                int x = byteIndex % int(packedTextureWidth);
                int y = byteIndex / int(packedTextureWidth);
                return texelFetch(frameTexture, ivec2(x, y), 0).r * 255.0;
            }

            float packedValueAt(ivec2 coord, int component)
            {
                int bitOffset = (coord.y * int(packedTextureWidth) * 8)
                    + coord.x * packedBitDepth * packedComponents
                    + component * packedBitDepth;
                float value = 0.0;
                float bitValue = 1.0;
                for (int bit = 0; bit < 16; ++bit) {
                    if (bit >= packedBitDepth) {
                        break;
                    }
                    int sourceBit = bitOffset + bit;
                    int byteIndex = sourceBit / 8;
                    int bitIndex = sourceBit - byteIndex * 8;
                    float currentByte = byteAt(byteIndex);
                    float setBit = mod(floor(currentByte / exp2(float(bitIndex))), 2.0);
                    value += setBit * bitValue;
                    bitValue *= 2.0;
                }
                return value / (exp2(float(packedBitDepth)) - 1.0);
            }

            float rawAt(ivec2 coord, ivec2 size)
            {
                ivec2 clampedCoord = clamp(coord, ivec2(0), size - ivec2(1));
                if (packedUpload) {
                    return packedValueAt(clampedCoord, 0);
                }
                return clamp(texelFetch(frameTexture, clampedCoord, 0).r * valueScale, 0.0, 1.0);
            }

            vec3 bayerPreviewRgb()
            {
                ivec2 imageSize = textureSize(frameTexture, 0);
                if (packedUpload) {
                    imageSize = ivec2(int(imageWidth), int(imageHeight));
                }
                ivec2 size = imageSize;
                ivec2 coord = clamp(ivec2(floor(vTexCoord * vec2(size))), ivec2(0), size - ivec2(1));
                ivec2 base = (coord / 2) * 2;
                float topLeft = rawAt(base, size);
                float topRight = rawAt(base + ivec2(1, 0), size);
                float bottomLeft = rawAt(base + ivec2(0, 1), size);
                float bottomRight = rawAt(base + ivec2(1, 1), size);

                if (bayerPattern == 0) {
                    return vec3(topRight, (topLeft + bottomRight) * 0.5, bottomLeft);
                }
                if (bayerPattern == 1) {
                    return vec3(topLeft, (topRight + bottomLeft) * 0.5, bottomRight);
                }
                if (bayerPattern == 2) {
                    return vec3(bottomLeft, (topLeft + bottomRight) * 0.5, topRight);
                }
                return vec3(bottomRight, (topRight + bottomLeft) * 0.5, topLeft);
            }

            void main()
            {
                if (packedUpload && bayerPattern < 0 && packedComponents >= 3) {
                    ivec2 size = textureSize(frameTexture, 0);
                    ivec2 coord = clamp(ivec2(floor(vTexCoord * vec2(imageWidth, float(size.y)))), ivec2(0), ivec2(int(imageWidth) - 1, size.y - 1));
                    float first = packedValueAt(coord, 0);
                    float green = packedValueAt(coord, 1);
                    float third = packedValueAt(coord, 2);
                    fragColor = packedBgr ? vec4(third, green, first, 1.0) : vec4(first, green, third, 1.0);
                    return;
                }
                if (packedUpload && bayerPattern < 0) {
                    ivec2 size = textureSize(frameTexture, 0);
                    ivec2 coord = clamp(ivec2(floor(vTexCoord * vec2(imageWidth, float(size.y)))), ivec2(0), ivec2(int(imageWidth) - 1, size.y - 1));
                    float value = packedValueAt(coord, 0);
                    fragColor = vec4(value, value, value, 1.0);
                    return;
                }
                vec4 sampleValue = texture(frameTexture, vTexCoord);
                fragColor = mono
                    ? vec4(clamp(sampleValue.r * valueScale, 0.0, 1.0) * vec3(1.0), 1.0)
                    : vec4(bayerPattern >= 0 ? bayerPreviewRgb() : sampleValue.rgb, 1.0);
            }
        )";
        static constexpr const char* kVertexShaderGles = R"(
            #version 300 es
            in vec2 position;
            in vec2 texCoord;
            out vec2 vTexCoord;
            void main()
            {
                vTexCoord = texCoord;
                gl_Position = vec4(position, 0.0, 1.0);
            }
        )";
        static constexpr const char* kFragmentShaderGles = R"(
            #version 300 es
            precision highp float;
            uniform sampler2D frameTexture;
            uniform bool mono;
            uniform int bayerPattern;
            uniform float valueScale;
            uniform bool packedUpload;
            uniform int packedBitDepth;
            uniform int packedComponents;
            uniform bool packedBgr;
            uniform float packedTextureWidth;
            uniform float imageWidth;
            uniform float imageHeight;
            in vec2 vTexCoord;
            out vec4 fragColor;

            float byteAt(int byteIndex)
            {
                int x = byteIndex % int(packedTextureWidth);
                int y = byteIndex / int(packedTextureWidth);
                return texelFetch(frameTexture, ivec2(x, y), 0).r * 255.0;
            }

            float packedValueAt(ivec2 coord, int component)
            {
                int bitOffset = (coord.y * int(packedTextureWidth) * 8)
                    + coord.x * packedBitDepth * packedComponents
                    + component * packedBitDepth;
                float value = 0.0;
                float bitValue = 1.0;
                for (int bit = 0; bit < 16; ++bit) {
                    if (bit >= packedBitDepth) {
                        break;
                    }
                    int sourceBit = bitOffset + bit;
                    int byteIndex = sourceBit / 8;
                    int bitIndex = sourceBit - byteIndex * 8;
                    float currentByte = byteAt(byteIndex);
                    float setBit = mod(floor(currentByte / exp2(float(bitIndex))), 2.0);
                    value += setBit * bitValue;
                    bitValue *= 2.0;
                }
                return value / (exp2(float(packedBitDepth)) - 1.0);
            }

            float rawAt(ivec2 coord, ivec2 size)
            {
                ivec2 clampedCoord = clamp(coord, ivec2(0), size - ivec2(1));
                if (packedUpload) {
                    return packedValueAt(clampedCoord, 0);
                }
                return clamp(texelFetch(frameTexture, clampedCoord, 0).r * valueScale, 0.0, 1.0);
            }

            vec3 bayerPreviewRgb()
            {
                ivec2 imageSize = textureSize(frameTexture, 0);
                if (packedUpload) {
                    imageSize = ivec2(int(imageWidth), int(imageHeight));
                }
                ivec2 size = imageSize;
                ivec2 coord = clamp(ivec2(floor(vTexCoord * vec2(size))), ivec2(0), size - ivec2(1));
                ivec2 base = (coord / 2) * 2;
                float topLeft = rawAt(base, size);
                float topRight = rawAt(base + ivec2(1, 0), size);
                float bottomLeft = rawAt(base + ivec2(0, 1), size);
                float bottomRight = rawAt(base + ivec2(1, 1), size);

                if (bayerPattern == 0) {
                    return vec3(topRight, (topLeft + bottomRight) * 0.5, bottomLeft);
                }
                if (bayerPattern == 1) {
                    return vec3(topLeft, (topRight + bottomLeft) * 0.5, bottomRight);
                }
                if (bayerPattern == 2) {
                    return vec3(bottomLeft, (topLeft + bottomRight) * 0.5, topRight);
                }
                return vec3(bottomRight, (topRight + bottomLeft) * 0.5, topLeft);
            }

            void main()
            {
                if (packedUpload && bayerPattern < 0 && packedComponents >= 3) {
                    ivec2 size = textureSize(frameTexture, 0);
                    ivec2 coord = clamp(ivec2(floor(vTexCoord * vec2(imageWidth, float(size.y)))), ivec2(0), ivec2(int(imageWidth) - 1, size.y - 1));
                    float first = packedValueAt(coord, 0);
                    float green = packedValueAt(coord, 1);
                    float third = packedValueAt(coord, 2);
                    fragColor = packedBgr ? vec4(third, green, first, 1.0) : vec4(first, green, third, 1.0);
                    return;
                }
                if (packedUpload && bayerPattern < 0) {
                    ivec2 size = textureSize(frameTexture, 0);
                    ivec2 coord = clamp(ivec2(floor(vTexCoord * vec2(imageWidth, float(size.y)))), ivec2(0), ivec2(int(imageWidth) - 1, size.y - 1));
                    float value = packedValueAt(coord, 0);
                    fragColor = vec4(value, value, value, 1.0);
                    return;
                }
                vec4 sampleValue = texture(frameTexture, vTexCoord);
                fragColor = mono
                    ? vec4(clamp(sampleValue.r * valueScale, 0.0, 1.0) * vec3(1.0), 1.0)
                    : vec4(bayerPattern >= 0 ? bayerPreviewRgb() : sampleValue.rgb, 1.0);
            }
        )";

        QOpenGLContext* context = QOpenGLContext::currentContext();
        const bool gles = context != nullptr && context->isOpenGLES();
        const char* vertexShader = gles ? kVertexShaderGles : kVertexShaderDesktop;
        const char* fragmentShader = gles ? kFragmentShaderGles : kFragmentShaderDesktop;

        const bool ok =
            m_directProgram->addShaderFromSourceCode(QOpenGLShader::Vertex, vertexShader)
            && m_directProgram->addShaderFromSourceCode(QOpenGLShader::Fragment, fragmentShader)
            && m_directProgram->link();
        if (!ok)
        {
            qCWarning(lcImageWidgetPerf).noquote()
                << QStringLiteral("Direct image shader failed: %1")
                       .arg(m_directProgram->log().trimmed());
            m_directProgram.reset();
        }
        return ok;
    }

    [[nodiscard]] bool ensureYuvTexture(QOpenGLFunctions* gl)
    {
        if (m_nativeImage.stride != m_nativeImage.width * 2)
        {
            qCWarning(lcImageWidgetPerf).noquote()
                << QStringLiteral("YUV GL upload rejected non-tight stride=%1 width=%2")
                       .arg(m_nativeImage.stride)
                       .arg(m_nativeImage.width);
            return false;
        }
        GLint maxTextureSize = 0;
        gl->glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTextureSize);
        if (m_nativeImage.width / 2 > maxTextureSize || m_nativeImage.height > maxTextureSize)
        {
            qCWarning(lcImageWidgetPerf).noquote()
                << QStringLiteral("YUV GL upload rejected size=%1x%2 maxTextureSize=%3")
                       .arg(m_nativeImage.width / 2)
                       .arg(m_nativeImage.height)
                       .arg(maxTextureSize);
            return false;
        }
        if (m_yuvTexture == 0)
        {
            gl->glGenTextures(1, &m_yuvTexture);
        }

        gl->glBindTexture(GL_TEXTURE_2D, m_yuvTexture);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        gl->glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        gl->glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        while (gl->glGetError() != GL_NO_ERROR)
        {
        }
        gl->glTexImage2D(
            GL_TEXTURE_2D,
            0,
            GL_RGBA8,
            m_nativeImage.width / 2,
            m_nativeImage.height,
            0,
            GL_RGBA,
            GL_UNSIGNED_BYTE,
            m_nativeImage.data());
        GLenum error = gl->glGetError();
        if (error != GL_NO_ERROR)
        {
            qCWarning(lcImageWidgetPerf).noquote()
                << QStringLiteral("YUV GL texture upload RGBA8 failed: 0x%1")
                       .arg(static_cast<unsigned int>(error), 0, 16);
            while (gl->glGetError() != GL_NO_ERROR)
            {
            }
            gl->glTexImage2D(
                GL_TEXTURE_2D,
                0,
                GL_RGBA,
                m_nativeImage.width / 2,
                m_nativeImage.height,
                0,
                GL_RGBA,
                GL_UNSIGNED_BYTE,
                m_nativeImage.data());
            error = gl->glGetError();
        }
        if (error != GL_NO_ERROR)
        {
            qCWarning(lcImageWidgetPerf).noquote()
                << QStringLiteral("YUV GL texture upload failed: 0x%1")
                       .arg(static_cast<unsigned int>(error), 0, 16);
            return false;
        }
        return true;
    }

    [[nodiscard]] bool ensureDirectTexture(QOpenGLFunctions* gl, const DirectTextureSpec& spec)
    {
        const int textureWidth = spec.packed ? m_nativeImage.stride : m_nativeImage.width;
        GLint maxTextureSize = 0;
        gl->glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTextureSize);
        if (textureWidth > maxTextureSize || m_nativeImage.height > maxTextureSize)
        {
            qCWarning(lcImageWidgetPerf).noquote()
                << QStringLiteral("Direct GL upload rejected size=%1x%2 maxTextureSize=%3")
                       .arg(textureWidth)
                       .arg(m_nativeImage.height)
                       .arg(maxTextureSize);
            return false;
        }
        if (m_directTexture == 0)
        {
            gl->glGenTextures(1, &m_directTexture);
        }

        gl->glBindTexture(GL_TEXTURE_2D, m_directTexture);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        gl->glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        gl->glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        while (gl->glGetError() != GL_NO_ERROR)
        {
        }
        gl->glTexImage2D(
            GL_TEXTURE_2D,
            0,
            spec.internalFormat,
            textureWidth,
            m_nativeImage.height,
            0,
            spec.format,
            spec.type,
            m_nativeImage.data());
        const GLenum error = gl->glGetError();
        if (error != GL_NO_ERROR)
        {
            qCWarning(lcImageWidgetPerf).noquote()
                << QStringLiteral("Direct GL texture upload failed: 0x%1 format=%2")
                       .arg(static_cast<unsigned int>(error), 0, 16)
                       .arg(static_cast<int>(m_nativeImage.pixelFormat));
            return false;
        }
        return true;
    }

    [[nodiscard]] bool ensureGeometryBuffers()
    {
        if (!m_yuvVbo.isCreated())
        {
            if (!m_yuvVbo.create())
            {
                qCWarning(lcImageWidgetPerf) << "YUV GL VBO creation failed.";
                return false;
            }
        }
        if (!m_yuvVao.isCreated())
        {
            if (!m_yuvVao.create())
            {
                qCWarning(lcImageWidgetPerf) << "YUV GL VAO creation failed.";
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool paintNativeDirect(QPainter* painter)
    {
        QOpenGLContext* context = QOpenGLContext::currentContext();
        if (context == nullptr || painter->device() == nullptr)
        {
            return false;
        }

        const bool openGles = context->isOpenGLES();
        const std::optional<DirectTextureSpec> spec =
            directTextureSpec(m_nativeImage.pixelFormat, openGles);
        if (!spec.has_value())
        {
            return false;
        }
        if (spec->packed)
        {
            const int requiredBits = m_nativeImage.width * spec->valueBitDepth * spec->packedComponents;
            if (spec->valueBitDepth <= 0
                || spec->packedComponents <= 0
                || m_nativeImage.stride * 8 < requiredBits)
            {
                return false;
            }
        }
        else if (spec->bytesPerPixel <= 0
            || m_nativeImage.stride != m_nativeImage.width * spec->bytesPerPixel)
        {
            return false;
        }

        auto* gl = context->functions();
        const QTransform transform = painter->worldTransform();
        const qreal devicePixelRatio = painter->device()->devicePixelRatioF();
        const QSize deviceSize(
            static_cast<int>(std::round(painter->device()->width() * devicePixelRatio)),
            static_cast<int>(std::round(painter->device()->height() * devicePixelRatio)));
        if (deviceSize.width() <= 0 || deviceSize.height() <= 0)
        {
            return false;
        }

        const QPointF topLeft = transform.map(QPointF(0.0, 0.0));
        const QPointF topRight = transform.map(QPointF(m_displaySize.width(), 0.0));
        const QPointF bottomLeft = transform.map(QPointF(0.0, m_displaySize.height()));
        const QPointF bottomRight = transform.map(QPointF(m_displaySize.width(), m_displaySize.height()));
        const auto toNdc = [&deviceSize, devicePixelRatio](const QPointF& point)
        {
            const QPointF devicePoint = point * devicePixelRatio;
            return QPointF(
                (2.0 * devicePoint.x() / static_cast<qreal>(deviceSize.width())) - 1.0,
                1.0 - (2.0 * devicePoint.y() / static_cast<qreal>(deviceSize.height())));
        };

        const QPointF ndcTopLeft = toNdc(topLeft);
        const QPointF ndcTopRight = toNdc(topRight);
        const QPointF ndcBottomLeft = toNdc(bottomLeft);
        const QPointF ndcBottomRight = toNdc(bottomRight);
        const GLfloat vertices[] = {
            static_cast<GLfloat>(ndcTopLeft.x()), static_cast<GLfloat>(ndcTopLeft.y()), 0.0F, 0.0F,
            static_cast<GLfloat>(ndcBottomLeft.x()), static_cast<GLfloat>(ndcBottomLeft.y()), 0.0F, 1.0F,
            static_cast<GLfloat>(ndcTopRight.x()), static_cast<GLfloat>(ndcTopRight.y()), 1.0F, 0.0F,
            static_cast<GLfloat>(ndcBottomRight.x()), static_cast<GLfloat>(ndcBottomRight.y()), 1.0F, 1.0F,
        };

        painter->beginNativePainting();
        if (!ensureDirectProgram() || !ensureGeometryBuffers())
        {
            painter->endNativePainting();
            return false;
        }
        gl->glViewport(0, 0, deviceSize.width(), deviceSize.height());
        gl->glDisable(GL_DEPTH_TEST);
        gl->glDisable(GL_BLEND);
        gl->glActiveTexture(GL_TEXTURE0);
        if (!ensureDirectTexture(gl, *spec))
        {
            painter->endNativePainting();
            return false;
        }
        m_directProgram->bind();
        m_directProgram->setUniformValue("frameTexture", 0);
        m_directProgram->setUniformValue("mono", spec->mono);
        m_directProgram->setUniformValue("bayerPattern", spec->bayerPattern);
        m_directProgram->setUniformValue("packedUpload", spec->packed);
        m_directProgram->setUniformValue("packedBitDepth", spec->valueBitDepth);
        m_directProgram->setUniformValue("packedComponents", spec->packedComponents);
        m_directProgram->setUniformValue("packedBgr", spec->packedBgr);
        m_directProgram->setUniformValue("packedTextureWidth", static_cast<float>(m_nativeImage.stride));
        m_directProgram->setUniformValue("imageWidth", static_cast<float>(m_nativeImage.width));
        m_directProgram->setUniformValue("imageHeight", static_cast<float>(m_nativeImage.height));
        const float valueScale = spec->type == GL_UNSIGNED_SHORT
            && spec->valueBitDepth > 0
            && spec->valueBitDepth < 16
            ? 65535.0F / static_cast<float>((1U << spec->valueBitDepth) - 1U)
            : 1.0F;
        m_directProgram->setUniformValue("valueScale", valueScale);
        const int positionLocation = m_directProgram->attributeLocation("position");
        const int texCoordLocation = m_directProgram->attributeLocation("texCoord");
        m_yuvVao.bind();
        m_yuvVbo.bind();
        m_yuvVbo.allocate(vertices, static_cast<int>(sizeof(vertices)));
        m_directProgram->enableAttributeArray(positionLocation);
        m_directProgram->enableAttributeArray(texCoordLocation);
        m_directProgram->setAttributeBuffer(positionLocation, GL_FLOAT, 0, 2, 4 * sizeof(GLfloat));
        m_directProgram->setAttributeBuffer(texCoordLocation, GL_FLOAT, 2 * sizeof(GLfloat), 2, 4 * sizeof(GLfloat));
        while (gl->glGetError() != GL_NO_ERROR)
        {
        }
        gl->glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        const GLenum drawError = gl->glGetError();
        if (drawError != GL_NO_ERROR)
        {
            qCWarning(lcImageWidgetPerf).noquote()
                << QStringLiteral("Direct GL draw failed: 0x%1 format=%2")
                       .arg(static_cast<unsigned int>(drawError), 0, 16)
                       .arg(static_cast<int>(m_nativeImage.pixelFormat));
        }
        m_directProgram->disableAttributeArray(positionLocation);
        m_directProgram->disableAttributeArray(texCoordLocation);
        m_yuvVbo.release();
        m_yuvVao.release();
        m_directProgram->release();
        gl->glBindTexture(GL_TEXTURE_2D, 0);
        painter->endNativePainting();
        return drawError == GL_NO_ERROR;
    }

    [[nodiscard]] bool paintNativeYuv(QPainter* painter)
    {
        QOpenGLContext* context = QOpenGLContext::currentContext();
        if (context == nullptr || painter->device() == nullptr)
        {
            return false;
        }

        auto* gl = context->functions();
        const QTransform transform = painter->worldTransform();
        const qreal devicePixelRatio = painter->device()->devicePixelRatioF();
        const QSize deviceSize(
            static_cast<int>(std::round(painter->device()->width() * devicePixelRatio)),
            static_cast<int>(std::round(painter->device()->height() * devicePixelRatio)));
        if (deviceSize.width() <= 0 || deviceSize.height() <= 0)
        {
            return false;
        }

        const QPointF topLeft = transform.map(QPointF(0.0, 0.0));
        const QPointF topRight = transform.map(QPointF(m_displaySize.width(), 0.0));
        const QPointF bottomLeft = transform.map(QPointF(0.0, m_displaySize.height()));
        const QPointF bottomRight = transform.map(QPointF(m_displaySize.width(), m_displaySize.height()));
        const auto toNdc = [&deviceSize, devicePixelRatio](const QPointF& point)
        {
            const QPointF devicePoint = point * devicePixelRatio;
            return QPointF(
                (2.0 * devicePoint.x() / static_cast<qreal>(deviceSize.width())) - 1.0,
                1.0 - (2.0 * devicePoint.y() / static_cast<qreal>(deviceSize.height())));
        };

        const QPointF ndcTopLeft = toNdc(topLeft);
        const QPointF ndcTopRight = toNdc(topRight);
        const QPointF ndcBottomLeft = toNdc(bottomLeft);
        const QPointF ndcBottomRight = toNdc(bottomRight);
        const GLfloat vertices[] = {
            static_cast<GLfloat>(ndcTopLeft.x()), static_cast<GLfloat>(ndcTopLeft.y()), 0.0F, 0.0F,
            static_cast<GLfloat>(ndcBottomLeft.x()), static_cast<GLfloat>(ndcBottomLeft.y()), 0.0F, 1.0F,
            static_cast<GLfloat>(ndcTopRight.x()), static_cast<GLfloat>(ndcTopRight.y()), 1.0F, 0.0F,
            static_cast<GLfloat>(ndcBottomRight.x()), static_cast<GLfloat>(ndcBottomRight.y()), 1.0F, 1.0F,
        };

        painter->beginNativePainting();
        if (!ensureYuvProgram())
        {
            painter->endNativePainting();
            return false;
        }
        if (!ensureGeometryBuffers())
        {
            painter->endNativePainting();
            return false;
        }
        gl->glViewport(0, 0, deviceSize.width(), deviceSize.height());
        gl->glDisable(GL_DEPTH_TEST);
        gl->glDisable(GL_BLEND);
        gl->glActiveTexture(GL_TEXTURE0);
        if (!ensureYuvTexture(gl))
        {
            painter->endNativePainting();
            return false;
        }
        m_yuvProgram->bind();
        m_yuvProgram->setUniformValue("frameTexture", 0);
        m_yuvProgram->setUniformValue("imageWidth", static_cast<float>(m_nativeImage.width));
        m_yuvProgram->setUniformValue("imageHeight", static_cast<float>(m_nativeImage.height));
        m_yuvProgram->setUniformValue(
            "cbFirst",
            m_nativeImage.pixelFormat == GraphicsImagePixelFormat::YCbCr422_8_CbYCrY);
        const int positionLocation = m_yuvProgram->attributeLocation("position");
        const int texCoordLocation = m_yuvProgram->attributeLocation("texCoord");
        m_yuvVao.bind();
        m_yuvVbo.bind();
        m_yuvVbo.allocate(vertices, static_cast<int>(sizeof(vertices)));
        m_yuvProgram->enableAttributeArray(positionLocation);
        m_yuvProgram->enableAttributeArray(texCoordLocation);
        m_yuvProgram->setAttributeBuffer(positionLocation, GL_FLOAT, 0, 2, 4 * sizeof(GLfloat));
        m_yuvProgram->setAttributeBuffer(texCoordLocation, GL_FLOAT, 2 * sizeof(GLfloat), 2, 4 * sizeof(GLfloat));
        while (gl->glGetError() != GL_NO_ERROR)
        {
        }
        gl->glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        const GLenum drawError = gl->glGetError();
        if (drawError != GL_NO_ERROR)
        {
            qCWarning(lcImageWidgetPerf).noquote()
                << QStringLiteral("YUV GL draw failed: 0x%1")
                       .arg(static_cast<unsigned int>(drawError), 0, 16);
        }
        m_yuvProgram->disableAttributeArray(positionLocation);
        m_yuvProgram->disableAttributeArray(texCoordLocation);
        m_yuvVbo.release();
        m_yuvVao.release();
        m_yuvProgram->release();
        gl->glBindTexture(GL_TEXTURE_2D, 0);
        painter->endNativePainting();
        return drawError == GL_NO_ERROR;
    }

    QImage m_image;
    GraphicsImage m_nativeImage;
    QSize m_displaySize;
    mutable GLuint m_yuvTexture = 0;
    mutable GLuint m_directTexture = 0;
    QOpenGLBuffer m_yuvVbo{QOpenGLBuffer::VertexBuffer};
    QOpenGLVertexArrayObject m_yuvVao;
    std::unique_ptr<QOpenGLShaderProgram> m_yuvProgram;
    std::unique_ptr<QOpenGLShaderProgram> m_directProgram;
};

class ImageGraphicsView final : public QGraphicsView
{
public:
    explicit ImageGraphicsView(QWidget* parent = nullptr)
        : QGraphicsView(parent)
    {
        auto* glViewport = new QOpenGLWidget(this);
        glViewport->setUpdateBehavior(QOpenGLWidget::NoPartialUpdate);
        setViewport(glViewport);
        setViewportUpdateMode(QGraphicsView::FullViewportUpdate);
    }

    std::function<void()> onResized;
    std::function<void(const QPointF&)> onMouseMoved;
    std::function<void(const QPointF&, Qt::MouseButton)> onMousePressed;
    std::function<void(const QPointF&, Qt::MouseButton)> onMouseDoubleClicked;
    std::function<void(Qt::MouseButton)> onMouseReleased;
    std::function<void()> onMouseLeft;
    std::function<void(const QPointF&, const QPoint&)> onContextMenu;
    std::function<void(const QPointF&, int)> onCtrlWheel;

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QGraphicsView::resizeEvent(event);
        if (onResized)
        {
            onResized();
        }
    }

    void showEvent(QShowEvent* event) override
    {
        QGraphicsView::showEvent(event);
        if (onResized)
        {
            onResized();
        }
        viewport()->update();
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        QGraphicsView::mouseMoveEvent(event);
        if (onMouseMoved)
        {
            onMouseMoved(mapToScene(event->position().toPoint()));
        }
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (onMousePressed)
        {
            onMousePressed(mapToScene(event->position().toPoint()), event->button());
        }
        const bool startsViewportPan = event->button() == Qt::LeftButton && dragMode() == QGraphicsView::ScrollHandDrag;
        QGraphicsView::mousePressEvent(event);
        if (startsViewportPan)
        {
            viewport()->setCursor(Qt::ClosedHandCursor);
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        QGraphicsView::mouseReleaseEvent(event);
        if (onMouseReleased)
        {
            onMouseReleased(event->button());
        }
        if (event->button() == Qt::LeftButton && dragMode() == QGraphicsView::ScrollHandDrag)
        {
            viewport()->setCursor(Qt::CrossCursor);
        }
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override
    {
        if (onMouseDoubleClicked)
        {
            onMouseDoubleClicked(mapToScene(event->position().toPoint()), event->button());
        }
        QGraphicsView::mouseDoubleClickEvent(event);
    }

    void contextMenuEvent(QContextMenuEvent* event) override
    {
        if (onContextMenu)
        {
            onContextMenu(mapToScene(event->pos()), event->globalPos());
            return;
        }
        QGraphicsView::contextMenuEvent(event);
    }

    void leaveEvent(QEvent* event) override
    {
        QGraphicsView::leaveEvent(event);
        if (onMouseLeft)
        {
            onMouseLeft();
        }
    }

    void wheelEvent(QWheelEvent* event) override
    {
        if (event->modifiers() & Qt::ControlModifier && onCtrlWheel)
        {
            const QPointF scenePos = mapToScene(event->position().toPoint());
            onCtrlWheel(scenePos, event->angleDelta().y());
            event->accept();
            return;
        }
        QGraphicsView::wheelEvent(event);
    }
};

class DirectImageOpenGLWidget final : public QOpenGLWidget
{
public:
    explicit DirectImageOpenGLWidget(QWidget* parent = nullptr)
        : QOpenGLWidget(parent)
    {
        setUpdateBehavior(QOpenGLWidget::NoPartialUpdate);
        setMouseTracking(true);
        setCursor(Qt::CrossCursor);
    }

    void setImage(const QImage& image, const QSize& displaySize)
    {
        m_image = image;
        m_item.setImage(image);
        m_displaySize = displaySize;
        applyViewTransform();
        update();
    }

    void setImage(const GraphicsImage& image, const QImage& fallbackImage)
    {
        m_image = fallbackImage;
        m_item.setImage(image, fallbackImage);
        m_displaySize = image.isValid() ? QSize(image.width, image.height) : fallbackImage.size();
        applyViewTransform();
        update();
    }

    void setOverlayScene(QGraphicsScene* scene)
    {
        m_overlayScene = scene;
        update();
    }

    void setPixelAspectRatio(const qreal ratio)
    {
        m_pixelAspectRatio = ratio;
        applyViewTransform();
        update();
    }

    void setFitMode(const bool enabled)
    {
        m_fitMode = enabled;
        if (enabled)
        {
            m_lastManualOffset = {};
        }
        applyViewTransform();
        update();
    }

    void resetZoom()
    {
        m_zoomFactor = 1.0;
        m_fitMode = false;
        m_lastManualOffset = {};
        applyViewTransform();
        update();
    }

    void setZoomFactor(const qreal factor, const QPointF& anchorImage = QPointF())
    {
        const QPointF previousAnchorWidget = imageToWidget(anchorImage.isNull() ? centerImagePoint() : anchorImage);
        m_zoomFactor = std::clamp(factor, kMinZoomFactor, kMaxZoomFactor);
        m_fitMode = false;
        applyViewTransform();
        if (!anchorImage.isNull())
        {
            const QPointF nextAnchorWidget = imageToWidget(anchorImage);
            m_offset += previousAnchorWidget - nextAnchorWidget;
        }
        m_lastManualOffset = m_offset;
        update();
    }

    [[nodiscard]] qreal zoomPercent() const noexcept
    {
        return m_scale * 100.0;
    }

    [[nodiscard]] QPointF imagePointAtGlobal(const QPoint& globalPosition) const
    {
        return widgetToImage(mapFromGlobal(globalPosition));
    }

    std::function<void()> onResized;
    std::function<void(const QPointF&)> onMouseMoved;
    std::function<void(const QPointF&, Qt::MouseButton)> onMousePressed;
    std::function<void(const QPointF&, Qt::MouseButton)> onMouseDoubleClicked;
    std::function<void(Qt::MouseButton)> onMouseReleased;
    std::function<void(const QPointF&, const QPoint&)> onContextMenu;
    std::function<void(const QPointF&, int)> onCtrlWheel;

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QOpenGLWidget::resizeEvent(event);
        applyViewTransform();
        update();
        if (onResized)
        {
            onResized();
        }
    }

    void paintGL() override
    {
        QPainter painter(this);
        painter.fillRect(rect(), Qt::white);
        if (m_displaySize.isEmpty())
        {
            return;
        }
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        painter.translate(m_offset);
        painter.scale(m_scale, m_scale * m_pixelAspectRatio);
        m_item.paint(&painter, nullptr, this);
        if (m_overlayScene)
        {
            m_overlayScene->render(
                &painter,
                QRectF(0.0, 0.0, m_displaySize.width(), m_displaySize.height()),
                QRectF(0.0, 0.0, m_displaySize.width(), m_displaySize.height()));
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (m_panning && (event->buttons() & Qt::LeftButton))
        {
            m_fitMode = false;
            m_offset = m_lastManualOffset + (event->position() - m_panStart);
            update();
        }
        if (onMouseMoved)
        {
            onMouseMoved(widgetToImage(event->position()));
        }
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton)
        {
            m_panning = true;
            m_panStart = event->position();
            m_lastManualOffset = m_offset;
            setCursor(Qt::ClosedHandCursor);
        }
        if (onMousePressed)
        {
            onMousePressed(widgetToImage(event->position()), event->button());
        }
        QOpenGLWidget::mousePressEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        QOpenGLWidget::mouseReleaseEvent(event);
        if (event->button() == Qt::LeftButton)
        {
            m_panning = false;
            setCursor(Qt::CrossCursor);
        }
        if (onMouseReleased)
        {
            onMouseReleased(event->button());
        }
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override
    {
        if (onMouseDoubleClicked)
        {
            onMouseDoubleClicked(widgetToImage(event->position()), event->button());
        }
        QOpenGLWidget::mouseDoubleClickEvent(event);
    }

    void contextMenuEvent(QContextMenuEvent* event) override
    {
        if (onContextMenu)
        {
            onContextMenu(widgetToImage(event->pos()), event->globalPos());
            return;
        }
        QOpenGLWidget::contextMenuEvent(event);
    }

    void wheelEvent(QWheelEvent* event) override
    {
        if (event->modifiers() & Qt::ControlModifier && onCtrlWheel)
        {
            onCtrlWheel(widgetToImage(event->position()), event->angleDelta().y());
            event->accept();
            return;
        }
        QOpenGLWidget::wheelEvent(event);
    }

private:
    [[nodiscard]] QPointF centerImagePoint() const
    {
        return QPointF(
            static_cast<qreal>(m_displaySize.width()) / 2.0,
            static_cast<qreal>(m_displaySize.height()) / 2.0);
    }

    [[nodiscard]] QRectF targetRect() const
    {
        return QRectF(
            m_offset.x(),
            m_offset.y(),
            static_cast<qreal>(m_displaySize.width()) * m_scale,
            static_cast<qreal>(m_displaySize.height()) * m_scale * m_pixelAspectRatio);
    }

    [[nodiscard]] QPointF widgetToImage(const QPointF& point) const
    {
        if (m_scale <= 0.0 || m_pixelAspectRatio <= 0.0)
        {
            return {};
        }
        return QPointF(
            (point.x() - m_offset.x()) / m_scale,
            (point.y() - m_offset.y()) / (m_scale * m_pixelAspectRatio));
    }

    [[nodiscard]] QPointF imageToWidget(const QPointF& point) const
    {
        return QPointF(
            m_offset.x() + point.x() * m_scale,
            m_offset.y() + point.y() * m_scale * m_pixelAspectRatio);
    }

    void applyViewTransform()
    {
        if (m_displaySize.isEmpty() || width() <= 0 || height() <= 0)
        {
            m_scale = 1.0;
            m_offset = {};
            return;
        }

        if (m_fitMode)
        {
            const qreal displayWidth = static_cast<qreal>(m_displaySize.width());
            const qreal displayHeight = static_cast<qreal>(m_displaySize.height()) * m_pixelAspectRatio;
            m_scale = std::min(static_cast<qreal>(width()) / displayWidth,
                               static_cast<qreal>(height()) / displayHeight);
        }
        else
        {
            m_scale = m_zoomFactor;
        }

        const QSizeF targetSize(
            static_cast<qreal>(m_displaySize.width()) * m_scale,
            static_cast<qreal>(m_displaySize.height()) * m_scale * m_pixelAspectRatio);
        if (m_fitMode || m_lastManualOffset.isNull())
        {
            m_offset = QPointF(
                (static_cast<qreal>(width()) - targetSize.width()) / 2.0,
                (static_cast<qreal>(height()) - targetSize.height()) / 2.0);
            if (!m_fitMode)
            {
                m_lastManualOffset = m_offset;
            }
        }
        else
        {
            m_offset = m_lastManualOffset;
        }
    }

    QImage m_image;
    ImageGraphicsItem m_item;
    QGraphicsScene* m_overlayScene = nullptr;
    QSize m_displaySize;
    QPointF m_offset;
    QPointF m_lastManualOffset;
    QPointF m_panStart;
    qreal m_scale = 1.0;
    qreal m_zoomFactor = 1.0;
    qreal m_pixelAspectRatio = 1.0;
    bool m_fitMode = true;
    bool m_panning = false;
};

[[nodiscard]] DirectImageOpenGLWidget* directImageView(QWidget* widget)
{
    return static_cast<DirectImageOpenGLWidget*>(widget);
}
}

ImageViewWidget::ImageViewWidget(QWidget* parent)
    : QWidget(parent)
    , m_view(new ImageGraphicsView(this))
    , m_scene(new QGraphicsScene(this))
    , m_imageItem(new ImageGraphicsItem())
    , m_overlayScrollBars(new ImageOverlayScrollBarController(m_view, this))
    , m_lineProfileOverlay(new LineProfileOverlayController(m_scene, m_view, this, this))
    , m_actionZoomIn(new QAction(QIcon(QStringLiteral(":/Resources/Icons/icons8-zoom-in-48.png")),
                                 tr("Zoom In"),
                                 this))
    , m_actionZoomOut(new QAction(QIcon(QStringLiteral(":/Resources/Icons/icons8-zoom-out-48.png")),
                                  tr("Zoom Out"),
                                  this))
    , m_actionOriginal(new QAction(QIcon(QStringLiteral(":/Resources/Icons/icons8-one-to-one-48.png")),
                                   tr("Original"),
                                   this))
    , m_actionFit(new QAction(QIcon(QStringLiteral(":/Resources/Icons/icons8-expand-48.png")),
                              tr("Fit"),
                              this))
{
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* directView = new DirectImageOpenGLWidget(this);
    m_directView = directView;
    directView->setOverlayScene(m_scene);
    layout->addWidget(directView);

    delete m_imageItem;
    m_imageItem = nullptr;

    m_lineProfileOverlay->setAnalysisRequestCallback([this](AnalysisRequest request)
    {
        emit analysisRequestCreated(std::move(request));
    });
    m_lineProfileOverlay->setClearViewsCallback([this]()
    {
        emit analysisViewsClearRequested();
    });

    m_view->setScene(m_scene);
    m_view->setRenderHint(QPainter::Antialiasing, false);
    m_view->setRenderHint(QPainter::SmoothPixmapTransform, true); // Aspect ratio scaling benefits from smoothing
    m_view->setOptimizationFlag(QGraphicsView::DontAdjustForAntialiasing, true);
    m_view->setAlignment(Qt::AlignCenter);
    m_view->setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
    m_view->setResizeAnchor(QGraphicsView::AnchorViewCenter);
    m_view->setDragMode(QGraphicsView::ScrollHandDrag);
    m_view->viewport()->setCursor(Qt::CrossCursor);
    m_view->setBackgroundBrush(Qt::white);
    m_view->setFrameShape(QFrame::NoFrame);
    m_view->setMouseTracking(true);
    m_view->viewport()->setMouseTracking(true);

    m_actionFit->setCheckable(true);
    m_actionFit->setChecked(true);

    connect(m_actionZoomIn, &QAction::triggered, this, [this]()
    {
        setZoomFactor(m_zoomFactor * 1.2);
    });
    connect(m_actionZoomOut, &QAction::triggered, this, [this]()
    {
        setZoomFactor(m_zoomFactor / 1.2);
    });
    connect(m_actionOriginal, &QAction::triggered, this, [this]()
    {
        resetZoom();
    });
    connect(m_actionFit, &QAction::toggled, this, [this](const bool enabled)
    {
        setFitMode(enabled);
    });

    static_cast<ImageGraphicsView*>(m_view)->onResized = [this]()
    {
        if (m_fitMode)
        {
            applyViewTransform();
        }
        m_overlayScrollBars->sync();
        scheduleViewportRefresh();
    };
    static_cast<ImageGraphicsView*>(m_view)->onMouseMoved = [this](const QPointF& scenePosition)
    {
        if (!shouldProcessPointerUpdate())
        {
            return;
        }
        m_lineProfileOverlay->updatePreview(scenePosition);
        updateHoverInfo(scenePosition);
    };
    static_cast<ImageGraphicsView*>(m_view)->onMousePressed = [this](const QPointF& scenePosition, const Qt::MouseButton button)
    {
        m_lineProfileOverlay->handleSceneClick(scenePosition, button);
    };
    static_cast<ImageGraphicsView*>(m_view)->onMouseDoubleClicked = [this](const QPointF& scenePosition, const Qt::MouseButton button)
    {
        m_lineProfileOverlay->handleSceneDoubleClick(scenePosition, button);
    };
    static_cast<ImageGraphicsView*>(m_view)->onMouseReleased = [this](const Qt::MouseButton button)
    {
        m_lineProfileOverlay->handleSceneRelease(button);
    };
    static_cast<ImageGraphicsView*>(m_view)->onMouseLeft = [this]()
    {
        m_lastHoverX = -1;
        m_lastHoverY = -1;
        emit hoverInfoChanged(QString());
    };
    static_cast<ImageGraphicsView*>(m_view)->onContextMenu = [this](const QPointF& scenePosition, const QPoint& globalPosition)
    {
        m_lineProfileOverlay->showContextMenu(scenePosition, globalPosition);
    };
    static_cast<ImageGraphicsView*>(m_view)->onCtrlWheel = [this](const QPointF& scenePos, const int angleDelta)
    {
        if (!hasDisplayImage())
        {
            return;
        }

        const qreal scaleFactor = (angleDelta > 0) ? 1.2 : (1.0 / 1.2);
        const qreal newZoom = std::clamp(m_zoomFactor * scaleFactor, kMinZoomFactor, kMaxZoomFactor);
        if (qFuzzyCompare(newZoom, m_zoomFactor))
        {
            return;
        }

        m_zoomFactor = newZoom;
        m_fitMode = false;
        m_actionFit->blockSignals(true);
        m_actionFit->setChecked(false);
        m_actionFit->blockSignals(false);

        const QPoint viewportPos = m_view->mapFromScene(scenePos);
        m_view->resetTransform();
        m_view->scale(m_zoomFactor, m_zoomFactor * m_pixelAspectRatio);
        const QPointF newScenePos = m_view->mapToScene(viewportPos);
        m_view->translate((newScenePos.x() - scenePos.x()), (newScenePos.y() - scenePos.y()));

        m_lastManualCenter = m_view->mapToScene(m_view->viewport()->rect().center());
        m_overlayScrollBars->sync();
        emit zoomChanged(zoomPercent());
    };

    if (auto* directView = directImageView(m_directView))
    {
        directView->onResized = [this]()
        {
            emit zoomChanged(zoomPercent());
        };
        directView->onMouseMoved = [this](const QPointF& imagePosition)
        {
            if (!shouldProcessPointerUpdate())
            {
                return;
            }
            m_lineProfileOverlay->updatePreview(imagePosition);
            m_directView->update();
            updateHoverInfo(imagePosition);
        };
        directView->onMousePressed = [this](const QPointF& imagePosition, const Qt::MouseButton button)
        {
            m_lineProfileOverlay->handleSceneClick(imagePosition, button);
            m_directView->update();
        };
        directView->onMouseDoubleClicked = [this](const QPointF& imagePosition, const Qt::MouseButton button)
        {
            m_lineProfileOverlay->handleSceneDoubleClick(imagePosition, button);
            m_directView->update();
        };
        directView->onMouseReleased = [this](const Qt::MouseButton button)
        {
            m_lineProfileOverlay->handleSceneRelease(button);
            m_directView->update();
        };
        directView->onContextMenu = [this](const QPointF& imagePosition, const QPoint& globalPosition)
        {
            m_lineProfileOverlay->showContextMenu(imagePosition, globalPosition);
            m_directView->update();
        };
        directView->onCtrlWheel = [this](const QPointF& imagePosition, const int angleDelta)
        {
            if (!hasDisplayImage())
            {
                return;
            }
            const qreal scaleFactor = (angleDelta > 0) ? 1.2 : (1.0 / 1.2);
            const qreal newZoom = std::clamp(m_zoomFactor * scaleFactor, kMinZoomFactor, kMaxZoomFactor);
            if (qFuzzyCompare(newZoom, m_zoomFactor))
            {
                return;
            }
            m_zoomFactor = newZoom;
            m_fitMode = false;
            m_actionFit->blockSignals(true);
            m_actionFit->setChecked(false);
            m_actionFit->blockSignals(false);
            if (auto* activeDirectView = directImageView(m_directView))
            {
                activeDirectView->setZoomFactor(m_zoomFactor, imagePosition);
            }
            emit zoomChanged(zoomPercent());
        };
    }
}

void ImageViewWidget::setImage(const QImage& image)
{
    const QSize previousSize = m_displaySize;
    const bool geometryChanged = (previousSize != image.size());

    m_image = image;
    m_displaySize = image.size();
    if (geometryChanged)
    {
        m_lastHoverX = -1;
        m_lastHoverY = -1;
    }
    else
    {
        m_hoverRefreshRequested = true;
    }
    if (auto* directView = directImageView(m_directView))
    {
        directView->setImage(m_image, m_displaySize);
        if (!geometryChanged)
        {
            if (shouldProcessPointerUpdate())
            {
                updateHoverInfoAtCursor();
            }
            return;
        }
        applyViewTransform();
        updateHoverInfoAtCursor();
        scheduleViewportRefresh();
        return;
    }
    updateSceneContent();

    // Reapplying the view transform for every stream frame is unnecessary when
    // geometry is stable and can double the live GL update workload.
    if (!geometryChanged)
    {
        if (shouldProcessPointerUpdate())
        {
            updateHoverInfoAtCursor();
        }
        return;
    }

    applyViewTransform();
    updateHoverInfoAtCursor();
    scheduleViewportRefresh();
}

void ImageViewWidget::setImage(const GraphicsImage& image)
{
    setImage(image, QImage());
}

void ImageViewWidget::setImage(const GraphicsImage& image, const QImage& fallbackImage)
{
    const QSize nextSize(image.width, image.height);
    const QSize previousSize = m_displaySize;
    const bool geometryChanged = (previousSize != nextSize);

    m_image = fallbackImage;
    m_displaySize = image.isValid() ? nextSize : QSize();
    if (geometryChanged)
    {
        m_lastHoverX = -1;
        m_lastHoverY = -1;
    }
    else
    {
        m_hoverRefreshRequested = true;
    }
    if (auto* directView = directImageView(m_directView))
    {
        directView->setImage(image, fallbackImage);
        m_lineProfileOverlay->setImageSize(m_displaySize);
        if (!geometryChanged)
        {
            if (shouldProcessPointerUpdate())
            {
                updateHoverInfoAtCursor();
            }
            return;
        }
        applyViewTransform();
        updateHoverInfoAtCursor();
        scheduleViewportRefresh();
        return;
    }
    static_cast<ImageGraphicsItem*>(m_imageItem)->setImage(image, fallbackImage);
    m_scene->setSceneRect(QRectF(0.0, 0.0, m_displaySize.width(), m_displaySize.height()));
    m_lineProfileOverlay->setImageSize(m_displaySize);

    if (!geometryChanged)
    {
        if (shouldProcessPointerUpdate())
        {
            updateHoverInfoAtCursor();
        }
        return;
    }

    applyViewTransform();
    updateHoverInfoAtCursor();
    scheduleViewportRefresh();
}

void ImageViewWidget::setHoverSourceImage(const QImage& image)
{
    m_hoverSourceImage = image;
    m_lastHoverX = -1;
    m_lastHoverY = -1;
    m_hoverRefreshRequested = false;
}

void ImageViewWidget::setHoverTextProvider(std::function<QString(const QPoint&)> provider)
{
    m_hoverTextProvider = std::move(provider);
    m_lastHoverX = -1;
    m_lastHoverY = -1;
    m_hoverRefreshRequested = false;
}

void ImageViewWidget::setLineProfileLineFromExternal(const QLine& line)
{
    if (!hasDisplayImage())
    {
        return;
    }

    m_lineProfileOverlay->setLineFromExternal(line);
    if (m_directView)
    {
        m_directView->update();
    }
}

void ImageViewWidget::setPixelAspectRatio(const qreal ratio)
{
    if (qFuzzyCompare(m_pixelAspectRatio, ratio) || ratio <= 0.0)
    {
        return;
    }

    m_pixelAspectRatio = ratio;
    m_lineProfileOverlay->setPixelAspectRatio(ratio);
    if (auto* directView = directImageView(m_directView))
    {
        directView->setPixelAspectRatio(ratio);
    }
    applyViewTransform();
}

const QImage& ImageViewWidget::image() const noexcept
{
    return m_image;
}

QSize ImageViewWidget::displaySize() const noexcept
{
    return m_displaySize;
}

void ImageViewWidget::setFitMode(const bool enabled)
{
    if (auto* directView = directImageView(m_directView))
    {
        m_fitMode = enabled;
        m_actionFit->blockSignals(true);
        m_actionFit->setChecked(enabled);
        m_actionFit->blockSignals(false);
        directView->setFitMode(enabled);
        emit zoomChanged(zoomPercent());
        return;
    }

    if (m_fitMode && !enabled && hasDisplayImage())
    {
        m_fitMode = false;
        m_actionFit->blockSignals(true);
        m_actionFit->setChecked(false);
        m_actionFit->blockSignals(false);

        m_view->resetTransform();
        m_view->scale(m_zoomFactor, m_zoomFactor * m_pixelAspectRatio);
        if (!m_lastManualCenter.isNull())
        {
            m_view->centerOn(m_lastManualCenter);
        }
        else
        {
            m_view->centerOn(m_imageItem);
        }
        m_overlayScrollBars->sync();
        emit zoomChanged(zoomPercent());
        return;
    }

    m_fitMode = enabled;
    m_actionFit->blockSignals(true);
    m_actionFit->setChecked(enabled);
    m_actionFit->blockSignals(false);
    applyViewTransform();
}

bool ImageViewWidget::isFitMode() const noexcept
{
    return m_fitMode;
}

void ImageViewWidget::resetZoom()
{
    m_zoomFactor = 1.0;
    m_lastManualCenter = QPointF();
    if (auto* directView = directImageView(m_directView))
    {
        m_fitMode = false;
        m_actionFit->blockSignals(true);
        m_actionFit->setChecked(false);
        m_actionFit->blockSignals(false);
        directView->setZoomFactor(m_zoomFactor);
        emit zoomChanged(zoomPercent());
        return;
    }
    setFitMode(false);
}

void ImageViewWidget::setZoomFactor(const qreal factor)
{
    if (auto* directView = directImageView(m_directView))
    {
        m_zoomFactor = std::clamp(factor, kMinZoomFactor, kMaxZoomFactor);
        m_fitMode = false;
        m_actionFit->blockSignals(true);
        m_actionFit->setChecked(false);
        m_actionFit->blockSignals(false);
        directView->setZoomFactor(m_zoomFactor);
        emit zoomChanged(hasDisplayImage() ? zoomPercent() : 0.0);
        return;
    }

    const QPointF sceneCenter = m_view->mapToScene(m_view->viewport()->rect().center());

    m_zoomFactor = std::clamp(factor, kMinZoomFactor, kMaxZoomFactor);
    m_fitMode = false;
    m_actionFit->blockSignals(true);
    m_actionFit->setChecked(false);
    m_actionFit->blockSignals(false);

    if (!hasDisplayImage())
    {
        m_view->resetTransform();
        m_overlayScrollBars->sync();
        emit zoomChanged(0.0);
        return;
    }

    m_view->resetTransform();
    m_view->scale(m_zoomFactor, m_zoomFactor * m_pixelAspectRatio);
    m_view->centerOn(sceneCenter);
    m_lastManualCenter = sceneCenter;
    m_overlayScrollBars->sync();
    emit zoomChanged(zoomPercent());
}

qreal ImageViewWidget::zoomPercent() const noexcept
{
    // Return horizontal zoom as the representative value
    if (auto* directView = directImageView(m_directView))
    {
        return directView->zoomPercent();
    }
    return m_view->transform().m11() * 100.0;
}

QAction* ImageViewWidget::actionZoomIn() const noexcept
{
    return m_actionZoomIn;
}

QAction* ImageViewWidget::actionZoomOut() const noexcept
{
    return m_actionZoomOut;
}

QAction* ImageViewWidget::actionOriginal() const noexcept
{
    return m_actionOriginal;
}

QAction* ImageViewWidget::actionFit() const noexcept
{
    return m_actionFit;
}

void ImageViewWidget::applyViewTransform()
{
    if (!hasDisplayImage())
    {
        if (auto* directView = directImageView(m_directView))
        {
            directView->setFitMode(m_fitMode);
        }
        m_view->resetTransform();
        m_overlayScrollBars->sync();
        emit zoomChanged(0.0);
        return;
    }

    if (m_fitMode)
    {
        if (auto* directView = directImageView(m_directView))
        {
            directView->setFitMode(true);
            emit zoomChanged(zoomPercent());
            return;
        }
        const QSize viewportSize = m_view->viewport()->size();
        if (viewportSize.width() <= 0 || viewportSize.height() <= 0)
        {
            return;
        }

        m_view->resetTransform();
        // Calculate fit scale considering physical aspect ratio
        const qreal displayWidth = static_cast<qreal>(m_displaySize.width());
        const qreal displayHeight = static_cast<qreal>(m_displaySize.height()) * m_pixelAspectRatio;

        const qreal scaleX = static_cast<qreal>(viewportSize.width()) / displayWidth;
        const qreal scaleY = static_cast<qreal>(viewportSize.height()) / displayHeight;
        const qreal fitScale = std::min(scaleX, scaleY);

        m_view->scale(fitScale, fitScale * m_pixelAspectRatio);
        m_view->centerOn(m_imageItem);
        m_overlayScrollBars->sync();
        emit zoomChanged(zoomPercent());
    }
    else
    {
        if (auto* directView = directImageView(m_directView))
        {
            directView->setZoomFactor(m_zoomFactor);
            emit zoomChanged(zoomPercent());
            return;
        }
        m_view->resetTransform();
        // Manual zoom factor is applied to horizontal axis, and vertical axis is adjusted by aspect ratio
        m_view->scale(m_zoomFactor, m_zoomFactor * m_pixelAspectRatio);
        m_view->centerOn(m_imageItem);
        m_overlayScrollBars->sync();
        emit zoomChanged(zoomPercent());
    }
}

void ImageViewWidget::updateSceneContent()
{
    if (m_image.isNull())
    {
        static_cast<ImageGraphicsItem*>(m_imageItem)->setImage(QImage());
        m_displaySize = {};
        m_lineProfileOverlay->setImageSize(QSize());
        m_scene->setSceneRect(QRectF());
        return;
    }

    QElapsedTimer updateTimer;
    if (lcImageWidgetPerf().isDebugEnabled())
    {
        updateTimer.start();
    }
    static_cast<ImageGraphicsItem*>(m_imageItem)->setImage(m_image);
    if (lcImageWidgetPerf().isDebugEnabled())
    {
        recordImageWidgetPerf(
            updateTimer.elapsed(),
            m_image.format(),
            m_image.width(),
            m_image.height());
    }
    QRectF sceneRect = m_imageItem->boundingRect();
    sceneRect.adjust(0.0, 0.0, -kSceneEdgeEpsilon, -kSceneEdgeEpsilon);
    m_scene->setSceneRect(sceneRect);
    m_lineProfileOverlay->setImageSize(m_image.size());
}

void ImageViewWidget::updateHoverInfo(const QPointF& scenePosition)
{
    const QImage& hoverImage = !m_hoverSourceImage.isNull() ? m_hoverSourceImage : m_image;
    if (!hasDisplayImage() || (hoverImage.isNull() && !m_hoverTextProvider))
    {
        m_lastHoverX = -1;
        m_lastHoverY = -1;
        emit hoverInfoChanged(QString());
        return;
    }

    const int x = static_cast<int>(std::floor(scenePosition.x()));
    const int y = static_cast<int>(std::floor(scenePosition.y()));

    if (x == m_lastHoverX && y == m_lastHoverY && !m_hoverRefreshRequested)
    {
        return;
    }

    m_lastHoverX = x;
    m_lastHoverY = y;
    m_hoverRefreshRequested = false;

    if (x < 0 || y < 0 || x >= m_displaySize.width() || y >= m_displaySize.height())
    {
        emit hoverInfoChanged(QString());
        return;
    }

    QString pixelText;
    if (m_hoverTextProvider)
    {
        pixelText = m_hoverTextProvider(QPoint(x, y));
    }
    else if (hoverImage.isNull())
    {
        pixelText = tr("X%1 Y%2").arg(x).arg(y);
    }
    else if (hoverImage.depth() == 16 && hoverImage.format() == QImage::Format_Grayscale16)
    {
        const auto* line = reinterpret_cast<const quint16*>(hoverImage.constScanLine(y));
        const quint16 value = line[x];
        pixelText = tr("X%1 Y%2 | Mono %3 (%4)")
            .arg(x)
            .arg(y)
            .arg(value)
            .arg(QString::number(value, 16).rightJustified(4, QLatin1Char('0')).toUpper());
    }
    else
    {
        const QColor color = hoverImage.pixelColor(x, y);
        if (hoverImage.isGrayscale())
        {
            pixelText = tr("X%1 Y%2 | Mono %3")
                .arg(x)
                .arg(y)
                .arg(color.value());
        }
        else
        {
            pixelText = tr("X%1 Y%2 | RGB %3 %4 %5")
                .arg(x)
                .arg(y)
                .arg(color.red())
                .arg(color.green())
                .arg(color.blue());
        }
    }

    emit hoverInfoChanged(pixelText);
}

void ImageViewWidget::updateHoverInfoAtCursor()
{
    if (m_view == nullptr || !hasDisplayImage())
    {
        updateHoverInfo(QPointF());
        return;
    }

    const QPoint viewportPosition = m_view->viewport()->mapFromGlobal(QCursor::pos());
    if (auto* directView = directImageView(m_directView))
    {
        const QPoint directPosition = directView->mapFromGlobal(QCursor::pos());
        if (!directView->rect().contains(directPosition))
        {
            return;
        }
        updateHoverInfo(directView->imagePointAtGlobal(QCursor::pos()));
        return;
    }
    if (!m_view->viewport()->rect().contains(viewportPosition))
    {
        return;
    }

    updateHoverInfo(m_view->mapToScene(viewportPosition));
}

void ImageViewWidget::scheduleViewportRefresh()
{
    if (m_viewportRefreshPending || m_view == nullptr || m_scene == nullptr)
    {
        return;
    }

    m_viewportRefreshPending = true;
    QTimer::singleShot(0, this, [this]()
    {
        m_viewportRefreshPending = false;
        if (m_view == nullptr || m_scene == nullptr)
        {
            return;
        }

        if (m_imageItem)
        {
            m_imageItem->update();
        }
        if (m_directView)
        {
            m_directView->update();
            return;
        }
        m_scene->update(m_scene->sceneRect());
        m_view->viewport()->update();
        m_view->update();

    });
}

bool ImageViewWidget::hasDisplayImage() const noexcept
{
    return m_displaySize.isValid() && !m_displaySize.isEmpty();
}

bool ImageViewWidget::shouldProcessPointerUpdate()
{
    if (!m_pointerUpdateTimer.isValid())
    {
        m_pointerUpdateTimer.start();
        return true;
    }
    if (m_pointerUpdateTimer.elapsed() < kPointerUpdateIntervalMs)
    {
        return false;
    }
    m_pointerUpdateTimer.restart();
    return true;
}
