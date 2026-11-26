/**
 * Manual GraphicsEngine window for live-frame checks.
 *
 * One GraphicsEngine sits beside the scenario buttons. Producers run off the
 * GUI thread. Most scenarios submit through Strict admission, so the next
 * frame is built only after the previous frame is painted; the LatestOnly
 * fairness scenario intentionally floods one source instead.
 */

#include "engine/GraphicsEngine.h"
#include "engine/GraphicsFileDialog.h"
#include "engine/GraphicsFrame.h"
#include "engine/GraphicsImage.h"
#include "engine/GraphicsMessageBox.h"
#include "engine/GraphicsPresentation.h"
#include "LiveMeasurementScenario.h"

#ifdef GRAPHICSENGINE_LIVE_HARNESS_HAS_RESOURCES
#include "Chrome/ThemedFileDialog.h"
#include "Chrome/ThemedMessageBox.h"
#include "Resources.h"
#endif

#include <QApplication>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMainWindow>
#include <QPushButton>
#include <QScrollArea>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace
{
constexpr int kFormatWidth = 3840;
constexpr int kFormatHeight = 2160;

struct FormatScenario
{
    const char* label;
    GraphicsImagePixelFormat format;
    /** Producer-declared mono code width; 0 leaves the format default. */
    std::uint8_t declaredMonoBits = 0U;
};

constexpr FormatScenario kFormatScenarios[] = {
    {"Mono8 (direct)", GraphicsImagePixelFormat::Mono8},
    {"Mono10 packed", GraphicsImagePixelFormat::Mono10Packed},
    {"Mono12 packed", GraphicsImagePixelFormat::Mono12Packed},
    {"Mono16 (direct)", GraphicsImagePixelFormat::Mono16},
    {"Mono32", GraphicsImagePixelFormat::Mono32},
    // GE-28: an 8-bit display container must ignore a wider declared code
    // width; a 16-bit container keeps its Mono window.
    {"Mono8 + declared 12 bit", GraphicsImagePixelFormat::Mono8, 12U},
    {"Mono32 + declared 12 bit", GraphicsImagePixelFormat::Mono32, 12U},
    {"Mono16 + declared 12 bit", GraphicsImagePixelFormat::Mono16, 12U},
    {"RGB24 (direct)", GraphicsImagePixelFormat::RGB24},
    {"RGBA32", GraphicsImagePixelFormat::RGBA32},
    {"RGB10 packed", GraphicsImagePixelFormat::RGB10Packed},
    {"RGB48", GraphicsImagePixelFormat::RGB48},
    {"BGRA64", GraphicsImagePixelFormat::BGRA64},
    {"YCbCr 4:2:2", GraphicsImagePixelFormat::YCbCr422_8},
    {"Bayer RG8", GraphicsImagePixelFormat::BayerRG8},
    {"Bayer RG12", GraphicsImagePixelFormat::BayerRG12},
    {"Bayer RG16", GraphicsImagePixelFormat::BayerRG16},
    {"BiColor RGBG8", GraphicsImagePixelFormat::BiColorRGBG8},
    {"BiColor RGBG12", GraphicsImagePixelFormat::BiColorRGBG12},
};

enum class Scenario
{
    None,
    /** Small native Mono8 stream for interactive ROI/measurement checks. */
    Measurement,
    Format,
    MultiSource,
    /** GE-47/GE-33: range resources grow and shrink; auxiliary fields carry masked stripes. */
    RangeSources,
    /** GE-34: each run clears the view and streams a point cloud at a new Z offset. */
    PointCloudRestart,
    /** GE-46: a live point cloud about 10^6 units from the origin, for Recenter coordinates. */
    OffsetOriginCloud,
    /** GE-37/GE-43: one 12 MP range resource whose invalid pattern changes every 10th frame. */
    LargeRange,
    /** GE-31: one LatestOnly source refills continuously while another updates at 2 Hz. */
    LatestOnlyFairness
};

constexpr int kRangeWidth = 320;
constexpr int kRangeHeight = 240;
constexpr int kMaxRangeSources = 6;
constexpr int kCloudSide = 200;
constexpr double kOffsetOrigin = 1.0e6;
/** Grid pitch that float32 stores exactly near kOffsetOrigin, where its spacing is 1/16. */
constexpr double kOffsetCloudPitch = 0.125;
constexpr int kLargeRangeWidth = 4000;
constexpr int kLargeRangeHeight = 3000;

/**
 * Builds one 12 MP range frame. The Z wave moves every frame (stable
 * topology); a NaN band moves every 10th frame (topology change).
 */
RangeFrame makeLargeRangeFrame(const std::uint64_t frameIndex)
{
    RangeFrame frame;
    frame.width = kLargeRangeWidth;
    frame.height = kLargeRangeHeight;
    frame.xScale = 0.01;
    frame.yScale = 0.01;
    const std::size_t count = static_cast<std::size_t>(kLargeRangeWidth) * kLargeRangeHeight;
    frame.zValues.resize(count);
    frame.intensity.resize(count);
    const double phase = static_cast<double>(frameIndex) * 0.2;
    const int band = static_cast<int>(((frameIndex / 10U) * 200U) % static_cast<std::uint64_t>(kLargeRangeHeight));
#pragma omp parallel for schedule(static)
    for (int y = 0; y < kLargeRangeHeight; ++y)
    {
        const bool invalidRow = std::abs(y - band) < 40;
        for (int x = 0; x < kLargeRangeWidth; ++x)
        {
            const std::size_t index = static_cast<std::size_t>(y) * kLargeRangeWidth + x;
            frame.zValues[index] = invalidRow
                ? std::numeric_limits<float>::quiet_NaN()
                : static_cast<float>(3.0 * std::sin(x * 0.004 + phase) + 2.0 * std::cos(y * 0.003));
            frame.intensity[index] = static_cast<float>((x / 16 + y / 16) % 256);
        }
    }
    return frame;
}

/**
 * Builds one organized range frame with a moving wave. Intensity and
 * Confidence carry a masked stripe of out-of-scale values: a correct view
 * draws it as invalid data and excludes it from automatic color ranges.
 */
RangeFrame makeRangeFrame(const int sourceIndex, const std::uint64_t frameIndex)
{
    RangeFrame frame;
    frame.width = kRangeWidth;
    frame.height = kRangeHeight;
    const std::size_t count = static_cast<std::size_t>(kRangeWidth) * kRangeHeight;
    frame.zValues.resize(count);
    frame.intensity.resize(count);
    frame.confidence.resize(count);
    frame.intensityValidMask.assign(count, 1U);
    frame.confidenceValidMask.assign(count, 1U);
    const double phase = static_cast<double>(frameIndex) * 0.15 + sourceIndex;
    const int stripe = static_cast<int>((frameIndex * 4U) % static_cast<std::uint64_t>(kRangeWidth));
    for (int y = 0; y < kRangeHeight; ++y)
    {
        for (int x = 0; x < kRangeWidth; ++x)
        {
            const std::size_t index = static_cast<std::size_t>(y) * kRangeWidth + x;
            frame.zValues[index] = static_cast<float>(
                10.0 * std::sin(x * 0.05 + phase) + 5.0 * std::cos(y * 0.04));
            frame.intensity[index] = static_cast<float>(100 + (x + y) % 100);
            frame.confidence[index] = static_cast<float>(y) / kRangeHeight;
            if (std::abs(x - stripe) < 6)
            {
                frame.intensity[index] = 1.0e6F;
                frame.intensityValidMask[index] = 0U;
                frame.confidence[index] = 1.0e6F;
                frame.confidenceValidMask[index] = 0U;
            }
        }
    }
    return frame;
}

PointCloudData makePointCloud(const double zOffset, const std::uint64_t frameIndex)
{
    PointCloudData cloud;
    cloud.xyz.reserve(static_cast<std::size_t>(kCloudSide) * kCloudSide * 3U);
    const double phase = static_cast<double>(frameIndex) * 0.1;
    for (int y = 0; y < kCloudSide; ++y)
    {
        for (int x = 0; x < kCloudSide; ++x)
        {
            cloud.xyz.push_back(static_cast<float>(x));
            cloud.xyz.push_back(static_cast<float>(y));
            cloud.xyz.push_back(static_cast<float>(
                zOffset + 20.0 * std::sin(x * 0.06 + phase) * std::cos(y * 0.06)));
        }
    }
    return cloud;
}

/**
 * Grid whose X and Y start at kOffsetOrigin. Those coordinates are exact in
 * float32, so points that shake while the camera moves show render jitter,
 * not quantized data. Z is a slow wave so every frame is a new upload.
 */
PointCloudData makeOffsetOriginCloud(const std::uint64_t frameIndex)
{
    PointCloudData cloud;
    cloud.xyz.reserve(static_cast<std::size_t>(kCloudSide) * kCloudSide * 3U);
    const double phase = static_cast<double>(frameIndex) * 0.05;
    for (int y = 0; y < kCloudSide; ++y)
    {
        for (int x = 0; x < kCloudSide; ++x)
        {
            cloud.xyz.push_back(static_cast<float>(kOffsetOrigin + x * kOffsetCloudPitch));
            cloud.xyz.push_back(static_cast<float>(kOffsetOrigin + y * kOffsetCloudPitch));
            cloud.xyz.push_back(static_cast<float>(2.0 * std::sin(x * 0.06 + phase) * std::cos(y * 0.06)));
        }
    }
    return cloud;
}

GraphicsImage makeImage(const GraphicsImagePixelFormat format, const int width, const int height)
{
    const int stride = static_cast<int>(GraphicsImageValidation::minimumRowBytes(format, width));
    const auto size = static_cast<std::size_t>(stride) * static_cast<std::size_t>(height);
    auto* const bytes = new std::uint8_t[size];
    GraphicsImage image;
    image.storage = std::shared_ptr<const std::uint8_t>(
        bytes,
        std::default_delete<std::uint8_t[]>());
    image.size = size;
    image.width = width;
    image.height = height;
    image.stride = stride;
    image.pixelFormat = format;
    image.bitsPerPixel = GraphicsImageValidation::packedBitsPerPixel(format);
    return image;
}

void paintBayer(std::uint8_t* bytes, const int width, const int height, const std::uint64_t index)
{
    auto* const samples = reinterpret_cast<std::uint16_t*>(bytes);
    const int bar = static_cast<int>((index * 24U) % static_cast<std::uint64_t>(width));
    for (int y = 0; y < height; ++y)
    {
        std::uint16_t* const row = samples + static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
        for (int x = 0; x < width; ++x)
        {
            row[x] = std::abs(x - bar) < 64 ? static_cast<std::uint16_t>(62000) : static_cast<std::uint16_t>(2500);
        }
    }
}

void paintRgb(std::uint8_t* bytes, const int width, const int height, const int stride, const std::uint64_t index)
{
    const int bar = static_cast<int>((index * 12U) % static_cast<std::uint64_t>(width));
    for (int y = 0; y < height; ++y)
    {
        std::uint8_t* const row = bytes + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride);
        for (int x = 0; x < width; ++x)
        {
            std::uint8_t* const pixel = row + static_cast<std::size_t>(x) * 3U;
            pixel[0] = static_cast<std::uint8_t>((x * 255) / width);
            pixel[1] = static_cast<std::uint8_t>((index * 8U) & 255U);
            pixel[2] = static_cast<std::uint8_t>((y * 255) / height);
            if (std::abs(x - bar) < 24)
            {
                pixel[0] = 255;
                pixel[1] = 255;
                pixel[2] = 255;
            }
        }
    }
}

