#include "WorkbenchFixtures.h"
#include "data/GraphicsRangeGeometry.h"
#include "engine/GraphicsFrameBuilder.h"
#include "graphics/rhi/RhiDrawCore.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QRhiWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QWindow>
#include <rhi/qrhi.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <type_traits>
#include <utility>

namespace {
using ge::rhi::DrawPayload;

#if defined(Q_OS_MACOS)
constexpr auto requestedApi = QRhiWidget::Api::Metal;
constexpr auto expectedBackend = QRhi::Metal;
#elif defined(Q_OS_WIN)
constexpr auto requestedApi = QRhiWidget::Api::Direct3D11;
constexpr auto expectedBackend = QRhi::D3D11;
#else
constexpr auto requestedApi = QRhiWidget::Api::Vulkan;
constexpr auto expectedBackend = QRhi::Vulkan;
#endif

class View final : public QRhiWidget
{
public:
    explicit View(QWidget* parent = nullptr) : QRhiWidget(parent)
    {
        setApi(requestedApi);
        connect(this, &QRhiWidget::frameSubmitted, this, [this] {
            m_core.didSubmit();
            m_submittedSize = m_encodedSize;
            ++m_submissionCount;
        });
    }

    bool setCamera(const GraphicsCameraState& camera)
    {
        if (!m_core.setCamera(camera)) return false;
        update();
        return true;
    }
    void setPayload(DrawPayload payload) { m_core.setPayload(std::move(payload)); update(); }
    void setScreenProjection(GraphicsScreenProjection::Transform projection)
    {
        m_core.setScreenProjection(projection);
        update();
    }
    void setPointCloudSize(int logicalPixels)
    {
        PointCloudRenderOptions options;
        options.pointSize = logicalPixels;
        m_core.setPointCloudOptions(options);
        update();
    }
    auto backend() const { return m_backend; }
    auto geometryUploads() const { return m_core.geometryUploads(); }
    auto submittedInspectionRevision() const { return m_core.submittedInspectionRevision(); }
    auto submissionCount() const { return m_submissionCount; }
    const auto& lastPick() const { return m_lastPick; }

protected:
    void releaseResources() override { m_backend = QRhi::Null; m_core.resetGraphics(); }
    void render(QRhiCommandBuffer* commands) override
    {
        m_backend = QRhi::Null;
        if (auto* device = rhi(); device && device->backend() == expectedBackend
            && renderTarget() && commands && m_core.draw(*device, *renderTarget(), *commands, size())) {
            m_backend = device->backend();
            m_encodedSize = size();
        }
    }
    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton) {
            m_lastPick = size() == m_submittedSize ? m_core.inspect(event->position(), size())
                                                  : std::nullopt;
            event->accept();
            return;
        }
        QRhiWidget::mouseReleaseEvent(event);
    }

private:
    ge::rhi::DrawCore m_core;
    QRhi::Implementation m_backend = QRhi::Null;
    QSize m_encodedSize;
    QSize m_submittedSize;
    std::size_t m_submissionCount = 0;
    std::optional<ge::rhi::InspectionSample> m_lastPick;
};

template<class T>
GraphicsSpan<T> own(GraphicsFrameBuilder& builder, std::vector<T> input)
{
    auto owned = builder.adopt(std::move(input));
    return owned ? std::move(owned).value() : GraphicsSpan<T>{};
}

