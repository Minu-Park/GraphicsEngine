/**
 * Manual GraphicsEngine window for live-frame checks.
 *
 * One GraphicsEngine sits beside the scenario buttons. Producers run off the
 * GUI thread and submit through Strict admission, so the next frame is built
 * only after the previous frame is painted.
 */

#include "engine/GraphicsEngine.h"
#include "engine/GraphicsFileDialog.h"
#include "engine/GraphicsFrame.h"
#include "engine/GraphicsImage.h"
#include "engine/GraphicsMessageBox.h"
#include "engine/GraphicsPresentation.h"

#ifdef GRAPHICSENGINE_LIVE_HARNESS_HAS_RESOURCES
#include "Chrome/ThemedFileDialog.h"
#include "Chrome/ThemedMessageBox.h"
#include "Resources.h"
#endif

#include <QApplication>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <memory>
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
};

constexpr FormatScenario kFormatScenarios[] = {
    {"Mono8 (direct)", GraphicsImagePixelFormat::Mono8},
    {"Mono10 packed", GraphicsImagePixelFormat::Mono10Packed},
    {"Mono12 packed", GraphicsImagePixelFormat::Mono12Packed},
    {"Mono16 (direct)", GraphicsImagePixelFormat::Mono16},
    {"Mono32", GraphicsImagePixelFormat::Mono32},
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
    Format,
    MultiSource
};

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

class GraphicsEngineLiveHarness final : public QWidget
{
public:
    explicit GraphicsEngineLiveHarness(QWidget* parent = nullptr)
        : QWidget(parent)
        , m_engine(new GraphicsEngine(this))
    {
        setWindowTitle(QStringLiteral("GraphicsEngine live harness"));
        auto* root = new QHBoxLayout(this);
        root->setContentsMargins(8, 8, 8, 8);
        root->addWidget(m_engine, 1);

        auto* panel = new QWidget(this);
        panel->setFixedWidth(280);
        auto* side = new QVBoxLayout(panel);
        side->addWidget(new QLabel(QStringLiteral("Scenarios"), panel));

        m_formatCombo = new QComboBox(panel);
        for (const FormatScenario& scenario : kFormatScenarios)
        {
            m_formatCombo->addItem(
                QString::fromLatin1(scenario.label),
                static_cast<int>(scenario.format));
        }
        m_formatCombo->setCurrentText(QStringLiteral("Bayer RG16"));
        m_formatButton = new QPushButton(QStringLiteral("Selected format stream"), panel);
        m_multiButton = new QPushButton(QStringLiteral("Three 2D sources"), panel);
        m_stopButton = new QPushButton(QStringLiteral("Stop"), panel);
        m_stopButton->setEnabled(false);
        side->addWidget(m_formatCombo);
        side->addWidget(m_formatButton);
        side->addWidget(m_multiButton);
        side->addWidget(m_stopButton);

        auto* help = new QLabel(
            QStringLiteral(
                "The selected 3840×2160 format is submitted one frame at a time. "
                "The producer blocks until Strict admission paints the previous frame, "
                "the same sequencing as ready().\n\n"
                "Fit resamples that frame on the CPU. Turn Fit off and zoom to convert only the viewport tile.\n\n"
                "Three independent sources run at RGB 20 Hz, Mono 7 Hz, and Bayer 3 Hz. "
                "Switch tabs and leave the pointer still while frames continue."),
            panel);
        help->setWordWrap(true);
        side->addWidget(help);
        m_status = new QLabel(QStringLiteral("Idle"), panel);
        m_status->setWordWrap(true);
        side->addWidget(m_status);
        side->addStretch(1);
        root->addWidget(panel);

        connect(m_formatButton, &QPushButton::clicked, this, [this]()
        {
            start(Scenario::Format);
        });
        connect(m_multiButton, &QPushButton::clicked, this, [this]()
        {
            start(Scenario::MultiSource);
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
        m_engine->resetPresentationStats();
        m_format = static_cast<GraphicsImagePixelFormat>(m_formatCombo->currentData().toInt());
        m_formatName = m_formatCombo->currentText();
        const bool sourcesAccepted = scenario == Scenario::Format
            ? m_engine->setSources({{0U, "format", m_formatName.toStdString()}})
            : m_engine->setSources({
                  {0U, "rgb", "RGB"},
                  {1U, "mono", "Mono"},
                  {2U, "bayer", "Bayer"}});
        if (!sourcesAccepted)
        {
            m_status->setText(QStringLiteral("Source registration failed"));
            return;
        }
        setRunning(true);
        m_worker = std::thread([this, scenario]()
        {
            if (scenario == Scenario::Format)
            {
                runFormat(m_format, m_formatName);
            }
            else
            {
                runMultiSource();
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
        m_formatCombo->setEnabled(!running);
        m_formatButton->setEnabled(!running);
        m_multiButton->setEnabled(!running);
        m_stopButton->setEnabled(running);
    }

    void runFormat(const GraphicsImagePixelFormat format, const QString& title)
    {
        std::uint64_t index = 0;
        while (!m_stop.load())
        {
            GraphicsImage image = makeImage(format, kFormatWidth, kFormatHeight);
            paintFormat(image, index);

            GraphicsPresentationFrame presentation;
            presentation.frameSequence = index + 1U;
            presentation.sourceId = "format";
            presentation.payload.metadata.frameIndex = index + 1U;
            presentation.payload.metadata.sourceName = "format";
            presentation.payload.addImage(
                "format", std::move(image), title.toStdString(), "format");
            m_submitted.fetch_add(1);
            if (!m_engine->submitPresentationAndWait(std::move(presentation)))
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
            return m_engine->submitPresentationAndWait(std::move(presentation));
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
        const GraphicsPresentationStats stats = m_engine->presentationStats();
        const QString name = m_scenario == Scenario::Format
            ? QStringLiteral("%1 %2×%3").arg(m_formatName).arg(kFormatWidth).arg(kFormatHeight)
            : QStringLiteral("RGB / Mono / Bayer");
        m_status->setText(QStringLiteral("%1\nsubmitted %2\npresented %3\nqueued %4")
                              .arg(name)
                              .arg(m_submitted.load())
                              .arg(stats.presented)
                              .arg(stats.queueDepth));
    }

    GraphicsEngine* m_engine = nullptr;
    QComboBox* m_formatCombo = nullptr;
    QPushButton* m_formatButton = nullptr;
    QPushButton* m_multiButton = nullptr;
    QPushButton* m_stopButton = nullptr;
    QLabel* m_status = nullptr;
    QTimer m_statusTimer;
    std::thread m_worker;
    std::atomic<bool> m_stop{true};
    std::atomic<bool> m_threadDone{true};
    std::atomic<std::uint64_t> m_submitted{0};
    Scenario m_scenario = Scenario::None;
    GraphicsImagePixelFormat m_format = GraphicsImagePixelFormat::BayerRG16;
    QString m_formatName = QStringLiteral("Bayer RG16");
};

int main(int argc, char* argv[])
{
    QApplication application(argc, argv);
    GraphicsEngine::installDefaultSurfaceFormat();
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
    messageBoxPresenter.critical = [](QWidget* parent, const QString& title, const QString& text)
    {
        ThemedMessageBox::critical(parent, title, text);
    };
    GraphicsEngineMessageBox::setPresenter(messageBoxPresenter);
#endif
    GraphicsEngineLiveHarness harness;
    harness.resize(1280, 800);
    harness.show();
    return application.exec();
}