void paintMono(std::uint8_t* bytes, const int width, const int height, const int stride, const std::uint64_t index)
{
    const int bar = static_cast<int>((index * 6U) % static_cast<std::uint64_t>(height));
    for (int y = 0; y < height; ++y)
    {
        std::uint8_t* const row = bytes + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride);
        const bool onBar = std::abs(y - bar) < 16;
        for (int x = 0; x < width; ++x)
        {
            const int shade = onBar ? 240 : (x * 200) / width;
            row[x] = static_cast<std::uint8_t>((shade + static_cast<int>(index * 3U)) & 255);
        }
    }
}

void paintPackedOrWide(
    std::uint8_t* bytes,
    const int width,
    const int height,
    const int stride,
    const std::uint64_t index)
{
    const int bar = static_cast<int>((index * 24U) % static_cast<std::uint64_t>(width));
    const int barBegin = std::clamp(bar - 64, 0, width) * stride / width;
    const int barEnd = std::clamp(bar + 64, 0, width) * stride / width;
    for (int y = 0; y < height; ++y)
    {
        std::uint8_t* const row = bytes + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride);
        std::fill(row, row + stride, static_cast<std::uint8_t>((y + index * 3U) & 0xFFU));
        std::fill(row + barBegin, row + barEnd, static_cast<std::uint8_t>(0xF0U));
    }
}