std::array<std::optional<DrawPayload>,3> makeInputs()
{
    auto context = GraphicsFrameContext::local();
    const auto fixture = ge::workbench::makeSyntheticFrame(ge::workbench::FixtureKind::Range, 0, context);
    if (!fixture) return {};
    GraphicsFrameBuilder builder(context);
    auto range = std::make_shared<const RangeFrame>(fixture.value().ranges().front().payload);
    const auto surface = GraphicsRangeGeometry::detail::prepareRangeSurface(*range);
    const auto points = GraphicsRangeGeometry::buildPointCloud(builder, *range);
    if (!surface || !points) return {};

    // Two overlapping squares in known submission order. The front is red
    // and the back blue; drawing the blue second must not replace the centre.
    SurfaceMeshData depth;
    depth.xyz = own<float>(builder, {-6,-6,2,6,-6,2,6,6,2,-6,6,2,-6,-6,0,6,-6,0,6,6,0,-6,6,0});
    depth.triangles = own<std::uint32_t>(builder, {0,1,2,0,2,3,4,5,6,4,6,7});
    depth.rgb = own<std::uint8_t>(builder, {240,44,34,240,44,34,240,44,34,240,44,34,
                                          32,70,245,32,70,245,32,70,245,32,70,245});
    return {ge::rhi::makeDrawPayload(*surface,std::move(range),1),ge::rhi::makeDrawPayload(points.value()),
            ge::rhi::makeDrawPayload(depth)};
}

GraphicsCameraState cameraFor(std::size_t pane)
{
    GraphicsCameraState camera;
    camera.parallelProjection = true;
    camera.clippingRange = {.1, 200};
    if (pane == 2) {
        camera.position = {0,0,30};
        camera.focalPoint = {0,0,0};
        camera.viewUp = {0,1,0};
        camera.parallelScale = 10;
    } else {
        camera.position = {8,-14,45};
        camera.focalPoint = {8,14,7};
        camera.viewUp = {0,0,1};
        camera.parallelScale = 16;
    }
    return camera;
}

constexpr double pointPickOriginX = 1'000'000;
constexpr double pointPickOriginY = -2'000'000;
constexpr double surfacePickOriginX = 16'000;
constexpr double surfacePickOriginY = -32'000;

GraphicsCameraState inspectionCamera(bool surface, bool pixelGrid)
{
    auto camera = cameraFor(2);
    camera.position[0] = camera.focalPoint[0] = pixelGrid ? 1.0 : (surface ? surfacePickOriginX : pointPickOriginX);
    camera.position[1] = camera.focalPoint[1] = pixelGrid ? 1.0 : (surface ? surfacePickOriginY : pointPickOriginY);
    return camera;
}

std::optional<DrawPayload> pointPickFrame(std::uint64_t revision)
{
    GraphicsFrameBuilder builder;
    auto frame = std::make_shared<RangeFrame>();
    frame->width = 3;
    frame->height = 2;
    frame->xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    frame->lengthUnit = GraphicsLengthUnit::Micrometer;
    frame->zScale = -2;
    frame->zOffset = 12000;
    // Far sample 1 and near sample 3 share the screen location; sample 0
    // would also be visible but is masked. Sample 3 retains grid identity.
    constexpr float x = 1000 * pointPickOriginX;
    constexpr float y = 1000 * pointPickOriginY;
    frame->xValues = own<float>(builder, {x-5000,x,x,x,x+5000,x});
    frame->yValues = own<float>(builder, {y,y,y,y,y,y});
    frame->zValues = own<float>(builder, {3000,8000,4000,revision == 1 ? 5000.f : 3000.f,4500,0});
    frame->intensity = own<float>(builder, {2,20,4,revision == 1 ? 55.f : 91.f,5,9});
    frame->validMask = own<std::uint8_t>(builder, {0,1,0,1,1,0});
    frame->rgb = own<std::uint8_t>(builder, {255,255,255,40,40,245,0,0,0,
        static_cast<std::uint8_t>(revision == 1 ? 244 : 20),
        static_cast<std::uint8_t>(revision == 1 ? 20 : 244),35,100,150,180,0,0,0});

    std::vector<std::size_t> rows;
    auto cloud = GraphicsRangeGeometry::buildPointCloud(builder, *frame, true, &rows);
    if (!cloud) return std::nullopt;
    return ge::rhi::makeDrawPayload(cloud.value(), {std::move(frame), std::move(rows), revision});
}


