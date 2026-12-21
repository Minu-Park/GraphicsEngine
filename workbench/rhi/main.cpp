#include "WorkbenchFixtures.h"
#include "data/GraphicsRangeGeometry.h"
#include "engine/GraphicsFrameBuilder.h"
#include "graphics/rhi/RhiDrawCore.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QPushButton>
#include <QRhiWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QWindow>
#include <rhi/qrhi.h>

#include <array>
#include <cstdlib>
#include <iostream>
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
    }

    bool setCamera(const GraphicsCameraState& camera)
    {
        if (!m_core.setCamera(camera)) return false;
        update();
        return true;
    }
    void setPayload(DrawPayload payload) { m_core.setPayload(std::move(payload)); update(); }
    auto backend() const { return m_backend; }
    auto geometryUploads() const { return m_core.geometryUploads(); }

protected:
    void releaseResources() override { m_backend = QRhi::Null; m_core.resetGraphics(); }
    void render(QRhiCommandBuffer* commands) override
    {
        m_backend = QRhi::Null;
        if (auto* device = rhi(); device && device->backend() == expectedBackend
            && renderTarget() && commands && m_core.draw(*device, *renderTarget(), *commands))
            m_backend = device->backend();
    }

private:
    ge::rhi::DrawCore m_core;
    QRhi::Implementation m_backend = QRhi::Null;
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
    const auto& range = fixture.value().ranges().front().payload;
    const auto surface = GraphicsRangeGeometry::buildSurfaceMesh(builder, range);
    const auto points = GraphicsRangeGeometry::buildPointCloud(builder, range);
    if (!surface || !points) return {};

    // Two overlapping squares in known submission order. The front is red
    // and the back blue; drawing the blue second must not replace the centre.
    SurfaceMeshData depth;
    depth.xyz = own<float>(builder, {-6,-6,2,6,-6,2,6,6,2,-6,6,2,-6,-6,0,6,-6,0,6,6,0,-6,6,0});
    depth.triangles = own<std::uint32_t>(builder, {0,1,2,0,2,3,4,5,6,4,6,7});
    depth.rgb = own<std::uint8_t>(builder, {240,44,34,240,44,34,240,44,34,240,44,34,
                                          32,70,245,32,70,245,32,70,245,32,70,245});
    return {ge::rhi::makeDrawPayload(surface.value()),ge::rhi::makeDrawPayload(points.value()),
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
    args.addOption(checkOption);
    args.process(app);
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