void paintFormat(GraphicsImage& image, const std::uint64_t index)
{
    auto* const bytes = const_cast<std::uint8_t*>(image.data());
    switch (image.pixelFormat)
    {
    case GraphicsImagePixelFormat::Mono8:
        paintMono(bytes, image.width, image.height, image.stride, index);
        return;
    case GraphicsImagePixelFormat::RGB24:
        paintRgb(bytes, image.width, image.height, image.stride, index);
        return;
    case GraphicsImagePixelFormat::BayerRG16:
        paintBayer(bytes, image.width, image.height, index);
        return;
    default:
        paintPackedOrWide(bytes, image.width, image.height, image.stride, index);
        return;
    }
}
}

class GraphicsEngineLiveHarness final : public QMainWindow
{
public:
    explicit GraphicsEngineLiveHarness(QWidget* parent = nullptr)
        : QMainWindow(parent)
        , m_engine(new GraphicsEngine(this))
    {
        setWindowTitle(QStringLiteral("GraphicsEngine live harness"));
        auto* content = new QWidget(this);
        setCentralWidget(content);
        auto* root = new QHBoxLayout(content);
        root->setContentsMargins(8, 8, 8, 8);
        root->addWidget(m_engine, 1);
        m_measurements = new LiveMeasurementScenario(m_engine, this);

        auto* panel = new QWidget(this);
        panel->setFixedWidth(280);
        auto* side = new QVBoxLayout(panel);
        side->addWidget(new QLabel(QStringLiteral("Scenarios"), panel));
        m_measurementButton = new QPushButton(QStringLiteral("Measurement stream"), panel);
        side->addWidget(m_measurementButton);
        connect(m_measurementButton, &QPushButton::clicked, this, [this]() { start(Scenario::Measurement); });

        m_formatCombo = new QComboBox(panel);
        for (int index = 0; index < static_cast<int>(std::size(kFormatScenarios)); ++index)
        {
            m_formatCombo->addItem(QString::fromLatin1(kFormatScenarios[index].label), index);
        }
        m_formatCombo->setCurrentText(QStringLiteral("Bayer RG16"));
        m_formatButton = new QPushButton(QStringLiteral("Selected format stream"), panel);
        m_multiButton = new QPushButton(QStringLiteral("Three 2D sources"), panel);
        m_rangeButton = new QPushButton(QStringLiteral("Growing range sources"), panel);
        m_cloudButton = new QPushButton(QStringLiteral("Point cloud restart"), panel);
        m_offsetCloudButton = new QPushButton(QStringLiteral("Offset-origin point cloud"), panel);
        m_largeRangeButton = new QPushButton(QStringLiteral("12 MP range stream"), panel);
        m_fairnessButton = new QPushButton(QStringLiteral("LatestOnly fast + slow"), panel);
        m_stopButton = new QPushButton(QStringLiteral("Stop"), panel);
        m_stopButton->setEnabled(false);
        side->addWidget(m_formatCombo);
        side->addWidget(m_formatButton);
        side->addWidget(m_multiButton);
        side->addWidget(m_rangeButton);
        side->addWidget(m_cloudButton);
        side->addWidget(m_offsetCloudButton);
        side->addWidget(m_largeRangeButton);
        side->addWidget(m_fairnessButton);
        side->addWidget(m_stopButton);

        auto* help = new QLabel(
            QStringLiteral(
                "The selected 3840×2160 format is submitted one frame at a time. "
                "The producer blocks until Strict admission paints the previous frame, "
                "the same sequencing as ready().\n\n"
                "Fit resamples that frame on the CPU. Turn Fit off and zoom to convert only the viewport tile.\n\n"
                "Three independent sources run at RGB 20 Hz, Mono 7 Hz, and Bayer 3 Hz. "
                "Switch tabs and leave the pointer still while frames continue.\n\n"
                "Growing range sources cycles 1 to 6 range resources at 10 Hz. Hover and change "
                "range settings while the count changes; in Surface3D, Intensity and Confidence "
                "show a moving masked stripe that must draw black without stretching the color range.\n\n"
                "12 MP range stream sends 4000x3000 range frames through Strict admission; switch "
                "between Range2D, Surface3D, and PointCloud3D while it runs. A NaN band moves every "
                "10th frame and changes the surface topology.\n\n"
                "Point cloud restart clears the view and raises Z by 100 on every start. With "
                "FirstFrame color range, each start must re-pin the colors.\n\n"
                "Offset-origin point cloud streams a grid 10^6 units from the origin. In "
                "PointCloud3D, zoom in and rotate: with Point Cloud > Recenter coordinates off "
                "the points shake; turning it on must stop the shaking without moving the camera.\n\n"
                "LatestOnly fast + slow floods one source while the other updates at 2 Hz; "
                "the slow source must still be presented at 2 Hz. Status shows every "
                "ingress outcome (presented, skipped, coalesced, stale, cancelled)."),
            panel);
        help->setWordWrap(true);
        auto* helpScroll = new QScrollArea(panel);
        helpScroll->setWidgetResizable(true);
        helpScroll->setFrameShape(QFrame::NoFrame);
        helpScroll->setWidget(help);
        side->addWidget(helpScroll, 1);
        m_status = new QLabel(QStringLiteral("Idle"), panel);
        m_status->setWordWrap(true);
        side->addWidget(m_status);
        root->addWidget(panel);

        connect(m_formatButton, &QPushButton::clicked, this, [this]()
        {
            start(Scenario::Format);
        });
        connect(m_multiButton, &QPushButton::clicked, this, [this]()
        {
            start(Scenario::MultiSource);
        });
        connect(m_rangeButton, &QPushButton::clicked, this, [this]()
        {
            start(Scenario::RangeSources);
        });
        connect(m_cloudButton, &QPushButton::clicked, this, [this]()
        {
            start(Scenario::PointCloudRestart);
        });
        connect(m_offsetCloudButton, &QPushButton::clicked, this, [this]()
        {
            start(Scenario::OffsetOriginCloud);
        });
        connect(m_largeRangeButton, &QPushButton::clicked, this, [this]()
        {
            start(Scenario::LargeRange);
        });
        connect(m_fairnessButton, &QPushButton::clicked, this, [this]()
        {
            start(Scenario::LatestOnlyFairness);
        });
        connect(m_stopButton, &QPushButton::clicked, this, [this]()
        {
            requestStop();
        });

        m_statusTimer.setInterval(250);
        connect(&m_statusTimer, &QTimer::timeout, this, [this]()
        {
            refreshStatus();
        });
        m_statusTimer.start();
    }