int verifyPointSizeUploadReuse(QApplication& app)
{
    auto input = pointPickFrame(1);
    if (!input) return 8;
    View view;
    view.setWindowTitle(QStringLiteral("GE RHI Workbench: point size upload reuse"));
    view.setAttribute(Qt::WA_ShowWithoutActivating);
    view.resize(420,300);
    if (!view.setCamera(inspectionCamera(false,false))) return 8;
    view.setPayload(std::move(*input));
    constexpr std::array sizes{1,9,15,1};
    std::size_t step = 0;
    std::size_t uploads = 0;
    std::size_t submission = 0;
    QTimer poll;
    poll.setInterval(30);
    QObject::connect(&poll, &QTimer::timeout, &view, [&] {
        if (!view.windowHandle() || !view.windowHandle()->isExposed()
            || view.backend() != expectedBackend || view.submittedInspectionRevision() != 1
            || view.submissionCount() <= submission) return;

        const auto image = view.grabFramebuffer().convertToFormat(QImage::Format_RGB32);
        if (image.isNull()) { app.exit(8); return; }
        // The near red point from pointPickFrame projects to the centre;
        // measure its footprint without counting any other source samples.
        QRect footprint;
        const int x = image.width() / 2, y = image.height() / 2;
        const int expectedWidth = qRound(double(sizes[step]) * image.width() / view.width());
        const int expectedHeight = qRound(double(sizes[step]) * image.height() / view.height());
        const int radius = std::max(expectedWidth, expectedHeight) + 3;
        for (int row = std::max(0,y-radius); row <= std::min(image.height()-1,y+radius); ++row)
            for (int col = std::max(0,x-radius); col <= std::min(image.width()-1,x+radius); ++col) {
                const auto pixel = image.pixel(col,row);
                if (qRed(pixel) > qGreen(pixel)+30 && qRed(pixel) > qBlue(pixel)+30)
                    footprint = footprint.united(QRect(col,row,1,1));
            }
        const auto count = view.geometryUploads();
        if (step == 0) uploads = count;
        const bool sized = !footprint.isEmpty() && std::abs(footprint.width()-expectedWidth) <= 1
            && std::abs(footprint.height()-expectedHeight) <= 1;
        std::cout << "Point size " << sizes[step] << " logical px: "
                  << footprint.width() << 'x' << footprint.height() << " framebuffer px"
                  << ", geometry uploads=" << count << ", baseline=" << uploads
                  << ", backend=" << QRhi::backendName(view.backend()) << std::endl;
        if (!sized || uploads == 0 || count != uploads) { app.exit(8); return; }
        if (++step == sizes.size()) { app.exit(0); return; }
        submission = view.submissionCount();
        view.setPointCloudSize(sizes[step]);
    });
    QTimer::singleShot(10'000, &app, [&] {
        std::cerr << "No submitted point-size redraw before deadline\n";
        app.exit(8);
    });
    poll.start();
    view.show();
    return app.exec();
}

std::optional<DrawPayload> surfacePickFrame(std::uint64_t revision, bool pixelGrid)
{
    GraphicsFrameBuilder builder;
    auto frame = std::make_shared<RangeFrame>();
    frame->width = 7;
    frame->height = 3;
    frame->xyCoordinateMode = pixelGrid ? RangeFrameXYCoordinateMode::PixelGrid
                                        : RangeFrameXYCoordinateMode::ExplicitXY;
    frame->lengthUnit = GraphicsLengthUnit::Micrometer;
    frame->zScale = -2;
    frame->zOffset = 12000;
    // Two disconnected 3x3 source tiles. In physical XY they overlap on
    // screen: near red/green and far blue. Both leave a masked center.
    std::vector<float> x, y, z, intensity;
    std::vector<std::uint8_t> valid, colors;
    std::vector<std::uint16_t> raw;
    for (int row = 0; row < frame->height; ++row) {
        for (int col = 0; col < frame->width; ++col) {
            const bool front = col < 3;
            const int tileColumn = front ? col : col - 4;
            const bool mask = col != 3 && !(row == 1 && tileColumn == 1);
            if (!pixelGrid) {
                x.push_back(1000 * surfacePickOriginX + 4000 * (tileColumn - 1));
                y.push_back(1000 * surfacePickOriginY + 4000 * (1 - row));
            }
            z.push_back(front ? (revision == 1 ? 5000.f : 3000.f) : 8000.f);
            intensity.push_back(front ? (revision == 1 ? 55.f : 91.f) : 120.f);
            raw.push_back(front ? (revision == 1 ? 155 : 255) : 1200);
            valid.push_back(mask);
            colors.push_back(front ? (revision == 1 ? 244 : 20) : 40);
            colors.push_back(front ? (revision == 1 ? 20 : 244) : 40);
            colors.push_back(front ? 35 : 245);
        }
    }
    frame->xValues = own<float>(builder, std::move(x));
    frame->yValues = own<float>(builder, std::move(y));
    frame->zValues = own<float>(builder, std::move(z));
    frame->intensity = own<float>(builder, std::move(intensity));
    frame->rangeRaw = own<std::uint16_t>(builder, std::move(raw));
    frame->validMask = own<std::uint8_t>(builder, std::move(valid));
    frame->rgb = own<std::uint8_t>(builder, std::move(colors));
    const auto prepared = GraphicsRangeGeometry::detail::prepareRangeSurface(*frame);
    if (!prepared) return std::nullopt;
    return ge::rhi::makeDrawPayload(*prepared, std::move(frame), revision);
}

std::optional<ge::rhi::InspectionSample> inspectClick(View& view, QPointF position)
{
    QMouseEvent event(QEvent::MouseButtonRelease, position, view.mapToGlobal(position),
                      Qt::LeftButton, Qt::NoButton, Qt::NoModifier,
                      QPointingDevice::primaryPointingDevice());
    QApplication::sendEvent(&view, &event);
    return view.lastPick();
}