    /** Starts measurement input in this harness, optionally seeding native ROI actions. */
    void startMeasurements(bool seed)
    {
        m_seedMeasurements = seed;
        start(Scenario::Measurement);
    }

    void runMeasurementSmoke(const QString& directory) { m_measurements->runSmoke(directory); }

    ~GraphicsEngineLiveHarness() override
    {
        m_stop.store(true);
        while (m_worker.joinable())
        {
            QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 20);
            if (m_threadDone.load())
            {
                m_worker.join();
            }
        }
        delete m_measurements;
        m_measurements = nullptr;
    }

private:
    void start(const Scenario scenario)
    {
        if (m_worker.joinable())
        {
            return;
        }
        m_scenario = scenario;
        m_stop.store(false);
        m_threadDone.store(false);
        m_submitted.store(0);
        m_fastApplied.store(0);
        m_slowApplied.store(0);
        m_slowSubmitted.store(0);
        m_rangeSourceCount.store(0);
        m_engine->resetPresentationStats();
        m_measurements->setEnabled(scenario == Scenario::Measurement, m_seedMeasurements);
        m_seedMeasurements = false;
        const FormatScenario& selected =
            kFormatScenarios[std::clamp(m_formatCombo->currentData().toInt(),
                                        0,
                                        static_cast<int>(std::size(kFormatScenarios)) - 1)];
        m_format = selected.format;
        m_declaredMonoBits = selected.declaredMonoBits;
        m_formatName = m_formatCombo->currentText();
        bool sourcesAccepted = true;
        switch (scenario)
        {
        case Scenario::Measurement:
            m_engine->clearData();
            sourcesAccepted = m_engine->setSources({{0U, "measurement", "Mono8 measurement"}});
            break;
        case Scenario::Format:
            sourcesAccepted = m_engine->setSources({{0U, "format", m_formatName.toStdString()}});
            break;
        case Scenario::MultiSource:
            sourcesAccepted = m_engine->setSources({
                {0U, "rgb", "RGB"},
                {1U, "mono", "Mono"},
                {2U, "bayer", "Bayer"}});
            break;
        case Scenario::LatestOnlyFairness:
            sourcesAccepted = m_engine->setSources({
                {0U, "fast", "Fast (continuous)"},
                {1U, "slow", "Slow (2 Hz)"}});
            break;
        case Scenario::RangeSources:
            // Unnamed GraphicsFrames route through the frame path, where
            // every range resource becomes one 2D source page.
            break;
        case Scenario::LargeRange:
            break;
        case Scenario::PointCloudRestart:
            // Each run is a new stream; clear() must re-arm FirstFrame.
            m_engine->clearData();
            ++m_cloudRun;
            break;
        case Scenario::OffsetOriginCloud:
            // Start from an empty view so the camera fits the distant cloud.
            m_engine->clearData();
            break;
        case Scenario::None:
            return;
        }
        if (!sourcesAccepted)
        {
            m_status->setText(QStringLiteral("Source registration failed"));
            return;
        }
        setRunning(true);
        m_worker = std::thread([this, scenario]()
        {
            switch (scenario)
            {
            case Scenario::Measurement:
                runMeasurements();
                break;
            case Scenario::Format:
                runFormat(m_format, m_formatName);
                break;
            case Scenario::MultiSource:
                runMultiSource();
                break;
            case Scenario::RangeSources:
                runRangeSources();
                break;
            case Scenario::PointCloudRestart:
                runPointCloud(static_cast<double>(m_cloudRun) * 100.0);
                break;
            case Scenario::OffsetOriginCloud:
                runOffsetOriginCloud();
                break;
            case Scenario::LargeRange:
                runLargeRange();
                break;
            case Scenario::LatestOnlyFairness:
                runLatestOnlyFairness();
                break;
            case Scenario::None:
                break;
            }
            m_threadDone.store(true);
            QMetaObject::invokeMethod(this, [this]()
            {
                if (m_worker.joinable())
                {
                    m_worker.join();
                }
                m_scenario = Scenario::None;
                setRunning(false);
                refreshStatus();
            }, Qt::QueuedConnection);
        });
    }

    void requestStop()
    {
        m_stop.store(true);
        m_stopButton->setEnabled(false);
    }

    void setRunning(const bool running)
    {
        m_measurementButton->setEnabled(!running);
        m_formatCombo->setEnabled(!running);
        m_formatButton->setEnabled(!running);
        m_multiButton->setEnabled(!running);
        m_rangeButton->setEnabled(!running);
        m_cloudButton->setEnabled(!running);
        m_offsetCloudButton->setEnabled(!running);
        m_largeRangeButton->setEnabled(!running);
        m_fairnessButton->setEnabled(!running);
        m_stopButton->setEnabled(running);
    }

    void runMeasurements()
    {
        std::uint64_t index = 0;
        while (!m_stop.load())
        {
            auto image = makeImage(GraphicsImagePixelFormat::Mono8, 640, 360);
            paintFormat(image, index);
            GraphicsPresentationFrame presentation;
            presentation.sourceId = "measurement";
            presentation.frameSequence = ++index;
            presentation.payload.metadata.frameIndex = index;
            presentation.payload.metadata.frameId = std::to_string(index);
            presentation.payload.addImage("image", std::move(image), "Mono8 measurement");
            m_submitted.fetch_add(1);
            if (!m_engine->submitPresentation(std::move(presentation), GraphicsPresentationPolicy::Strict)) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }

    void runRangeSources()
    {
        std::uint64_t index = 0;
        while (!m_stop.load())
        {
            // 1..6 resources, one step every 2 s: growth reallocates source
            // entries and shrinkage removes them while pages stay retained.
            const int count = 1 + static_cast<int>((index / 20U) % kMaxRangeSources);
            m_rangeSourceCount.store(count);
            GraphicsPresentationFrame presentation;
            presentation.frameSequence = index + 1U;
            presentation.payload.metadata.frameIndex = index + 1U;
            for (int source = 0; source < count; ++source)
            {
                const std::string id = "range." + std::to_string(source);
                presentation.payload.addRange(
                    id, makeRangeFrame(source, index), "Range " + std::to_string(source + 1));
            }
            m_submitted.fetch_add(1);
            if (!m_engine->submitPresentation(
                std::move(presentation), GraphicsPresentationPolicy::Strict))
            {
                break;
            }
            ++index;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }

    void runLargeRange()
    {
        std::uint64_t index = 0;
        while (!m_stop.load())
        {
            GraphicsPresentationFrame presentation;
            presentation.frameSequence = index + 1U;
            presentation.payload.metadata.frameIndex = index + 1U;
            presentation.payload.addRange("range.12mp", makeLargeRangeFrame(index), "Range 12 MP");
            m_submitted.fetch_add(1);
            if (!m_engine->submitPresentation(std::move(presentation), GraphicsPresentationPolicy::Strict))
            {
                break;
            }
            ++index;
        }
    }

    void runPointCloud(const double zOffset)
    {
        std::uint64_t index = 0;
        while (!m_stop.load())
        {
            GraphicsPresentationFrame presentation;
            presentation.frameSequence = index + 1U;
            presentation.payload.metadata.frameIndex = index + 1U;
            presentation.payload.addPointCloud(
                "cloud", makePointCloud(zOffset, index), "Point cloud");
            m_submitted.fetch_add(1);
            if (!m_engine->submitPresentation(
                std::move(presentation), GraphicsPresentationPolicy::Strict))
            {
                break;
            }
            ++index;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }

    void runOffsetOriginCloud()
    {
        std::uint64_t index = 0;
        while (!m_stop.load())
        {
            GraphicsPresentationFrame presentation;
            presentation.frameSequence = index + 1U;
            presentation.payload.metadata.frameIndex = index + 1U;
            presentation.payload.addPointCloud(
                "cloud", makeOffsetOriginCloud(index), "Offset-origin point cloud");
            m_submitted.fetch_add(1);
            if (!m_engine->submitPresentation(
                std::move(presentation), GraphicsPresentationPolicy::Strict))
            {
                break;
            }
            ++index;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }

    void runLatestOnlyFairness()
    {
        using clock = std::chrono::steady_clock;
        constexpr int width = 640;
        constexpr int height = 480;
        std::uint64_t fastIndex = 0;
        std::uint64_t slowIndex = 0;
        auto nextSlow = clock::now();
        while (!m_stop.load())
        {
            const auto now = clock::now();
            if (now >= nextSlow)
            {
                GraphicsImage slow = makeImage(GraphicsImagePixelFormat::Mono8, width, height);
                paintMono(const_cast<std::uint8_t*>(slow.data()), width, height, slow.stride, slowIndex * 10U);
                GraphicsPresentationFrame presentation;
                presentation.sourceId = "slow";
                presentation.frameSequence = ++slowIndex;
                presentation.payload.addImage("image", std::move(slow), "Slow");
                presentation.onApplied = [this]() { m_slowApplied.fetch_add(1); };
                m_slowSubmitted.fetch_add(1);
                m_submitted.fetch_add(1);
                (void)m_engine->submitPresentation(
                    std::move(presentation), GraphicsPresentationPolicy::LatestOnly);
                nextSlow = now + std::chrono::milliseconds(500);
            }

            GraphicsImage fast = makeImage(GraphicsImagePixelFormat::RGB24, width, height);
            paintRgb(const_cast<std::uint8_t*>(fast.data()), width, height, fast.stride, fastIndex);
            GraphicsPresentationFrame presentation;
            presentation.sourceId = "fast";
            presentation.frameSequence = ++fastIndex;
            presentation.payload.addImage("image", std::move(fast), "Fast");
            presentation.onApplied = [this]() { m_fastApplied.fetch_add(1); };
            m_submitted.fetch_add(1);
            (void)m_engine->submitPresentation(
                std::move(presentation), GraphicsPresentationPolicy::LatestOnly);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    void runFormat(const GraphicsImagePixelFormat format, const QString& title)
    {
        std::uint64_t index = 0;
        while (!m_stop.load())
        {
            GraphicsImage image = makeImage(format, kFormatWidth, kFormatHeight);
            image.declaredMonoSourceBits = m_declaredMonoBits;
            paintFormat(image, index);

            GraphicsPresentationFrame presentation;
            presentation.frameSequence = index + 1U;
            presentation.sourceId = "format";
            presentation.payload.metadata.frameIndex = index + 1U;
            presentation.payload.metadata.sourceName = "format";
            presentation.payload.addImage(
                "format", std::move(image), title.toStdString(), "format");
            m_submitted.fetch_add(1);
            if (!m_engine->submitPresentation(
                std::move(presentation), GraphicsPresentationPolicy::Strict))
            {
                break;
            }
            ++index;
        }
    }

    void runMultiSource()
    {
        using clock = std::chrono::steady_clock;
        constexpr int rgbWidth = 960;
        constexpr int rgbHeight = 540;
        constexpr int monoWidth = 800;
        constexpr int monoHeight = 600;
        constexpr int bayerWidth = 640;
        constexpr int bayerHeight = 480;

        std::uint64_t rgbIndex = 0;
        std::uint64_t monoIndex = 0;
        std::uint64_t bayerIndex = 0;
        std::uint64_t sequence = 0;
        auto nextRgb = clock::now();
        auto nextMono = clock::now();
        auto nextBayer = clock::now();

        auto publish = [&](const char* sourceId, GraphicsImage image, const char* title)
        {
            GraphicsPresentationFrame presentation;
            presentation.frameSequence = ++sequence;
            presentation.sourceId = sourceId;
            presentation.payload.metadata.frameIndex = sequence;
            presentation.payload.metadata.sourceName = sourceId;
            presentation.payload.addImage("image", std::move(image), title);
            m_submitted.fetch_add(1);
            return m_engine->submitPresentation(
                std::move(presentation), GraphicsPresentationPolicy::Strict);
        };

        while (!m_stop.load())
        {
            const auto now = clock::now();
            if (now >= nextRgb)
            {
                GraphicsImage rgb = makeImage(GraphicsImagePixelFormat::RGB24, rgbWidth, rgbHeight);
                paintRgb(const_cast<std::uint8_t*>(rgb.data()), rgb.width, rgb.height, rgb.stride, rgbIndex);
                ++rgbIndex;
                nextRgb = now + std::chrono::milliseconds(50);
                if (!publish("rgb", std::move(rgb), "RGB"))
                {
                    break;
                }
            }
            if (now >= nextMono)
            {
                GraphicsImage mono = makeImage(GraphicsImagePixelFormat::Mono8, monoWidth, monoHeight);
                paintMono(const_cast<std::uint8_t*>(mono.data()), mono.width, mono.height, mono.stride, monoIndex);
                ++monoIndex;
                nextMono = now + std::chrono::milliseconds(140);
                if (!publish("mono", std::move(mono), "Mono"))
                {
                    break;
                }
            }
            if (now >= nextBayer)
            {
                GraphicsImage bayer = makeImage(GraphicsImagePixelFormat::BayerRG8, bayerWidth, bayerHeight);
                auto* const samples = const_cast<std::uint8_t*>(bayer.data());
                const int bar = static_cast<int>((bayerIndex * 8U) % static_cast<std::uint64_t>(bayer.width));
                for (int y = 0; y < bayer.height; ++y)
                {
                    std::uint8_t* const row = samples + static_cast<std::size_t>(y) * static_cast<std::size_t>(bayer.stride);
                    for (int x = 0; x < bayer.width; ++x)
                    {
                        row[x] = std::abs(x - bar) < 20 ? static_cast<std::uint8_t>(230) : static_cast<std::uint8_t>(30);
                    }
                }
                ++bayerIndex;
                nextBayer = now + std::chrono::milliseconds(330);
                if (!publish("bayer", std::move(bayer), "Bayer"))
                {
                    break;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    void refreshStatus()
    {
        if (m_scenario == Scenario::None && !m_worker.joinable())
        {
            m_status->setText(QStringLiteral("Idle"));
            return;
        }
        if (m_scenario == Scenario::Measurement)
        {
            const bool running = !m_stop.load() && !m_threadDone.load();
            m_status->setText(QStringLiteral("Mono8 measurement · 640×360\n%1")
                .arg(running ? QStringLiteral("Running") : QStringLiteral("Stopped")));
            return;
        }
        const GraphicsPresentationStats stats = m_engine->presentationStats();
        QString name;
        QString detail;
        switch (m_scenario)
        {
        case Scenario::Measurement:
            name = QStringLiteral("Mono8 measurement 640×360");
            break;
        case Scenario::Format:
            name = QStringLiteral("%1 %2×%3").arg(m_formatName).arg(kFormatWidth).arg(kFormatHeight);
            break;
        case Scenario::MultiSource:
            name = QStringLiteral("RGB / Mono / Bayer");
            break;
        case Scenario::RangeSources:
            name = QStringLiteral("Range sources %1×%2").arg(kRangeWidth).arg(kRangeHeight);
            detail = QStringLiteral("\nresources %1").arg(m_rangeSourceCount.load());
            break;
        case Scenario::LargeRange:
            name = QStringLiteral("Range %1x%2").arg(kLargeRangeWidth).arg(kLargeRangeHeight);
            break;
        case Scenario::PointCloudRestart:
            name = QStringLiteral("Point cloud run %1").arg(m_cloudRun);
            detail = QStringLiteral("\nZ offset %1").arg(m_cloudRun * 100);
            break;
        case Scenario::OffsetOriginCloud:
            name = QStringLiteral("Offset-origin point cloud");
            detail = QStringLiteral("\nX/Y origin %1").arg(kOffsetOrigin, 0, 'g', 3);
            break;
        case Scenario::LatestOnlyFairness:
            name = QStringLiteral("LatestOnly fast + slow");
            detail = QStringLiteral("\nfast presented %1\nslow presented %2 of %3")
                         .arg(m_fastApplied.load())
                         .arg(m_slowApplied.load())
                         .arg(m_slowSubmitted.load());
            break;
        case Scenario::None:
            break;
        }
        m_status->setText(
            QStringLiteral("%1\nsubmitted %2\npresented %3 / skipped %4\ncoalesced %5\n"
                           "stale %6 / cancelled %7\nqueued %8%9")
                .arg(name)
                .arg(m_submitted.load())
                .arg(stats.presented)
                .arg(stats.skipped)
                .arg(stats.coalesced)
                .arg(stats.staleDiscarded)
                .arg(stats.cancelled)
                .arg(stats.queueDepth)
                .arg(detail));
    }

    GraphicsEngine* m_engine = nullptr;
    LiveMeasurementScenario* m_measurements = nullptr;
    QPushButton* m_measurementButton = nullptr;
    bool m_seedMeasurements = false;
    QComboBox* m_formatCombo = nullptr;
    QPushButton* m_formatButton = nullptr;
    QPushButton* m_multiButton = nullptr;
    QPushButton* m_rangeButton = nullptr;
    QPushButton* m_cloudButton = nullptr;
    QPushButton* m_offsetCloudButton = nullptr;
    QPushButton* m_largeRangeButton = nullptr;
    QPushButton* m_fairnessButton = nullptr;
    QPushButton* m_stopButton = nullptr;
    QLabel* m_status = nullptr;
    QTimer m_statusTimer;
    std::thread m_worker;
    std::atomic<bool> m_stop{true};
    std::atomic<bool> m_threadDone{true};
    std::atomic<std::uint64_t> m_submitted{0};
    std::atomic<std::uint64_t> m_fastApplied{0};
    std::atomic<std::uint64_t> m_slowApplied{0};
    std::atomic<std::uint64_t> m_slowSubmitted{0};
    std::atomic<int> m_rangeSourceCount{0};
    int m_cloudRun = 0;
    Scenario m_scenario = Scenario::None;
    GraphicsImagePixelFormat m_format = GraphicsImagePixelFormat::BayerRG16;
    std::uint8_t m_declaredMonoBits = 0U;
    QString m_formatName = QStringLiteral("Bayer RG16");
};

int main(int argc, char* argv[])
{
    GraphicsEngine::installDefaultSurfaceFormat();
    QApplication application(argc, argv);
#ifdef GRAPHICSENGINE_LIVE_HARNESS_HAS_RESOURCES
    Resources::installResources(application);
    GraphicsEngineFileDialog::Presenter fileDialogPresenter;
    fileDialogPresenter.openFileName = [](QWidget* parent, const QString& title, const QString& directory, const QString& filter)
    {
        return ThemedFileDialog::getOpenFileName(parent, title, directory, filter);
    };
    fileDialogPresenter.saveFileName = [](QWidget* parent, const QString& title, const QString& filePath, const QString& filter, QString* selectedFilter)
    {
        return ThemedFileDialog::getSaveFileName(parent, title, filePath, filter, selectedFilter);
    };
    GraphicsEngineFileDialog::setPresenter(fileDialogPresenter);

    GraphicsEngineMessageBox::Presenter messageBoxPresenter;
    messageBoxPresenter.information = [](QWidget* parent, const QString& title, const QString& text)
    {
        ThemedMessageBox::information(parent, title, text);
    };
    messageBoxPresenter.critical = [](QWidget* parent, const QString& title, const QString& text,
                                      const QString& detail)
    {
        ThemedMessageBox::critical(parent, title, text, detail);
    };
    GraphicsEngineMessageBox::setPresenter(messageBoxPresenter);
#endif
    GraphicsEngineLiveHarness harness;
    harness.resize(1280, 800);
    harness.show();
    const int scenarioIndex = application.arguments().indexOf(QStringLiteral("--scenario"));
    if (scenarioIndex >= 0 && application.arguments().value(scenarioIndex + 1) == QStringLiteral("measurement"))
    {
        harness.startMeasurements(application.arguments().contains(QStringLiteral("--seed-rois")));
        if (application.arguments().contains(QStringLiteral("--measurement-smoke")))
        {
            const int captureIndex = application.arguments().indexOf(QStringLiteral("--capture-dir"));
            harness.runMeasurementSmoke(captureIndex >= 0
                ? application.arguments().value(captureIndex + 1) : QStringLiteral("live-harness-captures"));
        }
    }
    return application.exec();
}