int verifyRangePick(QApplication& app, bool surface, bool pixelGrid = false)
{
    auto a = surface ? surfacePickFrame(1,pixelGrid) : pointPickFrame(1);
    auto b = surface ? surfacePickFrame(2,pixelGrid) : pointPickFrame(2);
    if (!a || !b) return 6;
    const QPointF base = pixelGrid ? QPointF{223,163} : (surface ? QPointF{266,96} : QPointF{210,150});
    const QPointF hole = surface ? QPointF{210,150} : QPointF{135,150};
    const QPointF panned = base + QPointF{75,0};
    const QPointF rotated{210 - (150 - panned.y()),150 + (panned.x() - 210)};
    View view;
    view.setWindowTitle(surface ? QStringLiteral("GE RHI Workbench: submitted surface inspection")
                                : QStringLiteral("GE RHI Workbench: submitted point inspection"));
    view.setAttribute(Qt::WA_ShowWithoutActivating);
    view.resize(420,300);
    if (!view.setCamera(inspectionCamera(surface,pixelGrid))) return 6;
    view.setPayload(std::move(*a));
    auto click = [&](QPointF position) { return inspectClick(view,position); };
    auto matches = [=](const auto& inspection, std::uint64_t revision) {
        const auto* result = inspection ? std::get_if<ge::rhi::PickedRangeSample>(&*inspection) : nullptr;
        const bool initial = revision == 1;
        const double x = pixelGrid ? 2.0 : (surface ? surfacePickOriginX + 4 : pointPickOriginX);
        const double y = pixelGrid ? 0.0 : (surface ? surfacePickOriginY + 4 : pointPickOriginY);
        const auto sensor = surface ? std::optional<std::uint16_t>(initial ? 155 : 255) : std::nullopt;
        return result && result->pixelGridXY == pixelGrid && result->revision == revision
            && result->sample == (surface ? 2U : 3U)
            && result->position == std::array<double,3>{x,y,initial ? 2.0 : 6.0}
            && result->depthSample == (initial ? 5000 : 3000)
            && result->rawSensorDepth == sensor
            && result->intensity == (initial ? 55 : 91)
            && result->rgb == (initial ? std::array<std::uint8_t,3>{244,20,35}
                                       : std::array<std::uint8_t,3>{20,244,35});
    };
    auto colorMatches = [&](bool initial, QPointF logical, bool checkHole = false) {
        // Only read back after witnessing this revision's top-level submission.
        const auto image = view.grabFramebuffer().convertToFormat(QImage::Format_RGB32);
        if (image.isNull()) return false;
        const auto pixelAt = [&](QPointF point) {
            return image.pixel(static_cast<int>(point.x() * image.width() / view.width()),
                               static_cast<int>(point.y() * image.height() / view.height()));
        };
        if (checkHole && pixelAt(hole) != image.pixel(1,1)) return false;
        const auto center = pixelAt(logical);
        return initial ? qRed(center) > qGreen(center) + 30 && qRed(center) > qBlue(center) + 30
                       : qGreen(center) > qRed(center) + 30 && qGreen(center) > qBlue(center) + 30;
    };
    if (click(base)) return 6;
    bool queued = false;
    std::size_t originalCameraSubmission = 0;
    std::size_t pannedCameraSubmission = 0;
    QTimer poll;
    poll.setInterval(30);
    QObject::connect(&poll, &QTimer::timeout, &view, [&] {
        if (!view.windowHandle() || !view.windowHandle()->isExposed() || view.backend() != expectedBackend)
            return;
        if (!queued && view.submittedInspectionRevision() == 1) {
            const auto pickA = click(base);
            const bool initial = matches(pickA,1);
            const bool frontPixel = colorMatches(true,base,true);
            const bool masked = !click(hole);
            view.setPayload(std::move(*b)); // Same turn: no paint submitted for B yet.
            const bool pending = matches(click(base),1);
            std::cout << (pixelGrid ? "PixelGrid surface" : (surface ? "Surface" : "Point"))
                      << " pick A: front pixel=" << frontPixel << ", source value=" << initial
                      << ", sample=" << (pickA && std::holds_alternative<ge::rhi::PickedRangeSample>(*pickA)
                          ? int(std::get<ge::rhi::PickedRangeSample>(*pickA).sample) : -1)
                      << ", masked miss=" << masked << ", queued B still reads A=" << pending << std::endl;
            if (!initial || !frontPixel || !masked || !pending) { app.exit(6); return; }
            queued = true;
        } else if (queued && view.submittedInspectionRevision() == 2 && originalCameraSubmission == 0) {
            const bool current = matches(click(base),2) && colorMatches(false,base,true);
            std::cout << "Pick B: recentered display, original XYZ/depth/intensity/RGB=" << current
                      << ", DPR=" << view.devicePixelRatioF()
                      << ", backend=" << QRhi::backendName(view.backend()) << std::endl;
            if (!current) { app.exit(6); return; }
            originalCameraSubmission = view.submissionCount();
            auto camera = inspectionCamera(surface,pixelGrid);
            camera.position[0] -= 5;
            camera.focalPoint[0] -= 5;
            if (!view.setCamera(camera) || !matches(click(base),2)) { app.exit(6); return; }
        } else if (originalCameraSubmission && view.submissionCount() > originalCameraSubmission
                   && pannedCameraSubmission == 0) {
            const bool moved = !click(base) && matches(click(panned),2) && colorMatches(false,panned);
            std::cout << "Pick B after submitted camera pan: moved pixel reads same source=" << moved << std::endl;
            if (!moved) { app.exit(6); return; }
            pannedCameraSubmission = view.submissionCount();
            view.setScreenProjection({90.0, true});
            if (!matches(click(panned),2)) { app.exit(6); return; }
        } else if (pannedCameraSubmission && view.submissionCount() > pannedCameraSubmission) {
            const bool reflected = !click(panned) && matches(click(rotated),2) && colorMatches(false,rotated);
            std::cout << "Pick B after reflected screen rotation: source and pixel agree=" << reflected << std::endl;
            app.exit(reflected ? 0 : 6);
        }
    });
    QTimer::singleShot(10'000, &app, [&] { std::cerr << "No native pick submission before deadline\n"; app.exit(6); });
    poll.start();
    view.show();
    return app.exec();
}

template<class Code>
std::optional<DrawPayload> scalarPickFrame(Code first, GraphicsImagePixelFormat format,
                                           std::uint64_t revision)
{
    constexpr int stride = 12;
    std::vector<std::uint8_t> bytes(2 * stride, 0xee);
    const Code row0[] = {first, static_cast<Code>(first - 1)};
    const auto row1 = [&] {
        if constexpr (std::is_signed_v<Code>) return std::array<Code,2>{first + 1, first + 2};
        else return std::array<Code,2>{first - 2, first - 3};
    }();
    std::memcpy(bytes.data(), row0, sizeof(row0));
    std::memcpy(bytes.data() + stride, row1.data(), sizeof(row1));
    GraphicsFrameBuilder builder;
    GraphicsImage image;
    image.width = image.height = 2;
    image.stride = stride;
    image.pixelFormat = format;
    image.pixels = own<std::uint8_t>(builder, std::move(bytes));
    return ge::rhi::makeScalarImagePayload(std::move(image), revision);
}

int verifyScalarImagePick(QApplication& app, bool signedCodes)
{
    constexpr auto max = std::uint32_t{4294967295U};
    constexpr auto min = std::int32_t{-2147483647};
    auto a = signedCodes ? scalarPickFrame(min,GraphicsImagePixelFormat::Mono32Signed,1)
                         : scalarPickFrame(max,GraphicsImagePixelFormat::Mono32,1);
    auto b = signedCodes ? scalarPickFrame(min+1,GraphicsImagePixelFormat::Mono32Signed,2)
                         : scalarPickFrame(max-1,GraphicsImagePixelFormat::Mono32,2);
    if (!a || !b) return 7;
    const double first = signedCodes ? double(min) : double(max);
    const double second = first + (signedCodes ? 1 : -1);

    View view;
    view.setWindowTitle(QStringLiteral("GE RHI Workbench: exact scalar image inspection"));
    view.setAttribute(Qt::WA_ShowWithoutActivating);
    view.resize(420,300);
    auto camera = cameraFor(2);
    camera.parallelScale = 2;
    camera.position = {.5,.5,first + 40};
    camera.focalPoint = {.5,.5,first};
    if (!view.setCamera(camera)) return 7;
    view.setPayload(std::move(*a));
    const QPointF pick{176,184}; // Inside a triangle, close to original pixel [0,0].
    const auto pickIs = [&](std::uint64_t revision, double value) {
        const auto sample = inspectClick(view,pick);
        const auto* pixel = sample ? std::get_if<ge::rhi::PickedScalarImagePixel>(&*sample) : nullptr;
        if (pixel) std::cout << "  selected [" << pixel->pixel.x << ',' << pixel->pixel.y << "] = "
                             << static_cast<std::int64_t>(pixel->pixel.value) << ", revision "
                             << pixel->revision << '\n';
        return pixel && pixel->revision == revision && pixel->pixel.x == 0 && pixel->pixel.y == 0
            && pixel->pixel.value == value;
    };
    const auto renderedPixel = [&] {
        const auto image = view.grabFramebuffer().convertToFormat(QImage::Format_RGB32);
        if (image.isNull()) return false;
        const auto x = static_cast<int>(pick.x() * image.width() / view.width());
        const auto y = static_cast<int>(pick.y() * image.height() / view.height());
        return image.pixel(x,y) != image.pixel(1,1);
    };
    if (inspectClick(view,pick)) return 7;
    bool held = false;
    QTimer poll;
    poll.setInterval(30);
    QObject::connect(&poll,&QTimer::timeout,&view,[&] {
        if (!view.windowHandle() || !view.windowHandle()->isExposed() || view.backend() != expectedBackend)
            return;
        if (!held && view.submittedInspectionRevision() == 1) {
            const bool old = renderedPixel() && pickIs(1,first);
            const bool voidMiss = !inspectClick(view,{70,70});
            view.setPayload(std::move(*b));
            const bool pending = pickIs(1,first);
            std::cout << "Scalar A painted=" << old << ", empty miss=" << voidMiss
                      << ", queued B keeps A=" << pending << std::endl;
            if (!old || !voidMiss || !pending) { app.exit(7); return; }
            held = true;
        } else if (held && view.submittedInspectionRevision() == 2) {
            const bool exact = renderedPixel() && pickIs(2,second);
            std::cout << "Scalar B picks exact original code=" << exact
                      << ", DPR=" << view.devicePixelRatioF()
                      << ", " << QRhi::backendName(view.backend()) << std::endl;
            app.exit(exact ? 0 : 7);
        }
    });
    QTimer::singleShot(10'000,&app,[&] { std::cerr << "No native scalar submission before deadline\n"; app.exit(7); });
    poll.start();
    view.show();
    return app.exec();
}

int nonBackgroundSamples(const QImage& image)
{
    const auto background = image.pixel(1,1);
    int different = 0;
    for (int y = 2; y < image.height() - 2; y += 2) {
        for (int x = 2; x < image.width() - 2; x += 2) {
            const auto pixel = image.pixel(x,y);
            if (std::abs(qRed(pixel)-qRed(background)) + std::abs(qGreen(pixel)-qGreen(background))
                    + std::abs(qBlue(pixel)-qBlue(background)) > 22) ++different;
        }
    }
    return different;
}

} // namespace

int main(int argc,char** argv)
{
    QApplication app(argc,argv);
    QCoreApplication::setApplicationName(QStringLiteral("GE RHI Workbench"));
    QCommandLineParser args;
    args.setApplicationDescription(QStringLiteral("Opt-in native GraphicsEngine RHI proof"));
    args.addHelpOption();
    const QCommandLineOption checkOption(QStringLiteral("verify-native"),
        QStringLiteral("Verify native API, three framebuffer images, depth and camera-only redraw, then exit."));
    const QCommandLineOption pickOption(QStringLiteral("verify-point-pick"),
        QStringLiteral("Verify native point inspection reads the last submitted frame."));
    const QCommandLineOption pointSizeOption(QStringLiteral("verify-point-size-uploads"),
        QStringLiteral("Verify submitted point sizes change pixels without re-uploading geometry."));
    const QCommandLineOption surfacePickOption(QStringLiteral("verify-surface-pick"),
        QStringLiteral("Verify native surface inspection reads the last submitted frame."));
    const QCommandLineOption pixelGridPickOption(QStringLiteral("verify-pixelgrid-pick"),
        QStringLiteral("Verify PixelGrid keeps pixel X/Y and original depth at the submitted surface."));
    const QCommandLineOption scalarPickOption(QStringLiteral("verify-scalar-image-pick"),
        QStringLiteral("Verify exact raw signed or unsigned Mono32 in the submitted native surface."),
        QStringLiteral("domain"));
    args.addOption(checkOption);
    args.addOption(pickOption);
    args.addOption(pointSizeOption);
    args.addOption(surfacePickOption);
    args.addOption(pixelGridPickOption);
    args.addOption(scalarPickOption);
    args.process(app);
    if (args.isSet(scalarPickOption)) {
        const auto domain = args.value(scalarPickOption);
        if (domain == QStringLiteral("signed")) return verifyScalarImagePick(app,true);
        if (domain == QStringLiteral("unsigned")) return verifyScalarImagePick(app,false);
        return 7;
    }
    if (args.isSet(pointSizeOption)) return verifyPointSizeUploadReuse(app);
    if (args.isSet(pickOption)) return verifyRangePick(app, false);
    if (args.isSet(surfacePickOption)) return verifyRangePick(app, true);
    if (args.isSet(pixelGridPickOption)) return verifyRangePick(app, true, true);
    const bool check = args.isSet(checkOption);

    auto inputs = makeInputs();
    if (!inputs[0] || !inputs[1] || !inputs[2]) {
        std::cerr << "GE frame preparation failed\n";
        return 2;
    }
    QWidget window;
    window.setWindowTitle(QStringLiteral("GE RHI Workbench — experimental · VTK-free"));
    if (check) window.setAttribute(Qt::WA_ShowWithoutActivating);
    auto* layout = new QVBoxLayout(&window);
    auto* row = new QHBoxLayout();
    layout->addLayout(row);
    const std::array<const char*,3> names{"Calibrated range surface","Derived point cloud","Mesh depth witness"};
    std::array<View*,3> views{};
    std::array<bool,3> submitted{};
    for (std::size_t i=0; i<views.size(); ++i) {
        auto* pane = new QVBoxLayout();
        row->addLayout(pane,1);
        pane->addWidget(new QLabel(QString::fromUtf8(names[i]),&window));
        auto* view = new View(&window);
        views[i] = view;
        pane->addWidget(view,1);
        view->setMinimumSize(210,250);
        view->setPayload(std::move(*inputs[i]));
        if (!view->setCamera(cameraFor(i))) return 2;
        QObject::connect(view,&QRhiWidget::frameSubmitted,&window,[&,i] { submitted[i] = true; });
        QObject::connect(view,&QRhiWidget::renderFailed,&window,[] { qWarning("Native RHI widget initialization failed."); });
    }
    auto* rotate = new QPushButton(QStringLiteral("Toggle range camera"),&window);
    layout->addWidget(rotate);
    QObject::connect(rotate,&QPushButton::clicked,&window,[&] {
        static bool rotated = false;
        rotated = !rotated;
        auto camera = cameraFor(0);
        if (rotated) camera.position[0] = 38;
        views[0]->setCamera(camera);
    });

    QTimer prove;
    prove.setInterval(100);
    QImage before;
    std::size_t uploads = 0;
    bool changedCamera = false;
    if (check) {
        QTimer::singleShot(12'000,&app,[&] {
            std::cerr << "No verified native RHI frame before deadline\n";
            app.exit(3);
        });
        QObject::connect(&prove,&QTimer::timeout,&window,[&] {
            if (!window.windowHandle() || !window.windowHandle()->isExposed()) return;
            for (std::size_t i=0; i<views.size(); ++i)
                if (!submitted[i] || views[i]->backend()!=expectedBackend) return;
            if (!changedCamera) {
                for (std::size_t i=0; i<views.size(); ++i) {
                    const auto image = views[i]->grabFramebuffer().convertToFormat(QImage::Format_RGB32);
                    if (image.width()<16 || image.height()<16) { app.exit(4); return; }
                    const auto pixels = nonBackgroundSamples(image);
                    const auto center = image.pixel(image.width()/2,image.height()/2);
                    const bool depth = i!=2 || qRed(center) > qBlue(center)+30;
                    std::cout << names[i] << ": " << QRhi::backendName(views[i]->backend())
                              << " " << image.width() << "x" << image.height()
                              << ", non-background samples=" << pixels << ", depth=" << depth << '\n';
                    if (pixels < 50 || !depth) { app.exit(4); return; }
                    if (i==0) before = image;
                }
                changedCamera = true;
                uploads = views[0]->geometryUploads();
                submitted[0] = false;
                rotate->click();
                return;
            }
            const auto after = views[0]->grabFramebuffer().convertToFormat(QImage::Format_RGB32);
            const bool cameraProof = !after.isNull() && after != before && nonBackgroundSamples(after) >= 50
                && views[0]->geometryUploads() == uploads;
            std::cout << "Camera-only redraw reused geometry=" << cameraProof
                      << ", DPR=" << window.windowHandle()->devicePixelRatio() << '\n';
            app.exit(cameraProof ? 0 : 5);
        });
        prove.start();
    }

    window.resize(1000,480);
    window.show();
    return app.exec();
}
