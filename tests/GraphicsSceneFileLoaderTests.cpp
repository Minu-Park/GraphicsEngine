#include "GraphicsImageFixture.h"
#include "QtTestHangLimit.h"
#include "GraphicsResourceFixture.h"
#include "GraphicsCaptureFixture.h"
#include "GraphicsFixedSourceFixture.h"
#include "GraphicsJpegSourceFixture.h"
#include "GraphicsStandardHighDepthColorFixture.h"
#include "GraphicsStandardWideMonoSourceFixture.h"
#include "GraphicsStandardMono1pSourceFixture.h"
#include "GraphicsStandardConfidence1pSourceFixture.h"
#include "GraphicsStandardConfidence1SourceFixture.h"
#include "GraphicsStandardLowBitMonoSourceFixture.h"
#include "GraphicsStandardContinuousHighMonoSourceFixture.h"
#include "GraphicsStandardContinuousBayerSourceFixture.h"
#include "GraphicsStandardConfidenceSourceFixture.h"
#include "GraphicsStandardC16DiagnosticSourceFixture.h"
#include "GraphicsStandardSignedMonoSourceFixture.h"
#include "GraphicsStandardRgbAlignedSourceFixture.h"
#include "GraphicsStandardYcbcr420SourceFixture.h"
#include "GraphicsStandardRgbPlanarSourceFixture.h"
#include "GraphicsStandardColorCoverageSourceFixture.h"
#include "GraphicsStandardYcbcr422SourceFixture.h"
#include <GraphicsEngine/GraphicsFrame.h>
#include "engine/io/VtkPolyDataGeometry.h"
#include "engine/GraphicsImageQtAdapter.h"
#include "engine/GraphicsImageScalar.h"
#include "engine/io/GraphicsInputFileLoader.h"
#include "engine/io/GraphicsLoadFormatPlan.h"
#include "engine/io/GraphicsImageFileWriter.h"
#include "engine/backends/NativeImageConversion.h"
#include "engine/backends/ImageChannelConversion.h"
#include "engine/backends/NativePixelDecoding.h"
#include "engine/backends/ImageHoverSampler.h"
#include "engine/backends/ImageDisplayTransform.h"
#include "engine/backends/NativeTileScheduler.h"
#include "engine/analysis/AnalysisCalculator.h"
#include "data/GraphicsCpuProcessing.h"
#include "data/GraphicsCpuRangeProfile.h"
#include "data/GraphicsRangeGeometry.h"
#include "data/GraphicsCpuProjection.h"
#include "graphics/data/MeasurementIdentity.h"
#include "graphics/data/ScreenProjection.h"
#include "data/GraphicsCpuColorDecode.h"
#include "data/GraphicsCpuUnpack.h"
#include <QtEndian>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include "engine/io/GraphicsSceneFileIO.h"
#include "engine/GraphicsFrameInternals.h"
#include "framerecord/GraphicsFrameRecord.h"
#include "engine/io/GraphicsSceneFileLoader.h"
#include "engine/GraphicsViewerFileOperations.h"
#include "engine/GraphicsViewerFileService.h"
#include "engine/io/GraphicsSaveSnapshot.h"
#include "engine/io/GraphicsSaveFormatPlan.h"
#include "engine/range/GeometryRangeBuilder.h"
#include "engine/range/RangeFrameGeometryBuilder.h"
#include "engine/thirdparty/GraphicsThirdPartyRangeCsvAdapter.h"

#include <QDataStream>
#include <QBuffer>
#include <QFile>
#include <QImageReader>
#include <QPainter>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <tiffio.h>
#include <vtkCellArray.h>
#include <vtkFloatArray.h>
#include <vtkDoubleArray.h>
#include <vtkFieldData.h>
#include <vtkStringArray.h>
#include <vtkImageData.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkSmartPointer.h>
#include <vtkUnsignedCharArray.h>
#include <vtkXMLImageDataReader.h>
#include <vtkXMLImageDataWriter.h>
#include <vtkImageAlgorithm.h>
#include <vtkInformation.h>
#include <vtkInformationVector.h>
#include <vtkStreamingDemandDrivenPipeline.h>
#include <vtkStructuredGridAlgorithm.h>
#include <vtkXMLPolyDataReader.h>
#include <vtkXMLPolyDataWriter.h>
#include <vtkXMLStructuredGridReader.h>
#include <vtkXMLStructuredGridWriter.h>
#include <vtkStructuredGrid.h>
#include <vtkUnsignedShortArray.h>

#include <array>
#include <algorithm>
#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace
{
class TestRangeImageSource : public vtkImageAlgorithm
{
public:
    static TestRangeImageSource* New() { return new TestRangeImageSource(); }
    vtkTypeMacro(TestRangeImageSource, vtkImageAlgorithm);
    int FillInputPortInformation(int, vtkInformation* info) override
    {
        info->Set(vtkAlgorithm::INPUT_IS_OPTIONAL(), 1);
        return 1;
    }

    int RequestInformation(vtkInformation*, vtkInformationVector**, vtkInformationVector* outputVector) override
    {
        int extent[6] = {0, 3, 0, 1, 0, 0};
        vtkInformation* info = outputVector->GetInformationObject(0);
        info->Set(vtkStreamingDemandDrivenPipeline::WHOLE_EXTENT(), extent, 6);
        info->Set(vtkAlgorithm::CAN_PRODUCE_SUB_EXTENT(), 1);
        return 1;
    }

    int RequestData(vtkInformation*, vtkInformationVector**, vtkInformationVector* outputVector) override
    {
        vtkInformation* info = outputVector->GetInformationObject(0);
        int extent[6]{};
        vtkStreamingDemandDrivenPipeline::GetUpdateExtent(info, extent);
        vtkImageData* image = vtkImageData::GetData(info);
        image->SetExtent(extent);
        image->AllocateScalars(VTK_FLOAT, 1);
        vtkDataArray* range = image->GetPointData()->GetScalars();
        range->SetName("Range");
        auto* data = static_cast<float*>(image->GetScalarPointer());
        for (vtkIdType index = 0; index < image->GetNumberOfPoints(); ++index)
        {
            double point[3]{};
            image->GetPoint(index, point);
            data[index] = static_cast<float>(point[1] * 4.0 + point[0] + 1.0);
        }
        return 1;
    }
};

class TestRangeGridSource : public vtkStructuredGridAlgorithm
{
public:
    static TestRangeGridSource* New() { return new TestRangeGridSource(); }
    vtkTypeMacro(TestRangeGridSource, vtkStructuredGridAlgorithm);
    int FillInputPortInformation(int, vtkInformation* info) override
    {
        info->Set(vtkAlgorithm::INPUT_IS_OPTIONAL(), 1);
        return 1;
    }

    int RequestInformation(vtkInformation*, vtkInformationVector**, vtkInformationVector* outputVector) override
    {
        int extent[6] = {0, 3, 0, 1, 0, 0};
        vtkInformation* info = outputVector->GetInformationObject(0);
        info->Set(vtkStreamingDemandDrivenPipeline::WHOLE_EXTENT(), extent, 6);
        info->Set(vtkAlgorithm::CAN_PRODUCE_SUB_EXTENT(), 1);
        return 1;
    }

    int RequestData(vtkInformation*, vtkInformationVector**, vtkInformationVector* outputVector) override
    {
        vtkInformation* info = outputVector->GetInformationObject(0);
        int extent[6]{};
        vtkStreamingDemandDrivenPipeline::GetUpdateExtent(info, extent);
        auto* grid = vtkStructuredGrid::SafeDownCast(info->Get(vtkDataObject::DATA_OBJECT()));
        grid->SetExtent(extent);
        const int xSize = extent[1] - extent[0] + 1;
        const int ySize = extent[3] - extent[2] + 1;
        const int zSize = extent[5] - extent[4] + 1;
        auto points = vtkSmartPointer<vtkPoints>::New();
        points->SetDataTypeToDouble();
        points->SetNumberOfPoints(vtkIdType(xSize) * ySize * zSize);
        auto range = vtkSmartPointer<vtkFloatArray>::New();
        range->SetName("Range");
        range->SetNumberOfTuples(vtkIdType(xSize) * ySize * zSize);
        vtkIdType index = 0;
        for (int z = extent[4]; z <= extent[5]; ++z)
            for (int y = extent[2]; y <= extent[3]; ++y)
                for (int x = extent[0]; x <= extent[1]; ++x)
                {
                    points->SetPoint(index, double(x), double(y), double(z));
                    range->SetValue(index, static_cast<float>(y * 4.0 + x + 1.0));
                    ++index;
                }
        grid->SetPoints(points);
        grid->GetPointData()->AddArray(range);
        return 1;
    }
};
template<class T> QByteArray sampleBytes(const std::vector<T>& values)
{
    QByteArray data;
    for(const auto& value:values) {
        std::uint64_t bits=0; std::memcpy(&bits,&value,sizeof(T)); bits=qToLittleEndian(bits);
        data.append(reinterpret_cast<const char*>(&bits),sizeof(T));
    }
    return data;
}

// A regular three-pixel RGB, RGB+A or Gray+A TIFF created with libtiff, independent of the GE writer.
template<class Sample>
bool writeColorTiff(const QString& path, std::array<Sample, 12> row,
                    std::optional<uint16_t> alphaKind, bool tiled, bool separate,
                    uint16_t photometric = PHOTOMETRIC_RGB, uint16_t orientation = ORIENTATION_TOPLEFT,
                    bool fourthWithoutTag = false)
{
    const int channels = (photometric == PHOTOMETRIC_MINISBLACK ? 1 : 3) + ((alphaKind || fourthWithoutTag) ? 1 : 0);
    // Exercise host-endian decoding with a big-endian 16-bit fixture.
    const char* mode = sizeof(Sample) == 2 ? "wb" : "wl";
#ifdef _WIN32
    auto* handle = TIFFOpenW(reinterpret_cast<const wchar_t*>(path.utf16()), mode);
#else
    auto* handle = TIFFOpen(QFile::encodeName(path).constData(), mode);
#endif
    std::unique_ptr<TIFF, decltype(&TIFFClose)> tiff(handle, &TIFFClose);
    if (!tiff || !TIFFSetField(handle, TIFFTAG_IMAGEWIDTH, 3U)
        || !TIFFSetField(handle, TIFFTAG_IMAGELENGTH, 1U)
        || !TIFFSetField(handle, TIFFTAG_BITSPERSAMPLE, static_cast<int>(sizeof(Sample) * 8U))
        || !TIFFSetField(handle, TIFFTAG_SAMPLESPERPIXEL, channels)
        || !TIFFSetField(handle, TIFFTAG_PHOTOMETRIC, photometric)
        || !TIFFSetField(handle, TIFFTAG_ORIENTATION, orientation)
        || !TIFFSetField(handle, TIFFTAG_PLANARCONFIG, separate ? PLANARCONFIG_SEPARATE : PLANARCONFIG_CONTIG)
        || !TIFFSetField(handle, TIFFTAG_COMPRESSION, COMPRESSION_NONE)
        || (alphaKind && !TIFFSetField(handle, TIFFTAG_EXTRASAMPLES, static_cast<uint16_t>(1), &*alphaKind)))
        return false;

    if (tiled)
    {
        std::array<Sample, 16U * 16U * 4U> tile{};
        if (!TIFFSetField(handle, TIFFTAG_TILEWIDTH, 16U)
            || !TIFFSetField(handle, TIFFTAG_TILELENGTH, 16U))
            return false;
        if (separate)
        {
            for (uint16_t channel = 0; channel < channels; ++channel)
            {
                for (int x = 0; x < 3; ++x) tile[x] = row[x * channels + channel];
                if (TIFFWriteEncodedTile(handle, TIFFComputeTile(handle, 0, 0, 0, channel), tile.data(),
                                         16U * 16U * sizeof(Sample)) < 0)
                    return false;
            }
        }
        else
        {
            std::copy_n(row.begin(), 3 * channels, tile.begin());
            if (TIFFWriteEncodedTile(handle, 0, tile.data(), 16U * 16U * channels * sizeof(Sample)) < 0)
                return false;
        }
    }
    else
    {
        if (!TIFFSetField(handle, TIFFTAG_ROWSPERSTRIP, 1U))
            return false;
        if (separate)
        {
            for (uint16_t channel = 0; channel < channels; ++channel)
            {
                Sample plane[] = {row[channel], row[channels + channel], row[2 * channels + channel]};
                if (TIFFWriteScanline(handle, plane, 0, channel) < 0)
                    return false;
            }
        }
        else if (TIFFWriteScanline(handle, row.data(), 0, 0) < 0)
            return false;
    }
    return TIFFWriteDirectory(handle) == 1;
}

// Minimal TIFF fixture writer: all IFDs precede strips, making multipage/error tests independent of Qt plugins.
bool writeScalarTiff(const QString& path,const QVector<QByteArray>& pages,const QVector<quint16>& depths,const QVector<quint16>& formats,
                     quint16 orientation=1,bool bigEndian=false,const QVector<quint16>& photometrics={})
{
    QFile file(path); if(!file.open(QIODevice::WriteOnly)) return false;
    QDataStream stream(&file); stream.setByteOrder(bigEndian?QDataStream::BigEndian:QDataStream::LittleEndian);
    stream.writeRawData(bigEndian?"MM":"II",2); stream << quint16(42) << quint32(8);
    constexpr quint32 directorySize=2+11*12+4;
    quint32 strip=8+directorySize*pages.size();
    for(int index=0;index<pages.size();++index) {
        const auto entry=[&](quint16 tag,quint16 type,quint32 value) {
            stream << tag << type << quint32(1);
            if(type==3) stream << quint16(value) << quint16(0); else stream << value;
        };
        stream << quint16(11);
        entry(256,4,4); entry(257,4,1); entry(258,3,depths[index]); entry(259,3,1);
        entry(262,3,photometrics.isEmpty()?quint16(1):photometrics[index]); entry(273,4,strip); entry(274,3,orientation); entry(277,3,1);
        entry(278,4,1); entry(279,4,pages[index].size()); entry(339,3,formats[index]);
        stream << quint32(index+1<pages.size()?8+directorySize*(index+1):0);
        strip+=pages[index].size();
    }
    for(int index=0;index<pages.size();++index) {
        QByteArray data=pages[index];
        if(bigEndian) for(int offset=0;offset<data.size();offset+=depths[index]/8) std::reverse(data.begin()+offset,data.begin()+offset+depths[index]/8);
        stream.writeRawData(data.constData(),data.size());
    }
    return stream.status()==QDataStream::Ok;
}

// Minimal single-page tiled TIFF fixture (little-endian); tileData holds every tile in
// row-major tile order, each tile row-major and padded to tileWidth*tileLength samples.
bool writeTiledScalarTiff(const QString& path,const QByteArray& tileData,quint16 bits,quint16 format,quint16 photometric,
                          quint32 width,quint32 height,quint32 tileWidth,quint32 tileLength)
{
    const quint32 tilesX=(width+tileWidth-1)/tileWidth, tilesY=(height+tileLength-1)/tileLength;
    const quint32 tiles=tilesX*tilesY, tileBytes=tileWidth*tileLength*(bits/8U);
    if(tileBytes==0||static_cast<quint32>(tileData.size())!=tiles*tileBytes) return false;
    QFile file(path); if(!file.open(QIODevice::WriteOnly)) return false;
    QDataStream stream(&file); stream.setByteOrder(QDataStream::LittleEndian);
    stream.writeRawData("II",2); stream << quint16(42) << quint32(8);
    constexpr quint32 directorySize=2+11*12+4;
    const quint32 arrays=8+directorySize, dataStart=arrays+2*tiles*4U;
    const auto entry=[&](quint16 tag,quint16 type,quint32 count,quint32 value) {
        stream << tag << type << count;
        if(type==3) stream << quint16(value) << quint16(0); else stream << value;
    };
    stream << quint16(11);
    entry(256,4,1,width); entry(257,4,1,height); entry(258,3,1,bits); entry(259,3,1,1);
    entry(262,3,1,photometric); entry(277,3,1,1);
    entry(322,4,1,tileWidth); entry(323,4,1,tileLength);
    entry(324,4,tiles,tiles==1?dataStart:arrays); entry(325,4,tiles,tiles==1?tileBytes:arrays+tiles*4U);
    entry(339,3,1,format);
    stream << quint32(0);
    if(tiles>1) {
        for(quint32 tile=0;tile<tiles;++tile) stream << quint32(dataStart+tile*tileBytes);
        for(quint32 tile=0;tile<tiles;++tile) stream << tileBytes;
    }
    stream.writeRawData(tileData.constData(),tileData.size());
    return stream.status()==QDataStream::Ok;
}

// Writes one single-strip grayscale TIFF whose header may declare more than the file holds.
bool writeDeclaredTiff(const QString& path, quint32 width, quint32 height, quint32 stripByteCount,
                       const QByteArray& payload, std::optional<quint32> stripOffset = std::nullopt,
                       quint16 bits = 8, quint16 compression = 1)
{
    QFile file(path); if(!file.open(QIODevice::WriteOnly)) return false;
    QDataStream stream(&file); stream.setByteOrder(QDataStream::LittleEndian);
    stream.writeRawData("II",2); stream << quint16(42) << quint32(8);
    constexpr quint32 directorySize=2+9*12+4;
    const auto entry=[&](quint16 tag,quint16 type,quint32 value) {
        stream << tag << type << quint32(1);
        if(type==3) stream << quint16(value) << quint16(0); else stream << value;
    };
    stream << quint16(9);
    entry(256,4,width); entry(257,4,height); entry(258,3,bits); entry(259,3,compression); entry(262,3,1);
    entry(273,4,stripOffset.value_or(8+directorySize)); entry(277,3,1); entry(278,4,height);
    entry(279,4,stripByteCount);
    stream << quint32(0);
    stream.writeRawData(payload.constData(),payload.size());
    return stream.status()==QDataStream::Ok;
}

// Minimal PNG fixture: a valid signature and IHDR with a tiny zlib IDAT, independent of Qt plugins.
quint32 pngCrc(const QByteArray& data)
{
    quint32 crc=0xffffffffU;
    for(const char byte:data) {
        crc^=static_cast<unsigned char>(byte);
        for(int bit=0;bit<8;++bit) crc=(crc>>1)^(0xedb88320U&(0U-(crc&1U)));
    }
    return crc^0xffffffffU;
}

QByteArray pngChunk(const QByteArray& type, const QByteArray& data)
{
    QByteArray chunk; QDataStream stream(&chunk,QIODevice::WriteOnly);
    stream << quint32(data.size());
    stream.writeRawData(type.constData(),4); stream.writeRawData(data.constData(),data.size());
    stream << pngCrc(type+data);
    return chunk;
}

QByteArray declaredPng(quint32 width, quint32 height, quint8 bitDepth = 16,
                       const QByteArray& inflated = QByteArray(64, '\0'))
{
    QByteArray header; QDataStream stream(&header,QIODevice::WriteOnly);
    stream << width << height << bitDepth << quint8(0) << quint8(0) << quint8(0) << quint8(0);
    // qCompress prefixes a 4-byte length to a zlib stream; PNG IDAT is the zlib stream.
    return QByteArray("\x89PNG\r\n\x1a\n",8) + pngChunk("IHDR",header)
        + pngChunk("IDAT",qCompress(inflated,9).mid(4)) + pngChunk("IEND",{});
}

// Inserts one ancillary chunk after the fixed 25-byte signature+IHDR prefix of a Qt-written PNG.
bool insertPngChunkAfterIhdr(const QString& path, const QByteArray& type, const QByteArray& data)
{
    QFile file(path);
    if(!file.open(QIODevice::ReadOnly)) return false;
    QByteArray bytes=file.readAll();
    file.close();
    if(bytes.size()<=33 || !bytes.startsWith(QByteArray("\x89PNG\r\n\x1a\n",8))
       || bytes.mid(12,4)!="IHDR") return false;
    bytes.insert(33,pngChunk(type,data));
    if(!file.open(QIODevice::WriteOnly|QIODevice::Truncate)) return false;
    return file.write(bytes)==bytes.size();
}

template <typename T>
bool sameSpan(const GraphicsSpan<T>& a, const GraphicsSpan<T>& b)
{
    return std::equal(a.begin(), a.end(), b.begin(), b.end());
}

RangeSamples makeRange()
{
    RangeSamples frame;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    frame.width = 2;
    frame.height = 2;
    frame.zValues = {1.0F, 2.0F, 3.0F, 4.0F};
    return frame;
}

CloudSamples makePointCloud()
{
    CloudSamples cloud;
    cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
    cloud.xyz = {0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F};
    return cloud;
}

QImage makeImage()
{
    QImage image(2, 2, QImage::Format_RGB888);
    image.fill(Qt::red);
    return image;
}

bool hasComponent(const int mask, const int bit)
{
    return (mask & bit) != 0;
}

/** A source component of a frame by id, or null. */
const GraphicsSampleComponentResource* sourceComponentOf(const GraphicsFrame& frame, const std::string_view id)
{
    for (const auto& component : frame.sourceComponents())
        if (component.descriptor.id == id) return &component;
    return nullptr;
}

SurfaceSamples makeSurface()
{
    SurfaceSamples mesh;
    mesh.lengthUnit = GraphicsLengthUnit::Millimeter;
    mesh.xyz = {0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F};
    mesh.triangles = {0U, 1U, 2U};
    return mesh;
}

/** Opens the first Range of a frame as every consumer does. */
GraphicsRangeReader openedRange(const GraphicsFrame& frame)
{
    return GraphicsRangeReader(GraphicsRangeHandle(frame, frame.ranges().front()));
}

/** X and Y of a sample, counted row by row, in `unit`. */
std::array<double, 2> xyOf(const GraphicsRangeReader& range, const std::size_t sample, const GraphicsLengthUnit unit)
{
    const auto columns = static_cast<std::size_t>(range.width());
    const auto xy = range.physicalXY(static_cast<int>(sample % columns), static_cast<int>(sample / columns), unit);
    return {xy.x, xy.y};
}

/** One resource of every kind, each with capture information of its own. */
GraphicsFrame makeCaptureFrame()
{
    // Tilted, so that every plane can project it.
    SurfaceSamples surface = makeSurface();
    surface.xyz = {0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 1.0F};
    GraphicsFrameAssembler builder;
    makeRange().addTo(builder);
    addGraphicsImage(builder, "image", graphicsImageFromQImage(builder, makeImage()).value(), "Image");
    makePointCloud().addTo(builder, "cloud");
    surface.addTo(builder, "surface");
    GraphicsFrameContent& content = builder.content();
    GraphicsCaptureFixture::fill(content.images.back().descriptor.capture, 1U);
    GraphicsCaptureFixture::fill(content.ranges.back().descriptor.capture, 2U);
    GraphicsCaptureFixture::fill(content.pointClouds.back().descriptor.capture, 3U);
    GraphicsCaptureFixture::fill(content.surfaces.back().descriptor.capture, 4U);
    content.metadata.attributes.setText("Station", "7");
    return std::move(builder).publish().value();
}

// Random-access write-only device that discards payload bytes while tracking
// positions, so large-array write cases stream real data without storing it.
class DiscardingDevice final : public QIODevice
{
public:
    [[nodiscard]] bool isSequential() const override { return false; }
    [[nodiscard]] qint64 size() const override { return m_highWater; }
    [[nodiscard]] qint64 pos() const override { return m_position; }
    bool seek(const qint64 position) override
    {
        if (position < 0)
        {
            return false;
        }
        m_position = position;
        return true;
    }

protected:
    qint64 readData(char*, qint64) override { return -1; }
    qint64 writeData(const char*, const qint64 size) override
    {
        if (size < 0)
        {
            return -1;
        }
        m_position += size;
        m_highWater = qMax(m_highWater, m_position);
        return size;
    }

private:
    qint64 m_position = 0;
    qint64 m_highWater = 0;
};

// Random-access device for frames too large to store in a test. It keeps small transfers, records
// where large ones go, and never touches their memory, so untouched pages stay unallocated.
class SparseDevice final : public QIODevice
{
public:
    struct Transfer
    {
        const char* memory = nullptr;
        qint64 position = 0;
        qint64 bytes = 0;
    };

    [[nodiscard]] bool isSequential() const override { return false; }
    [[nodiscard]] qint64 size() const override { return m_size; }
    [[nodiscard]] qint64 pos() const override { return m_position; }
    bool seek(const qint64 position) override
    {
        if (position < 0) return false;
        m_position = position;
        return true;
    }

    /** Takes the large transfers recorded so far. */
    [[nodiscard]] std::vector<Transfer> takeTransfers() { return std::exchange(m_transfers, {}); }

protected:
    qint64 readData(char* const data, const qint64 bytes) override
    {
        if (bytes < 0 || bytes > m_size - m_position) return -1;
        if (bytes >= kLargeBytes) m_transfers.push_back({data, m_position, bytes});
        else
        {
            std::fill_n(data, bytes, '\0');
            for (auto it = m_small.lower_bound(m_position); it != m_small.end() && it->first < m_position + bytes; ++it)
                data[it->first - m_position] = it->second;
        }
        m_position += bytes;
        return bytes;
    }
    qint64 writeData(const char* const data, const qint64 bytes) override
    {
        if (bytes < 0) return -1;
        if (bytes >= kLargeBytes) m_transfers.push_back({data, m_position, bytes});
        else for (qint64 index = 0; index < bytes; ++index) m_small[m_position + index] = data[index];
        m_position += bytes;
        m_size = qMax(m_size, m_position);
        return bytes;
    }

private:
    static constexpr qint64 kLargeBytes = 1024 * 1024;
    std::map<qint64, char> m_small;
    std::vector<Transfer> m_transfers;
    qint64 m_position = 0;
    qint64 m_size = 0;
};

/** File position of a payload that the transfers cover exactly once and in order, or -1. */
qint64 coveredPosition(const std::vector<SparseDevice::Transfer>& transfers, const void* const data,
                       const std::size_t bytes)
{
    const auto* const begin = static_cast<const char*>(data);
    qint64 start = -1;
    qint64 covered = 0;
    for (const SparseDevice::Transfer& transfer : transfers)
    {
        if (transfer.memory < begin || transfer.memory >= begin + bytes) continue;
        if (start < 0) start = transfer.position;
        if (transfer.memory != begin + covered || transfer.position != start + covered) return -1;
        covered += transfer.bytes;
    }
    return covered == static_cast<qint64>(bytes) ? start : -1;
}

template <typename T>
GraphicsSpan<T> filledSpan(GraphicsFrameAssembler& builder, const std::size_t count, const T value)
{
    auto region = builder.reserve<T>(count).value();
    std::fill(region.begin(), region.end(), value);
    return builder.seal(std::move(region));
}

// For cases that never read the samples, so the backing pages stay untouched.
template <typename T>
GraphicsSpan<T> unfilledSpan(GraphicsFrameAssembler& builder, const std::size_t count)
{
    auto region = builder.reserve<T>(count).value();
    return builder.seal(std::move(region));
}

/** Adds a Range whose samples lie in memory that the test provides, with the size and calibration of `range`. */
void addPlacedRange(GraphicsFrameAssembler& builder, const std::string_view id, RangeFrame range,
                    const GraphicsSpan<float>& heights, const GraphicsSpan<float>& intensity = {},
                    const GraphicsSpan<std::uint8_t>& rgb = {}, const std::string_view displayName = {},
                    const std::string_view groupId = {})
{
    using Role = GraphicsChannelRole;
    GraphicsResourceSamples samples(builder, id, groupId, range.width, range.height);
    samples.add(heights, Role::CoordinateC, range.z.samples);
    if (!intensity.empty()) samples.add(intensity, Role::Intensity, range.intensity.samples);
    if (!rgb.empty())
        samples.add(rgb, {{Role::Red, &range.color.red}, {Role::Green, &range.color.green}, {Role::Blue, &range.color.blue}});
    builder.addRange(id, std::move(range), displayName, groupId);
}

// The running GraphicsEngine version, injected by CMake from the project version.
constexpr quint16 kFileVersionMajor = static_cast<quint16>(GRAPHICSENGINE_FILE_VERSION_MAJOR);
constexpr quint16 kFileVersionMinor = static_cast<quint16>(GRAPHICSENGINE_FILE_VERSION_MINOR);
constexpr quint16 kFileVersionPatch = static_cast<quint16>(GRAPHICSENGINE_FILE_VERSION_PATCH);

QString fileVersionString(const quint16 major, const quint16 minor, const quint16 patch)
{
    return QStringLiteral("%1.%2.%3").arg(int(major)).arg(int(minor)).arg(int(patch));
}
}

class GraphicsSceneFileLoaderTests final : public QObject
{
    Q_OBJECT

private slots:
    void loadPatternsPreserveContextContracts()
    {
        using namespace GraphicsLoadFormatPlan;
        // A 2x1 lossless WebP with known RGB samples; independent of any installed writer.
        const auto webp = QByteArray::fromBase64(
            "UklGRigAAABXRUJQVlA4TBsAAAAvAQAAAA+gIG0DFitpdx7x9pno+Y+ToQIR/Q8A");
        const bool canReadWebp = !QImage::fromData(webp, "WEBP").isNull();
        QStringList expectedImages{"*.png", "*.jpg", "*.jpeg", "*.bmp", "*.tif", "*.tiff"};
        if (canReadWebp) expectedImages.append(QStringLiteral("*.webp"));
        QStringList expectedScenes{"*.gfd", "*.csv", "*.ply", "*.stl", "*.obj", "*.vtp", "*.xyz", "*.vti", "*.vts",
                                   "*.tif", "*.tiff", "*.png", "*.pgm", "*.pnm"};
        auto images = patterns(Context::File, Group::Images);
        auto scenes = GraphicsSceneFileLoader::supportedExtensions();
        expectedImages.sort(); expectedScenes.sort(); images.sort(); scenes.sort();
        QCOMPARE(images, expectedImages);
        QCOMPARE(scenes, expectedScenes);
        auto all = patterns(Context::File);
        auto partition = patterns(Context::File, Group::Images) + patterns(Context::File, Group::Scene);
        all.sort(); partition.sort();
        QCOMPARE(all, partition);
        QCOMPARE(all.size(), QSet<QString>(all.begin(), all.end()).size());
        for (const auto& pattern : all)
        {
            const QString path = QStringLiteral("folder.with.suffix/input") + pattern.mid(1).toUpper();
            QCOMPARE(GraphicsInputFileLoader::isImageFile(path), expectedImages.contains(pattern));
            QCOMPARE(GraphicsSceneFileLoader::supportsFile(path), expectedScenes.contains(pattern));
        }
        QVERIFY(patterns(Context::File, Group::Images).contains(QStringLiteral("*.png")));
        QVERIFY(!patterns(Context::File, Group::Scene).contains(QStringLiteral("*.png")));
        QVERIFY(patterns(Context::Scene, Group::Scene).contains(QStringLiteral("*.png")));

        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString webpPath = directory.filePath(QStringLiteral("source.WEBP"));
        QFile input(webpPath);
        QVERIFY(input.open(QIODevice::WriteOnly));
        QCOMPARE(input.write(webp), qint64(webp.size()));
        input.close();
        QVERIFY(GraphicsInputFileLoader::isImageFile(webpPath)); // Suffix classification, not availability.
        QCOMPARE(supportsPath(webpPath, Context::File), canReadWebp);
        QVERIFY(!GraphicsSceneFileLoader::supportsFile(webpPath));
        const QImage decoded = GraphicsInputFileLoader::loadImage(webpPath);
        QCOMPARE(!decoded.isNull(), canReadWebp);
        if (canReadWebp)
        {
            QCOMPARE(decoded.size(), QSize(2, 1));
            QCOMPARE(decoded.pixelColor(0, 0), QColor(17, 34, 51));
            QCOMPARE(decoded.pixelColor(1, 0), QColor(128, 63, 4));
        }

        for (const QString& path : {"input.ppm", "input.gif", "input.pg3d", "folder.png/input", "input."})
        {
            QVERIFY(!GraphicsInputFileLoader::isImageFile(path));
            QVERIFY(!GraphicsSceneFileLoader::supportsFile(path));
            QCOMPARE(routeForPath(path, Context::File), Route::Unsupported);
        }
    }

    void depthRasterAliasesRetainCalibration_data()
    {
        QTest::addColumn<QString>("extension");
        QTest::newRow("png") << QStringLiteral("PNG");
        QTest::newRow("pgm") << QStringLiteral("pgm");
        QTest::newRow("pnm") << QStringLiteral("PNM");
    }

    void depthRasterAliasesRetainCalibration()
    {
        QFETCH(QString, extension);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("depth.") + extension);
        if (extension == QStringLiteral("PNG"))
        {
            QImage image(4, 1, QImage::Format_Grayscale16);
            const std::array<std::uint16_t, 4> values{0, 7, 1024, 65535};
            std::memcpy(image.scanLine(0), values.data(), sizeof(values));
            QVERIFY(image.save(path, "PNG"));
            const auto imageInput = GraphicsInputFileLoader::loadFrame(path, GraphicsFrameContext::local());
            QVERIFY2(imageInput.succeeded(), qPrintable(imageInput.diagnostic));
            QCOMPARE(imageInput.frame.images().size(), std::size_t(1));
            QVERIFY(imageInput.frame.ranges().empty());
            QCOMPARE(imageInput.frame.metadata().frameId, std::string("depth"));
            QCOMPARE(imageInput.frame.metadata().cohortId, imageInput.frame.metadata().sourceName);
            QCOMPARE(graphicsImageScalarAt(GraphicsImageHandle(imageInput.frame, imageInput.frame.images().front()), 2, 0), 1024.0);
        }
        else
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            const QByteArray bytes("P2\n4 1\n65535\n0 7 1024 65535\n");
            QCOMPARE(file.write(bytes), qint64(bytes.size()));
        }
        DepthRasterImportOptions options;
        options.xPitchMm = 0.5;
        options.yPitchMm = 0.25;
        options.zScaleMmPerUnit = 0.25;
        options.zOffsetMm = -1.0;
        options.hasInvalidRawValue = true;
        options.invalidRawValue = 7;
        const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local(), options);
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        QCOMPARE(loaded.kind, GraphicsSceneFileKind::DepthRaster);
        QVERIFY(loaded.frame.images().empty());
        QCOMPARE(loaded.frame.ranges().size(), std::size_t(1));
        const auto range = rangeSamples(loaded.frame);
        QCOMPARE(range.width, 4);
        QCOMPARE(range.height, 1);
        QCOMPARE(range.xScale, 0.5);
        QCOMPARE(range.yScale, 0.25);
        QCOMPARE(range.zValues, (std::vector<float>{0, 7, 1024, 65535}));
        const auto reader = openedRange(loaded.frame);
        const auto height = [&](const int column) {
            return reader.value(RangeFrameChannel::Range, column, 0, GraphicsLengthUnit::Millimeter);
        };
        QCOMPARE(height(0), std::optional(-1.0));
        QVERIFY(!height(1));
        QCOMPARE(height(2), std::optional(255.0));
        QCOMPARE(height(3), std::optional(16382.75));
    }

    void scenePngRejectsColorButTiffRemainsNativeImage()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString colorPath = directory.filePath(QStringLiteral("color.png"));
        QVERIFY(makeImage().save(colorPath));
        const auto color = GraphicsSceneFileLoader::load(colorPath, GraphicsFrameContext::local());
        QCOMPARE(color.error, GraphicsSceneFileError::UnsupportedChannels);
        for (const QString& suffix : {"tif", "TIFF"})
        {
            const QString path = directory.filePath(QStringLiteral("native.") + suffix);
            QVERIFY(writeScalarTiff(path, {sampleBytes<float>({-3, 1.0e30F, 0, 4})}, {32}, {3}));
            const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
            QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
            QVERIFY(loaded.frame.ranges().empty());
            QCOMPARE(loaded.frame.images().size(), std::size_t(1));
            QCOMPARE(loaded.frame.metadata().frameId, std::string("native"));
            QCOMPARE(loaded.frame.metadata().cohortId, std::string("file:") + loaded.frame.metadata().sourceName);
            QCOMPARE(loaded.frame.images().front().descriptor.groupId, loaded.frame.metadata().cohortId);
            QCOMPARE(imageFormat(imageHandle(loaded.frame)), GraphicsPixelFormat::Mono32f);
            QCOMPARE(graphicsImageScalarAt(imageHandle(loaded.frame), 0, 0), -3.0);
        }
    }

    void depthRasterConstructionKeepsSampleContracts_data()
    {
        QTest::addColumn<QByteArray>("encoding");
        QTest::addColumn<int>("bits");
        for (const QByteArray& encoding : {QByteArray("P2"), QByteArray("P5"), QByteArray("PNG")})
            for (const int bits : {8, 16})
                QTest::newRow(qPrintable(QString::fromLatin1(encoding) + QString::number(bits))) << encoding << bits;
    }

    void depthRasterConstructionKeepsSampleContracts()
    {
        QFETCH(QByteArray, encoding);
        QFETCH(int, bits);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(encoding == "PNG" ? QStringLiteral("depth.png") : QStringLiteral("depth.pgm"));
        std::vector<std::uint16_t> samples = bits == 8
            ? std::vector<std::uint16_t>{0, 7, 31, 127, 200, 255}
            : std::vector<std::uint16_t>{0, 7, 255, 256, 32768, 65535};
        if (encoding == "PNG")
        {
            QImage image(3, 2, bits == 8 ? QImage::Format_Grayscale8 : QImage::Format_Grayscale16);
            for (int y = 0; y < 2; ++y)
                for (int x = 0; x < 3; ++x)
                    if (bits == 8) image.scanLine(y)[x] = static_cast<uchar>(samples[y * 3 + x]);
                    else reinterpret_cast<std::uint16_t*>(image.scanLine(y))[x] = samples[y * 3 + x];
            QVERIFY(image.save(path, "PNG"));
            // VTK PNG input keeps its lower-left row order; PGM retains file row order.
            std::rotate(samples.begin(), samples.begin() + 3, samples.end());
        }
        else
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QByteArray bytes = encoding + "\n3 2\n" + (bits == 8 ? "255\n" : "65535\n");
            for (const auto sample : samples)
            {
                if (encoding == "P2") bytes += QByteArray::number(sample) + ' ';
                else
                {
                    if (bits == 16) bytes.append(char(sample >> 8));
                    bytes.append(char(sample & 0xff));
                }
            }
            QCOMPARE(file.write(bytes), qint64(bytes.size()));
        }
        DepthRasterImportOptions options;
        options.xPitchMm = 0.5;
        options.yPitchMm = 0.25;
        options.zScaleMmPerUnit = -0.5;
        options.zOffsetMm = 2.0;
        options.hasInvalidRawValue = true;
        options.invalidRawValue = 7;
        const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local(), options);
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        QVERIFY(loaded.frame.isValid());
        const auto range = rangeSamples(loaded.frame);
        QCOMPARE(range.width, 3);
        QCOMPARE(range.height, 2);
        QCOMPARE(range.rangeField.bitsPerSample, std::uint8_t(bits));
        QCOMPARE(range.rangeField.id, std::string("file.depth"));
        QCOMPARE(range.rangeField.unitSymbol, std::string("mm"));
        // The file's own numbers stay; the options only say what they mean.
        QCOMPARE(range.z.scale, -0.5);
        QCOMPARE(range.z.offset, 2.0);
        QCOMPARE(range.zValues, (std::vector<float>(samples.begin(), samples.end())));
        const auto checkHeights = [&](const GraphicsFrame& frame, const auto& expected) {
            const auto reader = openedRange(frame);
            for (std::size_t index = 0; index < samples.size(); ++index)
                QCOMPARE(reader.value(RangeFrameChannel::Range, int(index % 3U), int(index / 3U), GraphicsLengthUnit::Millimeter),
                         expected(samples[index]));
        };
        checkHeights(loaded.frame, [](const std::uint16_t code) {
            return code == 7 ? std::nullopt : std::optional(code * -0.5 + 2.0);
        });
        // A finite calibration can still go beyond the numbers of a double.
        options.zScaleMmPerUnit = (std::numeric_limits<double>::max)();
        const auto overflow = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local(), options);
        QVERIFY2(overflow.succeeded(), qPrintable(overflow.diagnostic));
        checkHeights(overflow.frame, [](const std::uint16_t code) {
            return code == 0 ? std::optional(2.0) : std::nullopt;
        });
        // Nonfinite calibration and nonpositive pitches are rejected identically.
        std::vector<DepthRasterImportOptions> invalidOptions;
        for (const double bad : {0.0, -1.0, std::numeric_limits<double>::infinity(),
                                 std::numeric_limits<double>::quiet_NaN()})
        {
            DepthRasterImportOptions invalid;
            invalid.xPitchMm = bad; invalidOptions.push_back(invalid);
            invalid = {}; invalid.yPitchMm = bad; invalidOptions.push_back(invalid);
            if (!std::isfinite(bad))
            {
                invalid = {}; invalid.zScaleMmPerUnit = bad; invalidOptions.push_back(invalid);
                invalid = {}; invalid.zOffsetMm = bad; invalidOptions.push_back(invalid);
            }
        }
        for (const auto& invalid : invalidOptions)
        {
            const auto rejected = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local(), invalid);
            QCOMPARE(rejected.error, GraphicsSceneFileError::InvalidData);
            QCOMPARE(rejected.kind, GraphicsSceneFileKind::DepthRaster);
            QVERIFY(!rejected.frame.isValid());
        }
    }

    void depthImportReportsSignificantBits()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());

        const auto writePng = [&directory](const QString& name,
                                           const std::vector<std::uint16_t>& samples,
                                           const int significantBits) {
            const QString path = directory.filePath(name);
            QImage image(3, 2, QImage::Format_Grayscale16);
            for (int y = 0; y < 2; ++y)
                for (int x = 0; x < 3; ++x)
                    reinterpret_cast<std::uint16_t*>(image.scanLine(y))[x] = samples[y * 3 + x];
            if (!image.save(path, "PNG")) return QString();
            if (significantBits > 0
                && !insertPngChunkAfterIhdr(path, "sBIT", QByteArray(1, char(significantBits))))
            {
                return QString();
            }
            return path;
        };
        const auto writePgm = [&directory](const QString& name, const int maximum,
                                           const std::vector<std::uint16_t>& samples) {
            const QString path = directory.filePath(name);
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly)) return QString();
            QByteArray bytes = QByteArray("P5\n3 2\n") + QByteArray::number(maximum) + "\n";
            for (const auto sample : samples)
            {
                bytes.append(char(sample >> 8));
                bytes.append(char(sample & 0xff));
            }
            return file.write(bytes) == bytes.size() ? path : QString();
        };
        const auto compareSamples = [](const std::vector<std::uint16_t>& expected, const RangeSamples& range) {
            QCOMPARE(range.zValues, (std::vector<float>(expected.begin(), expected.end())));
            QCOMPARE(range.z.scale, 1.0);
            QCOMPARE(range.z.offset, 0.0);
        };

        // A 16-bit PNG without sBIT reports its container width and preserves stored codes.
        const std::vector<std::uint16_t> codes{0, 1, 4095, 100, 2048, 4000};
        std::vector<std::uint16_t> pngOrder = codes;
        std::rotate(pngOrder.begin(), pngOrder.begin() + 3, pngOrder.end());
        const QString plainPath = writePng(QStringLiteral("plain.png"), codes, 0);
        QVERIFY(!plainPath.isEmpty());
        auto loaded = GraphicsSceneFileLoader::load(plainPath, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        const auto plain = rangeSamples(loaded.frame);
        QCOMPARE(plain.rangeField.bitsPerSample, std::uint8_t(16));
        compareSamples(pngOrder, plain);

        // sBIT reports the significant precision without changing stored values.
        const QString sbitPath = writePng(QStringLiteral("sbit.png"), codes, 12);
        QVERIFY(!sbitPath.isEmpty());
        loaded = GraphicsSceneFileLoader::load(sbitPath, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        const auto sbit = rangeSamples(loaded.frame);
        QCOMPARE(sbit.rangeField.bitsPerSample, std::uint8_t(12));
        compareSamples(pngOrder, sbit);

        // Malformed sBIT metadata falls back to the 16-bit container width.
        const std::vector<std::pair<QString, QByteArray>> invalidSbit{
            {QStringLiteral("sbit-length.png"), QByteArray("\x0c\x0c", 2)},
            {QStringLiteral("sbit-zero.png"), QByteArray(1, '\0')},
            {QStringLiteral("sbit-overflow.png"), QByteArray(1, char(20))}};
        for (const auto& [name, data] : invalidSbit)
        {
            const QString path = writePng(name, codes, 0);
            QVERIFY(!path.isEmpty());
            QVERIFY(insertPngChunkAfterIhdr(path, "sBIT", data));
            loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
            QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
            const auto fallback = rangeSamples(loaded.frame);
            QCOMPARE(fallback.rangeField.bitsPerSample, std::uint8_t(16));
            compareSamples(pngOrder, fallback);
        }

        // A writer-left-shifted 12-bit source keeps its aligned codes; import does not unshift.
        const std::vector<std::uint16_t> shifted{0, 16, 65520, 1600, 32768, 64000};
        std::vector<std::uint16_t> shiftedOrder = shifted;
        std::rotate(shiftedOrder.begin(), shiftedOrder.begin() + 3, shiftedOrder.end());
        const QString shiftedPath = writePng(QStringLiteral("shifted.png"), shifted, 12);
        QVERIFY(!shiftedPath.isEmpty());
        loaded = GraphicsSceneFileLoader::load(shiftedPath, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        const auto shiftedRange = rangeSamples(loaded.frame);
        QCOMPARE(shiftedRange.rangeField.bitsPerSample, std::uint8_t(12));
        compareSamples(shiftedOrder, shiftedRange);

        // PGM derives the precision from maxval: 4095 needs 12 bits, 1000 needs 10.
        for (const auto& [maximum, expectedBits] : {std::pair{1000, 10}, std::pair{4095, 12}})
        {
            const std::vector<std::uint16_t> samples{0, 1, static_cast<std::uint16_t>(maximum),
                                                     static_cast<std::uint16_t>(maximum / 2), 2, 3};
            const QString pgmPath = writePgm(
                QStringLiteral("max-%1.pgm").arg(maximum), maximum, samples);
            QVERIFY(!pgmPath.isEmpty());
            loaded = GraphicsSceneFileLoader::load(pgmPath, GraphicsFrameContext::local());
            QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
            const auto pgm = rangeSamples(loaded.frame);
            QCOMPARE(pgm.rangeField.bitsPerSample, std::uint8_t(expectedBits));
            compareSamples(samples, pgm);
        }
    }

    void depthRasterRejectsUnprovenSizesBeforeAllocation_data()
    {
        QTest::addColumn<QByteArray>("bytes");
        QTest::addColumn<int>("error");
        const int decode = int(GraphicsSceneFileError::DecodeFailed);
        const int invalid = int(GraphicsSceneFileError::InvalidData);
        // Tiny headers declaring ~7.2 GB (60000 x 60000 x 2 bytes) must fail before allocation.
        QTest::newRow("p5-huge") << QByteArray("P5\n60000 60000\n65535\n\x01\x02\x03\x04", 25) << decode;
        QTest::newRow("p2-huge") << QByteArray("P2\n60000 60000\n65535\n1 2 3 4\n") << decode;
        // The largest declarable dimensions are still proven against the file first.
        QTest::newRow("p5-max-dimensions")
            << QByteArray("P5\n2147483647 2147483647\n65535\n\x01", 32) << decode;
        // 3 x 2 16-bit needs exactly 12 payload bytes; one short is rejected.
        QTest::newRow("p5-one-byte-short") << QByteArray("P5\n3 2\n65535\n").append(11, '\x01') << decode;
        // Enough bytes for the minimum encoding, but fewer samples than declared.
        QTest::newRow("p2-token-short") << QByteArray("P2\n3 2\n255\n1 2 3 4 5    \n") << decode;
        QTest::newRow("p2-malformed") << QByteArray("P2\n3 1\n255\n1 x 3\n") << invalid;
        QTest::newRow("p2-out-of-range") << QByteArray("P2\n3 1\n255\n1 256 3\n") << invalid;
        QTest::newRow("png-huge") << declaredPng(60000, 60000) << decode;
        // Depth PNG is 8/16-bit gray only; low-bit gray is rejected before decoding.
        const int unsupported = int(GraphicsSceneFileError::UnsupportedChannels);
        QTest::newRow("png-1bit-huge") << declaredPng(60000, 60000, 1) << unsupported;
        QTest::newRow("png-1bit-mask")
            << declaredPng(2000, 2000, 1, QByteArray(2000 * (1 + 250), '\0')) << unsupported;
        QTest::newRow("png-4bit") << declaredPng(4, 4, 4, QByteArray(4 * (1 + 2), '\0')) << unsupported;
    }

    void depthRasterRejectsUnprovenSizesBeforeAllocation()
    {
        QFETCH(QByteArray, bytes);
        QFETCH(int, error);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(bytes.startsWith('P') ? QStringLiteral("depth.pgm")
                                                                      : QStringLiteral("depth.png"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(bytes), qint64(bytes.size()));
        file.close();
        const auto rejected = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
        QCOMPARE(int(rejected.error), error);
        QCOMPARE(rejected.kind, GraphicsSceneFileKind::DepthRaster);
        QVERIFY(!rejected.diagnostic.isEmpty());
        QVERIFY(rejected.frame.ranges().empty());
    }

    void depthRasterHasNoFixedSizeCap()
    {
        // The size proof is content-based: an exact P5 payload passes regardless of its size,
        // and a maximally compressible PNG still fits deflate's expansion bound.
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString pgmPath = directory.filePath(QStringLiteral("exact.pgm"));
        QFile pgm(pgmPath);
        QVERIFY(pgm.open(QIODevice::WriteOnly));
        const QByteArray pgmBytes = QByteArray("P5\n2048 1024\n65535\n").append(2048 * 1024 * 2, '\x01');
        QCOMPARE(pgm.write(pgmBytes), qint64(pgmBytes.size()));
        pgm.close();
        const auto exact = GraphicsSceneFileLoader::load(pgmPath, GraphicsFrameContext::local());
        QVERIFY2(exact.succeeded(), qPrintable(exact.diagnostic));
        const auto exactRange = rangeSamples(exact.frame);
        QCOMPARE(exactRange.zValues.size(), std::size_t(2048 * 1024));
        QCOMPARE(exactRange.zValues.back(), float(0x0101));

        const QString pngPath = directory.filePath(QStringLiteral("zeros.png"));
        QImage zeros(2048, 2048, QImage::Format_Grayscale16);
        zeros.fill(0);
        QVERIFY(zeros.save(pngPath, "PNG", 0));
        const auto compressed = GraphicsSceneFileLoader::load(pngPath, GraphicsFrameContext::local());
        QVERIFY2(compressed.succeeded(), qPrintable(compressed.diagnostic));
        QCOMPARE(compressed.frame.ranges().front().payload.width, 2048);

    }

    void tiffRejectsUnprovenSizesBeforeAllocation()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString huge = directory.filePath(QStringLiteral("huge.tif"));
        QVERIFY(writeDeclaredTiff(huge, 60000, 60000, 16, QByteArray(16, '\x01')));
        auto rejected = GraphicsInputFileLoader::loadFrame(huge, GraphicsFrameContext::local());
        QCOMPARE(rejected.error, GraphicsSceneFileError::DecodeFailed);
        QVERIFY(rejected.frame.images().empty());

        const QString outside = directory.filePath(QStringLiteral("outside.tif"));
        QVERIFY(writeDeclaredTiff(outside, 4, 1, 4, QByteArray(4, '\x01'), 4096U));
        rejected = GraphicsInputFileLoader::loadFrame(outside, GraphicsFrameContext::local());
        QCOMPARE(rejected.error, GraphicsSceneFileError::DecodeFailed);
        QVERIFY2(rejected.diagnostic.contains(QStringLiteral("outside the file")),
                 qPrintable(rejected.diagnostic));

        const QString shortStrip = directory.filePath(QStringLiteral("short.tif"));
        QVERIFY(writeDeclaredTiff(shortStrip, 4, 2, 7, QByteArray(7, '\x01')));
        rejected = GraphicsInputFileLoader::loadFrame(shortStrip, GraphicsFrameContext::local());
        QCOMPARE(rejected.error, GraphicsSceneFileError::DecodeFailed);

        // 1-bit pages use the RGBA path; a compressed huge declaration is still rejected.
        const QString bilevel = directory.filePath(QStringLiteral("bilevel.tif"));
        QVERIFY(writeDeclaredTiff(bilevel, 60000, 60000, 16, QByteArray(16, '\x01'), std::nullopt,
                                  1, 32773));
        rejected = GraphicsInputFileLoader::loadFrame(bilevel, GraphicsFrameContext::local());
        QCOMPARE(rejected.error, GraphicsSceneFileError::DecodeFailed);
        QVERIFY2(rejected.diagnostic.contains(QStringLiteral("stored data")),
                 qPrintable(rejected.diagnostic));

        // Codecs without a proven expansion bound (here CCITT G4) are rejected before allocation.
        const QString ccitt = directory.filePath(QStringLiteral("ccitt.tif"));
        QVERIFY(writeDeclaredTiff(ccitt, 60000, 60000, 16, QByteArray(16, '\x01'), std::nullopt, 1, 4));
        rejected = GraphicsInputFileLoader::loadFrame(ccitt, GraphicsFrameContext::local());
        QCOMPARE(rejected.error, GraphicsSceneFileError::DecodeFailed);
        QVERIFY2(rejected.diagnostic.contains(QStringLiteral("Unsupported TIFF compression 4")),
                 qPrintable(rejected.diagnostic));

        // A genuine 1-bit page decodes to RGBA bytes in place.
        const QString bits = directory.filePath(QStringLiteral("bits.tif"));
        QVERIFY(writeDeclaredTiff(bits, 16, 2, 4, QByteArray("\xff\x00\x00\xff", 4), std::nullopt, 1));
        const auto bitPage = GraphicsInputFileLoader::loadFrame(bits, GraphicsFrameContext::local());
        QVERIFY2(bitPage.succeeded(), qPrintable(bitPage.diagnostic));
        const GraphicsImageHandle rgba = imageHandle(bitPage.frame);
        QCOMPARE(imageFormat(rgba), GraphicsPixelFormat::RGBa8);
        const GraphicsImageReader reader(rgba);
        QCOMPARE(reader.width, 16);
        const auto pixelAt = [&reader](int x, int y) {
            const std::uint8_t* pixel = reader.data() + y * reader.stride + x * 4;
            return std::array<int, 4>{pixel[0], pixel[1], pixel[2], pixel[3]};
        };
        QCOMPARE(pixelAt(0, 0), (std::array<int, 4>{255, 255, 255, 255}));
        QCOMPARE(pixelAt(8, 0), (std::array<int, 4>{0, 0, 0, 255}));
        QCOMPARE(pixelAt(0, 1), (std::array<int, 4>{0, 0, 0, 255}));
        QCOMPARE(pixelAt(15, 1), (std::array<int, 4>{255, 255, 255, 255}));

        const QString exact = directory.filePath(QStringLiteral("exact.tif"));
        QVERIFY(writeDeclaredTiff(exact, 4, 2, 8, QByteArray(8, '\x01')));
        const auto loaded = GraphicsInputFileLoader::loadFrame(exact, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        QCOMPARE(loaded.frame.images().front().payload.width, 4);
    }

    void tiffPageCountIsBoundedByFileContent()
    {
        // More than the former fixed 1024-page cap loads when each page stores its own data.
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("pages.tif"));
        QVector<QByteArray> pages(1100, QByteArray(4, '\x02'));
        QVERIFY(writeScalarTiff(path, pages, QVector<quint16>(1100, 8), QVector<quint16>(1100, 1)));
        const auto loaded = GraphicsInputFileLoader::loadFrame(path, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        QCOMPARE(loaded.frame.images().size(), std::size_t(1100));
    }

    void plyHeaderClassification_data()
    {
        QTest::addColumn<QByteArray>("header");
        QTest::addColumn<bool>("pointCloud");
        QTest::newRow("mesh") << QByteArray("ply\nelement vertex 3\nelement face 1\nend_header\n") << false;
        QTest::newRow("range-grid") << QByteArray("ply\nelement range_grid 3\nend_header\n") << true;
        QTest::newRow("bare-range-grid") << QByteArray("ply\nelement range_grid\nend_header\n") << true;
        QTest::newRow("non-mesh") << QByteArray("ply\nobj_info is_mesh 0\nend_header\n") << true;
        QTest::newRow("similar-name") << QByteArray("ply\nelement range_grid_extra 3\nend_header\n") << false;
        QTest::newRow("payload-marker") << QByteArray("ply\nend_header\nobj_info is_mesh 0\n") << false;
        QTest::newRow("trimmed") << QByteArray("ply\r\n  obj_info is_mesh 0  \r\nend_header\r\n") << true;
    }

    void plyHeaderClassification()
    {
        QFETCH(QByteArray, header);
        QFETCH(bool, pointCloud);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("sample.ply"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(header), qint64(header.size()));
        file.close();
        QCOMPARE(VtkPolyDataGeometry::plyHeaderDeclaresPointCloud(path), pointCloud);
        QVERIFY(!VtkPolyDataGeometry::plyHeaderDeclaresPointCloud(
            directory.filePath(QStringLiteral("missing.ply"))));
    }

    void loadsPointOnlyObj();
    void floatTiffStackKeepsEveryResourceAndMeasurement();
    void scalarTiffTypesAndByteOrderAreExact();
    void rangeScalarFieldsSurviveFiles();
    void eachPartOfAFieldDescriptionIsRead();
    void pointFilesOfARangeHaveTheTypesOfItsFields();
    void geometryFilesKeepHeightWhenAliasIdentityIsLost();
    void gridOfPointsBecomesACompleteRange();
    void arraysOfOtherProgramsAreScalarFields();
    void vtpRefusesNamesThatAreNotXml();
    void integersThatDoubleRoundsSurviveFiles();
    void storedRangeIntegersKeepTheirType_data();
    void storedRangeIntegersKeepTheirType();
    void marksThatAreNotFiniteStayInvalidInFiles();
    void partsThatWereNotReceivedSurviveAFile();
    void integersThatAFileCannotHoldAreRefused();
    void imagesOfWideIntegersKeepTheirNumbers();
    void coordinatesThatDoubleRoundsAreRefused();
    void coverageOfAnEditedImageSurvivesAFile();
    void tiffMiniswhitePolarityIsNormalizedAtDecode();
    void pngNativeColorDepthSurvivesFileOpen_data();
    void pngNativeColorDepthSurvivesFileOpen();
    void pnmColorSaveOpensWithoutChangingDepthImport();
    void tiffAssociatedAlphaMatchesStraightColor_data();
    void tiffAssociatedAlphaMatchesStraightColor();
    void tiffColorReadoutUsesSourceCodes_data();
    void tiffColorReadoutUsesSourceCodes();
    void tiffUnspecifiedFourthSampleStaysUnknown_data();
    void tiffUnspecifiedFourthSampleStaysUnknown();
    void unsupportedOrBrokenPageRejectsTheEntireFile();
    void scalarWindowsUseFullSourceAndHoverOriginalValues();
    void nativeTiffAndFrameRoundTripsKeepFloatBits();
    void loadsTrianglePly();
    void restoresOnlyCompleteOrganizedGeometry_data();
    void restoresOnlyCompleteOrganizedGeometry();
    void preservesUnspecifiedRangeUnitsOnDisk();
    void vtsKeepsPhysicalXYWhenDepthIsMissing();
    void importsStructuredGridWithoutUnitMetadata();
    void importsVtiExtentOrigin_data();
    void importsVtiExtentOrigin();
    void importsVtiInPlaneDirection();
    void refusesTiltedVtiPlane();
    void savesOrthogonalAffineRangeAsVti_data();
    void savesOrthogonalAffineRangeAsVti();
    void savesSignedSpacingRangeAsVti_data();
    void savesSignedSpacingRangeAsVti();
    void rangeGeometryPreservesLengthUnit_data();
    void rangeGeometryPreservesLengthUnit();
    void affineRangeMeasurementIsTranslationInvariant();
    void structuredGridRejectsUndefinedIntegerSamplesAndModes();
    void largeImagesDoNotDependOnTheQtAllocationLimit_data();
    void largeImagesDoNotDependOnTheQtAllocationLimit();
    void throwingDecodeKeepsTheSceneAndRunsTheWaitingOpen();
    void projectsUnorganizedGeometryWithExplicitOptions();
    void roundTripsGraphicsFrame();
    void binaryDeviceEncodingMatchesFileAndOwnsDecodedStorage();
    void alignedRecordAtNonzeroOffsetAndTruncation();
    void managedRecordOwnershipAndAlias();
    void binaryImageViewsRetainOwnerAndRespectTypedAlignment();
    void binaryImagePayloadAnchorsAlignedSampleBorrow();
    void binaryImageBlobPaddingMustStayBelowPayloadAlignment();
    void binarySampleArraysBorrowOwnerWithoutAllocation();
    void binarySampleArraysRejectUnalignedBorrow();
    void binaryImageResolverRetainsExternalTypedStorage();
    void binarySampleResolverRetainsExternalTypedStorage();
    void binaryDeviceRejectsTruncationAndInvalidModes();
    void gfdPointCloudBeyondScalarLimitWritesAndRoundTrips();
    void gfdSurfaceArraysBeyondScalarLimitWrite();
    void gfdRangeRgbBeyondScalarLimitWrites();
    void gfdHasNoFixedArraySizeLimit_data();
    void gfdHasNoFixedArraySizeLimit();
    void gfdHasNoFixedItemCountLimit();
    void gfdHugeStoredCountsFailBeforeAllocation_data();
    void gfdHugeStoredCountsFailBeforeAllocation();
    void gfdLargeFramesKeepTheirValues_data();
    void gfdLargeFramesKeepTheirValues();
    void roundTripsGraphicsFrameCombinations_data();
    void roundTripsGraphicsFrameCombinations();
    void roundTripsNativeMono16Image();
    void keepsRangeWithoutDerivedGeometry();
    void multiSourceGfdRoundTripsOriginalIdentities();
    void gfdForeignVersionIsRefusedWithReason();
    void gfdCoordinateUnitsRoundTripThroughFileAndBorrowedBuffer();
    void gfdAffineRangeRoundTrip();
    void builderPointScalarFieldsRoundTripThroughGfd();
    void gfdInvalidCoordinateUnitByteIsRefused();
    void gfdVertexChannelsAreBoundedByTheVertexCount_data();
    void gfdVertexChannelsAreBoundedByTheVertexCount();
    void gfdStoresEveryFrameThatCanBePublished_data();
    void gfdStoresEveryFrameThatCanBePublished();
    void gfdGoldenSceneLoadsLiteralContent();
    void gfdExtendedGoldenSceneLoadsLiteralContent();
    void gfdCalibratedImageGoldenAndRoundTrip();
    void gfdNamesTheChannelsOfAFormatThatItsWriterDidNotKnow();
    void gfdKeepsCaptureInformation();
    void gfdCanonicalSourcesAndTypedAliasesRoundTrip();
    void gfdRasterCoverageRoundTrip();
    void sharedOriginalImageBytesRoundTrip_data();
    void sharedOriginalImageBytesRoundTrip();
    void shortImageKeepsOriginalBytesRoundTrip_data();
    void shortImageKeepsOriginalBytesRoundTrip();
    void gfdReportedAndStandardLayoutIdentitiesRoundTrip();
    void gfdDerivedSourceRelationsRoundTrip();
    void standardImageAliasesKeepCodesAndExistingDecode();
    void standardWideMonoAliasesKeepOriginalValues();
    void standardYcbcr422AliasesKeepOriginalValues();
    void standardYcbcr411GfdKeepsSharedChroma_data();
    void standardYcbcr411GfdKeepsSharedChroma();
    void standardYcbcr411OtherColorimetryStaysDistinct();
    void standardMono1pAliasKeepsOriginalCodes();
    void standardContinuousMono1pKeepsBinaryCodes_data();
    void standardContinuousMono1pKeepsBinaryCodes();
    void standardConfidence1pKeepsBinaryCodes_data();
    void standardConfidence1pKeepsBinaryCodes();
    void standardConfidence1KeepsBinaryCodes_data();
    void standardConfidence1KeepsBinaryCodes();
    void confidence1ScalarCodeClassification();
    void standardLowBitMonoDerivedViewKeepsOriginalCodes_data();
    void standardLowBitMonoDerivedViewKeepsOriginalCodes();
    void standardHighBitContinuousDerivedViewKeepsOriginalCodes_data();
    void standardHighBitContinuousDerivedViewKeepsOriginalCodes();
    void standardHighBitLinePaddedAliasesStayNative_data();
    void standardHighBitLinePaddedAliasesStayNative();
    void standardContinuousBayerDerivedViewKeepsCfaCodes_data();
    void standardContinuousBayerDerivedViewKeepsCfaCodes();
    void standardIntensityGfdOpenKeepsExplicitRole_data();
    void standardIntensityGfdOpenKeepsExplicitRole();
    void confidence32fRoleSelectionUsesStandaloneConfidence();
    void standardConfidence32fGfdKeepsOriginalValues_data();
    void standardConfidence32fGfdKeepsOriginalValues();
    void reportedDisparityErrorGfdKeepsRawCodes_data();
    void reportedDisparityErrorGfdKeepsRawCodes();
    void standardConfidenceDiagnosticGfdRoundTrip_data();
    void standardConfidenceDiagnosticGfdRoundTrip();
    void standardShortCoordinateCodesGfdKeepExplicitRole_data();
    void standardShortCoordinateCodesGfdKeepExplicitRole();
    void standardC32fDiagnosticGfdKeepsExplicitRole_data();
    void standardC32fDiagnosticGfdKeepsExplicitRole();
    void standardC32fAuthoredRangeKeepsItsOriginal();
    void standardC16DiagnosticGfdKeepsExplicitRole_data();
    void standardC16DiagnosticGfdKeepsExplicitRole();
    void standardLowBitContinuousOriginalRoundTrip_data();
    void standardLowBitContinuousOriginalRoundTrip();
    void viewerFileServiceShowsContinuousOriginalWithUnreportedOrder_data();
    void viewerFileServiceShowsContinuousOriginalWithUnreportedOrder();
    void standardSignedMonoDerivedViewKeepsOriginalCodes();
    void standardRgb8a32AliasKeepsThreeOriginalCodes();
    void standardBgr8a32DerivedViewKeepsThreeOriginalCodes();
    void standardRgb10p32GfdKeepsOriginalCodes_data();
    void standardRgb10p32GfdKeepsOriginalCodes();
    void standardBgr8a32NativeAliasKeepsPadding_data();
    void standardBgr8a32NativeAliasKeepsPadding();
    void dartESemiplanarGfdProjectsOriginalColorCodes();
    void standardYcbcrSemiplanarVariantsKeepOriginalCodes_data();
    void standardYcbcrSemiplanarVariantsKeepOriginalCodes();
    void standardCartesianAbcGfdKeepsCalibratedCoordinates_data();
    void standardCartesianAbcGfdKeepsCalibratedCoordinates();
    void standardYcbcrGfdDerivesDistinctRgbPresentation_data();
    void standardYcbcrGfdDerivesDistinctRgbPresentation();
    void standardRgbPlanarDerivedViewKeepsOriginalParts_data();
    void standardRgbPlanarDerivedViewKeepsOriginalParts();
    void standardColorProjectionKeepsApplicableCoverage_data();
    void standardColorProjectionKeepsApplicableCoverage();
    void viewerFileServiceProjectsOnlySingleRawPlanarSource();
    void standardEncodedJpegAliasRetainsPixelsAndSource();
    void gfdRefusesDamagedCaptureInformation();
    void projectedRangeKeepsItsCapture();
    void gfdMultiSourceRoundTripPreservesRootsDescriptorsAliasingAndMetadata();
    void rejectsPg3dExtension();
    void exportsSupportedDerivedFormats();
    void rangeExportsKeepNanometresFarFromTheOrigin();
    void meshSavedAsPointsKeepsItsUnit();
    void meshPointExportKeepsSeparateHeightMeasurements();
    void plyAndVtpExportSameDisplayGeometry();
    void typedPointColorsRoundTrip();
    void vtpNamedTypedColorWinsOverByteVector();
    void unsupportedTypedPointColorsRecommendGfd();
    void rangeSurfaceExportsKeepAuxiliaryMeasurements_data();
    void rangeSurfaceExportsKeepAuxiliaryMeasurements();
    void plyRangeExportRetainsPointFallback_data();
    void plyRangeExportRetainsPointFallback();
    void vtpRangeExportFallsBackToPoints_data();
    void vtpRangeExportFallsBackToPoints();
    void geometryExportsRejectRangeWithoutFinitePoints();
    void rejectsUnsupportedFile();
    void downsampledRangeCsvKeepsUniformGrid();
    void rejectsTruncatedGraphicsFrame();
    void bayerFullFrameFastPathMatchesReferencePixels();
    void packedMonoFullFrameConversionMatchesReferencePixels();
    void managedContextLoadsAllSupportedFormatsAndReleasesAccounting();
    void normalImageDecodeAllocatesOnceInDestinationContext();
    void admissionFailuresPropagateTypedErrorsWithoutUnmanagedFallback();
    void vtpArraysGetNamesOfTheirOwn();
    void optionalChannelsDistinguishAbsenceFromAdmissionFailure();
    void derivedBuildersReserveDirectlyInManagedContextWithoutCopies();
    void derivedBuildersRefuseBudgetDisconnectAndAllocationWithoutFallback();
    void damagedDepthPngIsRejected();
    void damagedPlyHeadersAndBodiesAreRejected();
    void validPlyKeepsPrecisionPropertiesPolygonsAndUnits();
    void validPlyBinaryEndiannessAndTypes();
    void damagedPolydataTopologyIsRejected();
    void damagedVtkXmlInputsAreRejected();
    void validVtkXmlWriterModesLoad();
    void damagedBmpAndJpegHeadersAreRejected();
    void damagedTiffCompressedExpansionIsRejected();
    void damagedGfdTrailingDataAndCalibrationAreRejected();
    void headerImageDimensionContradictionIsRejected();
    void nanAndInfPlyVerticesAreKept();
    void rangeCalibrationModesRoundTrip();
    void gfdDeviceReadAllowsTrailingData();
    void depthPngAllowsTrailingDataAndRejectsOtherFormats();
    void plyAcceptsVertexIndexEmptyFacesShortFacesAndFirstColorSet();
    void validVtkXmlMultiplePiecesLoad();
    void bmpStatedPayloadToleranceIsApplied();
    void everyCompressedVtkBlockNeedsAPossibleRatio_data();
    void everyCompressedVtkBlockNeedsAPossibleRatio();

};

// GE-36: every retained sample must sit on the uniform offset/scale grid.
void GraphicsSceneFileLoaderTests::downsampledRangeCsvKeepsUniformGrid()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("range.csv"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
    QByteArray csv = "Part\nFrame\n7\nY\\X,0,1,2,3,4,5\n";
    for (int y = 0; y < 6; ++y)
    {
        csv += QByteArray::number(y);
        for (int x = 0; x < 6; ++x)
        {
            csv += ',' + QByteArray::number(y * 10 + x);
        }
        csv += '\n';
    }
    csv += "End\n";
    QVERIFY(file.write(csv) == csv.size());
    file.close();

    GraphicsFrameAssembler builder(GraphicsFrameContext::local());
    const auto frame = GraphicsThirdPartyRangeCsvAdapter::load(path, builder, 16U);
    QVERIFY(frame.hasValue());
    const auto& [range, heights] = frame.value();
    QCOMPARE(range.xScale, 2.0);
    QCOMPARE(range.yScale, 2.0);
    for (int row = 0; row < range.height; ++row)
    {
        for (int column = 0; column < range.width; ++column)
        {
            const double x = range.xOffset + range.xScale * column;
            const double y = range.yOffset + range.yScale * row;
            const std::size_t index = static_cast<std::size_t>(row * range.width + column);
            const double height = std::visit([index](const auto& samples) {
                return static_cast<double>(samples[index]);
            }, heights);
            QCOMPARE(height, y * 10.0 + x);
        }
    }
}

// GE-45: a truncated file fails cleanly instead of allocating from its counts.
void GraphicsSceneFileLoaderTests::rejectsTruncatedGraphicsFrame()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    GraphicsFrameAssembler builder;
    makeRange().addTo(builder, "range", "Range");
    makePointCloud().addTo(builder, "cloud", "Cloud");
    const GraphicsFrame frame = std::move(builder).publish().value();
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(
        frame, directory.filePath(QStringLiteral("frame.gfd")));
    QVERIFY(saved.success);

    QFile file(saved.filePath);
    const qint64 fullSize = file.size();
    QVERIFY(fullSize > 16);
    for (const qint64 size : {fullSize - 1, fullSize / 2, qint64(16)})
    {
        QVERIFY(file.resize(size));
        const GraphicsFrameFileLoadResult loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
        QVERIFY2(!loaded.succeeded(), qPrintable(QStringLiteral("size %1").arg(size)));
    }
}

void GraphicsSceneFileLoaderTests::loadsPointOnlyObj()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("points.obj"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
    QVERIFY(file.write("v 1 2 3\nv 4 5 6\n") > 0);
    file.close();

    const GraphicsFrameFileLoadResult result = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
    QVERIFY(result.succeeded());
    QCOMPARE(result.kind, GraphicsSceneFileKind::PointCloud);
    QVERIFY(result.frame.hasPointCloud());
    QCOMPARE(cloudSamples(result.frame).xyz.size(), std::size_t(6));
}

void GraphicsSceneFileLoaderTests::loadsTrianglePly()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("triangle.ply"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
    const QByteArray ply =
        "ply\nformat ascii 1.0\nelement vertex 3\n"
        "property float x\nproperty float y\nproperty float z\n"
        "element face 1\nproperty list uchar int vertex_indices\nend_header\n"
        "0 0 0\n1 0 0\n0 1 0\n3 0 1 2\n";
    QVERIFY(file.write(ply) == ply.size());
    file.close();

    const GraphicsFrameFileLoadResult result = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
    QVERIFY(result.succeeded());
    QCOMPARE(result.kind, GraphicsSceneFileKind::SurfaceMesh);
    QVERIFY(result.frame.hasSurfaceMesh());
    QCOMPARE(surfaceSamples(result.frame).triangles.size(), std::size_t(3));
}

void GraphicsSceneFileLoaderTests::restoresOnlyCompleteOrganizedGeometry_data()
{
    QTest::addColumn<QString>("suffix");
    QTest::addColumn<QByteArray>("content");
    QTest::addColumn<bool>("organized");
    const QByteArray xyz("# Coordinates\n3 5 13\n1 3 10\n1 5 12\n3 3 11\n");
    QTest::newRow("unordered XYZ grid") << QStringLiteral("xyz") << xyz << true;
    QTest::newRow("conflicting Z") << QStringLiteral("xyz") << xyz + "1 3 14\n" << false;
    QTest::newRow("missing grid point") << QStringLiteral("xyz")
        << QByteArray("1 3 10\n1 5 12\n3 3 11\n1 3 10\n") << false;
    QTest::newRow("irregular pitch") << QStringLiteral("xyz") << xyz + "6 3 14\n6 5 15\n" << false;

    const QByteArray firstTriangle("facet normal 0 0 0\nouter loop\n"
        "vertex 1 3 10\nvertex 3 3 11\nvertex 1 5 12\nendloop\nendfacet\n");
    const QByteArray secondTriangle("facet normal 0 0 0\nouter loop\n"
        "vertex 3 3 11\nvertex 3 5 13\nvertex 1 5 12\nendloop\nendfacet\n");
    QTest::newRow("STL grid") << QStringLiteral("stl")
        << "solid sample\n" + firstTriangle + secondTriangle + "endsolid sample\n" << true;
    QTest::newRow("incomplete mesh") << QStringLiteral("stl")
        << "solid sample\n" + firstTriangle + "endsolid sample\n" << false;
    QTest::newRow("OBJ grid") << QStringLiteral("obj") << QByteArray(
        "v 1 3 10\nv 3 3 11\nv 1 5 12\nv 3 5 13\nf 1 2 3\nf 2 4 3\n") << true;
}

void GraphicsSceneFileLoaderTests::restoresOnlyCompleteOrganizedGeometry()
{
    QFETCH(QString, suffix);
    QFETCH(QByteArray, content);
    QFETCH(bool, organized);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("geometry.") + suffix);
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(content), content.size());
    file.close();

    const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.frame.hasRangeFrame(), organized);
    QCOMPARE(loaded.frame.hasSurfaceMesh(), suffix != QStringLiteral("xyz"));
    QCOMPARE(loaded.frame.hasPointCloud(), suffix == QStringLiteral("xyz"));
    QCOMPARE(GraphicsFrameAccess::fileOrigin(loaded.frame).component,
             suffix == QStringLiteral("xyz") ? GraphicsFrameComponent::PointCloud : GraphicsFrameComponent::Surface);
    const auto& original = loaded.frame.hasSurfaceMesh() ? loaded.frame.surfaces().front().descriptor
                                                       : loaded.frame.pointClouds().front().descriptor;
    if (!organized) {
        QVERIFY(original.sourceGridResourceId.empty());
        return;
    }

    const auto& range = *loaded.frame.firstRange();
    QCOMPARE(original.sourceGridResourceId, range.descriptor.id);
    QVERIFY(!range.descriptor.groupId.empty());
    QCOMPARE(range.descriptor.groupId, original.groupId);
    QCOMPARE(range.payload.lengthUnit, GraphicsLengthUnit::Unspecified);
    QCOMPARE(range.payload.width, 2);
    QCOMPARE(range.payload.height, 2);
    QCOMPARE(range.payload.xScale, 2.0);
    QCOMPARE(range.payload.yScale, 2.0);
    QCOMPARE(range.payload.xOffset, 1.0);
    QCOMPARE(range.payload.yOffset, 3.0);
    QCOMPARE(rangeSamples(loaded.frame).zValues, (std::vector<float>{10, 11, 12, 13}));
}

void GraphicsSceneFileLoaderTests::preservesUnspecifiedRangeUnitsOnDisk()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    auto range = makeRange();
    range.lengthUnit = GraphicsLengthUnit::Unspecified;
    GraphicsFrameAssembler builder;
    range.addTo(builder, "range");
    const GraphicsFrame frame = std::move(builder).publish().value();
    for (const auto& saved : {GraphicsSceneFileIO::saveVti(frame, directory.filePath("grid.vti")),
                              GraphicsSceneFileIO::saveVts(frame, directory.filePath("grid.vts")),
                              GraphicsSceneFileIO::saveGraphicsFrame(frame, directory.filePath("grid.gfd"))})
    {
        QVERIFY2(saved.success, qPrintable(saved.error));
        const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        QVERIFY(loaded.frame.hasRangeFrame());
        QCOMPARE(loaded.frame.firstRange()->payload.lengthUnit, GraphicsLengthUnit::Unspecified);
        QCOMPARE(rangeSamples(loaded.frame).zValues, rangeSamples(frame).zValues);
    }
}

void GraphicsSceneFileLoaderTests::vtsKeepsPhysicalXYWhenDepthIsMissing()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    // A calibrated camera grid has a missing depth return at an otherwise
    // located sample. Its independent light and confidence values are valid.
    RangeSamples range;
    range.width = 3;
    range.height = 2;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    range.lengthUnit = GraphicsLengthUnit::Micrometer;
    range.z.scale = 250.0;
    range.z.offset = 500.0;
    range.xValues = {0, 3000, 6000, 0, 3000, 6000};
    range.yValues = {0, 4000, 4000, 1000, 5000, 5000};
    range.zValues = {2, std::numeric_limits<float>::quiet_NaN(), 4, 5, 6, 7};
    range.validMask = {1, 0, 1, 1, 1, 1};
    range.intensityValues = {10, 20, 30, 40, 50, 60};
    range.confidenceValues = {1, 0.5F, 0.25F, 1, 0.5F, 0.25F};
    range.intensityValidMask = {1, 1, 1, 1, 0, 1};
    range.confidenceValidMask = {1, 1, 1, 0, 1, 1};
    GraphicsFrameAssembler builder;
    range.addTo(builder, "range", "Range");
    auto frame = std::move(builder).publish();
    QVERIFY(frame);

    const auto saved = GraphicsSceneFileIO::saveVts(frame.value(), directory.filePath("explicit.vts"));
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QVERIFY(loaded.frame.hasRangeFrame());
    const auto restored = rangeSamples(loaded.frame);
    QCOMPARE(restored.xyCoordinateMode, RangeFrameXYCoordinateMode::ExplicitXY);
    QCOMPARE(restored.lengthUnit, GraphicsLengthUnit::Micrometer);
    QCOMPARE(restored.z.scale, 250.0);
    QCOMPARE(restored.z.offset, 500.0);
    QCOMPARE(restored.validMask, range.validMask);
    QCOMPARE(restored.intensityValidMask, range.intensityValidMask);
    QCOMPARE(restored.confidenceValidMask, range.confidenceValidMask);
    QVERIFY(std::isnan(restored.zValues[1]));
    const auto reader = openedRange(loaded.frame);
    QVERIFY(!reader.value(RangeFrameChannel::Range, 1, 0, GraphicsLengthUnit::Millimeter));
    QVERIFY(reader.value(RangeFrameChannel::Intensity, 1, 0, GraphicsLengthUnit::Millimeter));
    QVERIFY(reader.value(RangeFrameChannel::Confidence, 1, 0, GraphicsLengthUnit::Millimeter));
    QCOMPARE(restored.intensityValues, range.intensityValues);
    QCOMPARE(restored.confidenceValues, range.confidenceValues);

    // The distance oracle is independent of the writer: the first row has
    // a 3-4-5 mm step followed by a 3 mm step, even at the missing depth.
    QCOMPARE(xyOf(reader, 1U, GraphicsLengthUnit::Millimeter), (std::array<double, 2>{3.0, 4.0}));
    for (std::size_t sample = 0; sample < range.xValues.size(); ++sample)
        QCOMPARE(xyOf(reader, sample, GraphicsLengthUnit::Micrometer),
                 (std::array<double, 2>{range.xValues[sample], range.yValues[sample]}));
    const GraphicsRangeHandle rangeHandle = publishedRange(range);
    const GraphicsRangeHandle restoredHandle(loaded.frame, *loaded.frame.firstRange());
    for (const auto* source : {&rangeHandle, &restoredHandle})
    {
        for (const auto field : {RangeFrameChannel::Range, RangeFrameChannel::Intensity,
                                 RangeFrameChannel::Confidence})
        {
            auto profile = GraphicsCpu::profileRangeLine(
                GraphicsRangeReader(*source), field, GraphicsLengthUnit::Millimeter, {0, 0, 2, 0});
            QVERIFY(profile);
            QVERIFY(profile->distanceUnit == GraphicsLengthUnit::Millimeter);
            QCOMPARE(profile->distance, (std::vector<double>{0, 5, 8}));
            if (field == RangeFrameChannel::Range)
            {
                QCOMPARE(profile->values[0], 1.0);
                QVERIFY(std::isnan(profile->values[1]));
                QCOMPARE(profile->values[2], 1.5);
            }
            else if (field == RangeFrameChannel::Intensity)
                QCOMPARE(profile->values, (std::vector<double>{10, 20, 30}));
            else
                QCOMPARE(profile->values, (std::vector<double>{1, 0.5, 0.25}));
        }
    }
}

void GraphicsSceneFileLoaderTests::importsStructuredGridWithoutUnitMetadata()
{
    QTemporaryDir directory;
    const auto path = directory.filePath("grid.vti");
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    const QByteArray content = R"(<VTKFile type="ImageData" version="1.0" byte_order="LittleEndian">
<ImageData WholeExtent="0 1 0 1 0 0" Origin="0 0 0" Spacing="2 2 1">
<Piece Extent="0 1 0 1 0 0"><PointData>
<DataArray type="Float32" Name="Z" format="ascii">10 11 12 13</DataArray>
</PointData></Piece></ImageData></VTKFile>)";
    QCOMPARE(file.write(content), content.size());
    file.close();
    const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QVERIFY(loaded.frame.hasRangeFrame());
    const auto range = rangeSamples(loaded.frame);
    QCOMPARE(range.lengthUnit, GraphicsLengthUnit::Unspecified);
    QVERIFY(range.rangeField.unitSymbol.empty());
    QCOMPARE(openedRange(loaded.frame).value(RangeFrameChannel::Range, 0, 0, GraphicsLengthUnit::Millimeter),
             std::optional(10.0));
}

void GraphicsSceneFileLoaderTests::importsVtiExtentOrigin_data()
{
    QTest::addColumn<int>("xStart");
    QTest::addColumn<int>("yStart");
    QTest::addColumn<int>("zStart");
    QTest::newRow("zero-extent") << 0 << 0 << 0;
    QTest::newRow("cropped-plane") << 4 << -3 << 7;
}

void GraphicsSceneFileLoaderTests::importsVtiExtentOrigin()
{
    QFETCH(int, xStart);
    QFETCH(int, yStart);
    QFETCH(int, zStart);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("subset.vti"));
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetExtent(xStart, xStart + 2, yStart, yStart + 1, zStart, zStart);
    image->SetOrigin(12.5, -7.25, 0.0);
    image->SetSpacing(0.25, 1.5, 1.0);
    constexpr std::array<float, 6> samples{10, 11, 12, 13, 14, 15};
    auto height = vtkSmartPointer<vtkFloatArray>::New();
    height->SetName("Z");
    for (float sample : samples) height->InsertNextValue(sample);
    image->GetPointData()->AddArray(height);
    auto writer = vtkSmartPointer<vtkXMLImageDataWriter>::New();
    writer->SetFileName(QFile::encodeName(path).constData());
    writer->SetInputData(image);
    writer->SetDataModeToAscii();
    QCOMPARE(writer->Write(), 1);

    // Confirm the independent, ordinary VTK file retains its nonzero extent
    // and use the actual VTK world-space points as the coordinate oracle.
    auto reader = vtkSmartPointer<vtkXMLImageDataReader>::New();
    reader->SetFileName(QFile::encodeName(path).constData());
    reader->Update();
    const auto* extent = reader->GetOutput()->GetExtent();
    QCOMPARE(extent[0], xStart);
    QCOMPARE(extent[1], xStart + 2);
    QCOMPARE(extent[2], yStart);
    QCOMPARE(extent[3], yStart + 1);
    QCOMPARE(extent[4], zStart);
    QCOMPARE(extent[5], zStart);
    double first[3]{}, last[3]{};
    reader->GetOutput()->GetPoint(0, first);
    reader->GetOutput()->GetPoint(5, last);
    QCOMPARE(first[0], 12.5 + 0.25 * xStart);
    QCOMPARE(first[1], -7.25 + 1.5 * yStart);
    QCOMPARE(last[0], first[0] + 0.5);
    QCOMPARE(last[1], first[1] + 1.5);

    auto context = GraphicsFrameContext::local();
    const auto opened = configuredGraphicsViewerFileService()->load(path, context);
    QVERIFY2(opened.succeeded(), qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(), std::size_t(1));
    auto root = opened.sources.front().root;
    QVERIFY(root && root->hasRangeFrame());
    const auto range = rangeSamples(*root);
    QCOMPARE(range.width, 3);
    QCOMPARE(range.height, 2);
    QCOMPARE(range.lengthUnit, GraphicsLengthUnit::Unspecified);
    QCOMPARE(range.xyCoordinateMode, RangeFrameXYCoordinateMode::UniformPhysical);
    QCOMPARE(range.xScale, 0.25);
    QCOMPARE(range.yScale, 1.5);
    QCOMPARE(range.xOffset, first[0]);
    QCOMPARE(range.yOffset, first[1]);
    QCOMPARE(xyOf(openedRange(*root), 5U, GraphicsLengthUnit::Unspecified), (std::array<double, 2>{last[0], last[1]}));
    QCOMPARE(range.zValues.size(), samples.size());
    QVERIFY(std::equal(samples.begin(), samples.end(), range.zValues.data()));
}

void GraphicsSceneFileLoaderTests::importsVtiInPlaneDirection()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("rotated.vti"));

    // Ordinary oriented VTK ImageData: a 90-degree in-plane rotation of a
    // cropped single grid plane, without proprietary GE calibration fields.
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetExtent(4, 6, -3, -2, 7, 7);
    image->SetOrigin(12.5, -7.25, 0.0);
    image->SetSpacing(0.25, 1.5, 1.0);
    image->SetDirectionMatrix(0.0, -1.0, 0.0,
                              1.0,  0.0, 0.0,
                              0.0,  0.0, 1.0);
    constexpr std::array<float, 6> samples{10, 11, 12, 13, 14, 15};
    auto height = vtkSmartPointer<vtkFloatArray>::New();
    height->SetName("Z");
    auto intensity = vtkSmartPointer<vtkFloatArray>::New();
    intensity->SetName("Intensity");
    for (float value : samples)
    {
        height->InsertNextValue(value);
        intensity->InsertNextValue(value * 2.0F);
    }
    image->GetPointData()->AddArray(height);
    image->GetPointData()->AddArray(intensity);
    auto writer = vtkSmartPointer<vtkXMLImageDataWriter>::New();
    writer->SetFileName(QFile::encodeName(path).constData());
    writer->SetInputData(image);
    writer->SetDataModeToAscii();
    QCOMPARE(writer->Write(), 1);

    auto reader = vtkSmartPointer<vtkXMLImageDataReader>::New();
    reader->SetFileName(QFile::encodeName(path).constData());
    reader->Update();
    const auto* extent = reader->GetOutput()->GetExtent();
    QCOMPARE(extent[0], 4);
    QCOMPARE(extent[2], -3);
    QCOMPARE(extent[4], 7);
    QCOMPARE(reader->GetOutput()->GetNumberOfPoints(), vtkIdType(samples.size()));
    // With column direction +Y and row direction -X, the first and last
    // world coordinates are exactly representable in GE's existing XY type.
    double first[3]{}, last[3]{};
    reader->GetOutput()->GetPoint(0, first);
    reader->GetOutput()->GetPoint(5, last);
    QCOMPARE(first[0], 17.0);
    QCOMPARE(first[1], -6.25);
    QCOMPARE(last[0], 15.5);
    QCOMPARE(last[1], -5.75);

    auto context = GraphicsFrameContext::local();
    const auto opened = configuredGraphicsViewerFileService()->load(path, context);
    QVERIFY2(opened.succeeded(), qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(), std::size_t{1});
    const auto root = opened.sources.front().root;
    QVERIFY(root && root->hasRangeFrame());
    const auto range = rangeSamples(*root);
    QCOMPARE(range.width, 3);
    QCOMPARE(range.height, 2);
    QCOMPARE(range.lengthUnit, GraphicsLengthUnit::Unspecified);
    QCOMPARE(range.xyCoordinateMode, RangeFrameXYCoordinateMode::AffinePhysical);
    QVERIFY(range.hasAffinePhysicalXY() && range.xValues.empty() && range.yValues.empty());
    QCOMPARE(range.xScale, 0.0);
    QCOMPARE(range.yScale, 0.0);
    QCOMPARE(range.xRowStep, -1.5);
    QCOMPARE(range.yColumnStep, 0.25);
    QCOMPARE(range.zValues.size(), samples.size());
    QCOMPARE(range.intensityValues.size(), samples.size());
    const auto rangeReader = openedRange(*root);
    for (std::size_t sample = 0; sample < samples.size(); ++sample)
    {
        QCOMPARE(range.zValues[sample], samples[sample]);
        QCOMPARE(range.intensityValues[sample], samples[sample] * 2.0F);
        const int column = int(sample % 3U), row = int(sample / 3U);
        QVERIFY(rangeReader.value(RangeFrameChannel::Range, column, row, GraphicsLengthUnit::Unspecified));
        QVERIFY(rangeReader.value(RangeFrameChannel::Intensity, column, row, GraphicsLengthUnit::Unspecified));
    }
    for (vtkIdType sample = 0; sample < vtkIdType(samples.size()); ++sample)
    {
        double coordinates[3]{};
        reader->GetOutput()->GetPoint(sample, coordinates);
        const auto xy = xyOf(rangeReader, std::size_t(sample), GraphicsLengthUnit::Unspecified);
        QCOMPARE(xy[0], coordinates[0]);
        QCOMPARE(xy[1], coordinates[1]);
    }
    const GraphicsRangeHandle rangeHandle(*root, *root->firstRange());
    const auto transform = GraphicsScreenProjection::sourceGridTransform(rangeHandle);
    QCOMPARE(transform.rotationDegrees, -90.0);
    QVERIFY(transform.reflected);
    const auto profile = GraphicsCpu::profileRangeLine(GraphicsRangeReader(rangeHandle), RangeFrameChannel::Intensity,
        GraphicsLengthUnit::Unspecified, {0, 1, 2, 1});
    QVERIFY(profile && profile->endpoints);
    QCOMPARE(profile->distanceUnit, std::optional(GraphicsLengthUnit::Unspecified));
    QCOMPARE(profile->distance, (std::vector<double>{0.0, 0.25, 0.5}));
    QCOMPARE(profile->values, (std::vector<double>{26.0, 28.0, 30.0}));
    QCOMPARE(profile->endpoints->x1, 15.5);
    QCOMPARE(profile->endpoints->y1, -6.25);
    QCOMPARE(profile->endpoints->x2, 15.5);
    QCOMPARE(profile->endpoints->y2, -5.75);
    const auto projection = GraphicsCpu::projectRectangle(GraphicsRangeReader(rangeHandle), RangeFrameChannel::Intensity,
        GraphicsLengthUnit::Unspecified, {1, 0.5, 3, 2, 0});
    QVERIFY(projection && projection->coordinateUnit == GraphicsLengthUnit::Unspecified);
    QCOMPARE(projection->horizontal.bins.size(), std::size_t(3));
    QCOMPARE(projection->vertical.bins.size(), std::size_t(2));
    QCOMPARE(projection->horizontal.bins[0].position, 0.125);
    QCOMPARE(projection->horizontal.bins[2].position, 0.625);
    QCOMPARE(projection->vertical.bins[0].position, 0.75);
    QCOMPARE(projection->vertical.bins[1].position, 2.25);

    const auto vts = GraphicsSceneFileIO::saveVts(*root, directory.filePath("affine.vts"));
    QVERIFY2(vts.success, qPrintable(vts.error));
    const auto reopened = GraphicsSceneFileLoader::load(vts.filePath, context);
    QVERIFY2(reopened.succeeded(), qPrintable(reopened.diagnostic));
    const auto roundtrip = rangeSamples(reopened.frame);
    QCOMPARE(roundtrip.xyCoordinateMode, RangeFrameXYCoordinateMode::AffinePhysical);
    QCOMPARE(roundtrip.lengthUnit, GraphicsLengthUnit::Unspecified);
    QVERIFY(roundtrip.xValues.empty() && roundtrip.yValues.empty());
    const auto roundtripReader = openedRange(reopened.frame);
    for (std::size_t sample = 0; sample < samples.size(); ++sample)
    {
        QCOMPARE(xyOf(roundtripReader, sample, GraphicsLengthUnit::Unspecified),
                 xyOf(rangeReader, sample, GraphicsLengthUnit::Unspecified));
        QCOMPARE(roundtrip.zValues[sample], range.zValues[sample]);
        QCOMPARE(roundtrip.intensityValues[sample], range.intensityValues[sample]);
    }

    // Explicit authored calibration remains authoritative over VTI direction.
    auto mode = vtkSmartPointer<vtkStringArray>::New();
    mode->SetName("PlaygroundCoordinateMode");
    mode->InsertNextValue("1");
    image->GetFieldData()->AddArray(mode);
    const auto calibration = [&](const char* name, double value) {
        auto data = vtkSmartPointer<vtkDoubleArray>::New();
        data->SetName(name);
        data->InsertNextValue(value);
        image->GetFieldData()->AddArray(data);
    };
    calibration("PlaygroundXScale", 2.0);
    calibration("PlaygroundYScale", 3.0);
    calibration("PlaygroundXOffset", 10.0);
    calibration("PlaygroundYOffset", 20.0);
    const auto overridePath = directory.filePath("authored.vti");
    writer->SetFileName(QFile::encodeName(overridePath).constData());
    QCOMPARE(writer->Write(), 1);
    const auto authored = GraphicsSceneFileLoader::load(overridePath, context);
    QVERIFY2(authored.succeeded(), qPrintable(authored.diagnostic));
    const auto legacy = rangeSamples(authored.frame);
    QCOMPARE(legacy.xyCoordinateMode, RangeFrameXYCoordinateMode::UniformPhysical);
    const auto lastAuthored = xyOf(openedRange(authored.frame), 5U, GraphicsLengthUnit::Unspecified);
    QCOMPARE(lastAuthored[0], 14.0);
    QCOMPARE(lastAuthored[1], 23.0);
}

void GraphicsSceneFileLoaderTests::refusesTiltedVtiPlane()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("tilted.vti"));
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetExtent(0, 2, 0, 1, 0, 0);
    image->SetOrigin(1.0, 2.0, 3.0);
    image->SetSpacing(0.5, 0.25, 1.0);
    // A 45-degree tilt about X: the row direction has a nonzero Z part.
    const double c = std::sqrt(0.5);
    image->SetDirectionMatrix(1.0, 0.0, 0.0,
                              0.0, c, -c,
                              0.0, c, c);
    auto height = vtkSmartPointer<vtkFloatArray>::New();
    height->SetName("Z");
    for (int sample = 0; sample < 6; ++sample) height->InsertNextValue(float(sample));
    image->GetPointData()->AddArray(height);
    auto writer = vtkSmartPointer<vtkXMLImageDataWriter>::New();
    writer->SetFileName(QFile::encodeName(path).constData());
    writer->SetInputData(image);
    writer->SetDataModeToAscii();
    QCOMPARE(writer->Write(), 1);

    const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
    QVERIFY(!loaded.succeeded());
    QVERIFY(!loaded.frame.hasRangeFrame());
    QVERIFY2(loaded.diagnostic.contains(QStringLiteral("tilted")), qPrintable(loaded.diagnostic));
    QVERIFY2(loaded.diagnostic.contains(QStringLiteral("GFD")), qPrintable(loaded.diagnostic));
}

void GraphicsSceneFileLoaderTests::savesOrthogonalAffineRangeAsVti_data()
{
    QTest::addColumn<bool>("quarterTurn");
    QTest::addColumn<int>("lengthUnit");
    QTest::newRow("right-angle-unitless") << true << int(GraphicsLengthUnit::Unspecified);
    QTest::newRow("three-four-five-micrometres") << false << int(GraphicsLengthUnit::Micrometer);
}

void GraphicsSceneFileLoaderTests::savesOrthogonalAffineRangeAsVti()
{
    QFETCH(bool, quarterTurn);
    QFETCH(int, lengthUnit);
    const auto unit = static_cast<GraphicsLengthUnit>(lengthUnit);
    RangeSamples range;
    range.width = 3; range.height = 2;
    range.lengthUnit = unit;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::AffinePhysical;
    if (quarterTurn)
    {
        range.xOffset = 17.0; range.yOffset = -6.25;
        range.xScale = 0.0; range.yScale = 0.0;
        range.xRowStep = -1.5; range.yColumnStep = 0.25;
    }
    else
    {
        // Orthogonal direction (3/5,4/5), (-4/5,3/5),
        // with independent 250 and 1500 micrometre pitches.
        range.xOffset = 1250.0; range.yOffset = -750.0;
        range.xScale = 150.0; range.yScale = 900.0;
        range.xRowStep = -1200.0; range.yColumnStep = 200.0;
    }
    range.z.scale = 0.5; range.z.offset = 2.0;
    range.zValues = {10,11,12,13,14,15};
    range.intensityValues = {20,22,24,26,28,30};
    range.validMask = {1,0,1,1,1,1};
    range.intensityValidMask = {1,1,1,0,1,1};
    GraphicsFrameAssembler builder;
    range.addTo(builder, "affine");
    const auto published = std::move(builder).publish();
    QVERIFY(published);

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto checkFile = [&](const GraphicsFileSaveResult& saved) {
        QVERIFY2(saved.success, qPrintable(saved.error));
        auto vtkReader = vtkSmartPointer<vtkXMLImageDataReader>::New();
        vtkReader->SetFileName(QFile::encodeName(saved.filePath).constData());
        vtkReader->Update();
        auto* image = vtkReader->GetOutput();
        QCOMPARE(image->GetNumberOfPoints(), vtkIdType(6));
        int dimensions[3]{};
        vtkReader->GetOutput()->GetDimensions(dimensions);
        QCOMPARE(dimensions[0], 3);
        QCOMPARE(dimensions[1], 2);
        QCOMPARE(dimensions[2], 1);
        // Independent VTK world oracle in GE's existing export coordinate unit:
        // bare coordinates for unitless input, millimetres for known lengths.
        const std::array<double, 2> origin = quarterTurn
            ? std::array<double, 2>{17.0, -6.25} : std::array<double, 2>{1.25, -0.75};
        const std::array<double, 2> column = quarterTurn
            ? std::array<double, 2>{0.0, 0.25} : std::array<double, 2>{0.15,0.2};
        const std::array<double, 2> row = quarterTurn
            ? std::array<double, 2>{-1.5, 0.0} : std::array<double, 2>{-1.2,0.9};
        double spacing[3]{};
        vtkReader->GetOutput()->GetSpacing(spacing);
        QVERIFY(std::abs(spacing[0] - 0.25) < 1.e-12);
        QVERIFY(std::abs(spacing[1] - 1.5) < 1.e-12);
        auto* raw = vtkReader->GetOutput()->GetPointData()->GetArray("Range");
        auto* z = vtkReader->GetOutput()->GetPointData()->GetArray("Z");
        auto* intensity = vtkReader->GetOutput()->GetPointData()->GetArray("Intensity");
        QVERIFY(raw && z && intensity);
        QVERIFY(z->IsA("vtkDoubleArray"));
        for (std::size_t sample = 0; sample < 6U; ++sample)
        {
            double point[3]{};
            vtkReader->GetOutput()->GetPoint(vtkIdType(sample), point);
            const double c = double(sample % 3U), r = double(sample / 3U);
            for (std::size_t axis = 0; axis < 2U; ++axis)
                QVERIFY(std::abs(point[axis] - (origin[axis] + c * column[axis] + r * row[axis])) < 1.e-12);
            QCOMPARE(point[2], 0.0); // Measured Z stays in its own sample array.
            QCOMPARE(raw->GetTuple1(vtkIdType(sample)), double(range.zValues[sample]));
            QCOMPARE(intensity->GetTuple1(vtkIdType(sample)), double(range.intensityValues[sample]));
            const double calibrated = (2.0 + 0.5 * double(range.zValues[sample]))
                * (quarterTurn ? 1.0 : 0.001);
            QVERIFY(std::abs(z->GetTuple1(vtkIdType(sample)) - calibrated) < 1.e-12);
        }

        const auto reopened = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
        QVERIFY2(reopened.succeeded(), qPrintable(reopened.diagnostic));
        QVERIFY(reopened.frame.firstRange());
        const auto actual = rangeSamples(reopened.frame);
        QVERIFY(actual.hasAffinePhysicalXY());
        QCOMPARE(actual.lengthUnit, unit);
        QVERIFY(actual.xOffset == range.xOffset && actual.yOffset == range.yOffset);
        QVERIFY(actual.xScale == range.xScale && actual.yScale == range.yScale);
        QVERIFY(actual.xRowStep == range.xRowStep && actual.yColumnStep == range.yColumnStep);
        QVERIFY(actual.z.scale == range.z.scale && actual.z.offset == range.z.offset);
        QVERIFY(actual.xValues.empty() && actual.yValues.empty());
        QCOMPARE(actual.zValues, range.zValues);
        QCOMPARE(actual.intensityValues, range.intensityValues);
        QCOMPARE(actual.validMask, range.validMask);
        QCOMPARE(actual.intensityValidMask, range.intensityValidMask);
    };
    // Check both the direct writer and the production Save offer/dispatch.
    checkFile(GraphicsSceneFileIO::saveVti(published.value(), directory.filePath("direct.vti")));
    GraphicsSaveFormatPlan::Request request;
    request.snapshot.frame = std::make_shared<const GraphicsFrame>(published.value());
    request.snapshot.selected.rangeId = "affine";
    request.plan = GraphicsSaveFormatPlan::prepare(GraphicsDisplayMode::Range2D,
        GraphicsSaveFormatPlan::Action::FrameOrImage2D, request.snapshot);
    const auto checkOffer = [&] {
        QVERIFY(request.plan.offer.hasVti);
        QVERIFY(request.plan.filters.contains(QStringLiteral("VTI (VTK XML ImageData) (*.vti)")));
    };
    checkOffer();
    request.destination = directory.filePath("selected.vti");
    request.selectedFilter = QStringLiteral("VTI (VTK XML ImageData) (*.vti)");
    checkFile(GraphicsSaveFormatPlan::execute(request));
}

void GraphicsSceneFileLoaderTests::savesSignedSpacingRangeAsVti_data()
{
    QTest::addColumn<int>("mode");
    QTest::addColumn<double>("xScale");
    QTest::addColumn<double>("yScale");
    QTest::addColumn<double>("xRowStep");
    QTest::addColumn<double>("yColumnStep");
    QTest::addColumn<int>("lengthUnit");
    QTest::newRow("uniform-negative-x") << int(RangeFrameXYCoordinateMode::UniformPhysical)
        << -0.25 << 1.5 << 0.0 << 0.0 << int(GraphicsLengthUnit::Micrometer);
    QTest::newRow("uniform-negative-y") << int(RangeFrameXYCoordinateMode::UniformPhysical)
        << 0.25 << -1.5 << 0.0 << 0.0 << int(GraphicsLengthUnit::Unspecified);
    QTest::newRow("reflected-affine") << int(RangeFrameXYCoordinateMode::AffinePhysical)
        << 150.0 << -900.0 << 1200.0 << 200.0 << int(GraphicsLengthUnit::Micrometer);
}

void GraphicsSceneFileLoaderTests::savesSignedSpacingRangeAsVti()
{
    QFETCH(int, mode);
    QFETCH(double, xScale);
    QFETCH(double, yScale);
    QFETCH(double, xRowStep);
    QFETCH(double, yColumnStep);
    QFETCH(int, lengthUnit);
    const auto unit = static_cast<GraphicsLengthUnit>(lengthUnit);
    RangeSamples range;
    range.width = 3; range.height = 2;
    range.lengthUnit = unit;
    range.xyCoordinateMode = static_cast<RangeFrameXYCoordinateMode>(mode);
    range.xOffset = 12.5; range.yOffset = -7.25;
    range.xScale = xScale; range.yScale = yScale;
    range.xRowStep = xRowStep; range.yColumnStep = yColumnStep;
    range.zValues = {1, 2, 3, 4, 5, 6};
    GraphicsFrameAssembler builder;
    range.addTo(builder, "signed", "Range");
    const auto published = std::move(builder).publish();
    QVERIFY(published);
    const GraphicsFrame frame = published.value();
    const GraphicsRangeHandle original(frame, *frame.firstRange());
    const GraphicsRangeReader originalReader(original);

    GraphicsSaveFormatPlan::Request request;
    request.snapshot.frame = std::make_shared<const GraphicsFrame>(frame);
    request.snapshot.selected.rangeId = "signed";
    request.plan = GraphicsSaveFormatPlan::prepare(GraphicsDisplayMode::Range2D,
        GraphicsSaveFormatPlan::Action::FrameOrImage2D, request.snapshot);
    QVERIFY(request.plan.offer.hasVti);
    QVERIFY(request.plan.filters.contains(QStringLiteral("VTI (VTK XML ImageData) (*.vti)")));

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto saved = GraphicsSceneFileIO::saveVti(frame, directory.filePath(QStringLiteral("signed.vti")));
    QVERIFY2(saved.success, qPrintable(saved.error));

    // Independent VTK world coordinates and signed column/row steps.
    auto reader = vtkSmartPointer<vtkXMLImageDataReader>::New();
    reader->SetFileName(QFile::encodeName(saved.filePath).constData());
    reader->Update();
    auto* image = reader->GetOutput();
    QVERIFY(image && image->GetNumberOfPoints() == 6);
    double originCorner[3]{}, columnCorner[3]{}, rowCorner[3]{};
    image->GetPoint(0, originCorner);
    image->GetPoint(1, columnCorner);
    image->GetPoint(3, rowCorner);
    for (std::size_t sample = 0; sample < 6U; ++sample)
    {
        double point[3]{};
        image->GetPoint(vtkIdType(sample), point);
        const int column = int(sample % 3U), row = int(sample / 3U);
        const auto expected = xyOf(originalReader, sample, GraphicsLengthUnit::Millimeter);
        QVERIFY(std::abs(point[0] - expected[0]) < 1.e-12);
        QVERIFY(std::abs(point[1] - expected[1]) < 1.e-12);
    }
    const auto columnStep = originalReader.stepXY(1.0, 0.0, GraphicsLengthUnit::Millimeter);
    const auto rowStep = originalReader.stepXY(0.0, 1.0, GraphicsLengthUnit::Millimeter);
    QCOMPARE(std::signbit(columnCorner[0] - originCorner[0]), std::signbit(columnStep.x));
    QCOMPARE(std::signbit(columnCorner[1] - originCorner[1]), std::signbit(columnStep.y));
    QCOMPARE(std::signbit(rowCorner[0] - originCorner[0]), std::signbit(rowStep.x));
    QCOMPARE(std::signbit(rowCorner[1] - originCorner[1]), std::signbit(rowStep.y));

    // GE keeps the coordinates and the signs of the calibration after reopening.
    auto context = GraphicsFrameContext::local();
    const auto opened = configuredGraphicsViewerFileService()->load(saved.filePath, context);
    QVERIFY2(opened.succeeded(), qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(), std::size_t{1});
    const auto root = opened.sources.front().root;
    QVERIFY(root && root->hasRangeFrame());
    const auto restored = rangeSamples(*root);
    QCOMPARE(restored.xyCoordinateMode, static_cast<RangeFrameXYCoordinateMode>(mode));
    QCOMPARE(restored.lengthUnit, unit);
    QCOMPARE(restored.xOffset, range.xOffset);
    QCOMPARE(restored.yOffset, range.yOffset);
    QCOMPARE(restored.xScale, range.xScale);
    QCOMPARE(restored.yScale, range.yScale);
    QCOMPARE(restored.xRowStep, range.xRowStep);
    QCOMPARE(restored.yColumnStep, range.yColumnStep);
    const GraphicsRangeReader restoredReader(openedRange(*root));
    for (std::size_t sample = 0; sample < 6U; ++sample)
        QCOMPARE(xyOf(restoredReader, sample, unit), xyOf(originalReader, sample, unit));
}

void GraphicsSceneFileLoaderTests::rangeGeometryPreservesLengthUnit_data()
{
    QTest::addColumn<int>("coordinateMode");
    QTest::newRow("affine-control") << int(RangeFrameXYCoordinateMode::AffinePhysical);
    QTest::newRow("uniform-physical") << int(RangeFrameXYCoordinateMode::UniformPhysical);
    QTest::newRow("explicit-xy") << int(RangeFrameXYCoordinateMode::ExplicitXY);
}

void GraphicsSceneFileLoaderTests::rangeGeometryPreservesLengthUnit()
{
    QFETCH(int, coordinateMode);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    // The same physical-grid shape can carry calibrated lengths or bare
    // numbers. Only a truly known unit is converted to millimetres.
    for (const auto unit : {GraphicsLengthUnit::Unspecified, GraphicsLengthUnit::Micrometer})
    {
        RangeSamples range;
        range.width = 3; range.height = 2;
        range.xyCoordinateMode = static_cast<RangeFrameXYCoordinateMode>(coordinateMode);
        range.lengthUnit = unit;
        if (range.xyCoordinateMode == RangeFrameXYCoordinateMode::AffinePhysical)
        {
            range.xOffset = 17.0; range.yOffset = -6.25;
            range.xScale = 0.0; range.yScale = 0.0;
            range.xRowStep = -1.5; range.yColumnStep = 0.25;
        }
        else if (range.xyCoordinateMode == RangeFrameXYCoordinateMode::UniformPhysical)
        {
            range.xOffset = 17.0; range.yOffset = -6.25;
            range.xScale = 0.25; range.yScale = 1.5;
        }
        else
        {
            range.xValues = {17.F,17.F,17.F,15.5F,15.5F,15.5F};
            range.yValues = {-6.25F,-6.F,-5.75F,-6.25F,-6.F,-5.75F};
        }
        range.zValues = {10, 11, 12, 13, 14, 15};
        range.intensityValues = {20, 22, 24, 26, 28, 30};
        GraphicsFrameAssembler sourceBuilder;
        range.addTo(sourceBuilder, "range");
        const auto frame = std::move(sourceBuilder).publish();
        QVERIFY(frame);
        const auto expectedUnit = unit == GraphicsLengthUnit::Unspecified
            ? GraphicsLengthUnit::Unspecified : GraphicsLengthUnit::Millimeter;
        const GraphicsRangeHandle rangeHandle(frame.value(), frame.value().ranges().front());
        const auto reader = openedRange(frame.value());
        auto context = GraphicsFrameContext::local();
        const auto cloud = RangeFrameGeometryBuilder::buildPointCloud(context, rangeHandle);
        const auto mesh = RangeFrameGeometryBuilder::buildSurfaceMesh(context, rangeHandle);
        QVERIFY(cloud && mesh);
        const auto checkUnit = [&](GraphicsLengthUnit actual) {
            QCOMPARE(actual, expectedUnit);
        };
        checkUnit(cloud.value()->lengthUnit);
        checkUnit(mesh.value()->lengthUnit);
        const auto check = [&](const GraphicsPointReader& points) {
            QCOMPARE(points.count(), std::size_t(6));
            for (std::size_t sample = 0; sample < 6U; ++sample)
            {
                const auto xy = xyOf(reader, sample, GraphicsLengthUnit::Millimeter);
                const auto position = points.position(sample);
                QCOMPARE(position.x, xy[0]);
                QCOMPARE(position.y, xy[1]);
                QCOMPARE(position.z,
                    convertGraphicsLength(range.zValues[sample], unit, GraphicsLengthUnit::Millimeter));
            }
        };
        check(GraphicsPointReader(cloud.value()));
        check(GraphicsPointReader(mesh.value()));

        for (const auto mode : {GraphicsDisplayMode::PointCloud3D, GraphicsDisplayMode::Surface3D})
        {
            const auto ply = GraphicsSceneFileIO::savePly(frame.value(), directory.filePath("affine.ply"), mode);
            const auto vtp = GraphicsSceneFileIO::saveVtp(frame.value(), directory.filePath("affine.vtp"), mode);
            QVERIFY2(ply.success, qPrintable(ply.error));
            QVERIFY2(vtp.success, qPrintable(vtp.error));

            QFile plyFile(ply.filePath);
            QVERIFY(plyFile.open(QIODevice::ReadOnly | QIODevice::Text));
            const auto header = plyFile.readAll().split('\n');
            QVERIFY(header.contains("property double x"));
            const auto checkPlyUnit = [&] {
                QCOMPARE(header.contains("comment PlaygroundCoordinateUnit mm"),
                         expectedUnit == GraphicsLengthUnit::Millimeter);
            };
            checkPlyUnit();
            const auto first = header.indexOf("end_header") + 1;
            QVERIFY(first > 0 && header.size() >= first + 6);
            auto vtkReader = vtkSmartPointer<vtkXMLPolyDataReader>::New();
            vtkReader->SetFileName(QFile::encodeName(vtp.filePath).constData());
            vtkReader->Update();
            const auto* label = vtkStringArray::SafeDownCast(
                vtkReader->GetOutput()->GetFieldData()->GetAbstractArray("PlaygroundCoordinateUnit"));
            const auto checkVtpUnit = [&] {
                if (expectedUnit == GraphicsLengthUnit::Unspecified)
                    QVERIFY(label == nullptr);
                else
                    QVERIFY(label && label->GetValue(0) == "mm");
            };
            checkVtpUnit();
            QCOMPARE(vtkReader->GetOutput()->GetNumberOfPoints(), vtkIdType(6));
            for (std::size_t sample = 0; sample < 6U; ++sample)
            {
                const auto xy = xyOf(reader, sample, GraphicsLengthUnit::Millimeter);
                const double z = convertGraphicsLength(range.zValues[sample], unit, GraphicsLengthUnit::Millimeter);
                const auto row = header[first + static_cast<qsizetype>(sample)].split(' ');
                QCOMPARE(row[0].toDouble(), xy[0]);
                QCOMPARE(row[1].toDouble(), xy[1]);
                QCOMPARE(row[2].toDouble(), z);
                double point[3]{};
                vtkReader->GetOutput()->GetPoint(static_cast<vtkIdType>(sample), point);
                QCOMPARE(point[0], xy[0]);
                QCOMPARE(point[1], xy[1]);
                QCOMPARE(point[2], z);
            }
            for (const auto& saved : {ply, vtp})
            {
                const auto reopened = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
                QVERIFY2(reopened.succeeded(), qPrintable(reopened.diagnostic));
                if (mode == GraphicsDisplayMode::Surface3D)
                {
                    QVERIFY(reopened.frame.firstSurface());
                    checkUnit(surfaceSamples(reopened.frame).lengthUnit);
                }
                else
                {
                    QVERIFY(reopened.frame.firstPointCloud());
                    checkUnit(cloudSamples(reopened.frame).lengthUnit);
                }
            }
        }
    }
}

void GraphicsSceneFileLoaderTests::affineRangeMeasurementIsTranslationInvariant()
{
    RangeSamples range;
    range.width = 3; range.height = 2;
    range.lengthUnit = GraphicsLengthUnit::Millimeter;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::AffinePhysical;
    range.xScale = 0.0; range.yScale = 0.0;
    // An ordinary one-micrometre pitch with additional precision, on a
    // workpiece translated by less than two metres in the world coordinate
    // system. The old subtract-absolute approach loses some of the pitch.
    constexpr double pitch = 0.0010000001057;
    range.yColumnStep = pitch;
    range.xRowStep = -0.003;
    range.zValues = {10,11,12,13,14,15};
    range.intensityValues = {20,22,24,26,28,30};
    const auto check = [&](double originX, double originY) {
        range.xOffset = originX; range.yOffset = originY;
        const GraphicsRangeHandle rangeHandle = publishedRange(range);
        const GraphicsRangeReader reader(rangeHandle);
        const auto first = xyOf(reader, 0U, GraphicsLengthUnit::Millimeter);
        const auto last = xyOf(reader, 5U, GraphicsLengthUnit::Millimeter);
        QCOMPARE(first[0], originX);
        QCOMPARE(first[1], originY);
        QCOMPARE(last[0], originX - 0.003);
        QCOMPARE(last[1], originY + 2.0 * pitch);
        const auto profile = GraphicsCpu::profileRangeLine(GraphicsRangeReader(rangeHandle), RangeFrameChannel::Intensity,
            GraphicsLengthUnit::Millimeter, {0, 1, 2, 1});
        QVERIFY(profile && profile->endpoints);
        QCOMPARE(profile->distance, (std::vector<double>{0.0, pitch, 2.0 * pitch}));
        QCOMPARE(profile->values, (std::vector<double>{26.0,28.0,30.0}));
        const auto projection = GraphicsCpu::projectRectangle(GraphicsRangeReader(rangeHandle), RangeFrameChannel::Intensity,
            GraphicsLengthUnit::Millimeter, {1, 0.5, 3, 2, 0});
        QVERIFY(projection && projection->coordinateUnit == GraphicsLengthUnit::Millimeter);
        QCOMPARE(projection->horizontal.bins.size(), std::size_t(3));
        QCOMPARE(projection->vertical.bins.size(), std::size_t(2));
        for (std::size_t i = 0; i < 3U; ++i)
            QVERIFY(std::abs(projection->horizontal.bins[i].position - (double(i) + 0.5) * pitch) < 1.e-16);
        for (std::size_t i = 0; i < 2U; ++i)
            QVERIFY(std::abs(projection->vertical.bins[i].position - (double(i) + 0.5) * 0.003) < 1.e-16);
    };
    check(0.0, 0.0);
    check(1250.0, -750.0);
    // Confirm the translated fixture actually distinguishes relative math.
    const GraphicsRangeReader translated(publishedRange(range));
    const auto one = xyOf(translated, 1U, GraphicsLengthUnit::Millimeter);
    const auto zero = xyOf(translated, 0U, GraphicsLengthUnit::Millimeter);
    QVERIFY(std::abs((one[1] - zero[1]) - pitch) > 1.e-16);
}

void GraphicsSceneFileLoaderTests::structuredGridRejectsUndefinedIntegerSamplesAndModes()
{
    QTemporaryDir directory;
    for (const char* mode : {"-1", "-2147483648", "99"})
    {
        const auto path = directory.filePath("grid.vti");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QByteArray codes;
        for (const char* text = mode; *text; ++text) codes += QByteArray::number(int(*text)) + ' ';
        codes += '0';
        const QByteArray content = R"(<VTKFile type="ImageData" version="1.0" byte_order="LittleEndian">
<ImageData WholeExtent="0 1 0 1 0 0" Origin="0 0 0" Spacing="2 2 1">
<FieldData><Array type="String" Name="PlaygroundCoordinateMode" NumberOfTuples="1" format="ascii">)" + codes + R"(</Array></FieldData>
<Piece Extent="0 1 0 1 0 0"><PointData>
<DataArray type="Float32" Name="Z" format="ascii">10 11 12 13</DataArray>
<DataArray type="Float32" Name="RGB" NumberOfComponents="3" format="ascii">nan 1 2 3 4 5 6 7 8 9 300 -1</DataArray>
</PointData></Piece></ImageData></VTKFile>)";
        QCOMPARE(file.write(content), content.size());
        file.close();
        const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        const auto range = rangeSamples(loaded.frame);
        QCOMPARE(range.xyCoordinateMode, RangeFrameXYCoordinateMode::UniformPhysical);
        QCOMPARE(range.rgb, (std::vector<std::uint8_t>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 255, 0}));
    }
}

void GraphicsSceneFileLoaderTests::largeImagesDoNotDependOnTheQtAllocationLimit_data()
{
    QTest::addColumn<QImage::Format>("format");
    QTest::addColumn<QString>("name");
    QTest::newRow("rgba64") << QImage::Format_RGBA64 << "image.png";
    QTest::newRow("rgb48") << QImage::Format_RGBX64 << "image.png";
    QTest::newRow("indexed") << QImage::Format_Indexed8 << "image.png";
    QTest::newRow("bilevel") << QImage::Format_Mono << "image.png";
    QTest::newRow("argb32") << QImage::Format_ARGB32 << "image.png";
    QTest::newRow("gray16") << QImage::Format_Grayscale16 << "image.png";
    QTest::newRow("jpeg") << QImage::Format_RGB32 << "image.jpg";
    QTest::newRow("bmp") << QImage::Format_RGB32 << "image.bmp";
}

void GraphicsSceneFileLoaderTests::largeImagesDoNotDependOnTheQtAllocationLimit()
{
    QFETCH(QImage::Format, format);
    QFETCH(QString, name);
    QTemporaryDir directory;
    const auto path = directory.filePath(name);
    QImage source(4096, 2100, QImage::Format_RGB32);
    source.fill(QColor(200, 100, 50));
    source.setPixelColor(4095, 2099, QColor(10, 20, 30));
    QVERIFY(source.convertToFormat(format).save(path));
    // 1 MiB is below the decoded size of every row, as 256 MiB is for a large image.
    const int previous = QImageReader::allocationLimit();
    const auto restore = qScopeGuard([previous] { QImageReader::setAllocationLimit(previous); });
    QImageReader::setAllocationLimit(0);
    const QImage expected = GraphicsInputFileLoader::loadImage(path);
    QVERIFY(!expected.isNull());
    QImageReader::setAllocationLimit(1);
    const auto loaded = GraphicsInputFileLoader::loadFrame(path, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(GraphicsInputFileLoader::loadImage(path), expected);
    QCOMPARE(QImageReader::allocationLimit(), 1);
}

void GraphicsSceneFileLoaderTests::throwingDecodeKeepsTheSceneAndRunsTheWaitingOpen()
{
    GraphicsViewerFileService service = *configuredGraphicsViewerFileService();
    service.supportsInput = [](const QString&) { return true; };
    service.load = [](const QString& path, GraphicsFrameContext&) -> GraphicsSceneFileLoadResult
    {
        if (path == "memory") throw std::bad_alloc();
        if (path == "error") throw std::runtime_error("broken");
        if (path == "other") throw 1;
        return {};
    };
    int begun = 0, ended = 0, submitted = 0;
    QWidget parent;
    GraphicsViewerFileOperations::Callbacks callbacks;
    callbacks.beginLoading = [&] { ++begun; };
    callbacks.endLoading = [&] { ++ended; };
    callbacks.submitScene = [&](GraphicsSceneFileLoadResult&&, bool) { ++submitted; return false; };
    GraphicsViewerFileOperations operations(&service, GraphicsFrameContext::local(), callbacks, parent);
    const std::array<std::pair<const char*, const char*>, 3> cases{{
        {"memory", "Not enough memory"}, {"error", "broken"}, {"other", "could not be opened"}}};
    for (const auto& [path, message] : cases)
    {
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(message));
        operations.open(path, false);
        QTRY_VERIFY(!operations.isDecoding());
        QCOMPARE(begun, ended);
        QCOMPARE(submitted, 0);
    }
    // The newer Open waits for the failing one, and still runs.
    QTest::ignoreMessage(QtInfoMsg, QRegularExpression("discarded an Open"));
    operations.open("memory", false);
    operations.open("good", false);
    QTRY_COMPARE(submitted, 1);
    QVERIFY(!operations.isDecoding());
    QCOMPARE(begun, ended);
}

void GraphicsSceneFileLoaderTests::projectsUnorganizedGeometryWithExplicitOptions()
{
    using namespace GeometryRangeBuilder;
    SurfaceSamples mesh;
    mesh.lengthUnit = GraphicsLengthUnit::Unspecified;
    mesh.xyz = {0, 0, 2, 2, 0, 2, 0, 2, 2, 0, 0, 10, 2, 0, 10, 0, 2, 10};
    mesh.triangles = {0, 1, 2, 3, 4, 5};
    GraphicsFrameAssembler meshBuilder(GraphicsFrameContext::local());
    mesh.addTo(meshBuilder, "surface");
    const auto meshFrame = std::move(meshBuilder).publish().value();
    const GraphicsSurfaceHandle meshHandle(meshFrame, meshFrame.surfaces().front());
    ProjectionOptions options;
    GraphicsFrameAssembler builder(GraphicsFrameContext::local());
    const auto top = project(builder, meshHandle, options);
    QVERIFY(top.hasValue());
    QCOMPARE(top.value().range.lengthUnit, GraphicsLengthUnit::Unspecified);
    QCOMPARE(top.value().range.width, 3);
    QCOMPARE(top.value().range.height, 3);
    QCOMPARE(top.value().height(0), 10.0);
    QVERIFY(std::isnan(top.value().height(8)));

    options.side = Side::Negative;
    const auto bottom = project(builder, meshHandle, options);
    QVERIFY(bottom.hasValue());
    QCOMPARE(bottom.value().height(0), 2.0);

    CloudSamples cloud;
    cloud.lengthUnit = GraphicsLengthUnit::Micrometer;
    cloud.xyz = {2, 0, 0, 10, 0, 0, 14, 2, 2};
    GraphicsFrameAssembler cloudBuilder(GraphicsFrameContext::local());
    cloud.addTo(cloudBuilder, "cloud");
    const auto cloudFrame = std::move(cloudBuilder).publish().value();
    const GraphicsPointCloudHandle cloudHandle(cloudFrame, cloudFrame.pointClouds().front());
    options.plane = Plane::YZ;
    options.side = Side::Positive;
    const auto pointRange = project(builder, cloudHandle, options);
    QVERIFY(pointRange.hasValue());
    QCOMPARE(pointRange.value().range.lengthUnit, GraphicsLengthUnit::Micrometer);
    QCOMPARE(pointRange.value().height(0), 10.0);
    QVERIFY(std::isnan(pointRange.value().height(1)));
    QCOMPARE(pointRange.value().height(8), 14.0);

    const std::atomic_bool cancelled{true};
    QVERIFY(!project(builder, cloudHandle, options, &cancelled).hasValue());
    options.spacing = 0;
    QVERIFY(!projectionGrid(GraphicsPointReader(cloudHandle), options));
    options.spacing = 0.0001;
    QVERIFY(!projectionGrid(GraphicsPointReader(cloudHandle), options));
}

void GraphicsSceneFileLoaderTests::roundTripsGraphicsFrame()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    GraphicsFrameAssembler builder;
    makeRange().addTo(builder, "range.a", "Range A", "a");
    makeRange().addTo(builder, "range.b", "Range B", "b");
    makeSurface().addTo(builder, "surface.a", "Surface A", "a");
    makePointCloud().addTo(builder, "cloud.a", "Cloud A", "a");
    GraphicsFrameContent& content = builder.content();
    content.surfaces.front().descriptor.sourceGridResourceId = "range.a";
    content.pointClouds.front().descriptor.sourceGridResourceId = "range.a";
    content.ranges.front().payload.rangeField.bitsPerSample = 12;
    InitialView3D view;
    view.distanceScale = 2.5;
    content.surfaces.front().initialView = view;
    content.metadata.sourceName = "test-source";
    QImage image(2, 2, QImage::Format_RGB888);
    image.fill(Qt::red);
    addGraphicsImage(builder, "image.a", graphicsImageFromQImage(builder, image).value(), "Image A", "a");
    content.images.front().descriptor.registration = GraphicsImageRegistration::RegisteredToRange;
    content.images.front().descriptor.registeredResourceId = "range.a";
    const GraphicsFrame frame = std::move(builder).publish().value();

    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(
        frame, directory.filePath(QStringLiteral("frame.gfd")));
    QVERIFY(saved.success);

    const GraphicsFrameFileLoadResult loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY(loaded.succeeded());
    QCOMPARE(loaded.kind, GraphicsSceneFileKind::GraphicsFrameFile);
    QVERIFY(loaded.frame.hasImage());
    QVERIFY(loaded.frame.hasRangeFrame());
    QVERIFY(loaded.frame.hasSurfaceMesh());
    QCOMPARE(loaded.frame.images().size(), std::size_t(1));
    QCOMPARE(loaded.frame.ranges().size(), std::size_t(2));
    QCOMPARE(loaded.frame.images().front().descriptor.id, std::string("image.a"));
    QCOMPARE(loaded.frame.images().front().descriptor.groupId, std::string("a"));
    QCOMPARE(loaded.frame.images().front().descriptor.registeredResourceId, std::string("range.a"));
    QCOMPARE(loaded.frame.images().front().descriptor.registration,
             GraphicsImageRegistration::RegisteredToRange);
    QCOMPARE(loaded.frame.ranges().back().descriptor.id, std::string("range.b"));
    QCOMPARE(loaded.frame.surfaces().front().descriptor.sourceGridResourceId, std::string("range.a"));
    QCOMPARE(loaded.frame.pointClouds().front().descriptor.sourceGridResourceId, std::string("range.a"));
    QCOMPARE(loaded.frame.ranges().front().payload.rangeField.bitsPerSample, std::uint8_t(12));
    QVERIFY(loaded.frame.surfaces().front().initialView.has_value());
    QCOMPARE(loaded.frame.surfaces().front().initialView->distanceScale, 2.5);
    QCOMPARE(loaded.frame.metadata().sourceName, std::string("test-source"));
    QCOMPARE(GraphicsFrameAccess::fileOrigin(loaded.frame).component, GraphicsFrameComponent::NoComponent);
}

void GraphicsSceneFileLoaderTests::alignedRecordAtNonzeroOffsetAndTruncation()
{
    GraphicsFrameAssembler builder;
    makeRange().addTo(builder, "range", "Range");
    const auto frame = std::move(builder).publish().value();
    auto bytes = std::make_shared<QByteArray>(7, '\0');
    QBuffer device(bytes.get());
    QVERIFY(device.open(QIODevice::ReadWrite));
    QVERIFY(device.seek(7));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame, device).success);
    const auto fullSize = bytes->size();
    QVERIFY(device.seek(7));
    auto loaded = GraphicsSceneFileIO::readGraphicsFrame(device, GraphicsFrameContext::local(), bytes);
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    const auto& values = rangeSamples(loaded.frame).zValues;
    QCOMPARE(reinterpret_cast<std::uintptr_t>(values.data()) % alignof(float), std::uintptr_t(0));
    QVERIFY(values == rangeSamples(frame).zValues);
    loaded.frame = {};
    device.close();
    bytes->resize(fullSize - 1);
    QVERIFY(device.open(QIODevice::ReadOnly));
    QVERIFY(device.seek(7));
    const auto truncated = GraphicsSceneFileIO::readGraphicsFrame(device, GraphicsFrameContext::local(), bytes);
    QVERIFY(!truncated.succeeded());
    QVERIFY(!truncated.diagnostic.isEmpty());
}

void GraphicsSceneFileLoaderTests::binaryDeviceEncodingMatchesFileAndOwnsDecodedStorage()
{
    GraphicsFrameAssembler builder;
    makeRange().addTo(builder, "range.a", "Range A", "a");
    addGraphicsImage(builder, "image.a", graphicsImageFromQImage(builder, makeImage()).value(), "Image A", "a");
    makePointCloud().addTo(builder, "cloud.a", "Cloud A", "a");
    makeSurface().addTo(builder, "surface.a", "Surface A", "a");
    GraphicsFrameContent& content = builder.content();
    content.images.front().descriptor.registeredResourceId = "range.a";
    content.images.front().descriptor.registration = GraphicsImageRegistration::RegisteredToRange;
    content.pointClouds.front().descriptor.sourceGridResourceId = "range.a";
    content.surfaces.front().descriptor.sourceGridResourceId = "range.a";
    content.metadata.frameIndex = (std::uint64_t(1) << 63) + 123;
    content.metadata.sourceName = "native-source";
    GraphicsFrame frame = std::move(builder).publish().value();
    QByteArray bytes;
    QBuffer device(&bytes);
    QVERIFY(device.open(QIODevice::ReadWrite));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame, device).success);
    QVERIFY(device.isOpen());
    QTemporaryDir directory;
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(frame, directory.filePath("native.gfd"));
    QVERIFY(saved.success);
    QFile file(saved.filePath);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(bytes, file.readAll());
    QVERIFY(device.seek(0));
    const auto decoded = GraphicsSceneFileIO::readGraphicsFrame(device, GraphicsFrameContext::local());
    QVERIFY2(decoded.succeeded(), qPrintable(decoded.diagnostic));
    QVERIFY(device.atEnd());
    device.close();
    bytes.fill('\0');
    bytes.clear();
    frame = {};
    QCOMPARE(decoded.frame.images().front().descriptor.registeredResourceId, std::string("range.a"));
    QCOMPARE(decoded.frame.pointClouds().front().descriptor.sourceGridResourceId, std::string("range.a"));
    QCOMPARE(decoded.frame.surfaces().front().descriptor.sourceGridResourceId, std::string("range.a"));
    QCOMPARE(decoded.frame.metadata().frameIndex, (std::uint64_t(1) << 63) + 123);
    QCOMPARE(decoded.frame.metadata().sourceName, std::string("native-source"));
    QVERIFY(rangeSamples(decoded.frame).zValues == makeRange().zValues);
    QVERIFY(cloudSamples(decoded.frame).xyz == makePointCloud().xyz);
    QVERIFY(surfaceSamples(decoded.frame).triangles == makeSurface().triangles);
    const auto* pixel = imageBytes(decoded.frame).data();
    QCOMPARE(pixel[0], std::uint8_t(255));
    QCOMPARE(pixel[1], std::uint8_t(0));
    QCOMPARE(pixel[2], std::uint8_t(0));
}

void GraphicsSceneFileLoaderTests::binaryImageViewsRetainOwnerAndRespectTypedAlignment()
{
    GraphicsFrameBuilder builder;
    const auto samples = std::make_shared<QByteArray>(sampleBytes<float>({3.25F, -7.5F}));
    builder.addImage("float", GraphicsImageSource{samples->constData(), 2, 1, GraphicsPixelFormat::Mono32f, 8,
                                                  static_cast<std::size_t>(samples->size())});
    const GraphicsFrame frame = std::move(builder).publish().value();
    QByteArray encoded; QBuffer output(&encoded); QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame, output).success);
    int aliased = 0;
    for (int shift = 0; shift < 4; ++shift) {
        auto owner = std::make_shared<QByteArray>(QByteArray(shift, '\0') + encoded);
        std::weak_ptr<QByteArray> lifetime = owner;
        const auto begin = reinterpret_cast<std::uintptr_t>(owner->constData());
        const auto end = begin + std::uintptr_t(owner->size());
        auto span = QByteArray::fromRawData(owner->constData() + shift, encoded.size());
        QBuffer input(&span); QVERIFY(input.open(QIODevice::ReadOnly));
        auto decoded = GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local(), owner);
        QVERIFY2(decoded.succeeded(), qPrintable(decoded.diagnostic));
        const auto address = reinterpret_cast<std::uintptr_t>(imageBytes(decoded.frame).data());
        QCOMPARE(address % alignof(float), std::uintptr_t(0));
        const bool borrowed = address >= begin && address < end;
        if (borrowed) ++aliased;
        input.close(); span.clear(); owner.reset();
        QCOMPARE(lifetime.expired(), !borrowed);
        QCOMPARE(graphicsImageScalarAt(imageHandle(decoded.frame), 0, 0), 3.25);
        QCOMPARE(graphicsImageScalarAt(imageHandle(decoded.frame), 1, 0), -7.5);
        decoded.frame = {}; QVERIFY(lifetime.expired());
    }
    QCOMPARE(aliased, 1);
}

void GraphicsSceneFileLoaderTests::binaryImagePayloadAnchorsAlignedSampleBorrow()
{
    // A zero-copy frame slot anchors the stream on the stored pixels: the payload
    // sits at storage headroom and the stream starts at headroom - payloadOffset.
    // The writer must therefore put the image payload at a payload-aligned offset or
    // every later sample array is misaligned and rejected instead of borrowed.
    GraphicsFrameAssembler builder;
    RangeSamples range = makeRange();
    range.intensityValues = {5.0F, 6.0F, 7.0F, 8.0F};
    range.validMask = {1U, 0U, 1U, 1U};
    range.addTo(builder, "range.a", "Range A");
    addGraphicsImage(builder, "image.a", graphicsImageFromQImage(builder, makeImage()).value(), "Image A");
    const GraphicsFrame frame = std::move(builder).publish().value();

    QByteArray encoded;
    QBuffer output(&encoded);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame, output).success);

    auto source = std::make_shared<QByteArray>(encoded);
    qsizetype payloadOffset = -1;
    {
        auto span = QByteArray::fromRawData(source->constData(), encoded.size());
        QBuffer input(&span);
        QVERIFY(input.open(QIODevice::ReadOnly));
        const auto decoded = GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local(), source);
        QVERIFY2(decoded.succeeded(), qPrintable(decoded.diagnostic));
        payloadOffset = qsizetype(imageBytes(decoded.frame).data()
            - reinterpret_cast<const std::uint8_t*>(source->constData()));
        QVERIFY(payloadOffset > 0);
        QCOMPARE(payloadOffset % qsizetype(GraphicsSceneFileIO::kPayloadAlignment), qsizetype(0));
    }

    constexpr qsizetype headroom = 64 * 1024;
    const qsizetype begin = headroom - payloadOffset;
    QVERIFY(begin >= 0);
    QCOMPARE(begin % qsizetype(GraphicsSceneFileIO::kPayloadAlignment), qsizetype(0));

    auto slot = std::make_shared<QByteArray>(headroom + encoded.size() + headroom, '\0');
    std::memcpy(slot->data() + begin, encoded.constData(), size_t(encoded.size()));
    auto span = QByteArray::fromRawData(slot->constData() + begin, encoded.size());
    QBuffer input(&span);
    QVERIFY(input.open(QIODevice::ReadOnly));
    const auto decoded = GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local(), slot);
    QVERIFY2(decoded.succeeded(), qPrintable(decoded.diagnostic));
    QCOMPARE(imageBytes(decoded.frame).data(),
             reinterpret_cast<const std::uint8_t*>(slot->constData()) + headroom);

    const auto decodedRange = rangeSamples(decoded.frame);
    std::size_t references = 0U;
    graphics_frame_detail::forEachChannelRef(decoded.frame.ranges().front().payload, [&](const GraphicsChannelRef& reference) {
        const auto samples = samplesOf(decoded.frame, reference);
        ++references;
        QVERIFY(samples.allocation() && samples.allocation()->origin() == GraphicsAllocationOrigin::Borrowed);
    });
    QCOMPARE(references, std::size_t(3));
    QVERIFY(decodedRange.zValues == makeRange().zValues);
    QVERIFY(decodedRange.intensityValues == std::vector<float>({5.0F, 6.0F, 7.0F, 8.0F}));
}

void GraphicsSceneFileLoaderTests::binaryImageBlobPaddingMustStayBelowPayloadAlignment()
{
    // The padding before an image payload is part of the file format: it is
    // always smaller than kPayloadAlignment, so a padding byte at or above it is
    // corrupt (or written by a build with a wider alignment) and fails the read.
    GraphicsFrameAssembler builder;
    addGraphicsImage(builder, "image.a", graphicsImageFromQImage(builder, makeImage()).value(), "Image A");
    const GraphicsFrame frame = std::move(builder).publish().value();

    QByteArray encoded;
    QBuffer output(&encoded);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame, output).success);

    const auto read = [](QByteArray bytes) {
        QBuffer input(&bytes);
        if (!input.open(QIODevice::ReadOnly)) return GraphicsFrameFileLoadResult{};
        return GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local());
    };
    const auto intact = read(encoded);
    QVERIFY2(intact.succeeded(), qPrintable(intact.diagnostic));
    const qsizetype payloadSize = qsizetype(imageBytes(intact.frame).size());

    // Locate the image blob: u64 little-endian length, one padding byte, that
    // many zero bytes, then the pixels at a payload-aligned offset.
    qsizetype paddingIndex = -1;
    for (qsizetype i = 8; i + 1 < encoded.size(); ++i)
    {
        quint64 value = 0;
        for (int b = 7; b >= 0; --b) value = (value << 8) | quint8(encoded[i - 8 + b]);
        const int padding = quint8(encoded[i]);
        if (value != quint64(payloadSize) || padding >= int(GraphicsSceneFileIO::kPayloadAlignment)
            || (i + 1 + padding) % qsizetype(GraphicsSceneFileIO::kPayloadAlignment) != 0
            || i + 1 + padding + payloadSize > encoded.size())
            continue;
        bool zeros = true;
        for (int z = 1; z <= padding; ++z) zeros = zeros && encoded[i + z] == '\0';
        if (zeros) { paddingIndex = i; break; }
    }
    QVERIFY(paddingIndex > 0);

    // Widen the padding by a whole alignment unit so the payload stays aligned
    // and every other field is intact; only the padding bound is violated.
    const int widened = quint8(encoded[paddingIndex]) + int(GraphicsSceneFileIO::kPayloadAlignment);
    const auto readLength = [&encoded](const qsizetype at) {
        quint64 value = 0;
        for (int b = 7; b >= 0; --b) value = (value << 8) | quint8(encoded[at + b]);
        return value;
    };
    // The single source record runs to the end of the stream, so its u64 length
    // field is the header value equal to the bytes that follow it.
    qsizetype lengthIndex = -1;
    for (qsizetype i = 0; i + 8 < paddingIndex && lengthIndex < 0; ++i)
        if (readLength(i) == quint64(encoded.size() - (i + 8))) lengthIndex = i;
    QVERIFY(lengthIndex >= 0);

    QByteArray corrupt = encoded;
    corrupt[paddingIndex] = char(widened);
    corrupt.insert(paddingIndex + 1, QByteArray(int(GraphicsSceneFileIO::kPayloadAlignment), '\0'));
    const quint64 widenedLength = readLength(lengthIndex) + GraphicsSceneFileIO::kPayloadAlignment;
    for (int b = 0; b < 8; ++b) corrupt[lengthIndex + b] = char((widenedLength >> (8 * b)) & 0xFFU);
    QVERIFY(!read(corrupt).succeeded());
}

void GraphicsSceneFileLoaderTests::binarySampleArraysBorrowOwnerWithoutAllocation()
{
    GraphicsFrameAssembler builder;
    RangeSamples range = makeRange();
    range.xValues = {10.0F, 20.0F, 30.0F, 40.0F};
    range.yValues = {50.0F, 60.0F, 70.0F, 80.0F};
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    range.validMask = {1U, 0U, 1U, 1U};
    range.intensityValues = {1.0F, 2.0F, 3.0F, 4.0F};
    range.intensityValidMask = {1U, 1U, 0U, 1U};
    range.rgb = {1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U};
    CloudSamples cloud = makePointCloud();
    cloud.scalarFields.push_back({"Intensity", {7.0F, 8.0F}, {}});
    SurfaceSamples mesh = makeSurface();
    mesh.scalarFields.push_back({"Height", {1.0F, 2.0F, 3.0F}, {}});
    mesh.rgb = {9U, 8U, 7U, 6U, 5U, 4U, 3U, 2U, 1U};
    range.addTo(builder, "range", "Range");
    cloud.addTo(builder, "cloud", "Cloud");
    mesh.addTo(builder, "surface", "Surface");
    const GraphicsFrame frame = std::move(builder).publish().value();

    QByteArray encoded;
    QBuffer output(&encoded);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame, output).success);

    auto owner = std::make_shared<QByteArray>(encoded);
    std::weak_ptr<QByteArray> lifetime = owner;
    const auto begin = reinterpret_cast<std::uintptr_t>(owner->constData());
    const auto end = begin + std::uintptr_t(owner->size());
    const auto borrowedWithin = [begin, end](const auto& values)
    {
        if (values.empty()) return true;
        const auto address = reinterpret_cast<std::uintptr_t>(values.data());
        const auto bytes = values.sizeBytes();
        return values.allocation()
            && values.allocation()->origin() == GraphicsAllocationOrigin::Borrowed
            && address >= begin && address + bytes <= end;
    };

    auto span = QByteArray::fromRawData(owner->constData(), encoded.size());
    QBuffer input(&span);
    QVERIFY(input.open(QIODevice::ReadOnly));
    auto decoded = GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local(), owner);
    QVERIFY2(decoded.succeeded(), qPrintable(decoded.diagnostic));
    QVERIFY(input.atEnd());

    const auto decodedRange = rangeSamples(decoded.frame);
    std::size_t references = 0U;
    graphics_frame_detail::forEachChannelRef(decoded.frame.ranges().front().payload, [&](const GraphicsChannelRef& reference) {
        ++references;
        QVERIFY(borrowedWithin(samplesOf(decoded.frame, reference)));
    });
    QCOMPARE(references, std::size_t(9));
    QVERIFY(decodedRange.zValues == makeRange().zValues);
    QVERIFY(decodedRange.rgb == std::vector<std::uint8_t>({1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U}));

    const PointCloudData& decodedCloud = decoded.frame.pointClouds().front().payload;
    QVERIFY(borrowedWithin(samplesOf(decoded.frame, decodedCloud.x.samples)));
    QVERIFY(borrowedWithin(samplesOf(decoded.frame, decodedCloud.scalarFields.front().values.samples)));
    QVERIFY(cloudSamples(decoded.frame).xyz == makePointCloud().xyz);
    QVERIFY(cloudSamples(decoded.frame).scalarFields.front().values == std::vector<float>({7.0F, 8.0F}));

    const SurfaceMeshData& decodedMesh = decoded.frame.surfaces().front().payload;
    QVERIFY(borrowedWithin(samplesOf(decoded.frame, decodedMesh.x.samples)));
    QVERIFY(borrowedWithin(samplesOf(decoded.frame, decodedMesh.triangles)));
    QVERIFY(borrowedWithin(samplesOf(decoded.frame, decodedMesh.scalarFields.front().values.samples)));
    QVERIFY(borrowedWithin(samplesOf(decoded.frame, decodedMesh.color.red)));
    QVERIFY(surfaceSamples(decoded.frame).triangles == makeSurface().triangles);

    decoded.frame = {};
    owner.reset();
    QVERIFY(lifetime.expired());
}

void GraphicsSceneFileLoaderTests::binarySampleArraysRejectUnalignedBorrow()
{
    const auto readAtOddAddress = [](GraphicsFrameAssembler& builder) {
        const GraphicsFrame frame = std::move(builder).publish().value();
        QByteArray encoded;
        QBuffer output(&encoded);
        if (!output.open(QIODevice::WriteOnly) || !GraphicsSceneFileIO::writeGraphicsFrame(frame, output).success)
            return GraphicsFrameFileLoadResult{};
        const auto owner = std::make_shared<QByteArray>(QByteArray(1, '\0') + encoded);
        auto span = QByteArray::fromRawData(owner->constData() + 1, encoded.size());
        QBuffer input(&span);
        if (!input.open(QIODevice::ReadOnly)) return GraphicsFrameFileLoadResult{};
        return GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local(), owner);
    };
    GraphicsFrameAssembler points;
    makePointCloud().addTo(points, "cloud", "Cloud");
    const auto decodedCloud = readAtOddAddress(points);
    QVERIFY2(decodedCloud.succeeded(), qPrintable(decodedCloud.diagnostic));
    const auto cloudSamplesData = samplesOf(decodedCloud.frame,
                                            decodedCloud.frame.pointClouds().front().payload.x.samples);
    QVERIFY(cloudSamplesData.allocation()
            && cloudSamplesData.allocation()->origin() != GraphicsAllocationOrigin::Borrowed);
    QCOMPARE(reinterpret_cast<std::uintptr_t>(cloudSamplesData.data()) % alignof(float), std::uintptr_t(0));
    QCOMPARE(cloudSamples(decodedCloud.frame).xyz, makePointCloud().xyz);

    // The samples of a Range are copied to an aligned place instead.
    GraphicsFrameAssembler grid;
    makeRange().addTo(grid, "range", "Range");
    const auto decoded = readAtOddAddress(grid);
    QVERIFY2(decoded.succeeded(), qPrintable(decoded.diagnostic));
    const auto samples = samplesOf(decoded.frame, decoded.frame.ranges().front().payload.z.samples);
    QVERIFY(samples.allocation() && samples.allocation()->origin() != GraphicsAllocationOrigin::Borrowed);
    QCOMPARE(reinterpret_cast<std::uintptr_t>(samples.data()) % alignof(float), std::uintptr_t(0));
    QCOMPARE(rangeSamples(decoded.frame).zValues, makeRange().zValues);
}

void GraphicsSceneFileLoaderTests::binaryImageResolverRetainsExternalTypedStorage()
{
    GraphicsFrameBuilder builder;
    auto pixels = std::make_shared<QByteArray>(sampleBytes<float>({3.25F, -7.5F}));
    const auto* const pixelData = reinterpret_cast<const std::uint8_t*>(pixels->constData());
    builder.addImage("float", GraphicsImageSource{pixelData, 2, 1, GraphicsPixelFormat::Mono32f, 8, 8U});
    GraphicsFrame frame = std::move(builder).publish().value();
    QByteArray encoded; QBuffer output(&encoded); QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame, output).success);
    int resolved = 0;
    GraphicsFrameFileLoadResult decoded;
    {
        QBuffer input(&encoded); QVERIFY(input.open(QIODevice::ReadOnly));
        std::shared_ptr<const std::uint8_t> storage(
            pixels, reinterpret_cast<const std::uint8_t*>(pixels->constData()));
        decoded = GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local(), {},
            [&resolved, storage](const std::uint8_t*, std::size_t size) {
                ++resolved; return size == 8 ? storage : std::shared_ptr<const std::uint8_t>{};
            });
    }
    QVERIFY(decoded.succeeded()); QCOMPARE(resolved, 1);
    QCOMPARE(imageBytes(decoded.frame).data(), pixelData);
    frame = {}; pixels.reset(); encoded.fill('\0'); encoded.clear();
    QCOMPARE(graphicsImageScalarAt(imageHandle(decoded.frame), 0, 0), 3.25);
    QCOMPARE(graphicsImageScalarAt(imageHandle(decoded.frame), 1, 0), -7.5);
}

void GraphicsSceneFileLoaderTests::binarySampleResolverRetainsExternalTypedStorage()
{
    GraphicsFrameAssembler builder;
    auto samples = std::make_shared<std::vector<float>>(std::vector<float>{3.25F, -7.5F, 1.0F, 2.0F});
    RangeFrame range;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.width = 2; range.height = 2;
    addPlacedRange(builder, "range", range,
                   builder.borrow<float>(samples, samples->data(), samples->size(), GraphicsBorrow::Immutable).value());
    const GraphicsFrame frame = std::move(builder).publish().value();
    QByteArray encoded; QBuffer output(&encoded); QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame, output).success);

    int resolved = 0;
    const auto storage = std::shared_ptr<const std::uint8_t>(
        samples, reinterpret_cast<const std::uint8_t*>(samples->data()));
    GraphicsFrameFileLoadResult decoded;
    {
        QBuffer input(&encoded); QVERIFY(input.open(QIODevice::ReadOnly));
        decoded = GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local(), {}, [&resolved, samples, storage](const std::uint8_t*, std::size_t size) {
            ++resolved;
            return size == samples->size() * sizeof(float) ? storage : std::shared_ptr<const std::uint8_t>{};
        });
    }
    QVERIFY2(decoded.succeeded(), qPrintable(decoded.diagnostic)); QCOMPARE(resolved, 1);
    const auto stored = samplesOf(decoded.frame, decoded.frame.ranges().front().payload.z.samples);
    QVERIFY(stored.allocation() && stored.allocation()->origin() == GraphicsAllocationOrigin::Borrowed);
    QCOMPARE(stored.data(), storage.get());
    QCOMPARE(rangeSamples(decoded.frame).zValues, *samples);

    // Resolved samples may lie at any address.
    auto shifted = std::make_shared<QByteArray>(QByteArray(1, '\0')
        + QByteArray(reinterpret_cast<const char*>(samples->data()), qsizetype(samples->size() * sizeof(float))));
    QBuffer misalignedInput(&encoded); QVERIFY(misalignedInput.open(QIODevice::ReadOnly));
    const auto misaligned = GraphicsSceneFileIO::readGraphicsFrame(misalignedInput, GraphicsFrameContext::local(), {},
        [shifted](const std::uint8_t*, std::size_t) {
            return std::shared_ptr<const std::uint8_t>(shifted,
                reinterpret_cast<const std::uint8_t*>(shifted->constData()) + 1);
        });
    QVERIFY2(misaligned.succeeded(), qPrintable(misaligned.diagnostic));
    QCOMPARE(samplesOf(misaligned.frame, misaligned.frame.ranges().front().payload.z.samples).data(),
             reinterpret_cast<const std::uint8_t*>(shifted->constData()) + 1);
    QCOMPARE(rangeSamples(misaligned.frame).zValues, *samples);
}

void GraphicsSceneFileLoaderTests::binaryDeviceRejectsTruncationAndInvalidModes()
{
    GraphicsFrameAssembler builder;
    makeRange().addTo(builder, "range");
    const GraphicsFrame frame = std::move(builder).publish().value();
    QByteArray bytes;
    QBuffer device(&bytes);
    QVERIFY(!GraphicsSceneFileIO::writeGraphicsFrame(frame, device).success);
    QVERIFY(!GraphicsSceneFileIO::readGraphicsFrame(device, GraphicsFrameContext::local()).succeeded());
    QVERIFY(device.open(QIODevice::WriteOnly | QIODevice::Text));
    QVERIFY(!GraphicsSceneFileIO::writeGraphicsFrame(frame, device).success);
    device.close();
    QVERIFY(device.open(QIODevice::ReadWrite));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame, device).success);
    const auto complete = bytes;
    device.close();
    for (qsizetype size = 0; size < complete.size(); ++size) {
        bytes = complete.left(size);
        QVERIFY(device.open(QIODevice::ReadOnly));
        QVERIFY(!GraphicsSceneFileIO::readGraphicsFrame(device, GraphicsFrameContext::local()).succeeded());
        device.close();
    }
}

void GraphicsSceneFileLoaderTests::gfdPointCloudBeyondScalarLimitWritesAndRoundTrips()
{
    // 4100 x 4100 points: 50,430,000 xyz scalars, above the 50,000,000 scalar
    // count but below the 50,000,000-point limit the reader applies.
    constexpr std::size_t pointCount = 4100U * 4100U;
    constexpr std::size_t xyzCount = pointCount * 3U;
    GraphicsFrame frame;
    {
        GraphicsFrameAssembler builder;
        PointCloudData cloud;
        cloud.pointCount = pointCount;
        cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
        GraphicsResourceSamples samples(builder, "cloud", {}, cloud);
        auto region = builder.reserve<float>(xyzCount).value();
        float next = 0.0F;
        for (float* sample = region.begin(); sample != region.end(); ++sample)
        {
            *sample = next;
            next += 0.5F;
            if (next > 1000.0F)
            {
                next = 0.0F;
            }
        }
        samples.addXyz(builder.seal(std::move(region)), cloud);
        builder.addPointCloud("cloud", std::move(cloud));
        frame = std::move(builder).publish().value();
    }
    QCOMPARE(cloudSamples(frame).xyz.size(), xyzCount);

    {
        DiscardingDevice device;
        QVERIFY(device.open(QIODevice::ReadWrite));
        const auto written = GraphicsSceneFileIO::writeGraphicsFrame(frame, device);
        QVERIFY2(written.success, qPrintable(written.error));
        QVERIFY(device.size() > static_cast<qint64>(xyzCount * sizeof(float)));
        device.close();
    }

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(frame, directory.filePath("large-cloud.gfd"));
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileIO::loadGraphicsFrame(saved.filePath, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    const auto xyz = cloudSamples(loaded.frame).xyz;
    QCOMPARE(xyz.size(), xyzCount);
    QVERIFY(xyz == cloudSamples(frame).xyz);
}

void GraphicsSceneFileLoaderTests::gfdSurfaceArraysBeyondScalarLimitWrite()
{
    constexpr std::size_t pointCount = 4100U * 4100U;

    // Triangle indices past the scalar count, referencing three vertices.
    {
        GraphicsFrameAssembler builder;
        SurfaceMeshData mesh;
        mesh.pointCount = 3U;
        mesh.lengthUnit = GraphicsLengthUnit::Millimeter;
        const std::array<float, 9> xyz{0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F};
        GraphicsResourceSamples samples(builder, "surface", {}, mesh);
        samples.addXyz(builder.copy(xyz.data(), xyz.size()).value(), mesh);
        auto region = builder.reserve<std::uint32_t>(pointCount * 3U).value();
        std::uint32_t next = 0U;
        for (std::uint32_t* sample = region.begin(); sample != region.end(); ++sample)
        {
            *sample = next;
            next = next == 2U ? 0U : next + 1U;
        }
        addGraphicsTriangles(builder, "surface", {}, builder.seal(std::move(region)), mesh);
        builder.addSurface("surface", std::move(mesh));
        const GraphicsFrame frame = std::move(builder).publish().value();
        DiscardingDevice device;
        QVERIFY(device.open(QIODevice::ReadWrite));
        const auto written = GraphicsSceneFileIO::writeGraphicsFrame(frame, device);
        QVERIFY2(written.success, qPrintable(written.error));
        QVERIFY(device.size() > static_cast<qint64>(pointCount * 3U * sizeof(std::uint32_t)));
        device.close();
    }

    // Vertices past a third of the scalar count: xyz, rgb, scalars and a
    // scalar field all stream through the discarding device.
    {
        GraphicsFrameAssembler builder;
        SurfaceMeshData mesh;
        mesh.pointCount = pointCount;
        mesh.lengthUnit = GraphicsLengthUnit::Millimeter;
        GraphicsResourceSamples samples(builder, "surface", {}, mesh);
        samples.addXyz(filledSpan<float>(builder, pointCount * 3U, 3.0F), mesh);
        const std::array<std::uint32_t, 3> indices{0U, 1U, 2U};
        addGraphicsTriangles(builder, "surface", {}, builder.copy(indices.data(), indices.size()).value(), mesh);
        samples.addColor(filledSpan<std::uint8_t>(builder, pointCount * 3U, std::uint8_t{9}), mesh.color);
        mesh.scalarFields.resize(2U);
        mesh.scalarFields[0].name = "Height";
        samples.add(filledSpan<float>(builder, pointCount, 4.0F), GraphicsChannelRole::Unknown,
                    mesh.scalarFields[0].values.samples);
        mesh.scalarFields[1].name = "field";
        samples.add(filledSpan<float>(builder, pointCount, 5.0F), GraphicsChannelRole::Unknown,
                    mesh.scalarFields[1].values.samples);
        builder.addSurface("surface", std::move(mesh));
        const GraphicsFrame frame = std::move(builder).publish().value();
        DiscardingDevice device;
        QVERIFY(device.open(QIODevice::ReadWrite));
        const auto written = GraphicsSceneFileIO::writeGraphicsFrame(frame, device);
        QVERIFY2(written.success, qPrintable(written.error));
        QVERIFY(device.size() > static_cast<qint64>(pointCount * 3U * sizeof(float)));
        device.close();
    }
}

void GraphicsSceneFileLoaderTests::gfdRangeRgbBeyondScalarLimitWrites()
{
    // 4100 x 4100 grid samples: rgb holds 50,430,000 bytes, three per sample.
    constexpr std::size_t sampleCount = 4100U * 4100U;
    GraphicsFrameAssembler builder;
    RangeFrame range;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.width = 4100;
    range.height = 4100;
    addPlacedRange(builder, "range", range, filledSpan<float>(builder, sampleCount, 1.0F), {},
                   filledSpan<std::uint8_t>(builder, sampleCount * 3U, std::uint8_t{7}));
    const GraphicsFrame frame = std::move(builder).publish().value();
    DiscardingDevice device;
    QVERIFY(device.open(QIODevice::ReadWrite));
    const auto written = GraphicsSceneFileIO::writeGraphicsFrame(frame, device);
    QVERIFY2(written.success, qPrintable(written.error));
    QVERIFY(device.size() > static_cast<qint64>(sampleCount * 3U));
    device.close();
}

void GraphicsSceneFileLoaderTests::gfdHasNoFixedArraySizeLimit_data()
{
    QTest::addColumn<QString>("kind");
    QTest::newRow("127 MP range") << QStringLiteral("range");
    QTest::newRow("image above 2 GiB") << QStringLiteral("image");
    QTest::newRow("point cloud array above 2 GiB") << QStringLiteral("cloud");
}

void GraphicsSceneFileLoaderTests::gfdHasNoFixedArraySizeLimit()
{
    // Checks sizes and placement only: the device records the transfers without touching the
    // samples. gfdLargeFramesKeepTheirValues covers real values.
    QFETCH(const QString, kind);
    struct Payload
    {
        const void* data;
        std::size_t bytes;
    };
    const auto payloads = [](const GraphicsFrame& frame) {
        std::vector<Payload> result;
        for (const auto& component : frame.sourceComponents())
            for (const auto& part : component.payload.partBytes) result.push_back({part.data(), part.size()});
        return result;
    };

    SparseDevice device;
    QVERIFY(device.open(QIODevice::ReadWrite | QIODevice::Unbuffered));
    std::vector<std::size_t> expectedBytes;
    std::vector<qint64> positions;
    {
        GraphicsFrameAssembler builder;
        if (kind == QLatin1String("range"))
        {
            RangeFrame range;
            range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
            range.width = 13376;
            range.height = 9528;
            const auto samples = std::size_t(range.width) * std::size_t(range.height);
            addPlacedRange(builder, "range", range, unfilledSpan<float>(builder, samples), {},
                           unfilledSpan<std::uint8_t>(builder, samples * 3U));
        }
        else if (kind == QLatin1String("image"))
        {
            ImageSamples image;
            image.width = 50000;
            image.height = 45000;
            image.format = GraphicsPixelFormat::Mono8;
            image.addTo(builder, unfilledSpan<std::uint8_t>(builder, std::size_t(50000) * 45000U), "image");
        }
        else
        {
            constexpr std::size_t points = 180000000U;
            PointCloudData cloud;
            cloud.pointCount = points;
            cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
            GraphicsResourceSamples samples(builder, "cloud", {}, cloud);
            samples.addXyz(unfilledSpan<float>(builder, points * 3U), cloud);
            samples.addColor(unfilledSpan<std::uint8_t>(builder, points * 3U), cloud.color);
            builder.addPointCloud("cloud", std::move(cloud));
        }
        const GraphicsFrame frame = std::move(builder).publish().value();
        const auto written = GraphicsSceneFileIO::writeGraphicsFrame(frame, device);
        QVERIFY2(written.success, qPrintable(written.error));
        const auto transfers = device.takeTransfers();
        for (const Payload& payload : payloads(frame))
        {
            expectedBytes.push_back(payload.bytes);
            positions.push_back(coveredPosition(transfers, payload.data, payload.bytes));
            QVERIFY(positions.back() > 0);
        }
    }

    QVERIFY(device.seek(0));
    const auto loaded = GraphicsSceneFileIO::readGraphicsFrame(device, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    const auto transfers = device.takeTransfers();
    const auto restored = payloads(loaded.frame);
    QCOMPARE(restored.size(), expectedBytes.size());
    for (std::size_t index = 0; index < restored.size(); ++index)
    {
        QCOMPARE(restored[index].bytes, expectedBytes[index]);
        QCOMPARE(coveredPosition(transfers, restored[index].data, restored[index].bytes), positions[index]);
    }
}

void GraphicsSceneFileLoaderTests::gfdHasNoFixedItemCountLimit()
{
    // The file has no limit of its own. A text can be as long as a frame permits.
    constexpr int sourceCount = 1100;
    constexpr int fieldCount = 100;
    const std::string longName(65536U, 'n');
    GraphicsFrameAssembler builder;
    CloudSamples cloud = makePointCloud();
    for (int index = 0; index < fieldCount; ++index)
        cloud.scalarFields.push_back({"field " + std::to_string(index),
                                      {float(index), float(-index)}, {}});
    cloud.addTo(builder, "cloud", longName);
    SurfaceSamples mesh = makeSurface();
    for (int index = 0; index < fieldCount; ++index)
        mesh.scalarFields.push_back({"field " + std::to_string(index),
                                     {float(index), 1.0F, 2.0F}, {}});
    mesh.addTo(builder, "surface");
    const auto root = std::make_shared<const GraphicsFrame>(std::move(builder).publish().value());
    GraphicsFrameAssembler smallBuilder;
    makePointCloud().addTo(smallBuilder, "cloud");
    const auto smallRoot = std::make_shared<const GraphicsFrame>(std::move(smallBuilder).publish().value());

    std::vector<GraphicsSceneFileSource> sources;
    for (int index = 0; index < sourceCount; ++index)
        sources.push_back({GraphicsSourceDescriptor{static_cast<std::uint32_t>(index), "source " + std::to_string(index), ""},
                           index == 0 ? root : smallRoot});
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("many.gfd"));
    const auto saved = GraphicsSceneFileIO::saveGraphicsScene(sources, path);
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileIO::loadGraphicsScene(path, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.sources.size(), std::size_t(sourceCount));
    QCOMPARE(loaded.sources.back().descriptor.id, sources.back().descriptor.id);
    const GraphicsFrame& frame = *loaded.sources.front().root;
    QVERIFY(frame.pointClouds().front().descriptor.displayName == longName);
    const auto cloudFields = cloudSamples(frame).scalarFields;
    const auto surfaceFields = surfaceSamples(frame).scalarFields;
    QCOMPARE(cloudFields.size(), std::size_t(fieldCount));
    QCOMPARE(surfaceFields.size(), std::size_t(fieldCount));
    QCOMPARE(cloudFields.back().name, std::string("field 99"));
    QCOMPARE(cloudFields.back().values[1], -99.0F);
    QCOMPARE(surfaceFields.back().values[0], 99.0F);

    // A repeated source ID is still refused.
    sources.back().descriptor.id = sources.front().descriptor.id;
    QVERIFY(!GraphicsSceneFileIO::saveGraphicsScene(sources, directory.filePath(QStringLiteral("twice.gfd"))).success);
}

void GraphicsSceneFileLoaderTests::gfdLargeFramesKeepTheirValues_data()
{
    QTest::addColumn<QString>("kind");
    QTest::newRow("127 MP range") << QStringLiteral("range");
    QTest::newRow("more than 50 million points") << QStringLiteral("points");
    QTest::newRow("more than 50 million triangles") << QStringLiteral("triangles");
    QTest::newRow("array above 2 GiB") << QStringLiteral("above 2 GiB");
}

void GraphicsSceneFileLoaderTests::gfdLargeFramesKeepTheirValues()
{
    if (qEnvironmentVariableIntValue("GRAPHICSENGINE_TEST_LARGE_MEMORY") == 0)
        QSKIP("Set GRAPHICSENGINE_TEST_LARGE_MEMORY=1; the largest row needs 5 GiB of memory and 2.2 GiB of disk.");
    QFETCH(const QString, kind);
    // The period is no divisor of a transfer length, so a misplaced part changes the values.
    constexpr std::uint32_t period = 16777213U;
    const auto numbered = [](GraphicsFrameAssembler& builder, const std::size_t count) {
        auto region = builder.reserve<float>(count).value();
        std::uint32_t next = 0U;
        for (float& sample : region)
        {
            sample = float(next);
            next = next + 1U == period ? 0U : next + 1U;
        }
        return builder.seal(std::move(region));
    };
    GraphicsFrame frame;
    {
        GraphicsFrameAssembler builder;
        if (kind == QLatin1String("range"))
        {
            RangeFrame range;
            range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
            range.width = 13376;
            range.height = 9528;
            addPlacedRange(builder, "range", range, numbered(builder, std::size_t(13376) * 9528U));
        }
        else if (kind == QLatin1String("triangles"))
        {
            const SurfaceSamples source = makeSurface();
            SurfaceMeshData mesh;
            mesh.pointCount = source.xyz.size() / 3U;
            mesh.lengthUnit = source.lengthUnit;
            GraphicsResourceSamples samples(builder, "surface", {}, mesh);
            samples.addXyz(builder.copy(source.xyz.data(), source.xyz.size()).value(), mesh);
            auto region = builder.reserve<std::uint32_t>(50000001U * std::size_t(3)).value();
            std::uint32_t state = 1U;
            for (std::uint32_t& index : region)
            {
                state = state * 1664525U + 1013904223U;
                index = (state >> 16U) % 3U;
            }
            addGraphicsTriangles(builder, "surface", {}, builder.seal(std::move(region)), mesh);
            builder.addSurface("surface", std::move(mesh));
        }
        else
        {
            const std::size_t points = kind == QLatin1String("points") ? 50000001U : 180000000U;
            PointCloudData cloud;
            cloud.pointCount = points;
            cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
            GraphicsResourceSamples samples(builder, "cloud", {}, cloud);
            samples.addXyz(numbered(builder, points * std::size_t(3)), cloud);
            builder.addPointCloud("cloud", std::move(cloud));
        }
        frame = std::move(builder).publish().value();
    }
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(frame, directory.filePath(QStringLiteral("large.gfd")));
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileIO::loadGraphicsFrame(saved.filePath, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    if (kind == QLatin1String("range"))
        QVERIFY(rangeSamples(loaded.frame).zValues == rangeSamples(frame).zValues);
    else if (kind == QLatin1String("triangles"))
    {
        const auto& expected = frame.surfaces().front().payload.triangles;
        const auto current = samplesOf(loaded.frame, loaded.frame.surfaces().front().payload.triangles);
        const auto original = samplesOf(frame, expected);
        QCOMPARE(current.size(), original.size());
        QVERIFY(std::equal(current.begin(), current.end(), original.begin()));
    }
    else
    {
        const auto& expected = frame.pointClouds().front().payload.x;
        const auto current = samplesOf(loaded.frame, loaded.frame.pointClouds().front().payload.x.samples);
        const auto original = samplesOf(frame, expected.samples);
        QCOMPARE(current.size(), original.size());
        QVERIFY(std::equal(current.begin(), current.end(), original.begin()));
    }
}

void GraphicsSceneFileLoaderTests::roundTripsGraphicsFrameCombinations_data()
{
    QTest::addColumn<int>("componentMask");
    for (int mask = 1; mask <= 15; ++mask)
    {
        QTest::newRow(qPrintable(QStringLiteral("mask-%1").arg(mask))) << mask;
    }
}

void GraphicsSceneFileLoaderTests::roundTripsGraphicsFrameCombinations()
{
    QFETCH(int, componentMask);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    GraphicsFrameAssembler builder;
    if (hasComponent(componentMask, 1))
    {
        addGraphicsImage(builder, "image", graphicsImageFromQImage(builder, makeImage()).value(), "Image");
    }
    if (hasComponent(componentMask, 2))
    {
        makeRange().addTo(builder, "range", "Range");
    }
    if (hasComponent(componentMask, 4))
    {
        makePointCloud().addTo(builder, "point-cloud", "Point Cloud");
    }
    if (hasComponent(componentMask, 8))
    {
        makeSurface().addTo(builder, "surface", "Surface");
    }
    builder.content().metadata.sourceName = "combination";
    const GraphicsFrame frame = std::move(builder).publish().value();

    const QString path = directory.filePath(QStringLiteral("frame-%1.gfd").arg(componentMask));
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(frame, path);
    QVERIFY2(saved.success, qPrintable(saved.error));

    const GraphicsFrameFileLoadResult loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(GraphicsFrameAccess::fileOrigin(loaded.frame).component, GraphicsFrameComponent::NoComponent);
    QCOMPARE(loaded.frame.hasImage(), hasComponent(componentMask, 1));
    QCOMPARE(loaded.frame.hasRangeFrame(), hasComponent(componentMask, 2));
    QCOMPARE(loaded.frame.hasPointCloud(), hasComponent(componentMask, 4));
    QCOMPARE(loaded.frame.hasSurfaceMesh(), hasComponent(componentMask, 8));
    QCOMPARE(loaded.frame.metadata().sourceName, std::string("combination"));
    if (frame.hasImage())
    {
        QVERIFY(loaded.frame.hasImage());
        QCOMPARE(loaded.frame.images().front().payload.width, frame.images().front().payload.width);
        QCOMPARE(loaded.frame.images().front().payload.height, frame.images().front().payload.height);
        QVERIFY(loaded.frame.images().front().payload.isValid());
    }
    if (frame.hasRangeFrame())
    {
        QCOMPARE(loaded.frame.ranges().front().payload.width, frame.ranges().front().payload.width);
        QCOMPARE(loaded.frame.ranges().front().payload.height, frame.ranges().front().payload.height);
        QCOMPARE(loaded.frame.ranges().front().payload.lengthUnit, frame.ranges().front().payload.lengthUnit);
        QVERIFY(rangeSamples(loaded.frame).zValues == rangeSamples(frame).zValues);
    }
    if (frame.hasPointCloud())
    {
        const auto loadedCloud = cloudSamples(loaded.frame);
        const auto originalCloud = cloudSamples(frame);
        QCOMPARE(loadedCloud.lengthUnit, originalCloud.lengthUnit);
        QVERIFY(loadedCloud.xyz == originalCloud.xyz);
    }
    if (frame.hasSurfaceMesh())
    {
        const auto loadedSurface = surfaceSamples(loaded.frame);
        const auto originalSurface = surfaceSamples(frame);
        QCOMPARE(loadedSurface.lengthUnit, originalSurface.lengthUnit);
        QVERIFY(loadedSurface.xyz == originalSurface.xyz);
        QVERIFY(loadedSurface.triangles == originalSurface.triangles);
    }
}

void GraphicsSceneFileLoaderTests::roundTripsNativeMono16Image()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    const std::array<std::uint16_t, 4> values{16U, 32U, 48U, 64U};
    GraphicsFrameBuilder builder;
    builder.addImage("image", GraphicsImageSource{values.data(), 2, 2, GraphicsPixelFormat::Mono16, 4,
                                                  sizeof(values), 12U}, "Image");
    const GraphicsFrame frame = std::move(builder).publish().value();
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(
        frame, directory.filePath(QStringLiteral("mono16.gfd")));
    QVERIFY2(saved.success, qPrintable(saved.error));

    const GraphicsFrameFileLoadResult loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY(loaded.succeeded());
    QVERIFY(loaded.frame.hasImage());
    const GraphicsImageHandle image = imageHandle(loaded.frame);
    QCOMPARE(imageFormat(image), GraphicsPixelFormat::Mono16);
    QCOMPARE(image->significantBits, std::uint8_t(12));
    const GraphicsImageReader reader(image);
    QCOMPARE(reader.stride, 4);
    const auto* loadedSamples = reinterpret_cast<const std::uint16_t*>(reader.data());
    QCOMPARE(loadedSamples[0], std::uint16_t(16));
    QCOMPARE(loadedSamples[3], std::uint16_t(64));
}

void GraphicsSceneFileLoaderTests::keepsRangeWithoutDerivedGeometry()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    GraphicsFrameAssembler builder;
    makeRange().addTo(builder, "range", "Range");
    const GraphicsFrame frame = std::move(builder).publish().value();

    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(
        frame, directory.filePath(QStringLiteral("range-only.gfd")));
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY(loaded.succeeded());
    QVERIFY(loaded.frame.hasRangeFrame());
    QVERIFY(!loaded.frame.hasPointCloud());
    QVERIFY(!loaded.frame.hasSurfaceMesh());
    QVERIFY(!loaded.frame.hasImage());
}

void GraphicsSceneFileLoaderTests::multiSourceGfdRoundTripsOriginalIdentities()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    // Two sources that share every resource ID and differ in pixels and metadata.
    const auto makeRoot = [](const int value, const char* frameId, const std::uint64_t frameIndex)
    {
        GraphicsFrameAssembler builder;
        QImage image(2, 2, QImage::Format_RGB888);
        image.fill(QColor(value, 0, 0));
        addGraphicsImage(builder, "image", graphicsImageFromQImage(builder, image).value(), "Image");
        builder.content().metadata.frameId = frameId;
        builder.content().metadata.frameIndex = frameIndex;
        return std::make_shared<const GraphicsFrame>(std::move(builder).publish().value());
    };
    std::vector<GraphicsSceneFileSource> sources;
    sources.push_back({GraphicsSourceDescriptor{5U, "left", "Left"}, makeRoot(40, "frame-left", 11U)});
    sources.push_back({GraphicsSourceDescriptor{9U, "right", "Right"}, makeRoot(200, "frame-right", 22U)});

    const QString path = directory.filePath(QStringLiteral("scene.gfd"));
    const auto saved = GraphicsSceneFileIO::saveGraphicsScene(sources, path);
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileIO::loadGraphicsScene(path, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.kind, GraphicsSceneFileKind::GraphicsFrameFile);
    QCOMPARE(loaded.sources.size(), std::size_t(2));
    for (std::size_t index = 0; index < sources.size(); ++index)
    {
        const GraphicsSceneFileSource& original = sources[index];
        const GraphicsSceneFileSource& restored = loaded.sources[index];
        QCOMPARE(restored.descriptor.id, original.descriptor.id);
        QCOMPARE(restored.descriptor.displayName, original.descriptor.displayName);
        QCOMPARE(restored.descriptor.index, original.descriptor.index);
        QVERIFY(restored.root != nullptr);
        QCOMPARE(restored.root->metadata().frameId, original.root->metadata().frameId);
        QCOMPARE(restored.root->metadata().frameIndex, original.root->metadata().frameIndex);
        QVERIFY(GraphicsFrameAccess::fileOrigin(*restored.root).loaded);
        QCOMPARE(restored.root->images().size(), std::size_t(1));
        // Resource IDs are never rewritten and each source keeps its own samples.
        QCOMPARE(restored.root->images().front().descriptor.id, std::string("image"));
        QVERIFY(sameSpan(imageBytes(*restored.root), imageBytes(*original.root)));
    }
    QVERIFY(!sameSpan(imageBytes(*loaded.sources[0].root),
                      imageBytes(*loaded.sources[1].root)));

    // A frame-level reader refuses a scene of several sources instead of picking one.
    const auto asFrame = GraphicsSceneFileIO::loadGraphicsFrame(path, GraphicsFrameContext::local());
    QVERIFY(!asFrame.succeeded());
    QCOMPARE(asFrame.error, GraphicsSceneFileError::UnsupportedScope);
}

void GraphicsSceneFileLoaderTests::gfdForeignVersionIsRefusedWithReason()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString running = fileVersionString(kFileVersionMajor, kFileVersionMinor, kFileVersionPatch);
    const auto writeHeader = [&directory](const QString& name, const quint16 major, const quint16 minor,
                                          const quint16 patch, const quint32 count)
    {
        const QString path = directory.filePath(name);
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly)) return QString();
        QDataStream stream(&file);
        stream.setVersion(QDataStream::Qt_6_4);
        stream.setByteOrder(QDataStream::LittleEndian);
        const char magic[] = {'G', 'F', 'R', '2', '\0'};
        stream.writeRawData(magic, 5);
        stream << major << minor << patch << count;
        file.close();
        return path;
    };
    const auto writeBytes = [&directory](const QString& name, const QByteArray& bytes)
    {
        const QString path = directory.filePath(name);
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) return QString();
        file.close();
        return path;
    };
    const auto headerWith = [](const quint16 major, const quint16 minor, const quint16 patch)
    {
        QByteArray bytes;
        QDataStream stream(&bytes, QIODevice::WriteOnly);
        stream.setByteOrder(QDataStream::LittleEndian);
        const char magic[] = {'G', 'F', 'R', '2', '\0'};
        stream.writeRawData(magic, 5);
        stream << major << minor << patch;
        return bytes;
    };
    // A refused file fails before allocation and names everything in required.
    const auto refusedWith = [&](const QString& path, const QStringList& required)
    {
        const auto result = GraphicsSceneFileIO::loadGraphicsScene(path, GraphicsFrameContext::local());
        bool ok = !result.succeeded() && result.error == GraphicsSceneFileError::DecodeFailed && result.sources.empty();
        for (const QString& text : required)
        {
            ok = ok && result.diagnostic.contains(text);
        }
        if (!ok)
        {
            qWarning("version refusal mismatch: %s", qPrintable(result.diagnostic));
        }
        return ok;
    };

    // Altering any one component above the running version refuses the file as
    // needing a newer GraphicsEngine, naming both versions.
    for (const auto& variant : {std::tuple{static_cast<quint16>(kFileVersionMajor + 1), kFileVersionMinor, kFileVersionPatch},
                                std::tuple{kFileVersionMajor, static_cast<quint16>(kFileVersionMinor + 1), kFileVersionPatch},
                                std::tuple{kFileVersionMajor, kFileVersionMinor, static_cast<quint16>(kFileVersionPatch + 1)}})
    {
        const QString path = writeHeader(QStringLiteral("newer-%1-%2-%3.gfd")
                                             .arg(std::get<0>(variant)).arg(std::get<1>(variant)).arg(std::get<2>(variant)),
                                         std::get<0>(variant), std::get<1>(variant), std::get<2>(variant), 1U);
        QVERIFY(!path.isEmpty());
        QVERIFY(refusedWith(path, {fileVersionString(std::get<0>(variant), std::get<1>(variant), std::get<2>(variant)), running,
                                   QStringLiteral("newer")}));
    }

    // The running version passes the version gate and fails only at the missing first source record.
    {
        const QString path = writeHeader(QStringLiteral("accepted.gfd"), kFileVersionMajor, kFileVersionMinor,
                                         kFileVersionPatch, 1U);
        QVERIFY(!path.isEmpty());
        const auto result = GraphicsSceneFileIO::loadGraphicsScene(path, GraphicsFrameContext::local());
        QVERIFY(!result.succeeded());
        QCOMPARE(result.error, GraphicsSceneFileError::DecodeFailed);
        QVERIFY2(result.diagnostic.contains(QStringLiteral("descriptor")), qPrintable(result.diagnostic));
        QVERIFY(result.sources.empty());
    }

    // Truncated headers carry no complete version triplet.
    for (const QByteArray& bytes : {QByteArray("GFR2\0", 5), headerWith(kFileVersionMajor, 0, 0).left(7),
                                    headerWith(kFileVersionMajor, kFileVersionMinor, kFileVersionPatch).left(10)})
    {
        const QString path = writeBytes(QStringLiteral("truncated-%1.gfd").arg(bytes.size()), bytes);
        QVERIFY(!path.isEmpty());
        QVERIFY(refusedWith(path, {running}));
    }

    // An empty scene is refused by its source count.
    {
        const QString path = writeHeader(QStringLiteral("count-0.gfd"),
                                         kFileVersionMajor, kFileVersionMinor, kFileVersionPatch, 0U);
        QVERIFY(!path.isEmpty());
        const auto invalid = GraphicsSceneFileIO::loadGraphicsScene(path, GraphicsFrameContext::local());
        QVERIFY(!invalid.succeeded());
        QCOMPARE(invalid.error, GraphicsSceneFileError::DecodeFailed);
        QVERIFY2(invalid.diagnostic.contains(QStringLiteral("source count")), qPrintable(invalid.diagnostic));
        QVERIFY(invalid.sources.empty());
    }
}

void GraphicsSceneFileLoaderTests::gfdCoordinateUnitsRoundTripThroughFileAndBorrowedBuffer()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    for (const GraphicsLengthUnit unit : {GraphicsLengthUnit::Millimeter, GraphicsLengthUnit::Micrometer,
                                          GraphicsLengthUnit::Nanometer, GraphicsLengthUnit::Unspecified})
    {
        GraphicsFrameAssembler builder;
        CloudSamples cloud = makePointCloud();
        cloud.lengthUnit = unit;
        cloud.addTo(builder, "cloud", "Cloud");
        SurfaceSamples mesh = makeSurface();
        mesh.lengthUnit = unit;
        mesh.addTo(builder, "surface", "Surface");
        const GraphicsFrame frame = std::move(builder).publish().value();

        const QString path = directory.filePath(QStringLiteral("units-%1.gfd").arg(static_cast<int>(unit)));
        const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(frame, path);
        QVERIFY2(saved.success, qPrintable(saved.error));
        const auto loaded = GraphicsSceneFileIO::loadGraphicsFrame(path, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        QVERIFY(loaded.frame.pointClouds().front().payload.lengthUnit == unit);
        QVERIFY(loaded.frame.surfaces().front().payload.lengthUnit == unit);

        QByteArray encoded;
        QBuffer output(&encoded);
        QVERIFY(output.open(QIODevice::WriteOnly));
        QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame, output).success);
        output.close();
        auto owner = std::make_shared<QByteArray>(encoded);
        auto span = QByteArray::fromRawData(owner->constData(), encoded.size());
        QBuffer input(&span);
        QVERIFY(input.open(QIODevice::ReadOnly));
        const auto borrowed = GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local(), owner);
        QVERIFY2(borrowed.succeeded(), qPrintable(borrowed.diagnostic));
        QVERIFY(borrowed.frame.pointClouds().front().payload.lengthUnit == unit);
        QVERIFY(borrowed.frame.surfaces().front().payload.lengthUnit == unit);
    }
}

void GraphicsSceneFileLoaderTests::gfdAffineRangeRoundTrip()
{
    GraphicsFrameBuilder builder;
    auto range = builder.addRange("affine", 3, 2);
    QVERIFY(range);
    range->lengthUnit = GraphicsLengthUnit::Unspecified;
    range->xyCoordinateMode = RangeFrameXYCoordinateMode::AffinePhysical;
    range->xOffset = 17.000000125; range->yOffset = -6.25;
    range->xScale = 0.0; range->yScale = 0.0;
    range->xRowStep = -1.5; range->yColumnStep = 0.25;
    constexpr std::array<float, 6> heights{10, 11, 12, 13, 14, 15};
    constexpr std::array<float, 6> intensity{20, 22, 24, 26, 28, 30};
    range.addZ(heights.data());
    range.addIntensity(intensity.data());
    const auto source = std::move(builder).publish();
    QVERIFY(source);
    const auto check = [&](const GraphicsFrame& frame) {
        QVERIFY(frame.hasRangeFrame());
        const auto payload = rangeSamples(frame);
        QCOMPARE(payload.lengthUnit, GraphicsLengthUnit::Unspecified);
        QCOMPARE(payload.xyCoordinateMode, RangeFrameXYCoordinateMode::AffinePhysical);
        QVERIFY(payload.isValid() && payload.hasAffinePhysicalXY());
        QCOMPARE(payload.xOffset, 17.000000125);
        QCOMPARE(payload.yOffset, -6.25);
        QCOMPARE(payload.xScale, 0.0);
        QCOMPARE(payload.yScale, 0.0);
        QCOMPARE(payload.xRowStep, -1.5);
        QCOMPARE(payload.yColumnStep, 0.25);
        QVERIFY(payload.xValues.empty() && payload.yValues.empty());
        const auto reader = openedRange(frame);
        const auto first = xyOf(reader, 0U, GraphicsLengthUnit::Unspecified);
        const auto last = xyOf(reader, 5U, GraphicsLengthUnit::Unspecified);
        QVERIFY(first[0] == 17.000000125 && first[1] == -6.25);
        QVERIFY(last[0] == 17.000000125 - 1.5 && last[1] == -5.75);
        QCOMPARE(payload.zValues[5], 15.F);
        QCOMPARE(payload.intensityValues[5], 30.F);
    };
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(source.value(), directory.filePath("affine.gfd"));
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileIO::loadGraphicsFrame(saved.filePath, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    check(loaded.frame);

    QByteArray encoded;
    QBuffer output(&encoded);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(source.value(), output).success);
    output.close();
    auto owner = std::make_shared<QByteArray>(encoded);
    auto span = QByteArray::fromRawData(owner->constData(), encoded.size());
    QBuffer input(&span);
    QVERIFY(input.open(QIODevice::ReadOnly));
    const auto borrowed = GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local(), owner);
    QVERIFY2(borrowed.succeeded(), qPrintable(borrowed.diagnostic));
    check(borrowed.frame);
}

void GraphicsSceneFileLoaderTests::builderPointScalarFieldsRoundTripThroughGfd()
{
    GraphicsFrameBuilder builder;
    const auto cloud = builder.addPointCloud("cloud",3U,"Measured cloud");
    const MeasurementFieldDescriptor intensity{"geometry.i","Intensity","ADU",MeasurementValueDomain::Native,
                                              MeasurementSampleKind::Point,16};
    const MeasurementFieldDescriptor confidence{"geometry.c","Confidence","%",MeasurementValueDomain::Decoded,
                                               MeasurementSampleKind::Point,32};
    const auto xyzSamples = cloud.addXyz<float>();
    const auto rgbSamples = cloud.addColor<std::uint8_t>();
    const auto intensitySamples = cloud.addScalarField<float>("Intensity",intensity);
    const auto confidenceSamples = cloud.addScalarField<float>("Confidence",confidence);
    const std::array<float,9> xyz{1.f,2.f,3.f,4.f,5.f,6.f,7.f,8.f,9.f};
    const std::array<std::uint8_t,9> rgb{1,2,3,4,5,6,7,8,9};
    const std::array<float,3> i{4.f,5.f,6.f}, c{.25f,.5f,.75f};
    QVERIFY(xyzSamples.data() && rgbSamples.data() && intensitySamples.data() && confidenceSamples.data());
    std::copy(xyz.begin(),xyz.end(),xyzSamples.data());
    std::copy(rgb.begin(),rgb.end(),rgbSamples.data());
    std::copy(i.begin(),i.end(),intensitySamples.data());
    std::copy(c.begin(),c.end(),confidenceSamples.data());
    auto result=builder.publish();
    QVERIFY(result);
    const GraphicsFrame frame=std::move(result).value();
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path=directory.filePath(QStringLiteral("fields.gfd"));
    const auto saved=GraphicsSceneFileIO::saveGraphicsFrame(frame,path);
    QVERIFY2(saved.success,qPrintable(saved.error));
    auto context=GraphicsFrameContext::local();
    const auto opened=configuredGraphicsViewerFileService()->load(path,context);
    QVERIFY2(opened.succeeded(),qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(),std::size_t{1});
    const auto& reloaded=opened.sources.front().root->pointClouds();
    QCOMPARE(reloaded.size(),std::size_t{1});
    QCOMPARE(reloaded[0].descriptor.id,std::string("cloud"));
    QCOMPARE(reloaded[0].descriptor.displayName,std::string("Measured cloud"));
    const auto actual=cloudSamples(*opened.sources.front().root);
    const auto original=cloudSamples(frame);
    QVERIFY(actual.xyz==original.xyz && actual.rgb==original.rgb);
    QCOMPARE(actual.scalarFields.size(),std::size_t{2});
    for (std::size_t index=0;index<2;++index) {
        const auto& decoded=actual.scalarFields[index];
        const auto& expected=original.scalarFields[index];
        QCOMPARE(decoded.name,expected.name);
        QVERIFY(decoded.values==expected.values);
        QCOMPARE(decoded.descriptor.id,expected.descriptor.id);
        QCOMPARE(decoded.descriptor.displayName,expected.descriptor.displayName);
        QCOMPARE(decoded.descriptor.unitSymbol,expected.descriptor.unitSymbol);
        QCOMPARE(decoded.descriptor.domain,expected.descriptor.domain);
        QCOMPARE(decoded.descriptor.sampleKind,expected.descriptor.sampleKind);
        QCOMPARE(decoded.descriptor.bitsPerSample,expected.descriptor.bitsPerSample);
    }
}

void GraphicsSceneFileLoaderTests::gfdInvalidCoordinateUnitByteIsRefused()
{
    const auto encodeWithUnit = [](const GraphicsLengthUnit unit, const bool surface)
    {
        GraphicsFrameAssembler builder;
        if (surface)
        {
            SurfaceSamples mesh = makeSurface();
            mesh.lengthUnit = unit;
            mesh.addTo(builder, "surface", "Surface");
        }
        else
        {
            CloudSamples cloud = makePointCloud();
            cloud.lengthUnit = unit;
            cloud.addTo(builder, "cloud", "Cloud");
        }
        const GraphicsFrame frame = std::move(builder).publish().value();
        QByteArray encoded;
        QBuffer output(&encoded);
        if (!output.open(QIODevice::WriteOnly) || !GraphicsSceneFileIO::writeGraphicsFrame(frame, output).success)
        {
            return QByteArray();
        }
        output.close();
        return encoded;
    };
    for (const bool surface : {false, true})
    {
        const QByteArray micrometer = encodeWithUnit(GraphicsLengthUnit::Micrometer, surface);
        const QByteArray nanometer = encodeWithUnit(GraphicsLengthUnit::Nanometer, surface);
        QVERIFY(!micrometer.isEmpty());
        QCOMPARE(micrometer.size(), nanometer.size());
        // The unit is the only byte that changes between the two encodings.
        qsizetype differing = -1;
        int differences = 0;
        for (qsizetype index = 0; index < micrometer.size(); ++index)
        {
            if (micrometer[index] != nanometer[index])
            {
                differing = index;
                ++differences;
            }
        }
        QCOMPARE(differences, 1);
        QByteArray corrupted = micrometer;
        corrupted[differing] = static_cast<char>(200);
        QBuffer input(&corrupted);
        QVERIFY(input.open(QIODevice::ReadOnly));
        const auto loaded = GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local());
        QVERIFY(!loaded.succeeded());
        QCOMPARE(loaded.error, GraphicsSceneFileError::InvalidData);
    }
}

void GraphicsSceneFileLoaderTests::gfdStoresEveryFrameThatCanBePublished_data()
{
    QTest::addColumn<QString>("field");
    for (const char* const field : {"none", "range unit", "range xy mode", "wrapping range xy mode",
                                    "field domain", "field sample kind", "image color"})
    {
        QTest::newRow(field) << QString::fromLatin1(field);
    }
}

void GraphicsSceneFileLoaderTests::gfdStoresEveryFrameThatCanBePublished()
{
    QFETCH(const QString, field);
    GraphicsFrameAssembler builder;
    RangeSamples range = makeRange();
    if (field == QLatin1String("range unit")) range.lengthUnit = static_cast<GraphicsLengthUnit>(200);
    if (field == QLatin1String("range xy mode"))
        range.xyCoordinateMode = static_cast<RangeFrameXYCoordinateMode>(200);
    // 256 becomes 0 in the stored byte and would load as another mode.
    if (field == QLatin1String("wrapping range xy mode"))
        range.xyCoordinateMode = static_cast<RangeFrameXYCoordinateMode>(256);
    if (field == QLatin1String("field domain"))
        range.rangeField.domain = static_cast<MeasurementValueDomain>(200);
    if (field == QLatin1String("field sample kind"))
        range.rangeField.sampleKind = static_cast<MeasurementSampleKind>(200);
    range.addTo(builder, "range", "Range");
    addGraphicsImage(builder, "image", graphicsImageFromQImage(builder, makeImage()).value(), "Image");
    if (field == QLatin1String("image color"))
        builder.content().images.back().payload.color.matrix = static_cast<GraphicsColorMatrix>(200);
    const auto published = std::move(builder).publish();
    // What this version does not know about colors and fields does not change how samples are read.
    const bool valid = QStringList{"none", "field domain", "field sample kind", "image color"}.contains(field);
    QCOMPARE(published.hasValue(), valid);
    QCOMPARE(published.reason().empty(), valid);
    if (!valid) return;

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("scene.gfd"));
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(published.value(), path);
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileIO::loadGraphicsFrame(path, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    const RangeFrame& before = published.value().ranges()[0].payload;
    const RangeFrame& after = loaded.frame.ranges()[0].payload;
    QVERIFY(after.rangeField.domain == before.rangeField.domain);
    QVERIFY(after.rangeField.sampleKind == before.rangeField.sampleKind);
    QVERIFY(loaded.frame.images()[0].payload.color.matrix == published.value().images()[0].payload.color.matrix);
}

void GraphicsSceneFileLoaderTests::gfdGoldenSceneLoadsLiteralContent()
{
    // Every version from 1.0.0 must keep reading this layout, so the expected
    // content stays literal and never follows the running version.
    const auto loaded = GraphicsSceneFileIO::loadGraphicsFrame(
        QStringLiteral(GFD_GOLDEN_PATH), GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));

    const auto range = rangeSamples(loaded.frame);
    QCOMPARE(range.width, 2);
    QCOMPARE(range.height, 2);
    QVERIFY(range.lengthUnit == GraphicsLengthUnit::Micrometer);
    QVERIFY(range.zValues == std::vector<float>({1.0F, 2.0F, 3.0F, 4.0F}));

    const CloudSamples cloud = cloudSamples(loaded.frame);
    QVERIFY(cloud.lengthUnit == GraphicsLengthUnit::Micrometer);
    QVERIFY(cloud.xyz == std::vector<float>({0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F}));

    const SurfaceSamples surface = surfaceSamples(loaded.frame);
    QVERIFY(surface.lengthUnit == GraphicsLengthUnit::Nanometer);
    QVERIFY(surface.xyz == std::vector<float>({0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F}));
    QVERIFY(surface.triangles == std::vector<std::uint32_t>({0U, 1U, 2U}));
    QCOMPARE(surface.scalarFields.size(), std::size_t{1});
    QCOMPARE(surface.scalarFields.front().name, std::string("Height"));
    QVERIFY(surface.scalarFields.front().values == std::vector<float>({5.0F, 6.0F, 7.0F}));

    const GraphicsImageHandle image = imageHandle(loaded.frame);
    QCOMPARE(image->width, 2);
    QCOMPARE(image->height, 2);
    const GraphicsImageReader reader(image);
    QCOMPARE(reader.stride, 8);
    const auto bytes = imageBytes(image);
    QCOMPARE(bytes.size(), std::size_t(16));
    QCOMPARE(bytes.data()[0], std::uint8_t{255});
    QCOMPARE(bytes.data()[1], std::uint8_t{0});
    QCOMPARE(bytes.data()[8], std::uint8_t{255});

    GraphicsCaptureInfo capture;
    GraphicsCaptureFixture::fill(capture, 7U);
    QVERIFY(GraphicsCaptureFixture::same(loaded.frame.images().front().descriptor.capture, capture));
    QVERIFY(GraphicsCaptureFixture::same(loaded.frame.ranges().front().descriptor.capture, GraphicsCaptureInfo{}));
    QCOMPARE(loaded.frame.metadata().attributes.size(), std::size_t(1));
    QCOMPARE(loaded.frame.metadata().attributes[0].name, std::string("Station"));
    QCOMPARE(loaded.frame.metadata().attributes[0].integer, std::int64_t{7});
}

void GraphicsSceneFileLoaderTests::gfdCalibratedImageGoldenAndRoundTrip()
{
    // Independently authored literal GFR3 scene. Its four image resources share one original;
    // different coordinate mappings and the no-grid view leave those bytes unchanged.
    const QString path = QStringLiteral(GFD_PLANAR_GOLDEN_PATH);
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.read(5), QByteArray("GFR3\0", 5));
    file.close();
    const auto loaded = GraphicsSceneFileIO::loadGraphicsFrame(path, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    const auto verify = [](const GraphicsFrame& frame) {
        QCOMPARE(frame.images().size(),std::size_t(4));
        QCOMPARE(frame.sourceComponents().size(),std::size_t(1));
        const std::vector<std::uint8_t> expected{17,0,0xee,99,201,0xab};
        const auto& samples=frame.sourceComponents().front().payload.partBytes[0];
        QCOMPARE(samples.size(),expected.size());
        QVERIFY(std::equal(expected.begin(),expected.end(),samples.begin()));
        const std::array<GraphicsPlanarGrid,3> grids{{
            {{10,-5},{.02,.01},{-.01,.03},GraphicsLengthUnit::Millimeter},
            {{20,30},{-2,1},{1,3},GraphicsLengthUnit::Micrometer},
            {{0,0},{4,0},{0,8},GraphicsLengthUnit::Nanometer}}};
        const std::array<std::string_view,4> ids{"mm","um","nm","pixels"};
        const std::array<std::string_view,3> refs{"stage-A","stage-B",""};
        for (std::size_t i=0; i<ids.size(); ++i)
        {
            const auto& image=frame.images()[i];
            QVERIFY(image.descriptor.id==ids[i]);
            QCOMPARE(image.payload.channels[0].componentId,std::string("native"));
            const auto reader=frame.read(image.payload.channels[0]);
            QVERIFY(reader.value(0,0)==17.0 && reader.value(1,0)==0.0 && reader.value(1,1)==201.0);
            if (i==3)
            {
                QVERIFY(!effectiveImageGrid(frame,ids[i]) && image.payload.physicalGridReferenceId.empty());
                continue;
            }
            const auto grid=effectiveImageGrid(frame,ids[i]);
            QVERIFY(grid && grid->provenance==GraphicsImageGridProvenance::ExplicitImage && grid->referenceId==refs[i]);
            QVERIFY(grid->grid.origin==grids[i].origin && grid->grid.columnStep==grids[i].columnStep
                && grid->grid.rowStep==grids[i].rowStep && grid->grid.lengthUnit==grids[i].lengthUnit);
        }
        const auto coverage=frame.imageRasterCoverage("mm");
        QVERIFY(coverage && graphicsRasterCoverageAt(coverage->report->coverage,1,0)==GraphicsRasterSampleCoverage::Measured);
        QVERIFY(!frame.imageRasterCoverage("um"));
    };
    verify(loaded.frame);
    // Same complete ordinary GFR3 scene and sample arrays, varying only the typed unit fact.
    // An unknown unrelated tag also exercises an absent unit without changing record framing.
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray literal=file.readAll();
    file.close();
    const QByteArray mmUnit=QByteArray::fromHex("040000001000000001000000080000000100000000000000");
    QCOMPARE(literal.count(mmUnit),1);
    const auto unitAt=literal.indexOf(mmUnit);
    for (const int code : {0,4,-1})
    {
        QByteArray declared=literal;
        if (code<0) declared[unitAt]=char(26); // Unknown tag in place of unit, not a measurement.
        else declared[unitAt+16]=char(code);
        QBuffer input(&declared);
        QVERIFY(input.open(QIODevice::ReadOnly));
        const auto rejected=GraphicsSceneFileIO::readGraphicsFrame(input,GraphicsFrameContext::local());
        QVERIFY(!rejected.succeeded());
    }

    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const auto saved=GraphicsSceneFileIO::saveGraphicsFrame(loaded.frame,temp.filePath("calibrated.gfd"));
    QVERIFY2(saved.success,qPrintable(saved.error));
    const auto reopened=GraphicsSceneFileIO::loadGraphicsFrame(saved.filePath,GraphicsFrameContext::local());
    QVERIFY2(reopened.succeeded(),qPrintable(reopened.diagnostic));
    verify(reopened.frame);
    // Absence of coverage uses the existing GFR2 envelope; an additive image record does not force a new container.
    const std::uint8_t pixels[]{0,17};
    GraphicsFrameBuilder builder;
    builder.addImage("ordinary",{pixels,2,1,GraphicsPixelFormat::Mono8})
        .setPhysicalGrid({{0,0},{.02,0},{0,.02},GraphicsLengthUnit::Millimeter});
    const auto ordinary=builder.publish().value();
    const auto standalone=GraphicsSceneFileIO::saveGraphicsFrame(ordinary,temp.filePath("ordinary.gfd"));
    QVERIFY2(standalone.success,qPrintable(standalone.error));
    QFile oldEnvelope(standalone.filePath);
    QVERIFY(oldEnvelope.open(QIODevice::ReadOnly));
    QCOMPARE(oldEnvelope.read(5),QByteArray("GFR2\0",5));
    oldEnvelope.close();
    const auto oldReopened=GraphicsSceneFileIO::loadGraphicsFrame(standalone.filePath,GraphicsFrameContext::local());
    QVERIFY2(oldReopened.succeeded(),qPrintable(oldReopened.diagnostic));
    QVERIFY(oldReopened.frame.firstImage()->payload.physicalGrid);
    QCOMPARE(oldReopened.frame.firstImage()->payload.physicalGrid->lengthUnit,GraphicsLengthUnit::Millimeter);
}

void GraphicsSceneFileLoaderTests::gfdNamesTheChannelsOfAFormatThatItsWriterDidNotKnow()
{
    const auto unknown = static_cast<GraphicsPixelFormat>(0x0220FFFFU);
    const std::uint32_t pixel = 100U | 500U << 10U | 900U << 20U;
    GraphicsFrameBuilder builder;
    (void)builder.addImage("image", {&pixel, 1, 1, unknown});
    const auto frame = builder.publish().value();
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(frame, temp.filePath("unknown.gfd"));
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto kept = GraphicsSceneFileIO::loadGraphicsFrame(saved.filePath, GraphicsFrameContext::local());
    QVERIFY2(kept.succeeded(), qPrintable(kept.diagnostic));
    QVERIFY(kept.frame.firstImage()->payload.channelsUnknown);

    // The same file for a reader that knows the format: only the code differs.
    QFile file(saved.filePath);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QByteArray bytes = file.readAll();
    file.close();
    const QByteArray code = QByteArray::fromHex("ffff200200000000");
    QCOMPARE(bytes.count(code), 1);
    bytes.replace(code, QByteArray::fromHex("1d00200200000000"));
    QBuffer input(&bytes);
    QVERIFY(input.open(QIODevice::ReadOnly));
    const auto later = GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local());
    QVERIFY2(later.succeeded(), qPrintable(later.diagnostic));
    const auto& image = later.frame.firstImage()->payload;
    QVERIFY(!image.channelsUnknown && !image.channels[3]);
    QVERIFY(later.frame.read(image.channels[0]).value(0, 0) == 100.0);
    QVERIFY(later.frame.read(image.channels[1]).value(0, 0) == 500.0);
    QVERIFY(later.frame.read(image.channels[2]).value(0, 0) == 900.0);
}

void GraphicsSceneFileLoaderTests::gfdExtendedGoldenSceneLoadsLiteralContent()
{
    // This committed GFR3 fixture is a 1.0 witness, not an output regenerated
    // by the test. Keep these expectations literal across later file versions.
    const QString path = QStringLiteral(GFD_EXTENDED_GOLDEN_PATH);
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.read(5), QByteArray("GFR3\0", 5));
    file.close();
    const auto loaded = GraphicsSceneFileIO::loadGraphicsFrame(path, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    const GraphicsFrame& frame = loaded.frame;
    QVERIFY(frame.isValid());

    QCOMPARE(frame.ranges().size(), std::size_t(1));
    const auto& range = frame.ranges().front();
    QCOMPARE(range.descriptor.id, std::string("affine"));
    QCOMPARE(range.payload.width, 2);
    QCOMPARE(range.payload.height, 2);
    QCOMPARE(range.payload.lengthUnit, GraphicsLengthUnit::Micrometer);
    QCOMPARE(range.payload.xyCoordinateMode, RangeFrameXYCoordinateMode::AffinePhysical);
    QCOMPARE(range.payload.xScale, 2.0);
    QCOMPARE(range.payload.yScale, 3.0);
    QCOMPARE(range.payload.xOffset, 10.0);
    QCOMPARE(range.payload.yOffset, -5.0);
    QCOMPARE(range.payload.xRowStep, 0.5);
    QCOMPARE(range.payload.yColumnStep, 0.25);
    QCOMPARE(range.payload.rangeField.domain, MeasurementValueDomain::Calibrated);
    const GraphicsRangeHandle rangeHandle(frame, range);
    const GraphicsRangeReader geometry(rangeHandle);
    const auto xy = geometry.physicalXY(1, 1, GraphicsLengthUnit::Micrometer);
    QCOMPARE(xy.x, 12.5);
    QCOMPARE(xy.y, -1.75);

    const auto heights = frame.read(range.payload.z);
    QVERIFY(heights);
    QCOMPARE(heights.samples().channel().type, GraphicsSampleType::Float);
    QCOMPARE(heights.samples().channel().bits, std::uint8_t(64));
    QVERIFY(heights.samples().exactValue(0, 0) == GraphicsNumber(0.0));
    QVERIFY(heights.samples().exactValue(1, 0) == GraphicsNumber(1.25));
    QVERIFY(heights.samples().exactValue(0, 1) == GraphicsNumber(2.5));
    QVERIFY(heights.samples().exactValue(1, 1) == GraphicsNumber(4.0));
    QVERIFY(heights.physical(0, 0) == 0.0);
    QVERIFY(!heights.physical(1, 0));
    QVERIFY(heights.physical(0, 1) == 2.5 && heights.physical(1, 1) == 4.0);

    const auto* declared = sourceComponentOf(frame, "declared-counts");
    QVERIFY(declared);
    QVERIFY(!declared->payload.layout.format);
    QVERIFY(declared->payload.layout.extent);
    QCOMPARE(declared->payload.layout.extent->width, std::uint64_t(2));
    QVERIFY(declared->payload.layout.extent->height == 2U);
    QCOMPARE(declared->payload.layout.channels.size(), std::size_t(1));
    const auto& channel = declared->payload.layout.channels.front();
    QCOMPARE(channel.role, GraphicsChannelRole::Intensity);
    QCOMPARE(channel.type, GraphicsSampleType::Unsigned);
    QCOMPARE(channel.bits, std::uint8_t(64));
    QVERIFY(channel.position);
    QCOMPARE(channel.position->part, 0U);
    QCOMPARE(channel.position->groupStepBits, std::uint64_t(64));
    QCOMPARE(channel.position->rowStepBits, std::int64_t(128));
    QCOMPARE(channel.position->wordBits, std::uint8_t(64));
    QCOMPARE(channel.position->byteOrder, GraphicsSampleByteOrder::LittleEndian);
    QCOMPARE(range.payload.intensity.samples.componentId, std::string("declared-counts"));
    QCOMPARE(range.payload.intensity.samples.channel, 0U);
    constexpr auto invalid = std::numeric_limits<std::uint64_t>::max();
    QVERIFY(range.payload.intensity.invalidValue == invalid);
    const auto intensity = frame.read(range.payload.intensity);
    QVERIFY(intensity);
    QVERIFY(intensity.samples().exactValue(0, 0) == GraphicsNumber(invalid));
    QVERIFY(intensity.samples().exactValue(1, 0) == GraphicsNumber(invalid - 1U));
    QVERIFY(intensity.samples().exactValue(0, 1) == GraphicsNumber(std::uint64_t(9007199254740993ULL)));
    QVERIFY(intensity.samples().exactValue(1, 1) == GraphicsNumber(std::uint64_t(0)));
    QVERIFY(!intensity.physical(0, 0));
    QVERIFY(intensity.physical(1, 0) && intensity.physical(0, 1));
    QVERIFY(intensity.physical(1, 1) == 0.0);

    const auto* original = sourceComponentOf(frame, "planar");
    QVERIFY(original);
    const auto& source = original->payload;
    QVERIFY(source.layout.format);
    QCOMPARE(source.layout.format->authority, std::string(GraphicsFormatAuthority::Pfnc));
    QCOMPARE(source.layout.format->code, std::uint64_t(0x02180021U));
    QCOMPARE(source.layout.parts.size(), std::size_t(3));
    QCOMPARE(source.partBytes.size(), std::size_t(3));
    const std::array<std::uint64_t, 3> partCodes{0x010800C9U, 0x010800CDU, 0x010800D1U};
    const std::array<std::uint64_t, 3> rowStrideBits{40, 32, 48};
    for (std::size_t i = 0; i < partCodes.size(); ++i)
    {
        QVERIFY(source.layout.parts[i].format && source.layout.parts[i].raster);
        QCOMPARE(source.layout.parts[i].format->code, partCodes[i]);
        QVERIFY(source.layout.parts[i].raster->rowStrideBits == rowStrideBits[i]);
    }
    const std::vector<std::uint8_t> red{19, 0, 234, 183, 184, 110, 35, 8, 189, 190};
    const std::vector<std::uint8_t> blue{203, 17, 99, 223, 224, 225, 65, 254, 170, 229, 230, 231};
    QCOMPARE(source.partBytes[0].size(), red.size());
    QCOMPARE(source.partBytes[2].size(), blue.size());
    QVERIFY(std::equal(red.begin(), red.end(), source.partBytes[0].begin()));
    QVERIFY(source.partBytes[1].empty());
    QVERIFY(std::equal(blue.begin(), blue.end(), source.partBytes[2].begin()));
    QCOMPARE(frame.images().size(), std::size_t(2));
    QCOMPARE(frame.images()[0].descriptor.id, std::string("planar-view"));
    const GraphicsImageHandle planarHandle(frame, frame.images()[0]);
    const GraphicsImageReader planar(planarHandle);
    QVERIFY(planar.isValid());
    QCOMPARE(planar.stored(0U, 0, 0), 19.0);
    QVERIFY(std::isnan(planar.stored(1U, 0, 0)));
    QCOMPARE(planar.stored(2U, 0, 0), 203.0);

    const auto& derived = frame.images()[1];
    QCOMPARE(derived.descriptor.id, std::string("derived"));
    QCOMPARE(derived.descriptor.derivedFromSources.size(), std::size_t(1));
    QCOMPARE(derived.descriptor.derivedFromSources[0].sourceComponentId, std::string("planar"));
    QVERIFY(derived.descriptor.derivedFromSources[0].partIndex == 0U);
    const GraphicsImageHandle displayHandle(frame, derived);
    const GraphicsImageReader display(displayHandle);
    QCOMPARE(display.stored(0U, 0, 0), 19.0);
    QCOMPARE(display.stored(0U, 1, 0), 0.0);
    QCOMPARE(display.stored(0U, 2, 1), 8.0);
    const auto coverage = frame.imageRasterCoverage("derived");
    QVERIFY(coverage && coverage->resourceId == "derived" && !coverage->report->sourcePartIndex);
    using State = GraphicsRasterSampleCoverage;
    using Regions = std::vector<GraphicsRasterCoverageRegion>;
    const auto* regions = std::get_if<Regions>(&coverage->report->coverage);
    QVERIFY(regions);
    QCOMPARE(regions->size(), std::size_t(3));
    const std::array<State, 3> states{State::Measured, State::Unavailable, State::Unknown};
    for (std::size_t i = 0; i < states.size(); ++i)
    {
        const auto& region = (*regions)[i];
        QCOMPARE(region.column, std::uint64_t(i));
        QCOMPARE(region.row, std::uint64_t(0));
        QCOMPARE(region.width, std::uint64_t(1));
        QCOMPARE(region.height, std::uint64_t(2));
        QCOMPARE(region.state, states[i]);
    }
    QVERIFY(graphicsRasterCoverageAt(coverage->report->coverage, 0, 0) == State::Measured);
    QVERIFY(graphicsRasterCoverageAt(coverage->report->coverage, 1, 0) == State::Unavailable);
    QVERIFY(graphicsRasterCoverageAt(coverage->report->coverage, 2, 1) == State::Unknown);
}

void GraphicsSceneFileLoaderTests::sharedOriginalImageBytesRoundTrip_data()
{
    QTest::addColumn<bool>("opaque");
    QTest::addColumn<bool>("originalFirst");
    QTest::newRow("standard-reported-image-first") << false << false;
    QTest::newRow("opaque-original-first") << true << true;
}

void GraphicsSceneFileLoaderTests::sharedOriginalImageBytesRoundTrip()
{
    QFETCH(bool, opaque);
    QFETCH(bool, originalFirst);
    graphics_test::SharedOriginalImageFixture fixture(4, opaque);
    graphics_test::FixedSource slot(fixture.bytes.size());
    const auto built = fixture.publish(slot, originalFirst, false);
    QVERIFY(built);
    const auto& frame = built.value();
    const auto check = [&](const GraphicsFrame& candidate) {
        QVERIFY(candidate.hasSourceComponents() && candidate.hasImage());
        QCOMPARE(candidate.sourceComponents().size(), std::size_t(2));
        QCOMPARE(candidate.images().size(), std::size_t(1));
        const auto* const original = sourceComponentOf(candidate, "original");
        const auto* const display = sourceComponentOf(candidate, "display.samples");
        QVERIFY(original && display);
        QVERIFY(original->payload.layout.format == fixture.layout.format);
        QCOMPARE(original->payload.partBytes.size(), std::size_t(1));
        QCOMPARE(original->payload.partBytes[0].size(), fixture.bytes.size());
        QVERIFY(std::equal(fixture.bytes.begin(), fixture.bytes.end(), original->payload.partBytes[0].data()));
        const GraphicsImageHandle image = imageHandle(candidate);
        QCOMPARE(image->channels.front().componentId, std::string("display.samples"));
        QCOMPARE(imageFormat(image), GraphicsPixelFormat::YCbCr422_8);
        const GraphicsImageReader reader(image);
        QCOMPARE(reader.stride, fixture.stride);
        const auto imageData = imageBytes(image);
        const std::size_t storedBytes = std::size_t(fixture.stride) * (fixture.height - 1U) + fixture.width * 2U;
        QCOMPARE(imageData.size(), storedBytes);
        QCOMPARE(display->payload.partBytes[0].size(), storedBytes);
        QVERIFY(std::equal(fixture.bytes.begin(), fixture.bytes.begin() + imageData.size(), imageData.begin()));
        QCOMPARE(imageData.data(), display->payload.partBytes[0].data());
        QCOMPARE(image.descriptor().derivedFromSources.size(), std::size_t(1));
        QCOMPARE(image.descriptor().derivedFromSources.front().sourceComponentId, std::string("original"));
    };
    check(frame);
    QCOMPARE(imageBytes(frame).data(), slot.data());
    QCOMPARE(sourceComponentOf(frame, "original")->payload.partBytes[0].data(), slot.data());
    QCOMPARE(slot.fallbackRequests, std::size_t(0));
    const GraphicsFrame copiedReference = frame;
    check(copiedReference);
    QCOMPARE(imageBytes(copiedReference).data(), slot.data());

    // Exercise the real record's existing two sample references with a normal
    // locator that identifies their one storage address. The provider retains
    // an actual relocated copy of that complete byte extent. This does not
    // invent an exact standard alias or change the generic traversal contract.
    struct SharedStorage final : GraphicsSampleLocator, GraphicsSampleProvider
    {
        std::array<GraphicsSpan<std::uint8_t>, 2> input, relocated;
        mutable std::size_t located = 0U, provided = 0U;
        GraphicsResult<GraphicsStoragePlace> locate(const void* data, std::size_t size,
            std::size_t alignment) const noexcept override
        {
            for (std::uint32_t i = 0U; i < input.size(); ++i)
                if (data == input[i].data() && size == input[i].size())
                {
                    if (alignment == 0U || reinterpret_cast<std::uintptr_t>(data) % alignment != 0U)
                        return GraphicsFrameError::InvalidInput;
                    ++located;
                    return GraphicsStoragePlace{i, 0U};
                }
            return GraphicsFrameError::InvalidInput;
        }
        GraphicsResult<GraphicsSpan<std::uint8_t>> samples(const GraphicsStoragePlace& place,
            std::uint64_t size, std::size_t alignment) const noexcept override
        {
            if (place.storage >= relocated.size() || place.offset != 0U
                || size != relocated[place.storage].size() || alignment == 0U
                || reinterpret_cast<std::uintptr_t>(relocated[place.storage].data()) % alignment != 0U)
                return GraphicsFrameError::InvalidInput;
            ++provided;
            return relocated[place.storage];
        }
    } storage;
    storage.input = {sourceComponentOf(frame, "original")->payload.partBytes[0],
                     sourceComponentOf(frame, "display.samples")->payload.partBytes[0]};
    auto context = GraphicsFrameContext::local();
    GraphicsSampleComponentLayout copiedLayout;
    copiedLayout.parts.resize(2U);
    GraphicsFrameBuilder backing(context);
    backing.addSourceComponent("record-storage", copiedLayout,
        {{storage.input[0].data(), storage.input[0].size()},
         {storage.input[1].data(), storage.input[1].size()}});
    const auto copied = backing.publish();
    QVERIFY(copied);
    storage.relocated = {copied.value().firstSourceComponent()->payload.partBytes[0],
                         copied.value().firstSourceComponent()->payload.partBytes[1]};
    std::vector<std::uint8_t> record;
    QVERIFY(writeGraphicsFrameRecord(frame, storage, record));
    QCOMPARE(storage.located, std::size_t(2));
    const auto restored = readGraphicsFrameRecord(record.data(), record.size(), storage, context);
    QVERIFY(restored);
    QCOMPARE(storage.provided, std::size_t(2));
    check(restored.value());
    QCOMPARE(imageBytes(restored.value()).data(), storage.relocated[1].data());
    QCOMPARE(sourceComponentOf(restored.value(), "original")->payload.partBytes[0].data(), storage.relocated[0].data());
    QVERIFY(storage.relocated[0].data() != slot.data());

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(frame, directory.filePath("shared-original.gfd"));
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, context);
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    check(loaded.frame);
}

void GraphicsSceneFileLoaderTests::shortImageKeepsOriginalBytesRoundTrip_data()
{
    QTest::addColumn<bool>("originalFirst");
    QTest::newRow("image-first") << false;
    QTest::newRow("original-first") << true;
}

void GraphicsSceneFileLoaderTests::shortImageKeepsOriginalBytesRoundTrip()
{
    QFETCH(bool, originalFirst);
    constexpr int width = 4, height = 4;
    constexpr std::size_t delivered = 6U;
    const auto pattern = [](const std::size_t index) { return static_cast<std::uint8_t>(0x40U + index); };
    graphics_test::FixedSource slot(64U);
    for (std::size_t index = 0U; index < slot.size(); ++index) slot.data()[index] = pattern(index);
    GraphicsSampleComponentLayout opaque;
    opaque.parts.resize(1U);
    GraphicsFrameBuilder builder(slot);
    const auto original = [&] {
        builder.addSourceComponent("original", opaque, {{slot.data() + 8, 8}});
    };
    if (originalFirst) original();
    builder.addImage("display", GraphicsImageSource{slot.data(), width, height, GraphicsPixelFormat::Mono8, 0, delivered});
    if (!originalFirst) original();
    const auto published = builder.publish();
    QVERIFY(published);
    const auto& frame = published.value();
    const auto check = [&](const GraphicsFrame& candidate) {
        QVERIFY(candidate.hasSourceComponents() && candidate.hasImage());
        QCOMPARE(candidate.sourceComponents().size(), std::size_t(2));
        QCOMPARE(candidate.images().size(), std::size_t(1));
        const auto* const original = sourceComponentOf(candidate, "original");
        QVERIFY(original);
        const auto& part = original->payload.partBytes[0];
        QCOMPARE(part.size(), std::size_t(8));
        for (std::size_t index = 0U; index < part.size(); ++index)
            QCOMPARE(part.data()[index], pattern(8U + index));
        const GraphicsImageHandle image = imageHandle(candidate);
        QVERIFY(image->isValid());
        QCOMPARE(image->width, width);
        QCOMPARE(image->height, height);
        QCOMPARE(imageFormat(image), GraphicsPixelFormat::Mono8);
        QCOMPARE(image->channels.front().componentId, std::string("display.samples"));
        const auto bytes = imageBytes(image);
        QCOMPARE(bytes.size(), delivered);
        for (std::size_t index = 0U; index < delivered; ++index)
            QCOMPARE(bytes.data()[index], pattern(index));
        const GraphicsImageReader reader(image);
        QVERIFY(reader.isValid());
        QCOMPARE(reader.data(), static_cast<const std::uint8_t*>(nullptr));
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const std::size_t index = static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x);
                if (index < delivered)
                    QCOMPARE(reader.stored(0U, x, y), static_cast<double>(pattern(index)));
                else
                    QVERIFY(std::isnan(reader.stored(0U, x, y)));
            }
    };
    check(frame);
    QCOMPARE(sourceComponentOf(frame, "original")->payload.partBytes[0].data(), slot.data() + 8);
    QCOMPARE(slot.fallbackRequests, std::size_t(0));

    struct TwoStorages final : GraphicsSampleLocator, GraphicsSampleProvider
    {
        std::array<GraphicsSpan<std::uint8_t>, 2> source, relocated;
        mutable std::size_t located = 0U, provided = 0U;
        GraphicsResult<GraphicsStoragePlace> locate(const void* data, std::size_t size,
            std::size_t) const noexcept override
        {
            for (std::uint32_t i = 0U; i < source.size(); ++i)
                if (source[i].data() == data && source[i].size() == size)
                {
                    ++located;
                    return GraphicsStoragePlace{i, 0U};
                }
            return GraphicsFrameError::InvalidInput;
        }
        GraphicsResult<GraphicsSpan<std::uint8_t>> samples(const GraphicsStoragePlace& place,
            std::uint64_t size, std::size_t) const noexcept override
        {
            if (place.storage >= relocated.size() || place.offset != 0U
                || relocated[place.storage].size() != size)
                return GraphicsFrameError::InvalidInput;
            ++provided;
            return relocated[place.storage];
        }
    } storage;
    storage.source = {sourceComponentOf(frame, "original")->payload.partBytes[0],
                      sourceComponentOf(frame, "display.samples")->payload.partBytes[0]};
    auto context = GraphicsFrameContext::local();
    GraphicsSampleComponentLayout storageLayout;
    storageLayout.parts.resize(storage.source.size());
    GraphicsFrameBuilder backing(context);
    backing.addSourceComponent("record-storage", storageLayout,
        {{storage.source[0].data(), storage.source[0].size()},
         {storage.source[1].data(), storage.source[1].size()}});
    const auto copied = backing.publish();
    QVERIFY(copied);
    std::copy_n(copied.value().firstSourceComponent()->payload.partBytes.begin(),
        storage.relocated.size(), storage.relocated.begin());
    std::vector<std::uint8_t> record;
    QVERIFY(writeGraphicsFrameRecord(frame, storage, record));
    QCOMPARE(storage.located, std::size_t(2));
    const auto restored = readGraphicsFrameRecord(record.data(), record.size(), storage, context);
    QVERIFY(restored);
    QCOMPARE(storage.provided, std::size_t(2));
    check(restored.value());
    QVERIFY(sourceComponentOf(restored.value(), "original")->payload.partBytes[0].data() != storage.source[0].data());
    QVERIFY(sourceComponentOf(restored.value(), "display.samples")->payload.partBytes[0].data() != storage.source[1].data());
    QCOMPARE(sourceComponentOf(restored.value(), "original")->payload.partBytes[0].data(), storage.relocated[0].data());
    QCOMPARE(sourceComponentOf(restored.value(), "display.samples")->payload.partBytes[0].data(), storage.relocated[1].data());

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(frame, directory.filePath("short-image.gfd"));
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, context);
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    check(loaded.frame);
}

void GraphicsSceneFileLoaderTests::gfdRasterCoverageRoundTrip()
{
    using State = GraphicsRasterSampleCoverage;
    using Regions = std::vector<GraphicsRasterCoverageRegion>;
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x01080001U, std::nullopt, {}};
    layout.extent = GraphicsSampleExtent{5U, 2U};
    layout.source.sourceId = 0U;
    layout.parts.resize(1U);
    layout.parts[0].kind = GraphicsSampleStorageKind::Raster;
    layout.parts[0].extent = layout.extent;
    layout.parts[0].raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 48U};
    layout.parts[0].byteOrder = GraphicsSampleByteOrder::NotApplicable;
    layout.parts[0].source.partId = 0U;
    constexpr std::array<std::uint8_t, 12> raw{0, 42, 0, 0, 5, 0xA1, 6, 7, 255, 9, 10, 0xB2};
    constexpr std::array<std::uint8_t, 10> derived{0, 42, 0, 0, 5, 6, 7, 255, 9, 10};
    const GraphicsRasterCoverage reported = Regions{
        {0, 0, 2, 2, State::Measured},
        {2, 0, 1, 2, State::Unavailable},
        {3, 0, 1, 1, State::Unknown}
    };
    GraphicsFrameBuilder builder;
    const auto source = builder.addSourceComponent("native", layout, {{raw.data(), raw.size()}});
    source.descriptor().rasterCoverage = GraphicsRasterCoverageReport{0U, reported};
    builder.addImage("image", source);
    const GraphicsImageSource ownSamples{derived.data(), 5, 2, GraphicsPixelFormat::Mono8};
    const auto own = builder.addImage("derived", ownSamples);
    own.descriptor().derivedFromSources.push_back({"native", 0U});
    own.descriptor().rasterCoverage = GraphicsRasterCoverageReport{
        std::nullopt, GraphicsCompleteRasterCoverage{}};
    const auto unknown = builder.addImage("unknown", ownSamples);
    unknown.descriptor().rasterCoverage = GraphicsRasterCoverageReport{};
    builder.addImage("plain", ownSamples);
    const auto result = builder.publish();
    QVERIFY(result);

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(result.value(), directory.filePath("coverage.gfd"));
    QVERIFY2(saved.success, qPrintable(saved.error));
    QFile coverageFile(saved.filePath);
    QVERIFY(coverageFile.open(QIODevice::ReadOnly));
    QCOMPARE(coverageFile.read(5), QByteArray("GFR3\0", 5));
    coverageFile.close();
    const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    const auto& frame = loaded.frame;
    QVERIFY(frame.isValid());
    QCOMPARE(frame.sourceComponents().size(), std::size_t(4));
    QCOMPARE(frame.images().size(), std::size_t(4));
    const auto& original = *frame.firstSourceComponent();
    QVERIFY(original.payload.layout.format == layout.format);
    QVERIFY(original.payload.layout.source.sourceId == 0U);
    QVERIFY(original.payload.layout.parts[0].source.partId == 0U);
    QVERIFY(std::equal(raw.begin(), raw.end(), original.payload.partBytes[0].begin()));
    const auto displayed = imageBytes(frame);
    QCOMPARE(displayed.data(), original.payload.partBytes[0].data());
    QVERIFY(displayed.allocation() == original.payload.partBytes[0].allocation());
    QVERIFY(!frame.firstImage()->descriptor.rasterCoverage);
    const auto imageCoverage = frame.imageRasterCoverage("image");
    QVERIFY(imageCoverage);
    QVERIFY(imageCoverage->resourceId == "native");
    QVERIFY(imageCoverage->report == &*original.descriptor.rasterCoverage);
    QVERIFY(imageCoverage->report->sourcePartIndex == 0U);
    const auto& regions = std::get<Regions>(imageCoverage->report->coverage);
    QCOMPARE(regions.size(), std::size_t(3));
    QVERIFY(regions[0].column == 0U && regions[0].row == 0U && regions[0].width == 2U
        && regions[0].height == 2U && regions[0].state == State::Measured);
    QVERIFY(regions[1].column == 2U && regions[1].row == 0U && regions[1].width == 1U
        && regions[1].height == 2U && regions[1].state == State::Unavailable);
    QVERIFY(regions[2].column == 3U && regions[2].row == 0U && regions[2].width == 1U
        && regions[2].height == 1U && regions[2].state == State::Unknown);
    QVERIFY(graphicsRasterCoverageAt(imageCoverage->report->coverage, 0, 0) == State::Measured);
    QVERIFY(graphicsRasterCoverageAt(imageCoverage->report->coverage, 2, 0) == State::Unavailable);
    QVERIFY(graphicsRasterCoverageAt(imageCoverage->report->coverage, 3, 0) == State::Unknown);

    const auto ownCoverage = frame.imageRasterCoverage("derived");
    QVERIFY(ownCoverage && ownCoverage->resourceId == "derived" && !ownCoverage->report->sourcePartIndex);
    QVERIFY(std::holds_alternative<GraphicsCompleteRasterCoverage>(ownCoverage->report->coverage));
    const auto unknownCoverage = frame.imageRasterCoverage("unknown");
    QVERIFY(unknownCoverage && unknownCoverage->resourceId == "unknown");
    QVERIFY(std::get<Regions>(unknownCoverage->report->coverage).empty());
    QVERIFY(graphicsRasterCoverageAt(unknownCoverage->report->coverage, 2, 0) == State::Unknown);
    QVERIFY(!frame.imageRasterCoverage("plain"));

    // No report retains the existing GFR2 encoding and behavior; an explicit
    // empty report is Unknown, so it must select GFR3 even when no regions exist.
    for (const bool explicitUnknown : {false, true})
    {
        GraphicsFrameBuilder singleBuilder;
        const auto single = singleBuilder.addImage("single", ownSamples);
        if (explicitUnknown) single.descriptor().rasterCoverage = GraphicsRasterCoverageReport{};
        const auto singleFrame = singleBuilder.publish();
        QVERIFY(singleFrame);
        const auto singleSaved = GraphicsSceneFileIO::saveGraphicsFrame(singleFrame.value(),
            directory.filePath(explicitUnknown ? "unknown.gfd" : "legacy.gfd"));
        QVERIFY2(singleSaved.success, qPrintable(singleSaved.error));
        QFile singleFile(singleSaved.filePath);
        QVERIFY(singleFile.open(QIODevice::ReadOnly));
        QCOMPARE(singleFile.read(5), QByteArray(explicitUnknown ? "GFR3\0" : "GFR2\0", 5));
        singleFile.close();
        const auto readSingle = GraphicsSceneFileLoader::load(singleSaved.filePath, GraphicsFrameContext::local());
        QVERIFY2(readSingle.succeeded(), qPrintable(readSingle.diagnostic));
        const auto singleBytes = imageBytes(readSingle.frame);
        QVERIFY(std::equal(derived.begin(), derived.end(), singleBytes.begin()));
        const auto singleCoverage = readSingle.frame.imageRasterCoverage("single");
        QCOMPARE(singleCoverage.has_value(), explicitUnknown);
        if (explicitUnknown)
            QVERIFY(graphicsRasterCoverageAt(singleCoverage->report->coverage, 0, 0) == State::Unknown);
    }

    // All 256 ordinary one-pixel rectangles fit the documented metadata scope;
    // the entire source grid is present and no report entry may be lost.
    constexpr std::size_t width = 16U;
    constexpr std::size_t height = 16U;
    static_assert(width * height == GraphicsRasterCoverageReport::kMaximumRegions);
    const std::array<std::uint8_t, width * height> completeSamples{};
    Regions maximumReport;
    for (std::size_t row = 0; row < height; ++row)
        for (std::size_t column = 0; column < width; ++column)
            maximumReport.push_back({column, row, 1U, 1U, State::Measured});
    GraphicsFrameBuilder maxBuilder;
    const auto maximum = maxBuilder.addImage("maximum", {completeSamples.data(), static_cast<int>(width),
        static_cast<int>(height), GraphicsPixelFormat::Mono8});
    maximum.descriptor().rasterCoverage = GraphicsRasterCoverageReport{std::nullopt, maximumReport};
    const auto maxFrame = maxBuilder.publish();
    QVERIFY(maxFrame);
    const auto maxSaved = GraphicsSceneFileIO::saveGraphicsFrame(maxFrame.value(), directory.filePath("maximum.gfd"));
    QVERIFY2(maxSaved.success, qPrintable(maxSaved.error));
    const auto maxLoaded = GraphicsSceneFileLoader::load(maxSaved.filePath, GraphicsFrameContext::local());
    QVERIFY2(maxLoaded.succeeded(), qPrintable(maxLoaded.diagnostic));
    const auto maxCoverage = maxLoaded.frame.imageRasterCoverage("maximum");
    QVERIFY(maxCoverage);
    const auto& maxRegions = std::get<Regions>(maxCoverage->report->coverage);
    QCOMPARE(maxRegions.size(), maximumReport.size());
    for (std::size_t index = 0; index < maxRegions.size(); ++index)
        QVERIFY(maxRegions[index].column == maximumReport[index].column
            && maxRegions[index].row == maximumReport[index].row
            && maxRegions[index].width == 1U && maxRegions[index].height == 1U
            && maxRegions[index].state == State::Measured);
}

void GraphicsSceneFileLoaderTests::gfdCanonicalSourcesAndTypedAliasesRoundTrip()
{
    const auto raster = [](const GraphicsFormatIdentity& format, const std::uint64_t rowBytes,
                           const GraphicsSampleByteOrder byteOrder) {
        GraphicsSampleComponentLayout layout;
        layout.format = format;
        layout.extent = GraphicsSampleExtent{3U, 2U};
        layout.source.sourceId = 0U;
        layout.parts.resize(1U);
        auto& part = layout.parts[0];
        part.kind = GraphicsSampleStorageKind::Raster;
        part.extent = layout.extent;
        part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, rowBytes * 8U};
        part.byteOrder = byteOrder;
        part.source.reportedXOffset = 0U;
        return layout;
    };
    const auto mono = raster({GraphicsFormatAuthority::Pfnc, 0x01080001U, std::nullopt, {}}, 4U,
                             GraphicsSampleByteOrder::NotApplicable);
    const auto height = raster({GraphicsFormatAuthority::GenTL, 0x012000BFU, 4U, {}}, 12U,
                               GraphicsSampleByteOrder::LittleEndian);
    GraphicsSampleComponentLayout opaque;
    opaque.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Vendor, 0xFEDCBA9876543210ULL, 0U, "Example sensor"};
    opaque.parts.resize(1U);
    constexpr std::array<std::uint8_t, 8> monoBytes{1, 2, 3, 0xA1, 4, 5, 6, 0xB2};
    constexpr std::array<float, 6> heights{1.5F, 2.0F, -999.0F, -3.5F, 5.0F, 6.0F};
    constexpr std::array<std::uint8_t, 6> mask{1, 1, 0, 1, 1, 1};
    constexpr std::array<std::uint8_t, 7> opaqueBytes{3, 1, 4, 1, 5, 9, 2};
    GraphicsFrameBuilder builder;
    const auto monoSource = builder.addSourceComponent("native-mono", mono, {{monoBytes.data(), sizeof(monoBytes)}});
    const auto rawHeight = builder.addSourceComponent("native-height", height, {{heights.data(), sizeof(heights)}});
    rawHeight.capture().attributes.setText("Station", "seven");
    builder.addSourceComponent("auxiliary", opaque, {{opaqueBytes.data(), sizeof(opaqueBytes)}});
    builder.addImage("image", monoSource);
    const auto range = builder.addRange("range", 3, 2);
    range->z.samples = rawHeight.channel(0U);
    range->z.scale = 2.0;
    range->z.offset = 10.0;
    range->lengthUnit = GraphicsLengthUnit::Micrometer;
    range.addValidity(range->z, mask.data());
    builder.metadata().frameIndex = 0U;
    const auto result = builder.publish();
    QVERIFY(result);
    const auto frame = result.value();

    const auto verify = [&](const GraphicsFrame& restored) {
        QVERIFY(restored.isValid());
        // The originals and the component with the mask that was added to the Range.
        QCOMPARE(restored.sourceComponents().size(), std::size_t(4));
        QCOMPARE(restored.images().size(), std::size_t(1));
        QCOMPARE(restored.ranges().size(), std::size_t(1));
        const auto sources = restored.sourceComponents();
        const GraphicsImageHandle image = imageHandle(restored);
        const GraphicsImageReader imageReader(image);
        const auto imageData = imageBytes(image);
        const auto range = rangeSamples(restored);
        QCOMPARE(imageReader.stride, 4);
        QCOMPARE(imageData.data(), sources[0].payload.partBytes[0].data());
        QVERIFY(imageData.allocation() == sources[0].payload.partBytes[0].allocation());
        QVERIFY(std::equal(monoBytes.begin(), monoBytes.end(), imageData.begin()));
        QVERIFY(std::equal(heights.begin(), heights.end(), range.zValues.begin()));
        QVERIFY(std::equal(mask.begin(), mask.end(), range.validMask.begin()));
        const auto reader = openedRange(restored);
        QCOMPARE(reader.value(RangeFrameChannel::Range, 0, 0, GraphicsLengthUnit::Micrometer), std::optional(13.0));
        QVERIFY(!reader.value(RangeFrameChannel::Range, 2, 0, GraphicsLengthUnit::Micrometer));
        QVERIFY(sources[1].payload.layout.format == height.format);
        QVERIFY(sources[1].payload.layout.source.sourceId == 0U);
        QVERIFY(sources[1].descriptor.capture.attributes.find("Station"));
        QVERIFY(sources[2].payload.layout.format == opaque.format && !sources[2].payload.layout.extent);
        QVERIFY(std::equal(opaqueBytes.begin(), opaqueBytes.end(), sources[2].payload.partBytes[0].begin()));
        QVERIFY(restored.metadata().frameIndex == 0U);
        QCOMPARE(image->channels.front().componentId, std::string("native-mono"));
        QCOMPARE(range.z.samples.componentId, std::string("native-height"));
    };

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(frame, directory.filePath("source.gfd"));
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    verify(loaded.frame);

    auto bytes = std::make_shared<QByteArray>();
    QBuffer output(bytes.get());
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame, output).success);
    output.close();
    QFile file(saved.filePath);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(*bytes, file.readAll());

    // The ordinary borrowed stream supplies each physical array exactly once.
    // The image and the Range use those source arrays, not extra stream records.
    QBuffer input(bytes.get());
    QVERIFY(input.open(QIODevice::ReadOnly));
    std::size_t arrays = 0U, sampleBytes = 0U;
    auto borrowed = GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local(), bytes,
        [&](const std::uint8_t* data, const std::size_t count) {
            ++arrays;
            sampleBytes += count;
            return std::shared_ptr<const std::uint8_t>(bytes, data);
        });
    QVERIFY2(borrowed.succeeded(), qPrintable(borrowed.diagnostic));
    QCOMPARE(arrays, std::size_t(4));
    QCOMPARE(sampleBytes, sizeof(monoBytes) + sizeof(heights) + sizeof(mask) + sizeof(opaqueBytes));
    verify(borrowed.frame);
    auto kept = samplesOf(borrowed.frame, borrowed.frame.firstRange()->payload.z.samples);
    const auto begin = reinterpret_cast<std::uintptr_t>(bytes->constData());
    const auto address = reinterpret_cast<std::uintptr_t>(kept.data());
    QVERIFY(address >= begin && address < begin + static_cast<std::uintptr_t>(bytes->size()));
    const std::weak_ptr<QByteArray> owner = bytes;
    input.close();
    input.setBuffer(nullptr);
    output.setBuffer(nullptr);
    bytes.reset();
    borrowed.frame = {};
    QVERIFY(!owner.expired() && std::memcmp(kept.data(), heights.data(), sizeof(heights)) == 0);
    kept = {};
    QVERIFY(owner.expired());

    // Saving a selected range retains the original that it refers to, and nothing else.
    GraphicsSaveSnapshot snapshot;
    snapshot.frame = std::make_shared<const GraphicsFrame>(frame);
    snapshot.selected.rangeId = "range";
    const auto leaf = snapshot.materializeSelection();
    QVERIFY(leaf.isValid() && leaf.sourceComponents().size() == 2U);
    QCOMPARE(leaf.firstRange()->payload.z.samples.componentId, std::string("native-height"));
    QCOMPARE(samplesOf(leaf, leaf.firstRange()->payload.z.samples).data(),
             frame.sourceComponents()[1].payload.partBytes[0].data());

    // A source whose standardized interpretation is unavailable is still a
    // complete persistable frame. Do not manufacture a Mono8 presentation.
    GraphicsFrameBuilder rawBuilder;
    rawBuilder.addSourceComponent("auxiliary", opaque, {{opaqueBytes.data(), sizeof(opaqueBytes)}});
    const auto rawOnly = rawBuilder.publish();
    QVERIFY(rawOnly);
    const auto rawFile = GraphicsSceneFileIO::saveGraphicsFrame(rawOnly.value(), directory.filePath("raw-only.gfd"));
    QVERIFY(rawFile.success);
    const auto rawRestored = GraphicsSceneFileLoader::load(rawFile.filePath, GraphicsFrameContext::local());
    QVERIFY2(rawRestored.succeeded(), qPrintable(rawRestored.diagnostic));
    QVERIFY(rawRestored.frame.hasSourceComponents() && !rawRestored.frame.hasImage() && !rawRestored.frame.hasRangeFrame());
    const auto& opaquePart = rawRestored.frame.firstSourceComponent()->payload;
    QVERIFY(opaquePart.layout.format == opaque.format);
    QVERIFY(std::equal(opaqueBytes.begin(), opaqueBytes.end(), opaquePart.partBytes[0].begin()));

    // A Local external resolver may supply samples at any address.
    GraphicsFrameBuilder rawCoordinate;
    const auto heightBytes = rawCoordinate.addSourceComponent("height-bytes", height, {{heights.data(), sizeof(heights)}});
    rawCoordinate.addRange("range", 3, 2)->z.samples = heightBytes.channel(0U);
    const auto rawCoordinateFrame = rawCoordinate.publish();
    QVERIFY(rawCoordinateFrame);
    QByteArray encodedCoordinates;
    QBuffer coordinateOutput(&encodedCoordinates);
    QVERIFY(coordinateOutput.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(rawCoordinateFrame.value(), coordinateOutput).success);
    coordinateOutput.close();
    auto unalignedOwner = std::make_shared<QByteArray>(sizeof(heights) + 1U, '\0');
    auto* unalignedData = reinterpret_cast<std::uint8_t*>(unalignedOwner->data() + 1U);
    QVERIFY(reinterpret_cast<std::uintptr_t>(unalignedData) % alignof(float) != 0U);
    std::memcpy(unalignedData, heights.data(), sizeof(heights));
    QBuffer coordinateInput(&encodedCoordinates);
    QVERIFY(coordinateInput.open(QIODevice::ReadOnly));
    std::size_t requested = 0U;
    const auto rawView = GraphicsSceneFileIO::readGraphicsFrame(coordinateInput, GraphicsFrameContext::local(), {},
        [&](const std::uint8_t*, const std::size_t count) {
            requested += count;
            return std::shared_ptr<const std::uint8_t>(unalignedOwner, unalignedData);
        });
    QVERIFY2(rawView.succeeded(), qPrintable(rawView.diagnostic));
    QCOMPARE(rangeSamples(rawView.frame).zValues, (std::vector<float>(heights.begin(), heights.end())));
    QCOMPARE(requested, sizeof(heights));
    QCOMPARE(rawView.frame.firstSourceComponent()->payload.partBytes[0].data(),
             static_cast<const std::uint8_t*>(unalignedData));
    QVERIFY(std::memcmp(unalignedData, heights.data(), sizeof(heights)) == 0);
}

void GraphicsSceneFileLoaderTests::gfdReportedAndStandardLayoutIdentitiesRoundTrip()
{
    const GraphicsFormatIdentity vendorZero{GraphicsFormatAuthority::Vendor, 0U, std::nullopt, "Example SDK"};
    const GraphicsFormatIdentity vendorPart{GraphicsFormatAuthority::Vendor, 0x100000007ULL, std::nullopt, "Example SDK"};
    const GraphicsFormatIdentity mono16{GraphicsFormatAuthority::Pfnc, 0x01100007U, std::nullopt, {}};
    const GraphicsFormatIdentity c32f{GraphicsFormatAuthority::Pfnc, 0x012000BFU, std::nullopt, {}};
    const auto raster = [](const std::uint64_t rowBits) {
        GraphicsSampleComponentLayout layout;
        layout.extent = GraphicsSampleExtent{2U, 2U};
        layout.parts.resize(1U);
        auto& part = layout.parts[0];
        part.kind = GraphicsSampleStorageKind::Raster;
        part.extent = layout.extent;
        part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, rowBits};
        part.byteOrder = GraphicsSampleByteOrder::LittleEndian;
        return layout;
    };
    GraphicsSampleComponentLayout unreported;
    unreported.reportedFormatName = "SDK delivered samples";
    unreported.parts.resize(1U);
    unreported.parts[0].kind = GraphicsSampleStorageKind::Array;
    unreported.parts[0].extent = GraphicsSampleExtent{5U, std::nullopt};
    constexpr std::array<std::uint8_t, 5> auxiliary{2, 4, 6, 8, 10};

    auto vendor = raster(48U);
    vendor.format = vendorZero;
    vendor.standardLayoutFormat = mono16;
    vendor.parts[0].format = vendorZero;
    constexpr std::array<std::uint8_t, 12> wordBytes{1, 2, 3, 4, 0xA1, 0xB2, 5, 6, 7, 8, 0xC3, 0xD4};
    auto part = raster(64U);
    part.parts[0].format = vendorPart;
    part.parts[0].standardLayoutFormat = c32f;
    constexpr std::array<float, 4> z{1.25F, 2.5F, 3.75F, 4.5F};
    constexpr std::array<std::uint8_t, 4> mask{1, 1, 0, 1};
    {
        GraphicsFrameBuilder refused;
        const auto refusedSource = refused.addSourceComponent("unreported", unreported,
                                                               {{auxiliary.data(), auxiliary.size()}});
        refused.addImage("image", refusedSource);
        QVERIFY(!refused.publish());
    }

    GraphicsFrameBuilder builder;
    builder.addSourceComponent("unreported", unreported, {{auxiliary.data(), auxiliary.size()}});
    const auto vendorImage = builder.addSourceComponent("vendor-image", vendor,
                                                        {{wordBytes.data(), wordBytes.size()}});
    builder.addImage("image", vendorImage);
    const auto vendorHeights = builder.addSourceComponent("vendor-part", part, {{z.data(), sizeof(z)}});
    const auto range = builder.addRange("range", 2, 2);
    range->z.samples = vendorHeights.channel(0U);
    range->z.offset = 10.0; range->z.scale = 2.0; range->lengthUnit = GraphicsLengthUnit::Micrometer;
    range.addValidity(range->z, mask.data());
    const auto frame = builder.publish();
    QVERIFY(frame);

    const auto check = [&](const GraphicsFrame& restored) {
        // The originals and the component with the mask that was added to the Range.
        QCOMPARE(restored.sourceComponents().size(), std::size_t(4));
        QCOMPARE(restored.images().size(), std::size_t(1));
        QCOMPARE(restored.ranges().size(), std::size_t(1));
        const auto sources = restored.sourceComponents();
        QVERIFY(!sources[0].payload.layout.format && !sources[0].payload.layout.standardLayoutFormat
            && !sources[0].payload.layout.parts[0].format);
        QCOMPARE(sources[0].payload.layout.reportedFormatName, unreported.reportedFormatName);
        QVERIFY(std::equal(auxiliary.begin(), auxiliary.end(), sources[0].payload.partBytes[0].begin()));
        QVERIFY(sources[1].payload.layout.format == vendorZero && sources[1].payload.layout.standardLayoutFormat == mono16);
        QVERIFY(sources[1].payload.layout.parts[0].format == vendorZero);
        QVERIFY(!sources[2].payload.layout.format && !sources[2].payload.layout.standardLayoutFormat);
        QVERIFY(sources[2].payload.layout.parts[0].format == vendorPart);
        QVERIFY(sources[2].payload.layout.parts[0].standardLayoutFormat == c32f);
        const GraphicsImageHandle image = imageHandle(restored);
        const auto imageData = imageBytes(image);
        const auto measured = rangeSamples(restored);
        QCOMPARE(imageData.data(), sources[1].payload.partBytes[0].data());
        QVERIFY(std::equal(wordBytes.begin(), wordBytes.end(), imageData.begin()));
        QCOMPARE(graphicsImageScalarAt(image, 1, 1), double(0x0807));
        QCOMPARE(measured.z.samples.componentId, std::string("vendor-part"));
        QVERIFY(std::equal(z.begin(), z.end(), measured.zValues.begin()));
        QVERIFY(std::equal(mask.begin(), mask.end(), measured.validMask.begin()));
        const auto reader = openedRange(restored);
        QCOMPARE(reader.value(RangeFrameChannel::Range, 1, 1, GraphicsLengthUnit::Micrometer), std::optional(19.0));
        QCOMPARE(reader.value(RangeFrameChannel::Range, 1, 1, GraphicsLengthUnit::Millimeter), std::optional(0.019));
        std::size_t arrays = 0U, bytes = 0U;
        auto count = [&](const auto& span, std::size_t, std::size_t) {
            if (!span.empty()) { ++arrays; bytes += span.sizeBytes(); }
        };
        graphics_frame_detail::forEachSpan(restored, count);
        QCOMPARE(arrays, std::size_t(4));
        QCOMPARE(bytes, auxiliary.size() + wordBytes.size() + sizeof(z) + mask.size());
    };
    check(frame.value());
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(frame.value(), directory.filePath("reported-layout.gfd"));
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto restored = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY2(restored.succeeded(), qPrintable(restored.diagnostic));
    check(restored.frame);

    auto encoded = std::make_shared<QByteArray>();
    QBuffer output(encoded.get());
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame.value(), output).success);
    output.close();
    QBuffer input(encoded.get());
    QVERIFY(input.open(QIODevice::ReadOnly));
    std::size_t arrays = 0U, sampleBytes = 0U;
    const auto borrowed = GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local(), encoded,
        [&](const std::uint8_t* data, const std::size_t size) {
            ++arrays; sampleBytes += size;
            return std::shared_ptr<const std::uint8_t>(encoded, data);
        });
    QVERIFY2(borrowed.succeeded(), qPrintable(borrowed.diagnostic));
    QCOMPARE(arrays, std::size_t(4));
    QCOMPARE(sampleBytes, auxiliary.size() + wordBytes.size() + sizeof(z) + mask.size());
    check(borrowed.frame);
}

void GraphicsSceneFileLoaderTests::gfdDerivedSourceRelationsRoundTrip()
{
    // Standard Mono12p original bytes with row padding; a separate normalized
    // Mono16 resource represents the actual converted codes, not those same bytes.
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::GenTL, 0x010C0047U, 4U, {}};
    layout.extent = GraphicsSampleExtent{3U, 2U};
    layout.parts.resize(1U);
    auto& part = layout.parts[0];
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 48U};
    part.bitOrder = GraphicsSampleBitOrder::LeastSignificantFirst;
    part.byteOrder = GraphicsSampleByteOrder::NotApplicable;
    constexpr std::array<std::uint8_t, 12> packed{0x12, 0x50, 0x34, 0x78, 0x06, 0xA1,
                                                  0xAB, 0xE9, 0xCD, 0x01, 0x0F, 0xB2};
    constexpr std::array<std::uint16_t, 6> codes{0x012, 0x345, 0x678, 0x9AB, 0xCDE, 0xF01};
    GraphicsFrameBuilder builder;
    builder.addSourceComponent("packed", layout, {{packed.data(), sizeof(packed)}});
    const auto image = builder.addImage("decoded", 3, 2, GraphicsPixelFormat::Mono16);
    image->significantBits = 12U;
    image.descriptor().derivedFromSources.push_back({"packed", 0U});
    std::memcpy(image.data(), codes.data(), sizeof(codes));
    const auto frame = builder.publish();
    QVERIFY(frame);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(frame.value(), directory.filePath("converted.gfd"));
    QVERIFY(saved.success);
    const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    const auto& decoded = *loaded.frame.firstImage();
    const auto& original = *loaded.frame.firstSourceComponent();
    const GraphicsImageHandle decodedImage = imageHandle(loaded.frame);
    QCOMPARE(decoded.descriptor.derivedFromSources.size(), std::size_t(1));
    QCOMPARE(decoded.descriptor.derivedFromSources[0].sourceComponentId, original.descriptor.id);
    QVERIFY(decoded.descriptor.derivedFromSources[0].partIndex == 0U);
    QVERIFY(original.payload.layout.format == layout.format && original.payload.layout.parts[0].raster->rowStrideBits == 48U);
    QVERIFY(std::equal(packed.begin(), packed.end(), original.payload.partBytes[0].begin()));
    QVERIFY(imageBytes(decodedImage).data() != original.payload.partBytes[0].data());
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 3; ++x)
            QCOMPARE(graphicsImageScalarAt(decodedImage, x, y), static_cast<double>(codes[y * 3 + x]));
}

void GraphicsSceneFileLoaderTests::standardEncodedJpegAliasRetainsPixelsAndSource()
{
    using namespace GraphicsJpegSourceFixture;
    const GraphicsFormatIdentity payloadType{GraphicsFormatAuthority::GenTLPayloadType, 5U, std::nullopt, {}};
    const GraphicsFormatIdentity partType{GraphicsFormatAuthority::GenTLPartDataType, 10U, std::nullopt, {}};
    const GraphicsFormatIdentity logicalRgb{GraphicsFormatAuthority::Pfnc, 0x02180014U, std::nullopt, {}};
    const QImage former = QImage::fromData(
        reinterpret_cast<const uchar*>(bytes.data()), static_cast<int>(bytes.size()), "JPEG");
    QVERIFY(!former.isNull());
    QCOMPARE(former.size(), QSize(width, height));
    // Ensure actual decoded colors, not a placeholder or a black raster.
    QVERIFY(former.pixelColor(0, 0) != former.pixelColor(width - 1, height - 1));

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    for (const auto& format : {payloadType, partType, logicalRgb})
    {
        GraphicsSampleComponentLayout layout;
        layout.format = format;
        layout.parts.resize(1U);
        auto& part = layout.parts[0];
        part.kind = GraphicsSampleStorageKind::Encoded;
        if (format == logicalRgb)
        {
            part.encoding = payloadType;
            part.extent = GraphicsSampleExtent{width, height};
        }
        else
        {
            layout.extent = GraphicsSampleExtent{width, height};
            if (format == payloadType) part.format = logicalRgb;
        }
        GraphicsFrameBuilder builder;
        auto* reserved = builder.reserve(bytes.size());
        QVERIFY(reserved);
        std::memcpy(reserved, bytes.data(), bytes.size());
        const auto original = builder.addSourceComponent("jpeg-original", layout, {{reserved, bytes.size()}});
        const auto view = builder.addImage("image", original);
        // A compressed image names channel 0 of its component, even when the logical format has more channels.
        view->channels[1] = {};
        view->channels[2] = {};
        const auto published = builder.publish();
        QVERIFY(published);
        {
            const GraphicsImageHandle handle = imageHandle(published.value());
            const GraphicsImageReader reader(handle);
            QVERIFY(reader.isValid());
            QCOMPARE(reader.data(), static_cast<const std::uint8_t*>(reserved));
        }
        const auto verify = [&](const GraphicsFrame& frame) {
            QVERIFY(frame.hasImage() && frame.hasSourceComponents());
            const auto& original = frame.firstSourceComponent()->payload;
            const GraphicsImageHandle handle = imageHandle(frame);
            const auto& image = *handle;
            const GraphicsImageReader reader(handle);
            QVERIFY(reader.isValid());
            QVERIFY(original.layout.format == layout.format);
            QVERIFY(original.layout.parts[0].format == part.format);
            QVERIFY(original.layout.parts[0].encoding == part.encoding);
            QVERIFY(!original.layout.parts[0].raster);
            QCOMPARE(reader.info.family, GraphicsImagePixelFamily::Jpeg);
            QCOMPARE(image.width, width); QCOMPARE(image.height, height);
            QCOMPARE(reader.data(), original.partBytes[0].data());
            auto imageData = imageBytes(handle);
            QVERIFY(imageData.allocation() == original.partBytes[0].allocation());
            QCOMPARE(imageData.size(), bytes.size());
            QVERIFY(std::equal(bytes.begin(), bytes.end(), imageData.begin()));
            std::size_t spans = 0U, size = 0U;
            auto count = [&](const auto& span, std::size_t, std::size_t) {
                if (!span.empty()) { ++spans; size += span.sizeBytes(); }
            };
            graphics_frame_detail::forEachSpan(frame, count);
            QCOMPARE(spans, std::size_t(1)); QCOMPARE(size, bytes.size());
            QImage buffer;
            const auto raster = NativeImageConversion::convertGraphicsImageToQImage(handle, buffer, QSize{}, 1);
            QCOMPARE(raster.size(), former.size());
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x) QCOMPARE(raster.pixelColor(x, y), former.pixelColor(x, y));
        };
        verify(published.value());

        // The actual GFD file path and borrowed stream each retain the
        // identical encoded bytes exactly once, not an extra JPEG image blob.
        const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(
            published.value(), directory.filePath(QString::number(static_cast<qulonglong>(format.code)) + ".gfd"));
        QVERIFY2(saved.success, qPrintable(saved.error));
        const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        verify(loaded.frame);

        auto encoded = std::make_shared<QByteArray>();
        QBuffer output(encoded.get());
        QVERIFY(output.open(QIODevice::WriteOnly));
        QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(published.value(), output).success);
        output.close();
        QBuffer input(encoded.get());
        QVERIFY(input.open(QIODevice::ReadOnly));
        std::size_t arrays = 0U, sampleBytes = 0U;
        const auto restored = GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local(), encoded,
            [&](const std::uint8_t* data, std::size_t size) {
                ++arrays; sampleBytes += size;
                return std::shared_ptr<const std::uint8_t>(encoded, data);
            });
        QVERIFY2(restored.succeeded(), qPrintable(restored.diagnostic));
        QCOMPARE(arrays, std::size_t(1)); QCOMPARE(sampleBytes, bytes.size());
        verify(restored.frame);
    }

    // A valid GenTL encoded stream whose actual extent was not reported
    // remains a complete raw resource. Do not invent a 1 x 1 typed image.
    GraphicsSampleComponentLayout layout;
    layout.format = payloadType;
    layout.parts.resize(1U);
    layout.parts[0].kind = GraphicsSampleStorageKind::Encoded;
    {
        GraphicsFrameBuilder refused;
        const auto refusedSource = refused.addSourceComponent("jpeg-original", layout, {{bytes.data(), bytes.size()}});
        refused.addImage("image", refusedSource);
        QVERIFY(!refused.publish());
    }
    GraphicsFrameBuilder rawBuilder;
    rawBuilder.addSourceComponent("jpeg-original", layout, {{bytes.data(), bytes.size()}});
    const auto raw = rawBuilder.publish();
    QVERIFY(raw && !raw.value().hasImage());
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(raw.value(), directory.filePath("jpeg-extent-unknown.gfd"));
    QVERIFY(saved.success);
    const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QVERIFY(loaded.frame.hasSourceComponents() && !loaded.frame.hasImage());
    const auto& retained = loaded.frame.firstSourceComponent()->payload;
    QVERIFY(retained.layout.format == layout.format && !retained.layout.extent);
    QVERIFY(!retained.layout.parts[0].extent && !retained.layout.parts[0].raster);
    QCOMPARE(retained.partBytes[0].size(), bytes.size());
    QVERIFY(std::equal(bytes.begin(), bytes.end(), retained.partBytes[0].begin()));
}

void GraphicsSceneFileLoaderTests::standardImageAliasesKeepCodesAndExistingDecode()
{
    enum class Packing { Packed, LowBits, PackedPairs };
    struct Fixture
    {
        std::uint32_t code; Packing packing; int bits; int channels;
        bool checkColor = false; bool bgr = false; bool checkBiColor = false; bool gev = false;
    };
    // Exact official PFNC identifiers + independently stated typed semantics.
    std::vector<Fixture> fixtures = {
        {0x01080001U, Packing::Packed, 8, 1},
        {0x01100003U, Packing::LowBits, 10, 1},
        {0x01100005U, Packing::LowBits, 12, 1},
        {0x01100025U, Packing::LowBits, 14, 1},
        {0x01100007U, Packing::Packed, 16, 1},
        {0x010A0046U, Packing::Packed, 10, 1},
        {0x010C0047U, Packing::Packed, 12, 1},
        {0x010E0104U, Packing::Packed, 14, 1},
        {0x01080008U, Packing::Packed, 8, 1},
        {0x0110000CU, Packing::LowBits, 10, 1},
        {0x01100010U, Packing::LowBits, 12, 1},
        {0x01100109U, Packing::LowBits, 14, 1},
        {0x0110002EU, Packing::Packed, 16, 1},
        {0x010A0056U, Packing::Packed, 10, 1},
        {0x010C0057U, Packing::Packed, 12, 1},
        {0x010E0105U, Packing::Packed, 14, 1},
        {0x01080009U, Packing::Packed, 8, 1},
        {0x0110000DU, Packing::LowBits, 10, 1},
        {0x01100011U, Packing::LowBits, 12, 1},
        {0x0110010AU, Packing::LowBits, 14, 1},
        {0x0110002FU, Packing::Packed, 16, 1},
        {0x010A0058U, Packing::Packed, 10, 1},
        {0x010C0059U, Packing::Packed, 12, 1},
        {0x010E0106U, Packing::Packed, 14, 1},
        {0x0108000AU, Packing::Packed, 8, 1},
        {0x0110000EU, Packing::LowBits, 10, 1},
        {0x01100012U, Packing::LowBits, 12, 1},
        {0x0110010BU, Packing::LowBits, 14, 1},
        {0x01100030U, Packing::Packed, 16, 1},
        {0x010A0054U, Packing::Packed, 10, 1},
        {0x010C0055U, Packing::Packed, 12, 1},
        {0x010E0107U, Packing::Packed, 14, 1},
        {0x0108000BU, Packing::Packed, 8, 1},
        {0x0110000FU, Packing::LowBits, 10, 1},
        {0x01100013U, Packing::LowBits, 12, 1},
        {0x0110010CU, Packing::LowBits, 14, 1},
        {0x01100031U, Packing::Packed, 16, 1},
        {0x010A0052U, Packing::Packed, 10, 1},
        {0x010C0053U, Packing::Packed, 12, 1},
        {0x010E0108U, Packing::Packed, 14, 1},
        {0x02180014U, Packing::Packed, 8, 3},
        {0x02300033U, Packing::Packed, 16, 3},
        {0x02180015U, Packing::Packed, 8, 3},
        {0x0230004BU, Packing::Packed, 16, 3},
        // PFNC 2.5 §§3.2, 6.1.1, 7.3: named component sequence,
        // 8-bit alpha last, and independent low-bit 16-bit words for RGB10/12.
        {0x02200016U, Packing::Packed, 8, 4, true},
        {0x02200017U, Packing::Packed, 8, 4, true, true},
        {0x02300018U, Packing::LowBits, 10, 3, true},
        {0x02300019U, Packing::LowBits, 10, 3, true, true},
        {0x0230001AU, Packing::LowBits, 12, 3, true},
        {0x0230001BU, Packing::LowBits, 12, 3, true, true},
        // PFNC 2.5 §3.1.8: two components at each pixel, with a
        // repeated horizontal RGBG or BGRG phase, not a Bayer-like row phase.
        {0x021000A5U, Packing::Packed, 8, 2, false, false, true},
        {0x022000A7U, Packing::LowBits, 10, 2, false, false, true},
        {0x021400A8U, Packing::Packed, 10, 2, false, false, true},
        {0x022000ABU, Packing::LowBits, 12, 2, false, false, true},
        {0x021800ACU, Packing::Packed, 12, 2, false, false, true},
        {0x021000A6U, Packing::Packed, 8, 2, false, true, true},
        {0x022000A9U, Packing::LowBits, 10, 2, false, true, true},
        {0x021400AAU, Packing::Packed, 10, 2, false, true, true},
        {0x022000ADU, Packing::LowBits, 12, 2, false, true, true},
        {0x021800AEU, Packing::Packed, 12, 2, false, true, true},
        // GigE Vision paired samples; deliberately distinct from PFNC p.
        {0x010C0004U, Packing::PackedPairs, 10, 1, false, false, false, true},
        {0x010C0006U, Packing::PackedPairs, 12, 1, false, false, false, true},
        {0x010C0026U, Packing::PackedPairs, 10, 1, false, false, false, true},
        {0x010C0027U, Packing::PackedPairs, 10, 1, false, false, false, true},
        {0x010C0028U, Packing::PackedPairs, 10, 1, false, false, false, true},
        {0x010C0029U, Packing::PackedPairs, 10, 1, false, false, false, true},
        {0x010C002AU, Packing::PackedPairs, 12, 1, false, false, false, true},
        {0x010C002BU, Packing::PackedPairs, 12, 1, false, false, false, true},
        {0x010C002CU, Packing::PackedPairs, 12, 1, false, false, false, true},
        {0x010C002DU, Packing::PackedPairs, 12, 1, false, false, false, true},
    };
    for (const auto& fixture : GraphicsStandardHighDepthColorFixture::cases)
        fixtures.push_back({fixture.code, fixture.bitPacked || fixture.bits == 16 ? Packing::Packed : Packing::LowBits,
            fixture.bits, fixture.channels, true, fixture.bgr});
    constexpr int height = 4;
    for (const auto& fixture : fixtures)
    {
        const int width = fixture.gev ? 6 : 5;
        const auto comment = QByteArray(fixture.gev ? "GigEVision 0x" : "PFNC 0x") + QByteArray::number(fixture.code, 16);
        const bool words = fixture.packing == Packing::LowBits || fixture.bits == 16;
        const int storedBits = words ? 16 : fixture.gev ? 12 : fixture.bits;
        const int active = (width * fixture.channels * storedBits + 7) / 8;
        // A padded RGBA row remains eligible for the existing direct QImage
        // view; the other byte layouts also exercise odd row padding.
        const int stride = active + (words ? 2 : fixture.channels == 4 ? 4 : 3);
        const unsigned mask = (1U << fixture.bits) - 1U;
        const auto sampleCode = [&](const int y, const int component) {
            return (mask / 4U + 53U * static_cast<unsigned>(component) + 137U * static_cast<unsigned>(y)) & mask;
        };
        // Encode normal PFNC samples independently of the existing reader,
        // with asymmetric padding and distinct values. PFNC exercises odd
        // widths; the qualified GEV layout uses complete sample pairs.
        std::vector<std::uint8_t> raw(stride * height, 0xA5U);
        for (int y = 0; y < height; ++y)
        {
            auto* row = raw.data() + y * stride;
            std::fill(row, row + active, std::uint8_t{0});
            if (fixture.gev)
            {
                // Basler CameraGrayArea's published GigE Vision MONO10/12
                // PACKED layout: high bytes bracket the low grouped nibbles.
                // Each 10-bit group's unused nibble bits stay zero.
                const unsigned lowBits = fixture.bits - 8;
                const unsigned lowMask = (1U << lowBits) - 1U;
                for (int x = 0; x < width; x += 2)
                {
                    const unsigned first = sampleCode(y, x), second = sampleCode(y, x + 1);
                    auto* pair = row + (x / 2) * 3;
                    pair[0] = static_cast<std::uint8_t>(first >> lowBits);
                    pair[1] = static_cast<std::uint8_t>((first & lowMask) | ((second & lowMask) << 4U));
                    pair[2] = static_cast<std::uint8_t>(second >> lowBits);
                }
            }
            else
                for (int i = 0; i < width * fixture.channels; ++i)
                    for (int bit = 0; bit < fixture.bits; ++bit)
                        if ((sampleCode(y, i) & (1U << bit)) != 0U)
                            row[(i * storedBits + bit) / 8] |= static_cast<std::uint8_t>(1U << ((i * storedBits + bit) % 8));
        }
        GraphicsSampleComponentLayout layout;
        layout.format = GraphicsFormatIdentity{fixture.gev ? GraphicsFormatAuthority::GigEVision : GraphicsFormatAuthority::Pfnc,
                         fixture.code, std::nullopt, {}};
        layout.extent = GraphicsSampleExtent{static_cast<std::uint64_t>(width), height};
        layout.parts.resize(1U);
        auto& part = layout.parts[0];
        part.kind = GraphicsSampleStorageKind::Raster;
        part.extent = layout.extent;
        part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, static_cast<std::uint64_t>(stride) * 8U};
        part.byteOrder = words ? GraphicsSampleByteOrder::LittleEndian : GraphicsSampleByteOrder::NotApplicable;
        part.bitOrder = fixture.packing == Packing::Packed && fixture.bits > 8 && !words
            ? GraphicsSampleBitOrder::LeastSignificantFirst : GraphicsSampleBitOrder::NotApplicable;
        // Only the corresponding GenTL namespace resolves the standard.
        auto transport = layout;
        transport.format = GraphicsFormatIdentity{GraphicsFormatAuthority::GenTL, fixture.code, fixture.gev ? 1U : 4U, {}};
        if (fixture.gev)
        {
            auto otherNamespace = transport;
            otherNamespace.format->namespaceCode = 4U;
            // This declared namespace is not a qualified GEV interpretation.
            // The image keeps the original, but its samples are not read.
            GraphicsFrameBuilder unqualified;
            const auto unknown = unqualified.addSourceComponent("original", otherNamespace,
                                                                {{raw.data(), raw.size()}});
            unqualified.addImage("view", unknown);
            const auto kept = unqualified.publish();
            QVERIFY2(kept, comment.constData());
            QVERIFY(!kept.value().read(kept.value().images().front().payload.channels[0]));
            QVERIFY(!GraphicsImageReader(imageHandle(kept.value())).isValid());
        }

        const GraphicsPixelFormat format = static_cast<GraphicsPixelFormat>(fixture.code);
        const auto expectedOrder = fixture.packing == Packing::LowBits ? ImageSampleOrder::LowBits
            : fixture.packing == Packing::PackedPairs ? ImageSampleOrder::PackedPairs : ImageSampleOrder::Packed;
        GraphicsFrameBuilder builder;
        auto* reserved = builder.reserve(raw.size());
        QVERIFY(reserved);
        std::memcpy(reserved, raw.data(), raw.size());
        const auto original = builder.addSourceComponent("original", transport, {{reserved, raw.size()}});
        builder.addImage("view", original);
        const auto published = builder.publish();
        QVERIFY2(published, comment.constData());
        const GraphicsImageHandle nativeHandle = imageHandle(published.value());
        const GraphicsImageReader reader(nativeHandle);
        QVERIFY(reader.isValid());
        const auto nativeBytes = imageBytes(nativeHandle);
        QCOMPARE(imageFormat(nativeHandle), format);
        QCOMPARE(reader.packing, expectedOrder);
        QCOMPARE(reader.stride, stride);
        QCOMPARE(reader.data(), static_cast<const std::uint8_t*>(reserved));
        QCOMPARE(reader.data(), published.value().firstSourceComponent()->payload.partBytes[0].data());
        QVERIFY(std::equal(raw.begin(), raw.end(), nativeBytes.begin()));
        std::size_t spans = 0U, bytes = 0U;
        auto count = [&](const auto& span, std::size_t, std::size_t) {
            if (!span.empty()) { ++spans; bytes += span.sizeBytes(); }
        };
        graphics_frame_detail::forEachSpan(published.value(), count);
        QCOMPARE(spans, std::size_t(1)); QCOMPARE(bytes, raw.size());

        // Compare the actual existing decoder's native sample reads and raster
        // output against the former typed path from the identical source.
        const GraphicsImageSource typed{raw.data(), width, height, format, stride, raw.size()};
        const auto legacy = GraphicsFrame::fromImage(typed);
        QImage former;
        if (fixture.checkBiColor)
        {
            // A BiColor group has two pixel columns; five columns leave the last group incomplete.
            QVERIFY2(!legacy, comment.constData());
        }
        else
        {
            QVERIFY2(legacy, comment.constData());
            const GraphicsImageHandle legacyImage = imageHandle(legacy.value());
            QImage legacyBuffer;
            former = NativeImageConversion::convertGraphicsImageToQImage(legacyImage, legacyBuffer, QSize{}, 1);
        }
        for (int y = 0; y < height; ++y)
            for (int i = 0; i < width * fixture.channels; ++i)
                QCOMPARE(NativePixelDecoding::readComponent(reader.data() + y * reader.stride, i, fixture.bits, reader.packing),
                         sampleCode(y, i));
        QImage nativeBuffer;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(reader, nativeBuffer, QSize{}, 1);
        QVERIFY2(!raster.isNull() && raster.size() == QSize(width, height), comment.constData());
        if (!fixture.checkBiColor)
            QVERIFY2(raster.size() == former.size(), comment.constData());
        if (format == GraphicsPixelFormat::RGBa8)
            QCOMPARE(raster.constBits(), reader.data()); // aligned RGBA uses the current direct QImage view
        for (int y = 0; y < raster.height(); ++y)
            for (int x = 0; x < raster.width(); ++x)
            {
                const auto color = raster.pixelColor(x, y);
                if (!fixture.checkBiColor)
                    QCOMPARE(color, former.pixelColor(x, y));
                if (fixture.checkColor)
                {
                    // Independent expected ordered channels from the exact
                    // source codes, retaining the original alpha; the existing
                    // display policy selects the high 8 significant bits.
                    const auto displayByte = [&](const int channel) {
                        return static_cast<int>(sampleCode(y, x * fixture.channels + channel) >> (fixture.bits - 8));
                    };
                    QCOMPARE(color.red(), displayByte(fixture.bgr ? 2 : 0));
                    QCOMPARE(color.green(), displayByte(1));
                    QCOMPARE(color.blue(), displayByte(fixture.bgr ? 0 : 2));
                    QCOMPARE(color.alpha(), fixture.channels == 4 ? displayByte(3) : 255);
                }
                if (fixture.checkBiColor)
                {
                    // The two actual measured channels must remain exact;
                    // the third color is interpolated only by the raster.
                    using C = GraphicsCpu::AnalysisPixelChannel;
                    const auto greenCode = sampleCode(y, 2 * x + 1);
                    const auto chromaticCode = sampleCode(y, 2 * x);
                    QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, C::Green) == greenCode);
                    QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, C::RedOrBlue) == chromaticCode);
                    QVERIFY(!GraphicsCpu::sampleAnalysisPixel(reader, x, y, C::Red));
                    const auto own = static_cast<int>(chromaticCode >> (fixture.bits - 8));
                    const auto green = static_cast<int>(greenCode >> (fixture.bits - 8));
                    const auto neighbor = [&](const int px) {
                        return static_cast<int>(sampleCode(y, 2 * px) >> (fixture.bits - 8));
                    };
                    const int left = x > 0 ? x - 1 : x + 1;
                    const int right = x + 1 < width ? x + 1 : x - 1;
                    const int other = (neighbor(left) + neighbor(right)) / 2;
                    const bool red = ((x & 1) == 0) != fixture.bgr;
                    QCOMPARE(color.red(), red ? own : other);
                    QCOMPARE(color.green(), green);
                    QCOMPARE(color.blue(), red ? other : own);
                }
            }

        // Original-value acceptance is separate from raster parity: the
        // canonical high-depth color alias must also read the full declared codes,
        // not the display-depth samples, in the actual Viewer's sampler.
        if (fixture.checkColor && fixture.bits > 8)
        {
            const auto plan = ImageDisplayPlan::resolve(reader, {});
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                {
                    const auto r = sampleCode(y, x * fixture.channels + (fixture.bgr ? 2 : 0));
                    const auto g = sampleCode(y, x * fixture.channels + 1);
                    const auto b = sampleCode(y, x * fixture.channels + (fixture.bgr ? 0 : 2));
                    using C = GraphicsCpu::AnalysisPixelChannel;
                    QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, C::Red) == r);
                    QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, C::Green) == g);
                    QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, C::Blue) == b);
                    const QPoint pixel(x, y);
                    auto hover = QStringLiteral("X%1 Y%2 | RGB %3 %4 %5").arg(x).arg(y).arg(r).arg(g).arg(b);
                    auto label = QStringLiteral("R %1\nG %2\nB %3").arg(r).arg(g).arg(b);
                    if (fixture.channels == 4)
                    {
                        const auto a = sampleCode(y, x * fixture.channels + 3);
                        QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, C::Alpha) == a);
                        hover += QStringLiteral(" | A %1").arg(a);
                        label += QStringLiteral("\nA %1").arg(a);
                    }
                    QCOMPARE(ImageHoverSampler::nativeHoverText(reader, plan, pixel), hover);
                    QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, pixel), label);
                }
        }

        // Actual aligned GFD source bytes and presentation references survive
        // the standard file path for each proven compatible interpretation.
        QByteArray encoded;
        QBuffer output(&encoded);
        QVERIFY(output.open(QIODevice::WriteOnly));
        QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(published.value(), output).success);
        output.close();
        QBuffer input(&encoded);
        QVERIFY(input.open(QIODevice::ReadOnly));
        const auto restored = GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local());
        QVERIFY2(restored.succeeded(), qPrintable(restored.diagnostic));
        const GraphicsImageHandle restoredHandle = imageHandle(restored.frame);
        const GraphicsImageReader restoredReader(restoredHandle);
        const auto& restoredRaw = restored.frame.firstSourceComponent()->payload;
        QCOMPARE(imageFormat(restoredHandle), format);
        QCOMPARE(restoredReader.packing, expectedOrder);
        QCOMPARE(restoredReader.stride, stride);
        QCOMPARE(restoredReader.data(), restoredRaw.partBytes[0].data());
        QVERIFY(restoredRaw.layout.format == transport.format);
        QVERIFY(std::equal(raw.begin(), raw.end(), restoredRaw.partBytes[0].begin()));
    }

    // A valid image-continuous packed Mono12p raster is an image that refers
    // to its original component; no byte-strided copy or rows are invented.
    GraphicsSampleComponentLayout continuous;
    continuous.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x010C0047U, std::nullopt, {}};
    continuous.extent = GraphicsSampleExtent{3U, 2U};
    continuous.parts.resize(1U);
    continuous.parts[0].kind = GraphicsSampleStorageKind::Raster;
    continuous.parts[0].extent = continuous.extent;
    continuous.parts[0].raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::ImageContinuous, std::nullopt};
    continuous.parts[0].bitOrder = GraphicsSampleBitOrder::LeastSignificantFirst;
    constexpr std::array<std::uint8_t, 9> packed{0x12, 0x50, 0x34, 0x78, 0xB6, 0x9A, 0xDE, 0x1C, 0xF0};
    GraphicsFrameBuilder rawBuilder;
    const auto rawOriginal = rawBuilder.addSourceComponent("original", continuous, {{packed.data(), packed.size()}});
    rawBuilder.addImage("view", rawOriginal);
    const auto rawOnly = rawBuilder.publish();
    QVERIFY(rawOnly && rawOnly.value().hasImage());
    QCOMPARE(imageFormat(imageHandle(rawOnly.value())), GraphicsPixelFormat::Mono12p);
    QVERIFY(GraphicsImageReader(imageHandle(rawOnly.value())).isValid());
    QVERIFY(std::equal(packed.begin(), packed.end(), rawOnly.value().firstSourceComponent()->payload.partBytes[0].begin()));

    // §6.7 also permits this ordinary tightly packed RGB10p frame:
    // width 3 consumes 90 bits per line, the second row begins inside a
    // byte. The 180-bit image is stored in 23 bytes without a row gap.
    // Preserve it as original data; the byte-strided typed reader cannot
    // project it by inventing row boundaries.
    continuous.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x021E005CU, std::nullopt, {}};
    std::array<std::uint8_t, 23> tightColor{};
    for (std::size_t i = 0; i < 18U; ++i)
    {
        const unsigned code = 0x121U + static_cast<unsigned>(i) * 7U;
        for (unsigned bit = 0; bit < 10U; ++bit)
            if ((code & (1U << bit)) != 0U)
                tightColor[(i * 10U + bit) / 8U] |= static_cast<std::uint8_t>(1U << ((i * 10U + bit) % 8U));
    }
    GraphicsFrameBuilder tightBuilder;
    const auto tightOriginal = tightBuilder.addSourceComponent("original", continuous, {{tightColor.data(), tightColor.size()}});
    tightBuilder.addImage("view", tightOriginal);
    const auto tightFrame = tightBuilder.publish();
    QVERIFY(tightFrame && tightFrame.value().hasImage());
    QCOMPARE(imageFormat(imageHandle(tightFrame.value())), GraphicsPixelFormat::RGB10p);
    QVERIFY(GraphicsImageReader(imageHandle(tightFrame.value())).isValid());
    const auto& tightSource = tightFrame.value().firstSourceComponent()->payload;
    QVERIFY(tightSource.layout.format == continuous.format);
    QVERIFY(tightSource.layout.parts[0].raster->boundary == GraphicsSampleRowBoundary::ImageContinuous);
    QVERIFY(std::equal(tightColor.begin(), tightColor.end(), tightSource.partBytes[0].begin()));

    // The separate RGB10p32 identity has two padding bits in each pixel,
    // not a contiguous 30-bit component sequence. Ordinary zero-valued
    // pixels in that layout cannot alias the densely packed typed raster;
    // a qualified explicit RGB10p32 interpretation is derived separately.
    continuous.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x0220001DU, std::nullopt, {}};
    continuous.parts[0].raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 96U};
    constexpr std::array<std::uint8_t, 24> paddedPixels{};
    GraphicsFrameBuilder paddedBuilder;
    const auto paddedOriginal = paddedBuilder.addSourceComponent("original", continuous, {{paddedPixels.data(), paddedPixels.size()}});
    paddedBuilder.addImage("view", paddedOriginal);
    const auto padded = paddedBuilder.publish();
    QVERIFY(padded && padded.value().hasImage());
    const GraphicsImageHandle paddedImage = imageHandle(padded.value());
    QCOMPARE(imageFormat(paddedImage), GraphicsPixelFormat::RGB10p32);
    QVERIFY(GraphicsImageReader(paddedImage).isValid());
    const GraphicsImageReader paddedReader(paddedImage);
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 3; ++x)
            for (std::size_t channel = 0U; channel < 3U; ++channel)
                QCOMPARE(paddedReader.stored(channel, x, y), 0.0);
}

void GraphicsSceneFileLoaderTests::standardWideMonoAliasesKeepOriginalValues()
{
    using namespace GraphicsStandardWideMonoSourceFixture;
    using C = GraphicsCpu::AnalysisPixelChannel;
    for (const auto& fixture : cases)
    {
        const auto raw = bytes(fixture);
        auto reported = layout(fixture.code);
        GraphicsFrameBuilder builder;
        auto* original = builder.reserve(raw.size());
        QVERIFY(original);
        std::memcpy(original, raw.data(), raw.size());
        const auto source = builder.addSourceComponent("original", reported, {{original, raw.size()}});
        builder.addImage("view", source);
        const auto frame = builder.publish();
        QVERIFY(frame);
        const GraphicsImageHandle frameImage = imageHandle(frame.value());
        QCOMPARE(GraphicsImageReader(frameImage).data(), static_cast<const std::uint8_t*>(original));
        const auto check = [&](const GraphicsFrame& value) {
            const auto& source = value.firstSourceComponent()->payload;
            const GraphicsImageHandle image = imageHandle(value);
            const GraphicsImageReader reader(image);
            QVERIFY(source.layout.format == reported.format);
            QCOMPARE(source.layout.parts[0].byteOrder, nativeOrder());
            QCOMPARE(imageFormat(image), fixture.format);
            QCOMPARE(reader.packing, ImageSampleOrder::Packed);
            QCOMPARE(reader.stride, stride);
            QCOMPARE(reader.data(), source.partBytes[0].data());
            QVERIFY(std::equal(raw.begin(), raw.end(), source.partBytes[0].begin()));
            const auto plan = ImageDisplayPlan::resolve(reader, {});
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                {
                    const auto expected = fixture.values[y * width + x];
                    QVERIFY(graphicsImageScalarAt(reader, x, y) == expected);
                    QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, C::Raw) == expected);
                    const auto hover = ImageHoverSampler::nativeHoverText(reader, plan, QPoint(x, y));
                    const auto prefix = QStringLiteral("X%1 Y%2 | Mono ").arg(x).arg(y);
                    QVERIFY(hover.startsWith(prefix));
                    bool ok = false;
                    const auto code = hover.mid(prefix.size());
                    if (fixture.floating)
                    {
                        // Nine significant digits in the full hover roundtrip
                        // the original binary32, unlike the compact zoom label.
                        const float roundtrip = code.toFloat(&ok);
                        QVERIFY(ok && static_cast<double>(roundtrip) == expected);
                    }
                    else
                    {
                        const auto integer = code.toULongLong(&ok);
                        QVERIFY(ok && static_cast<double>(integer) == expected);
                        QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(x, y)), code);
                    }
                }
            const auto firstHover = ImageHoverSampler::nativeHoverText(reader, plan, QPoint(0, 0));
            const auto secondHover = ImageHoverSampler::nativeHoverText(reader, plan, QPoint(1, 0));
            QVERIFY(firstHover.section(QStringLiteral(" | Mono "), 1)
                != secondHover.section(QStringLiteral(" | Mono "), 1));
            if (fixture.floating)
            {
                // Preserve and distinguish the existing intentional compact
                // overlay policy from the authoritative hover/sample access.
                QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(0, 0)), QStringLiteral("1"));
                QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(1, 0)), QStringLiteral("1"));
            }
            else
            {
                QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(0, 0)), QStringLiteral("16777216"));
                QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(1, 0)), QStringLiteral("16777217"));
            }
            std::size_t spans = 0U, readable = 0U;
            auto count = [&](const auto& span, std::size_t, std::size_t) {
                if (!span.empty()) { ++spans; readable += span.sizeBytes(); }
            };
            graphics_frame_detail::forEachSpan(value, count);
            QCOMPARE(spans, std::size_t(1));
            QCOMPARE(readable, raw.size());
        };
        check(frame.value());

        // The real wide-scalar raster path remains the same as its existing
        // typed input; the original source codes are not display colors.
        const GraphicsImageSource typed{raw.data(), width, height, fixture.format, stride, raw.size()};
        const auto reference = GraphicsFrame::fromImage(typed);
        QVERIFY(reference);
        QImage nativeBuffer, referenceBuffer;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(
            frameImage, nativeBuffer, QSize{}, 1);
        const auto before = NativeImageConversion::convertGraphicsImageToQImage(
            imageHandle(reference.value()), referenceBuffer, QSize{}, 1);
        QVERIFY(!raster.isNull());
        QCOMPARE(raster, before);

        QByteArray encoded;
        QBuffer output(&encoded);
        QVERIFY(output.open(QIODevice::WriteOnly));
        QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame.value(), output).success);
        output.close();
        QBuffer input(&encoded);
        QVERIFY(input.open(QIODevice::ReadOnly));
        const auto restored = GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local());
        QVERIFY2(restored.succeeded(), qPrintable(restored.diagnostic));
        check(restored.frame);

        // The same standard numeric ID can arrive in a different actual
        // byte order or without a report. It is still a valid raw source,
        // not a native typed scalar interpretation.
        const auto foreignOrder = nativeOrder() == GraphicsSampleByteOrder::LittleEndian
            ? GraphicsSampleByteOrder::BigEndian : GraphicsSampleByteOrder::LittleEndian;
        for (const auto order : {foreignOrder, GraphicsSampleByteOrder::Unspecified})
        {
            auto other = reported;
            other.parts[0].byteOrder = order;
            auto otherBytes = raw;
            if (order == foreignOrder)
                for (int y = 0; y < height; ++y)
                    for (int x = 0; x < width; ++x)
                    {
                        auto* word = otherBytes.data() + y * stride + x * 4;
                        std::reverse(word, word + 4);
                    }
            GraphicsFrameBuilder sourceOnly;
            sourceOnly.addSourceComponent("original", other, {{otherBytes.data(), otherBytes.size()}});
            const auto preserved = sourceOnly.publish();
            QVERIFY(preserved && !preserved.value().hasImage());
            const auto& originalOnly = preserved.value().firstSourceComponent()->payload;
            QCOMPARE(originalOnly.layout.parts[0].byteOrder, order);
            QVERIFY(std::equal(otherBytes.begin(), otherBytes.end(), originalOnly.partBytes[0].begin()));
        }
    }
}

void GraphicsSceneFileLoaderTests::standardYcbcr422AliasesKeepOriginalValues()
{
    using namespace GraphicsStandardYcbcr422SourceFixture;
    using C = GraphicsCpu::AnalysisPixelChannel;
    for (const auto& fixture : cases)
    {
        const auto raw = bytes(fixture);
        const auto reported = layout(fixture.code);
        GraphicsFrameBuilder builder;
        auto* original = builder.reserve(raw.size());
        QVERIFY(original);
        std::memcpy(original, raw.data(), raw.size());
        const auto sourceHandle = builder.addSourceComponent("original", reported, {{original, raw.size()}});
        builder.addImage("view", sourceHandle);
        const auto frame = builder.publish();
        QVERIFY(frame);
        QCOMPARE(GraphicsImageReader(imageHandle(frame.value())).data(), static_cast<const std::uint8_t*>(original));
        const auto check = [&](const GraphicsFrame& value) {
            const auto& source = value.firstSourceComponent()->payload;
            const GraphicsImageHandle image = imageHandle(value);
            const GraphicsImageReader reader(image);
            QVERIFY(source.layout.format == reported.format);
            QCOMPARE(source.layout.parts[0].raster->rowStrideBits.value(), std::uint64_t(stride * 8));
            QCOMPARE(imageFormat(image), fixture.format);
            QCOMPARE(reader.packing, ImageSampleOrder::Packed);
            QCOMPARE(reader.stride, stride);
            QCOMPARE(reader.data(), source.partBytes[0].data());
            QVERIFY(std::equal(raw.begin(), raw.end(), source.partBytes[0].begin()));
            QImage buffer;
            const auto raster = NativeImageConversion::convertGraphicsImageToQImage(reader, buffer, QSize{}, 1);
            QCOMPARE(raster.size(), QSize(width, height));
            auto context = GraphicsFrameContext::local();
            const auto decoded = GraphicsCpu::decodeYcbcr422(context, reader);
            QVERIFY(decoded);
            QCOMPARE(imageFormat(decoded.value()), GraphicsPixelFormat::RGBa8);
            const GraphicsImageReader decodedReader(decoded.value());
            QCOMPARE(decodedReader.stride, width * 4);
            QVERIFY(imageBytes(decoded.value()).allocation() != imageBytes(image).allocation());
            const auto plan = ImageDisplayPlan::resolve(reader, {});
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                {
                    const auto expected = codes[y * width + x];
                    QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, C::Luma) == expected.y);
                    QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, C::ChromaBlue) == expected.cb);
                    QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, C::ChromaRed) == expected.cr);
                    const auto& color = rgb[y * width + x];
                    QCOMPARE(raster.pixelColor(x, y), QColor(color[0], color[1], color[2], 255));
                    const auto* rgba = decodedReader.data() + y * decodedReader.stride + 4 * x;
                    for (std::size_t ch = 0U; ch < 3U; ++ch) QCOMPARE(int(rgba[ch]), color[ch]);
                    QCOMPARE(int(rgba[3]), 255);
                    const auto hover = ImageHoverSampler::nativeHoverText(reader, plan, QPoint(x, y));
                    QCOMPARE(hover, QStringLiteral("X%1 Y%2 | YCbCr %3 %4 %5 | RGB %6 %7 %8")
                        .arg(x).arg(y).arg(expected.y).arg(expected.cb).arg(expected.cr)
                        .arg(color[0]).arg(color[1]).arg(color[2]));
                    QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(x, y)),
                        QStringLiteral("Y %1\nCb %2\nCr %3").arg(expected.y).arg(expected.cb).arg(expected.cr));
                }
            std::size_t spans = 0U, readable = 0U;
            auto count = [&](const auto& span, std::size_t, std::size_t) {
                if (!span.empty()) { ++spans; readable += span.sizeBytes(); }
            };
            graphics_frame_detail::forEachSpan(value, count);
            QCOMPARE(spans, std::size_t(1));
            QCOMPARE(readable, raw.size());
            QVERIFY(std::equal(raw.begin(), raw.end(), source.partBytes[0].begin()));
        };
        check(frame.value());

        QByteArray encoded;
        QBuffer output(&encoded);
        QVERIFY(output.open(QIODevice::WriteOnly));
        QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame.value(), output).success);
        output.close();
        QBuffer input(&encoded);
        QVERIFY(input.open(QIODevice::ReadOnly));
        const auto restored = GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local());
        QVERIFY2(restored.succeeded(), qPrintable(restored.diagnostic));
        check(restored.frame);
    }

    // Same group shape, different normative colorimetry. The limited-range
    // identities keep their original samples and color description.
    for (const auto code : {0x0210003EU, 0x02100041U, 0x02100044U, 0x02100045U})
    {
        auto raw = bytes(cases[0]);
        raw[11] = 16; raw[13] = 235; raw[15] = 200; raw[16] = 16; raw[17] = 20; raw[18] = 240;
        if (code == 0x02100044U || code == 0x02100045U)
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width * 2; x += 2)
                    std::swap(raw[y * stride + x], raw[y * stride + x + 1]);
        const auto reported = layout(code);
        GraphicsFrameBuilder builder;
        builder.addSourceComponent("original", reported, {{raw.data(), raw.size()}});
        const auto frame = builder.publish();
        QVERIFY(frame && !frame.value().hasImage());
        QVERIFY(frame.value().firstSourceComponent()->payload.layout.format == reported.format);
        QVERIFY(std::equal(raw.begin(), raw.end(), frame.value().firstSourceComponent()->payload.partBytes[0].begin()));
    }
}

namespace
{
void checkMonoSourceContainers(const GraphicsFrame& frame, GraphicsFrameContext& context,
    const std::function<void(const GraphicsFrame&)>& check)
{
    // The original physical sample span is transported once; the image refers to it.
    struct RelocatedSpans final : GraphicsSampleLocator, GraphicsSampleProvider
    {
        std::array<GraphicsSpan<std::uint8_t>, 1> source, destination;
        mutable std::size_t located = 0U, provided = 0U;
        GraphicsResult<GraphicsStoragePlace> locate(const void* data, std::size_t size, std::size_t) const noexcept override
        {
            for (std::uint32_t i = 0U; i < source.size(); ++i)
                if (source[i].data() == data && source[i].size() == size)
                {
                    ++located;
                    return GraphicsStoragePlace{i, 0U};
                }
            return GraphicsFrameError::InvalidInput;
        }
        GraphicsResult<GraphicsSpan<std::uint8_t>> samples(const GraphicsStoragePlace& place, std::uint64_t size,
            std::size_t) const noexcept override
        {
            if (place.storage >= destination.size() || place.offset != 0U || destination[place.storage].size() != size)
                return GraphicsFrameError::InvalidInput;
            ++provided;
            return destination[place.storage];
        }
    } relocation;
    relocation.source = {frame.firstSourceComponent()->payload.partBytes[0]};
    GraphicsSampleComponentLayout rawLayout;
    rawLayout.parts.resize(relocation.source.size());
    GraphicsFrameBuilder storage(context);
    storage.addSourceComponent("record-storage", rawLayout,
        {{relocation.source[0].data(), relocation.source[0].size()}});
    const auto copied = storage.publish();
    QVERIFY(copied);
    std::copy_n(copied.value().firstSourceComponent()->payload.partBytes.begin(),
        relocation.destination.size(), relocation.destination.begin());
    std::vector<std::uint8_t> record;
    QVERIFY(writeGraphicsFrameRecord(frame, relocation, record));
    QCOMPARE(relocation.located, std::size_t(1));
    const auto transported = readGraphicsFrameRecord(record.data(), record.size(), relocation, context);
    QVERIFY(transported);
    QCOMPARE(relocation.provided, std::size_t(1));
    check(transported.value());
    QVERIFY(transported.value().firstSourceComponent()->payload.partBytes[0].data() != relocation.source[0].data());
    QCOMPARE(imageBytes(transported.value()).data(),
             transported.value().firstSourceComponent()->payload.partBytes[0].data());

    QByteArray encoded;
    QBuffer output(&encoded);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame, output).success);
    output.close();
    QBuffer input(&encoded);
    QVERIFY(input.open(QIODevice::ReadOnly));
    const auto restored = GraphicsSceneFileIO::readGraphicsFrame(input, context);
    QVERIFY2(restored.succeeded(), qPrintable(restored.diagnostic));
    check(restored.frame);
}
} // namespace

void GraphicsSceneFileLoaderTests::standardLowBitMonoDerivedViewKeepsOriginalCodes_data()
{
    QTest::addColumn<int>("formatIndex");
    QTest::addColumn<bool>("continuous");
    QTest::newRow("mono2p") << 0 << false;
    QTest::newRow("mono4p") << 1 << false;
    QTest::newRow("mono2p-continuous") << 0 << true;
    QTest::newRow("mono4p-continuous") << 1 << true;
}

void GraphicsSceneFileLoaderTests::standardLowBitMonoDerivedViewKeepsOriginalCodes()
{
    using namespace GraphicsStandardLowBitMonoSourceFixture;
    QFETCH(int, formatIndex);
    const auto& spec = formats[formatIndex];
    QFETCH(bool, continuous);
    const auto declared = continuous ? continuousLayout(spec) : layout(spec);
    const auto raw = continuous ? continuousBytes(spec)
        : std::vector<std::uint8_t>(spec.bytes.begin(), spec.bytes.end());
    auto context = GraphicsFrameContext::local();
    const auto original = sourceFrame(context, spec, continuous);
    QVERIFY(original && !original.value().hasImage());
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("low-bit.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(original.value(), path).success);
    const auto* service = configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened = service->load(path, context);
    QVERIFY2(opened.succeeded(), qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(), std::size_t(1));
    const GraphicsFrame& projected = *opened.sources.front().root;
    const auto check = [&](const GraphicsFrame& frame) {
        QCOMPARE(frame.images().size(), std::size_t(1));
        QCOMPARE(frame.sourceComponents().size(), std::size_t(1));
        const auto& source = *frame.firstSourceComponent();
        const GraphicsImageHandle image = imageHandle(frame);
        const GraphicsImageReader reader(image);
        QVERIFY(reader.isValid());
        QCOMPARE(image->channels.front().componentId, source.descriptor.id);
        QVERIFY(image.descriptor().derivedFromSources.empty());
        QVERIFY(source.payload.layout.format == declared.format);
        QCOMPARE(source.payload.layout.parts[0].source.partId.value(), std::uint64_t(3));
        QCOMPARE(source.payload.layout.parts[0].raster->boundary, declared.parts[0].raster->boundary);
        QVERIFY(source.payload.layout.parts[0].raster->rowStrideBits == declared.parts[0].raster->rowStrideBits);
        QCOMPARE(source.payload.layout.parts[0].bitOrder, GraphicsSampleBitOrder::LeastSignificantFirst);
        QCOMPARE(source.payload.partBytes[0].size(), raw.size());
        QVERIFY(std::equal(raw.begin(), raw.end(), source.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(source.descriptor.capture, original.value().firstSourceComponent()->descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor().capture, source.descriptor.capture));
        QCOMPARE(frame.metadata().frameIndex.value(), std::uint64_t(31));
        QCOMPARE(imageFormat(image), static_cast<GraphicsPixelFormat>(spec.code));
        QCOMPARE(reader.info.componentBits, spec.bits);
        QCOMPARE(imageBytes(image).data(), source.payload.partBytes[0].data());
        QVERIFY(imageBytes(image).allocation() == source.payload.partBytes[0].allocation());
        QCOMPARE(image->width, width);
        QCOMPARE(image->height, height);
        const auto codes = imageCodes(image);
        QCOMPARE(codes.size(), std::size_t(width * height));
        for (std::size_t i = 0U; i < codes.size(); ++i)
            QCOMPARE(codes[i], static_cast<double>(spec.samples[i]));
        const GraphicsImageHandle displayable = NativeImageConversion::displayableImage(image);
        QVERIFY(displayable);
        const auto plan = ImageDisplayPlan::resolve(displayable, {});
        QImage scratch;
        ImageDisplayTransform transform;
        transform.setNativeSourceImage(displayable, plan, scratch, {}, 1);
        const auto raster = transform.displayImage();
        QCOMPARE(raster.size(), QSize(width, height));
        QCOMPARE(raster.format(), QImage::Format_Grayscale8);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto code = spec.samples[y * width + x];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, GraphicsCpu::AnalysisPixelChannel::Raw) == code);
                QCOMPARE(ImageHoverSampler::nativeHoverText(reader, plan, QPoint(x, y)),
                    QStringLiteral("X%1 Y%2 | Mono %3").arg(x).arg(y).arg(code));
                QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(x, y)), QString::number(code));
                const int shade = int(code) << (8 - spec.bits); // Existing low-bit Mono window policy.
                QCOMPARE(raster.pixelColor(x, y), QColor(shade, shade, shade));
            }
    };
    check(projected);

    checkMonoSourceContainers(projected, context, check);
}

void GraphicsSceneFileLoaderTests::standardHighBitContinuousDerivedViewKeepsOriginalCodes_data()
{
    QTest::addColumn<int>("formatIndex");
    QTest::addColumn<int>("reportMode");
    QTest::newRow("mono10p") << 0 << 0;
    QTest::newRow("mono12p") << 1 << 0;
    QTest::newRow("mono14p") << 2 << 0;
    QTest::newRow("mono12p-exact-part-report") << 1 << 1;
    QTest::newRow("mono14p-component-report") << 2 << 2;
}

void GraphicsSceneFileLoaderTests::standardHighBitContinuousDerivedViewKeepsOriginalCodes()
{
    namespace High = GraphicsStandardContinuousHighMonoSourceFixture;
    QFETCH(int, formatIndex);
    QFETCH(int, reportMode);
    const auto& spec = High::cases[formatIndex];
    const auto declared = High::layout(spec);
    auto context = GraphicsFrameContext::local();
    const auto original = High::sourceFrame(context, spec, reportMode);
    QVERIFY(original && !original.value().hasImage());
    const auto& originalSource = *original.value().firstSourceComponent();
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("high-bit.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(original.value(), path).success);
    const auto* service = configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened = service->load(path, context);
    QVERIFY2(opened.succeeded(), qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(), std::size_t(1));
    const GraphicsFrame& projected = *opened.sources.front().root;

    const auto check = [&](const GraphicsFrame& frame) {
        QCOMPARE(frame.images().size(), std::size_t(1));
        QCOMPARE(frame.sourceComponents().size(), std::size_t(1));
        const auto& source = *frame.firstSourceComponent();
        const GraphicsImageHandle image = imageHandle(frame);
        const GraphicsImageReader reader(image);
        QVERIFY(reader.isValid());
        QVERIFY(source.payload.layout.format == declared.format);
        QCOMPARE(source.payload.layout.parts[0].source.partId.value(), std::uint64_t(3));
        QCOMPARE(source.payload.layout.parts[0].raster->boundary, GraphicsSampleRowBoundary::ImageContinuous);
        QVERIFY(!source.payload.layout.parts[0].raster->rowStrideBits);
        QCOMPARE(source.payload.layout.parts[0].bitOrder, GraphicsSampleBitOrder::LeastSignificantFirst);
        QCOMPARE(source.payload.partBytes[0].size(), spec.bytes.size());
        QVERIFY(std::equal(spec.bytes.begin(), spec.bytes.end(), source.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(source.descriptor.capture, originalSource.descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor().capture, source.descriptor.capture));
        QCOMPARE(frame.metadata().frameIndex.value(), std::uint64_t(81));
        QCOMPARE(image->channels.front().componentId, source.descriptor.id);
        QVERIFY(image.descriptor().derivedFromSources.empty());

        const auto coverage = frame.imageRasterCoverage(image.descriptor().id);
        QCOMPARE(coverage.has_value(), reportMode != 0);
        QCOMPARE(source.descriptor.rasterCoverage.has_value(), reportMode != 0);
        if (coverage)
        {
            QCOMPARE(coverage->resourceId, std::string_view(source.descriptor.id));
            QCOMPARE(coverage->report->sourcePartIndex, originalSource.descriptor.rasterCoverage->sourcePartIndex);
        }
        QCOMPARE(imageFormat(image), static_cast<GraphicsPixelFormat>(spec.code));
        QCOMPARE(reader.info.componentBits, spec.bits);
        QCOMPARE(image->width, High::width);
        QCOMPARE(image->height, High::height);
        QCOMPARE(imageBytes(image).data(), source.payload.partBytes[0].data());
        QVERIFY(imageBytes(image).allocation() == source.payload.partBytes[0].allocation());
        const auto codes = imageCodes(image);
        QCOMPARE(codes.size(), std::size_t(High::width * High::height));
        for (std::size_t i = 0U; i < codes.size(); ++i)
            QCOMPARE(codes[i], static_cast<double>(spec.samples[i]));
        const GraphicsImageHandle displayable = NativeImageConversion::displayableImage(image);
        QVERIFY(displayable);
        const auto plan = ImageDisplayPlan::resolve(displayable, {});
        QImage scratch;
        ImageDisplayTransform transform;
        transform.setNativeSourceImage(displayable, plan, scratch, {}, 1);
        const auto raster = transform.displayImage();
        QCOMPARE(raster.size(), QSize(High::width, High::height));
        QCOMPARE(raster.format(), QImage::Format_Grayscale8);
        for (int y = 0; y < High::height; ++y)
            for (int x = 0; x < High::width; ++x)
            {
                const auto code = spec.samples[y * High::width + x];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, GraphicsCpu::AnalysisPixelChannel::Raw) == code);
                const int shade = int(code) >> (spec.bits - 8);
                QCOMPARE(raster.pixelColor(x, y), QColor(shade, shade, shade));
                if (coverage)
                    QCOMPARE(graphicsRasterCoverageAt(coverage->report->coverage, x, y),
                        graphicsRasterCoverageAt(originalSource.descriptor.rasterCoverage->coverage, x, y));
                const QString pixelLabel = reportMode && x == 2
                    ? (y == 0 ? QStringLiteral("Unavailable") : QStringLiteral("Unknown"))
                    : QString::number(code);
                QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(x, y), coverage), pixelLabel);
            }
    };
    check(projected);
    checkMonoSourceContainers(projected, context, check);
}

void GraphicsSceneFileLoaderTests::standardHighBitLinePaddedAliasesStayNative_data()
{
    QTest::addColumn<int>("formatIndex");
    QTest::newRow("mono10p-line") << 0;
    QTest::newRow("mono12p-line") << 1;
    QTest::newRow("mono14p-line") << 2;
}

void GraphicsSceneFileLoaderTests::standardHighBitLinePaddedAliasesStayNative()
{
    namespace High = GraphicsStandardContinuousHighMonoSourceFixture;
    QFETCH(int, formatIndex);
    const auto& spec = High::cases[formatIndex];
    const auto& bytes = High::lineBytes[formatIndex];
    auto layout = High::layout(spec);
    const auto stride = (High::width * spec.bits + 7) / 8;
    layout.parts.front().raster = GraphicsRasterLayout{
        GraphicsSampleRowBoundary::LinePadded, static_cast<std::uint64_t>(stride * 8)};
    GraphicsFrameBuilder builder;
    const auto sourceComponent = builder.addSourceComponent("highbit-line", layout, {{bytes.data(), bytes.size()}});
    builder.addImage("native", sourceComponent);
    const auto frame = builder.publish();
    QVERIFY(frame && frame.value().hasImage());
    const auto& source = *frame.value().firstSourceComponent();
    const GraphicsImageHandle image = imageHandle(frame.value());
    const GraphicsImageReader reader(image);
    QVERIFY(reader.isValid());
    QCOMPARE(imageFormat(image), static_cast<GraphicsPixelFormat>(spec.code));
    QCOMPARE(reader.packing, ImageSampleOrder::Packed);
    QCOMPARE(reader.stride, stride);
    QCOMPARE(reader.data(), source.payload.partBytes.front().data());
    QCOMPARE(image->channels.front().componentId, source.descriptor.id);
    QVERIFY(image.descriptor().derivedFromSources.empty());
    QVERIFY(std::equal(bytes.begin(), bytes.end(), source.payload.partBytes.front().begin()));
    for (int y = 0; y < High::height; ++y)
        for (int x = 0; x < High::width; ++x)
            QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, GraphicsCpu::AnalysisPixelChannel::Raw)
                == spec.samples[y * High::width + x]);
}

void GraphicsSceneFileLoaderTests::standardContinuousBayerDerivedViewKeepsCfaCodes_data()
{
    namespace Bayer = GraphicsStandardContinuousBayerSourceFixture;
    QTest::addColumn<int>("formatIndex");
    QTest::addColumn<int>("reportMode");
    for (int index = 0; index < int(std::size(Bayer::cases)); ++index)
        QTest::newRow(Bayer::cases[index].name) << index << 0;
    QTest::newRow("BayerRG12p-exact-part-report") << 5 << 1;
    QTest::newRow("BayerBG14p-component-report") << 11 << 2;
}

void GraphicsSceneFileLoaderTests::standardContinuousBayerDerivedViewKeepsCfaCodes()
{
    namespace Bayer = GraphicsStandardContinuousBayerSourceFixture;
    QFETCH(int, formatIndex);
    QFETCH(int, reportMode);
    const auto& spec = Bayer::cases[formatIndex];
    const auto& depth = Bayer::depths[spec.depthIndex];
    const auto declared = Bayer::layout(spec);
    auto context = GraphicsFrameContext::local();
    const auto original = Bayer::sourceFrame(context, spec, reportMode);
    QVERIFY(original && !original.value().hasImage());
    const auto& originalSource = *original.value().firstSourceComponent();
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("bayer.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(original.value(), path).success);
    const auto* service = configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened = service->load(path, context);
    QVERIFY2(opened.succeeded(), qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(), std::size_t(1));
    const GraphicsFrame& projected = *opened.sources.front().root;

    const auto check = [&](const GraphicsFrame& frame) {
        QCOMPARE(frame.images().size(), std::size_t(1));
        QCOMPARE(frame.sourceComponents().size(), std::size_t(1));
        const auto& source = *frame.firstSourceComponent();
        const GraphicsImageHandle image = imageHandle(frame);
        const GraphicsImageReader reader(image);
        QVERIFY(reader.isValid());
        QVERIFY(source.payload.layout.format == declared.format);
        QCOMPARE(source.payload.layout.parts[0].source.partId.value(), std::uint64_t(5));
        QCOMPARE(source.payload.layout.parts[0].raster->boundary, GraphicsSampleRowBoundary::ImageContinuous);
        QVERIFY(!source.payload.layout.parts[0].raster->rowStrideBits);
        QCOMPARE(source.payload.layout.parts[0].bitOrder, GraphicsSampleBitOrder::LeastSignificantFirst);
        QCOMPARE(source.payload.partBytes[0].size(), depth.bytes.size());
        QVERIFY(std::equal(depth.bytes.begin(), depth.bytes.end(), source.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(source.descriptor.capture, originalSource.descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor().capture, source.descriptor.capture));
        QCOMPARE(frame.metadata().frameIndex.value(), std::uint64_t(82));
        QCOMPARE(image->channels.front().componentId, source.descriptor.id);
        QVERIFY(image.descriptor().derivedFromSources.empty());

        const auto coverage = frame.imageRasterCoverage(image.descriptor().id);
        QCOMPARE(coverage.has_value(), reportMode != 0);
        QCOMPARE(source.descriptor.rasterCoverage.has_value(), reportMode != 0);
        if (coverage)
        {
            QCOMPARE(coverage->resourceId, std::string_view(source.descriptor.id));
            QCOMPARE(coverage->report->sourcePartIndex, originalSource.descriptor.rasterCoverage->sourcePartIndex);
        }
        QCOMPARE(imageFormat(image), static_cast<GraphicsPixelFormat>(spec.code));
        QCOMPARE(reader.info.componentBits, depth.bits);
        QVERIFY(reader.info.cfa != GraphicsImageCfaPattern::None);
        QCOMPARE(image->width, Bayer::width);
        QCOMPARE(image->height, Bayer::height);
        QCOMPARE(imageBytes(image).data(), source.payload.partBytes[0].data());
        QVERIFY(imageBytes(image).allocation() == source.payload.partBytes[0].allocation());
        const auto codes = imageCodes(image);
        QCOMPARE(codes.size(), std::size_t(Bayer::width * Bayer::height));
        for (std::size_t i = 0U; i < codes.size(); ++i)
            QCOMPARE(codes[i], static_cast<double>(depth.samples[i]));
        const GraphicsImageHandle displayable = NativeImageConversion::displayableImage(image);
        QVERIFY(displayable);
        const auto plan = ImageDisplayPlan::resolve(displayable, {});
        for (int y = 0; y < Bayer::height; ++y)
            for (int x = 0; x < Bayer::width; ++x)
            {
                const auto code = depth.samples[y * Bayer::width + x];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, GraphicsCpu::AnalysisPixelChannel::Raw) == code);
                if (coverage)
                    QCOMPARE(graphicsRasterCoverageAt(coverage->report->coverage, x, y),
                        graphicsRasterCoverageAt(originalSource.descriptor.rasterCoverage->coverage, x, y));
                const QChar phase = QChar::fromLatin1(spec.tile[(y % 2) * 2 + x % 2]);
                const QString pixelLabel = reportMode && x == 2
                    ? (y < 2 ? QStringLiteral("Unavailable") : QStringLiteral("Unknown"))
                    : QStringLiteral("Raw %1 %2").arg(phase).arg(code);
                QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(x, y), coverage), pixelLabel);
            }
    };
    check(projected);
    checkMonoSourceContainers(projected, context, check);
}

void GraphicsSceneFileLoaderTests::standardSignedMonoDerivedViewKeepsOriginalCodes()
{
    using namespace GraphicsStandardSignedMonoSourceFixture;
    const auto declared = layout();
    auto context = GraphicsFrameContext::local();
    const auto original = sourceFrame(context);
    QVERIFY(original && !original.value().hasImage());
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("signed.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(original.value(), path).success);
    const auto* service = configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened = service->load(path, context);
    QVERIFY2(opened.succeeded(), qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(), std::size_t(1));
    const GraphicsFrame& projected = *opened.sources.front().root;
    const auto check = [&](const GraphicsFrame& frame) {
        QCOMPARE(frame.sourceComponents().size(), std::size_t(1));
        QCOMPARE(frame.images().size(), std::size_t(1));
        const auto& src = *frame.firstSourceComponent();
        const GraphicsImageHandle image = imageHandle(frame);
        const GraphicsImageReader reader(image);
        QVERIFY(reader.isValid());
        QVERIFY(src.payload.layout.format == declared.format);
        QCOMPARE(src.payload.layout.parts[0].raster->rowStrideBits.value(), std::uint64_t(stride * 8));
        QCOMPARE(src.payload.partBytes[0].size(), bytes.size());
        QVERIFY(std::equal(bytes.begin(), bytes.end(), src.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(src.descriptor.capture, original.value().firstSourceComponent()->descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor().capture, src.descriptor.capture));
        QCOMPARE(frame.metadata().frameIndex.value(), std::uint64_t(51));
        QCOMPARE(image->channels.front().componentId, src.descriptor.id);
        QVERIFY(image.descriptor().derivedFromSources.empty());
        QCOMPARE(imageFormat(image), GraphicsPixelFormat::Mono8s);
        QCOMPARE(imageBytes(image).data(), src.payload.partBytes[0].data());
        QVERIFY(imageBytes(image).allocation() == src.payload.partBytes[0].allocation());
        QCOMPARE(image->width, width);
        QCOMPARE(image->height, height);
        const auto codes = imageCodes(image);
        QCOMPARE(codes.size(), std::size_t(width * height));
        for (std::size_t i = 0U; i < codes.size(); ++i)
            QCOMPARE(codes[i], static_cast<double>(samples[i]));
        const GraphicsImageHandle displayable = NativeImageConversion::displayableImage(image);
        QVERIFY(displayable);
        QImage scratch;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(displayable, scratch, {}, 1);
        QCOMPARE(raster.size(), QSize(width, height));
        const auto plan = ImageDisplayPlan::resolve(displayable, {});
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto value = samples[y * width + x];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, GraphicsCpu::AnalysisPixelChannel::Raw) == value);
                QCOMPARE(ImageHoverSampler::nativeHoverText(reader, plan, QPoint(x, y)),
                    QStringLiteral("X%1 Y%2 | Mono %3").arg(x).arg(y).arg(value));
                QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(x, y)), QString::number(value));
                // Auto grayscale uses the observed min/max; this normal
                // fixture contains both signed extrema, hence shade = code+128.
                QCOMPARE(raster.pixelColor(x, y), QColor(value + 128, value + 128, value + 128));
            }
    };
    check(projected);
    checkMonoSourceContainers(projected, context, check);
}

void GraphicsSceneFileLoaderTests::standardMono1pAliasKeepsOriginalCodes()
{
    using namespace GraphicsStandardMono1pSourceFixture;
    for (const int stride : strides)
    {
        const auto raw = bytes(stride);
        const auto reported = layout(stride);
        GraphicsFrameBuilder builder;
        auto* original = builder.reserve(raw.size());
        QVERIFY(original);
        std::memcpy(original, raw.data(), raw.size());
        const auto source = builder.addSourceComponent("original", reported, {{original, raw.size()}});
        builder.addImage("view", source);
        const auto frame = builder.publish();
        QVERIFY(frame);
        QCOMPARE(GraphicsImageReader(imageHandle(frame.value())).data(), static_cast<const std::uint8_t*>(original));
        const auto check = [&](const GraphicsFrame& value) {
            const auto& source = value.firstSourceComponent()->payload;
            const GraphicsImageHandle image = imageHandle(value);
            const GraphicsImageReader reader(image);
            QVERIFY(source.layout.format == reported.format);
            QCOMPARE(source.layout.parts[0].raster->rowStrideBits.value(), std::uint64_t(stride * 8));
            QCOMPARE(source.layout.parts[0].bitOrder, GraphicsSampleBitOrder::LeastSignificantFirst);
            QCOMPARE(imageFormat(image), GraphicsPixelFormat::Mono1p);
            QCOMPARE(reader.packing, ImageSampleOrder::Packed);
            QCOMPARE(reader.width, width);
            QCOMPARE(reader.height, height);
            QCOMPARE(reader.stride, stride);
            QCOMPARE(reader.data(), source.partBytes[0].data());
            QImage buffer;
            const auto raster = NativeImageConversion::convertGraphicsImageToQImage(reader, buffer, QSize{}, 1);
            QCOMPARE(raster.size(), QSize(width, height));
            auto context = GraphicsFrameContext::local();
            const auto unpacked = GraphicsCpu::unpackImageCodes(context, reader);
            QVERIFY(unpacked);
            QCOMPARE(imageFormat(unpacked.value()), GraphicsPixelFormat::Mono16);
            QCOMPARE(unpacked.value()->significantBits, std::uint8_t{1});
            const GraphicsImageReader unpackedReader(unpacked.value());
            const auto plan = ImageDisplayPlan::resolve(reader, {});
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                {
                    const int expected = codes[y][x];
                    QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, GraphicsCpu::AnalysisPixelChannel::Raw) == expected);
                    QCOMPARE(int(qFromLittleEndian<quint16>(unpackedReader.data() + y * unpackedReader.stride + x * 2)), expected);
                    QCOMPARE(raster.pixelColor(x, y), QColor(expected * 255, expected * 255, expected * 255));
                    QCOMPARE(ImageHoverSampler::nativeHoverText(reader, plan, QPoint(x, y)),
                        QStringLiteral("X%1 Y%2 | Mono %3").arg(x).arg(y).arg(expected));
                    QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(x, y)), QString::number(expected));
                }
            std::size_t spans = 0U, readable = 0U;
            auto count = [&](const auto& span, std::size_t, std::size_t) {
                if (!span.empty()) { ++spans; readable += span.sizeBytes(); }
            };
            graphics_frame_detail::forEachSpan(value, count);
            QCOMPARE(spans, std::size_t(1));
            QCOMPARE(readable, raw.size());
            QVERIFY(std::equal(raw.begin(), raw.end(), source.partBytes[0].begin()));
        };
        check(frame.value());
        QByteArray encoded;
        QBuffer output(&encoded);
        QVERIFY(output.open(QIODevice::WriteOnly));
        QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame.value(), output).success);
        output.close();
        QBuffer input(&encoded);
        QVERIFY(input.open(QIODevice::ReadOnly));
        const auto restored = GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local());
        QVERIFY2(restored.succeeded(), qPrintable(restored.diagnostic));
        check(restored.frame);
    }

    // The same 26 measured bits packed continuously across the two rows are
    // an ordinary alternative PFNC layout; the image refers to the original bits.
    const std::array<std::uint8_t, 4> continuousBytes{0xA9, 0x4D, 0x4A, 0x02};
    auto continuous = layout(2);
    continuous.parts[0].raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::ImageContinuous, std::nullopt};
    GraphicsFrameBuilder builder;
    const auto original = builder.addSourceComponent("original", continuous, {{continuousBytes.data(), continuousBytes.size()}});
    builder.addImage("view", original);
    const auto frame = builder.publish();
    QVERIFY(frame && frame.value().hasImage());
    QCOMPARE(imageFormat(imageHandle(frame.value())), GraphicsPixelFormat::Mono1p);
    const GraphicsImageReader reader(imageHandle(frame.value()));
    QVERIFY(reader.isValid());
    QVERIFY(frame.value().firstSourceComponent()->payload.layout.format == continuous.format);
    QVERIFY(std::equal(continuousBytes.begin(), continuousBytes.end(), frame.value().firstSourceComponent()->payload.partBytes[0].begin()));
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            const int bit = y * width + x;
            const int expected = (continuousBytes[static_cast<std::size_t>(bit / 8)] >> (bit % 8)) & 1;
            QCOMPARE(reader.stored(0U, x, y), static_cast<double>(expected));
        }
}

void GraphicsSceneFileLoaderTests::standardRgb8a32AliasKeepsThreeOriginalCodes()
{
    using namespace GraphicsStandardRgbAlignedSourceFixture;
    using C = GraphicsCpu::AnalysisPixelChannel;
    const auto raw = bytes();
    const auto reported = layout();
    GraphicsFrameBuilder builder;
    auto* original = builder.reserve(raw.size());
    QVERIFY(original);
    std::memcpy(original, raw.data(), raw.size());
    const auto source = builder.addSourceComponent("original", reported, {{original, raw.size()}});
    builder.addImage("view", source);
    const auto frame = builder.publish();
    QVERIFY(frame);
    QCOMPARE(GraphicsImageReader(imageHandle(frame.value())).data(), static_cast<const std::uint8_t*>(original));
    const auto check = [&](const GraphicsFrame& value) {
        const auto& source = value.firstSourceComponent()->payload;
        const GraphicsImageHandle image = imageHandle(value);
        const GraphicsImageReader reader(image);
        QVERIFY(source.layout.format == reported.format);
        QCOMPARE(source.layout.parts[0].raster->rowStrideBits.value(), std::uint64_t(stride * 8));
        QCOMPARE(imageFormat(image), GraphicsPixelFormat::RGB8a32);
        QCOMPARE(reader.packing, ImageSampleOrder::Packed);
        QCOMPARE(reader.stride, stride);
        QCOMPARE(reader.data(), source.partBytes[0].data());
        QImage buffer;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(reader, buffer, QSize{}, 1);
        QCOMPARE(raster.size(), QSize(width, height));
        auto context = GraphicsFrameContext::local();
        const auto unpacked = GraphicsCpu::unpackImageCodes(context, reader);
        QVERIFY(unpacked);
        QCOMPARE(imageFormat(unpacked.value()), GraphicsPixelFormat::RGB16);
        const GraphicsImageReader unpackedReader(unpacked.value());
        const auto plan = ImageDisplayPlan::resolve(reader, {});
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto r = colors[y][x][0], g = colors[y][x][1], b = colors[y][x][2];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, C::Red) == r);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, C::Green) == g);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, C::Blue) == b);
                QVERIFY(!GraphicsCpu::sampleAnalysisPixel(reader, x, y, C::Alpha));
                const auto* unpackedPixel = unpackedReader.data() + y * unpackedReader.stride + 6 * x;
                for (int ch = 0; ch < 3; ++ch)
                    QCOMPARE(int(qFromLittleEndian<quint16>(unpackedPixel + 2 * ch)), colors[y][x][ch]);
                QCOMPARE(raster.pixelColor(x, y), QColor(r, g, b, 255));
                QCOMPARE(ImageHoverSampler::nativeHoverText(reader, plan, QPoint(x, y)),
                    QStringLiteral("X%1 Y%2 | RGB %3 %4 %5").arg(x).arg(y).arg(r).arg(g).arg(b));
                QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(x, y)),
                    QStringLiteral("R %1\nG %2\nB %3").arg(r).arg(g).arg(b));
            }
        std::size_t spans = 0U, readable = 0U;
        auto count = [&](const auto& span, std::size_t, std::size_t) {
            if (!span.empty()) { ++spans; readable += span.sizeBytes(); }
        };
        graphics_frame_detail::forEachSpan(value, count);
        QCOMPARE(spans, std::size_t(1));
        QCOMPARE(readable, raw.size());
        QVERIFY(std::equal(raw.begin(), raw.end(), source.partBytes[0].begin()));
    };
    check(frame.value());
    QByteArray encoded;
    QBuffer output(&encoded);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame.value(), output).success);
    output.close();
    QBuffer input(&encoded);
    QVERIFY(input.open(QIODevice::ReadOnly));
    const auto restored = GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local());
    QVERIFY2(restored.succeeded(), qPrintable(restored.diagnostic));
    check(restored.frame);

    // A valid BGR8a32 has different channel order and an inline alignment byte.
    // Merely declaring the original still does not create an image.
    const auto bgrBytes = bytes(true);
    const auto bgrLayout = layout(bgrCode);
    GraphicsFrameBuilder sourceOnly;
    sourceOnly.addSourceComponent("original", bgrLayout, {{bgrBytes.data(), bgrBytes.size()}});
    const auto bgrOnly = sourceOnly.publish();
    QVERIFY(bgrOnly && !bgrOnly.value().hasImage());
    QVERIFY(bgrOnly.value().firstSourceComponent()->payload.layout.format == bgrLayout.format);
    QVERIFY(std::equal(bgrBytes.begin(), bgrBytes.end(), bgrOnly.value().firstSourceComponent()->payload.partBytes[0].begin()));
    GraphicsFrameBuilder bgrBuilder;
    const auto bgrSource = bgrBuilder.addSourceComponent("original", bgrLayout, {{bgrBytes.data(), bgrBytes.size()}});
    bgrBuilder.addImage("view", bgrSource);
    const auto bgr = bgrBuilder.publish();
    QVERIFY(bgr && bgr.value().hasImage());
    const GraphicsImageHandle bgrImage = imageHandle(bgr.value());
    QCOMPARE(imageFormat(bgrImage), GraphicsPixelFormat::BGR8a32);
    QVERIFY(GraphicsImageReader(bgrImage).isValid());
    QCOMPARE(GraphicsImageReader(bgrImage).data(), bgr.value().firstSourceComponent()->payload.partBytes[0].data());
}

namespace
{
void checkRelocatedSourceFrame(const GraphicsFrame& frame, GraphicsFrameContext& context,
    std::size_t expectedSpans, const std::function<void(const GraphicsFrame&)>& check)
{
    // Exercise ordinary CPU-derived frames through the same record codec
    // used by IPC, with exactly one locator/provider per physical span.
    struct RelocatedParts final : GraphicsSampleLocator, GraphicsSampleProvider
    {
        std::vector<GraphicsSpan<std::uint8_t>> source, relocated;
        mutable std::size_t located = 0U, provided = 0U;
        GraphicsResult<GraphicsStoragePlace> locate(const void* data, std::size_t size,
            std::size_t) const noexcept override
        {
            for (std::size_t i = 0; i < source.size(); ++i)
                if (data == source[i].data() && size == source[i].size())
                {
                    ++located;
                    return GraphicsStoragePlace{static_cast<std::uint32_t>(i), 0U};
                }
            return GraphicsFrameError::InvalidInput;
        }
        GraphicsResult<GraphicsSpan<std::uint8_t>> samples(const GraphicsStoragePlace& place,
            std::uint64_t size, std::size_t) const noexcept override
        {
            if (place.storage >= relocated.size() || place.offset != 0U
                || size != relocated[place.storage].size())
                return GraphicsFrameError::InvalidInput;
            ++provided;
            return relocated[place.storage];
        }
    } storage;
    auto collect = [&](const auto& span, std::size_t, std::size_t) {
        if (!span.empty()) storage.source.push_back(GraphicsFrameAssembler::asBytes(span));
    };
    graphics_frame_detail::forEachSpan(frame, collect);
    GraphicsSampleComponentLayout storageLayout;
    storageLayout.parts.resize(storage.source.size()); // exact byte spans; no sample interpretation
    std::vector<GraphicsSamplePartSource> relocatedInputs;
    for (const auto& span : storage.source) relocatedInputs.push_back({span.data(), span.size()});
    GraphicsFrameBuilder moveStorage(context);
    moveStorage.addSourceComponent("record-storage", storageLayout, relocatedInputs);
    const auto relocation = moveStorage.publish();
    QVERIFY(relocation);
    storage.relocated = relocation.value().firstSourceComponent()->payload.partBytes;
    QCOMPARE(storage.source.size(), expectedSpans);
    std::vector<std::uint8_t> record;
    const auto written = writeGraphicsFrameRecord(frame, storage, record);
    QVERIFY(written);
    QCOMPARE(storage.located, expectedSpans);
    const auto transported = readGraphicsFrameRecord(record.data(), record.size(), storage, context);
    QVERIFY(transported);
    QCOMPARE(storage.provided, expectedSpans);
    check(transported.value());
    std::vector<GraphicsSpan<std::uint8_t>> received;
    auto collectReceived = [&](const auto& span, std::size_t, std::size_t) {
        if (!span.empty()) received.push_back(GraphicsFrameAssembler::asBytes(span));
    };
    graphics_frame_detail::forEachSpan(transported.value(), collectReceived);
    QCOMPARE(received.size(), expectedSpans);
    for (std::size_t i = 0U; i < expectedSpans; ++i)
        QVERIFY(received[i].data() != storage.source[i].data());
}
} // namespace

void GraphicsSceneFileLoaderTests::standardConfidenceDiagnosticGfdRoundTrip_data()
{
    using namespace GraphicsStandardConfidenceSourceFixture;
    QTest::addColumn<int>("caseIndex");
    for (int i = 0; i < int(std::size(cases)); ++i) QTest::newRow(cases[i].name) << i;
}

void GraphicsSceneFileLoaderTests::standardConfidenceDiagnosticGfdRoundTrip()
{
    using namespace GraphicsStandardConfidenceSourceFixture;
    QFETCH(int, caseIndex);
    const auto& spec = cases[caseIndex];
    auto context = GraphicsFrameContext::local();
    const auto original = sourceFrame(context, spec);
    QVERIFY(original && !original.value().hasImage());
    const auto& source = *original.value().firstSourceComponent();
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path = dir.filePath(QStringLiteral("confidence.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(original.value(), path).success);
    const auto* service = configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto ordinary = GraphicsSceneFileIO::loadGraphicsFrame(path, context);
    QVERIFY(ordinary.succeeded() && !ordinary.frame.hasImage());
    const auto opened = service->load(path, context);
    QVERIFY(opened.succeeded());
    QCOMPARE(opened.sources.size(), std::size_t(1));
    const auto& projected = *opened.sources.front().root;
    QCOMPARE(projected.images().size(), std::size_t(1));
    const auto check = [&](const GraphicsFrame& frame) {
        QCOMPARE(frame.sourceComponents().size(), std::size_t(1));
        QCOMPARE(frame.images().size(), std::size_t(1));
        QVERIFY(frame.ranges().empty() && frame.pointClouds().empty() && frame.surfaces().empty());
        const auto& raw = *frame.firstSourceComponent();
        const GraphicsImageHandle image = imageHandle(frame);
        const GraphicsImageReader reader(image);
        QVERIFY(reader.isValid());
        QVERIFY(raw.payload.layout.format == source.payload.layout.format);
        QCOMPARE(raw.payload.layout.parts[0].byteOrder, source.payload.layout.parts[0].byteOrder);
        QCOMPARE(raw.payload.layout.parts[0].source.partId.value(), std::uint64_t(2));
        QCOMPARE(raw.payload.partBytes[0].size(), spec.bytes.size());
        QVERIFY(std::equal(spec.bytes.begin(),spec.bytes.end(),raw.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture, source.descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor().capture, raw.descriptor.capture));
        QVERIFY(image->channels.front().componentId == raw.descriptor.id);
        QVERIFY(image.descriptor().derivedFromSources.empty());
        QCOMPARE(raw.descriptor.capture.content,
                 spec.reportMode ? GraphicsContentKind::Confidence : GraphicsContentKind::Unspecified);
        QVERIFY(image.descriptor().displayName == raw.descriptor.displayName);
        QCOMPARE(imageFormat(image), static_cast<GraphicsPixelFormat>(spec.code));
        QCOMPARE(reader.info.componentBits, spec.bits);
        QCOMPARE(imageBytes(image).data(), raw.payload.partBytes[0].data());
        QVERIFY(imageBytes(image).allocation() == raw.payload.partBytes[0].allocation());
        QCOMPARE(image->width, width);
        QCOMPARE(image->height, height);
        const auto codes = imageCodes(image);
        QCOMPARE(codes.size(), std::size_t(width * height));
        for (std::size_t i = 0U; i < codes.size(); ++i)
            QCOMPARE(codes[i], static_cast<double>(spec.samples[i]));
        const auto coverage = frame.imageRasterCoverage(image.descriptor().id);
        QCOMPARE(coverage.has_value(), spec.reportMode != 0);
        QCOMPARE(raw.descriptor.rasterCoverage.has_value(),spec.reportMode != 0);
        if (coverage)
        {
            QCOMPARE(coverage->report->sourcePartIndex, source.descriptor.rasterCoverage->sourcePartIndex);
            QCOMPARE(coverage->resourceId, std::string_view(raw.descriptor.id));
        }
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto value=spec.samples[y*width+x];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader,x,y,GraphicsCpu::AnalysisPixelChannel::Raw)==value);
                if (coverage) QCOMPARE(graphicsRasterCoverageAt(coverage->report->coverage,x,y),expectedCoverage(spec,x,y));
            }
    };
    check(projected);
    checkRelocatedSourceFrame(projected, context, 1U, check);
    QByteArray encoded;
    QBuffer output(&encoded);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(projected,output).success);
    output.close();
    QBuffer input(&encoded);
    QVERIFY(input.open(QIODevice::ReadOnly));
    const auto restored=GraphicsSceneFileIO::readGraphicsFrame(input,context);
    QVERIFY2(restored.succeeded(),qPrintable(restored.diagnostic));
    check(restored.frame);
}

void GraphicsSceneFileLoaderTests::confidence32fRoleSelectionUsesStandaloneConfidence()
{
    using Kind = GraphicsContentKind;
    namespace Wide = GraphicsStandardWideMonoSourceFixture;
    constexpr int width = Wide::width, height = Wide::height;
    constexpr Wide::Case fixture{0x012000C8U, GraphicsPixelFormat::Mono32f, true,
        {0x00000000U, 0x3F000000U, 0x3F000001U, 0x3F800000U, 0x00000000U, 0x00000000U},
        {0.0, 0.5, 0.5 + 1.0 / 16777216.0, 1.0, 0.0, 0.0}};
    const auto raw = Wide::bytes(fixture);
    const auto declared = Wide::layout(fixture.code);
    for (const Kind role : {Kind::Unspecified, Kind::Confidence, Kind::Range, Kind::Disparity, Kind::Intensity})
    {
        auto context = GraphicsFrameContext::local();
        GraphicsFrameBuilder builder(context);
        auto source = builder.addSourceComponent("confidence32f", declared, {{raw.data(), raw.size()}});
        source.capture().content = role;
        const auto sourceFrame = builder.publish();
        QVERIFY(sourceFrame);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath(QStringLiteral("role.gfd"));
        QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(sourceFrame.value(), path).success);
        const auto* service = configuredGraphicsViewerFileService();
        QVERIFY(service);
        const auto opened = service->load(path, context);
        QVERIFY2(opened.succeeded(), qPrintable(opened.diagnostic));
        QCOMPARE(opened.sources.size(), std::size_t(1));
        const auto& frame = *opened.sources.front().root;
        QCOMPARE(frame.images().size(), std::size_t(1));
        const GraphicsImageHandle image = imageHandle(frame);
        const GraphicsImageReader reader(image);
        QVERIFY(reader.isValid());
        QCOMPARE(image.descriptor().capture.content, role);
        QCOMPARE(imageFormat(image), GraphicsPixelFormat::Confidence32f);
        QVERIFY(image->channels.front().componentId == frame.firstSourceComponent()->descriptor.id);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                QVERIFY(graphicsImageScalarAt(reader, x, y) == fixture.values[y * width + x]);
    }
}

void GraphicsSceneFileLoaderTests::standardConfidence32fGfdKeepsOriginalValues_data()
{
    QTest::addColumn<int>("reportMode");
    QTest::addColumn<bool>("explicitRole");
    QTest::addColumn<bool>("alternateOrder");
    QTest::newRow("absent-role-and-coverage") << 0 << false << false;
    QTest::newRow("part-coverage-explicit-role") << 1 << true << false;
    QTest::newRow("whole-coverage") << 2 << false << false;
    QTest::newRow("reported-other-word-order") << 1 << true << true;
}

void GraphicsSceneFileLoaderTests::standardConfidence32fGfdKeepsOriginalValues()
{
    QFETCH(int,reportMode);
    QFETCH(bool,explicitRole);
    QFETCH(bool,alternateOrder);
    using State=GraphicsRasterSampleCoverage;
    using Kind=GraphicsContentKind;
    using C=GraphicsCpu::AnalysisPixelChannel;
    namespace Wide=GraphicsStandardWideMonoSourceFixture;
    constexpr int width=Wide::width,height=Wide::height,stride=Wide::stride;
    constexpr Wide::Case fixture{0x012000C8U,GraphicsPixelFormat::Mono32f,true,
        {0x00000000U,0x3F000000U,0x3F000001U,0x3F800000U,0x00000000U,0x00000000U},
        {0.0,0.5,0.5+1.0/16777216.0,1.0,0.0,0.0}};
    auto raw=Wide::bytes(fixture);
    auto declared=Wide::layout(fixture.code);
    if(alternateOrder)
    {
        declared.parts[0].byteOrder=Wide::nativeOrder()==GraphicsSampleByteOrder::LittleEndian
            ?GraphicsSampleByteOrder::BigEndian:GraphicsSampleByteOrder::LittleEndian;
        for(int y=0;y<height;++y)
            for(int x=0;x<width;++x)
                std::reverse(raw.begin()+y*stride+x*4,raw.begin()+y*stride+x*4+4);
    }
    declared.parts[0].bitOrder=GraphicsSampleBitOrder::NotApplicable;
    declared.parts[0].source.partId=14U;
    auto context=GraphicsFrameContext::local();
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex=134U;
    auto source=builder.addSourceComponent("confidence32f-original",declared,{{raw.data(),raw.size()}},
        "Original confidence","capture");
    source.capture().attributes.setReal("ExposureTime",13.5,"us");
    if(explicitRole) source.capture().content=Kind::Confidence;
    if(reportMode)
        source.descriptor().rasterCoverage=GraphicsRasterCoverageReport{
            reportMode==1?std::optional<std::uint32_t>(0U):std::nullopt,
            std::vector<GraphicsRasterCoverageRegion>{{0U,0U,width,1U,State::Measured},
                {0U,1U,1U,1U,State::Measured},{1U,1U,1U,1U,State::Unavailable},{2U,1U,1U,1U,State::Unknown}}};
    const auto published=builder.publish();
    QVERIFY(published && !published.value().hasImage());
    const auto& originalResource=*published.value().firstSourceComponent();
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path=directory.filePath(QStringLiteral("confidence32f-original.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(published.value(),path).success);
    const auto generic=GraphicsSceneFileIO::loadGraphicsFrame(path,context);
    QVERIFY(generic.succeeded() && !generic.frame.hasImage());
    QVERIFY(std::equal(raw.begin(),raw.end(),generic.frame.firstSourceComponent()->payload.partBytes[0].begin()));
    const auto* service=configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened=service->load(path,context);
    QVERIFY2(opened.succeeded(),qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(),std::size_t(1));
    const auto& frame=*opened.sources.front().root;
    const float referenceValues[]{0.0F,0.5F,0x1.000002p-1F,1.0F,0.0F,0.0F};
    const GraphicsImageSource referenceSource{referenceValues,width,height,GraphicsPixelFormat::Mono32f,
        width*4,sizeof(referenceValues)};
    const auto reference=GraphicsFrame::fromImage(referenceSource);
    QVERIFY(reference);
    QImage referenceBuffer;
    const auto referenceRaster=NativeImageConversion::convertGraphicsImageToQImage(
        imageHandle(reference.value()),referenceBuffer,{},1);
    const std::array<QString,6> fullValues{QStringLiteral("0"),QStringLiteral("0.5"),QStringLiteral("0.50000006"),
        QStringLiteral("1"),QStringLiteral("0"),QStringLiteral("0")};
    const std::array<QString,6> compactValues{QStringLiteral("0"),QStringLiteral("0.5"),QStringLiteral("0.5"),
        QStringLiteral("1"),QStringLiteral("0"),QStringLiteral("0")};
    const auto check=[&](const GraphicsFrame& value) {
        QCOMPARE(value.images().size(),std::size_t(1));
        QCOMPARE(value.sourceComponents().size(),std::size_t(1));
        QVERIFY(value.ranges().empty() && value.pointClouds().empty() && value.surfaces().empty());
        const auto& original=*value.firstSourceComponent();
        const GraphicsImageHandle imageHandleValue=imageHandle(value);
        const GraphicsImageReader reader(imageHandleValue);
        QVERIFY(reader.isValid());
        QVERIFY(original.payload.layout.format==declared.format);
        QCOMPARE(original.payload.layout.parts[0].byteOrder,declared.parts[0].byteOrder);
        QCOMPARE(original.payload.layout.parts[0].source.partId.value(),std::uint64_t(14));
        QCOMPARE(original.payload.layout.parts[0].raster->rowStrideBits.value(),std::uint64_t(stride*8));
        QCOMPARE(original.payload.partBytes[0].size(),raw.size());
        QVERIFY(std::equal(raw.begin(),raw.end(),original.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(original.descriptor.capture,originalResource.descriptor.capture));
        QCOMPARE(original.descriptor.capture.content,explicitRole?Kind::Confidence:Kind::Unspecified);
        QVERIFY(GraphicsCaptureFixture::same(imageHandleValue.descriptor().capture,original.descriptor.capture));
        QCOMPARE(imageHandleValue.descriptor().groupId,original.descriptor.groupId);
        QCOMPARE(value.metadata().frameIndex.value(),std::uint64_t(134));
        QCOMPARE(imageHandleValue.descriptor().derivedFromSources.size(),std::size_t(0));
        QCOMPARE(imageHandleValue->channels.front().componentId,original.descriptor.id);
        QCOMPARE(imageFormat(imageHandleValue),GraphicsPixelFormat::Confidence32f);
        QCOMPARE(reader.info.componentBits,32);
        QCOMPARE(imageHandleValue->width,width); QCOMPARE(imageHandleValue->height,height);
        if (reader.data() != nullptr) QCOMPARE(reader.stride,stride);
        QCOMPARE(imageBytes(imageHandleValue).data(),original.payload.partBytes[0].data());
        QVERIFY(imageBytes(imageHandleValue).allocation()==original.payload.partBytes[0].allocation());
        QCOMPARE(original.descriptor.rasterCoverage.has_value(),reportMode!=0);
        const auto coverage=value.imageRasterCoverage(imageHandleValue.descriptor().id);
        QCOMPARE(coverage.has_value(),reportMode!=0);
        if(coverage)
        {
            QCOMPARE(coverage->report->sourcePartIndex,originalResource.descriptor.rasterCoverage->sourcePartIndex);
            QCOMPARE(coverage->resourceId,std::string_view(original.descriptor.id));
        }
        const GraphicsImageHandle displayable=NativeImageConversion::displayableImage(imageHandleValue);
        QVERIFY(displayable);
        const auto plan=ImageDisplayPlan::resolve(displayable,{});
        QImage buffer;
        const auto raster=NativeImageConversion::convertGraphicsImageToQImage(displayable,buffer,{},1);
        QCOMPARE(raster,referenceRaster);
        // Without a declared content the channel names the value.
        const auto role=QStringLiteral("Confidence");
        for(int y=0;y<height;++y)
            for(int x=0;x<width;++x)
            {
                const int i=y*width+x;
                QVERIFY(graphicsImageScalarAt(reader,x,y)==fixture.values[i]);
                const auto hidden=reportMode && y==1 && x>0;
                const auto full=hidden?QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y)
                    .arg(x==1?QStringLiteral("Unavailable"):QStringLiteral("Unknown coverage"))
                    :QStringLiteral("X%1 Y%2 | %3 %4").arg(x).arg(y).arg(role).arg(fullValues[i]);
                const auto compact=hidden?(x==1?QStringLiteral("Unavailable"):QStringLiteral("Unknown")):compactValues[i];
                QCOMPARE(ImageHoverSampler::nativeHoverText(reader,plan,QPoint(x,y),{},coverage,imageHandleValue.descriptor().capture.content),full);
                QCOMPARE(ImageHoverSampler::nativePixelValueText(reader,plan,QPoint(x,y),coverage),compact);
            }
    };
    check(frame);
    checkRelocatedSourceFrame(frame,context,1U,check);
    const auto typedPath=directory.filePath(QStringLiteral("confidence32f-derived.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(frame,typedPath).success);
    const auto restored=service->load(typedPath,context);
    QVERIFY(restored.succeeded() && restored.sources.size()==1U);
    check(*restored.sources.front().root);
}

void GraphicsSceneFileLoaderTests::standardContinuousMono1pKeepsBinaryCodes_data()
{
    using namespace GraphicsStandardMono1pSourceFixture;
    QTest::addColumn<int>("reportMode");
    for (int i = 0; i < int(std::size(coverageCases)); ++i)
        QTest::newRow(coverageCases[i]) << i;
}

void GraphicsSceneFileLoaderTests::standardContinuousMono1pKeepsBinaryCodes()
{
    using namespace GraphicsStandardMono1pSourceFixture;
    QFETCH(int, reportMode);
    auto context = GraphicsFrameContext::local();
    const auto original = continuousFrame(context, reportMode);
    QVERIFY(original && !original.value().hasImage());
    const auto& source = *original.value().firstSourceComponent();
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path = dir.filePath(QStringLiteral("binary.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(original.value(), path).success);
    const auto ordinary = GraphicsSceneFileIO::loadGraphicsFrame(path, context);
    QVERIFY(ordinary.succeeded() && !ordinary.frame.hasImage());
    const auto* service = configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened = service->load(path, context);
    QVERIFY(opened.succeeded() && opened.sources.size() == 1U);
    const auto& projected = *opened.sources.front().root;
    QCOMPARE(projected.images().size(), std::size_t(1));
    const auto check = [&](const GraphicsFrame& frame) {
        QCOMPARE(frame.sourceComponents().size(), std::size_t(1));
        QCOMPARE(frame.images().size(), std::size_t(1));
        QVERIFY(frame.ranges().empty() && frame.pointClouds().empty());
        QCOMPARE(frame.metadata().frameIndex.value(), std::uint64_t(92));
        const auto& raw = *frame.firstSourceComponent();
        const GraphicsImageHandle image = imageHandle(frame);
        const GraphicsImageReader reader(image);
        QVERIFY(reader.isValid());
        QVERIFY(raw.payload.layout.format == source.payload.layout.format);
        QCOMPARE(raw.payload.layout.parts[0].raster->boundary, GraphicsSampleRowBoundary::ImageContinuous);
        QCOMPARE(raw.payload.layout.parts[0].source.partId.value(), std::uint64_t(3));
        QCOMPARE(raw.payload.partBytes[0].size(), continuousBytes.size());
        QVERIFY(std::equal(continuousBytes.begin(), continuousBytes.end(), raw.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture, source.descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor().capture, raw.descriptor.capture));
        QCOMPARE(image->channels.front().componentId, raw.descriptor.id);
        QVERIFY(image.descriptor().derivedFromSources.empty());
        QCOMPARE(imageFormat(image), GraphicsPixelFormat::Mono1p);
        QCOMPARE(image->width, width);
        QCOMPARE(image->height, height);
        QCOMPARE(imageBytes(image).data(), raw.payload.partBytes[0].data());
        QVERIFY(imageBytes(image).allocation() == raw.payload.partBytes[0].allocation());
        const auto imageValues = imageCodes(image);
        QCOMPARE(imageValues.size(), std::size_t(width * height));
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                QCOMPARE(imageValues[static_cast<std::size_t>(y * width + x)], static_cast<double>(codes[y][x]));
        const auto coverage = frame.imageRasterCoverage(image.descriptor().id);
        QCOMPARE(coverage.has_value(), reportMode != 0);
        if (coverage) QCOMPARE(coverage->report->sourcePartIndex, source.descriptor.rasterCoverage->sourcePartIndex);
        const GraphicsImageHandle displayable = NativeImageConversion::displayableImage(image);
        QVERIFY(displayable);
        const auto plan = ImageDisplayPlan::resolve(displayable, {});
        QImage scratch;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(displayable, scratch, {}, 1);
        QCOMPARE(raster.size(), QSize(width, height));
        using State = GraphicsRasterSampleCoverage;
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto value = codes[y][x];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, GraphicsCpu::AnalysisPixelChannel::Raw) == value);
                QCOMPARE(raster.pixelColor(x, y), QColor(value * 255, value * 255, value * 255));
                QCOMPARE(ImageHoverSampler::nativeHoverText(reader, plan, QPoint(x, y)),
                    QStringLiteral("X%1 Y%2 | Mono %3").arg(x).arg(y).arg(value));
                if (coverage) QCOMPARE(graphicsRasterCoverageAt(coverage->report->coverage, x, y),
                    x < 11 ? State::Measured : y == 0 ? State::Unavailable : State::Unknown);
            }
    };
    check(projected);
    checkRelocatedSourceFrame(projected, context, 1U, check);
    const auto typedPath = dir.filePath(QStringLiteral("binary-view.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(projected, typedPath).success);
    const auto reopened = service->load(typedPath, context);
    QVERIFY(reopened.succeeded() && reopened.sources.size() == 1U);
    check(*reopened.sources.front().root);
    QCOMPARE(reopened.sources.front().root->firstImage()->descriptor.id, projected.firstImage()->descriptor.id);
}

void GraphicsSceneFileLoaderTests::standardConfidence1pKeepsBinaryCodes_data()
{
    using namespace GraphicsStandardConfidence1pSourceFixture;
    QTest::addColumn<int>("caseIndex");
    for (int i = 0; i < int(std::size(cases)); ++i)
        QTest::newRow(cases[i].name) << i;
}

void GraphicsSceneFileLoaderTests::standardConfidence1pKeepsBinaryCodes()
{
    using namespace GraphicsStandardConfidence1pSourceFixture;
    QFETCH(int, caseIndex);
    const auto& spec = cases[caseIndex];
    const auto expected = bytes(spec);
    auto context = GraphicsFrameContext::local();
    const auto original = sourceFrame(context, spec);
    QVERIFY(original && !original.value().hasImage());
    const auto& source = *original.value().firstSourceComponent();
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path = dir.filePath(QStringLiteral("confidence1p.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(original.value(), path).success);
    const auto ordinary = GraphicsSceneFileIO::loadGraphicsFrame(path, context);
    QVERIFY(ordinary.succeeded() && !ordinary.frame.hasImage());
    const auto* service = configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened = service->load(path, context);
    QVERIFY(opened.succeeded() && opened.sources.size() == 1U);
    const auto& projected = *opened.sources.front().root;
    QCOMPARE(projected.images().size(), std::size_t(1));
    const auto check = [&](const GraphicsFrame& frame) {
        QCOMPARE(frame.sourceComponents().size(), std::size_t(1));
        QCOMPARE(frame.images().size(), std::size_t(1));
        QVERIFY(frame.ranges().empty() && frame.pointClouds().empty());
        const auto& raw = *frame.firstSourceComponent();
        const GraphicsImageHandle image = imageHandle(frame);
        const GraphicsImageReader reader(image);
        QVERIFY(reader.isValid());
        QVERIFY(raw.payload.layout.format);
        QCOMPARE(raw.payload.layout.format->code, std::uint64_t(code));
        QVERIFY(raw.payload.layout.format == source.payload.layout.format);
        QCOMPARE(raw.payload.layout.parts[0].raster->boundary, source.payload.layout.parts[0].raster->boundary);
        QCOMPARE(raw.payload.layout.parts[0].source.partId.value(), std::uint64_t(7));
        QCOMPARE(raw.payload.partBytes[0].size(), expected.size());
        QVERIFY(std::equal(expected.begin(), expected.end(), raw.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture, source.descriptor.capture));
        QCOMPARE(raw.descriptor.capture.content, GraphicsContentKind::Unspecified);
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor().capture, raw.descriptor.capture));
        QVERIFY(image.descriptor().displayName.find("Confidence") != std::string::npos);
        QCOMPARE(image->channels.front().componentId, raw.descriptor.id);
        QVERIFY(image.descriptor().derivedFromSources.empty());
        QCOMPARE(imageFormat(image), GraphicsPixelFormat::Confidence1p);
        QCOMPARE(image->width, width);
        QCOMPARE(image->height, height);
        QCOMPARE(imageBytes(image).data(), raw.payload.partBytes[0].data());
        QVERIFY(imageBytes(image).allocation() == raw.payload.partBytes[0].allocation());
        const auto imageValues = imageCodes(image);
        QCOMPARE(imageValues.size(), std::size_t(width * height));
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                QCOMPARE(imageValues[static_cast<std::size_t>(y * width + x)], static_cast<double>(Binary::codes[y][x]));
        const auto report = frame.imageRasterCoverage(image.descriptor().id);
        QCOMPARE(report.has_value(), spec.reportMode != 0);
        if (report) QCOMPARE(report->report->sourcePartIndex, source.descriptor.rasterCoverage->sourcePartIndex);
        const GraphicsImageHandle displayable = NativeImageConversion::displayableImage(image);
        QVERIFY(displayable);
        QImage scratch;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(displayable, scratch, {}, 1);
        QCOMPARE(raster.size(), QSize(width, height));
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto value = Binary::codes[y][x];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, GraphicsCpu::AnalysisPixelChannel::Raw) == value);
                QCOMPARE(raster.pixelColor(x, y), QColor(value * 255, value * 255, value * 255));
                if (report) QCOMPARE(graphicsRasterCoverageAt(report->report->coverage, x, y), coverageAt(spec, x, y));
            }
    };
    check(projected);
    checkRelocatedSourceFrame(projected, context, 1U, check);
    const auto typedPath = dir.filePath(QStringLiteral("confidence-view.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(projected, typedPath).success);
    const auto reopened = service->load(typedPath, context);
    QVERIFY(reopened.succeeded() && reopened.sources.size() == 1U);
    check(*reopened.sources.front().root);
    QCOMPARE(reopened.sources.front().root->firstImage()->descriptor.id, projected.firstImage()->descriptor.id);
}

void GraphicsSceneFileLoaderTests::standardConfidence1KeepsBinaryCodes_data()
{
    using namespace GraphicsStandardConfidence1SourceFixture;
    QTest::addColumn<int>("caseIndex");
    for (int i = 0; i < int(std::size(cases)); ++i)
        QTest::newRow(cases[i].name) << i;
}

void GraphicsSceneFileLoaderTests::standardConfidence1KeepsBinaryCodes()
{
    using namespace GraphicsStandardConfidence1SourceFixture;
    QFETCH(int, caseIndex);
    const auto& spec = cases[caseIndex];
    const auto expected = bytes(spec);
    auto context = GraphicsFrameContext::local();
    const auto original = sourceFrame(context, spec);
    QVERIFY(original && !original.value().hasImage());
    const auto& source = *original.value().firstSourceComponent();
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path = dir.filePath(QStringLiteral("confidence1.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(original.value(), path).success);
    const auto ordinary = GraphicsSceneFileIO::loadGraphicsFrame(path, context);
    QVERIFY(ordinary.succeeded() && !ordinary.frame.hasImage());
    const auto* service = configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened = service->load(path, context);
    QVERIFY(opened.succeeded() && opened.sources.size() == 1U);
    const auto& projected = *opened.sources.front().root;
    QCOMPARE(projected.images().size(), std::size_t(1));
    const auto check = [&](const GraphicsFrame& frame) {
        QCOMPARE(frame.sourceComponents().size(), std::size_t(1));
        QCOMPARE(frame.images().size(), std::size_t(1));
        QVERIFY(frame.ranges().empty() && frame.pointClouds().empty());
        const auto& raw = *frame.firstSourceComponent();
        const GraphicsImageHandle image = imageHandle(frame);
        const GraphicsImageReader reader(image);
        QVERIFY(reader.isValid());
        QVERIFY(raw.payload.layout.format);
        QCOMPARE(raw.payload.layout.format->code, std::uint64_t(code));
        QVERIFY(raw.payload.layout.format == source.payload.layout.format);
        QCOMPARE(raw.payload.layout.parts[0].raster->boundary, source.payload.layout.parts[0].raster->boundary);
        QCOMPARE(raw.payload.layout.parts[0].source.partId.value(), std::uint64_t(11));
        QCOMPARE(raw.payload.partBytes[0].size(), expected.size());
        QVERIFY(std::equal(expected.begin(), expected.end(), raw.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture, source.descriptor.capture));
        QCOMPARE(raw.descriptor.capture.content, GraphicsContentKind::Unspecified);
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor().capture, raw.descriptor.capture));
        QVERIFY(image.descriptor().displayName.find("Confidence") != std::string::npos);
        QCOMPARE(image->channels.front().componentId, raw.descriptor.id);
        QVERIFY(image.descriptor().derivedFromSources.empty());
        QCOMPARE(imageFormat(image), GraphicsPixelFormat::Confidence1);
        QCOMPARE(image->width, width);
        QCOMPARE(image->height, height);
        QCOMPARE(imageBytes(image).data(), raw.payload.partBytes[0].data());
        QVERIFY(imageBytes(image).allocation() == raw.payload.partBytes[0].allocation());
        const auto imageValues = imageCodes(image);
        QCOMPARE(imageValues.size(), std::size_t(width * height));
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                QCOMPARE(imageValues[static_cast<std::size_t>(y * width + x)], static_cast<double>(Binary::codes[y][x]));
        const auto report = frame.imageRasterCoverage(image.descriptor().id);
        QCOMPARE(report.has_value(), spec.reportMode != 0);
        if (report) QCOMPARE(report->report->sourcePartIndex, source.descriptor.rasterCoverage->sourcePartIndex);
        const GraphicsImageHandle displayable = NativeImageConversion::displayableImage(image);
        QVERIFY(displayable);
        QImage scratch;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(displayable, scratch, {}, 1);
        QCOMPARE(raster.size(), QSize(width, height));
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto value = Binary::codes[y][x];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, GraphicsCpu::AnalysisPixelChannel::Raw) == value);
                QCOMPARE(raster.pixelColor(x, y), QColor(value * 255, value * 255, value * 255));
                if (report) QCOMPARE(graphicsRasterCoverageAt(report->report->coverage, x, y), coverageAt(spec, x, y));
            }
    };
    check(projected);
    checkRelocatedSourceFrame(projected, context, 1U, check);
    const auto typedPath = dir.filePath(QStringLiteral("confidence-view.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(projected, typedPath).success);
    const auto reopened = service->load(typedPath, context);
    QVERIFY(reopened.succeeded() && reopened.sources.size() == 1U);
    check(*reopened.sources.front().root);
    QCOMPARE(reopened.sources.front().root->firstImage()->descriptor.id, projected.firstImage()->descriptor.id);
}

void GraphicsSceneFileLoaderTests::confidence1ScalarCodeClassification()
{
    // Confidence1 stores one measured bit per sample in a byte. Higher bits are
    // not part of the measurement; the reader exposes only the 0/1 bit code.
    ImageSamples image;
    image.width = 4;
    image.height = 1;
    image.format = GraphicsPixelFormat::Confidence1;
    image.bytes = {0U, 1U, 2U, 7U};
    image.stride = 4;
    const GraphicsImageHandle handle = publishedImage(image);
    QVERIFY(handle);
    const GraphicsImageReader reader(handle);
    QVERIFY(reader.isValid());
    QCOMPARE(reader.channel(0).role, GraphicsChannelRole::Confidence);
    QCOMPARE(reader.channel(0).bits, 1U);
    QCOMPARE(reader.stored(0U, 0, 0), 0.0);
    QCOMPARE(reader.stored(0U, 1, 0), 1.0);
    QCOMPARE(reader.stored(0U, 2, 0), 0.0);
    QCOMPARE(reader.stored(0U, 3, 0), 1.0);
}

void GraphicsSceneFileLoaderTests::standardYcbcr411GfdKeepsSharedChroma_data()
{
    QTest::addColumn<bool>("cbFirst");
    QTest::addColumn<int>("reportMode");
    QTest::newRow("default-order") << false << 0;
    QTest::newRow("default-part-report") << false << 1;
    QTest::newRow("cb-first-order") << true << 0;
    QTest::newRow("cb-first-whole-report") << true << 2;
}

void GraphicsSceneFileLoaderTests::standardYcbcr411GfdKeepsSharedChroma()
{
    QFETCH(bool, cbFirst);
    QFETCH(int, reportMode);
    using State = GraphicsRasterSampleCoverage;
    using C = GraphicsCpu::AnalysisPixelChannel;
    constexpr int width = 8, height = 2, stride = 14;
    const std::array<std::uint8_t, stride * height> raw = cbFirst
        ? std::array<std::uint8_t, stride * height>{
            128,0,64,128,128,255,96,100,120,160,140,160,0xA1,0xA2,
            128,16,235,128,75,180,160,75,100,96,125,150,0xB1,0xB2}
        : std::array<std::uint8_t, stride * height>{
            0,64,128,128,255,128,100,120,96,140,160,160,0xA1,0xA2,
            16,235,128,75,180,128,75,100,160,125,150,96,0xB1,0xB2};
    constexpr std::array<int, width * height> luma{
        0,64,128,255,100,120,140,160,16,235,75,180,75,100,125,150};
    constexpr std::array<int,4> blue{128,96,128,160}, red{128,160,128,96};
    constexpr std::array<std::array<int,3>,width * height> rgb{{
        {0,0,0},{64,64,64},{128,128,128},{255,255,255},
        {145,88,43},{165,108,63},{185,128,83},{205,148,103},
        {16,16,16},{235,235,235},{75,75,75},{180,180,180},
        {30,87,132},{55,112,157},{80,137,182},{105,162,207}
    }};
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc,
        cbFirst ? 0x020C003CU : 0x020C005AU, std::nullopt, {}};
    layout.extent = GraphicsSampleExtent{width,height};
    layout.parts.resize(1U);
    auto& part = layout.parts.front();
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded,stride * 8U};
    part.byteOrder = GraphicsSampleByteOrder::NotApplicable;
    part.bitOrder = GraphicsSampleBitOrder::NotApplicable;
    part.source.partId = 7U;
    auto context = GraphicsFrameContext::local();
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex = 86U;
    auto original = builder.addSourceComponent("original-411",layout,{{raw.data(),raw.size()}},
        "Color intensity","capture");
    original.capture().content = GraphicsContentKind::Intensity;
    original.capture().attributes.setReal("ExposureTime",12.5,"us");
    if (reportMode)
        original.descriptor().rasterCoverage = GraphicsRasterCoverageReport{
            reportMode == 1 ? std::optional<std::uint32_t>(0U) : std::nullopt,
            std::vector<GraphicsRasterCoverageRegion>{
                {0,0,6,height,State::Measured}, {6,0,2,1,State::Unavailable}, {6,1,2,1,State::Unknown}}};
    const auto published = builder.publish();
    QVERIFY(published && !published.value().hasImage());
    const auto& originalResource = *published.value().firstSourceComponent();
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("original-411.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(published.value(),path).success);
    const auto generic = GraphicsSceneFileIO::loadGraphicsFrame(path,context);
    QVERIFY(generic.succeeded() && !generic.frame.hasImage());
    const auto* service = configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened = service->load(path,context);
    QVERIFY2(opened.succeeded(),qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(),std::size_t(1));
    const auto& frame = *opened.sources.front().root;
    QCOMPARE(frame.images().size(),std::size_t(1));
    const auto check = [&](const GraphicsFrame& value) {
        QCOMPARE(value.images().size(),std::size_t(1));
        QCOMPARE(value.sourceComponents().size(),std::size_t(1));
        const auto& source = *value.firstSourceComponent();
        const GraphicsImageHandle image = imageHandle(value);
        const GraphicsImageReader reader(image);
        QVERIFY(reader.isValid());
        QVERIFY(source.payload.layout.format == layout.format);
        QCOMPARE(source.payload.layout.parts[0].raster->rowStrideBits.value(),std::uint64_t(stride*8));
        QCOMPARE(source.payload.layout.parts[0].source.partId.value(),std::uint64_t(7));
        QCOMPARE(source.payload.partBytes[0].size(),raw.size());
        QVERIFY(std::equal(raw.begin(),raw.end(),source.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(source.descriptor.capture,originalResource.descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor().capture,source.descriptor.capture));
        QCOMPARE(value.metadata().frameIndex.value(),std::uint64_t(86));
        QCOMPARE(image->channels.front().componentId,source.descriptor.id);
        QCOMPARE(image->channels[1].componentId,source.descriptor.id);
        QCOMPARE(image->channels[2].componentId,source.descriptor.id);
        QVERIFY(image.descriptor().derivedFromSources.empty());
        QCOMPARE(imageFormat(image),static_cast<GraphicsPixelFormat>(cbFirst ? 0x020C003CU : 0x020C005AU));
        QCOMPARE(reader.info.family,GraphicsImagePixelFamily::Channels);
        QCOMPARE(image->width,width);
        QCOMPARE(image->height,height);
        QCOMPARE(imageBytes(image).data(),source.payload.partBytes[0].data());
        QVERIFY(imageBytes(image).allocation()==source.payload.partBytes[0].allocation());
        const auto values=imageCodes(image);
        QCOMPARE(values.size(),std::size_t(width*height*3));
        for(int y=0;y<height;++y)
            for(int x=0;x<width;++x)
            {
                const int i=y*width+x, group=2*y+x/4;
                const std::size_t base=std::size_t(i)*3;
                for(std::size_t c=0;c<3;++c)
                {
                    const auto role=reader.channel(c).role;
                    const double expected=role==GraphicsChannelRole::Luma?luma[i]
                        :role==GraphicsChannelRole::ChromaBlue?blue[group]
                        :role==GraphicsChannelRole::ChromaRed?red[group]:-1.0;
                    QVERIFY(role==GraphicsChannelRole::Luma||role==GraphicsChannelRole::ChromaBlue
                        ||role==GraphicsChannelRole::ChromaRed);
                    QCOMPARE(values[base+c],expected);
                }
            }
        QCOMPARE(source.descriptor.rasterCoverage.has_value(),reportMode!=0);
        const auto coverage = value.imageRasterCoverage(image.descriptor().id);
        QCOMPARE(coverage.has_value(),reportMode!=0);
        if (coverage)
        {
            QCOMPARE(coverage->report->sourcePartIndex,originalResource.descriptor.rasterCoverage->sourcePartIndex);
            QCOMPARE(coverage->resourceId,std::string_view(source.descriptor.id));
            for (int y=0;y<height;++y)
                for (int x=0;x<width;++x)
                {
                    const auto state=x<6 ? State::Measured : y==0 ? State::Unavailable : State::Unknown;
                    QCOMPARE(graphicsRasterCoverageAt(source.descriptor.rasterCoverage->coverage,x,y),state);
                    QCOMPARE(graphicsRasterCoverageAt(coverage->report->coverage,x,y),state);
                }
        }
        const GraphicsImageHandle displayable=NativeImageConversion::displayableImage(image);
        QVERIFY(displayable);
        const auto plan = ImageDisplayPlan::resolve(displayable,{});
        QImage scratch;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(displayable,scratch,QSize{},1);
        QCOMPARE(raster.size(),QSize(width,height));
        for (int y=0;y<height;++y)
            for (int x=0;x<width;++x)
            {
                const int i = y*width+x, group = 2*y+x/4;
                const auto& color = rgb[i];
                const QPoint pixel(x,y);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader,x,y,C::Luma)==luma[i]);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader,x,y,C::ChromaBlue)==blue[group]);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader,x,y,C::ChromaRed)==red[group]);
                QCOMPARE(raster.pixelColor(x,y),QColor(color[0],color[1],color[2]));
                const auto unavailable = reportMode && x>=6;
                QStringList channelParts;
                for(std::size_t c=0;c<3;++c)
                {
                    const auto role=reader.channel(c).role;
                    const auto name=role==GraphicsChannelRole::Luma?QStringLiteral("Y")
                        :role==GraphicsChannelRole::ChromaBlue?QStringLiteral("Cb"):QStringLiteral("Cr");
                    const int value=role==GraphicsChannelRole::Luma?luma[i]
                        :role==GraphicsChannelRole::ChromaBlue?blue[group]:red[group];
                    channelParts << (name + QLatin1Char(' ') + QString::number(value));
                }
                const auto full = unavailable
                    ? QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y).arg(y==0 ? QStringLiteral("Unavailable")
                        : QStringLiteral("Unknown coverage"))
                    : QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y).arg(channelParts.join(QLatin1Char(' ')));
                QStringList compactParts;
                for(std::size_t c=0;c<3;++c)
                {
                    const auto role=reader.channel(c).role;
                    const auto name=role==GraphicsChannelRole::Luma?QStringLiteral("Y")
                        :role==GraphicsChannelRole::ChromaBlue?QStringLiteral("Cb"):QStringLiteral("Cr");
                    const int value=role==GraphicsChannelRole::Luma?luma[i]
                        :role==GraphicsChannelRole::ChromaBlue?blue[group]:red[group];
                    compactParts << (name + QLatin1Char(' ') + QString::number(value));
                }
                const auto compact = unavailable ? (y==0 ? QStringLiteral("Unavailable") : QStringLiteral("Unknown"))
                    : compactParts.join(QLatin1Char('\n'));
                QCOMPARE(ImageHoverSampler::nativeHoverText(reader,plan,pixel,{},coverage,image.descriptor().capture.content),full);
                QCOMPARE(ImageHoverSampler::nativePixelValueText(reader,plan,pixel,coverage),compact);
            }
    };
    check(frame);
    checkRelocatedSourceFrame(frame,context,1U,check);
    const auto typedPath = directory.filePath(QStringLiteral("derived-411.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(frame,typedPath).success);
    const auto reopened = service->load(typedPath,context);
    QVERIFY(reopened.succeeded() && reopened.sources.size()==1U);
    check(*reopened.sources.front().root);
    QCOMPARE(reopened.sources.front().root->firstImage()->descriptor.id,frame.firstImage()->descriptor.id);
}

void GraphicsSceneFileLoaderTests::standardYcbcr411OtherColorimetryStaysDistinct()
{
    // Distinct, complete ordinary PFNC BT.601 and BT.709 CbYYCrYY images.
    // Their actual limited-range codes are valid, but the generic full-scale
    // color presentation must not substitute its transform for either one.
    constexpr std::array<std::uint8_t,6> bytes{100,16,100,150,200,235};
    auto context=GraphicsFrameContext::local();
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto* service=configuredGraphicsViewerFileService();
    QVERIFY(service);
    for (const auto code : {0x020C003FU,0x020C0042U})
    {
        GraphicsSampleComponentLayout layout;
        layout.format=GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc,code,std::nullopt,{}};
        layout.extent=GraphicsSampleExtent{4U,1U};
        layout.parts.resize(1U);
        auto& part=layout.parts.front();
        part.kind=GraphicsSampleStorageKind::Raster;
        part.extent=layout.extent;
        part.raster=GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded,48U};
        part.byteOrder=GraphicsSampleByteOrder::NotApplicable;
        part.bitOrder=GraphicsSampleBitOrder::NotApplicable;
        GraphicsFrameBuilder builder(context);
        builder.addSourceComponent("original",layout,{{bytes.data(),bytes.size()}});
        const auto source=builder.publish();
        QVERIFY(source && !source.value().hasImage());
        const auto path=directory.filePath(QString::number(code)+QStringLiteral(".gfd"));
        QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(source.value(),path).success);
        const auto opened=service->load(path,context);
        QVERIFY(opened.succeeded() && opened.sources.size()==1U);
        const auto& frame=*opened.sources.front().root;
        QCOMPARE(frame.images().size(),std::size_t(1));
        QCOMPARE(frame.sourceComponents().size(),std::size_t(1));
        const auto& original=*frame.firstSourceComponent();
        const GraphicsImageHandle image=imageHandle(frame);
        QCOMPARE(imageFormat(image),static_cast<GraphicsPixelFormat>(code));
        QCOMPARE(image->channels.front().componentId,original.descriptor.id);
        QVERIFY(image.descriptor().derivedFromSources.empty());
        QCOMPARE(imageBytes(image).data(),original.payload.partBytes[0].data());
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor().capture,original.descriptor.capture));
        QVERIFY(original.payload.layout.format==layout.format);
        QCOMPARE(original.payload.partBytes[0].size(),bytes.size());
        QVERIFY(std::equal(bytes.begin(),bytes.end(),original.payload.partBytes[0].begin()));
        const GraphicsImageHandle displayable=NativeImageConversion::displayableImage(image);
        QVERIFY(displayable);
        QCOMPARE(imageFormat(displayable),GraphicsPixelFormat::RGB8);
    }
}

void GraphicsSceneFileLoaderTests::standardIntensityGfdOpenKeepsExplicitRole_data()
{
    QTest::addColumn<bool>("wide");
    QTest::addColumn<bool>("reportedIntensity");
    QTest::addColumn<bool>("reportedCoverage");
    QTest::newRow("blaze-mono16") << true << true << false;
    QTest::newRow("blaze-mono16-coverage") << true << true << true;
    QTest::newRow("stereo-mono8") << false << true << false;
    QTest::newRow("ordinary-mono16-unreported-role") << true << false << false;
    QTest::newRow("ordinary-mono8-unreported-role") << false << false << false;
}

void GraphicsSceneFileLoaderTests::standardIntensityGfdOpenKeepsExplicitRole()
{
    QFETCH(bool, wide);
    QFETCH(bool, reportedIntensity);
    QFETCH(bool, reportedCoverage);
    using Kind = GraphicsContentKind;
    using State = GraphicsRasterSampleCoverage;
    const std::vector<std::uint8_t> bytes = wide
        ? std::vector<std::uint8_t>{0,0,1,1,255,255,0xAA,0xBB,0,64,1,128,0,240,0xCC,0xDD}
        : std::vector<std::uint8_t>{0,17,255,0xAA,0xBB,90,128,240,0xCC,0xDD};
    const std::array<unsigned,6> codes = wide ? std::array<unsigned,6>{0,257,65535,16384,32769,61440}
                                            : std::array<unsigned,6>{0,17,255,90,128,240};
    const int stride = wide ? 8 : 5;
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc,
        wide ? 0x01100007U : 0x01080001U, std::nullopt, {}};
    layout.extent = GraphicsSampleExtent{3U,2U};
    layout.parts.resize(1U);
    auto& part = layout.parts.front();
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = layout.extent;
    part.byteOrder = wide ? GraphicsSampleByteOrder::LittleEndian : GraphicsSampleByteOrder::NotApplicable;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, std::uint64_t(stride*8)};
    auto context = GraphicsFrameContext::local();
    GraphicsFrameBuilder builder(context);
    auto original = builder.addSourceComponent("original", layout, {{bytes.data(),bytes.size()}});
    if (reportedIntensity) original.capture().content = Kind::Intensity;
    if (reportedCoverage)
        original.descriptor().rasterCoverage = GraphicsRasterCoverageReport{0U,
            std::vector<GraphicsRasterCoverageRegion>{
                {0,0,2,2,State::Measured}, {2,0,1,1,State::Unavailable}, {2,1,1,1,State::Unknown}}};
    const auto published = builder.publish();
    QVERIFY(published && !published.value().hasImage());
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("original.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(published.value(),path).success);
    const auto generic = GraphicsSceneFileIO::loadGraphicsFrame(path,context);
    QVERIFY(generic.succeeded() && !generic.frame.hasImage());
    const auto* service = configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened = service->load(path,context);
    QVERIFY2(opened.succeeded(),qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(),std::size_t(1));
    const auto& frame = *opened.sources.front().root;
    QCOMPARE(frame.images().size(),std::size_t(1));
    QCOMPARE(frame.sourceComponents().size(),std::size_t(1));
    const auto& raw = *frame.firstSourceComponent();
    const GraphicsImageHandle image = imageHandle(frame);
    const GraphicsImageReader reader(image);
    QVERIFY(reader.isValid());
    QVERIFY(raw.payload.layout.format == layout.format);
    QCOMPARE(raw.payload.partBytes[0].size(),bytes.size());
    QVERIFY(std::equal(bytes.begin(),bytes.end(),raw.payload.partBytes[0].begin()));
    QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture,image.descriptor().capture));
    QCOMPARE(image.descriptor().capture.content,reportedIntensity ? Kind::Intensity : Kind::Unspecified);
    QVERIFY(image.descriptor().derivedFromSources.empty());
    QCOMPARE(image->channels.front().componentId,raw.descriptor.id);
    QCOMPARE(imageBytes(image).data(),raw.payload.partBytes[0].data());
    QVERIFY(imageBytes(image).allocation()==raw.payload.partBytes[0].allocation());
    QCOMPARE(reader.stride,stride);
    QCOMPARE(imageFormat(image),wide ? GraphicsPixelFormat::Mono16 : GraphicsPixelFormat::Mono8);
    const auto coverage = frame.imageRasterCoverage(image.descriptor().id);
    QCOMPARE(coverage.has_value(),reportedCoverage);
    if (coverage) QCOMPARE(coverage->report->sourcePartIndex,raw.descriptor.rasterCoverage->sourcePartIndex);
    const auto plan = ImageDisplayPlan::resolve(image,{});
    const auto role = reportedIntensity ? QStringLiteral("Intensity") : QStringLiteral("Mono");
    for (int y=0;y<2;++y)
        for (int x=0;x<3;++x)
        {
            const auto code = codes[y*3+x];
            const auto pixel = QPoint(x,y);
            QCOMPARE(GraphicsCpu::sampleAnalysisPixel(reader,x,y,GraphicsCpu::AnalysisPixelChannel::Raw),
                     static_cast<double>(code));
            const auto absent = reportedCoverage && x==2;
            QString full = absent ? (y==0 ? QStringLiteral("Unavailable") : QStringLiteral("Unknown coverage"))
                                  : QStringLiteral("%1 %2").arg(role).arg(code);
            if (wide && !absent)
                full += QStringLiteral(" (%1)").arg(QString::number(code,16).rightJustified(4,QLatin1Char('0')).toUpper());
            QCOMPARE(ImageHoverSampler::nativeHoverText(reader,plan,pixel,{},coverage,image.descriptor().capture.content),
                     QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y).arg(full));
            QCOMPARE(ImageHoverSampler::nativePixelValueText(reader,plan,pixel,coverage),
                     absent ? (y==0 ? QStringLiteral("Unavailable") : QStringLiteral("Unknown")) : QString::number(code));
        }
}

void GraphicsSceneFileLoaderTests::reportedDisparityErrorGfdKeepsRawCodes_data()
{
    QTest::addColumn<bool>("reportedCoverage");
    QTest::newRow("no-coverage-report") << false;
    QTest::newRow("independent-coverage") << true;
}

void GraphicsSceneFileLoaderTests::reportedDisparityErrorGfdKeepsRawCodes()
{
    QFETCH(bool, reportedCoverage);
    using Kind = GraphicsContentKind;
    using State = GraphicsRasterSampleCoverage;

    constexpr std::array<std::uint8_t, 10> bytes{0,17,255,0xA1,0xA2,90,128,240,0xB1,0xB2};
    constexpr std::array<std::uint8_t, 6> codes{0,17,255,90,128,240};
    const GraphicsFormatIdentity identity{GraphicsFormatAuthority::Vendor,
        0x81080001U, std::nullopt, "Basler.pylon.EPixelType"};
    GraphicsSampleComponentLayout layout;
    layout.format = identity;
    layout.reportedFormatName = "Error8";
    layout.extent = GraphicsSampleExtent{3U,2U};
    layout.source.componentType = 0xFF02U;
    layout.parts.resize(1U);
    auto& part = layout.parts.front();
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded,40U};
    part.byteOrder = GraphicsSampleByteOrder::NotApplicable;
    part.source.partId = 0U;
    const GraphicsRasterCoverage report = std::vector<GraphicsRasterCoverageRegion>{
        {0,0,2,2,State::Measured}, {2,0,1,1,State::Unavailable}, {2,1,1,1,State::Unknown}};

    auto context = GraphicsFrameContext::local();
    GraphicsFrameBuilder builder(context);
    auto original = builder.addSourceComponent("original-error",layout,{{bytes.data(),bytes.size()}});
    original.capture().content = Kind::DisparityError;
    if (reportedCoverage)
        original.descriptor().rasterCoverage = GraphicsRasterCoverageReport{0U,report};
    const auto rawOnly = builder.publish();
    QVERIFY(rawOnly && !rawOnly.value().hasImage());

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto* service = configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto rawPath = directory.filePath(QStringLiteral("original-error.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(rawOnly.value(),rawPath).success);
    const auto opaque = service->load(rawPath,context);
    QVERIFY(opaque.succeeded() && opaque.sources.size()==1U);
    QVERIFY(!opaque.sources.front().root->hasImage());
    QCOMPARE(opaque.sources.front().root->sourceComponents().size(),std::size_t(1));
    const auto& opaqueSource = *opaque.sources.front().root->firstSourceComponent();
    QCOMPARE(opaqueSource.descriptor.capture.content,Kind::DisparityError);
    QVERIFY(opaqueSource.payload.layout.format == identity);
    QCOMPARE(opaqueSource.payload.partBytes[0].size(),bytes.size());
    QVERIFY(std::equal(bytes.begin(),bytes.end(),opaqueSource.payload.partBytes[0].begin()));

    GraphicsFrameAssembler assembler(context);
    assembler.revise(rawOnly.value());
    ImageSamples samples;
    samples.width = 3;
    samples.height = 2;
    samples.format = GraphicsPixelFormat::Mono8;
    samples.bytes.assign(codes.begin(), codes.end());
    samples.addTo(assembler, "error-codes", "Disparity error codes");
    auto& descriptor = assembler.content().images.back().descriptor;
    descriptor.capture = rawOnly.value().firstSourceComponent()->descriptor.capture;
    descriptor.derivedFromSources.push_back({"original-error",0U});
    if (reportedCoverage)
        descriptor.rasterCoverage = GraphicsRasterCoverageReport{std::nullopt,report};
    const auto published = std::move(assembler).publish();
    QVERIFY(published);

    const auto check = [&](const GraphicsFrame& frame) {
        QCOMPARE(frame.sourceComponents().size(),std::size_t(2));
        QCOMPARE(frame.images().size(),std::size_t(1));
        QVERIFY(frame.ranges().empty() && frame.pointClouds().empty());
        const auto& raw = *frame.firstSourceComponent();
        const GraphicsImageHandle typed = imageHandle(frame);
        const GraphicsImageReader reader(typed);
        QVERIFY(reader.isValid());
        QVERIFY(raw.payload.layout.format == identity);
        QVERIFY(!raw.payload.layout.standardLayoutFormat);
        QCOMPARE(raw.payload.layout.reportedFormatName,std::string("Error8"));
        QCOMPARE(raw.payload.layout.source.componentType.value(),std::uint64_t(0xFF02U));
        QCOMPARE(raw.payload.layout.parts[0].source.partId.value(),std::uint64_t(0));
        QVERIFY(!raw.payload.layout.parts[0].standardLayoutFormat);
        QCOMPARE(raw.payload.layout.parts[0].raster->rowStrideBits.value(),std::uint64_t(40));
        QCOMPARE(raw.payload.partBytes[0].size(),bytes.size());
        QVERIFY(std::equal(bytes.begin(),bytes.end(),raw.payload.partBytes[0].begin()));
        QCOMPARE(raw.descriptor.capture.content,Kind::DisparityError);
        QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture,typed.descriptor().capture));
        QVERIFY(!typed.descriptor().capture.camera.calibration);
        QCOMPARE(typed.descriptor().derivedFromSources.size(),std::size_t(1));
        QCOMPARE(typed.descriptor().derivedFromSources.front().sourceComponentId,raw.descriptor.id);
        QCOMPARE(typed.descriptor().derivedFromSources.front().partIndex.value(),std::uint32_t(0));
        QCOMPARE(typed->channels.front().componentId,std::string("error-codes.samples"));
        QCOMPARE(imageFormat(typed),GraphicsPixelFormat::Mono8);
        QCOMPARE(reader.stride,3);
        QCOMPARE(imageBytes(typed).size(),codes.size());
        QVERIFY(std::equal(codes.begin(),codes.end(),imageBytes(typed).begin()));
        QCOMPARE(raw.descriptor.rasterCoverage.has_value(),reportedCoverage);
        const auto coverage = frame.imageRasterCoverage(typed.descriptor().id);
        QCOMPARE(coverage.has_value(),reportedCoverage);
        if (reportedCoverage)
        {
            QCOMPARE(raw.descriptor.rasterCoverage->sourcePartIndex.value(),std::uint32_t(0));
            QCOMPARE(coverage->resourceId,typed.descriptor().id);
            QVERIFY(!coverage->report->sourcePartIndex);
        }
        const auto plan = ImageDisplayPlan::resolve(typed,{});
        for (int y=0; y<2; ++y)
            for (int x=0; x<3; ++x)
            {
                const auto code = codes[y*3+x];
                const auto pixel = QPoint(x,y);
                const bool unreported = reportedCoverage && x==2;
                if (reportedCoverage)
                {
                    const auto expected = x!=2 ? State::Measured : (y==0 ? State::Unavailable : State::Unknown);
                    QCOMPARE(graphicsRasterCoverageAt(raw.descriptor.rasterCoverage->coverage,x,y),expected);
                    QCOMPARE(graphicsRasterCoverageAt(coverage->report->coverage,x,y),expected);
                }
                QCOMPARE(GraphicsCpu::sampleAnalysisPixel(reader,x,y,GraphicsCpu::AnalysisPixelChannel::Raw),
                         static_cast<double>(code));
                const auto label = unreported ? (y==0 ? QStringLiteral("Unavailable") : QStringLiteral("Unknown coverage"))
                    : QStringLiteral("Disparity error code %1").arg(code);
                QCOMPARE(ImageHoverSampler::nativeHoverText(reader,plan,pixel,{},coverage,typed.descriptor().capture.content),
                         QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y).arg(label));
                QCOMPARE(ImageHoverSampler::nativePixelValueText(reader,plan,pixel,coverage),
                         unreported ? (y==0 ? QStringLiteral("Unavailable") : QStringLiteral("Unknown")) : QString::number(code));
            }
    };
    check(published.value());
    checkRelocatedSourceFrame(published.value(),context,2U,check);
    const auto path = directory.filePath(QStringLiteral("error-codes.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(published.value(),path).success);
    const auto reopened = service->load(path,context);
    QVERIFY(reopened.succeeded() && reopened.sources.size()==1U);
    check(*reopened.sources.front().root);
}

void GraphicsSceneFileLoaderTests::standardShortCoordinateCodesGfdKeepExplicitRole_data()
{
    QTest::addColumn<int>("formatIndex");
    QTest::addColumn<int>("role");
    constexpr const char* names[]{"c8","c10p","c12p"};
    constexpr const char* roles[]{"range","disparity-coverage","unreported"};
    for(int format=0;format<3;++format)
        for(int role=0;role<3;++role)
            QTest::newRow(qPrintable(QStringLiteral("%1-%2").arg(names[format]).arg(roles[role]))) << format << role;
}

void GraphicsSceneFileLoaderTests::standardShortCoordinateCodesGfdKeepExplicitRole()
{
    QFETCH(int,formatIndex);
    QFETCH(int,role);
    using Kind=GraphicsContentKind;
    using State=GraphicsRasterSampleCoverage;
    using C=GraphicsCpu::AnalysisPixelChannel;
    constexpr int width=4,height=2;
    struct Spec {
        std::uint32_t code;
        int bits;
        std::array<std::uint16_t,width*height> codes;
        std::array<std::uint8_t,12> wire;
    };
    constexpr Spec formats[]{
        {0x010800B1U,8,{0,17,255,128,1,127,129,240},
            {0x00,0x11,0xFF,0x80,0x01,0x7F,0x81,0xF0}},
        {0x010A00D7U,10,{0,257,1023,512,1,511,513,769},
            {0x00,0x04,0xF4,0x3F,0x80,0x01,0xFC,0x17,0x60,0xC0}},
        {0x010C00DAU,12,{0,513,4095,2048,1,2047,2049,3073},
            {0x00,0x10,0x20,0xFF,0x0F,0x80,0x01,0xF0,0x7F,0x01,0x18,0xC0}},
    };
    const auto& spec=formats[formatIndex];
    const auto kind=role==0?Kind::Range:role==1?Kind::Disparity:Kind::Unspecified;
    const bool report=role==1;
    const int rowBytes=width*spec.bits/8,stride=rowBytes+(report?2:0);
    std::vector<std::uint8_t> raw(std::size_t(stride*height));
    for(int y=0;y<height;++y)
    {
        std::copy_n(spec.wire.begin()+y*rowBytes,rowBytes,raw.begin()+y*stride);
        if(report) {raw[y*stride+rowBytes]=std::uint8_t(0xA0+y); raw[y*stride+rowBytes+1]=std::uint8_t(0xB0+y);}
    }
    GraphicsSampleComponentLayout declared;
    declared.format=GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc,spec.code,std::nullopt,{}};
    declared.extent=GraphicsSampleExtent{width,height};
    declared.parts.resize(1U);
    auto& part=declared.parts.front();
    part.kind=GraphicsSampleStorageKind::Raster;
    part.extent=declared.extent;
    part.raster=GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded,std::uint64_t(stride)*8U};
    part.byteOrder=GraphicsSampleByteOrder::NotApplicable;
    part.bitOrder=spec.bits==8?GraphicsSampleBitOrder::NotApplicable:GraphicsSampleBitOrder::LeastSignificantFirst;
    part.source.partId=15U;
    auto context=GraphicsFrameContext::local();
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex=138U;
    auto original=builder.addSourceComponent("c-code-original",declared,{{raw.data(),raw.size()}},
        "Original coordinate code","capture");
    original.capture().content=kind;
    original.capture().attributes.setReal("ExposureTime",12.5,"us");
    if(report)
        original.descriptor().rasterCoverage=GraphicsRasterCoverageReport{0U,
            std::vector<GraphicsRasterCoverageRegion>{{0U,0U,3U,height,State::Measured},
                {3U,0U,1U,1U,State::Unavailable},{3U,1U,1U,1U,State::Unknown}}};
    const auto published=builder.publish();
    QVERIFY(published && !published.value().hasImage());
    const auto& originalResource=*published.value().firstSourceComponent();
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path=dir.filePath(QStringLiteral("coordinate-code.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(published.value(),path).success);
    const auto generic=GraphicsSceneFileIO::loadGraphicsFrame(path,context);
    QVERIFY(generic.succeeded() && !generic.frame.hasImage());
    QVERIFY(std::equal(raw.begin(),raw.end(),generic.frame.firstSourceComponent()->payload.partBytes[0].begin()));
    const auto* service=configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened=service->load(path,context);
    QVERIFY2(opened.succeeded(),qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(),std::size_t(1));
    const auto& frame=*opened.sources.front().root;
    QCOMPARE(frame.sourceComponents().size(),std::size_t(1));
    QCOMPARE(frame.images().size(),std::size_t(1));
    QVERIFY(frame.ranges().empty() && frame.pointClouds().empty() && frame.surfaces().empty());
    const auto check=[&](const GraphicsFrame& value) {
        QCOMPARE(value.images().size(),std::size_t(1));
        QCOMPARE(value.sourceComponents().size(),std::size_t(1));
        QVERIFY(value.ranges().empty() && value.pointClouds().empty() && value.surfaces().empty());
        const auto& source=*value.firstSourceComponent();
        const GraphicsImageHandle image=imageHandle(value);
        const GraphicsImageReader reader(image);
        QVERIFY(reader.isValid());
        QVERIFY(source.payload.layout.format==declared.format);
        QCOMPARE(source.payload.layout.parts[0].bitOrder,part.bitOrder);
        QCOMPARE(source.payload.layout.parts[0].byteOrder,part.byteOrder);
        QCOMPARE(source.payload.layout.parts[0].source.partId.value(),std::uint64_t(15));
        QCOMPARE(source.payload.layout.parts[0].raster->rowStrideBits.value(),std::uint64_t(stride)*8U);
        QCOMPARE(source.payload.partBytes[0].size(),raw.size());
        QVERIFY(std::equal(raw.begin(),raw.end(),source.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(source.descriptor.capture,originalResource.descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor().capture,source.descriptor.capture));
        QCOMPARE(image.descriptor().capture.content,kind);
        QCOMPARE(image.descriptor().displayName,source.descriptor.displayName);
        QCOMPARE(image.descriptor().groupId,source.descriptor.groupId);
        QCOMPARE(value.metadata().frameIndex.value(),std::uint64_t(138));
        QCOMPARE(image->channels.front().componentId,source.descriptor.id);
        QVERIFY(image.descriptor().derivedFromSources.empty());
        QCOMPARE(imageFormat(image),static_cast<GraphicsPixelFormat>(spec.code));
        QCOMPARE(reader.info.componentBits,spec.bits);
        QCOMPARE(image->width,width); QCOMPARE(image->height,height);
        QCOMPARE(imageBytes(image).data(),source.payload.partBytes[0].data());
        QVERIFY(imageBytes(image).allocation()==source.payload.partBytes[0].allocation());
        const auto imageValues=imageCodes(image);
        QCOMPARE(imageValues.size(),std::size_t(width*height));
        for(int i=0;i<width*height;++i) QCOMPARE(imageValues[std::size_t(i)],static_cast<double>(spec.codes[i]));
        QCOMPARE(source.descriptor.rasterCoverage.has_value(),report);
        const auto coverage=value.imageRasterCoverage(image.descriptor().id);
        QCOMPARE(coverage.has_value(),report);
        if(coverage)
        {
            QCOMPARE(coverage->report->sourcePartIndex,originalResource.descriptor.rasterCoverage->sourcePartIndex);
            QCOMPARE(coverage->resourceId,std::string_view(source.descriptor.id));
        }
        const auto plan=ImageDisplayPlan::resolve(image,{});
        QImage scratch;
        ImageDisplayTransform transform;
        transform.setNativeSourceImage(image,plan,scratch,{},1);
        const auto raster=transform.displayImage();
        QCOMPARE(raster.size(),QSize(width,height));
        const QString label=kind==Kind::Range?QStringLiteral("Range code"):kind==Kind::Disparity?QStringLiteral("Disparity code"):QStringLiteral("Mono");
        for(int y=0;y<height;++y)
            for(int x=0;x<width;++x)
            {
                const auto code=spec.codes[y*width+x];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader,x,y,C::Raw)==code);
                const int shade=code>>(spec.bits-8);
                QCOMPARE(raster.pixelColor(x,y),QColor(shade,shade,shade));
                const bool hidden=report && x==3;
                QString full=hidden?QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y)
                    .arg(y==0?QStringLiteral("Unavailable"):QStringLiteral("Unknown coverage"))
                    :QStringLiteral("X%1 Y%2 | %3 %4").arg(x).arg(y).arg(label).arg(code);
                if(!hidden && spec.bits>8)
                    full+=QStringLiteral(" (%1)").arg(QString::number(code,16).rightJustified(4,QLatin1Char('0')).toUpper());
                const auto compact=hidden?(y==0?QStringLiteral("Unavailable"):QStringLiteral("Unknown")):QString::number(code);
                QCOMPARE(ImageHoverSampler::nativeHoverText(reader,plan,QPoint(x,y),{},coverage,image.descriptor().capture.content),full);
                QCOMPARE(ImageHoverSampler::nativePixelValueText(reader,plan,QPoint(x,y),coverage),compact);
            }
    };
    check(frame);
    if(QTest::currentTestFailed()) return;
    checkRelocatedSourceFrame(frame,context,1U,check);
    const auto typedPath=dir.filePath(QStringLiteral("coordinate-code-view.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(frame,typedPath).success);
    const auto reopened=service->load(typedPath,context);
    QVERIFY(reopened.succeeded() && reopened.sources.size()==1U);
    check(*reopened.sources.front().root);
}

void GraphicsSceneFileLoaderTests::standardC32fDiagnosticGfdKeepsExplicitRole_data()
{
    QTest::addColumn<int>("role");
    QTest::addColumn<int>("reportMode");
    QTest::addColumn<int>("orderMode");
    QTest::newRow("range-no-report") << 0 << 0 << 0;
    QTest::newRow("range-part-coverage") << 0 << 1 << 0;
    QTest::newRow("disparity-no-report") << 1 << 0 << 0;
    QTest::newRow("disparity-whole-coverage") << 1 << 2 << 0;
    QTest::newRow("unreported-role") << 2 << 0 << 0;
    QTest::newRow("range-reported-other-order") << 0 << 1 << 1;
    QTest::newRow("disparity-unreported-order") << 1 << 2 << 2;
}

void GraphicsSceneFileLoaderTests::standardC32fDiagnosticGfdKeepsExplicitRole()
{
    QFETCH(int,role);
    QFETCH(int,reportMode);
    QFETCH(int,orderMode);
    using Kind=GraphicsContentKind;
    using State=GraphicsRasterSampleCoverage;
    using C=GraphicsCpu::AnalysisPixelChannel;
    namespace Wide=GraphicsStandardWideMonoSourceFixture;
    const auto kind=role==0?Kind::Range:role==1?Kind::Disparity:Kind::Unspecified;
    constexpr int width=Wide::width,height=Wide::height,stride=Wide::stride;
    constexpr Wide::Case fixture{0x012000BFU,GraphicsPixelFormat::Mono32f,true,
        {0x00000000U,0x3F000000U,0x3F000001U,0x41480000U,0x40500000U,0x00000000U},
        {0.0,0.5,0.5+1.0/16777216.0,12.5,3.25,0.0}};
    auto raw=Wide::bytes(fixture);
    auto declared=Wide::layout(fixture.code);
    if(orderMode==1)
    {
        declared.parts[0].byteOrder=Wide::nativeOrder()==GraphicsSampleByteOrder::LittleEndian
            ?GraphicsSampleByteOrder::BigEndian:GraphicsSampleByteOrder::LittleEndian;
        for(int y=0;y<height;++y)
            for(int x=0;x<width;++x)
                std::reverse(raw.begin()+y*stride+x*4,raw.begin()+y*stride+x*4+4);
    }
    else if(orderMode==2)
        declared.parts[0].byteOrder=GraphicsSampleByteOrder::Unspecified;
    declared.parts[0].bitOrder=GraphicsSampleBitOrder::NotApplicable;
    declared.parts[0].source.partId=16U;
    auto context=GraphicsFrameContext::local();
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex=142U;
    auto source=builder.addSourceComponent("original-c32f",declared,{{raw.data(),raw.size()}},
        "Original C32f","capture");
    source.capture().content=kind;
    source.capture().attributes.setReal("ExposureTime",18.5,"us");
    if(reportMode)
        source.descriptor().rasterCoverage=GraphicsRasterCoverageReport{
            reportMode==1?std::optional<std::uint32_t>(0U):std::nullopt,
            std::vector<GraphicsRasterCoverageRegion>{{0U,0U,width,1U,State::Measured},
                {0U,1U,1U,1U,State::Measured},{1U,1U,1U,1U,State::Unavailable},{2U,1U,1U,1U,State::Unknown}}};
    const auto published=builder.publish();
    QVERIFY(published && !published.value().hasImage() && published.value().ranges().empty());
    const auto& originalResource=*published.value().firstSourceComponent();
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path=dir.filePath(QStringLiteral("c32f-original.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(published.value(),path).success);
    const auto generic=GraphicsSceneFileIO::loadGraphicsFrame(path,context);
    QVERIFY(generic.succeeded() && !generic.frame.hasImage() && generic.frame.ranges().empty());
    QVERIFY(std::equal(raw.begin(),raw.end(),generic.frame.firstSourceComponent()->payload.partBytes[0].begin()));
    const auto* service=configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened=service->load(path,context);
    QVERIFY2(opened.succeeded(),qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(),std::size_t(1));
    const auto& frame=*opened.sources.front().root;
    QCOMPARE(frame.sourceComponents().size(),std::size_t(1));
    QVERIFY(frame.ranges().empty() && frame.pointClouds().empty() && frame.surfaces().empty());
    if(orderMode==2)
    {
        // An unreported byte order has no interpretable image; preserve the source.
        QVERIFY(!frame.hasImage());
        const auto& kept=*frame.firstSourceComponent();
        QVERIFY(kept.payload.layout.format==declared.format);
        QCOMPARE(kept.payload.layout.parts[0].byteOrder,declared.parts[0].byteOrder);
        QCOMPARE(kept.payload.layout.parts[0].source.partId.value(),std::uint64_t(16));
        QCOMPARE(kept.payload.layout.parts[0].raster->rowStrideBits.value(),std::uint64_t(stride*8));
        QCOMPARE(kept.payload.partBytes[0].size(),raw.size());
        QVERIFY(std::equal(raw.begin(),raw.end(),kept.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(kept.descriptor.capture,originalResource.descriptor.capture));
        QVERIFY(kept.descriptor.rasterCoverage && originalResource.descriptor.rasterCoverage);
        QVERIFY(kept.descriptor.rasterCoverage->sourcePartIndex==originalResource.descriptor.rasterCoverage->sourcePartIndex);
        for(int y=0;y<height;++y)
            for(int x=0;x<width;++x)
                QCOMPARE(graphicsRasterCoverageAt(kept.descriptor.rasterCoverage->coverage,x,y),
                    graphicsRasterCoverageAt(originalResource.descriptor.rasterCoverage->coverage,x,y));
        return;
    }
    QCOMPARE(frame.images().size(),std::size_t(1));
    const float referenceValues[]{0.0F,0.5F,0x1.000002p-1F,12.5F,3.25F,0.0F};
    const GraphicsImageSource referenceSource{referenceValues,width,height,GraphicsPixelFormat::Mono32f,
        width*4,sizeof(referenceValues)};
    const auto reference=GraphicsFrame::fromImage(referenceSource);
    QVERIFY(reference);
    QImage referenceBuffer;
    const auto referenceRaster=NativeImageConversion::convertGraphicsImageToQImage(
        imageHandle(reference.value()),referenceBuffer,{},1);
    const std::array<QString,6> fullValues{QStringLiteral("0"),QStringLiteral("0.5"),QStringLiteral("0.50000006"),
        QStringLiteral("12.5"),QStringLiteral("3.25"),QStringLiteral("0")};
    const std::array<QString,6> compactValues{QStringLiteral("0"),QStringLiteral("0.5"),QStringLiteral("0.5"),
        QStringLiteral("12.5"),QStringLiteral("3.25"),QStringLiteral("0")};
    const auto check=[&](const GraphicsFrame& value) {
        QCOMPARE(value.images().size(),std::size_t(1));
        QCOMPARE(value.sourceComponents().size(),std::size_t(1));
        QVERIFY(value.ranges().empty() && value.pointClouds().empty() && value.surfaces().empty());
        const auto& rawSource=*value.firstSourceComponent();
        const GraphicsImageHandle image=imageHandle(value);
        const GraphicsImageReader reader(image);
        QVERIFY(reader.isValid());
        QVERIFY(rawSource.payload.layout.format==declared.format);
        QCOMPARE(rawSource.payload.layout.parts[0].byteOrder,declared.parts[0].byteOrder);
        QCOMPARE(rawSource.payload.layout.parts[0].source.partId.value(),std::uint64_t(16));
        QCOMPARE(rawSource.payload.layout.parts[0].raster->rowStrideBits.value(),std::uint64_t(stride*8));
        QCOMPARE(rawSource.payload.partBytes[0].size(),raw.size());
        QVERIFY(std::equal(raw.begin(),raw.end(),rawSource.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(rawSource.descriptor.capture,originalResource.descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor().capture,rawSource.descriptor.capture));
        QCOMPARE(image.descriptor().capture.content,kind);
        QCOMPARE(image.descriptor().displayName,rawSource.descriptor.displayName);
        QCOMPARE(value.metadata().frameIndex.value(),std::uint64_t(142));
        QCOMPARE(image->channels.front().componentId,rawSource.descriptor.id);
        QVERIFY(image.descriptor().derivedFromSources.empty());
        QCOMPARE(imageFormat(image),static_cast<GraphicsPixelFormat>(fixture.code));
        QCOMPARE(image->width,width); QCOMPARE(image->height,height);
        if (reader.data() != nullptr) QCOMPARE(reader.stride,stride);
        QCOMPARE(imageBytes(image).data(),rawSource.payload.partBytes[0].data());
        QVERIFY(imageBytes(image).allocation()==rawSource.payload.partBytes[0].allocation());
        QCOMPARE(rawSource.descriptor.rasterCoverage.has_value(),reportMode!=0);
        const auto coverage=value.imageRasterCoverage(image.descriptor().id);
        QCOMPARE(coverage.has_value(),reportMode!=0);
        if(coverage)
        {
            QCOMPARE(coverage->report->sourcePartIndex,originalResource.descriptor.rasterCoverage->sourcePartIndex);
            QCOMPARE(coverage->resourceId,std::string_view(rawSource.descriptor.id));
        }
        const GraphicsImageHandle displayable=NativeImageConversion::displayableImage(image);
        QVERIFY(displayable);
        const auto plan=ImageDisplayPlan::resolve(displayable,{});
        QImage buffer;
        QCOMPARE(NativeImageConversion::convertGraphicsImageToQImage(displayable,buffer,{},1),referenceRaster);
        const QString label=kind==Kind::Range?QStringLiteral("Range code"):kind==Kind::Disparity?QStringLiteral("Disparity code"):QStringLiteral("Mono");
        for(int y=0;y<height;++y)
            for(int x=0;x<width;++x)
            {
                const int i=y*width+x;
                QVERIFY(graphicsImageScalarAt(reader,x,y)==fixture.values[i]);
                const bool hidden=reportMode && y==1 && x>0;
                const auto full=hidden?QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y)
                    .arg(x==1?QStringLiteral("Unavailable"):QStringLiteral("Unknown coverage"))
                    :QStringLiteral("X%1 Y%2 | %3 %4").arg(x).arg(y).arg(label).arg(fullValues[i]);
                const auto compact=hidden?(x==1?QStringLiteral("Unavailable"):QStringLiteral("Unknown"))
                    :compactValues[i];
                QCOMPARE(ImageHoverSampler::nativeHoverText(reader,plan,QPoint(x,y),{},coverage,image.descriptor().capture.content),full);
                QCOMPARE(ImageHoverSampler::nativePixelValueText(reader,plan,QPoint(x,y),coverage),compact);
            }
    };
    check(frame);
    if(QTest::currentTestFailed()) return;
    checkRelocatedSourceFrame(frame,context,1U,check);
    const auto typedPath=dir.filePath(QStringLiteral("c32f-view.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(frame,typedPath).success);
    const auto reopened=service->load(typedPath,context);
    QVERIFY(reopened.succeeded() && reopened.sources.size()==1U);
    check(*reopened.sources.front().root);
}

void GraphicsSceneFileLoaderTests::standardC32fAuthoredRangeKeepsItsOriginal()
{
    namespace Wide=GraphicsStandardWideMonoSourceFixture;
    constexpr int width=3,height=2;
    const std::array<float,width*height> z{0.F,0.5F,1.25F,2.F,3.25F,4.5F};
    const std::array<std::uint8_t,width*height> mask{1,1,1,1,0,1};
    auto context=GraphicsFrameContext::local();
    const auto layout=Wide::layout(0x012000BFU,width,height,width*4);
    GraphicsFrameBuilder builder(context);
    auto source=builder.addSourceComponent("original-z",layout,{{z.data(),sizeof(z)}},"Calibrated original","capture");
    source.capture().content=GraphicsContentKind::Range;
    auto authored=builder.addRange("producer-range",width,height);
    authored->z.samples=source.channel(0U);
    authored->z.scale=2.0;
    authored->z.offset=10.0;
    authored->lengthUnit=GraphicsLengthUnit::Micrometer;
    authored.addValidity(authored->z,mask.data());
    const auto published=builder.publish();
    QVERIFY(published && !published.value().hasImage() && published.value().ranges().size()==1U);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path=dir.filePath(QStringLiteral("producer-c32f-range.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(published.value(),path).success);
    const auto* service=configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened=service->load(path,context);
    QVERIFY(opened.succeeded() && opened.sources.size()==1U);
    const auto& frame=*opened.sources.front().root;
    QVERIFY(!frame.hasImage());
    QCOMPARE(frame.sourceComponents().size(),std::size_t(2));
    QCOMPARE(frame.ranges().size(),std::size_t(1));
    const auto& range=*frame.firstRange();
    QCOMPARE(range.descriptor.id,std::string("producer-range"));
    QCOMPARE(range.payload.z.samples.componentId,std::string("original-z"));
    const auto samples=rangeSamples(frame);
    QCOMPARE(samples.zValues,(std::vector<float>(z.begin(),z.end())));
    QCOMPARE(samples.validMask,(std::vector<std::uint8_t>(mask.begin(),mask.end())));
    QCOMPARE(range.payload.z.scale,2.0);
    QCOMPARE(range.payload.z.offset,10.0);
    QCOMPARE(range.payload.lengthUnit,GraphicsLengthUnit::Micrometer);
}

void GraphicsSceneFileLoaderTests::standardC16DiagnosticGfdKeepsExplicitRole_data()
{
    using namespace GraphicsStandardC16DiagnosticSourceFixture;
    QTest::addColumn<int>("caseIndex");
    for(int i=0;i<int(std::size(cases));++i) QTest::newRow(cases[i].name)<<i;
}

void GraphicsSceneFileLoaderTests::standardC16DiagnosticGfdKeepsExplicitRole()
{
    using namespace GraphicsStandardC16DiagnosticSourceFixture;
    QFETCH(int,caseIndex);
    const auto& spec=cases[caseIndex];
    auto context=GraphicsFrameContext::local();
    const auto original=sourceFrame(context,spec);
    QVERIFY(original && !original.value().hasImage());
    const auto& source=*original.value().firstSourceComponent();
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path=dir.filePath(QStringLiteral("coordinate.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(original.value(),path).success);
    const auto* service=configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto ordinary=GraphicsSceneFileIO::loadGraphicsFrame(path,context);
    QVERIFY(ordinary.succeeded() && !ordinary.frame.hasImage());
    const auto opened=service->load(path,context);
    QVERIFY(opened.succeeded() && opened.sources.size()==1U);
    const auto& projected=*opened.sources.front().root;
    QCOMPARE(projected.sourceComponents().size(),std::size_t(1));
    QCOMPARE(projected.images().size(),std::size_t(1));
    QVERIFY(projected.ranges().empty() && projected.pointClouds().empty() && projected.surfaces().empty());
    const auto check=[&](const GraphicsFrame& frame) {
        QCOMPARE(frame.images().size(),std::size_t(1));
        QVERIFY(frame.ranges().empty() && frame.pointClouds().empty() && frame.surfaces().empty());
        const auto& raw=*frame.firstSourceComponent();
        const GraphicsImageHandle image=imageHandle(frame);
        const GraphicsImageReader reader(image);
        QVERIFY(reader.isValid());
        QVERIFY(raw.payload.layout.format==source.payload.layout.format);
        QCOMPARE(raw.payload.layout.parts[0].byteOrder,GraphicsSampleByteOrder::LittleEndian);
        QCOMPARE(raw.payload.layout.parts[0].source.partId.value(),std::uint64_t(4));
        QCOMPARE(raw.payload.partBytes[0].size(),bytes.size());
        QVERIFY(std::equal(bytes.begin(),bytes.end(),raw.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture,source.descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor().capture,raw.descriptor.capture));
        QCOMPARE(image.descriptor().capture.content,spec.kind);
        QCOMPARE(image.descriptor().displayName,source.descriptor.displayName);
        QCOMPARE(image->channels.front().componentId,raw.descriptor.id);
        QVERIFY(image.descriptor().derivedFromSources.empty());
        QCOMPARE(imageFormat(image),GraphicsPixelFormat::Coord3D_C16);
        QCOMPARE(reader.info.componentBits,16);
        QCOMPARE(image->width,width);
        QCOMPARE(image->height,height);
        QCOMPARE(imageBytes(image).data(),raw.payload.partBytes[0].data());
        QVERIFY(imageBytes(image).allocation()==raw.payload.partBytes[0].allocation());
        const auto imageValues=imageCodes(image);
        QCOMPARE(imageValues.size(),std::size_t(width*height));
        for(int i=0;i<width*height;++i) QCOMPARE(imageValues[std::size_t(i)],static_cast<double>(samples[i]));
        const auto coverage=frame.imageRasterCoverage(image.descriptor().id);
        QCOMPARE(coverage.has_value(),spec.coverage);
        if(coverage)
        {
            QCOMPARE(coverage->report->sourcePartIndex,source.descriptor.rasterCoverage->sourcePartIndex);
            QCOMPARE(coverage->resourceId,std::string_view(raw.descriptor.id));
        }
        for(int y=0;y<height;++y)
            for(int x=0;x<width;++x)
            {
                const auto value=samples[y*width+x];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader,x,y,GraphicsCpu::AnalysisPixelChannel::Raw)==value);
                if(coverage) QCOMPARE(graphicsRasterCoverageAt(coverage->report->coverage,x,y),coverageAt(spec,x,y));
            }
    };
    check(projected);
    checkRelocatedSourceFrame(projected,context,1U,check);
    const auto typedPath=dir.filePath(QStringLiteral("existing-typed.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(projected,typedPath).success);
    const auto reopened=service->load(typedPath,context);
    QVERIFY(reopened.succeeded() && reopened.sources.size()==1U);
    check(*reopened.sources.front().root);
    QCOMPARE(reopened.sources.front().root->firstImage()->descriptor.id,projected.firstImage()->descriptor.id);
    if(spec.kind==Kind::Range && !spec.coverage)
    {
        GraphicsFrameAssembler builder(context);
        builder.revise(original.value());
        const std::array<float,width*height> authoredZ{1.F,2.F,3.F,4.F,5.F,6.F};
        RangeSamples range;
        range.width=width;
        range.height=height;
        range.xyCoordinateMode=RangeFrameXYCoordinateMode::PixelGrid;
        range.zValues.assign(authoredZ.begin(),authoredZ.end());
        range.addTo(builder,"producer-range");
        builder.content().ranges.back().descriptor.derivedFromSources.push_back({source.descriptor.id,0U});
        const auto typed=std::move(builder).publish();
        QVERIFY(typed);
        const auto producerPath=dir.filePath(QStringLiteral("producer-range.gfd"));
        QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(typed.value(),producerPath).success);
        const auto producer=service->load(producerPath,context);
        QVERIFY(producer.succeeded() && producer.sources.size()==1U);
        const auto& root=*producer.sources.front().root;
        QVERIFY(root.images().empty());
        QCOMPARE(root.ranges().size(),std::size_t(1));
        QCOMPARE(root.firstRange()->descriptor.id,std::string("producer-range"));
        QVERIFY(std::equal(authoredZ.begin(),authoredZ.end(),rangeSamples(root).zValues.begin()));
    }
}

void GraphicsSceneFileLoaderTests::standardLowBitContinuousOriginalRoundTrip_data()
{
    QTest::addColumn<int>("formatIndex");
    QTest::newRow("mono2p-continuous") << 0;
    QTest::newRow("mono4p-continuous") << 1;
}

void GraphicsSceneFileLoaderTests::standardLowBitContinuousOriginalRoundTrip()
{
    using namespace GraphicsStandardLowBitMonoSourceFixture;
    QFETCH(int, formatIndex);
    const auto& spec = formats[formatIndex];
    const auto declared = continuousLayout(spec);
    const auto raw = continuousBytes(spec);
    QCOMPARE(raw.size(), std::size_t((width * height * spec.bits + 7) / 8));
    auto context = GraphicsFrameContext::local();
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex = 61U;
    auto original = builder.addSourceComponent("continuous-mono", declared,
        {{raw.data(), raw.size()}}, "Original continuous Mono", "capture");
    original.capture().attributes.setReal("ExposureTime", 32.5, "us");
    const auto frame = builder.publish();
    QVERIFY(frame && frame.value().isValid());
    const auto check = [&](const GraphicsFrame& value) {
        QVERIFY(!value.hasImage());
        QCOMPARE(value.sourceComponents().size(), std::size_t(1));
        QCOMPARE(value.metadata().frameIndex.value(), std::uint64_t(61));
        const auto& source = *value.firstSourceComponent();
        QVERIFY(source.payload.isValid());
        QVERIFY(source.payload.layout.format == declared.format);
        QVERIFY(source.payload.layout.extent);
        QCOMPARE(source.payload.layout.extent->width, std::uint64_t(width));
        QCOMPARE(source.payload.layout.extent->height.value(), std::uint64_t(height));
        QCOMPARE(source.payload.layout.parts.size(), std::size_t(1));
        const auto& part = source.payload.layout.parts.front();
        QVERIFY(part.extent && part.raster);
        QCOMPARE(part.extent->width, std::uint64_t(width));
        QCOMPARE(part.extent->height.value(), std::uint64_t(height));
        QCOMPARE(part.raster->boundary, GraphicsSampleRowBoundary::ImageContinuous);
        QVERIFY(!part.raster->rowStrideBits && !part.rowStartBit(1U));
        QCOMPARE(part.firstBitOffset, std::uint8_t(0));
        QCOMPARE(part.bitOrder, GraphicsSampleBitOrder::LeastSignificantFirst);
        QCOMPARE(part.byteOrder, GraphicsSampleByteOrder::NotApplicable);
        QCOMPARE(part.source.partId.value(), std::uint64_t(3));
        QCOMPARE(source.payload.partBytes[0].size(), raw.size());
        QVERIFY(std::equal(raw.begin(), raw.end(), source.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(source.descriptor.capture,
            frame.value().firstSourceComponent()->descriptor.capture));
    };
    check(frame.value());
    checkRelocatedSourceFrame(frame.value(), context, 1U, check);
    QByteArray encoded;
    QBuffer output(&encoded);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame.value(), output).success);
    output.close();
    QBuffer input(&encoded);
    QVERIFY(input.open(QIODevice::ReadOnly));
    const auto restored = GraphicsSceneFileIO::readGraphicsFrame(input, context);
    QVERIFY2(restored.succeeded(), qPrintable(restored.diagnostic));
    check(restored.frame);
}

void GraphicsSceneFileLoaderTests::viewerFileServiceShowsContinuousOriginalWithUnreportedOrder_data()
{
    QTest::addColumn<int>("formatIndex");
    QTest::newRow("mono2p-unreported-order") << 0;
    QTest::newRow("mono4p-unreported-order") << 1;
}

void GraphicsSceneFileLoaderTests::viewerFileServiceShowsContinuousOriginalWithUnreportedOrder()
{
    using namespace GraphicsStandardLowBitMonoSourceFixture;
    QFETCH(int, formatIndex);
    const auto& spec = formats[formatIndex];
    const auto bytes = continuousBytes(spec);
    auto declared = continuousLayout(spec);
    // The name of a standard format already fixes the order of the bits. A
    // source that does not report it as well can be shown and stays as it is.
    declared.parts[0].bitOrder = GraphicsSampleBitOrder::Unspecified;
    auto context = GraphicsFrameContext::local();
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex = 62U;
    auto source = builder.addSourceComponent("unreported-order", declared,
        {{bytes.data(), bytes.size()}}, "Original Mono", "capture");
    source.capture().attributes.setReal("ExposureTime", 32.5, "us");
    const auto original = builder.publish();
    QVERIFY(original && !original.value().hasImage());
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("unreported-order.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(original.value(), path).success);
    const auto* service = configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened = service->load(path, context);
    QVERIFY(opened.succeeded());
    QCOMPARE(opened.sources.size(), std::size_t(1));
    QVERIFY(opened.sources.front().root);
    const auto& frame = *opened.sources.front().root;
    QVERIFY(frame.isValid());
    const GraphicsImageHandle image = imageHandle(frame);
    QCOMPARE(image->channels.front().componentId, std::string("unreported-order"));
    const auto codes = imageCodes(image);
    QCOMPARE(codes.size(), std::size_t(width * height));
    for (std::size_t i = 0U; i < codes.size(); ++i)
        QCOMPARE(codes[i], double((bytes[i * spec.bits / 8U] >> (i * spec.bits % 8U)) & ((1U << spec.bits) - 1U)));
    QCOMPARE(frame.sourceComponents().size(), std::size_t(1));
    QCOMPARE(frame.metadata().frameIndex.value(), std::uint64_t(62));
    const auto& retained = *frame.firstSourceComponent();
    QCOMPARE(retained.descriptor.id, std::string("unreported-order"));
    QVERIFY(retained.payload.layout.format == declared.format);
    QVERIFY(retained.payload.layout.extent && retained.payload.layout.parts[0].raster);
    QCOMPARE(retained.payload.layout.extent->width, std::uint64_t(width));
    QCOMPARE(retained.payload.layout.extent->height.value(), std::uint64_t(height));
    QCOMPARE(retained.payload.layout.parts[0].raster->boundary, GraphicsSampleRowBoundary::ImageContinuous);
    QVERIFY(!retained.payload.layout.parts[0].raster->rowStrideBits);
    QCOMPARE(retained.payload.layout.parts[0].bitOrder, GraphicsSampleBitOrder::Unspecified);
    QCOMPARE(retained.payload.layout.parts[0].source.partId.value(), std::uint64_t(3));
    QCOMPARE(retained.payload.partBytes[0].size(), bytes.size());
    QVERIFY(std::equal(bytes.begin(), bytes.end(), retained.payload.partBytes[0].begin()));
    QVERIFY(GraphicsCaptureFixture::same(retained.descriptor.capture,
        original.value().firstSourceComponent()->descriptor.capture));
}

void GraphicsSceneFileLoaderTests::standardRgb10p32GfdKeepsOriginalCodes_data()
{
    QTest::addColumn<int>("padding");
    QTest::addColumn<int>("reportMode");
    QTest::newRow("dense-absent") << 0 << 0;
    QTest::newRow("padded-part") << 3 << 1;
    QTest::newRow("padded-whole") << 5 << 2;
}

void GraphicsSceneFileLoaderTests::standardRgb10p32GfdKeepsOriginalCodes()
{
    QFETCH(int,padding);
    QFETCH(int,reportMode);
    using C = GraphicsCpu::AnalysisPixelChannel;
    using State = GraphicsRasterSampleCoverage;
    constexpr int width=3, height=2;
    const int stride = width*4 + padding;
    constexpr std::array<std::array<int,3>,6> codes{{
        {512,256,64},{513,257,65},{0,1,1023},
        {1023,0,2},{511,512,513},{255,256,257}}};
    constexpr std::array<std::uint8_t,24> wire{
        0x00,0x02,0x04,0x04, 0x01,0x06,0x14,0x04, 0x00,0x04,0xF0,0x3F,
        0xFF,0x03,0x20,0x00, 0xFF,0x01,0x18,0x20, 0xFF,0x00,0x14,0x10};
    constexpr std::array<std::array<int,3>,6> display{{
        {128,64,16},{128,64,16},{0,0,255},{255,0,0},{127,128,128},{63,64,64}}};
    std::vector<std::uint8_t> raw(std::size_t(stride*height));
    for(int y=0;y<height;++y)
    {
        std::copy_n(wire.begin()+y*width*4,width*4,raw.begin()+y*stride);
        for(int i=0;i<padding;++i) raw[y*stride+width*4+i] = std::uint8_t(0xA0+y*8+i);
    }
    GraphicsSampleComponentLayout layout;
    layout.format=GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc,0x0220001DU,std::nullopt,{}};
    layout.extent=GraphicsSampleExtent{width,height};
    layout.parts.resize(1U);
    auto& part=layout.parts.front();
    part.kind=GraphicsSampleStorageKind::Raster;
    part.extent=layout.extent;
    part.raster=GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded,std::uint64_t(stride)*8U};
    part.byteOrder=GraphicsSampleByteOrder::LittleEndian;
    part.bitOrder=GraphicsSampleBitOrder::LeastSignificantFirst;
    part.source.partId=13U;
    auto context=GraphicsFrameContext::local();
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex=128U;
    auto original=builder.addSourceComponent("rgb10p32-original",layout,{{raw.data(),raw.size()}},
        "RGB 10-bit packed into 32","capture");
    original.capture().attributes.setReal("ExposureTime",14.5,"us");
    if(reportMode)
        original.descriptor().rasterCoverage=GraphicsRasterCoverageReport{
            reportMode==1 ? std::optional<std::uint32_t>(0U) : std::nullopt,
            std::vector<GraphicsRasterCoverageRegion>{{0U,0U,2U,height,State::Measured},
                {2U,0U,1U,1U,State::Unavailable},{2U,1U,1U,1U,State::Unknown}}};
    const auto published=builder.publish();
    QVERIFY(published && !published.value().hasImage());
    const auto& originalResource=*published.value().firstSourceComponent();
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path=directory.filePath(QStringLiteral("rgb10p32-original.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(published.value(),path).success);
    const auto generic=GraphicsSceneFileIO::loadGraphicsFrame(path,context);
    QVERIFY(generic.succeeded() && !generic.frame.hasImage());
    QVERIFY(std::equal(raw.begin(),raw.end(),generic.frame.firstSourceComponent()->payload.partBytes[0].begin()));
    const auto* service=configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened=service->load(path,context);
    QVERIFY2(opened.succeeded(),qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(),std::size_t(1));
    const auto& frame=*opened.sources.front().root;
    QCOMPARE(frame.images().size(),std::size_t(1));
    const auto check=[&](const GraphicsFrame& value) {
        QCOMPARE(value.images().size(),std::size_t(1));
        QCOMPARE(value.sourceComponents().size(),std::size_t(1));
        const auto& source=*value.firstSourceComponent();
        const GraphicsImageHandle imageHandleValue=imageHandle(value);
        const GraphicsImageReader reader(imageHandleValue);
        QVERIFY(reader.isValid());
        QVERIFY(source.payload.layout.format==layout.format);
        QCOMPARE(source.payload.layout.parts[0].raster->rowStrideBits.value(),std::uint64_t(stride)*8U);
        QCOMPARE(source.payload.layout.parts[0].byteOrder,part.byteOrder);
        QCOMPARE(source.payload.layout.parts[0].bitOrder,part.bitOrder);
        QCOMPARE(source.payload.layout.parts[0].source.partId.value(),std::uint64_t(13));
        QCOMPARE(source.payload.partBytes[0].size(),raw.size());
        QVERIFY(std::equal(raw.begin(),raw.end(),source.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(source.descriptor.capture,originalResource.descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(imageHandleValue.descriptor().capture,source.descriptor.capture));
        QCOMPARE(imageHandleValue.descriptor().groupId,source.descriptor.groupId);
        QCOMPARE(value.metadata().frameIndex.value(),std::uint64_t(128));
        QCOMPARE(imageHandleValue.descriptor().derivedFromSources.size(),std::size_t(0));
        QCOMPARE(imageHandleValue->channels.front().componentId,source.descriptor.id);
        QCOMPARE(imageFormat(imageHandleValue),GraphicsPixelFormat::RGB10p32);
        QCOMPARE(reader.info.componentBits,10);
        QCOMPARE(imageHandleValue->width,width); QCOMPARE(imageHandleValue->height,height);
        if (reader.data() != nullptr) QCOMPARE(reader.stride,stride);
        QCOMPARE(imageBytes(imageHandleValue).data(),source.payload.partBytes[0].data());
        QVERIFY(imageBytes(imageHandleValue).allocation()==source.payload.partBytes[0].allocation());
        QCOMPARE(source.descriptor.rasterCoverage.has_value(),reportMode!=0);
        const auto coverage=value.imageRasterCoverage(imageHandleValue.descriptor().id);
        QCOMPARE(coverage.has_value(),reportMode!=0);
        if(coverage)
        {
            QCOMPARE(coverage->report->sourcePartIndex,originalResource.descriptor.rasterCoverage->sourcePartIndex);
            QCOMPARE(coverage->resourceId,std::string_view(source.descriptor.id));
        }
        const GraphicsImageHandle displayable=NativeImageConversion::displayableImage(imageHandleValue);
        QVERIFY(displayable);
        QImage buffer;
        const auto raster=NativeImageConversion::convertGraphicsImageToQImage(displayable,buffer,{},1);
        QCOMPARE(raster.size(),QSize(width,height));
        const auto plan=ImageDisplayPlan::resolve(displayable,{});
        for(int y=0;y<height;++y)
            for(int x=0;x<width;++x)
            {
                const auto& rgb=codes[y*width+x];
                const auto& color=display[y*width+x];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader,x,y,C::Red)==rgb[0]);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader,x,y,C::Green)==rgb[1]);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader,x,y,C::Blue)==rgb[2]);
                QVERIFY(!GraphicsCpu::sampleAnalysisPixel(reader,x,y,C::Alpha));
                QCOMPARE(raster.pixelColor(x,y),QColor(color[0],color[1],color[2]));
                const bool hidden=reportMode && x==2;
                const auto full=hidden ? QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y).arg(y==0
                    ? QStringLiteral("Unavailable"):QStringLiteral("Unknown coverage"))
                    : QStringLiteral("X%1 Y%2 | R %3 G %4 B %5").arg(x).arg(y).arg(rgb[0]).arg(rgb[1]).arg(rgb[2]);
                const auto compact=hidden ? (y==0 ? QStringLiteral("Unavailable"):QStringLiteral("Unknown"))
                    : QStringLiteral("R %1\nG %2\nB %3").arg(rgb[0]).arg(rgb[1]).arg(rgb[2]);
                QCOMPARE(ImageHoverSampler::nativeHoverText(reader,plan,QPoint(x,y),{},coverage),full);
                QCOMPARE(ImageHoverSampler::nativePixelValueText(reader,plan,QPoint(x,y),coverage),compact);
            }
    };
    check(frame);
    if(QTest::currentTestFailed()) return;
    checkRelocatedSourceFrame(frame,context,1U,check);
    const auto typedPath=directory.filePath(QStringLiteral("rgb10p32-view.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(frame,typedPath).success);
    const auto restored=service->load(typedPath,context);
    QVERIFY(restored.succeeded() && restored.sources.size()==1U);
    check(*restored.sources.front().root);
}

void GraphicsSceneFileLoaderTests::standardBgr8a32NativeAliasKeepsPadding_data()
{
    QTest::addColumn<bool>("report");
    QTest::newRow("no-report") << false;
    QTest::newRow("part-zero-report") << true;
}

void GraphicsSceneFileLoaderTests::standardBgr8a32NativeAliasKeepsPadding()
{
    using namespace GraphicsStandardRgbAlignedSourceFixture;
    using State = GraphicsRasterSampleCoverage;
    using C = GraphicsCpu::AnalysisPixelChannel;
    QFETCH(bool, report);
    const auto original = bytes(true);
    const auto declared = layout(bgrCode);
    auto context = GraphicsFrameContext::local();
    GraphicsFrameBuilder sourceOnly(context);
    sourceOnly.metadata().frameIndex = 113U;
    auto originalSource = sourceOnly.addSourceComponent("bgr-original",declared,
        {{original.data(),original.size()}},"BGR8a32 native","capture");
    originalSource.capture().attributes.setReal("ExposureTime",11.5,"us");
    if (report)
        originalSource.descriptor().rasterCoverage = GraphicsRasterCoverageReport{
            0U,std::vector<GraphicsRasterCoverageRegion>{{0U,0U,2U,height,State::Measured},
                {2U,0U,1U,1U,State::Unknown},{2U,1U,1U,1U,State::Unavailable}}};
    const auto published = sourceOnly.publish();
    QVERIFY(published && !published.value().hasImage());
    GraphicsFrameBuilder direct(context);
    auto* fixed = direct.reserve(original.size());
    QVERIFY(fixed);
    std::copy(original.begin(),original.end(),fixed);
    auto source = direct.addSourceComponent("bgr-original",declared,{{fixed,original.size()}},
        "BGR8a32 native","capture");
    source.capture() = published.value().firstSourceComponent()->descriptor.capture;
    source.descriptor().rasterCoverage = published.value().firstSourceComponent()->descriptor.rasterCoverage;
    direct.addImage("bgr-view", source);
    const auto aliased = direct.publish();
    QVERIFY(aliased && aliased.value().hasImage());
    QCOMPARE(GraphicsImageReader(imageHandle(aliased.value())).data(),static_cast<const std::uint8_t*>(fixed));
    const auto check = [&](const GraphicsFrame& frame) {
        QCOMPARE(frame.sourceComponents().size(),std::size_t(1));
        QCOMPARE(frame.images().size(),std::size_t(1));
        const auto& raw = *frame.firstSourceComponent();
        const GraphicsImageHandle imageHandleValue = imageHandle(frame);
        const GraphicsImageReader reader(imageHandleValue);
        QVERIFY(reader.isValid());
        QVERIFY(raw.payload.layout.format == declared.format);
        QCOMPARE(raw.payload.partBytes[0].size(),original.size());
        QCOMPARE(raw.payload.layout.parts[0].raster->rowStrideBits.value(),std::uint64_t(stride*8U));
        QVERIFY(std::equal(original.begin(),original.end(),raw.payload.partBytes[0].begin()));
        QCOMPARE(reader.data(),raw.payload.partBytes[0].data());
        QCOMPARE(reader.stride,stride);
        QCOMPARE(imageBytes(imageHandleValue).size(),original.size());
        QCOMPARE(imageHandleValue->channels.front().componentId,raw.descriptor.id);
        QVERIFY(imageHandleValue.descriptor().derivedFromSources.empty());
        QCOMPARE(imageFormat(imageHandleValue),GraphicsPixelFormat::BGR8a32);
        const auto& info = reader.info;
        QVERIFY(info.bgr && !info.alpha && info.componentCount==4 && info.componentBits==8);
        const auto coverage = frame.imageRasterCoverage(imageHandleValue.descriptor().id);
        QCOMPARE(coverage.has_value(),report);
        if (coverage)
        {
            QCOMPARE(coverage->resourceId,std::string_view(raw.descriptor.id));
            QCOMPARE(coverage->report->sourcePartIndex.value(),0U);
        }
        QImage buffer;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(reader,buffer,{},1);
        const auto plan = ImageDisplayPlan::resolve(reader,{});
        QCOMPARE(raster.size(),QSize(width,height));
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto r=colors[y][x][0], g=colors[y][x][1], b=colors[y][x][2];
                QCOMPARE(raster.pixelColor(x,y),QColor(r,g,b,255));
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader,x,y,C::Red)==r);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader,x,y,C::Green)==g);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader,x,y,C::Blue)==b);
                QVERIFY(!GraphicsCpu::sampleAnalysisPixel(reader,x,y,C::Alpha));
                const auto expected = report && x == 2
                    ? QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y)
                        .arg(y == 0 ? QStringLiteral("Unknown coverage") : QStringLiteral("Unavailable"))
                    : QStringLiteral("X%1 Y%2 | RGB %3 %4 %5").arg(x).arg(y).arg(r).arg(g).arg(b);
                QCOMPARE(ImageHoverSampler::nativeHoverText(reader,plan,QPoint(x,y),{},coverage),expected);
            }
        std::size_t spans=0U;
        auto count = [&](const auto& span,std::size_t,std::size_t) {
            if (!span.empty()) ++spans;
        };
        graphics_frame_detail::forEachSpan(frame,count);
        QCOMPARE(spans,std::size_t(1));
    };
    check(aliased.value());
    if (QTest::currentTestFailed()) return;
    checkRelocatedSourceFrame(aliased.value(),context,1U,check);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("original-bgr.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(published.value(),path).success);
    const auto* service = configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened = service->load(path,context);
    QVERIFY2(opened.succeeded(),qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(),std::size_t(1));
    check(*opened.sources.front().root);
    const auto aliasPath = directory.filePath(QStringLiteral("alias-bgr.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(aliased.value(),aliasPath).success);
    const auto restored = service->load(aliasPath,context);
    QVERIFY(restored.succeeded());
    check(*restored.sources.front().root);
}

void GraphicsSceneFileLoaderTests::dartESemiplanarGfdProjectsOriginalColorCodes()
{
    using namespace GraphicsStandardYcbcr420SourceFixture;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    auto context = GraphicsFrameContext::local();
    const auto* service = configuredGraphicsViewerFileService();
    QVERIFY(service);
    const std::array<int,2> strides{6,8};
    const auto original = bytes(strides);
    const auto declared = layout(strides);
    const auto source = sourceFrame(context, original, declared, true);
    QVERIFY(source && !source.value().hasImage());
    const auto path = directory.filePath(QStringLiteral("dart-e-420.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(source.value(), path).success);
    const auto generic = GraphicsSceneFileIO::loadGraphicsFrame(path, context);
    QVERIFY(generic.succeeded() && !generic.frame.hasImage());
    const auto opened = service->load(path, context);
    QVERIFY2(opened.succeeded(), qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(), std::size_t(1));
    const auto& root = *opened.sources.front().root;
    QCOMPARE(root.sourceComponents().size(), std::size_t(1));
    QCOMPARE(root.images().size(), std::size_t(1));
    const auto& raw = *root.firstSourceComponent();
    const GraphicsImageHandle output = imageHandle(root);
    const GraphicsImageReader reader(output);
    QVERIFY(reader.isValid());
    QVERIFY(raw.payload.layout.format == declared.format);
    QCOMPARE(raw.payload.partBytes.size(), original.size());
    for (std::size_t p = 0; p < original.size(); ++p)
    {
        QCOMPARE(raw.payload.layout.parts[p].raster->rowStrideBits.value(), declared.parts[p].raster->rowStrideBits.value());
        QCOMPARE(raw.payload.partBytes[p].size(), original[p].size());
        QVERIFY(std::equal(original[p].begin(), original[p].end(), raw.payload.partBytes[p].begin()));
    }
    QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture, source.value().firstSourceComponent()->descriptor.capture));
    QVERIFY(GraphicsCaptureFixture::same(output.descriptor().capture, raw.descriptor.capture));
    QCOMPARE(root.metadata().frameIndex.value(), std::uint64_t(42));
    QCOMPARE(output.descriptor().derivedFromSources.size(), std::size_t(0));
    for (const auto& channel : output->channels)
        if (channel) QCOMPARE(channel.componentId, raw.descriptor.id);
    QVERIFY(output.descriptor().rasterCoverage.has_value() == false);
    const auto coverage = root.imageRasterCoverage(output.descriptor().id);
    QVERIFY(coverage && std::holds_alternative<GraphicsCompleteRasterCoverage>(coverage->report->coverage));
    QCOMPARE(coverage->resourceId, std::string_view(raw.descriptor.id));
    QCOMPARE(imageFormat(output), GraphicsPixelFormat::YCbCr420_8_YY_CbCr_Semiplanar);
    QCOMPARE(output->width, width);
    QCOMPARE(output->height, height);
    QCOMPARE(imageBytes(output).data(), raw.payload.partBytes[0].data());
    QVERIFY(imageBytes(output).allocation() == raw.payload.partBytes[0].allocation());
    const auto values = imageCodes(output);
    QCOMPARE(values.size(), std::size_t(width * height * 3));
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            const auto base = std::size_t(y * width + x) * 3U;
            const auto cb = chroma[y/2][(x/2)*2], cr = chroma[y/2][(x/2)*2+1];
            QCOMPARE(values[base], static_cast<double>(luma[y][x]));
            QCOMPARE(values[base+1], static_cast<double>(cb));
            QCOMPARE(values[base+2], static_cast<double>(cr));
        }
    const GraphicsImageHandle displayable = NativeImageConversion::displayableImage(output);
    QVERIFY(displayable);
    QImage buffer;
    const auto raster = NativeImageConversion::convertGraphicsImageToQImage(displayable, buffer, {}, 1);
    QCOMPARE(raster.size(), QSize(width,height));
    const auto plan = ImageDisplayPlan::resolve(displayable, {});
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            const auto& rgbValue = rgb[y][x];
            const auto cb = chroma[y/2][(x/2)*2], cr = chroma[y/2][(x/2)*2+1];
            QCOMPARE(raster.pixelColor(x,y), QColor(rgbValue[0],rgbValue[1],rgbValue[2],255));
            QCOMPARE(ImageHoverSampler::nativeHoverText(reader, plan, QPoint(x,y)),
                QStringLiteral("X%1 Y%2 | Y %3 Cb %4 Cr %5").arg(x).arg(y).arg(luma[y][x]).arg(cb).arg(cr));
            QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(x,y)),
                QStringLiteral("Y %1\nCb %2\nCr %3").arg(luma[y][x]).arg(cb).arg(cr));
        }
    // A saved interpreted frame keeps the original two planes and the image reference.
    const auto derivedPath = directory.filePath(QStringLiteral("dart-e-view.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(root, derivedPath).success);
    const auto restored = GraphicsSceneFileIO::loadGraphicsFrame(derivedPath, context);
    QVERIFY2(restored.succeeded(), qPrintable(restored.diagnostic));
    QCOMPARE(restored.frame.sourceComponents().size(), std::size_t(1));
    QCOMPARE(restored.frame.images().size(), std::size_t(1));
    const auto& restoredSource = *restored.frame.firstSourceComponent();
    const GraphicsImageHandle restoredView = imageHandle(restored.frame);
    QVERIFY(restoredSource.payload.layout.format == declared.format);
    QCOMPARE(restoredSource.payload.partBytes.size(), original.size());
    for (std::size_t p = 0; p < original.size(); ++p)
    {
        QCOMPARE(restoredSource.payload.partBytes[p].size(), original[p].size());
        QVERIFY(std::equal(original[p].begin(), original[p].end(), restoredSource.payload.partBytes[p].begin()));
    }
    QCOMPARE(imageFormat(restoredView), GraphicsPixelFormat::YCbCr420_8_YY_CbCr_Semiplanar);
    QCOMPARE(imageCodes(restoredView), values);
    QCOMPARE(restoredView.descriptor().derivedFromSources.size(), std::size_t(0));
    QCOMPARE(restoredView->channels.front().componentId, restoredSource.descriptor.id);
    QCOMPARE(imageBytes(restoredView).data(), restoredSource.payload.partBytes[0].data());
}

void GraphicsSceneFileLoaderTests::standardYcbcrSemiplanarVariantsKeepOriginalCodes_data()
{
    QTest::addColumn<std::uint32_t>("code");
    QTest::addColumn<bool>("subsampledVertically");
    QTest::addColumn<bool>("crFirst");
    QTest::addColumn<bool>("reportedCoverage");
    struct Format { std::uint32_t code; bool vertical, crFirst; const char* name; };
    for(const auto& format : {Format{0x020C0114U,true,true,"420-crcb"},
        Format{0x02100113U,false,false,"422-cbcr"},Format{0x02100115U,false,true,"422-crcb"}})
        for(bool report : {false,true})
            QTest::newRow(qPrintable(QStringLiteral("%1-%2").arg(format.name).arg(report?"padded-report":"dense")))
                << format.code << format.vertical << format.crFirst << report;
}

void GraphicsSceneFileLoaderTests::standardYcbcrSemiplanarVariantsKeepOriginalCodes()
{
    QFETCH(std::uint32_t,code);
    QFETCH(bool,subsampledVertically);
    QFETCH(bool,crFirst);
    QFETCH(bool,reportedCoverage);
    namespace Known=GraphicsStandardYcbcr420SourceFixture;
    using C=GraphicsCpu::AnalysisPixelChannel;
    using State=GraphicsRasterSampleCoverage;
    constexpr int width=Known::width;
    const int height=subsampledVertically?4:3;
    const int chromaHeight=subsampledVertically?2:height;
    const std::array<int,4> ref=subsampledVertically?std::array<int,4>{0,1,2,3}:std::array<int,4>{0,2,1,0};
    const std::array<int,2> strides=reportedCoverage?std::array<int,2>{6,8}:std::array<int,2>{4,4};
    Known::PlaneBytes original;
    for(int y=0;y<height;++y)
    {
        original[0].insert(original[0].end(),Known::luma[ref[y]],Known::luma[ref[y]]+width);
        original[0].insert(original[0].end(),strides[0]-width,std::uint8_t(0xA0+y));
    }
    for(int y=0;y<chromaHeight;++y)
    {
        const auto& pair=Known::chroma[ref[subsampledVertically?2*y:y]/2];
        for(int x=0;x<width;x+=2)
        {
            original[1].push_back(pair[x+(crFirst?1:0)]);
            original[1].push_back(pair[x+(crFirst?0:1)]);
        }
        original[1].insert(original[1].end(),strides[1]-width,std::uint8_t(0xB0+y));
    }
    GraphicsSampleComponentLayout declared;
    declared.format=GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc,code,std::nullopt,{}};
    declared.extent=GraphicsSampleExtent{width,std::uint64_t(height)};
    declared.parts.resize(2U);
    for(std::size_t p=0;p<2;++p)
    {
        auto& part=declared.parts[p];
        part.kind=GraphicsSampleStorageKind::Raster;
        part.extent=GraphicsSampleExtent{std::uint64_t(p==0?width:width/2),std::uint64_t(p==0?height:chromaHeight)};
        part.raster=GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded,std::uint64_t(strides[p])*8U};
        part.bitOrder=GraphicsSampleBitOrder::NotApplicable;
        part.byteOrder=GraphicsSampleByteOrder::NotApplicable;
        part.source.partId=std::uint64_t(p+6U);
    }
    auto context=GraphicsFrameContext::local();
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex=132U;
    const std::array<GraphicsSamplePartSource,2> parts{{
        {original[0].data(),original[0].size()},{original[1].data(),original[1].size()}}};
    auto raw=builder.addSourceComponent("semiplanar-original",declared,parts.data(),parts.size(),
        "Standard YCbCr semiplanar","capture");
    raw.capture().attributes.setReal("ExposureTime",14.0,"us");
    if(reportedCoverage)
        raw.descriptor().rasterCoverage=GraphicsRasterCoverageReport{std::nullopt,
            std::vector<GraphicsRasterCoverageRegion>{{0U,0U,3U,std::uint64_t(height),State::Measured},
                {3U,0U,1U,1U,State::Unavailable},{3U,1U,1U,std::uint64_t(height-1),State::Unknown}}};
    const auto published=builder.publish();
    QVERIFY(published && !published.value().hasImage());
    const auto& originalResource=*published.value().firstSourceComponent();
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path=directory.filePath(QStringLiteral("semiplanar-original.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(published.value(),path).success);
    const auto generic=GraphicsSceneFileIO::loadGraphicsFrame(path,context);
    QVERIFY(generic.succeeded() && !generic.frame.hasImage());
    for(std::size_t p=0;p<2;++p)
        QVERIFY(std::equal(original[p].begin(),original[p].end(),generic.frame.firstSourceComponent()->payload.partBytes[p].begin()));
    const auto* service=configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened=service->load(path,context);
    QVERIFY2(opened.succeeded(),qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(),std::size_t(1));
    const auto& frame=*opened.sources.front().root;
    QCOMPARE(frame.images().size(),std::size_t(1));
    const auto check=[&](const GraphicsFrame& value) {
        QCOMPARE(value.images().size(),std::size_t(1));
        QCOMPARE(value.sourceComponents().size(),std::size_t(1));
        const auto& source=*value.firstSourceComponent();
        const GraphicsImageHandle output=imageHandle(value);
        const GraphicsImageReader reader(output);
        QVERIFY(reader.isValid());
        QVERIFY(source.payload.layout.format==declared.format);
        QCOMPARE(source.payload.partBytes.size(),std::size_t(2));
        for(std::size_t p=0;p<2;++p)
        {
            QVERIFY(source.payload.layout.parts[p].extent && declared.parts[p].extent);
            QCOMPARE(source.payload.layout.parts[p].extent->width,declared.parts[p].extent->width);
            QVERIFY(source.payload.layout.parts[p].extent->height==declared.parts[p].extent->height);
            QCOMPARE(source.payload.layout.parts[p].raster->rowStrideBits.value(),std::uint64_t(strides[p])*8U);
            QCOMPARE(source.payload.layout.parts[p].source.partId.value(),std::uint64_t(p+6U));
            QCOMPARE(source.payload.partBytes[p].size(),original[p].size());
            QVERIFY(std::equal(original[p].begin(),original[p].end(),source.payload.partBytes[p].begin()));
        }
        QVERIFY(GraphicsCaptureFixture::same(source.descriptor.capture,originalResource.descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(output.descriptor().capture,source.descriptor.capture));
        QCOMPARE(value.metadata().frameIndex.value(),std::uint64_t(132));
        QCOMPARE(output.descriptor().derivedFromSources.size(),std::size_t(0));
        for(const auto& channel:output->channels)
            if(channel) QCOMPARE(channel.componentId,source.descriptor.id);
        QCOMPARE(imageFormat(output),static_cast<GraphicsPixelFormat>(code));
        QCOMPARE(output->width,width); QCOMPARE(output->height,height);
        QCOMPARE(imageBytes(output).data(),source.payload.partBytes[0].data());
        QVERIFY(imageBytes(output).allocation()==source.payload.partBytes[0].allocation());
        QCOMPARE(source.descriptor.rasterCoverage.has_value(),reportedCoverage);
        const auto coverage=value.imageRasterCoverage(output.descriptor().id);
        QCOMPARE(coverage.has_value(),reportedCoverage);
        if(coverage)
        {
            QCOMPARE(coverage->report->sourcePartIndex,originalResource.descriptor.rasterCoverage->sourcePartIndex);
            QCOMPARE(coverage->resourceId,std::string_view(source.descriptor.id));
            for(int y=0;y<height;++y)
                for(int x=0;x<width;++x)
                {
                    const auto state=x!=3?State::Measured:(y==0?State::Unavailable:State::Unknown);
                    QCOMPARE(graphicsRasterCoverageAt(source.descriptor.rasterCoverage->coverage,x,y),state);
                    QCOMPARE(graphicsRasterCoverageAt(coverage->report->coverage,x,y),state);
                }
        }
        const GraphicsImageHandle displayable=NativeImageConversion::displayableImage(output);
        QVERIFY(displayable);
        QImage buffer;
        const auto raster=NativeImageConversion::convertGraphicsImageToQImage(displayable,buffer,{},1);
        QCOMPARE(raster.size(),QSize(width,height));
        const auto plan=ImageDisplayPlan::resolve(displayable,{});
        for(int y=0;y<height;++y)
            for(int x=0;x<width;++x)
            {
                const auto luma=Known::luma[ref[y]][x];
                const auto cb=Known::chroma[ref[y]/2][(x/2)*2], cr=Known::chroma[ref[y]/2][(x/2)*2+1];
                const auto& rgb=Known::rgb[ref[y]][x];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader,x,y,C::Luma)==luma);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader,x,y,C::ChromaBlue)==cb);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader,x,y,C::ChromaRed)==cr);
                QCOMPARE(raster.pixelColor(x,y),QColor(rgb[0],rgb[1],rgb[2]));
                const bool hidden=reportedCoverage && x==3;
                QStringList compactParts;
                for(std::size_t c=0;c<3;++c)
                {
                    const auto role=reader.channel(c).role;
                    const auto name=role==GraphicsChannelRole::Luma?QStringLiteral("Y")
                        :role==GraphicsChannelRole::ChromaBlue?QStringLiteral("Cb"):QStringLiteral("Cr");
                    const int value=role==GraphicsChannelRole::Luma?luma
                        :role==GraphicsChannelRole::ChromaBlue?cb:cr;
                    compactParts << (name + QLatin1Char(' ') + QString::number(value));
                }
                const auto full=hidden?QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y)
                    .arg(y==0?QStringLiteral("Unavailable"):QStringLiteral("Unknown coverage"))
                    :QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y).arg(compactParts.join(QLatin1Char(' ')));
                const auto compact=hidden?(y==0?QStringLiteral("Unavailable"):QStringLiteral("Unknown"))
                    :compactParts.join(QLatin1Char('\n'));
                QCOMPARE(ImageHoverSampler::nativeHoverText(reader,plan,QPoint(x,y),{},coverage),full);
                QCOMPARE(ImageHoverSampler::nativePixelValueText(reader,plan,QPoint(x,y),coverage),compact);
            }
    };
    check(frame);
    if(QTest::currentTestFailed()) return;
    checkRelocatedSourceFrame(frame,context,2U,check);
    const auto typedPath=directory.filePath(QStringLiteral("semiplanar-derived.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(frame,typedPath).success);
    const auto restored=service->load(typedPath,context);
    QVERIFY(restored.succeeded() && restored.sources.size()==1U);
    check(*restored.sources.front().root);
}

void GraphicsSceneFileLoaderTests::standardCartesianAbcGfdKeepsCalibratedCoordinates_data()
{
    QTest::addColumn<bool>("planar");
    QTest::addColumn<int>("report");
    QTest::addColumn<int>("calibration");
    QTest::addColumn<bool>("expectRange");
    QTest::newRow("interleaved") << false << 0 << 0 << true;
    QTest::newRow("interleaved-complete-part") << false << 1 << 0 << true;
    QTest::newRow("planar") << true << 0 << 0 << true;
    QTest::newRow("planar-complete") << true << 2 << 0 << true;
    QTest::newRow("other-calibration") << false << 0 << 1 << false;
    QTest::newRow("unreported-scale") << false << 0 << 2 << false;
    QTest::newRow("configured-invalid-marker") << false << 0 << 3 << false;
    QTest::newRow("coverage-unknown") << true << 3 << 0 << false;
    QTest::newRow("single-plane-report") << true << 1 << 0 << false;
}

void GraphicsSceneFileLoaderTests::standardCartesianAbcGfdKeepsCalibratedCoordinates()
{
    QFETCH(bool, planar);
    QFETCH(int, report);
    QFETCH(int, calibration);
    QFETCH(bool, expectRange);
    constexpr std::array<std::array<float,4>,3> values{{
        {-1.25F,-0.5F,-1.F,-0.25F}, {2.F,2.25F,3.F,3.5F}, {0.F,3.25F,4.F,9.5F}}};
    constexpr std::array<std::uint32_t,3> codes{0x012000BDU,0x012000BEU,0x012000BFU};
    constexpr int width = 2, height = 2;
    const auto partCount = planar ? 3U : 1U;
    const auto stride = planar ? 12U : 28U;
    const auto byteOrder = QSysInfo::ByteOrder == QSysInfo::LittleEndian
        ? GraphicsSampleByteOrder::LittleEndian : GraphicsSampleByteOrder::BigEndian;
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc,
        planar ? 0x026000C1U : 0x026000C0U, std::nullopt, {}};
    layout.extent = GraphicsSampleExtent{width,height};
    layout.parts.resize(partCount);
    std::vector<std::vector<std::uint8_t>> original;
    for (std::size_t p = 0; p < partCount; ++p)
    {
        auto& part = layout.parts[p];
        if (planar)
            part.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc,codes[p],std::nullopt,{}};
        part.kind = GraphicsSampleStorageKind::Raster;
        part.extent = layout.extent;
        part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded,stride * 8U};
        part.byteOrder = byteOrder;
        part.bitOrder = GraphicsSampleBitOrder::NotApplicable;
        part.source.partId = 10U + p;
        auto& bytes = original.emplace_back(stride * height, static_cast<std::uint8_t>(0xA1U + p));
        for (std::size_t i = 0; i < 4U; ++i)
            if (planar)
                std::memcpy(bytes.data() + i / width * stride + i % width * sizeof(float),
                            &values[p][i],sizeof(float));
            else
                for (std::size_t a = 0; a < 3U; ++a)
                    std::memcpy(bytes.data() + i / width * stride + (i % width * 3U + a) * sizeof(float),
                                &values[a][i],sizeof(float));
    }
    std::vector<GraphicsSamplePartSource> parts;
    for (const auto& plane : original) parts.push_back({plane.data(),plane.size()});
    auto context = GraphicsFrameContext::local();
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex = 92U;
    auto source = builder.addSourceComponent("original-abc",layout,parts,"Cartesian sensor grid","capture");
    auto& capture = source.capture();
    capture.content = GraphicsContentKind::Range;
    auto& attrs = capture.attributes;
    attrs.setText("Scan3dOutputMode","CalibratedABC_Grid");
    attrs.setText("Scan3dCoordinateSystem","Cartesian");
    attrs.setText("Scan3dDistanceUnit","Millimeter");
    for (const char axis : {'A','B','C'})
    {
        const auto suffix = std::string("[Coordinate") + axis + "]";
        if (calibration != 2 || axis != 'B')
            attrs.setReal("Scan3dCoordinateScale" + suffix,calibration == 1 ? 2.0 : 1.0,
                planar ? "mm" : "");
        attrs.setReal("Scan3dCoordinateOffset" + suffix,0.0,"mm");
        attrs.setBoolean("Scan3dInvalidDataFlag" + suffix,calibration == 3);
        if (calibration == 3)
            attrs.setReal("Scan3dInvalidDataValue" + suffix,-999.0);
    }
    if (report == 1 || report == 2)
        source.descriptor().rasterCoverage = GraphicsRasterCoverageReport{
            report == 1 ? std::optional<std::uint32_t>(0U) : std::nullopt,GraphicsCompleteRasterCoverage{}};
    if (report == 3)
        source.descriptor().rasterCoverage = GraphicsRasterCoverageReport{std::nullopt,
            std::vector<GraphicsRasterCoverageRegion>{{0U,0U,1U,2U,GraphicsRasterSampleCoverage::Measured},
                                                      {1U,0U,1U,2U,GraphicsRasterSampleCoverage::Unknown}}};
    const auto published = builder.publish();
    QVERIFY(published && !published.value().firstRange());
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("cartesian.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(published.value(),path).success);
    const auto generic = GraphicsSceneFileIO::loadGraphicsFrame(path,context);
    QVERIFY(generic.succeeded() && !generic.frame.firstRange());
    const auto* service = configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened = service->load(path,context);
    QVERIFY2(opened.succeeded(),qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(),std::size_t(1));
    const auto check = [&](const GraphicsFrame& frame) {
        QCOMPARE(frame.sourceComponents().size(),std::size_t(1));
        QCOMPARE(frame.ranges().size(),expectRange ? std::size_t(1) : std::size_t(0));
        QVERIFY(frame.images().empty());
        const auto& raw = *frame.firstSourceComponent();
        QVERIFY(raw.payload.layout.format == layout.format);
        QCOMPARE(frame.metadata().frameIndex.value(),std::uint64_t(92));
        QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture,published.value().firstSourceComponent()->descriptor.capture));
        QCOMPARE(raw.payload.partBytes.size(),original.size());
        for (std::size_t p = 0; p < partCount; ++p)
        {
            QVERIFY(raw.payload.layout.parts[p].format == layout.parts[p].format);
            QCOMPARE(raw.payload.layout.parts[p].source.partId,layout.parts[p].source.partId);
            QCOMPARE(raw.payload.layout.parts[p].raster->rowStrideBits,layout.parts[p].raster->rowStrideBits);
            QCOMPARE(raw.payload.partBytes[p].size(),original[p].size());
            QVERIFY(std::equal(raw.payload.partBytes[p].begin(),raw.payload.partBytes[p].end(),original[p].begin()));
        }
        QCOMPARE(raw.descriptor.rasterCoverage.has_value(),report != 0);
        if (report)
        {
            const auto& expected = *published.value().firstSourceComponent()->descriptor.rasterCoverage;
            QVERIFY(raw.descriptor.rasterCoverage->sourcePartIndex == expected.sourcePartIndex);
            QCOMPARE(raw.descriptor.rasterCoverage->coverage.index(),expected.coverage.index());
            for (std::uint64_t y = 0; y < 2U; ++y)
                for (std::uint64_t x = 0; x < 2U; ++x)
                    QCOMPARE(graphicsRasterCoverageAt(raw.descriptor.rasterCoverage->coverage,x,y),
                             graphicsRasterCoverageAt(expected.coverage,x,y));
        }
        if (!expectRange) return;
        const auto& view = *frame.firstRange();
        const auto& range = view.payload;
        const GraphicsRangeHandle rangeHandle(frame, view);
        for (const auto* reference : {&range.x.samples,&range.y.samples,&range.z.samples})
            QVERIFY(reference->componentId == raw.descriptor.id);
        QCOMPARE(range.xyCoordinateMode,RangeFrameXYCoordinateMode::ExplicitXY);
        QCOMPARE(range.lengthUnit,GraphicsLengthUnit::Millimeter);
        QCOMPARE(range.width,width);
        QCOMPARE(range.height,height);
        QVERIFY(!range.z.validity && !range.intensity && !range.confidence);
        QCOMPARE(view.descriptor.derivedFromSources.size(),std::size_t(1));
        QVERIFY(view.descriptor.derivedFromSources[0].sourceComponentId == raw.descriptor.id);
        QVERIFY(!view.descriptor.derivedFromSources[0].partIndex);
        QVERIFY(GraphicsCaptureFixture::same(view.descriptor.capture,raw.descriptor.capture));
        QCOMPARE(view.descriptor.rasterCoverage.has_value(),report != 0);
        if (report)
            QVERIFY(std::holds_alternative<GraphicsCompleteRasterCoverage>(view.descriptor.rasterCoverage->coverage)
                && !view.descriptor.rasterCoverage->sourcePartIndex);
        const auto samples = rangeSamples(frame);
        const GraphicsRangeReader reader(rangeHandle);
        for (std::size_t i = 0; i < 4U; ++i)
        {
            QCOMPARE(samples.xValues[i],values[0][i]);
            QCOMPARE(samples.yValues[i],values[1][i]);
            QCOMPARE(samples.zValues[i],values[2][i]);
            const auto xy = xyOf(reader,i,GraphicsLengthUnit::Millimeter);
            QCOMPARE(xy[0],double(values[0][i]));
            QCOMPARE(xy[1],double(values[1][i]));
            QCOMPARE(reader.value(RangeFrameChannel::Range,int(i % std::size_t(width)),int(i / std::size_t(width)),
                         GraphicsLengthUnit::Millimeter),std::optional(double(values[2][i])));
        }
        QCOMPARE(ImageHoverSampler::rangeHoverText(rangeHandle,RangeFrameChannel::Range,
            GraphicsLengthDisplayUnit::Millimeter,QPoint(0,0)),QStringLiteral("X-1.25 mm Y2 mm | Range 0 mm"));
        auto geometryContext = GraphicsFrameContext::local();
        const auto cloud = RangeFrameGeometryBuilder::buildPointCloud(geometryContext,rangeHandle);
        const auto mesh = RangeFrameGeometryBuilder::buildSurfaceMesh(geometryContext,rangeHandle);
        QVERIFY(cloud && mesh);
        QCOMPARE(cloud.value()->lengthUnit,GraphicsLengthUnit::Millimeter);
        QCOMPARE(mesh.value()->lengthUnit,GraphicsLengthUnit::Millimeter);
        const auto checkPoints = [&](const GraphicsPointReader& points)
        {
            QCOMPARE(points.count(),std::size_t(4));
            for (std::size_t i = 0; i < 4U; ++i)
            {
                const auto position = points.position(i);
                QCOMPARE(position.x,double(values[0][i]));
                QCOMPARE(position.y,double(values[1][i]));
                QCOMPARE(position.z,double(values[2][i]));
            }
        };
        checkPoints(GraphicsPointReader(cloud.value()));
        checkPoints(GraphicsPointReader(mesh.value()));
    };
    const auto& root = *opened.sources.front().root;
    check(root);
    if (QTest::currentTestFailed()) return;
    if (expectRange)
    {
        const auto projected = GraphicsRangeGeometry::deriveCartesianAbcView(
            context,published.value(),"original-abc","derived-abc");
        QVERIFY(projected);
        for (std::size_t p = 0; p < partCount; ++p)
            QCOMPARE(projected.value().firstSourceComponent()->payload.partBytes[p].data(),
                     published.value().firstSourceComponent()->payload.partBytes[p].data());
        QVERIFY(!published.value().firstRange());
        check(projected.value());
        checkRelocatedSourceFrame(projected.value(),context,partCount,check);
    }
    const auto viewPath = directory.filePath(QStringLiteral("cartesian-view.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(root,viewPath).success);
    const auto restored = service->load(viewPath,context);
    QVERIFY2(restored.succeeded(),qPrintable(restored.diagnostic));
    check(*restored.sources.front().root);
}

void GraphicsSceneFileLoaderTests::standardYcbcrGfdDerivesDistinctRgbPresentation_data()
{
    QTest::addColumn<std::uint32_t>("code");
    QTest::addColumn<int>("groupWidth");
    QTest::addColumn<int>("matrixCase");
    QTest::addColumn<bool>("cbFirst");
    QTest::addColumn<bool>("reportedCoverage");
    struct Format { std::uint32_t code; int groupWidth, matrixCase; bool cbFirst; const char* name; };
    constexpr Format formats[]{
        {0x0210003EU,2,1,false,"bt601-422-y-first"},
        {0x02100044U,2,1,true,"bt601-422-cb-first"},
        {0x02100041U,2,2,false,"bt709-422-y-first"},
        {0x02100045U,2,2,true,"bt709-422-cb-first"},
        {0x0218005BU,1,0,false,"generic-444-y-first"},
        {0x0218003AU,1,0,true,"generic-444-cb-first"},
        {0x0218003DU,1,1,true,"bt601-444-cb-first"},
        {0x02180040U,1,2,true,"bt709-444-cb-first"},
        {0x020C003FU,4,1,true,"bt601-411-cb-first"},
        {0x020C0042U,4,2,true,"bt709-411-cb-first"}};
    for (const auto& format : formats)
        for (bool coverage : {false,true})
            QTest::newRow(qPrintable(QStringLiteral("%1-%2").arg(format.name)
                .arg(coverage ? "coverage" : "absent")))
                << format.code << format.groupWidth << format.matrixCase << format.cbFirst << coverage;
}

void GraphicsSceneFileLoaderTests::standardYcbcrGfdDerivesDistinctRgbPresentation()
{
    QFETCH(std::uint32_t, code);
    QFETCH(int, groupWidth);
    QFETCH(int, matrixCase);
    QFETCH(bool, cbFirst);
    QFETCH(bool, reportedCoverage);
    using State = GraphicsRasterSampleCoverage;
    using Role = GraphicsChannelRole;
    constexpr int width = 4, height = 2;
    int stride = 0;
    std::vector<std::uint8_t> original;
    using Rgb = std::array<std::uint8_t,width * height * 3>;
    Rgb expected;
    if (groupWidth == 2)
    {
        stride = 10;
        original = cbFirst ? std::vector<std::uint8_t>{
            128,16,128,235,90,81,180,145,0xA1,0xA2,
            170,100,80,180,200,64,200,192,0xB1,0xB2}
            : std::vector<std::uint8_t>{
            16,128,235,128,81,90,145,180,0xA1,0xA2,
            100,170,180,80,64,200,192,200,0xB1,0xB2};
        expected = matrixCase == 1
            ? Rgb{0,0,0,255,255,255,159,48,0,233,123,74,21,120,183,114,214,255,171,0,201,255,118,255}
            : Rgb{0,0,0,255,255,255,169,56,0,243,131,70,12,114,187,105,208,255,185,2,208,255,151,255};
    }
    else if (groupWidth == 4)
    {
        stride = 8;
        original = {90,16,81,180,145,235,0xA1,0xA2,
                    170,64,100,80,180,192,0xB1,0xB2};
        expected = matrixCase == 1
            ? Rgb{83,0,0,159,48,0,233,123,74,255,228,178,0,78,141,21,120,183,114,214,255,128,227,255}
            : Rgb{93,0,0,169,56,0,243,131,70,255,235,175,0,73,145,12,114,187,105,208,255,119,222,255};
    }
    else
    {
        stride = 14;
        const std::uint8_t black = matrixCase == 0 ? 0U : 16U;
        const std::uint8_t white = matrixCase == 0 ? 255U : 235U;
        original = cbFirst ? std::vector<std::uint8_t>{
            128,black,128, 128,white,128, 90,81,180, 170,81,80, 0xA1,0xA2,
            170,100,80, 90,100,180, 200,64,200, 200,192,200, 0xB1,0xB2}
            : std::vector<std::uint8_t>{
            black,128,128, white,128,128, 81,90,180, 81,170,80, 0xA1,0xA2,
            100,170,80, 100,90,180, 64,200,200, 192,200,200, 0xB1,0xB2};
        if (matrixCase == 0)
            expected = {0,0,0,255,255,255,154,57,14,14,101,155,33,120,174,173,76,33,165,0,192,255,116,255};
        else if (matrixCase == 1)
            expected = {0,0,0,255,255,255,159,48,0,0,98,160,21,120,183,181,70,21,171,0,201,255,118,255};
        else
            expected = {0,0,0,255,255,255,169,56,0,0,92,164,12,114,187,191,78,18,185,2,208,255,151,255};
    }
    const auto originalLuma = [&](const int x, const int y)
    {
        const auto* row = original.data() + y * stride;
        if (groupWidth == 2)
        {
            const int base = 4 * (x / 2);
            return int(cbFirst ? row[base + 1 + (x % 2) * 2] : row[base + (x % 2) * 2]);
        }
        if (groupWidth == 4)
        {
            const int g = 6 * (x / 4), p = x % 4;
            return int(cbFirst ? row[g + (p < 2 ? p + 1 : p + 2)] : row[g + (p < 2 ? p : p + 1)]);
        }
        const int base = 3 * x;
        return int(cbFirst ? row[base + 1] : row[base]);
    };
    const auto originalCb = [&](const int x, const int y)
    {
        const auto* row = original.data() + y * stride;
        if (groupWidth == 2)
            return int(cbFirst ? row[4 * (x / 2)] : row[4 * (x / 2) + 1]);
        if (groupWidth == 4)
            return int(cbFirst ? row[6 * (x / 4)] : row[6 * (x / 4) + 2]);
        return int(row[3 * x + (cbFirst ? 0 : 1)]);
    };
    const auto originalCr = [&](const int x, const int y)
    {
        const auto* row = original.data() + y * stride;
        if (groupWidth == 2)
            return int(cbFirst ? row[4 * (x / 2) + 2] : row[4 * (x / 2) + 3]);
        if (groupWidth == 4)
            return int(cbFirst ? row[6 * (x / 4) + 3] : row[6 * (x / 4) + 5]);
        return int(row[3 * x + 2]);
    };
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc,code,std::nullopt,{}};
    layout.extent = GraphicsSampleExtent{width,height};
    layout.parts.resize(1U);
    auto& part = layout.parts.front();
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded,std::uint64_t(stride)*8U};
    part.byteOrder = GraphicsSampleByteOrder::NotApplicable;
    part.bitOrder = GraphicsSampleBitOrder::NotApplicable;
    auto context = GraphicsFrameContext::local();
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex = 97U;
    auto source = builder.addSourceComponent("original-ycbcr",layout,
        {{original.data(),original.size()}},"YCbCr source color","capture");
    source.capture().content = GraphicsContentKind::Intensity;
    source.capture().attributes.setReal("ExposureTime",14.0,"us");
    if (reportedCoverage)
        source.descriptor().rasterCoverage = GraphicsRasterCoverageReport{std::nullopt,
            std::vector<GraphicsRasterCoverageRegion>{
                {0U,0U,3U,height,State::Measured},{3U,0U,1U,1U,State::Unknown},
                {3U,1U,1U,1U,State::Unavailable}}};
    const auto published = builder.publish();
    QVERIFY(published && !published.value().hasImage());
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("ycbcr-rgb.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(published.value(),path).success);
    const auto generic = GraphicsSceneFileIO::loadGraphicsFrame(path,context);
    QVERIFY(generic.succeeded() && !generic.frame.hasImage());
    const auto* service = configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened = service->load(path,context);
    QVERIFY2(opened.succeeded(),qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(),std::size_t(1));
    const auto check = [&](const GraphicsFrame& frame) {
        QCOMPARE(frame.sourceComponents().size(),std::size_t(1));
        QCOMPARE(frame.images().size(),std::size_t(1));
        QCOMPARE(frame.metadata().frameIndex.value(),std::uint64_t(97));
        const auto& raw = *frame.firstSourceComponent();
        const GraphicsImageHandle output = imageHandle(frame);
        const GraphicsImageReader reader(output);
        QVERIFY(reader.isValid());
        QVERIFY(raw.payload.layout.format == layout.format);
        QCOMPARE(raw.payload.layout.parts[0].raster->rowStrideBits.value(),std::uint64_t(std::uint64_t(stride)*8U));
        QCOMPARE(raw.payload.partBytes[0].size(),original.size());
        QVERIFY(std::equal(raw.payload.partBytes[0].begin(),raw.payload.partBytes[0].end(),original.begin()));
        QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture,published.value().firstSourceComponent()->descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(output.descriptor().capture,raw.descriptor.capture));
        QCOMPARE(output.descriptor().derivedFromSources.size(),std::size_t(0));
        for(const auto& channel:output->channels)
            if(channel) QCOMPARE(channel.componentId,raw.descriptor.id);
        QCOMPARE(imageFormat(output),static_cast<GraphicsPixelFormat>(code));
        QCOMPARE(output->width,width);
        QCOMPARE(output->height,height);
        QCOMPARE(imageBytes(output).data(),raw.payload.partBytes[0].data());
        QVERIFY(imageBytes(output).allocation()==raw.payload.partBytes[0].allocation());
        const auto values = imageCodes(output);
        QCOMPARE(values.size(),std::size_t(width * height * 3));
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto base = std::size_t(y * width + x) * 3U;
                for (std::size_t c = 0; c < 3U; ++c)
                {
                    const auto role = reader.channel(c).role;
                    const double value = role == Role::Luma ? originalLuma(x, y)
                        : role == Role::ChromaBlue ? originalCb(x, y) : originalCr(x, y);
                    QCOMPARE(values[base + c], value);
                }
            }
        QCOMPARE(raw.descriptor.rasterCoverage.has_value(),reportedCoverage);
        auto coverage = frame.imageRasterCoverage(output.descriptor().id);
        QCOMPARE(coverage.has_value(),reportedCoverage);
        if (coverage)
        {
            QCOMPARE(coverage->resourceId,std::string_view(raw.descriptor.id));
            QVERIFY(!coverage->report->sourcePartIndex);
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                {
                    const auto state = x != 3 ? State::Measured : (y == 0 ? State::Unknown : State::Unavailable);
                    QCOMPARE(graphicsRasterCoverageAt(raw.descriptor.rasterCoverage->coverage,x,y),state);
                    QCOMPARE(graphicsRasterCoverageAt(coverage->report->coverage,x,y),state);
                }
        }
        const GraphicsImageHandle displayable = NativeImageConversion::displayableImage(output);
        QVERIFY(displayable);
        QCOMPARE(imageFormat(displayable), GraphicsPixelFormat::RGB8);
        const auto displayValues = imageCodes(displayable);
        QCOMPARE(displayValues.size(), expected.size());
        for (std::size_t i = 0; i < expected.size(); ++i)
            QCOMPARE(displayValues[i], static_cast<double>(expected[i]));
        QImage buffer;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(displayable,buffer,{},1);
        QCOMPARE(raster.size(),QSize(width,height));
        const auto plan = ImageDisplayPlan::resolve(displayable,{});
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto p = std::size_t(y * width + x) * 3U;
                const int r = expected[p], g = expected[p+1U], b = expected[p+2U];
                QCOMPARE(raster.pixelColor(x,y),QColor(r,g,b,255));
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader,x,y,GraphicsCpu::AnalysisPixelChannel::Luma)==originalLuma(x,y));
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader,x,y,GraphicsCpu::AnalysisPixelChannel::ChromaBlue)==originalCb(x,y));
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader,x,y,GraphicsCpu::AnalysisPixelChannel::ChromaRed)==originalCr(x,y));
                const auto state = x != 3 ? State::Measured : (y == 0 ? State::Unknown : State::Unavailable);
                QStringList parts;
                for (std::size_t c = 0; c < 3U; ++c)
                {
                    const auto role = reader.channel(c).role;
                    const auto name = role == Role::Luma ? QStringLiteral("Y")
                        : role == Role::ChromaBlue ? QStringLiteral("Cb") : QStringLiteral("Cr");
                    const int value = role == Role::Luma ? originalLuma(x,y)
                        : role == Role::ChromaBlue ? originalCb(x,y) : originalCr(x,y);
                    parts << (name + QLatin1Char(' ') + QString::number(value));
                }
                const auto readout = !coverage || state == State::Measured
                    ? QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y).arg(parts.join(QLatin1Char(' ')))
                    : QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y)
                        .arg(state == State::Unknown ? QStringLiteral("Unknown coverage") : QStringLiteral("Unavailable"));
                QCOMPARE(ImageHoverSampler::nativeHoverText(reader,plan,QPoint(x,y),{},coverage,output.descriptor().capture.content),
                    readout);
            }
    };
    const auto& root = *opened.sources.front().root;
    check(root);
    if (QTest::currentTestFailed()) return;
    checkRelocatedSourceFrame(root,context,1U,check);
    const auto viewPath = directory.filePath(QStringLiteral("derived-rgb-view.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(root,viewPath).success);
    const auto restored = service->load(viewPath,context);
    QVERIFY(restored.succeeded());
    check(*restored.sources.front().root);
}

void GraphicsSceneFileLoaderTests::standardBgr8a32DerivedViewKeepsThreeOriginalCodes()
{
    using namespace GraphicsStandardRgbAlignedSourceFixture;
    using C = GraphicsCpu::AnalysisPixelChannel;
    const auto raw = bytes(true);
    const auto declared = layout(bgrCode);
    auto context = GraphicsFrameContext::local();
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex = 42U;
    auto original = builder.addSourceComponent("aligned-bgr", declared,
        {{raw.data(), raw.size()}}, "BGR aligned", "capture");
    original.capture().attributes.setReal("ExposureTime", 18.5, "us");
    const auto source = builder.publish();
    QVERIFY(source && !source.value().hasImage());
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto sourcePath = directory.filePath(QStringLiteral("bgr-original.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(source.value(), sourcePath).success);
    const auto* service = configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened = service->load(sourcePath, context);
    QVERIFY2(opened.succeeded(), qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(), std::size_t(1));
    const GraphicsFrame& projected = *opened.sources.front().root;
    const auto check = [&](const GraphicsFrame& frame) {
        QCOMPARE(frame.sourceComponents().size(), std::size_t(1));
        QCOMPARE(frame.images().size(), std::size_t(1));
        const auto& src = *frame.firstSourceComponent();
        const GraphicsImageHandle image = imageHandle(frame);
        const GraphicsImageReader reader(image);
        QVERIFY(reader.isValid());
        QVERIFY(src.payload.layout.format == declared.format);
        QCOMPARE(src.payload.layout.parts[0].raster->rowStrideBits.value(), std::uint64_t(stride * 8));
        QCOMPARE(src.payload.partBytes[0].size(), raw.size());
        QVERIFY(std::equal(raw.begin(), raw.end(), src.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(src.descriptor.capture, source.value().firstSourceComponent()->descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor().capture, src.descriptor.capture));
        QCOMPARE(frame.metadata().frameIndex.value(), std::uint64_t(42));
        QCOMPARE(image.descriptor().derivedFromSources.size(), std::size_t(0));
        QCOMPARE(image->channels.front().componentId, src.descriptor.id);
        QCOMPARE(imageFormat(image), GraphicsPixelFormat::BGR8a32);
        QCOMPARE(reader.info.componentBits, 8);
        QVERIFY(reader.info.bgr && !reader.info.alpha && reader.info.componentCount == 4);
        QCOMPARE(image->width, width);
        QCOMPARE(image->height, height);
        QCOMPARE(reader.stride, stride);
        QCOMPARE(imageBytes(image).data(), src.payload.partBytes[0].data());
        QVERIFY(imageBytes(image).allocation() == src.payload.partBytes[0].allocation());
        const GraphicsImageHandle displayable = NativeImageConversion::displayableImage(image);
        QVERIFY(displayable);
        QImage buffer;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(displayable, buffer, {}, 1);
        QCOMPARE(raster.size(), QSize(width, height));
        const auto plan = ImageDisplayPlan::resolve(displayable, {});
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto r = colors[y][x][0], g = colors[y][x][1], b = colors[y][x][2];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, C::Red) == r);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, C::Green) == g);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(reader, x, y, C::Blue) == b);
                QVERIFY(!GraphicsCpu::sampleAnalysisPixel(reader, x, y, C::Alpha));
                QCOMPARE(raster.pixelColor(x, y), QColor(r, g, b, 255));
                QCOMPARE(ImageHoverSampler::nativeHoverText(reader, plan, QPoint(x, y)),
                    QStringLiteral("X%1 Y%2 | RGB %3 %4 %5").arg(x).arg(y).arg(r).arg(g).arg(b));
                QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(x, y)),
                    QStringLiteral("R %1\nG %2\nB %3").arg(r).arg(g).arg(b));
            }
    };
    check(projected);
    if (QTest::currentTestFailed()) return;
    checkRelocatedSourceFrame(projected, context, 1U, check);

    QByteArray encoded;
    QBuffer output(&encoded);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(projected, output).success);
    output.close();
    QBuffer input(&encoded);
    QVERIFY(input.open(QIODevice::ReadOnly));
    const auto restored = GraphicsSceneFileIO::readGraphicsFrame(input, context);
    QVERIFY2(restored.succeeded(), qPrintable(restored.diagnostic));
    check(restored.frame);
}

void GraphicsSceneFileLoaderTests::standardRgbPlanarDerivedViewKeepsOriginalParts_data()
{
    QTest::addColumn<int>("wordCase");
    QTest::newRow("rgb8") << -1;
    QTest::newRow("rgb10") << 0;
    QTest::newRow("rgb12") << 1;
    QTest::newRow("rgb16") << 2;
}

void GraphicsSceneFileLoaderTests::standardRgbPlanarDerivedViewKeepsOriginalParts()
{
    using namespace GraphicsStandardRgbPlanarSourceFixture;
    QFETCH(int, wordCase);
    const WordCase* spec = wordCase < 0 ? nullptr : &wordCases[wordCase];
    const auto original = spec ? wordBytes(*spec) : bytes();
    const auto declared = spec ? wordLayout(*spec) : layout();
    const auto rowStrides = spec ? wordStrides : strides;
    const auto componentBytes = spec ? 2 : 1;
    const auto format = static_cast<GraphicsPixelFormat>(declared.format->code);
    auto context = GraphicsFrameContext::local();
    const auto source = sourceFrame(context, original, declared);
    QVERIFY(source && !source.value().hasImage());
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto sourcePath = directory.filePath(QStringLiteral("rgb-planar.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(source.value(), sourcePath).success);
    const auto* service = configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened = service->load(sourcePath, context);
    QVERIFY2(opened.succeeded(), qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(), std::size_t(1));
    const GraphicsFrame& projected = *opened.sources.front().root;
    const auto check = [&](const GraphicsFrame& value) {
        QCOMPARE(value.sourceComponents().size(), std::size_t(1));
        QCOMPARE(value.images().size(), std::size_t(1));
        const auto& src = *value.firstSourceComponent();
        const GraphicsImageHandle image = imageHandle(value);
        const GraphicsImageReader reader(image);
        QVERIFY(reader.isValid());
        QCOMPARE(image.descriptor().derivedFromSources.size(), std::size_t(0));
        QCOMPARE(image->channels.front().componentId, src.descriptor.id);
        QCOMPARE(image->channels[1].componentId, src.descriptor.id);
        QCOMPARE(image->channels[2].componentId, src.descriptor.id);
        QVERIFY(src.payload.layout.format == declared.format);
        QVERIFY(GraphicsCaptureFixture::same(src.descriptor.capture, source.value().firstSourceComponent()->descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor().capture, src.descriptor.capture));
        QVERIFY(value.metadata().frameIndex == source.value().metadata().frameIndex);
        for (std::size_t p = 0; p < original.size(); ++p)
        {
            QCOMPARE(src.payload.partBytes[p].size(), original[p].size());
            QVERIFY(std::equal(original[p].begin(), original[p].end(), src.payload.partBytes[p].begin()));
            QVERIFY(src.payload.layout.parts[p].format == declared.parts[p].format);
            QCOMPARE(src.payload.layout.parts[p].raster->rowStrideBits.value(), std::uint64_t(rowStrides[p] * 8));
            QCOMPARE(src.payload.layout.parts[p].byteOrder, declared.parts[p].byteOrder);
        }
        QCOMPARE(imageFormat(image), format);
        QCOMPARE(reader.info.componentBits, spec ? spec->bits : 8);
        QCOMPARE(image->width, width);
        QCOMPARE(image->height, height);
        QCOMPARE(imageBytes(image).data(), src.payload.partBytes[0].data());
        QVERIFY(imageBytes(image).allocation() == src.payload.partBytes[0].allocation());
        const auto values = imageCodes(image);
        QCOMPARE(values.size(), std::size_t(width * height * 3));
        const GraphicsImageHandle displayable = NativeImageConversion::displayableImage(image);
        QVERIFY(displayable);
        QImage buffer;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(displayable, buffer, QSize{}, 1);
        QCOMPARE(raster.size(), QSize(width, height));
        const auto plan = ImageDisplayPlan::resolve(displayable, {});
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto code = [&](std::size_t ch) {
                    return spec ? wordCode(*spec, x, y, ch) : std::uint16_t(colors[y][x][ch]);
                };
                const auto r = code(0), g = code(1), b = code(2);
                const auto base = std::size_t(y * width + x) * 3U;
                QCOMPARE(values[base], static_cast<double>(r));
                QCOMPARE(values[base+1], static_cast<double>(g));
                QCOMPARE(values[base+2], static_cast<double>(b));
                QCOMPARE(raster.pixelColor(x, y), QColor(colors[y][x][0], colors[y][x][1], colors[y][x][2], 255));
                QCOMPARE(ImageHoverSampler::nativeHoverText(reader, plan, QPoint(x, y)),
                    QStringLiteral("X%1 Y%2 | R %3 G %4 B %5").arg(x).arg(y).arg(r).arg(g).arg(b));
                QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(x, y)),
                    QStringLiteral("R %1\nG %2\nB %3").arg(r).arg(g).arg(b));
            }
        std::size_t spans = 0U, readable = 0U;
        auto count = [&](const auto& span, std::size_t, std::size_t) {
            if (!span.empty()) { ++spans; readable += span.sizeBytes(); }
        };
        graphics_frame_detail::forEachSpan(value, count);
        QCOMPARE(spans, std::size_t(3));
        QCOMPARE(readable, std::size_t(spec ? 50 : 30));
    };
    check(projected);
    checkRelocatedSourceFrame(projected, context, 3U, check);

    QByteArray encoded;
    QBuffer output(&encoded);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(projected, output).success);
    output.close();
    QBuffer input(&encoded);
    QVERIFY(input.open(QIODevice::ReadOnly));
    const auto restored = GraphicsSceneFileIO::readGraphicsFrame(input, context);
    QVERIFY2(restored.succeeded(), qPrintable(restored.diagnostic));
    check(restored.frame);
}

void GraphicsSceneFileLoaderTests::standardColorProjectionKeepsApplicableCoverage_data()
{
    using namespace GraphicsStandardColorCoverageSourceFixture;
    QTest::addColumn<int>("caseIndex");
    for (int i = 0; i < int(std::size(cases)); ++i) QTest::newRow(cases[i].name) << i;
}

void GraphicsSceneFileLoaderTests::standardColorProjectionKeepsApplicableCoverage()
{
    using namespace GraphicsStandardColorCoverageSourceFixture;
    using Role = GraphicsChannelRole;
    QFETCH(int, caseIndex);
    const auto& spec = cases[caseIndex];
    auto context = GraphicsFrameContext::local();
    const auto source = sourceFrame(context, spec);
    QVERIFY(source && !source.value().hasImage());
    const auto& original = *source.value().firstSourceComponent();
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto sourcePath = directory.filePath(QStringLiteral("color-original.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(source.value(), sourcePath).success);
    const auto* service = configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto opened = service->load(sourcePath, context);
    QVERIFY2(opened.succeeded(), qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(), std::size_t(1));
    const GraphicsFrame& projected = *opened.sources.front().root;
    const auto check = [&](const GraphicsFrame& frame) {
        const auto& raw = *frame.firstSourceComponent();
        const GraphicsImageHandle image = imageHandle(frame);
        const GraphicsImageReader reader(image);
        QVERIFY(reader.isValid());
        QVERIFY(raw.payload.layout.format == original.payload.layout.format);
        QCOMPARE(raw.payload.partBytes.size(), original.payload.partBytes.size());
        for (std::size_t p = 0; p < raw.payload.partBytes.size(); ++p)
        {
            const auto& bytes = original.payload.partBytes[p];
            QCOMPARE(raw.payload.partBytes[p].size(), bytes.size());
            QVERIFY(std::equal(bytes.begin(), bytes.end(), raw.payload.partBytes[p].begin()));
            QVERIFY(raw.payload.layout.parts[p].format == original.payload.layout.parts[p].format);
        }
        QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture, original.descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor().capture, raw.descriptor.capture));
        QCOMPARE(image.descriptor().derivedFromSources.size(), std::size_t(0));
        for (const auto& channel : image->channels)
            if (channel) QCOMPARE(channel.componentId, raw.descriptor.id);
        QCOMPARE(imageFormat(image), static_cast<GraphicsPixelFormat>(original.payload.layout.format->code));
        QCOMPARE(reader.info.componentBits, spec.format == 1 ? 10 : spec.format == 2 ? 12 : spec.format == 3 ? 16 : 8);
        QCOMPARE(image->width, width);
        QCOMPARE(image->height, height);
        QCOMPARE(imageBytes(image).data(), raw.payload.partBytes[0].data());
        QVERIFY(imageBytes(image).allocation() == raw.payload.partBytes[0].allocation());
        const auto values = imageCodes(image);
        QCOMPARE(values.size(), std::size_t(width * height * 3));
        const auto* const word = wordCase(spec);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto base = std::size_t(y * width + x) * 3U;
                for (std::size_t c = 0; c < 3U; ++c)
                {
                    const auto role = reader.channel(c).role;
                    const int channel = role == Role::Red ? 0 : role == Role::Green ? 1 : 2;
                    const auto expectedValue = word ? wordCode(*word, x, y, channel)
                                                    : std::uint16_t(GraphicsStandardRgbPlanarSourceFixture::colors[y][x][channel]);
                    QCOMPARE(values[base + c], static_cast<double>(expectedValue));
                }
            }
        QCOMPARE(raw.descriptor.rasterCoverage.has_value(), spec.report != Report::Absent);
        if (raw.descriptor.rasterCoverage)
        {
            QVERIFY(raw.descriptor.rasterCoverage->sourcePartIndex == original.descriptor.rasterCoverage->sourcePartIndex);
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                    QCOMPARE(graphicsRasterCoverageAt(raw.descriptor.rasterCoverage->coverage, x, y),
                        graphicsRasterCoverageAt(original.descriptor.rasterCoverage->coverage, x, y));
        }
        const auto coverage = frame.imageRasterCoverage(image.descriptor().id);
        QCOMPARE(coverage.has_value(), projectsCoverage(spec));
        if (coverage)
        {
            QCOMPARE(coverage->report->sourcePartIndex, original.descriptor.rasterCoverage->sourcePartIndex);
            QCOMPARE(coverage->resourceId, std::string_view(raw.descriptor.id));
            QCOMPARE(coverage->report->coverage.index(), raw.descriptor.rasterCoverage->coverage.index());
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                    QCOMPARE(graphicsRasterCoverageAt(coverage->report->coverage, x, y), expectedCoverage(spec, x, y));
        }
    };
    check(projected);
    checkRelocatedSourceFrame(projected, context, original.payload.partBytes.size(), check);
    QByteArray encoded;
    QBuffer output(&encoded);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(projected, output).success);
    output.close();
    QBuffer input(&encoded);
    QVERIFY(input.open(QIODevice::ReadOnly));
    const auto restored = GraphicsSceneFileIO::readGraphicsFrame(input, context);
    QVERIFY2(restored.succeeded(), qPrintable(restored.diagnostic));
    check(restored.frame);
}

void GraphicsSceneFileLoaderTests::viewerFileServiceProjectsOnlySingleRawPlanarSource()
{
    using namespace GraphicsStandardRgbPlanarSourceFixture;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    auto context = GraphicsFrameContext::local();
    const auto* service = configuredGraphicsViewerFileService();
    QVERIFY(service);
    const auto saveAndOpen = [&](const QString& name, const GraphicsFrame& frame) {
        const auto path = directory.filePath(name + QStringLiteral(".gfd"));
        const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(frame, path);
        if (!saved.success)
        {
            GraphicsSceneFileLoadResult failed;
            failed.error = GraphicsSceneFileError::OpenFailed;
            failed.diagnostic = saved.error;
            return failed;
        }
        return service->load(path, context);
    };
    for (int i = -1; i < 3; ++i)
    {
        const WordCase* spec = i < 0 ? nullptr : &wordCases[i];
        const auto original = spec ? wordBytes(*spec) : bytes();
        const auto declared = spec ? wordLayout(*spec) : layout();
        const auto source = sourceFrame(context, original, declared);
        QVERIFY(source && !source.value().hasImage());
        const auto path = directory.filePath(QStringLiteral("original-%1.gfd").arg(i));
        QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(source.value(), path).success);
        QFile input(path);
        QVERIFY(input.open(QIODevice::ReadOnly));
        const auto contents = input.readAll();
        QVERIFY(!contents.isEmpty());
        input.close();
        const auto generic = GraphicsSceneFileIO::loadGraphicsFrame(path, context);
        QVERIFY(generic.succeeded() && !generic.frame.hasImage());
        const auto opened = service->load(path, context);
        QVERIFY2(opened.succeeded(), qPrintable(opened.diagnostic));
        QCOMPARE(opened.sources.size(), std::size_t(1));
        const auto& root = *opened.sources.front().root;
        QCOMPARE(root.sourceComponents().size(), std::size_t(1));
        QCOMPARE(root.images().size(), std::size_t(1));
        const GraphicsImageHandle image = imageHandle(root);
        const GraphicsImageReader reader(image);
        QVERIFY(reader.isValid());
        const auto& raw = *root.firstSourceComponent();
        QCOMPARE(image.descriptor().derivedFromSources.size(), std::size_t(0));
        for (const auto& channel : image->channels)
            if (channel) QCOMPARE(channel.componentId, raw.descriptor.id);
        QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture, source.value().firstSourceComponent()->descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor().capture, raw.descriptor.capture));
        QVERIFY(root.metadata().frameIndex == source.value().metadata().frameIndex);
        QVERIFY(GraphicsFrameAccess::fileOrigin(root).loaded);
        QCOMPARE(imageFormat(image), static_cast<GraphicsPixelFormat>(declared.format->code));
        QCOMPARE(reader.info.componentBits, spec ? spec->bits : 8);
        for (std::size_t p = 0; p < original.size(); ++p)
        {
            QVERIFY(raw.payload.layout.parts[p].format == declared.parts[p].format);
            QCOMPARE(raw.payload.layout.parts[p].raster->rowStrideBits.value(), declared.parts[p].raster->rowStrideBits.value());
            QCOMPARE(raw.payload.partBytes[p].size(), original[p].size());
            QVERIFY(std::equal(original[p].begin(), original[p].end(), raw.payload.partBytes[p].begin()));
        }
        const auto values = imageCodes(image);
        QCOMPARE(values.size(), std::size_t(width * height * 3));
        const auto code = [&](const std::size_t ch) {
            return spec ? wordCode(*spec, 2, 1, ch) : std::uint16_t(colors[1][2][ch]);
        };
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto base = std::size_t(y * width + x) * 3U;
                const auto expectedCode = [&](const std::size_t ch) {
                    return spec ? wordCode(*spec, x, y, ch) : std::uint16_t(colors[y][x][ch]);
                };
                QCOMPARE(values[base], static_cast<double>(expectedCode(0)));
                QCOMPARE(values[base + 1], static_cast<double>(expectedCode(1)));
                QCOMPARE(values[base + 2], static_cast<double>(expectedCode(2)));
            }
        const auto plan = ImageDisplayPlan::resolve(image, {});
        QCOMPARE(ImageHoverSampler::nativeHoverText(reader, plan, QPoint(2,1)),
            QStringLiteral("X2 Y1 | R %1 G %2 B %3").arg(code(0)).arg(code(1)).arg(code(2)));
        const auto originalAfterOpen = GraphicsSceneFileIO::loadGraphicsFrame(path, context);
        QVERIFY(originalAfterOpen.succeeded() && !originalAfterOpen.frame.hasImage());
        QVERIFY(input.open(QIODevice::ReadOnly));
        QCOMPARE(input.readAll(), contents);
        input.close();

        // A frame that already holds an image keeps exactly that image.
        GraphicsFrameAssembler assembler(context);
        assembler.revise(source.value());
        GraphicsImage producerImage;
        producerImage.width = width;
        producerImage.height = height;
        for (std::uint32_t channel = 0U; channel < 3U; ++channel)
            producerImage.channels[channel] = GraphicsChannelRef{raw.descriptor.id, channel};
        assembler.addImage("producer-view", std::move(producerImage));
        const auto already = assembler.publish();
        QVERIFY(already);
        const auto untouched = saveAndOpen(QStringLiteral("already-%1").arg(i), already.value());
        QVERIFY(untouched.succeeded());
        QCOMPARE(untouched.sources.size(), std::size_t(1));
        QCOMPARE(untouched.sources.front().root->images().size(), std::size_t(1));
        QCOMPARE(untouched.sources.front().root->firstImage()->descriptor.id, std::string("producer-view"));
    }

    const auto aligned = GraphicsStandardRgbAlignedSourceFixture::bytes();
    GraphicsFrameBuilder directBuilder(context);
    const auto directSource = directBuilder.addSourceComponent("direct", GraphicsStandardRgbAlignedSourceFixture::layout(),
                                                               {{aligned.data(), aligned.size()}});
    directBuilder.addImage("direct-view", directSource);
    const auto direct = directBuilder.publish();
    QVERIFY(direct);
    const auto openedDirect = saveAndOpen(QStringLiteral("direct"), direct.value());
    QVERIFY(openedDirect.succeeded());
    QCOMPARE(openedDirect.sources.size(), std::size_t(1));
    const auto& directRoot = *openedDirect.sources.front().root;
    QCOMPARE(directRoot.images().size(), std::size_t(1));
    QCOMPARE(directRoot.firstImage()->descriptor.id, std::string("direct-view"));
    QCOMPARE(GraphicsImageReader(imageHandle(directRoot)).data(),
             directRoot.firstSourceComponent()->payload.partBytes[0].data());
    QVERIFY(directRoot.firstImage()->descriptor.derivedFromSources.empty());

    const auto unknown = sourceFrame(context, bytes(), false, false);
    QVERIFY(unknown);
    const auto openedUnknown = saveAndOpen(QStringLiteral("ambiguous"), unknown.value());
    QVERIFY(openedUnknown.succeeded());
    QCOMPARE(openedUnknown.sources.size(), std::size_t(1));
    const auto& unknownRoot = *openedUnknown.sources.front().root;
    QCOMPARE(unknownRoot.images().size(), std::size_t(1));
    const GraphicsImageHandle unknownImage = imageHandle(unknownRoot);
    QCOMPARE(imageFormat(unknownImage), GraphicsPixelFormat::RGB8_Planar);
    QVERIFY(unknownRoot.firstImage()->descriptor.derivedFromSources.empty());
    QCOMPARE(imageBytes(unknownImage).data(), unknownRoot.firstSourceComponent()->payload.partBytes[0].data());
    QCOMPARE(unknownImage->channels.front().componentId, unknownRoot.firstSourceComponent()->descriptor.id);
    const auto first = sourceFrame(context, bytes());
    const auto second = sourceFrame(context, bytes(true), true);
    QVERIFY(first && second);
    GraphicsFrameAssembler multiple(context);
    multiple.revise(first.value());
    multiple.content().addSourceComponent("other-rgb", second.value().firstSourceComponent()->payload);
    const auto multipleFrame = multiple.publish();
    QVERIFY(multipleFrame);
    const auto openedMultiple = saveAndOpen(QStringLiteral("multiple"), multipleFrame.value());
    QVERIFY(openedMultiple.succeeded());
    QCOMPARE(openedMultiple.sources.size(), std::size_t(1));
    QCOMPARE(openedMultiple.sources.front().root->sourceComponents().size(), std::size_t(2));
    QVERIFY(!openedMultiple.sources.front().root->hasImage());
    const auto scenePath = directory.filePath(QStringLiteral("two-sources.gfd"));
    const std::vector<GraphicsSceneFileSource> sources{
        {GraphicsSourceDescriptor{1U, "left", "Left"}, std::make_shared<const GraphicsFrame>(first.value())},
        {GraphicsSourceDescriptor{2U, "right", "Right"}, std::make_shared<const GraphicsFrame>(second.value())}};
    QVERIFY(GraphicsSceneFileIO::saveGraphicsScene(sources, scenePath).success);
    const auto openedScene = service->load(scenePath, context);
    QVERIFY(openedScene.succeeded());
    QCOMPARE(openedScene.sources.size(), std::size_t(2));
    QVERIFY(!openedScene.sources[0].root->hasImage() && !openedScene.sources[1].root->hasImage());
}

void GraphicsSceneFileLoaderTests::gfdKeepsCaptureInformation()
{
    const GraphicsFrame frame = makeCaptureFrame();
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("capture.gfd"));
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(frame, path);
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileIO::loadGraphicsFrame(path, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    using GraphicsCaptureFixture::same;
    QVERIFY(same(loaded.frame.firstImage()->descriptor.capture, frame.firstImage()->descriptor.capture));
    QVERIFY(same(loaded.frame.firstRange()->descriptor.capture, frame.firstRange()->descriptor.capture));
    QVERIFY(same(loaded.frame.firstPointCloud()->descriptor.capture, frame.firstPointCloud()->descriptor.capture));
    QVERIFY(same(loaded.frame.firstSurface()->descriptor.capture, frame.firstSurface()->descriptor.capture));
    QVERIFY(same(loaded.frame.metadata().attributes, frame.metadata().attributes));

    // What was not reported stays different from a reported zero.
    const auto captures = GraphicsCaptureFixture::unreportedAndZero();
    GraphicsFrameAssembler builder;
    for (std::size_t index = 0; index < captures.size(); ++index)
    {
        addGraphicsImage(builder, "image " + std::to_string(index),
                         graphicsImageFromQImage(builder, makeImage()).value(), "Image");
        builder.content().images.back().descriptor.capture = captures[index];
    }
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(std::move(builder).publish().value(), path).success);
    const auto images = GraphicsSceneFileIO::loadGraphicsFrame(path, GraphicsFrameContext::local());
    QVERIFY2(images.succeeded(), qPrintable(images.diagnostic));
    QCOMPARE(images.frame.images().size(), captures.size());
    for (std::size_t index = 0; index < captures.size(); ++index)
        for (std::size_t other = 0; other < captures.size(); ++other)
            QCOMPARE(same(images.frame.images()[index].descriptor.capture, captures[other]), index == other);
}

void GraphicsSceneFileLoaderTests::gfdRefusesDamagedCaptureInformation()
{
    QByteArray encoded;
    QBuffer output(&encoded);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(makeCaptureFrame(), output).success);
    output.close();
    const auto loads = [](QByteArray bytes) {
        QBuffer input(&bytes);
        return input.open(QIODevice::ReadOnly)
            && GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local()).succeeded();
    };
    QVERIFY(loads(encoded));

    // The attribute list begins with its count and the length of its first name.
    const auto countBefore = [&encoded](const std::string& name) {
        return encoded.indexOf(QByteArray(name.data(), qsizetype(name.size()))) - 8 - 4;
    };
    const std::string exposure(GraphicsAttributeName::ExposureTime);
    for (const std::string& name : {std::string("Station"), exposure})
    {
        const qsizetype at = countBefore(name);
        QVERIFY(at > 0);
        QCOMPARE(qFromLittleEndian<quint32>(encoded.constData() + at), quint32(name == exposure ? 4 : 1));
        for (const quint32 count : {quint32(GraphicsAttributeList::kMaximumCount + 1U), quint32(0xFFFFFFFFU)})
        {
            QByteArray damaged = encoded;
            qToLittleEndian<quint32>(count, damaged.data() + at);
            QVERIFY(!loads(damaged));
        }
    }
    // A repeated name and a rotation that is not a unit quaternion fail when the frame is published.
    QByteArray repeated = encoded;
    const qsizetype encoder = repeated.indexOf("EncoderValue");
    QVERIFY(encoder > 0);
    repeated.replace(encoder, 12, "ExposureTime");
    QVERIFY(!loads(repeated));
    QByteArray rotation = encoded;
    const double half = 0.5;
    const qsizetype first = rotation.indexOf(QByteArray(reinterpret_cast<const char*>(&half), sizeof(half)));
    QVERIFY(first > 0);
    qToLittleEndian<double>(5.0, rotation.data() + first);
    QVERIFY(!loads(rotation));
    // Every shorter file is refused.
    for (qsizetype size = 0; size < encoded.size(); size += 7) QVERIFY(!loads(encoded.left(size)));
}

void GraphicsSceneFileLoaderTests::projectedRangeKeepsItsCapture()
{
    using GeometryRangeBuilder::Plane;
    const GraphicsFrame source = makeCaptureFrame();
    const GraphicsCaptureInfo& original = source.firstSurface()->descriptor.capture;
    for (const Plane plane : {Plane::XY, Plane::XZ})
    {
        GraphicsFrame projected = source;
        GeometryRangeBuilder::ProjectionOptions options;
        options.plane = plane;
        options.spacing = 0.5;
        const auto id = GeometryRangeBuilder::projectIntoFrame(
            GraphicsFrameContext::local(), projected, "surface", options);
        QVERIFY(id.hasValue());
        QCOMPARE(projected.ranges().size(), std::size_t(2));
        QCOMPARE(projected.ranges().back().descriptor.id, id.value());
        const GraphicsCaptureInfo& capture = projected.ranges().back().descriptor.capture;
        QCOMPARE(capture.time.ticks, original.time.ticks);
        QCOMPARE(capture.camera.serialNumber, original.camera.serialNumber);
        QVERIFY(GraphicsCaptureFixture::same(capture.attributes, original.attributes));
        QVERIFY(capture.content == GraphicsContentKind::Range);
        // The samples no longer lie on camera pixels, and only XY keeps the axes that the pose describes.
        QVERIFY(!capture.camera.calibration && !capture.region);
        const auto& origins = projected.ranges().back().descriptor.derivedFromSources;
        QCOMPARE(origins.size(), std::size_t(1));
        QCOMPARE(origins.front().sourceComponentId, projected.firstSurface()->payload.z.samples.componentId);
        QCOMPARE(capture.pose.has_value(), plane == Plane::XY);
        QCOMPARE(capture.poseReferenceId.empty(), plane != Plane::XY);
        QVERIFY(GraphicsCaptureFixture::same(projected.firstSurface()->descriptor.capture, original));
    }
}

void GraphicsSceneFileLoaderTests::gfdMultiSourceRoundTripPreservesRootsDescriptorsAliasingAndMetadata()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    const auto makeRoot = [](const int pixel, const char* frameId, const std::uint64_t frameIndex, const char* sourceName) {
        GraphicsFrameAssembler builder;
        QImage image(2, 2, QImage::Format_RGB888);
        image.fill(QColor(pixel, 0, 0));
        addGraphicsImage(builder, "image", graphicsImageFromQImage(builder, image).value(), "Image");
        const std::array<float, 4> samples{1.F, 2.F, 3.F, float(pixel)};
        const GraphicsSpan<float> shared = builder.copy<float>(samples.data(), samples.size()).value();
        RangeFrame range;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.width = 2;
        range.height = 2;
        addPlacedRange(builder, "grid", range, shared, shared, {}, "Grid", "group");
        CloudSamples cloud;
        cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
        cloud.xyz = {0.F, 0.F, 1.F, 1.F, 0.F, 2.F};
        cloud.addTo(builder, "cloud", "Cloud", "group");
        builder.content().pointClouds.back().descriptor.sourceGridResourceId = "grid";
        builder.content().metadata.frameId = frameId;
        builder.content().metadata.frameIndex = frameIndex;
        builder.content().metadata.sourceName = sourceName;
        auto published = std::move(builder).publish();
        if (!published) return std::shared_ptr<const GraphicsFrame>{};
        return std::make_shared<const GraphicsFrame>(std::move(published).value());
    };

    std::vector<GraphicsSceneFileSource> sources;
    sources.push_back({GraphicsSourceDescriptor{3U, "left", "Left"}, makeRoot(40, "frame-left", 11U, "LeftSource")});
    sources.push_back({GraphicsSourceDescriptor{8U, "right", "Right"}, makeRoot(200, "frame-right", 22U, "RightSource")});
    QVERIFY(sources[0].root);
    QVERIFY(sources[1].root);
    const auto& sharedRange = sources[0].root->ranges().front().payload;
    QCOMPARE(samplesOf(*sources[0].root, sharedRange.z.samples).data(),
             samplesOf(*sources[0].root, sharedRange.intensity.samples).data());

    const QString path = directory.filePath(QStringLiteral("scene.gfd"));
    const auto saved = GraphicsSceneFileIO::saveGraphicsScene(sources, path);
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileIO::loadGraphicsScene(path, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.sources.size(), std::size_t(2));
    for (std::size_t index = 0; index < sources.size(); ++index)
    {
        const GraphicsSceneFileSource& original = sources[index];
        const GraphicsSceneFileSource& restored = loaded.sources[index];
        QCOMPARE(restored.descriptor.id, original.descriptor.id);
        QCOMPARE(restored.descriptor.displayName, original.descriptor.displayName);
        QCOMPARE(restored.descriptor.index, original.descriptor.index);
        QVERIFY(restored.root != nullptr);
        QCOMPARE(restored.root->metadata().frameId, original.root->metadata().frameId);
        QCOMPARE(restored.root->metadata().frameIndex, original.root->metadata().frameIndex);
        QCOMPARE(restored.root->metadata().sourceName, original.root->metadata().sourceName);
        QVERIFY(GraphicsFrameAccess::fileOrigin(*restored.root).loaded);
        QCOMPARE(restored.root->images().front().descriptor.id, std::string("image"));
        QCOMPARE(restored.root->ranges().front().descriptor.id, std::string("grid"));
        QCOMPARE(restored.root->pointClouds().front().descriptor.id, std::string("cloud"));
        QCOMPARE(restored.root->pointClouds().front().descriptor.sourceGridResourceId, std::string("grid"));
        QVERIFY(rangeSamples(*restored.root).zValues == rangeSamples(*original.root).zValues);
        QVERIFY(rangeSamples(*restored.root).intensityValues == rangeSamples(*original.root).intensityValues);
        QVERIFY(cloudSamples(*restored.root).xyz == cloudSamples(*original.root).xyz);
    }

    QFile encodedFile(path);
    QVERIFY(encodedFile.open(QIODevice::ReadOnly));
    auto owner = std::make_shared<QByteArray>(encodedFile.readAll());
    encodedFile.close();
    QBuffer input(owner.get());
    QVERIFY(input.open(QIODevice::ReadOnly));
    const auto aliased = GraphicsSceneFileIO::readGraphicsScene(input, GraphicsFrameContext::local(), owner);
    QVERIFY2(aliased.succeeded(), qPrintable(aliased.diagnostic));
    QCOMPARE(aliased.sources.size(), std::size_t(2));
    const auto* const begin = reinterpret_cast<const std::uint8_t*>(owner->constData());
    const auto* const end = begin + owner->size();
    for (const GraphicsSceneFileSource& source : aliased.sources)
    {
        const auto& range = source.root->ranges().front().payload;
        const auto* const z = samplesOf(*source.root, range.z.samples).data();
        const auto* const intensity = samplesOf(*source.root, range.intensity.samples).data();
        QVERIFY(z >= begin && z < end);
        QVERIFY(intensity >= begin && intensity < end);
        QCOMPARE(source.root->pointClouds().front().descriptor.sourceGridResourceId, std::string("grid"));
    }
}

void GraphicsSceneFileLoaderTests::rejectsPg3dExtension()
{
    QVERIFY(!GraphicsSceneFileLoader::supportsFile(QStringLiteral("legacy.pg3d")));
}

// Float32 steps are 7.6 nm at 100 mm, so only double coordinates keep these grids.
void GraphicsSceneFileLoaderTests::rangeExportsKeepNanometresFarFromTheOrigin()
{
    RangeSamples range;
    range.width = 3;
    range.height = 2;
    range.lengthUnit = GraphicsLengthUnit::Millimeter;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.xScale = range.yScale = range.z.scale = 1.e-6;
    range.xOffset = 100.0;
    range.yOffset = -200.0;
    range.z.offset = 50.0;
    range.zValues = {0.0F, 1.0F, 2.0F, 3.0F, 4.0F, 5.0F};
    // The gap checks that each point keeps its own sample.
    range.validMask = {1U, 1U, 1U, 0U, 1U, 1U};
    const std::array<int, 5> samples{0, 1, 2, 4, 5};
    const auto checkPoint = [&](const std::size_t point, const std::array<double, 3>& actual) {
        const int sample = samples[point];
        const std::array<double, 3> expected{100.0 + 1.e-6 * (sample % 3), -200.0 + 1.e-6 * (sample / 3), 50.0 + 1.e-6 * sample};
        for (std::size_t axis = 0; axis < 3U; ++axis)
            QVERIFY2(std::abs(actual[axis] - expected[axis]) < 1.e-12,
                     qPrintable(QStringLiteral("point %1 axis %2 off by %3 mm").arg(point).arg(axis).arg(actual[axis] - expected[axis])));
    };
    GraphicsFrameAssembler builder;
    range.addTo(builder, "range", "Range");
    const GraphicsFrame frame = std::move(builder).publish().value();
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    for (const auto mode : {GraphicsDisplayMode::PointCloud3D, GraphicsDisplayMode::Surface3D})
    {
        const auto ply = GraphicsSceneFileIO::savePly(frame, directory.filePath(QStringLiteral("far.ply")), mode);
        QVERIFY2(ply.success, qPrintable(ply.error));
        QFile file(ply.filePath);
        QVERIFY(file.open(QIODevice::ReadOnly | QIODevice::Text));
        const QList<QByteArray> lines = file.readAll().split('\n');
        QVERIFY(lines.contains("property double x"));
        const bool surface = mode == GraphicsDisplayMode::Surface3D;
        QCOMPARE(lines.contains("property double Height"), surface);
        const auto first = lines.indexOf("end_header") + 1;
        QVERIFY(first > 0 && lines.size() >= first + 5);
        for (std::size_t point = 0; point < samples.size(); ++point)
        {
            const auto words = lines[first + static_cast<qsizetype>(point)].split(' ');
            QCOMPARE(words.size(), surface ? 4 : 3);
            checkPoint(point, {words[0].toDouble(), words[1].toDouble(), words[2].toDouble()});
            if (surface)
                QCOMPARE(words[3].toFloat(), static_cast<float>(50.0 + 1.e-6 * samples[point]));
        }
        const auto vtp = GraphicsSceneFileIO::saveVtp(frame, directory.filePath(QStringLiteral("far.vtp")), mode);
        QVERIFY2(vtp.success, qPrintable(vtp.error));
        auto reader = vtkSmartPointer<vtkXMLPolyDataReader>::New();
        reader->SetFileName(QFile::encodeName(vtp.filePath).constData());
        reader->Update();
        QCOMPARE(reader->GetOutput()->GetNumberOfPoints(), vtkIdType(samples.size()));
        for (std::size_t point = 0; point < samples.size(); ++point)
        {
            std::array<double, 3> position{};
            reader->GetOutput()->GetPoint(static_cast<vtkIdType>(point), position.data());
            checkPoint(point, position);
        }
    }

    const auto vts = GraphicsSceneFileIO::saveVts(frame, directory.filePath(QStringLiteral("far.vts")));
    QVERIFY2(vts.success, qPrintable(vts.error));
    auto grid = vtkSmartPointer<vtkXMLStructuredGridReader>::New();
    grid->SetFileName(QFile::encodeName(vts.filePath).constData());
    grid->Update();
    for (std::size_t point = 0; point < samples.size(); ++point)
    {
        std::array<double, 3> position{};
        grid->GetOutput()->GetPoint(samples[point], position.data());
        checkPoint(point, position);
    }
    vtkDataArray* const zArray = grid->GetOutput()->GetPointData()->GetArray("Z");
    QVERIFY(zArray != nullptr && zArray->IsA("vtkDoubleArray"));
    QCOMPARE(zArray->GetNumberOfTuples(), vtkIdType(6));
    for (std::size_t sample = 0; sample < 6U; ++sample)
    {
        QVERIFY(std::abs(zArray->GetTuple1(static_cast<vtkIdType>(sample))
                         - (50.0 + 1.e-6 * static_cast<double>(sample))) < 1.e-12);
    }

    // The origin 100.000001 mm is not a Float32 value either.
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.xOffset = 100.000001;
    range.validMask = {};
    GraphicsFrameAssembler shifted;
    range.addTo(shifted, "range", "Range");
    const auto vti = GraphicsSceneFileIO::saveVti(std::move(shifted).publish().value(), directory.filePath(QStringLiteral("far.vti")));
    QVERIFY2(vti.success, qPrintable(vti.error));
    auto image = vtkSmartPointer<vtkXMLImageDataReader>::New();
    image->SetFileName(QFile::encodeName(vti.filePath).constData());
    image->Update();
    QVERIFY(std::abs(image->GetOutput()->GetOrigin()[0] - 100.000001) < 1.e-12);
}

void GraphicsSceneFileLoaderTests::meshSavedAsPointsKeepsItsUnit()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    for (const auto unit : {GraphicsLengthUnit::Micrometer, GraphicsLengthUnit::Nanometer, GraphicsLengthUnit::Unspecified})
    {
        SurfaceSamples mesh = makeSurface();
        mesh.lengthUnit = unit;
        mesh.rgb = {1, 2, 3, 4, 5, 6, 7, 8, 9};
        mesh.scalarFields.push_back({"Height", {11.25F, 22.5F, 33.75F}, {}});
        mesh.scalarFields.push_back({"Confidence", {0.125F, 0.5F, 1.0F}, {}});
        GraphicsFrameAssembler builder;
        mesh.addTo(builder, "surface", "Surface");
        const auto frame = std::move(builder).publish().value();
        // Saving the same directly supplied mesh as points removes triangle
        // topology, but must not remove a measured per-vertex value.
        for (const auto& saved : {
                 GraphicsSceneFileIO::savePly(frame, directory.filePath(QStringLiteral("mesh.ply")),
                                              GraphicsDisplayMode::PointCloud3D),
                 GraphicsSceneFileIO::saveVtp(frame, directory.filePath(QStringLiteral("mesh.vtp")),
                                              GraphicsDisplayMode::PointCloud3D)})
        {
            QVERIFY2(saved.success, qPrintable(saved.error));
            const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
            QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
            QCOMPARE(loaded.kind, GraphicsSceneFileKind::PointCloud);
            QVERIFY(loaded.frame.hasPointCloud());
            const auto cloud = cloudSamples(loaded.frame);
            QCOMPARE(cloud.lengthUnit, unit);
            QVERIFY(cloud.xyz == mesh.xyz);
            QVERIFY(cloud.rgb == mesh.rgb);
            const auto findField = [&](const char* name) {
                return std::find_if(cloud.scalarFields.cbegin(), cloud.scalarFields.cend(),
                                    [name](const auto& field) { return field.name == name; });
            };
            const auto confidence = findField("Confidence");
            QVERIFY(confidence != cloud.scalarFields.cend());
            QVERIFY(confidence->values == mesh.scalarFields[1].values);
            const auto height = findField("Height");
            QVERIFY2(height != cloud.scalarFields.cend(), qPrintable(saved.filePath));
            QVERIFY(height->values == mesh.scalarFields[0].values);
            QCOMPARE(cloud.scalarFields.size(), std::size_t{2});
        }

        // A representable direct surface retains the same two measurements
        // and its original triangle topology.
        const auto savedSurface = GraphicsSceneFileIO::saveVtp(frame, directory.filePath("surface.vtp"),
                                                               GraphicsDisplayMode::Surface3D);
        QVERIFY2(savedSurface.success, qPrintable(savedSurface.error));
        const auto loadedSurface = GraphicsSceneFileLoader::load(savedSurface.filePath, GraphicsFrameContext::local());
        QVERIFY2(loadedSurface.succeeded(), qPrintable(loadedSurface.diagnostic));
        QCOMPARE(loadedSurface.kind, GraphicsSceneFileKind::SurfaceMesh);
        QVERIFY(loadedSurface.frame.hasSurfaceMesh());
        const auto surface = surfaceSamples(loadedSurface.frame);
        QCOMPARE(surface.lengthUnit, unit);
        QVERIFY(surface.xyz == mesh.xyz);
        QVERIFY(surface.rgb == mesh.rgb);
        QVERIFY(surface.triangles == mesh.triangles);
        QCOMPARE(surface.scalarFields.size(), std::size_t{2});
        QCOMPARE(surface.scalarFields[0].name, std::string("Height"));
        QVERIFY(surface.scalarFields[0].values == mesh.scalarFields[0].values);
        QCOMPARE(surface.scalarFields[1].name, std::string("Confidence"));
        QVERIFY(surface.scalarFields[1].values == mesh.scalarFields[1].values);
    }
}

void GraphicsSceneFileLoaderTests::meshPointExportKeepsSeparateHeightMeasurements()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    // Two surface fields with the same name cannot be published, so no export can lose one of them.
    SurfaceSamples mesh = makeSurface();
    mesh.scalarFields.push_back({"Height", {11.25F, 22.5F, 33.75F}, {}});
    mesh.scalarFields.push_back({"Height", {100.0F, 200.0F, 300.0F}, {}});
    GraphicsFrameAssembler builder;
    mesh.addTo(builder, "surface", "Surface");
    const auto frame = std::move(builder).publish();
    QVERIFY(!frame);
    QVERIFY(frame.reason().find("surface") != std::string::npos);
    QVERIFY(frame.reason().find("two scalar fields have the same name") != std::string::npos);
}

void GraphicsSceneFileLoaderTests::exportsSupportedDerivedFormats()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    auto calibratedRange = makeRange();
    calibratedRange.lengthUnit = GraphicsLengthUnit::Micrometer;
    calibratedRange.xScale = 25.0;
    calibratedRange.yScale = 50.0;
    calibratedRange.xOffset = 2000.0;
    calibratedRange.yOffset = -3000.0;
    calibratedRange.z.scale = 0.5;
    calibratedRange.z.offset = 10.0;
    GraphicsFrameAssembler rangeBuilder;
    calibratedRange.addTo(rangeBuilder, "range", "Range");
    const GraphicsFrame rangeFrame = std::move(rangeBuilder).publish().value();
    const auto vti = GraphicsSceneFileIO::saveVti(
        rangeFrame, directory.filePath(QStringLiteral("range.vti")));
    QVERIFY2(vti.success, qPrintable(vti.error));
    const auto loadedVti = GraphicsSceneFileLoader::load(vti.filePath, GraphicsFrameContext::local());
    QVERIFY(loadedVti.succeeded());
    QCOMPARE(loadedVti.kind, GraphicsSceneFileKind::DepthRaster);
    QVERIFY(loadedVti.frame.hasRangeFrame());
    const auto restoredRange = rangeSamples(loadedVti.frame);
    QCOMPARE(restoredRange.lengthUnit, calibratedRange.lengthUnit);
    QCOMPARE(restoredRange.xScale, calibratedRange.xScale);
    QCOMPARE(restoredRange.yScale, calibratedRange.yScale);
    QCOMPARE(restoredRange.xOffset, calibratedRange.xOffset);
    QCOMPARE(restoredRange.yOffset, calibratedRange.yOffset);
    QCOMPARE(restoredRange.z.scale, calibratedRange.z.scale);
    QCOMPARE(restoredRange.z.offset, calibratedRange.z.offset);
    QVERIFY(restoredRange.zValues == calibratedRange.zValues);

    const auto vts = GraphicsSceneFileIO::saveVts(
        rangeFrame, directory.filePath(QStringLiteral("range.vts")));
    QVERIFY2(vts.success, qPrintable(vts.error));
    const auto loadedVts = GraphicsSceneFileLoader::load(vts.filePath, GraphicsFrameContext::local());
    QVERIFY(loadedVts.succeeded());
    QVERIFY(loadedVts.frame.hasRangeFrame());

    GraphicsFrameAssembler pointBuilder;
    makePointCloud().addTo(pointBuilder, "point-cloud", "Point Cloud");
    const GraphicsFrame pointFrame = std::move(pointBuilder).publish().value();
    const auto vtpPoint = GraphicsSceneFileIO::saveVtp(
        pointFrame, directory.filePath(QStringLiteral("points.vtp")),
        GraphicsDisplayMode::PointCloud3D);
    QVERIFY2(vtpPoint.success, qPrintable(vtpPoint.error));
    const auto loadedPoint = GraphicsSceneFileLoader::load(vtpPoint.filePath, GraphicsFrameContext::local());
    QVERIFY(loadedPoint.succeeded());
    QCOMPARE(loadedPoint.kind, GraphicsSceneFileKind::PointCloud);
    QVERIFY(loadedPoint.frame.hasPointCloud());
    QVERIFY(cloudSamples(loadedPoint.frame).xyz == cloudSamples(pointFrame).xyz);

    const auto plyPoint = GraphicsSceneFileIO::savePly(
        pointFrame, directory.filePath(QStringLiteral("points.ply")),
        GraphicsDisplayMode::PointCloud3D);
    QVERIFY2(plyPoint.success, qPrintable(plyPoint.error));
    const auto loadedPlyPoint = GraphicsSceneFileLoader::load(plyPoint.filePath, GraphicsFrameContext::local());
    QVERIFY(loadedPlyPoint.succeeded());
    QCOMPARE(loadedPlyPoint.kind, GraphicsSceneFileKind::PointCloud);
    QVERIFY(loadedPlyPoint.frame.hasPointCloud());
    QVERIFY(cloudSamples(loadedPlyPoint.frame).xyz == cloudSamples(pointFrame).xyz);

    GraphicsFrameAssembler surfaceBuilder;
    makeSurface().addTo(surfaceBuilder, "surface", "Surface");
    const GraphicsFrame surfaceFrame = std::move(surfaceBuilder).publish().value();
    const auto vtpSurface = GraphicsSceneFileIO::saveVtp(
        surfaceFrame, directory.filePath(QStringLiteral("surface.vtp")),
        GraphicsDisplayMode::Surface3D);
    QVERIFY2(vtpSurface.success, qPrintable(vtpSurface.error));
    const auto loadedSurface = GraphicsSceneFileLoader::load(vtpSurface.filePath, GraphicsFrameContext::local());
    QVERIFY(loadedSurface.succeeded());
    QCOMPARE(loadedSurface.kind, GraphicsSceneFileKind::SurfaceMesh);
    QVERIFY(loadedSurface.frame.hasSurfaceMesh());
    QVERIFY(surfaceSamples(loadedSurface.frame).xyz == surfaceSamples(surfaceFrame).xyz);
    QVERIFY(surfaceSamples(loadedSurface.frame).triangles == surfaceSamples(surfaceFrame).triangles);

    const auto plySurface = GraphicsSceneFileIO::savePly(
        surfaceFrame, directory.filePath(QStringLiteral("surface.ply")),
        GraphicsDisplayMode::Surface3D);
    QVERIFY2(plySurface.success, qPrintable(plySurface.error));
    const auto loadedPlySurface = GraphicsSceneFileLoader::load(plySurface.filePath, GraphicsFrameContext::local());
    QVERIFY(loadedPlySurface.succeeded());
    QCOMPARE(loadedPlySurface.kind, GraphicsSceneFileKind::SurfaceMesh);
    QVERIFY(loadedPlySurface.frame.hasSurfaceMesh());
    QVERIFY(surfaceSamples(loadedPlySurface.frame).xyz == surfaceSamples(surfaceFrame).xyz);
    QVERIFY(surfaceSamples(loadedPlySurface.frame).triangles == surfaceSamples(surfaceFrame).triangles);

    const auto noGeometry = GraphicsSceneFileIO::saveVtp(
        GraphicsFrame{}, directory.filePath(QStringLiteral("empty.vtp")));
    QVERIFY(!noGeometry.success);
}

// W1.6: PLY and VTP select the same display-mode geometry. Before this, PLY
// always preferred a surface even when PointCloud3D showed the point cloud.
void GraphicsSceneFileLoaderTests::typedPointColorsRoundTrip()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const std::array<float, 9> xyz{1.f, 2.f, 3.f, 4.f, 5.f, 6.f, 7.f, 9.f, 9.f};
    const auto verify = [&](const auto& rgb, const char* property, const GraphicsSampleType type) {
        using T = typename std::decay_t<decltype(rgb)>::value_type;
        for (const bool surface : {false, true})
        {
            GraphicsFrameBuilder builder;
            const std::array<std::uint32_t, 3> triangles{0, 1, 2};
            if (surface)
            {
                const auto mesh = builder.addSurface("surface", 3U, 1U);
                mesh.addXyz(xyz.data());
                mesh.addColor(rgb.data());
                mesh.addTriangles(triangles.data());
            }
            else
            {
                const auto cloud = builder.addPointCloud("cloud", 3U);
                cloud.addXyz(xyz.data());
                cloud.addColor(rgb.data());
            }
            const auto mode = surface ? GraphicsDisplayMode::Surface3D : GraphicsDisplayMode::PointCloud3D;
            const auto published = builder.publish();
            QVERIFY(published);
            const auto ply = GraphicsSceneFileIO::savePly(published.value(), directory.filePath("typed.ply"),
                                                         mode);
            QVERIFY2(ply.success, qPrintable(ply.error));
            QFile file(ply.filePath);
            // The ASCII writer uses text mode, so Windows writes CRLF.
            // Read in text mode and compare complete header property lines.
            QVERIFY(file.open(QIODevice::ReadOnly | QIODevice::Text));
            const QByteArray contents = file.readAll();
            file.close();
            const auto headerEnd = contents.indexOf("end_header\n");
            QVERIFY(headerEnd >= 0);
            const auto header = contents.left(headerEnd).split('\n');
            for (const char* channel : {"red", "green", "blue"})
                QVERIFY(header.contains(QByteArray("property ") + property + ' ' + channel));
            const auto vtp = GraphicsSceneFileIO::saveVtp(published.value(), directory.filePath("typed.vtp"),
                                                         mode);
            QVERIFY2(vtp.success, qPrintable(vtp.error));
            const auto gfd = GraphicsSceneFileIO::saveGraphicsFrame(published.value(), directory.filePath("typed.gfd"));
            QVERIFY2(gfd.success, qPrintable(gfd.error));
            for (const auto& path : {ply.filePath, vtp.filePath, gfd.filePath})
            {
                const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
                QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
                if (path != gfd.filePath)
                    QCOMPARE(loaded.kind, surface ? GraphicsSceneFileKind::SurfaceMesh : GraphicsSceneFileKind::PointCloud);
                QVERIFY(surface ? loaded.frame.firstSurface() != nullptr : loaded.frame.firstPointCloud() != nullptr);
                const auto& color = surface ? loaded.frame.firstSurface()->payload.color
                                            : loaded.frame.firstPointCloud()->payload.color;
                const std::array<GraphicsChannelRef, 3> refs{color.red, color.green, color.blue};
                for (std::size_t channel = 0; channel < 3; ++channel)
                {
                    const auto reader = loaded.frame.read(refs[channel]);
                    QVERIFY(reader);
                    QCOMPARE(reader.channel().type, type);
                    QCOMPARE(static_cast<unsigned int>(reader.channel().bits), static_cast<unsigned int>(sizeof(T) * 8));
                    for (int point = 0; point < 3; ++point)
                    {
                        const auto value = reader.value(point, 0);
                        QVERIFY(value);
                        QVERIFY(*value == static_cast<double>(rgb[static_cast<std::size_t>(point) * 3 + channel]));
                    }
                }
            }
        }
    };
    verify(std::array<std::uint8_t, 9>{1, 2, 3, 4, 5, 6, 7, 8, 9}, "uchar", GraphicsSampleType::Unsigned);
    verify(std::array<std::uint16_t, 9>{32768, 32769, 32770, 400, 401, 402, 60000, 60001, 60002},
           "ushort", GraphicsSampleType::Unsigned);
    verify(std::array<std::uint32_t, 9>{16777216, 16777217, 16777218, 400, 401, 402, 60000, 60001, 60002},
           "uint", GraphicsSampleType::Unsigned);
    verify(std::array<float, 9>{0.5f, 0.50000006f, 0.50000012f, 0.1f, 0.2f, 0.3f, 0.4f, 0.6f, 0.7f},
           "float", GraphicsSampleType::Float);
    verify(std::array<double, 9>{0.5, 0.5000000000000001, 0.5000000000000002, 0.1, 0.2, 0.3, 0.4, 0.6, 0.7},
           "double", GraphicsSampleType::Float);
}

void GraphicsSceneFileLoaderTests::vtpNamedTypedColorWinsOverByteVector()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto writeFile = [&directory](const QString& name, const bool named) {
        auto poly = vtkSmartPointer<vtkPolyData>::New();
        auto points = vtkSmartPointer<vtkPoints>::New();
        for (int index = 0; index < 3; ++index) points->InsertNextPoint(double(index), 0.0, 1.0);
        poly->SetPoints(points);
        auto bytes = vtkSmartPointer<vtkUnsignedCharArray>::New();
        bytes->SetName("Measurement");
        bytes->SetNumberOfComponents(3);
        bytes->SetNumberOfTuples(3);
        for (int index = 0; index < 3; ++index) bytes->SetTuple3(index, 1, 2, 3);
        poly->GetPointData()->AddArray(bytes);
        auto quality = vtkSmartPointer<vtkUnsignedCharArray>::New();
        quality->SetName("Quality");
        quality->SetNumberOfComponents(1);
        quality->SetNumberOfTuples(3);
        for (int index = 0; index < 3; ++index) quality->SetTuple1(index, index + 10);
        poly->GetPointData()->AddArray(quality);
        if (named)
        {
            auto rgb = vtkSmartPointer<vtkUnsignedShortArray>::New();
            rgb->SetName("RGB");
            rgb->SetNumberOfComponents(3);
            rgb->SetNumberOfTuples(3);
            const std::array<std::array<std::uint16_t, 3>, 3> values{{
                {{1000, 2000, 3000}}, {{4000, 5000, 6000}}, {{60000, 500, 65000}}}};
            for (int index = 0; index < 3; ++index)
                rgb->SetTuple3(index, values[static_cast<std::size_t>(index)][0],
                               values[static_cast<std::size_t>(index)][1],
                               values[static_cast<std::size_t>(index)][2]);
            poly->GetPointData()->AddArray(rgb);
        }
        auto writer = vtkSmartPointer<vtkXMLPolyDataWriter>::New();
        const QString path = directory.filePath(name);
        writer->SetFileName(QFile::encodeName(path).constData());
        writer->SetInputData(poly);
        return writer->Write() != 0 ? path : QString();
    };
    const QString namedPath = writeFile(QStringLiteral("named.vtp"), true);
    QVERIFY(!namedPath.isEmpty());
    const auto named = GraphicsSceneFileLoader::load(namedPath, GraphicsFrameContext::local());
    QVERIFY2(named.succeeded(), qPrintable(named.diagnostic));
    QVERIFY(named.frame.firstPointCloud() != nullptr);
    const auto& cloud = named.frame.firstPointCloud()->payload;
    const auto red = named.frame.read(cloud.color.red);
    const auto green = named.frame.read(cloud.color.green);
    const auto blue = named.frame.read(cloud.color.blue);
    QVERIFY(red && green && blue);
    QCOMPARE(red.channel().type, GraphicsSampleType::Unsigned);
    QCOMPARE(red.channel().bits, 16U);
    QCOMPARE(red.value(0, 0).value(), 1000.0);
    QCOMPARE(green.value(0, 0).value(), 2000.0);
    QCOMPARE(blue.value(0, 0).value(), 3000.0);
    QCOMPARE(red.value(2, 0).value(), 60000.0);
    QCOMPARE(green.value(2, 0).value(), 500.0);
    QCOMPARE(blue.value(2, 0).value(), 65000.0);
    const auto namedSamples = cloudSamples(named.frame);
    QCOMPARE(namedSamples.scalarFields.size(), std::size_t(1));
    QCOMPARE(namedSamples.scalarFields.front().name, std::string("Quality"));
    QCOMPARE(namedSamples.scalarFields.front().values.front(), 10.0F);

    const QString legacyPath = writeFile(QStringLiteral("legacy.vtp"), false);
    QVERIFY(!legacyPath.isEmpty());
    const auto legacy = GraphicsSceneFileLoader::load(legacyPath, GraphicsFrameContext::local());
    QVERIFY2(legacy.succeeded(), qPrintable(legacy.diagnostic));
    QVERIFY(legacy.frame.firstPointCloud() != nullptr);
    const auto& legacyCloud = legacy.frame.firstPointCloud()->payload;
    const auto legacyRed = legacy.frame.read(legacyCloud.color.red);
    const auto legacyGreen = legacy.frame.read(legacyCloud.color.green);
    const auto legacyBlue = legacy.frame.read(legacyCloud.color.blue);
    QVERIFY(legacyRed && legacyGreen && legacyBlue);
    QCOMPARE(legacyRed.channel().type, GraphicsSampleType::Unsigned);
    QCOMPARE(legacyRed.channel().bits, 8U);
    QCOMPARE(legacyRed.value(0, 0).value(), 1.0);
    QCOMPARE(legacyGreen.value(0, 0).value(), 2.0);
    QCOMPARE(legacyBlue.value(0, 0).value(), 3.0);
    QCOMPARE(cloudSamples(legacy.frame).scalarFields.size(), std::size_t(1));
}

void GraphicsSceneFileLoaderTests::unsupportedTypedPointColorsRecommendGfd()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    // Ordinary PFNC RGB12: three 12-bit codes in 16-bit little-endian words.
    // PLY/VTP RGB arrays cannot describe the 12-bit precision; exporting as
    // UInt16 or RGB8 would lose the source color interpretation.
    const std::array<std::uint8_t, 18> rgb{
        0x00, 0x08, 0x01, 0x08, 0x02, 0x08,
        0x00, 0x01, 0x01, 0x01, 0x02, 0x01,
        0x00, 0x0F, 0x01, 0x0F, 0x02, 0x0F};
    const std::array<float, 9> xyz{1.f, 2.f, 3.f, 4.f, 5.f, 6.f, 7.f, 9.f, 9.f};
    const std::array<std::uint32_t, 3> triangles{0, 1, 2};
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x0230001AU, std::nullopt, {}};
    layout.extent = GraphicsSampleExtent{3, 1};
    layout.parts.resize(1U);
    auto& part = layout.parts[0];
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, rgb.size() * 8U};
    part.byteOrder = GraphicsSampleByteOrder::LittleEndian;
    part.bitOrder = GraphicsSampleBitOrder::NotApplicable;

    for (const bool surface : {false, true})
    {
        GraphicsFrameBuilder builder;
        const auto source = builder.addSourceComponent("color", layout, {{rgb.data(), rgb.size()}});
        const GraphicsColorField color{source.channel(0U), source.channel(1U), source.channel(2U)};
        if (surface)
        {
            const auto mesh = builder.addSurface("surface", 3U, 1U);
            mesh.addXyz(xyz.data());
            mesh.addTriangles(triangles.data());
            mesh->color = color;
        }
        else
        {
            const auto cloud = builder.addPointCloud("cloud", 3U);
            cloud.addXyz(xyz.data());
            cloud->color = color;
        }
        const auto published = builder.publish();
        QVERIFY(published);
        const auto red = published.value().read(color.red);
        QVERIFY(red && red.isComplete());
        QCOMPARE(static_cast<unsigned int>(red.channel().bits), 12U);
        QVERIFY(red.value(0, 0) == 2048.0);

        const auto mode = surface ? GraphicsDisplayMode::Surface3D : GraphicsDisplayMode::PointCloud3D;
        const auto plyPath = directory.filePath("unsupported.ply");
        const auto vtpPath = directory.filePath("unsupported.vtp");
        const auto ply = GraphicsSceneFileIO::savePly(published.value(), plyPath, mode);
        QVERIFY(!ply.success);
        QCOMPARE(ply.error, QStringLiteral("Point color type cannot be preserved in PLY. Save as GFD instead."));
        QVERIFY(!QFile::exists(plyPath));
        const auto vtp = GraphicsSceneFileIO::saveVtp(published.value(), vtpPath, mode);
        QVERIFY(!vtp.success);
        QCOMPARE(vtp.error, QStringLiteral("Point color type cannot be preserved in VTP. Save as GFD instead."));
        QVERIFY(!QFile::exists(vtpPath));

        const auto gfd = GraphicsSceneFileIO::saveGraphicsFrame(published.value(), directory.filePath("native.gfd"));
        QVERIFY2(gfd.success, qPrintable(gfd.error));
        const auto loaded = GraphicsSceneFileLoader::load(gfd.filePath, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        QVERIFY(surface ? loaded.frame.firstSurface() != nullptr : loaded.frame.firstPointCloud() != nullptr);
        const auto& restored = surface ? loaded.frame.firstSurface()->payload.color
                                       : loaded.frame.firstPointCloud()->payload.color;
        const std::array<GraphicsChannelRef, 3> refs{restored.red, restored.green, restored.blue};
        const std::array<int, 3> bases{2048, 256, 3840};
        for (std::size_t channel = 0; channel < refs.size(); ++channel)
        {
            const auto reader = loaded.frame.read(refs[channel]);
            QVERIFY(reader && reader.isComplete());
            QCOMPARE(reader.channel().type, GraphicsSampleType::Unsigned);
            QCOMPARE(static_cast<unsigned int>(reader.channel().bits), 12U);
            for (int point = 0; point < 3; ++point)
                QVERIFY(reader.value(point, 0) == static_cast<double>(bases[static_cast<std::size_t>(point)] + channel));
        }
    }
}

void GraphicsSceneFileLoaderTests::plyAndVtpExportSameDisplayGeometry()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    GraphicsFrameAssembler frameBuilder;
    makePointCloud().addTo(frameBuilder, "point-cloud", "Point Cloud");
    makeSurface().addTo(frameBuilder, "surface", "Surface");
    const GraphicsFrame frame = std::move(frameBuilder).publish().value();

    const std::array<std::pair<GraphicsDisplayMode, QString>, 2> cases{{
        {GraphicsDisplayMode::PointCloud3D, QStringLiteral("points")},
        {GraphicsDisplayMode::Surface3D, QStringLiteral("surface")}}};
    for (const auto& [mode, stem] : cases)
    {
        const auto ply = GraphicsSceneFileIO::savePly(
            frame, directory.filePath(stem + QStringLiteral(".ply")), mode);
        QVERIFY2(ply.success, qPrintable(ply.error));
        const auto vtp = GraphicsSceneFileIO::saveVtp(
            frame, directory.filePath(stem + QStringLiteral(".vtp")), mode);
        QVERIFY2(vtp.success, qPrintable(vtp.error));

        const auto loadedPly = GraphicsSceneFileLoader::load(ply.filePath, GraphicsFrameContext::local());
        const auto loadedVtp = GraphicsSceneFileLoader::load(vtp.filePath, GraphicsFrameContext::local());
        QVERIFY(loadedPly.succeeded());
        QVERIFY(loadedVtp.succeeded());
        QCOMPARE(loadedPly.kind, loadedVtp.kind);

        if (mode == GraphicsDisplayMode::PointCloud3D)
        {
            QCOMPARE(loadedPly.kind, GraphicsSceneFileKind::PointCloud);
            QVERIFY(cloudSamples(loadedPly.frame).xyz == makePointCloud().xyz);
            QVERIFY(cloudSamples(loadedVtp.frame).xyz == makePointCloud().xyz);
        }
        else
        {
            QCOMPARE(loadedPly.kind, GraphicsSceneFileKind::SurfaceMesh);
            QVERIFY(surfaceSamples(loadedPly.frame).xyz == makeSurface().xyz);
            QVERIFY(surfaceSamples(loadedPly.frame).triangles == makeSurface().triangles);
            QVERIFY(surfaceSamples(loadedVtp.frame).triangles == makeSurface().triangles);
        }
    }
}

void GraphicsSceneFileLoaderTests::rangeSurfaceExportsKeepAuxiliaryMeasurements_data()
{
    QTest::addColumn<QString>("route");
    for (const char* route : {"materialized", "gfd", "ply-cloud", "vtp-cloud", "ply-surface", "vtp-surface"})
        QTest::newRow(route) << QString::fromLatin1(route);
}

void GraphicsSceneFileLoaderTests::rangeSurfaceExportsKeepAuxiliaryMeasurements()
{
    QFETCH(QString, route);
    RangeSamples range;
    range.width = 3;
    range.height = 2;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.lengthUnit = GraphicsLengthUnit::Micrometer;
    range.xOffset = 1000.0;
    range.yOffset = -500.0;
    range.xScale = 250.0;
    range.yScale = 500.0;
    range.z.offset = 1000.0;
    range.z.scale = 125.0;
    range.zValues = {2, 4, 6, 8, 10, 12};
    range.validMask = {1, 1, 1, 0, 1, 1};
    range.rgb = {1, 11, 21, 2, 12, 22, 3, 13, 23,
                                        4, 14, 24, 5, 15, 25, 6, 16, 26};
    range.intensityValues = {10.25F, 20.5F, 30.75F, 40.F, 50.125F, 60.5F};
    range.intensityValidMask = {1, 0, 1, 1, 1, 1};
    range.intensityField = {"reflectance", "Reflectance", "count", MeasurementValueDomain::Native,
                            MeasurementSampleKind::GridSample, 16};
    range.confidenceValues = {0.125F, 0.25F, 0.375F, 0.5F, 0.625F, 0.75F};
    range.confidenceValidMask = {1, 1, 1, 1, 0, 1};
    range.confidenceField = {"confidence", "Quality", "", MeasurementValueDomain::Decoded,
                             MeasurementSampleKind::GridSample, 8};

    GraphicsFrameAssembler builder;
    range.addTo(builder, "range", "Range");
    const auto published = std::move(builder).publish();
    QVERIFY(published);
    const GraphicsRangeHandle rangeHandle(published.value(), published.value().ranges().front());

    const auto checkDescriptor = [](const MeasurementFieldDescriptor& actual,
                                    const MeasurementFieldDescriptor& expected,
                                    const MeasurementSampleKind kind) {
        QCOMPARE(actual.id, expected.id);
        QCOMPARE(actual.displayName, expected.displayName);
        QCOMPARE(actual.unitSymbol, expected.unitSymbol);
        QCOMPARE(actual.domain, expected.domain);
        QCOMPARE(actual.sampleKind, kind);
        QCOMPARE(actual.bitsPerSample, expected.bitsPerSample);
    };
    const auto checkFields = [&](const std::vector<PointFieldSamples>& fields, const bool descriptors,
                                 const bool surface) {
        QCOMPARE(fields.size(), surface ? std::size_t(3) : std::size_t(2));
        if (surface)
        {
            QCOMPARE(fields[0].name, std::string("Height"));
            QVERIFY(fields[0].values == std::vector<float>({1.25F, 1.5F, 1.75F, 2.25F, 2.5F}));
        }
        const auto field = [&](const char* name) {
            return std::find_if(fields.cbegin(), fields.cend(),
                                [name](const auto& value) { return value.name == name; });
        };
        const auto intensity = field("Intensity");
        const auto confidence = field("Confidence");
        QVERIFY(intensity != fields.end());
        QVERIFY(confidence != fields.end());
        QCOMPARE(intensity->values.size(), std::size_t(5));
        QCOMPARE(confidence->values.size(), std::size_t(5));
        // Sample 3 has no geometry. Sample 1 has no valid Intensity and sample
        // 4 has no valid Confidence, but both still have geometry and other data.
        const auto missing = std::numeric_limits<float>::quiet_NaN();
        const std::array<float, 5> expectedIntensity{10.25F, missing, 30.75F, 50.125F, 60.5F};
        const std::array<float, 5> expectedConfidence{0.125F, 0.25F, 0.375F, missing, 0.75F};
        for (std::size_t i = 0; i < expectedIntensity.size(); ++i)
        {
            if (std::isnan(expectedIntensity[i])) QVERIFY(std::isnan(intensity->values[i]));
            else QCOMPARE(intensity->values[i], expectedIntensity[i]);
            if (std::isnan(expectedConfidence[i])) QVERIFY(std::isnan(confidence->values[i]));
            else QCOMPARE(confidence->values[i], expectedConfidence[i]);
        }
        if (descriptors)
        {
            checkDescriptor(intensity->descriptor, range.intensityField, MeasurementSampleKind::Point);
            checkDescriptor(confidence->descriptor, range.confidenceField, MeasurementSampleKind::Point);
        }
    };
    const auto checkGeometry = [&](const CloudSamples& data) {
        QCOMPARE(data.lengthUnit, GraphicsLengthUnit::Millimeter);
        QVERIFY(data.xyz == (std::vector<float>{
            1, -0.5F, 1.25F, 1.25F, -0.5F, 1.5F, 1.5F, -0.5F, 1.75F,
            1.25F, 0, 2.25F, 1.5F, 0, 2.5F}));
        QVERIFY(data.rgb == (std::vector<std::uint8_t>{
            1, 11, 21, 2, 12, 22, 3, 13, 23, 5, 15, 25, 6, 16, 26}));
    };
    const auto checkSurface = [&](const SurfaceSamples& data, const bool descriptors) {
        QCOMPARE(data.lengthUnit, GraphicsLengthUnit::Millimeter);
        QVERIFY(data.xyz == (std::vector<float>{
            1, -0.5F, 1.25F, 1.25F, -0.5F, 1.5F, 1.5F, -0.5F, 1.75F,
            1.25F, 0, 2.25F, 1.5F, 0, 2.5F}));
        QVERIFY(data.rgb == (std::vector<std::uint8_t>{
            1, 11, 21, 2, 12, 22, 3, 13, 23, 5, 15, 25, 6, 16, 26}));
        QVERIFY(data.triangles == (std::vector<std::uint32_t>{0, 1, 3, 1, 2, 4, 1, 4, 3}));
        checkFields(data.scalarFields, descriptors, true);
    };

    if (route == QStringLiteral("materialized"))
    {
        auto geometryContext = GraphicsFrameContext::local();
        const auto cloud = RangeFrameGeometryBuilder::buildPointCloud(geometryContext, rangeHandle);
        QVERIFY(cloud);
        const auto cloudData = pointSamples(cloud.value());
        checkGeometry(cloudData);
        checkFields(cloudData.scalarFields, true, false);
        const auto mesh = RangeFrameGeometryBuilder::buildSurfaceMesh(geometryContext, rangeHandle);
        QVERIFY(mesh);
        checkSurface(pointSamples(mesh.value()), true);
        return;
    }

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    if (route == QStringLiteral("gfd"))
    {
        const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(published.value(), directory.filePath("range.gfd"));
        QVERIFY2(saved.success, qPrintable(saved.error));
        const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        QVERIFY(loaded.frame.firstRange());
        const auto restored = rangeSamples(loaded.frame);
        QCOMPARE(restored.lengthUnit, range.lengthUnit);
        QCOMPARE(restored.xScale, range.xScale);
        QCOMPARE(restored.yScale, range.yScale);
        QCOMPARE(restored.z.scale, range.z.scale);
        QCOMPARE(restored.xOffset, range.xOffset);
        QCOMPARE(restored.yOffset, range.yOffset);
        QCOMPARE(restored.z.offset, range.z.offset);
        QVERIFY(restored.zValues == range.zValues);
        QVERIFY(restored.rgb == range.rgb);
        QVERIFY(restored.validMask == range.validMask);
        QVERIFY(restored.intensityValues == range.intensityValues);
        QVERIFY(restored.intensityValidMask == range.intensityValidMask);
        QVERIFY(restored.confidenceValues == range.confidenceValues);
        QVERIFY(restored.confidenceValidMask == range.confidenceValidMask);
        checkDescriptor(restored.intensityField, range.intensityField, MeasurementSampleKind::GridSample);
        checkDescriptor(restored.confidenceField, range.confidenceField, MeasurementSampleKind::GridSample);
        return;
    }

    const bool surface = route.endsWith(QStringLiteral("-surface"));
    const auto mode = surface ? GraphicsDisplayMode::Surface3D : GraphicsDisplayMode::PointCloud3D;
    const auto saved = route.startsWith(QStringLiteral("ply-"))
        ? GraphicsSceneFileIO::savePly(published.value(), directory.filePath("range.ply"), mode)
        : GraphicsSceneFileIO::saveVtp(published.value(), directory.filePath("range.vtp"), mode);
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    // Geometry interchange preserves named observations and their missing
    // values, not the full producer field descriptors carried by GFD.
    if (surface)
    {
        QCOMPARE(loaded.kind, GraphicsSceneFileKind::SurfaceMesh);
        QVERIFY(loaded.frame.firstSurface());
        checkSurface(surfaceSamples(loaded.frame), false);
    }
    else
    {
        QCOMPARE(loaded.kind, GraphicsSceneFileKind::PointCloud);
        QVERIFY(loaded.frame.firstPointCloud());
        const auto cloud = cloudSamples(loaded.frame);
        checkGeometry(cloud);
        checkFields(cloud.scalarFields, false, false);
    }
}

void GraphicsSceneFileLoaderTests::plyRangeExportRetainsPointFallback_data()
{
    QTest::addColumn<int>("mode");
    QTest::addColumn<bool>("sparse");
    for (const bool sparse : {false, true})
    {
        const QByteArray suffix = sparse ? "-sparse" : "-dense";
        QTest::newRow(("default" + suffix).constData()) << -1 << sparse;
        QTest::newRow(("image2d" + suffix).constData()) << int(GraphicsDisplayMode::Image2D) << sparse;
        QTest::newRow(("range2d" + suffix).constData()) << int(GraphicsDisplayMode::Range2D) << sparse;
        QTest::newRow(("surface3d" + suffix).constData()) << int(GraphicsDisplayMode::Surface3D) << sparse;
        QTest::newRow(("pointcloud3d" + suffix).constData()) << int(GraphicsDisplayMode::PointCloud3D) << sparse;
    }
}

void GraphicsSceneFileLoaderTests::plyRangeExportRetainsPointFallback()
{
    QFETCH(int, mode);
    QFETCH(bool, sparse);
    RangeSamples range = makeRange();
    range.intensityValues = {1.25F, 2.5F, 3.75F, 5.0F};
    range.confidenceValues = {0.1F, 0.2F, 0.3F, 0.4F};
    if (sparse) range.validMask = {1U, 0U, 0U, 0U};
    const GraphicsRangeHandle rangeHandle = publishedRange(range);
    auto rangeGeomContext = GraphicsFrameContext::local();
    const auto mesh = RangeFrameGeometryBuilder::buildSurfaceMesh(rangeGeomContext, rangeHandle);
    QCOMPARE(mesh.hasValue(), !sparse);
    const auto points = RangeFrameGeometryBuilder::buildPointCloud(rangeGeomContext, rangeHandle);
    QVERIFY(points.hasValue());
    QVERIFY(points.value().isValid());
    GraphicsFrameAssembler frameBuilder;
    range.addTo(frameBuilder, "range", "Range");
    const GraphicsFrame frame = std::move(frameBuilder).publish().value();
    const auto displayMode = mode < 0 ? std::optional<GraphicsDisplayMode>{}
                                     : std::optional<GraphicsDisplayMode>{GraphicsDisplayMode(mode)};
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto saved = GraphicsSceneFileIO::savePly(
        frame, directory.filePath(QStringLiteral("range.ply")), displayMode);
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY(loaded.succeeded());
    if (!sparse && displayMode == GraphicsDisplayMode::Surface3D)
    {
        QCOMPARE(loaded.kind, GraphicsSceneFileKind::SurfaceMesh);
        const auto actual = surfaceSamples(loaded.frame);
        const auto expected = pointSamples(mesh.value());
        QVERIFY(actual.xyz == expected.xyz);
        QVERIFY(actual.triangles == expected.triangles);
        QCOMPARE(actual.scalarFields.size(), expected.scalarFields.size());
        QCOMPARE(actual.scalarFields.front().name, std::string("Height"));
        QVERIFY(actual.scalarFields.front().values == expected.scalarFields.front().values);
    }
    else
    {
        QCOMPARE(loaded.kind, GraphicsSceneFileKind::PointCloud);
        const auto cloud = cloudSamples(loaded.frame);
        const auto expected = pointSamples(points.value());
        QVERIFY(cloud.xyz == expected.xyz);
        QCOMPARE(cloud.scalarFields.size(), expected.scalarFields.size());
        for (std::size_t index = 0; index < expected.scalarFields.size(); ++index)
        {
            QCOMPARE(cloud.scalarFields[index].name, expected.scalarFields[index].name);
            QVERIFY(cloud.scalarFields[index].values == expected.scalarFields[index].values);
        }
    }
}

void GraphicsSceneFileLoaderTests::vtpRangeExportFallsBackToPoints_data()
{
    plyRangeExportRetainsPointFallback_data();
}

void GraphicsSceneFileLoaderTests::vtpRangeExportFallsBackToPoints()
{
    QFETCH(int, mode);
    QFETCH(bool, sparse);
    RangeSamples range = makeRange();
    range.rgb = {10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110, 120};
    range.intensityValues = {1.25F, 2.5F, 3.75F, 5.0F};
    range.confidenceValues = {0.1F, 0.2F, 0.3F, 0.4F};
    range.intensityValidMask = {1U, 1U, 1U, 0U};
    if (sparse) range.validMask = {1U, 0U, 0U, 1U};
    const GraphicsRangeHandle rangeHandle = publishedRange(range);
    auto rangeGeomContext = GraphicsFrameContext::local();
    const auto mesh = RangeFrameGeometryBuilder::buildSurfaceMesh(rangeGeomContext, rangeHandle);
    QCOMPARE(mesh.hasValue(), !sparse);
    const auto points = RangeFrameGeometryBuilder::buildPointCloud(rangeGeomContext, rangeHandle);
    QVERIFY(points.hasValue());
    QVERIFY(points.value().isValid());
    GraphicsFrameAssembler frameBuilder;
    range.addTo(frameBuilder, "range", "Range");
    const GraphicsFrame frame = std::move(frameBuilder).publish().value();
    const auto displayMode = mode < 0 ? std::optional<GraphicsDisplayMode>{}
                                     : std::optional<GraphicsDisplayMode>{GraphicsDisplayMode(mode)};
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto saved = GraphicsSceneFileIO::saveVtp(
        frame, directory.filePath(QStringLiteral("range.vtp")), displayMode);
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY(loaded.succeeded());
    if (!sparse && displayMode != GraphicsDisplayMode::PointCloud3D)
    {
        QCOMPARE(loaded.kind, GraphicsSceneFileKind::SurfaceMesh);
        const auto actual = surfaceSamples(loaded.frame);
        const auto expected = pointSamples(mesh.value());
        QVERIFY(actual.xyz == expected.xyz);
        QVERIFY(actual.triangles == expected.triangles);
        QVERIFY(actual.rgb == expected.rgb);
    }
    else
    {
        QCOMPARE(loaded.kind, GraphicsSceneFileKind::PointCloud);
        const auto actual = cloudSamples(loaded.frame);
        const auto expected = pointSamples(points.value());
        QVERIFY(actual.xyz == expected.xyz);
        QVERIFY(actual.rgb == expected.rgb);
        QCOMPARE(actual.scalarFields.size(), expected.scalarFields.size());
        for (std::size_t field = 0; field < expected.scalarFields.size(); ++field)
        {
            QCOMPARE(actual.scalarFields[field].name, expected.scalarFields[field].name);
            const auto& values = actual.scalarFields[field].values;
            const auto& expectedValues = expected.scalarFields[field].values;
            QCOMPARE(values.size(), expectedValues.size());
            for (std::size_t sample = 0; sample < expectedValues.size(); ++sample)
                if (std::isnan(expectedValues[sample])) QVERIFY(std::isnan(values[sample]));
                else QCOMPARE(values[sample], expectedValues[sample]);
        }
    }
}

void GraphicsSceneFileLoaderTests::geometryExportsRejectRangeWithoutFinitePoints()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    RangeSamples range = makeRange();
    range.validMask = {0U, 0U, 0U, 0U};
    GraphicsFrameAssembler frameBuilder;
    range.addTo(frameBuilder, "range", "Range");
    const GraphicsFrame frame = std::move(frameBuilder).publish().value();
    const auto saved = GraphicsSceneFileIO::savePly(
        frame, directory.filePath(QStringLiteral("empty-range.ply")), GraphicsDisplayMode::Surface3D);
    QVERIFY(!saved.success);
    const auto vtp = GraphicsSceneFileIO::saveVtp(
        frame, directory.filePath(QStringLiteral("empty-range.vtp")), GraphicsDisplayMode::Surface3D);
    QVERIFY(!vtp.success);
}

void GraphicsSceneFileLoaderTests::rejectsUnsupportedFile()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("unknown.dat"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("unknown");
    file.close();

    const GraphicsFrameFileLoadResult result = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
    QVERIFY(!result.succeeded());
    QCOMPARE(result.error, GraphicsSceneFileError::UnsupportedExtension);
}


void GraphicsSceneFileLoaderTests::floatTiffStackKeepsEveryResourceAndMeasurement()
{
    QTemporaryDir directory; const QString path=directory.filePath("stack.tif");
    const auto first=sampleBytes<float>({-199.875F,2.125F,std::numeric_limits<float>::quiet_NaN(),1.0e30F});
    const auto second=sampleBytes<float>({0.5F,4.75F,283.75F,454.25F});
    QVERIFY(writeScalarTiff(path,{first,second},{32,32},{3,3}));
    const auto loaded=GraphicsInputFileLoader::loadFrame(path, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(),qPrintable(loaded.diagnostic)); QVERIFY(loaded.frame.isValid());
    QCOMPARE(loaded.frame.images().size(),std::size_t(2)); QVERIFY(loaded.frame.ranges().empty());
    const auto& image=loaded.frame.images()[0];
    QCOMPARE(image.descriptor.id,std::string("image.0")); QCOMPARE(loaded.frame.images()[1].descriptor.displayName,std::string("Image 2"));
    QCOMPARE(image.descriptor.groupId,loaded.frame.images()[1].descriptor.groupId);
    const GraphicsImageHandle imageHandle0 = imageHandle(loaded.frame, 0);
    QCOMPARE(imageFormat(imageHandle0),GraphicsPixelFormat::Mono32f);
    QCOMPARE(graphicsImageScalarAt(imageHandle0,0,0),-199.875);
    QVERIFY(std::isnan(graphicsImageScalarAt(imageHandle0,2,0)));
    const auto scene=GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
    QVERIFY(scene.succeeded()); QCOMPARE(scene.frame.images().size(),std::size_t(2)); QVERIFY(scene.frame.ranges().empty());
    for(std::size_t i=0;i<2;++i) QCOMPARE(QByteArray(reinterpret_cast<const char*>(imageBytes(scene.frame,i).data()),16),QByteArray(reinterpret_cast<const char*>(imageBytes(loaded.frame,i).data()),16));
    QVERIFY(GraphicsInputFileLoader::loadImage(path).isNull()); // A singular compatibility view cannot discard a page.
    AnalysisRequest request; request.mode=AnalysisMode::Histogram; request.region.shape=AnalysisRegionShape::Rectangle;
    request.region.center=QPointF(1.5,0.0); request.region.width=4; request.region.height=1;
    const auto histogram=AnalysisCalculator::fromGraphicsImage(imageHandle0,request);
    QCOMPARE(histogram.statistics.size(),1); QCOMPARE(histogram.statistics[0].count,std::uint64_t(3));
    QCOMPARE(histogram.statistics[0].total,std::uint64_t(4)); QCOMPARE(histogram.statistics[0].minimum,-199.875);
    QCOMPARE(histogram.statistics[0].maximum,static_cast<double>(1.0e30F));
    QCOMPARE(histogram.series.size(),1); QVERIFY(histogram.series[0].hasObservedDomain);
    QVERIFY(!histogram.series[0].hasIntegralSourceValues);
}

void GraphicsSceneFileLoaderTests::scalarTiffTypesAndByteOrderAreExact()
{
    QTemporaryDir directory;
    const auto u=sampleBytes<std::uint32_t>({0U,16777217U,4000000000U,4294967295U});
    const auto i=sampleBytes<std::int32_t>({-2147483647-1,-1,0,2147483647});
    for(const bool bigEndian:{false,true}) {
        const QString path=directory.filePath(bigEndian?"big.tif":"little.tif");
        QVERIFY(writeScalarTiff(path,{u,i},{32,32},{1,2},1,bigEndian));
        const auto loaded=GraphicsInputFileLoader::loadFrame(path, GraphicsFrameContext::local()); QVERIFY2(loaded.succeeded(),qPrintable(loaded.diagnostic));
        QCOMPARE(imageFormat(imageHandle(loaded.frame, 0)),GraphicsPixelFormat::Mono32);
        QCOMPARE(imageFormat(imageHandle(loaded.frame, 1)),GraphicsPixelFormat::Data32s);
        QCOMPARE(graphicsImageScalarAt(imageHandle(loaded.frame, 0),1,0),16777217.0);
        QCOMPARE(graphicsImageScalarAt(imageHandle(loaded.frame, 0),3,0),4294967295.0);
        QCOMPARE(graphicsImageScalarAt(imageHandle(loaded.frame, 1),0,0),-2147483648.0);
        QCOMPARE(graphicsImageScalarAt(imageHandle(loaded.frame, 1),3,0),2147483647.0);

        const std::vector<double> doubles{16777216.0,16777217.0,-0.1,1.0e300};
        const QString widePath=directory.filePath(bigEndian?"big64.tif":"little64.tif");
        QVERIFY(writeScalarTiff(widePath,{sampleBytes(doubles)},{64},{3},1,bigEndian));
        const auto wide=GraphicsInputFileLoader::loadFrame(widePath, GraphicsFrameContext::local()); QVERIFY2(wide.succeeded(),qPrintable(wide.diagnostic));
        QCOMPARE(imageFormat(imageHandle(wide.frame)),GraphicsPixelFormat::Data64f);
        QCOMPARE(imageCodes(imageHandle(wide.frame)),doubles);
    }
    const QString path=directory.filePath("flipped.tif"); QVERIFY(writeScalarTiff(path,{u},{32},{1},2));
    const auto flipped=GraphicsInputFileLoader::loadFrame(path, GraphicsFrameContext::local()); QVERIFY(flipped.succeeded());
    QCOMPARE(graphicsImageScalarAt(imageHandle(flipped.frame, 0),0,0),4294967295.0);
}

// A program may state only a part of what a field means. No part needs another one to be read.
void GraphicsSceneFileLoaderTests::eachPartOfAFieldDescriptionIsRead()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(3, 2, 1);
    for (const char* const name : {"Range", "Intensity", "Confidence", "Echo", "Width"})
    {
        auto samples = vtkSmartPointer<vtkFloatArray>::New();
        samples->SetName(name);
        for (int sample = 0; sample < 6; ++sample) samples->InsertNextValue(static_cast<float>(sample));
        image->GetPointData()->AddArray(samples);
    }
    const auto state = [&](const char* const name, const char* const value) {
        auto text = vtkSmartPointer<vtkStringArray>::New();
        text->SetName(name);
        text->InsertNextValue(value);
        image->GetFieldData()->AddArray(text);
    };
    state("PlaygroundRangeFieldName", "Depth of the weld");
    state("PlaygroundRangeFieldUnit", "um");
    state("PlaygroundIntensityFieldName", "Gloss");
    state("PlaygroundConfidenceFieldName", ""); // An empty text is not a missing one.
    state("PlaygroundConfidenceFieldUnit", "%");
    state("PlaygroundScalarField0Array", "Echo");
    state("PlaygroundScalarField0Name", "Second echo");
    state("PlaygroundScalarField0Id", "echo.second");
    state("PlaygroundScalarField0DisplayName", "Echo 2");
    state("PlaygroundScalarField0Unit", "dB");
    state("PlaygroundScalarField1Array", "Width");
    state("PlaygroundScalarField1Name", "Width");
    state("PlaygroundScalarField1BitsPerSample", "12");
    state("PlaygroundScalarField1Domain", "no number");
    const auto path = directory.filePath(QStringLiteral("partial.vti"));
    auto writer = vtkSmartPointer<vtkXMLImageDataWriter>::New();
    writer->SetFileName(QFile::encodeName(path).constData());
    writer->SetInputData(image);
    QCOMPARE(writer->Write(), 1);

    const auto opened = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
    QVERIFY2(opened.succeeded(), qPrintable(opened.diagnostic));
    const GraphicsRangeHandle handle(opened.frame, opened.frame.ranges().front());
    const RangeFrame& range = *handle;
    const RangeFrame defaults;
    QCOMPARE(range.rangeField.displayName, std::string("Depth of the weld"));
    QCOMPARE(range.rangeField.unitSymbol, std::string("um"));
    QCOMPARE(range.rangeField.id, defaults.rangeField.id);
    QCOMPARE(range.intensityField.displayName, std::string("Gloss"));
    QCOMPARE(range.intensityField.unitSymbol, defaults.intensityField.unitSymbol);
    QCOMPARE(range.confidenceField.displayName, std::string());
    QVERIFY(!defaults.confidenceField.displayName.empty());
    QCOMPARE(range.confidenceField.unitSymbol, std::string("%"));
    QCOMPARE(range.scalarFields.size(), std::size_t{2});
    const auto& echo = range.scalarFields[0];
    QCOMPARE(echo.name, std::string("Second echo"));
    QCOMPARE(echo.descriptor.id, std::string("echo.second"));
    QCOMPARE(echo.descriptor.displayName, std::string("Echo 2"));
    QCOMPARE(echo.descriptor.unitSymbol, std::string("dB"));
    const auto& width = range.scalarFields[1];
    QCOMPARE(int(width.descriptor.bitsPerSample), 12);
    QCOMPARE(width.descriptor.domain, MeasurementFieldDescriptor().domain);
}

void GraphicsSceneFileLoaderTests::rangeScalarFieldsSurviveFiles()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const std::array<float, 4> z{1, 2, 3, 4}, width{0.1F, 0.2F, std::numeric_limits<float>::quiet_NaN(), 0.4F};
    const std::array<std::uint16_t, 4> reflectance{10, 20, 30, 65535};
    const std::array<std::uint8_t, 4> valid{1, 0, 1, 1};
    const std::array<std::int64_t, 4> count{-1, 9007199254740993, 2, 3};
    GraphicsFrameBuilder builder;
    const auto range = builder.addRange("range", 2, 2);
    range->xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.addZ(z.data());
    // The file has arrays of its own with the second and the third name, and the last one is that of an array for validity.
    const std::array<std::string, 5> names{"Reflectance \xC2\xB5<&>\"", "Range", "RGB", "Echo", "EchoValidMask"};
    range->rangeField = {"vendor.z", "Depth", "mm", MeasurementValueDomain::Calibrated, MeasurementSampleKind::GridSample, 20};
    range.addIntensity(reflectance.data());
    range->intensityField = {"vendor.laser", "Laser", "", MeasurementValueDomain::Decoded, MeasurementSampleKind::GridSample, 12};
    range.addConfidence(width.data());
    range->confidenceField = {"", "Quality", "%", MeasurementValueDomain::Derived, MeasurementSampleKind::Scalar, 0};
    range.addScalarField(names[0], reflectance.data(),
                         {"r", "Reflectance of the surface", "%", MeasurementValueDomain::Calibrated, MeasurementSampleKind::Pixel, 16});
    range.addValidity(range->scalarFields[0].values, valid.data());
    range->scalarFields[0].values.scale = 0.5;
    range->scalarFields[0].values.offset = 1.0;
    range->scalarFields[0].values.invalidValue = 65535;
    range.addScalarField(names[1], width.data());
    range.addScalarField(names[2], count.data());
    range->scalarFields[2].values.invalidValue = -1;
    range.addScalarField(names[3], reflectance.data());
    range.addValidity(range->scalarFields[3].values, valid.data());
    range.addScalarField(names[4], width.data());
    const auto published = builder.publish();
    QVERIFY2(published, published.reason().c_str());

    for (const auto& saved : {GraphicsSceneFileIO::saveGraphicsFrame(published.value(), directory.filePath("range.gfd")),
                              GraphicsSceneFileIO::saveVti(published.value(), directory.filePath("range.vti")),
                              GraphicsSceneFileIO::saveVts(published.value(), directory.filePath("range.vts"))})
    {
        QVERIFY2(saved.success, qPrintable(saved.error));
        const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        const RangeFrame& frame = loaded.frame.firstRange()->payload;
        QCOMPARE(frame.scalarFields.size(), names.size());
        for (std::size_t index = 0U; index < names.size(); ++index) QCOMPARE(frame.scalarFields[index].name, names[index]);
        // The comparison of results sees the same measurements.
        const RangeFrame& original = published.value().firstRange()->payload;
        const auto isSame = [](const MeasurementFieldDescriptor& left, const MeasurementFieldDescriptor& right) {
            return sameMeasurementNumericIdentity(left, right) && left.displayName == right.displayName
                && left.sampleKind == right.sampleKind && left.bitsPerSample == right.bitsPerSample;
        };
        QVERIFY(isSame(frame.rangeField, original.rangeField));
        QVERIFY(isSame(frame.intensityField, original.intensityField));
        QVERIFY(isSame(frame.confidenceField, original.confidenceField));
        for (std::size_t index = 0U; index < names.size(); ++index)
            QVERIFY(isSame(frame.scalarFields[index].descriptor, original.scalarFields[index].descriptor));
        const ScalarField& first = frame.scalarFields[0];
        QVERIFY(first.values.scale == 0.5 && first.values.offset == 1.0 && first.values.invalidValue == 65535);
        const auto percent = loaded.frame.read(first.values);
        QCOMPARE(percent.samples().channel().bits, 16U);
        QCOMPARE(percent.physical(0, 0), std::optional(6.0));
        QVERIFY(!percent.physical(1, 0) && !percent.physical(1, 1));
        QCOMPARE(percent.physical(0, 1), std::optional(16.0));
        const auto widths = loaded.frame.read(frame.scalarFields[1].values);
        QCOMPARE(widths.physical(1, 1), std::optional(static_cast<double>(0.4F)));
        QVERIFY(!widths.physical(0, 1));
        const auto counts = loaded.frame.read(frame.scalarFields[2].values);
        QVERIFY(!counts.physical(0, 0) && counts.samples().exactValue(1, 0) == GraphicsNumber(count[1]));
        QVERIFY(!loaded.frame.read(frame.scalarFields[3].values).physical(1, 0));
        QVERIFY(loaded.frame.read(frame.scalarFields[4].values).physical(1, 0).has_value());
    }
}

void GraphicsSceneFileLoaderTests::pointFilesOfARangeHaveTheTypesOfItsFields()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const std::array<float, 4> z{1, 2, 3, 4};
    const std::array<std::uint16_t, 4> intensity{0, 100, 200, 65535};
    const std::array<std::uint64_t, 4> counts{std::numeric_limits<std::uint64_t>::max(), 1, 2, 3};
    const std::array<std::int8_t, 4> levels{-128, -1, 0, 127};
    for (const bool hasWide : {false, true})
    {
        GraphicsFrameBuilder builder;
        const auto range = builder.addRange("range", 2, 2);
        range->xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.addZ(z.data());
        range.addIntensity(intensity.data());
        range.addScalarField("levels", levels.data());
        if (hasWide) range.addScalarField("counts", counts.data());
        const auto published = builder.publish();
        QVERIFY(published);
        for (const auto mode : {GraphicsDisplayMode::PointCloud3D, GraphicsDisplayMode::Surface3D})
            for (const bool isPly : {true, false})
            {
                const auto saved = isPly
                    ? GraphicsSceneFileIO::savePly(published.value(), directory.filePath("range.ply"), mode)
                    : GraphicsSceneFileIO::saveVtp(published.value(), directory.filePath("range.vtp"), mode);
                QCOMPARE(saved.success, !(isPly && hasWide)); // PLY has no 64-bit integers.
                if (!saved.success) continue;
                const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
                QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
                const auto* const surface = loaded.frame.firstSurface();
                QCOMPARE(surface != nullptr, mode == GraphicsDisplayMode::Surface3D);
                const auto& fields = surface ? surface->payload.scalarFields : loaded.frame.firstPointCloud()->payload.scalarFields;
                const auto compare = [&](const char* const name, const auto& expected) {
                    using Number = typename std::decay_t<decltype(expected)>::value_type;
                    const auto field = std::find_if(fields.begin(), fields.end(), [&](const auto& f) { return f.name == name; });
                    QVERIFY(field != fields.end());
                    const auto samples = loaded.frame.read(field->values.samples);
                    QVERIFY(samples.channel().type == (std::is_signed_v<Number> ? GraphicsSampleType::Signed
                                                                                : GraphicsSampleType::Unsigned));
                    QCOMPARE(samples.channel().bits, static_cast<std::uint16_t>(8U * sizeof(Number)));
                    for (int point = 0; point < 4; ++point)
                        QVERIFY(samples.exactValue(point, 0) == GraphicsNumber(expected[static_cast<std::size_t>(point)]));
                };
                compare("Intensity", intensity);
                compare("levels", levels);
                if (hasWide) compare("counts", counts);
            }
    }
}

void GraphicsSceneFileLoaderTests::geometryFilesKeepHeightWhenAliasIdentityIsLost()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const std::array<double, 4> z{10., 20., 30., 40.};
    const std::array<double, 12> xyz{0., 0., 10., 1., 0., 20., 0., 1., 30., 1., 1., 40.};
    const std::array<std::uint32_t, 6> triangles{0, 1, 3, 0, 3, 2};
    for (const bool fromRange : {false, true})
    {
        GraphicsFrameBuilder builder;
        if (fromRange)
        {
            const auto range = builder.addRange("range", 2, 2);
            range->xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
            range->lengthUnit = GraphicsLengthUnit::Millimeter;
            range.addZ(z.data());
        }
        else
        {
            const auto surface = builder.addSurface("surface", 4, 2);
            surface->lengthUnit = GraphicsLengthUnit::Millimeter;
            surface.addXyz(xyz.data());
            surface.addTriangles(triangles.data());
            // A separate measured array can legitimately coincide with the Z coordinates.
            surface.addScalarField("Height", z.data(), {"vendor.height", "Independent height", "mm",
                MeasurementValueDomain::Native, MeasurementSampleKind::Point, 64});
        }
        const auto published = builder.publish();
        QVERIFY(published);
        for (const bool ply : {false, true})
        {
            const auto path = directory.filePath(ply ? QStringLiteral("height.ply") : QStringLiteral("height.vtp"));
            const auto saved = ply
                ? GraphicsSceneFileIO::savePly(published.value(), path, GraphicsDisplayMode::Surface3D)
                : GraphicsSceneFileIO::saveVtp(published.value(), path, GraphicsDisplayMode::Surface3D);
            QVERIFY2(saved.success, qPrintable(saved.error));
            const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
            QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
            QVERIFY(loaded.frame.firstSurface() && loaded.frame.firstRange());
            const auto& surface = loaded.frame.firstSurface()->payload;
            QCOMPARE(surface.scalarFields.size(), std::size_t(1));
            const auto& height = surface.scalarFields.front();
            QCOMPARE(height.name, std::string("Height"));
            // PLY/VTP store a named point array, but not its former alias identity.
            QVERIFY(height.values.samples != surface.z.samples);
            QCOMPARE(height.descriptor.id, std::string("geometry.Height"));
            QCOMPARE(height.descriptor.domain, MeasurementValueDomain::Decoded);
            const auto& range = loaded.frame.firstRange()->payload;
            QCOMPARE(range.width, 2);
            QCOMPARE(range.height, 2);
            QCOMPARE(range.scalarFields.size(), std::size_t(1));
            const auto& restored = range.scalarFields.front();
            QCOMPARE(restored.name, std::string("Height_"));
            QCOMPARE(restored.descriptor.id, height.descriptor.id);
            QCOMPARE(restored.descriptor.displayName, height.descriptor.displayName);
            QCOMPARE(restored.descriptor.unitSymbol, height.descriptor.unitSymbol);
            QCOMPARE(restored.descriptor.domain, height.descriptor.domain);
            QCOMPARE(restored.descriptor.bitsPerSample, height.descriptor.bitsPerSample);
            QCOMPARE(restored.descriptor.sampleKind, MeasurementSampleKind::GridSample);
            const auto original = loaded.frame.read(height.values);
            const auto copied = loaded.frame.read(restored.values);
            const auto heights = loaded.frame.read(range.z);
            QCOMPARE(copied.samples().channel().type, original.samples().channel().type);
            QCOMPARE(copied.samples().channel().bits, original.samples().channel().bits);
            for (int i = 0; i < 4; ++i)
            {
                QCOMPARE(heights.physical(i % 2, i / 2), std::optional(z[static_cast<std::size_t>(i)]));
                QCOMPARE(copied.physical(i % 2, i / 2), heights.physical(i % 2, i / 2));
                QVERIFY(copied.samples().exactValue(i % 2, i / 2) == original.samples().exactValue(i, 0));
            }
        }
    }
}

void GraphicsSceneFileLoaderTests::gridOfPointsBecomesACompleteRange()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const std::array<double, 18> xyz{1000001.0005, 1, 5, 1000000, 0, 1, 1000002, 1, 6,
                                     1000002, 0, 3, 1000001.0005, 0, 2, 1000000, 1, 4};
    const std::array<std::uint8_t, 18> rgb{5, 15, 25, 1, 11, 21, 6, 16, 26, 3, 13, 23, 2, 12, 22, 4, 14, 24};
    const std::array<std::uint16_t, 6> reflectance{50, 10, 60, 30, 20, 40};
    const std::array<std::uint32_t, 12> triangles{1, 4, 0, 1, 0, 5, 4, 3, 2, 4, 2, 0};
    const std::array<int, 6> pointOfCell{1, 4, 3, 5, 0, 2};
    for (const bool isSurface : {false, true})
    {
        GraphicsFrameBuilder builder;
        const auto fill = [&](const auto& points) {
            points.addXyz(xyz.data());
            points.addColor(rgb.data());
            points.addScalarField("reflectance", reflectance.data());
        };
        if (isSurface)
        {
            const auto mesh = builder.addSurface("points", 6U, 4U);
            fill(mesh);
            mesh.addTriangles(triangles.data());
        }
        else fill(builder.addPointCloud("points", 6U));
        const auto published = builder.publish();
        QVERIFY(published);
        const auto mode = isSurface ? GraphicsDisplayMode::Surface3D : GraphicsDisplayMode::PointCloud3D;
        for (const auto& saved : {GraphicsSceneFileIO::saveVtp(published.value(), directory.filePath("grid.vtp"), mode),
                                  GraphicsSceneFileIO::savePly(published.value(), directory.filePath("grid.ply"), mode)})
        {
            QVERIFY2(saved.success, qPrintable(saved.error));
            const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
            QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
            QCOMPARE(loaded.frame.ranges().size(), std::size_t(1));
            const auto& resource = loaded.frame.ranges().front();
            const RangeFrame& range = resource.payload;
            const GraphicsPointSet& points = isSurface
                ? static_cast<const GraphicsPointSet&>(loaded.frame.firstSurface()->payload)
                : static_cast<const GraphicsPointSet&>(loaded.frame.firstPointCloud()->payload);
            QCOMPARE(range.width, 3);
            QCOMPARE(range.height, 2);
            QCOMPARE(range.scalarFields.size(), std::size_t(1));
            QCOMPARE(range.scalarFields.front().name, std::string("reflectance"));
            const auto x = loaded.frame.read(range.x), y = loaded.frame.read(range.y), height = loaded.frame.read(range.z);
            const auto red = loaded.frame.read(range.color.red), blue = loaded.frame.read(range.color.blue);
            const auto values = loaded.frame.read(range.scalarFields.front().values);
            QCOMPARE(values.samples().channel().bits, std::uint16_t(16));
            for (int cell = 0; cell < 6; ++cell)
            {
                const auto point = static_cast<std::size_t>(pointOfCell[static_cast<std::size_t>(cell)]);
                const int column = cell % 3, row = cell / 3;
                QCOMPARE(x.physical(column, row), std::optional(xyz[point * 3U]));
                QCOMPARE(y.physical(column, row), std::optional(xyz[point * 3U + 1U]));
                QCOMPARE(height.physical(column, row), std::optional(xyz[point * 3U + 2U]));
                QCOMPARE(red.value(column, row), std::optional(static_cast<double>(rgb[point * 3U])));
                QCOMPARE(blue.value(column, row), std::optional(static_cast<double>(rgb[point * 3U + 2U])));
                QCOMPARE(values.physical(column, row), std::optional(static_cast<double>(reflectance[point])));
            }
            // The Range names the samples of the points as its origin, but not the triangles.
            const auto& origins = resource.descriptor.derivedFromSources;
            const auto names = [&](const GraphicsChannelRef& reference) {
                return std::count_if(origins.begin(), origins.end(), [&](const GraphicsSourceReference& origin) {
                    return origin.sourceComponentId == reference.componentId;
                }) == 1;
            };
            QVERIFY(names(points.x.samples) && names(points.color.green) && names(points.scalarFields[0].values.samples));
            if (isSurface) QVERIFY(!names(loaded.frame.firstSurface()->payload.triangles));

            // The Range and its origin stay together in a file of the frame.
            const auto gfd = GraphicsSceneFileIO::saveGraphicsFrame(loaded.frame, directory.filePath("grid.gfd"));
            QVERIFY2(gfd.success, qPrintable(gfd.error));
            const auto reopened = GraphicsSceneFileLoader::load(gfd.filePath, GraphicsFrameContext::local());
            QVERIFY2(reopened.succeeded(), qPrintable(reopened.diagnostic));
            QCOMPARE(reopened.frame.firstRange()->descriptor.derivedFromSources.size(), origins.size());
            QCOMPARE(reopened.frame.read(reopened.frame.firstRange()->payload.x).physical(1, 0), std::optional(1000001.0005));
        }
    }
}

void GraphicsSceneFileLoaderTests::vtpRefusesNamesThatAreNotXml()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const std::array<float, 3> xyz{1, 2, 3}, value{4, 0, 0};
    for (const bool isPlain : {true, false})
    {
        GraphicsFrameBuilder builder;
        const auto cloud = builder.addPointCloud("cloud", 1U);
        cloud.addXyz(xyz.data());
        cloud.addScalarField(isPlain ? "Width \xC2\xB5" : "Width <1>", value.data());
        const auto saved = GraphicsSceneFileIO::saveVtp(builder.publish().value(), directory.filePath("cloud.vtp"),
                                                        GraphicsDisplayMode::PointCloud3D);
        QCOMPARE(saved.success, isPlain);
        if (!isPlain) QVERIFY(saved.error.contains("GFD"));
        else QVERIFY(GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local()).succeeded());
    }
}

void GraphicsSceneFileLoaderTests::arraysOfOtherProgramsAreScalarFields()
{
    QTemporaryDir directory;
    const auto path = directory.filePath("grid.vti");
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    const QByteArray content = R"(<VTKFile type="ImageData" version="1.0" byte_order="LittleEndian">
<ImageData WholeExtent="0 1 0 1 0 0" Origin="0 0 0" Spacing="2 2 1">
<Piece Extent="0 1 0 1 0 0"><PointData>
<DataArray type="Float32" Name="Height" format="ascii">1 2 3 4</DataArray>
<DataArray type="Float32" Name="Z" format="ascii">10 11 12 13</DataArray>
<DataArray type="Int16" Name="temperature" format="ascii">-5 6 7 8</DataArray>
<DataArray type="Float32" Name="Normals" NumberOfComponents="3" format="ascii">0 0 1 0 0 1 0 0 1 0 0 1</DataArray>
</PointData></Piece></ImageData></VTKFile>)";
    QCOMPARE(file.write(content), content.size());
    file.close();
    const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    const RangeFrame& range = loaded.frame.firstRange()->payload;
    QCOMPARE(loaded.frame.read(range.z).physical(0, 0), std::optional(10.0));
    QCOMPARE(range.scalarFields.size(), std::size_t(2));
    QCOMPARE(range.scalarFields[0].name, std::string("Height_"));
    QCOMPARE(range.scalarFields[1].name, std::string("temperature"));
    QCOMPARE(loaded.frame.read(range.scalarFields[1].values).physical(0, 0), std::optional(-5.0));
}

void GraphicsSceneFileLoaderTests::marksThatAreNotFiniteStayInvalidInFiles()
{
    constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
    constexpr float kInfinity = std::numeric_limits<float>::infinity();
    const std::array<std::uint16_t, 6> z{10, 20, 30, 40, 50, 60};
    const std::array<float, 6> marks{1.0F, kNaN, kInfinity, 0.0F, -kInfinity, 0.5F};
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    GraphicsFrameBuilder builder;
    const auto range = builder.addRange("range", 3, 2);
    range->xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.addZ(z.data());
    GraphicsFrameBuilder other;
    other.addRange("marks", 3, 2).addZ(marks.data());
    const auto kept = other.publish();
    QVERIFY(kept);
    const auto& component = kept.value().sourceComponents().front().payload;
    const auto validity = builder.addSourceComponent("validity", component.layout,
        {{component.partBytes.front().data(), component.partBytes.front().size()}});
    range->z.validity = validity.channel(0U);
    const auto published = builder.publish();
    QVERIFY2(published, published.reason().c_str());
    for (const auto& saved : {GraphicsSceneFileIO::saveVti(published.value(), directory.filePath("range.vti")),
                              GraphicsSceneFileIO::saveVts(published.value(), directory.filePath("range.vts")),
                              GraphicsSceneFileIO::saveGraphicsFrame(published.value(), directory.filePath("range.gfd"))})
    {
        QVERIFY2(saved.success, qPrintable(saved.error));
        const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        const auto heights = loaded.frame.read(loaded.frame.firstRange()->payload.z);
        QVERIFY(heights);
        for (int index = 0; index < 6; ++index)
        {
            const bool valid = index == 0 || index == 5;
            QCOMPARE(heights.physical(index % 3, index / 3), valid ? std::optional<double>(z[std::size_t(index)]) : std::nullopt);
        }
    }
}

void GraphicsSceneFileLoaderTests::partsThatWereNotReceivedSurviveAFile()
{
    using namespace GraphicsStandardRgbPlanarSourceFixture;
    const auto planes = bytes();
    GraphicsFrameBuilder builder;
    builder.addImage("image", builder.addSourceComponent("original", layout(),
        {{planes[0].data(), planes[0].size()}, {}, {planes[2].data(), planes[2].size()}}));
    const auto published = builder.publish();
    QVERIFY(published);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(published.value(), directory.filePath("planes.gfd"));
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    const auto& source = loaded.frame.sourceComponents().front().payload;
    QCOMPARE(source.partBytes.size(), std::size_t(3));
    QVERIFY(source.partBytes[1].empty());
    QCOMPARE(source.layout.parts[1].format->code, planeCodes[1]);
    QVERIFY(std::equal(planes[2].begin(), planes[2].end(), source.partBytes[2].data()));

    // The image is shown with the planes that exist, and the readout does not invent a number.
    const GraphicsImageHandle image = imageHandle(loaded.frame);
    const GraphicsImageReader reader(image);
    QVERIFY(reader.isValid());
    QVERIFY(NativeImageConversion::displayableImage(image));
    QCOMPARE(reader.stored(0U, 0, 0), double(colors[0][0][0]));
    QVERIFY(std::isnan(reader.stored(1U, 0, 0)));
    QCOMPARE(reader.stored(2U, 0, 0), double(colors[0][0][2]));
    const QString hover = ImageHoverSampler::nativeHoverText(image, ImageDisplayPlan::resolve(image, {}), QPoint(0, 0));
    QVERIFY2(hover.contains(QStringLiteral("--")), qPrintable(hover));
}

void GraphicsSceneFileLoaderTests::storedRangeIntegersKeepTheirType_data()
{
    QTest::addColumn<QString>("extension");
    QTest::addColumn<int>("bits");
    QTest::addColumn<bool>("signedSamples");
    QTest::addColumn<bool>("partial");
    QTest::addColumn<bool>("explicitDescriptor");
    QTest::addColumn<bool>("withValidity");
    for (const QString& extension : {QStringLiteral("vti"), QStringLiteral("vts")})
    {
        for (const int bits : {8, 10, 12, 16, 32, 33, 53})
            for (const bool signedSamples : {false, true})
                QTest::newRow(qPrintable(QString("%1-%2%3").arg(extension, signedSamples ? "i" : "u").arg(bits)))
                    << extension << bits << signedSamples << (bits <= 32) << (bits == 53) << signedSamples;
        QTest::newRow(qPrintable(extension + "-u33-partial")) << extension << 33 << false << true << false << false;
        QTest::newRow(qPrintable(extension + "-i33-partial")) << extension << 33 << true << true << true << true;
        QTest::newRow(qPrintable(extension + "-u16-with-validity")) << extension << 16 << false << true << false << true;
        QTest::newRow(qPrintable(extension + "-u16-complete")) << extension << 16 << false << false << false << false;
    }
}

void GraphicsSceneFileLoaderTests::storedRangeIntegersKeepTheirType()
{
    QFETCH(QString, extension);
    QFETCH(int, bits);
    QFETCH(bool, signedSamples);
    QFETCH(bool, partial);
    QFETCH(bool, explicitDescriptor);
    QFETCH(bool, withValidity);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const std::array<float, 4> z{1, 2, 3, 4};
    const std::array<double, 4> control{1.25, 0.0, std::numeric_limits<double>::quiet_NaN(), 3.5};
    const std::array<std::uint8_t, 4> validity{1, 0, 1, 1};
    // Measured zero, an observed but independently invalid code, and a large valid code.
    const std::int64_t largest = (std::int64_t{1} << (bits - (signedSamples ? 1 : 0))) - 1;
    const std::array<std::int64_t, 4> values{0, signedSamples ? -2 : 2,
        signedSamples ? -largest : largest, largest};
    const int containerBits = bits <= 8 ? 8 : bits <= 16 ? 16 : bits <= 32 ? 32 : 64;
    GraphicsFrameBuilder builder;
    const auto range = builder.addRange("range", 2, 2);
    range->xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.addZ(z.data());
    range.addConfidence(control.data());

    GraphicsSampleComponentLayout layout;
    layout.extent = GraphicsSampleExtent{2U, 2U};
    layout.parts.resize(1U);
    auto& channel = layout.channels.emplace_back();
    channel.type = signedSamples ? GraphicsSampleType::Signed : GraphicsSampleType::Unsigned;
    channel.bits = static_cast<std::uint8_t>(bits);
    channel.position.emplace();
    channel.position->groupStepBits = static_cast<std::uint64_t>(containerBits);
    channel.position->rowStepBits = containerBits * 2;
    channel.position->wordBits = static_cast<std::uint8_t>(containerBits);
    channel.position->byteOrder = graphics_channel_detail::littleEndianHost()
        ? GraphicsSampleByteOrder::LittleEndian : GraphicsSampleByteOrder::BigEndian;
    // The producer's received bytes stay alive through publish().
    std::array<std::uint8_t, sizeof(std::uint64_t) * 4U> bytes{};
    const auto add = [&](auto zero) {
        using Sample = decltype(zero);
        std::array<Sample, 4> stored{};
        std::transform(values.begin(), values.end(), stored.begin(), [](const auto value) { return static_cast<Sample>(value); });
        const std::size_t receivedBytes = (partial ? 3U : 4U) * sizeof(Sample);
        std::memcpy(bytes.data(), stored.data(), receivedBytes);
        return builder.addSourceComponent("width", layout, {{bytes.data(), receivedBytes}}).channel(0U);
    };
    ScalarField& field = range->scalarFields.emplace_back();
    field.name = "Width";
    // An explicitly declared precision may differ from the channel's significant bits.
    field.descriptor = {"native.width", "Width", "", MeasurementValueDomain::Native,
                        MeasurementSampleKind::GridSample, static_cast<std::uint8_t>(explicitDescriptor ? bits - 1 : 0)};
    if (signedSamples)
        field.values.samples = containerBits == 8 ? add(std::int8_t{}) : containerBits == 16 ? add(std::int16_t{})
            : containerBits == 32 ? add(std::int32_t{}) : add(std::int64_t{});
    else
        field.values.samples = containerBits == 8 ? add(std::uint8_t{}) : containerBits == 16 ? add(std::uint16_t{})
            : containerBits == 32 ? add(std::uint32_t{}) : add(std::uint64_t{});
    if (withValidity) range.addValidity(field.values, validity.data());
    range->intensity = field.values;
    range->intensityField = {"native.intensity", "Intensity", "", MeasurementValueDomain::Native,
                            MeasurementSampleKind::GridSample, 0};
    const auto published = builder.publish();
    QVERIFY2(published, published.reason().c_str());
    const GraphicsFrame& original = published.value();
    const ScalarField& originalField = original.firstRange()->payload.scalarFields.front();
    const auto before = original.read(originalField.values);
    QVERIFY2(before.samples(), before.samples().problem());
    QCOMPARE(before.samples().channel().bits, static_cast<std::uint8_t>(bits));
    QCOMPARE(before.samples().isComplete(), !partial);
    for (int index = 0; index < (partial ? 3 : 4); ++index)
        QVERIFY(before.samples().exactValue(index % 2, index / 2) == GraphicsNumber(values[std::size_t(index)]));

    const QString path = directory.filePath("range." + extension);
    const auto saved = extension == "vti" ? GraphicsSceneFileIO::saveVti(original, path)
                                         : GraphicsSceneFileIO::saveVts(original, path);
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    const RangeFrame& reopened = loaded.frame.firstRange()->payload;
    QCOMPARE(reopened.scalarFields.size(), std::size_t{1});
    const ScalarField& afterField = reopened.scalarFields.front();
    QCOMPARE(afterField.name, originalField.name);
    const auto after = loaded.frame.read(afterField.values);
    QVERIFY(after.samples());
    QCOMPARE(after.samples().channel().type, before.samples().channel().type);
    QCOMPARE(int(after.samples().channel().bits), bits);
    QCOMPARE(int(after.samples().channel().position->wordBits), containerBits);
    QCOMPARE(afterField.descriptor.bitsPerSample, originalField.descriptor.bitsPerSample);
    QVERIFY(sameMeasurementNumericIdentity(measurementFieldIdentity(original, originalField.values, originalField.descriptor),
        measurementFieldIdentity(loaded.frame, afterField.values, afterField.descriptor)));
    const auto intensity = loaded.frame.read(reopened.intensity);
    QCOMPARE(int(intensity.samples().channel().bits), bits);
    QCOMPARE(int(intensity.samples().channel().position->wordBits), containerBits);
    QCOMPARE(reopened.intensityField.bitsPerSample, original.firstRange()->payload.intensityField.bitsPerSample);
    QVERIFY(sameMeasurementNumericIdentity(
        measurementFieldIdentity(original, original.firstRange()->payload.intensity, original.firstRange()->payload.intensityField),
        measurementFieldIdentity(loaded.frame, reopened.intensity, reopened.intensityField)));
    if (bits > 32)
    {
        std::array<double, 2> beforeRow{}, afterRow{};
        QVERIFY(before.samples().readRow(0, 0, beforeRow.data(), 2));
        QVERIFY(after.samples().readRow(0, 0, afterRow.data(), 2));
        QCOMPARE(beforeRow, afterRow);
        QVERIFY(before.samples().readRow(1, 0, beforeRow.data(), 2));
        QVERIFY(after.samples().readRow(1, 0, afterRow.data(), 2));
        if (partial)
        {
            QCOMPARE(afterRow[0], beforeRow[0]);
            QVERIFY(std::isnan(beforeRow[1]));
            QCOMPARE(afterRow[1], 0.0); // VTK placeholder, masked out below.
        }
        else QCOMPARE(beforeRow, afterRow);
    }

    int beforeValid = 0, afterValid = 0;
    for (int index = 0; index < 4; ++index)
    {
        const int x = index % 2, y = index / 2;
        const auto expected = before.physical(x, y);
        const auto actual = after.physical(x, y);
        QCOMPARE(actual, expected);
        QCOMPARE(intensity.physical(x, y), expected);
        if (expected) ++beforeValid;
        if (actual) ++afterValid;
        if (!partial || index != 3)
        {
            QVERIFY(before.samples().exactValue(x, y) == GraphicsNumber(values[std::size_t(index)]));
            QVERIFY(after.samples().exactValue(x, y) == before.samples().exactValue(x, y));
        }
    }
    QCOMPARE(beforeValid, (partial ? 3 : 4) - (withValidity ? 1 : 0));
    QCOMPARE(afterValid, beforeValid);
    QVERIFY(after.physical(0, 0) == 0.0);
    if (partial)
    {
        QVERIFY(!before.samples().exactValue(1, 1));
        QVERIFY(after.samples().exactValue(1, 1) == GraphicsNumber(0));
        QVERIFY(!after.physical(1, 1));
    }
    const auto floating = loaded.frame.read(reopened.confidence);
    QCOMPARE(floating.samples().channel().type, GraphicsSampleType::Float);
    QCOMPARE(int(floating.samples().channel().bits), 64);
    QVERIFY(floating.physical(0, 0) == 1.25 && !floating.physical(0, 1));
    QVERIFY(floating.physical(1, 0) == 0.0 && floating.physical(1, 1) == 3.5);
}

void GraphicsSceneFileLoaderTests::integersThatDoubleRoundsSurviveFiles()
{
    constexpr auto kLargest = (std::numeric_limits<std::uint64_t>::max)();
    constexpr auto kLeast = (std::numeric_limits<std::int64_t>::min)();
    const std::array<std::uint64_t, 4> counts{kLargest, kLargest - 1U, 9007199254740993U, 0U};
    const std::array<std::int64_t, 4> offsets{kLeast, kLeast + 1, -9007199254740993, 9007199254740993};
    const std::array<float, 4> z{1, 2, 3, 4};
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    GraphicsFrameBuilder builder;
    const auto range = builder.addRange("range", 2, 2);
    range->xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range->intensity.invalidValue = kLargest;
    range->confidence.invalidValue = kLeast;
    range.addZ(z.data());
    range.addIntensity(counts.data());
    range.addConfidence(offsets.data());
    const auto published = builder.publish();
    QVERIFY(published);
    for (const auto& saved : {GraphicsSceneFileIO::saveVti(published.value(), directory.filePath("range.vti")),
                              GraphicsSceneFileIO::saveVts(published.value(), directory.filePath("range.vts")),
                              GraphicsSceneFileIO::saveGraphicsFrame(published.value(), directory.filePath("range.gfd"))})
    {
        QVERIFY2(saved.success, qPrintable(saved.error));
        const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        const RangeFrame& frame = loaded.frame.firstRange()->payload;
        QVERIFY(frame.intensity.invalidValue == kLargest && frame.confidence.invalidValue == kLeast);
        std::array<std::uint64_t, 4> readCounts{};
        std::array<std::int64_t, 4> readOffsets{};
        for (int row = 0; row < 2; ++row)
        {
            QVERIFY(loaded.frame.read(frame.intensity.samples).readRow(row, 0, readCounts.data() + row * 2, 2));
            QVERIFY(loaded.frame.read(frame.confidence.samples).readRow(row, 0, readOffsets.data() + row * 2, 2));
        }
        QCOMPARE(readCounts, counts);
        QCOMPARE(readOffsets, offsets);
        QVERIFY(!loaded.frame.read(frame.intensity).physical(0, 0) && loaded.frame.read(frame.intensity).physical(1, 0));
        QVERIFY(!loaded.frame.read(frame.confidence).physical(0, 0) && loaded.frame.read(frame.confidence).physical(1, 0));
    }

    GraphicsFrameBuilder points;
    const std::array<double, 12> xyz{0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 1};
    const auto cloud = points.addPointCloud("cloud", 4);
    cloud.addXyz(xyz.data());
    cloud.addScalarField("counts", counts.data());
    cloud.addScalarField("offsets", offsets.data());
    const auto publishedCloud = points.publish();
    QVERIFY(publishedCloud);
    const auto saved = GraphicsSceneFileIO::saveVtp(publishedCloud.value(), directory.filePath("cloud.vtp"),
                                                    GraphicsDisplayMode::PointCloud3D);
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    const auto& fields = loaded.frame.firstPointCloud()->payload.scalarFields;
    QCOMPARE(fields.size(), std::size_t(2));
    std::array<std::uint64_t, 4> readCounts{};
    std::array<std::int64_t, 4> readOffsets{};
    QVERIFY(loaded.frame.read(fields[0].values.samples).readRow(0, 0, readCounts.data(), 4));
    QVERIFY(loaded.frame.read(fields[1].values.samples).readRow(0, 0, readOffsets.data(), 4));
    QCOMPARE(readCounts, counts);
    QCOMPARE(readOffsets, offsets);

    // A transfer that ended early: the array has no number for "missing", so the validity tells it.
    GraphicsSampleComponentLayout layout;
    layout.extent = GraphicsSampleExtent{2U, 2U};
    layout.parts.resize(1U);
    auto& channel = layout.channels.emplace_back();
    channel.type = GraphicsSampleType::Unsigned;
    channel.bits = 64U;
    channel.position.emplace();
    channel.position->groupStepBits = 64U;
    channel.position->rowStepBits = 128;
    GraphicsFrameBuilder cut;
    const auto partial = cut.addRange("range", 2, 2);
    partial->xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    partial.addZ(z.data());
    (void)cut.addSourceComponent("counts", layout, {{reinterpret_cast<const std::uint8_t*>(counts.data()), 24U}});
    partial->intensity.samples = {"counts", 0U};
    const auto publishedCut = cut.publish();
    QVERIFY(publishedCut);
    const auto savedCut = GraphicsSceneFileIO::saveVti(publishedCut.value(), directory.filePath("cut.vti"));
    QVERIFY2(savedCut.success, qPrintable(savedCut.error));
    const auto loadedCut = GraphicsSceneFileLoader::load(savedCut.filePath, GraphicsFrameContext::local());
    QVERIFY2(loadedCut.succeeded(), qPrintable(loadedCut.diagnostic));
    const auto intensity = loadedCut.frame.read(loadedCut.frame.firstRange()->payload.intensity);
    QVERIFY(intensity.samples().exactValue(1, 0) == GraphicsNumber(kLargest - 1U));
    QVERIFY(intensity.physical(0, 1) && !intensity.physical(1, 1));
}

void GraphicsSceneFileLoaderTests::integersThatAFileCannotHoldAreRefused()
{
    constexpr std::uint64_t kExact = std::uint64_t{1U} << 60U;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const std::array<double, 9> xyz{0, 0, 0, 1, 0, 0, 0, 1, 0};
    const auto save = [&](const std::array<std::uint64_t, 3>& counts, const std::optional<GraphicsNumber> invalid, const bool ply) {
        GraphicsFrameBuilder builder;
        const auto cloud = builder.addPointCloud("cloud", 3);
        cloud.addXyz(xyz.data());
        cloud.addScalarField("counts", counts.data());
        cloud->scalarFields[0].values.invalidValue = invalid;
        const auto frame = builder.publish();
        return ply ? GraphicsSceneFileIO::savePly(frame.value(), directory.filePath("cloud.ply"), GraphicsDisplayMode::PointCloud3D)
                   : GraphicsSceneFileIO::saveVtp(frame.value(), directory.filePath("cloud.vtp"), GraphicsDisplayMode::PointCloud3D);
    };
    // PLY has double: enough for some of these integers.
    const auto exact = save({kExact, 1U, 0U}, std::nullopt, true);
    QVERIFY2(exact.success, qPrintable(exact.error));
    const auto loaded = GraphicsSceneFileLoader::load(exact.filePath, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    const auto values = loaded.frame.read(loaded.frame.firstPointCloud()->payload.scalarFields[0].values);
    QVERIFY(values.physical(0, 0) == static_cast<double>(kExact) && values.physical(1, 0) == 1.0);
    const auto rounded = save({kExact + 1U, 1U, 0U}, std::nullopt, true);
    QVERIFY(!rounded.success && rounded.error.contains("GFD"));
    // The invalid value itself is not written.
    QVERIFY(save({kExact + 1U, 1U, 0U}, GraphicsNumber(kExact + 1U), true).success);
    // VTP has the integers, but no way to say that one of them is invalid.
    QVERIFY(save({kExact + 1U, 1U, 0U}, std::nullopt, false).success);
    QVERIFY(save({kExact, 1U, 0U}, GraphicsNumber(1U), false).success);
    const auto invalid = save({kExact + 1U, 1U, 0U}, GraphicsNumber(1U), false);
    QVERIFY(!invalid.success && invalid.error.contains("GFD"));

    // Points of a Range have its other measurements in their own type. Only PLY cannot store every integer of 64 bits.
    const std::array<float, 4> z{1, 2, 3, 4};
    std::array<std::uint64_t, 4> confidence{kExact, 0U, 1U, 2U};
    for (const bool isExact : {true, false})
    {
        confidence[1] = isExact ? 0U : kExact + 1U;
        GraphicsFrameBuilder builder;
        const auto range = builder.addRange("range", 2, 2);
        range->xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.addZ(z.data());
        range.addConfidence(confidence.data());
        const auto frame = builder.publish();
        QVERIFY(frame);
        for (const auto mode : {GraphicsDisplayMode::PointCloud3D, GraphicsDisplayMode::Surface3D})
        {
            QCOMPARE(GraphicsSceneFileIO::savePly(frame.value(), directory.filePath("range.ply"), mode).success, isExact);
            QVERIFY(GraphicsSceneFileIO::saveVtp(frame.value(), directory.filePath("range.vtp"), mode).success);
        }
    }
}

void GraphicsSceneFileLoaderTests::coordinatesThatDoubleRoundsAreRefused()
{
    constexpr std::int64_t kRounded = 9007199254740993;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString ply = directory.filePath("points.ply"), vtp = directory.filePath("points.vtp");
    const QString plyError = QStringLiteral("PLY cannot hold all 64-bit integers of this data. Save as GFD instead.");
    const QString vtpError = QStringLiteral("These 64-bit integers cannot be preserved in VTP. Save as GFD instead.");
    const auto compareRefusal = [](const GraphicsFileSaveResult& saved, const QString& path, const QString& error) {
        QVERIFY(!saved.success);
        QCOMPARE(saved.error, error);
        QVERIFY(!QFileInfo::exists(path));
    };
    const auto readBack = [&](const GraphicsFrame& frame) {
        const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(frame, directory.filePath("exact.gfd"));
        return saved.success ? GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local()).frame : GraphicsFrame();
    };

    // One coordinate of one point is enough, on every axis, for a cloud and for a surface.
    for (const bool isSurface : {false, true})
        for (int axis = 0; axis < 3; ++axis)
            for (const std::int64_t value : {kRounded, kRounded - 1})
            {
                std::array<std::int64_t, 9> xyz{0, 0, 0, 5, 0, 0, 0, 5, 0};
                xyz[3U + static_cast<std::size_t>(axis)] = value;
                const std::array<std::uint32_t, 3> triangle{0U, 1U, 2U};
                GraphicsFrameBuilder builder;
                if (isSurface)
                {
                    const auto surface = builder.addSurface("points", 3, 1);
                    surface.addXyz(xyz.data());
                    surface.addTriangles(triangle.data());
                }
                else builder.addPointCloud("points", 3).addXyz(xyz.data());
                const auto frame = builder.publish();
                QVERIFY(frame);
                const auto mode = isSurface ? GraphicsDisplayMode::Surface3D : GraphicsDisplayMode::PointCloud3D;
                const auto savedPly = GraphicsSceneFileIO::savePly(frame.value(), ply, mode);
                const auto savedVtp = GraphicsSceneFileIO::saveVtp(frame.value(), vtp, mode);
                if (value != kRounded)
                {
                    QVERIFY2(savedPly.success, qPrintable(savedPly.error));
                    QVERIFY2(savedVtp.success, qPrintable(savedVtp.error));
                    QVERIFY(QFile::remove(ply) && QFile::remove(vtp));
                    continue;
                }
                compareRefusal(savedPly, ply, plyError);
                compareRefusal(savedVtp, vtp, vtpError);
                const GraphicsFrame exact = readBack(frame.value());
                QVERIFY(exact.hasResources());
                const GraphicsPointSet& points = isSurface
                    ? static_cast<const GraphicsPointSet&>(exact.firstSurface()->payload) : exact.firstPointCloud()->payload;
                const GraphicsField& field = axis == 0 ? points.x : axis == 1 ? points.y : points.z;
                QVERIFY(exact.read(field.samples).exactValue(1, 0) == GraphicsNumber(kRounded)
                        || exact.read(field.samples).exactValue(0, 1) == GraphicsNumber(kRounded));
            }

    // The files that a Range becomes. VTS has an array for the stored heights, but not for X and Y.
    for (int axis = 0; axis < 3; ++axis)
    {
        std::array<std::int64_t, 4> x{0, 1, 0, 1}, y{0, 0, 1, 1}, z{1, 2, 3, 4};
        (axis == 0 ? x : axis == 1 ? y : z)[3] = kRounded;
        GraphicsFrameBuilder builder;
        const auto range = builder.addRange("range", 2, 2);
        range.addZ(z.data());
        range.addX(x.data());
        range.addY(y.data());
        const auto frame = builder.publish();
        QVERIFY(frame);
        compareRefusal(GraphicsSceneFileIO::savePly(frame.value(), ply), ply, plyError);
        compareRefusal(GraphicsSceneFileIO::saveVtp(frame.value(), vtp, GraphicsDisplayMode::PointCloud3D), vtp, vtpError);
        const QString vts = directory.filePath("range.vts");
        const auto saved = GraphicsSceneFileIO::saveVts(frame.value(), vts);
        if (axis != 2)
            compareRefusal(saved, vts,
                           QStringLiteral("These 64-bit coordinates cannot be preserved in VTS. Save as GFD instead."));
        else
        {
            QVERIFY2(saved.success, qPrintable(saved.error));
            const auto loaded = GraphicsSceneFileLoader::load(vts, GraphicsFrameContext::local());
            QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
            QVERIFY(loaded.frame.read(loaded.frame.firstRange()->payload.z.samples).exactValue(1, 1) == GraphicsNumber(kRounded));
        }
        const GraphicsFrame exact = readBack(frame.value());
        QVERIFY(exact.hasResources());
        const RangeFrame& payload = exact.firstRange()->payload;
        QVERIFY(exact.read((axis == 0 ? payload.x : axis == 1 ? payload.y : payload.z).samples).exactValue(1, 1)
                == GraphicsNumber(kRounded));
    }
}

void GraphicsSceneFileLoaderTests::imagesOfWideIntegersKeepTheirNumbers()
{
    constexpr auto kLargest = (std::numeric_limits<std::uint64_t>::max)();
    constexpr auto kLeast = (std::numeric_limits<std::int64_t>::min)();
    const auto u = sampleBytes<std::uint64_t>({kLargest, kLargest - 1U, 9007199254740993U, 0U});
    const auto i = sampleBytes<std::int64_t>({kLeast, kLeast + 1, -1, 9007199254740993});
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    for (const bool bigEndian : {false, true})
    {
        const QString path = directory.filePath(bigEndian ? "big.tif" : "little.tif");
        QVERIFY(writeScalarTiff(path, {u, i}, {64, 64}, {1, 2}, 1, bigEndian));
        const auto loaded = GraphicsInputFileLoader::loadFrame(path, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        for (const int page : {0, 1})
        {
            const auto image = imageHandle(loaded.frame, static_cast<std::size_t>(page));
            const bool isSigned = page == 1;
            QCOMPARE(imageFormat(image), isSigned ? GraphicsPixelFormat::Data64s : GraphicsPixelFormat::Data64);
            const auto saved = GraphicsImageFileWriter::saveImage(image, directory.filePath("saved.tif"));
            QVERIFY2(saved.success, qPrintable(saved.error));
            const auto again = GraphicsInputFileLoader::loadFrame(saved.filePath, GraphicsFrameContext::local());
            QVERIFY2(again.succeeded(), qPrintable(again.diagnostic));
            QCOMPARE(imageFormat(imageHandle(again.frame)), imageFormat(image));
            QCOMPARE(QByteArray(reinterpret_cast<const char*>(imageBytes(again.frame).data()), 32), isSigned ? i : u);

            // The readout has every digit; the display is content with the nearest double.
            const auto plan = ImageDisplayPlan::resolve(image, {});
            const auto text = [&](const int x) { return ImageHoverSampler::nativeHoverText(image, plan, QPoint(x, 0)); };
            QVERIFY2(text(0).contains(isSigned ? "-9223372036854775808" : "18446744073709551615"), qPrintable(text(0)));
            QVERIFY2(text(1).contains(isSigned ? "-9223372036854775807" : "18446744073709551614"), qPrintable(text(1)));
            QImage buffer;
            const auto display = NativeImageConversion::convertGraphicsImageToQImage(
                NativeImageConversion::displayableImage(image), buffer, QSize());
            QCOMPARE(display.pixelColor(isSigned ? 3 : 0, 0).value(), 255);
            QCOMPARE(display.pixelColor(isSigned ? 0 : 3, 0).value(), 0);
        }
    }
    // White is zero in this file; larger numbers are brighter in a frame.
    const QString white = directory.filePath("white.tif");
    QVERIFY(writeScalarTiff(white, {u}, {64}, {1}, 1, false, {0}));
    const auto inverted = GraphicsInputFileLoader::loadFrame(white, GraphicsFrameContext::local());
    QVERIFY2(inverted.succeeded(), qPrintable(inverted.diagnostic));
    QCOMPARE(QByteArray(reinterpret_cast<const char*>(imageBytes(inverted.frame).data()), 32),
             sampleBytes<std::uint64_t>({0U, 1U, kLargest - 9007199254740993U, kLargest}));
}

void GraphicsSceneFileLoaderTests::coverageOfAnEditedImageSurvivesAFile()
{
    using State=GraphicsRasterSampleCoverage;
    const std::vector<GraphicsRasterCoverageRegion> regions{{0,0,1,2,State::Measured},{1,0,1,2,State::Unavailable}};
    const std::array<std::uint8_t,6> pixels{1,2,3,4,5,6};
    GraphicsFrameBuilder first;
    first.addImage("camera",GraphicsImageSource{pixels.data(),3,2,GraphicsPixelFormat::Mono8});
    auto reported=first.publish(); QVERIFY(reported);
    GraphicsFrameBuilder builder(reported.value());
    builder.image("camera").descriptor().rasterCoverage=GraphicsRasterCoverageReport{std::nullopt,regions};
    const auto original=builder.publish(); QVERIFY(original);
    GraphicsFrameBuilder edit(original.value());
    edit.edit<std::uint8_t>(original.value().firstImage()->payload).data()[0]=9;
    const auto edited=edit.publish(); QVERIFY(edited);

    QTemporaryDir directory; const QString path=directory.filePath("edited.gfd");
    const auto saved=GraphicsSceneFileIO::saveGraphicsFrame(edited.value(),path); QVERIFY2(saved.success,qPrintable(saved.error));
    const auto loaded=GraphicsSceneFileLoader::load(path,GraphicsFrameContext::local()); QVERIFY2(loaded.succeeded(),qPrintable(loaded.diagnostic));
    const auto coverage=loaded.frame.imageRasterCoverage("camera"); QVERIFY(coverage);
    QCOMPARE(coverage->resourceId,std::string_view("camera"));
    QCOMPARE(graphicsRasterCoverageAt(coverage->report->coverage,0,1),State::Measured);
    QCOMPARE(graphicsRasterCoverageAt(coverage->report->coverage,1,1),State::Unavailable);
    QCOMPARE(graphicsRasterCoverageAt(coverage->report->coverage,2,1),State::Unknown);
    QCOMPARE(graphicsImageScalarAt(imageHandle(loaded.frame),0,0),9.0);
}

void GraphicsSceneFileLoaderTests::pngNativeColorDepthSurvivesFileOpen_data()
{
    QTest::addColumn<QImage::Format>("format");
    QTest::newRow("rgb16") << QImage::Format_RGBX64;
    QTest::newRow("rgba16") << QImage::Format_RGBA64;
    QTest::newRow("rgb8") << QImage::Format_RGB888;
    QTest::newRow("rgba8") << QImage::Format_RGBA8888;
    QTest::newRow("mono8") << QImage::Format_Grayscale8;
    QTest::newRow("mono16") << QImage::Format_Grayscale16;
}

void GraphicsSceneFileLoaderTests::pngNativeColorDepthSurvivesFileOpen()
{
    QFETCH(QImage::Format, format);
    const bool wide = format == QImage::Format_RGBX64 || format == QImage::Format_RGBA64
        || format == QImage::Format_Grayscale16;
    const bool mono = format == QImage::Format_Grayscale8 || format == QImage::Format_Grayscale16;
    const bool alpha = format == QImage::Format_RGBA64 || format == QImage::Format_RGBA8888;
    const int componentBits = wide ? 16 : 8;
    const std::array<std::array<unsigned, 4>, 2> values = wide
        ? std::array<std::array<unsigned, 4>, 2>{{{0x1234, 0x3456, 0x789a, 0x4123}, {0x1235, 0x3457, 0x789b, 0x4124}}}
        : std::array<std::array<unsigned, 4>, 2>{{{17, 34, 51, 85}, {18, 35, 52, 86}}};
    QImage image(2, 1, format);
    for (int x = 0; x < 2; ++x)
    {
        const auto& value = values[x];
        if (mono && wide) reinterpret_cast<std::uint16_t*>(image.scanLine(0))[x] = static_cast<std::uint16_t>(value[0]);
        else if (mono) image.scanLine(0)[x] = static_cast<unsigned char>(value[0]);
        else if (wide) reinterpret_cast<QRgba64*>(image.scanLine(0))[x] = QRgba64::fromRgba64(value[0], value[1],
            value[2], alpha ? value[3] : 65535);
        else image.setPixelColor(x, 0, QColor(value[0], value[1], value[2], alpha ? value[3] : 255));
    }
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("native.png"));
    QVERIFY(image.save(path, "PNG"));
    const auto check = [&](const GraphicsFrame& frame) {
        QVERIFY(frame.firstImage());
        const auto handle = imageHandle(frame);
        const GraphicsImageReader reader(handle);
        QCOMPARE(reader.info.componentBits, componentBits);
        if (wide && !mono) QCOMPARE(imageFormat(handle), alpha ? GraphicsPixelFormat::RGBa16 : GraphicsPixelFormat::RGB16);
        if (mono) QCOMPARE(imageFormat(handle), wide ? GraphicsPixelFormat::Mono16 : GraphicsPixelFormat::Mono8);
        if (alpha) QVERIFY(reader.info.alpha);
        if (wide && !alpha && !mono) QVERIFY(!reader.info.alpha && !handle->channels[3]);
        const int channelCount = mono ? 1 : alpha ? 4 : 3;
        for (int channel = 0; channel < channelCount; ++channel)
        {
            const auto samples = frame.read(handle->channels[channel]);
            QCOMPARE(samples.channel().type, GraphicsSampleType::Unsigned);
            QCOMPARE(samples.channel().bits, static_cast<std::uint16_t>(componentBits));
            for (int x = 0; x < 2; ++x)
                QVERIFY(samples.exactValue(x, 0) == GraphicsNumber(values[x][channel]));
        }
    };
    auto context = GraphicsFrameContext::local();
    const auto scene = configuredGraphicsViewerFileService()->load(path, context);
    QVERIFY2(scene.succeeded(), qPrintable(scene.diagnostic));
    QCOMPARE(scene.sources.size(), std::size_t(1));
    const auto& frame = *scene.sources.front().root;
    check(frame);
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(frame, directory.filePath(QStringLiteral("native.gfd")));
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto reopened = GraphicsSceneFileLoader::load(saved.filePath, context);
    QVERIFY2(reopened.succeeded(), qPrintable(reopened.diagnostic));
    check(reopened.frame);
    if (format == QImage::Format_RGBA64)
    {
        const auto premultiplied = image.convertToFormat(QImage::Format_RGBA64_Premultiplied);
        const auto straight = premultiplied.convertToFormat(QImage::Format_RGBA64);
        GraphicsFrameAssembler builder(context);
        auto native = graphicsImageFromQImage(builder, premultiplied);
        QVERIFY(native);
        addGraphicsImage(builder, "image", std::move(native).value(), "Image");
        const auto published = std::move(builder).publish();
        QVERIFY(published);
        const auto handle = imageHandle(published.value());
        QCOMPARE(imageFormat(handle), GraphicsPixelFormat::RGBa16);
        for (int x = 0; x < 2; ++x)
        {
            const QRgba64 expected = reinterpret_cast<const QRgba64*>(straight.constScanLine(0))[x];
            const std::array<std::uint16_t, 4> expectedCodes{expected.red(), expected.green(), expected.blue(), expected.alpha()};
            for (int c = 0; c < 4; ++c)
                QVERIFY(published.value().read(handle->channels[c]).exactValue(x, 0) == GraphicsNumber(expectedCodes[c]));
        }
    }
}

void GraphicsSceneFileLoaderTests::pnmColorSaveOpensWithoutChangingDepthImport()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto binaryPath = directory.filePath(QStringLiteral("color.pnm"));
    const auto asciiPath = directory.filePath(QStringLiteral("ascii.pnm"));
    const auto depthPath = directory.filePath(QStringLiteral("depth.pnm"));
    const auto wideAsciiPath = directory.filePath(QStringLiteral("wide-ascii.pnm"));
    const auto wideBinaryPath = directory.filePath(QStringLiteral("wide-binary.pnm"));
    const auto otherMaxPath = directory.filePath(QStringLiteral("other-max.pnm"));
    QImage image(2, 1, QImage::Format_RGB888);
    image.setPixelColor(0, 0, QColor(17, 34, 51));
    image.setPixelColor(1, 0, QColor(128, 63, 4));
    const auto saved = GraphicsImageFileWriter::saveImage(image, binaryPath);
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto write = [](const QString& path, const QByteArray& bytes) {
        QFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
    };
    QVERIFY(write(asciiPath, QByteArray("P3\n2 1\n255\n17 34 51 128 63 4\n")));
    QVERIFY(write(depthPath, QByteArray("P5\n2 1\n255\n") + QByteArray::fromHex("113f")));
    QVERIFY(write(wideAsciiPath, QByteArray("P3\n2 1\n65535\n4660 13398 30874 4661 13399 30875\n")));
    QVERIFY(write(wideBinaryPath, QByteArray("P6\n2 1\n65535\n") + QByteArray::fromHex("12343456789a12353457789b")));
    QVERIFY(write(otherMaxPath, QByteArray("P3\n2 1\n100\n17 34 51 95 63 4\n")));
    auto context = GraphicsFrameContext::local();
    const auto* service = configuredGraphicsViewerFileService();
    for (const auto& path : {saved.filePath, asciiPath})
    {
        const auto scene = service->load(path, context);
        QVERIFY2(scene.succeeded(), qPrintable(scene.diagnostic));
        QCOMPARE(scene.sources.size(), std::size_t(1));
        const auto& frame = *scene.sources.front().root;
        QVERIFY(frame.firstImage() && !frame.firstRange());
        const auto handle = imageHandle(frame);
        QImage buffer;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(handle, buffer, QSize{}, 1);
        QCOMPARE(raster.pixelColor(0, 0), image.pixelColor(0, 0));
        QCOMPARE(raster.pixelColor(1, 0), image.pixelColor(1, 0));
        // Explicit scene/depth import still refuses color PNM.
        QVERIFY(!GraphicsSceneFileLoader::load(path, context).succeeded());
    }
    for (const auto& path : {wideAsciiPath, wideBinaryPath, otherMaxPath})
    {
        const auto scene = service->load(path, context);
        QVERIFY(!scene.succeeded());
        QVERIFY2(scene.diagnostic.contains(QStringLiteral("maxval 255")), qPrintable(scene.diagnostic));
        QVERIFY(scene.diagnostic.contains(QStringLiteral("No lossy conversion")));
    }
    const auto depth = service->load(depthPath, context);
    QVERIFY2(depth.succeeded(), qPrintable(depth.diagnostic));
    const auto& frame = *depth.sources.front().root;
    QVERIFY(frame.firstRange() && !frame.firstImage());
    const auto z = frame.read(frame.firstRange()->payload.z);
    QCOMPARE(z.samples().exactValue(0, 0), std::optional(GraphicsNumber(17)));
    QCOMPARE(z.samples().exactValue(1, 0), std::optional(GraphicsNumber(63)));
}

void GraphicsSceneFileLoaderTests::tiffAssociatedAlphaMatchesStraightColor_data()
{
    QTest::addColumn<bool>("wide");
    QTest::addColumn<bool>("tiled");
    QTest::addColumn<bool>("separate");
    QTest::addColumn<bool>("gray");
    QTest::addColumn<bool>("rightToLeft");
    QTest::newRow("rgba8-strip") << false << false << false << false << false;
    QTest::newRow("rgba8-tile") << false << true << false << false << false;
    QTest::newRow("rgba16-strip-big-endian") << true << false << false << false << false;
    QTest::newRow("rgba16-planar-big-endian") << true << false << true << false << false;
    QTest::newRow("rgba16-tile-big-endian") << true << true << false << false << false;
    QTest::newRow("gray8-strip") << false << false << false << true << false;
    QTest::newRow("gray8-tile") << false << true << false << true << false;
    QTest::newRow("gray8-separate-strip") << false << false << true << true << false;
    QTest::newRow("gray8-separate-tile") << false << true << true << true << false;
    QTest::newRow("gray8-separate-strip-right-to-left") << false << false << true << true << true;
    QTest::newRow("gray8-separate-tile-right-to-left") << false << true << true << true << true;
    QTest::newRow("gray8-strip-right-to-left") << false << false << false << true << true;
    QTest::newRow("gray8-tile-right-to-left") << false << true << false << true << true;
}

void GraphicsSceneFileLoaderTests::tiffAssociatedAlphaMatchesStraightColor()
{
    QFETCH(bool, wide);
    QFETCH(bool, tiled);
    QFETCH(bool, separate);
    QFETCH(bool, gray);
    QFETCH(bool, rightToLeft);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto straightPath = directory.filePath(QStringLiteral("straight.tiff"));
    const auto associatedPath = directory.filePath(QStringLiteral("associated.tiff"));
    if (gray)
    {
        // Exact representable straight/associated shades, plus opaque and transparent samples.
        std::array<uint8_t, 12> straightRow{204, 85, 93, 255, 57, 0};
        std::array<uint8_t, 12> associatedRow{68, 85, 93, 255, 0, 0};
        const auto orientation = rightToLeft ? ORIENTATION_TOPRIGHT : ORIENTATION_TOPLEFT;
        if (rightToLeft) {
            std::swap_ranges(straightRow.begin(), straightRow.begin() + 2, straightRow.begin() + 4);
            std::swap_ranges(associatedRow.begin(), associatedRow.begin() + 2, associatedRow.begin() + 4);
        }
        QVERIFY(writeColorTiff<uint8_t>(straightPath, straightRow,
                           EXTRASAMPLE_UNASSALPHA, tiled, separate, PHOTOMETRIC_MINISBLACK, orientation));
        QVERIFY(writeColorTiff<uint8_t>(associatedPath, associatedRow,
                           EXTRASAMPLE_ASSOCALPHA, tiled, separate, PHOTOMETRIC_MINISBLACK, orientation));
    }
    else if (wide)
    {
        QVERIFY(writeColorTiff<uint16_t>(straightPath, {60000, 27003, 1530, 21845,
                            65535, 23211, 40000, 65535, 999, 888, 777, 0}, EXTRASAMPLE_UNASSALPHA, tiled, separate));
        QVERIFY(writeColorTiff<uint16_t>(associatedPath, {20000, 9001, 510, 21845,
                            65535, 23211, 40000, 65535, 0, 0, 0, 0}, EXTRASAMPLE_ASSOCALPHA, tiled, separate));
    }
    else
    {
        QVERIFY(writeColorTiff<uint8_t>(straightPath, {240, 120, 60, 85, 255, 90, 157, 255, 44, 33, 22, 0},
                           EXTRASAMPLE_UNASSALPHA, tiled, separate));
        QVERIFY(writeColorTiff<uint8_t>(associatedPath, {80, 40, 20, 85, 255, 90, 157, 255, 0, 0, 0, 0},
                           EXTRASAMPLE_ASSOCALPHA, tiled, separate));
    }

    // Use the normal Viewer Open service and its native 2D raster conversion.
    auto context = GraphicsFrameContext::local();
    const auto* fileService = configuredGraphicsViewerFileService();
    const auto straight = fileService->load(straightPath, context);
    const auto associated = fileService->load(associatedPath, context);
    QVERIFY2(straight.succeeded(), qPrintable(straight.diagnostic));
    QVERIFY2(associated.succeeded(), qPrintable(associated.diagnostic));
    QCOMPARE(straight.sources.size(), std::size_t(1));
    QCOMPARE(associated.sources.size(), std::size_t(1));
    QCOMPARE(straight.sources[0].root->images().size(), std::size_t(1));
    QCOMPARE(associated.sources[0].root->images().size(), std::size_t(1));
    const GraphicsImageHandle straightHandle = imageHandle(*straight.sources[0].root);
    const GraphicsImageHandle associatedHandle = imageHandle(*associated.sources[0].root);
    const auto pixelFormat = wide ? GraphicsPixelFormat::RGBa16 : GraphicsPixelFormat::RGBa8;
    QCOMPARE(imageFormat(straightHandle), pixelFormat);
    QCOMPARE(imageFormat(associatedHandle), pixelFormat);
    const auto composite = [](const GraphicsImageHandle& image) {
        QImage buffer;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(image, buffer, QSize{}, 1);
        if (raster.isNull()) return QImage{};
        QImage result(raster.size(), QImage::Format_RGB32);
        result.fill(Qt::black);
        QPainter painter(&result);
        painter.drawImage(0, 0, raster);
        painter.end();
        return result;
    };
    const auto straightDisplay = composite(straightHandle);
    const auto associatedDisplay = composite(associatedHandle);
    QCOMPARE(straightDisplay.size(), QSize(3, 1));
    QCOMPARE(associatedDisplay.size(), QSize(3, 1));
    const QImage straightImage = GraphicsInputFileLoader::loadImage(straightPath);
    const QImage associatedImage = GraphicsInputFileLoader::loadImage(associatedPath);
    QCOMPARE(straightDisplay.pixelColor(0, 0), gray ? QColor(68, 68, 68)
                                              : wide ? QColor(78, 35, 2) : QColor(80, 40, 20));
    QCOMPARE(associatedDisplay.pixelColor(0, 0), straightDisplay.pixelColor(0, 0));
    QCOMPARE(associatedDisplay, straightDisplay);
    QCOMPARE(straightDisplay.pixelColor(2, 0), QColor(Qt::black));

    // The compatibility reader also provides straight samples, preserving 16-bit precision.
    const auto imageFormat = wide ? QImage::Format_RGBA64 : QImage::Format_RGBA8888;
    QCOMPARE(straightImage.format(), imageFormat);
    QCOMPARE(associatedImage.format(), imageFormat);
    const QRgba64 expected = gray ? QRgba64::fromRgba64(204 * 257, 204 * 257, 204 * 257, 85 * 257)
                                 : wide ? QRgba64::fromRgba64(60000, 27003, 1530, 21845)
                                 : QRgba64::fromRgba64(240 * 257, 120 * 257, 60 * 257, 85 * 257);
    const auto compareSample = [](QRgba64 actual, QRgba64 expected) {
        QCOMPARE(actual.red(), expected.red());
        QCOMPARE(actual.green(), expected.green());
        QCOMPARE(actual.blue(), expected.blue());
        QCOMPARE(actual.alpha(), expected.alpha());
    };
    const GraphicsImageReader straightReader(straightHandle);
    const GraphicsImageReader associatedReader(associatedHandle);
    if (gray) {
        QCOMPARE(straightReader.info.componentBits * straightReader.info.componentCount, 32);
        QCOMPARE(associatedReader.info.componentBits * associatedReader.info.componentCount, 32);
        QCOMPARE(straightReader.stride, 12);
        QCOMPARE(associatedReader.stride, 12);
        const std::array<uint8_t, 12> straightBytes{204, 204, 204, 85, 93, 93, 93, 255, 57, 57, 57, 0};
        const std::array<uint8_t, 12> associatedBytes{204, 204, 204, 85, 93, 93, 93, 255, 0, 0, 0, 0};
        QCOMPARE(imageBytes(straightHandle).size(), straightBytes.size());
        QCOMPARE(imageBytes(associatedHandle).size(), associatedBytes.size());
        QVERIFY(std::equal(straightBytes.begin(), straightBytes.end(), imageBytes(straightHandle).data()));
        QVERIFY(std::equal(associatedBytes.begin(), associatedBytes.end(), imageBytes(associatedHandle).data()));
        for (const auto* source : {&straightHandle, &associatedHandle}) {
            const auto plan = ImageDisplayPlan::resolve(*source, {});
            QCOMPARE(ImageHoverSampler::nativeHoverText(*source, plan, QPoint(0, 0)),
                     QStringLiteral("X0 Y0 | RGB 204 204 204"));
        }
    }
    compareSample(straightImage.pixelColor(0, 0).rgba64(), expected);
    compareSample(associatedImage.pixelColor(0, 0).rgba64(), expected);
    QCOMPARE(associatedImage.pixelColor(1, 0), straightImage.pixelColor(1, 0));
    compareSample(associatedImage.pixelColor(2, 0).rgba64(), QRgba64::fromRgba64(0, 0, 0, 0));
    compareSample(straightImage.pixelColor(2, 0).rgba64(), gray ? QRgba64::fromRgba64(57 * 257, 57 * 257, 57 * 257, 0)
                  : wide ? QRgba64::fromRgba64(999, 888, 777, 0)
                  : QRgba64::fromRgba64(44 * 257, 33 * 257, 22 * 257, 0));
}

void GraphicsSceneFileLoaderTests::tiffColorReadoutUsesSourceCodes_data()
{
    QTest::addColumn<bool>("wide");
    QTest::addColumn<bool>("alpha");
    QTest::newRow("rgb8") << false << false;
    QTest::newRow("rgba8") << false << true;
    QTest::newRow("rgb16") << true << false;
    QTest::newRow("rgba16") << true << true;
}

void GraphicsSceneFileLoaderTests::tiffColorReadoutUsesSourceCodes()
{
    QFETCH(bool, wide);
    QFETCH(bool, alpha);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("color.tiff"));
    const bool saved = wide
        ? (alpha ? writeColorTiff<uint16_t>(path, {40960, 8192, 16384, 32641, 40961, 8192, 16384, 32642,
                                                   0, 0, 0, 65535}, EXTRASAMPLE_UNASSALPHA, false, false)
                 : writeColorTiff<uint16_t>(path, {40960, 8192, 16384, 40961, 8192, 16384, 0, 0, 0},
                                           std::nullopt, false, false))
        : (alpha ? writeColorTiff<uint8_t>(path, {160, 32, 64, 127, 161, 32, 64, 128, 0, 0, 0, 255},
                                           EXTRASAMPLE_UNASSALPHA, false, false)
                 : writeColorTiff<uint8_t>(path, {160, 32, 64, 161, 32, 64, 0, 0, 0},
                                          std::nullopt, false, false));
    QVERIFY(saved);

    auto context = GraphicsFrameContext::local();
    const auto opened = configuredGraphicsViewerFileService()->load(path, context);
    QVERIFY2(opened.succeeded(), qPrintable(opened.diagnostic));
    QCOMPARE(opened.sources.size(), std::size_t(1));
    QCOMPARE(opened.sources.front().root->images().size(), std::size_t(1));
    const GraphicsImageHandle source = imageHandle(*opened.sources.front().root);
    QCOMPARE(imageFormat(source), wide ? (alpha ? GraphicsPixelFormat::RGBa16 : GraphicsPixelFormat::RGB16)
                                      : (alpha ? GraphicsPixelFormat::RGBa8 : GraphicsPixelFormat::RGB8));
    const auto plan = ImageDisplayPlan::resolve(source, {});
    const auto hover = [&](int x) {
        return ImageHoverSampler::nativeHoverText(source, plan, QPoint(x, 0));
    };
    const auto first = wide ? QStringLiteral("X0 Y0 | RGB 40960 8192 16384") : QStringLiteral("X0 Y0 | RGB 160 32 64");
    const auto second = wide ? QStringLiteral("X1 Y0 | RGB 40961 8192 16384") : QStringLiteral("X1 Y0 | RGB 161 32 64");
    QCOMPARE(hover(0), wide && alpha ? first + QStringLiteral(" | A 32641") : first);
    QCOMPARE(hover(1), wide && alpha ? second + QStringLiteral(" | A 32642") : second);

    const auto firstLabel = wide ? QStringLiteral("R 40960\nG 8192\nB 16384") : QStringLiteral("R 160\nG 32\nB 64");
    const auto secondLabel = wide ? QStringLiteral("R 40961\nG 8192\nB 16384") : QStringLiteral("R 161\nG 32\nB 64");
    const auto expectedFirstLabel = wide && alpha ? firstLabel + QStringLiteral("\nA 32641") : firstLabel;
    const auto expectedSecondLabel = wide && alpha ? secondLabel + QStringLiteral("\nA 32642") : secondLabel;
    QCOMPARE(ImageHoverSampler::nativePixelValueText(source, plan, QPoint(0, 0)), expectedFirstLabel);
    QCOMPARE(ImageHoverSampler::nativePixelValueText(source, plan, QPoint(1, 0)), expectedSecondLabel);
    if (!wide && !alpha)
    {
        // RGB24 uses the source-view route, not the conversion tile scheduler.
        QImage buffer;
        const auto direct = NativeImageConversion::convertGraphicsImageToQImage(source, buffer, QSize{}, 1);
        QVERIFY(!direct.isNull());
        QCOMPARE(direct.pixelColor(0, 0).red(), 160);
        QCOMPARE(direct.pixelColor(1, 0).red(), 161);
        return;
    }

    // The actual zoom tile publishes the raster and its source-value labels together.
    QObject receiver;
    QImage raster;
    NativeTileScheduler::PixelValues values;
    NativeTileScheduler tiles(&receiver, [&](const QImage& tile, const QRect&, NativeTileScheduler::PixelValues labels) {
        raster = tile;
        values = std::move(labels);
        return true;
    }, [] {}, [] {});
    NativeTileScheduler::Request request;
    request.source = source;
    request.original = source;
    request.plan = plan;
    request.sourceRect = QRect(0, 0, 2, 1);
    request.presentationSize = request.sourceRect.size();
    request.capturePixelValues = true;
    tiles.request(request, request.sourceRect, false);
    QTRY_VERIFY(bool(values));
    QCOMPARE(raster.width(), 2);
    QCOMPARE(raster.pixelColor(0, 0).red(), 160);
    QCOMPARE(raster.pixelColor(1, 0).red(), wide ? 160 : 161);
    QCOMPARE(values(QPoint(0, 0)), expectedFirstLabel);
    QCOMPARE(values(QPoint(1, 0)), expectedSecondLabel);
}

void GraphicsSceneFileLoaderTests::tiffUnspecifiedFourthSampleStaysUnknown_data()
{
    QTest::addColumn<bool>("wide");
    QTest::addColumn<bool>("tagged");
    QTest::newRow("8-bit-no-tag") << false << false;
    QTest::newRow("8-bit-unspecified") << false << true;
    QTest::newRow("16-bit-no-tag") << true << false;
    QTest::newRow("16-bit-unspecified") << true << true;
}

void GraphicsSceneFileLoaderTests::tiffUnspecifiedFourthSampleStaysUnknown()
{
    QFETCH(bool, wide);
    QFETCH(bool, tagged);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("rgb-unknown.tiff"));
    const std::optional<uint16_t> extra = tagged ? std::optional<uint16_t>(EXTRASAMPLE_UNSPECIFIED) : std::nullopt;
    const bool fourthWithoutTag = !tagged;
    const bool saved = wide
        ? writeColorTiff<uint16_t>(path,
              {40960, 8192, 16384, 0, 1000, 2000, 3000, 50000, 400, 500, 600, 65535}, extra,
              false, false, PHOTOMETRIC_RGB, ORIENTATION_TOPLEFT, fourthWithoutTag)
        : writeColorTiff<uint8_t>(path,
              {10, 20, 30, 0, 40, 50, 60, 200, 70, 80, 90, 255}, extra,
              false, false, PHOTOMETRIC_RGB, ORIENTATION_TOPLEFT, fourthWithoutTag);
    QVERIFY(saved);
    const auto loaded = GraphicsInputFileLoader::loadFrame(path, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.frame.images().size(), std::size_t(1));
    const GraphicsImageHandle image = imageHandle(loaded.frame);
    const GraphicsImageReader reader(image);
    QVERIFY(reader.isValid());
    QCOMPARE(reader.info.family, GraphicsImagePixelFamily::Rgb);
    QVERIFY(!reader.info.alpha);
    QCOMPARE(reader.info.componentCount, 4);
    QVERIFY(imageFormat(image) != GraphicsPixelFormat::RGBa8);
    QVERIFY(imageFormat(image) != GraphicsPixelFormat::RGBa16);
    QVERIFY(loaded.frame.sourceComponents().size() == std::size_t(1));
    const auto& source = *loaded.frame.firstSourceComponent();
    QCOMPARE(source.payload.layout.channels.size(), std::size_t(4));
    QCOMPARE(source.payload.layout.channels[3].role, GraphicsChannelRole::Unknown);
    QCOMPARE(int(source.payload.layout.channels[3].bits), wide ? 16 : 8);
    const GraphicsChannelReader fourth = loaded.frame.read(GraphicsChannelRef{source.descriptor.id, 3U});
    QVERIFY(fourth);
    QCOMPARE(fourth.channel().role, GraphicsChannelRole::Unknown);
    const std::array<double, 3> expectedFourth = wide
        ? std::array<double, 3>{0.0, 50000.0, 65535.0}
        : std::array<double, 3>{0.0, 200.0, 255.0};
    for (int x = 0; x < 3; ++x) QCOMPARE(fourth.value(x, 0).value(), expectedFourth[static_cast<std::size_t>(x)]);
    const auto plan = ImageDisplayPlan::resolve(image, {});
    const QString firstHover = wide ? QStringLiteral("X0 Y0 | RGB 40960 8192 16384")
                                    : QStringLiteral("X0 Y0 | RGB 10 20 30");
    const QString secondHover = wide ? QStringLiteral("X1 Y0 | RGB 1000 2000 3000")
                                     : QStringLiteral("X1 Y0 | RGB 40 50 60");
    QCOMPARE(ImageHoverSampler::nativeHoverText(image, plan, QPoint(0, 0)), firstHover);
    QCOMPARE(ImageHoverSampler::nativeHoverText(image, plan, QPoint(1, 0)), secondHover);
    QImage buffer;
    const QImage display = NativeImageConversion::convertGraphicsImageToQImage(image, buffer, QSize(), 1);
    QVERIFY(!display.isNull());
    QCOMPARE(display.size(), QSize(3, 1));
    QCOMPARE(display.pixelColor(0, 0), wide ? QColor(160, 32, 64) : QColor(10, 20, 30));
    const QImage compatibility = GraphicsInputFileLoader::loadImage(path);
    QVERIFY(!compatibility.isNull());
    QCOMPARE(compatibility.size(), QSize(3, 1));
    if (!wide) QCOMPARE(compatibility.pixelColor(1, 0), QColor(40, 50, 60));
    else QCOMPARE(compatibility.format(), QImage::Format_RGBX64);
}

void GraphicsSceneFileLoaderTests::tiffMiniswhitePolarityIsNormalizedAtDecode()
{
    // TIFF PHOTOMETRIC_MINISWHITE (0) means sample 0 is white; GE frames are min-is-black
    // (larger is brighter), so an unsigned mono page loads as maximum-sample, independently
    // of strips/tiles, orientation and page. Signed/float pages keep their samples.
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const auto bytesOf=[](const GraphicsImageHandle& image){
        const auto bytes=imageBytes(image);
        return QByteArray(reinterpret_cast<const char*>(bytes.data()),bytes.size()); };
    const auto load=[](const QString& path){ return GraphicsInputFileLoader::loadFrame(path,GraphicsFrameContext::local()); };

    const QString strip8=directory.filePath(QStringLiteral("white8.tif"));
    QVERIFY(writeScalarTiff(strip8,{sampleBytes<std::uint8_t>({0,10,200,255})},{8},{1},1,false,{0}));
    auto loaded=load(strip8); QVERIFY2(loaded.succeeded(),qPrintable(loaded.diagnostic));
    QCOMPARE(imageFormat(imageHandle(loaded.frame)),GraphicsPixelFormat::Mono8);
    QCOMPARE(bytesOf(imageHandle(loaded.frame)),sampleBytes<std::uint8_t>({255,245,55,0}));

    const QString strip16=directory.filePath(QStringLiteral("white16.tif"));
    QVERIFY(writeScalarTiff(strip16,{sampleBytes<std::uint16_t>({0,1000,32768,65535})},{16},{1},1,false,{0}));
    loaded=load(strip16); QVERIFY2(loaded.succeeded(),qPrintable(loaded.diagnostic));
    QCOMPARE(imageFormat(imageHandle(loaded.frame)),GraphicsPixelFormat::Mono16);
    QCOMPARE(bytesOf(imageHandle(loaded.frame)),sampleBytes<std::uint16_t>({65535,64535,32767,0}));

    const QString strip32=directory.filePath(QStringLiteral("white32.tif"));
    QVERIFY(writeScalarTiff(strip32,{sampleBytes<std::uint32_t>({0U,16777217U,400000000U,4294967295U})},{32},{1},1,false,{0}));
    loaded=load(strip32); QVERIFY2(loaded.succeeded(),qPrintable(loaded.diagnostic));
    QCOMPARE(imageFormat(imageHandle(loaded.frame)),GraphicsPixelFormat::Mono32);
    QCOMPARE(bytesOf(imageHandle(loaded.frame)),sampleBytes<std::uint32_t>({4294967295U,4278190078U,3894967295U,0U}));

    // Orientation 2 mirrors columns; polarity normalization applies to the sample either way.
    const QString flipped=directory.filePath(QStringLiteral("white-flipped.tif"));
    QVERIFY(writeScalarTiff(flipped,{sampleBytes<std::uint8_t>({0,10,200,255})},{8},{1},2,false,{0}));
    loaded=load(flipped); QVERIFY2(loaded.succeeded(),qPrintable(loaded.diagnostic));
    QCOMPARE(bytesOf(imageHandle(loaded.frame)),sampleBytes<std::uint8_t>({0,55,245,255}));

    // 4x2 image in 2x2 tiles: rows [0,10,200,255] / [30,40,50,60].
    const QString tiled=directory.filePath(QStringLiteral("white-tiled.tif"));
    QVERIFY(writeTiledScalarTiff(tiled,sampleBytes<std::uint8_t>({0,10,30,40,200,255,50,60}),8,1,0,4,2,2,2));
    loaded=load(tiled); QVERIFY2(loaded.succeeded(),qPrintable(loaded.diagnostic));
    QCOMPARE(imageHandle(loaded.frame)->width,4);
    QCOMPARE(imageHandle(loaded.frame)->height,2);
    QCOMPARE(bytesOf(imageHandle(loaded.frame)),sampleBytes<std::uint8_t>({255,245,55,0,225,215,205,195}));

    // The same stored samples in a mixed file: only the MINISWHITE page is normalized.
    const auto shared=sampleBytes<std::uint8_t>({0,10,200,255});
    const QString mixed=directory.filePath(QStringLiteral("mixed.tif"));
    QVERIFY(writeScalarTiff(mixed,{shared,shared},{8,8},{1,1},1,false,{0,1}));
    loaded=load(mixed); QVERIFY2(loaded.succeeded(),qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.frame.images().size(),std::size_t(2));
    QCOMPARE(bytesOf(imageHandle(loaded.frame,0)),sampleBytes<std::uint8_t>({255,245,55,0}));
    QCOMPARE(bytesOf(imageHandle(loaded.frame,1)),shared);

    // Float and signed MINISWHITE pages have no white point and keep their samples.
    const auto floats=sampleBytes<float>({-3.5F,0.0F,2.5F,1.0e30F});
    const auto signedSamples=sampleBytes<std::int32_t>({-5,0,7,-2147483647-1});
    const QString wide=directory.filePath(QStringLiteral("white-wide.tif"));
    QVERIFY(writeScalarTiff(wide,{floats,signedSamples},{32,32},{3,2},1,false,{0,0}));
    loaded=load(wide); QVERIFY2(loaded.succeeded(),qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.frame.images().size(),std::size_t(2));
    QCOMPARE(bytesOf(imageHandle(loaded.frame,0)),floats);
    QCOMPARE(bytesOf(imageHandle(loaded.frame,1)),signedSamples);
}

void GraphicsSceneFileLoaderTests::unsupportedOrBrokenPageRejectsTheEntireFile()
{
    QTemporaryDir directory; const QString path=directory.filePath("unsupported.tif");
    QVERIFY(writeScalarTiff(path,{sampleBytes<float>({1,2,3,4}),QByteArray(12,1)},{32,24},{3,1}));
    auto result=GraphicsInputFileLoader::loadFrame(path, GraphicsFrameContext::local());
    QVERIFY(!result.succeeded()); QVERIFY(result.frame.images().empty()); QVERIFY(result.diagnostic.contains("page 2")); QVERIFY(result.diagnostic.contains("24"));
    const QString broken=directory.filePath("broken.tif");
    QVERIFY(writeScalarTiff(broken,{sampleBytes<float>({1,2,3,4}),sampleBytes<float>({1,2,3,4})},{32,32},{3,3}));
    QFile file(broken); QVERIFY(file.open(QIODevice::ReadWrite)); QVERIFY(file.resize(file.size()-12)); file.close();
    result=GraphicsInputFileLoader::loadFrame(broken, GraphicsFrameContext::local()); QVERIFY(!result.succeeded()); QVERIFY(result.frame.images().empty());
}

void GraphicsSceneFileLoaderTests::scalarWindowsUseFullSourceAndHoverOriginalValues()
{
    QTemporaryDir directory; const QString path=directory.filePath("window.tif");
    QVERIFY(writeScalarTiff(path,{sampleBytes<float>({-10,0,10,std::numeric_limits<float>::infinity()})},{32},{3}));
    const auto loaded=GraphicsInputFileLoader::loadFrame(path, GraphicsFrameContext::local()); QVERIFY(loaded.succeeded());
    const GraphicsImageHandle image=imageHandle(loaded.frame); QImage buffer;
    const auto display=NativeImageConversion::convertGraphicsImageToQImage(image,buffer,QSize());
    QCOMPARE(display.pixelColor(0,0).value(),0); QCOMPARE(display.pixelColor(1,0).value(),128);
    QCOMPARE(display.pixelColor(2,0).value(),255); QCOMPARE(display.pixelColor(3,0).value(),0);
    const auto plan = ImageDisplayPlan::resolve(image, {});
    const auto tile = NativeImageConversion::convertNativeTile(image, plan, QRect(1, 0, 1, 1), {}, {}, 1);
    QCOMPARE(tile.pixelColor(0,0).value(),128); // Crop must not acquire its own range.
    ImageColorView window; window.scalarAutoRange=false; window.scalarMinimum=-20; window.scalarMaximum=20;
    const auto fixed=NativeImageConversion::convertGraphicsImageToQImage(image,buffer,QSize(),1,0x07,window);
    QCOMPARE(fixed.pixelColor(0,0).value(),64); QCOMPARE(fixed.pixelColor(2,0).value(),191);
    QVERIFY(ImageHoverSampler::nativeHoverText(image, plan, QPoint(0, 0)).contains("-10"));
    QVERIFY(ImageHoverSampler::nativeHoverText(image, plan, QPoint(3, 0)).contains("--"));
    RangeSamples range; range.width=2; range.height=1; range.zValues = {1,std::numeric_limits<float>::quiet_NaN()};

    // A sample that is not finite stays missing, even if the producer marks it as valid.
    for (const bool marked : {false, true})
    {
        if (marked) range.validMask = {1,1};
        const GraphicsRangeReader reader(publishedRange(range));
        QVERIFY(reader.value(RangeFrameChannel::Range, 0, 0, GraphicsLengthUnit::Millimeter));
        QVERIFY(!reader.value(RangeFrameChannel::Range, 1, 0, GraphicsLengthUnit::Millimeter));
    }
}

void GraphicsSceneFileLoaderTests::nativeTiffAndFrameRoundTripsKeepFloatBits()
{
    QTemporaryDir directory; const QString path=directory.filePath("source.tif");
    QVERIFY(writeScalarTiff(path,{sampleBytes<float>({-10,1.0e30F,std::numeric_limits<float>::quiet_NaN(),-0.0F}),sampleBytes<float>({1,2,3,4})},{32,32},{3,3}));
    const auto source=GraphicsInputFileLoader::loadFrame(path, GraphicsFrameContext::local()); QVERIFY(source.succeeded());
    const auto saved=GraphicsImageFileWriter::saveImage(GraphicsImageHandle(source.frame, source.frame.images()[0]),directory.filePath(QString::fromUtf8("원본.tif")));
    QVERIFY2(saved.success,qPrintable(saved.error)); const auto reread=GraphicsInputFileLoader::loadFrame(saved.filePath, GraphicsFrameContext::local()); QVERIFY(reread.succeeded());
    QCOMPARE(QByteArray(reinterpret_cast<const char*>(imageBytes(reread.frame).data()),16),QByteArray(reinterpret_cast<const char*>(imageBytes(source.frame).data()),16));
    QVERIFY(!GraphicsImageFileWriter::saveImage(imageHandle(source.frame),directory.filePath("bad.png")).success);
    const auto frameSave=GraphicsSceneFileIO::saveGraphicsFrame(source.frame,directory.filePath("stack.gfd")); QVERIFY(frameSave.success);
    const auto frameRead=GraphicsSceneFileIO::loadGraphicsFrame(frameSave.filePath, GraphicsFrameContext::local()); QVERIFY(frameRead.succeeded()); QCOMPARE(frameRead.frame.images().size(),std::size_t(2));
    QCOMPARE(imageFormat(imageHandle(frameRead.frame)),GraphicsPixelFormat::Mono32f);
    QCOMPARE(frameRead.frame.images()[0].descriptor.groupId,source.frame.images()[0].descriptor.groupId);
    QCOMPARE(QByteArray(reinterpret_cast<const char*>(imageBytes(frameRead.frame).data()),16),QByteArray(reinterpret_cast<const char*>(imageBytes(source.frame).data()),16));
}

void GraphicsSceneFileLoaderTests::bayerFullFrameFastPathMatchesReferencePixels()
{
    const auto makeImage = [](const GraphicsPixelFormat format, const int width,
                              const int height, const int seed)
    {
        std::vector<std::uint8_t> bytes(
            static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
        for (int y = 0; y < height; ++y)
        {
            for (int x = 0; x < width; ++x)
            {
                bytes[static_cast<std::size_t>(y) * width + x] =
                    static_cast<std::uint8_t>((x * 17 + y * 31 + seed) & 0xFF);
            }
        }
        ImageSamples samples;
        samples.width = width;
        samples.height = height;
        samples.format = format;
        samples.bytes = std::move(bytes);
        samples.stride = width;
        return publishedImage(samples);
    };
    const auto pixelChecksum = [](const QImage& image)
    {
        std::uint64_t value = 1469598103934665603ULL;
        const auto width = static_cast<std::size_t>(image.width()) * 3U;
        for (int y = 0; y < image.height(); ++y)
        {
            const auto* row = image.constScanLine(y);
            for (std::size_t index = 0; index < width; ++index)
            {
                value ^= row[index];
                value *= 1099511628211ULL;
            }
        }
        return value;
    };
    const auto referenceBayer = [](const GraphicsImageHandle& imageHandle)
    {
        const GraphicsImageReader image(imageHandle);
        const auto pattern = NativePixelDecoding::bayerPatternFor(image.info.cfa);
        Q_ASSERT(pattern.has_value());
        QImage output(image.width, image.height, QImage::Format_RGB888);
        for (int y = 0; y < image.height; ++y)
        {
            const auto* sourceRow = image.data() + static_cast<std::size_t>(y) * image.stride;
            auto* outputRow = output.scanLine(y);
            for (int x = 0; x < image.width; ++x)
            {
                const auto own = NativePixelDecoding::bayerChannelAt(*pattern, x, y);
                const auto sample = [&](const NativePixelDecoding::BayerChannel channel)
                {
                    if (own == channel)
                    {
                        return static_cast<uchar>(sourceRow[x]);
                    }
                    int total = 0;
                    int count = 0;
                    for (int dy = -1; dy <= 1; ++dy)
                    {
                        const int neighborY = y + dy;
                        if (neighborY < 0 || neighborY >= image.height)
                        {
                            continue;
                        }
                        const auto* neighborRow = image.data()
                            + static_cast<std::size_t>(neighborY) * image.stride;
                        for (int dx = -1; dx <= 1; ++dx)
                        {
                            const int neighborX = x + dx;
                            if (neighborX < 0 || neighborX >= image.width)
                            {
                                continue;
                            }
                            if (NativePixelDecoding::bayerChannelAt(
                                    *pattern, neighborX, neighborY) != channel)
                            {
                                continue;
                            }
                            total += neighborRow[neighborX];
                            ++count;
                        }
                    }
                    return count > 0
                        ? static_cast<uchar>((total + count / 2) / count)
                        : uchar{0};
                };
                outputRow[x * 3] = sample(NativePixelDecoding::BayerChannel::Red);
                outputRow[x * 3 + 1] = sample(NativePixelDecoding::BayerChannel::Green);
                outputRow[x * 3 + 2] = sample(NativePixelDecoding::BayerChannel::Blue);
            }
        }
        return output;
    };
    const auto comparePixels = [](const QImage& actual, const QImage& expected)
    {
        if (actual.size() != expected.size())
        {
            return false;
        }
        for (int y = 0; y < actual.height(); ++y)
        {
            const int bytes = actual.width() * 3;
            if (QByteArray(reinterpret_cast<const char*>(actual.constScanLine(y)), bytes)
                != QByteArray(reinterpret_cast<const char*>(expected.constScanLine(y)), bytes))
            {
                return false;
            }
        }
        return true;
    };
    struct Case
    {
        GraphicsPixelFormat format;
        int width;
        int height;
        std::uint64_t expected;
    };
    const Case cases[] = {
        {GraphicsPixelFormat::BayerRG8, 7, 5, 0xD1D182FD7DBE3CEBULL},
        {GraphicsPixelFormat::BayerRG8, 16, 8, 0xEAA77803BFAF57E3ULL},
        {GraphicsPixelFormat::BayerRG8, 31, 17, 0x55BBCCA2649958E8ULL},
        {GraphicsPixelFormat::BayerRG8, 64, 64, 0xB85FF6996CB02A76ULL},
        {GraphicsPixelFormat::BayerGR8, 7, 5, 0x8DFA82567CA98349ULL},
        {GraphicsPixelFormat::BayerGR8, 16, 8, 0xE9E5F239F49B9680ULL},
        {GraphicsPixelFormat::BayerGR8, 31, 17, 0x49779C4DD6A87C70ULL},
        {GraphicsPixelFormat::BayerGR8, 64, 64, 0xA56ADCCE09CC6532ULL},
        {GraphicsPixelFormat::BayerGB8, 7, 5, 0x5491C8F92711694DULL},
        {GraphicsPixelFormat::BayerGB8, 16, 8, 0xF3C634B669FEF600ULL},
        {GraphicsPixelFormat::BayerGB8, 31, 17, 0xA134A71771E64706ULL},
        {GraphicsPixelFormat::BayerGB8, 64, 64, 0xBEEB687C6AFCFCA8ULL},
        {GraphicsPixelFormat::BayerBG8, 7, 5, 0x6E3C30A8B371C257ULL},
        {GraphicsPixelFormat::BayerBG8, 16, 8, 0xB0A43428BA3C21CAULL},
        {GraphicsPixelFormat::BayerBG8, 31, 17, 0xD3636BBFE282CB82ULL},
        {GraphicsPixelFormat::BayerBG8, 64, 64, 0xC55A8F0B727ED6F3ULL},
    };
    int seed = 1;
    for (const auto& item : cases)
    {
        const GraphicsImageHandle image = makeImage(item.format, item.width, item.height, seed++);
        QVERIFY(image && GraphicsImageReader(image).isValid());
        QImage buffer;
        const QImage converted = NativeImageConversion::convertGraphicsImageToQImage(
            image, buffer, QSize(), 0, NativeImageConversion::kAllRgbChannels);
        QVERIFY(!converted.isNull());
        QCOMPARE(converted.format(), QImage::Format_RGB888);
        QCOMPARE(converted.width(), item.width);
        QCOMPARE(converted.height(), item.height);
        QVERIFY(comparePixels(converted, referenceBayer(image)));
        QCOMPARE(static_cast<qulonglong>(pixelChecksum(converted)),
                 static_cast<qulonglong>(item.expected));
    }

    const GraphicsPixelFormat formats[] = {
        GraphicsPixelFormat::BayerRG8,
        GraphicsPixelFormat::BayerGR8,
        GraphicsPixelFormat::BayerGB8,
        GraphicsPixelFormat::BayerBG8,
    };
    const std::pair<int, int> boundarySizes[] = {
        {1, 1}, {2, 2}, {1, 5}, {2, 1}, {3, 2}, {2, 5}, {5, 2},
    };
    for (const auto format : formats)
    {
        for (const auto& size : boundarySizes)
        {
            const GraphicsImageHandle image = makeImage(format, size.first, size.second, seed++);
            QVERIFY(image && GraphicsImageReader(image).isValid());
            QImage buffer;
            const QImage converted = NativeImageConversion::convertGraphicsImageToQImage(
                image, buffer, QSize(), 0, NativeImageConversion::kAllRgbChannels);
            QVERIFY(!converted.isNull());
            QCOMPARE(converted.format(), QImage::Format_RGB888);
            QCOMPARE(converted.width(), size.first);
            QCOMPARE(converted.height(), size.second);
            QVERIFY(comparePixels(converted, referenceBayer(image)));
        }
    }

    const auto convert = [&](const int seed)
    {
        const GraphicsImageHandle image =
            makeImage(GraphicsPixelFormat::BayerRG8, 64, 64, seed);
        QImage buffer;
        QImage output = NativeImageConversion::convertGraphicsImageToQImage(
            image, buffer, QSize(), 0, NativeImageConversion::kAllRgbChannels);
        return std::pair<QImage, QImage>{output, output.copy()};
    };
    const auto first = convert(99);
    const auto second = convert(100);
    const auto third = convert(101);
    QVERIFY(pixelChecksum(first.second) != pixelChecksum(second.second));
    QVERIFY(pixelChecksum(second.second) != pixelChecksum(third.second));
    QCOMPARE(pixelChecksum(first.first), pixelChecksum(first.second));
    QCOMPARE(pixelChecksum(second.first), pixelChecksum(second.second));
    QCOMPARE(pixelChecksum(third.first), pixelChecksum(third.second));

    QVERIFY(!NativeImageConversion::bayerOutputLayout(0, 1).has_value());
    QVERIFY(!NativeImageConversion::bayerOutputLayout(
                 715827882, 1).has_value());
    const auto boundary = NativeImageConversion::bayerOutputLayout(715827881, 1);
    QVERIFY(boundary.has_value());
    QCOMPARE(boundary->stride, 2147483644);
    QCOMPARE(boundary->bytes, std::size_t{2147483644});
    const auto cxp = NativeImageConversion::bayerOutputLayout(13376, 9528);
    QVERIFY(cxp.has_value());
    QCOMPARE(cxp->stride, 40128);
    QCOMPARE(cxp->bytes, std::size_t{382339584});
    QVERIFY(!NativeImageConversion::bayerOutputLayout(
                 64, (std::numeric_limits<int>::max)()).has_value());
}

void GraphicsSceneFileLoaderTests::packedMonoFullFrameConversionMatchesReferencePixels()
{
    enum class Packing { Packed, LowBits, HighBits, PackedPairs };
    struct FormatBits
    {
        GraphicsPixelFormat format;
        int bits;
    };
    const FormatBits formats[] = {
        {GraphicsPixelFormat::Mono10p, 10},
        {GraphicsPixelFormat::Mono12p, 12},
        {GraphicsPixelFormat::Mono14p, 14},
    };
    const auto packedRowBytes = [](const int width, const int bits)
    {
        return (static_cast<std::size_t>(width) * static_cast<std::size_t>(bits) + 7U) / 8U;
    };
    const auto wordFormat = [](const int bits)
    {
        return bits == 10 ? GraphicsPixelFormat::Mono10
             : bits == 12 ? GraphicsPixelFormat::Mono12 : GraphicsPixelFormat::Mono14;
    };
    const auto pairedFormat = [](const int bits)
    {
        return bits == 10 ? GraphicsPixelFormat::Mono10Packed : GraphicsPixelFormat::Mono12Packed;
    };
    const auto makeImage = [&](const GraphicsPixelFormat format, const int bits,
                               const int width, const int height, const std::size_t stride,
                               const Packing alignment, const int seed)
    {
        auto bytes = std::vector<std::uint8_t>(stride * static_cast<std::size_t>(height));
        std::uint32_t state = static_cast<std::uint32_t>(seed) * 2654435761U + 1U;
        for (auto& byte : bytes)
        {
            state = state * 1664525U + 1013904223U;
            byte = static_cast<std::uint8_t>(state >> 16);
        }
        ImageSamples samples;
        samples.width = width;
        samples.height = height;
        samples.stride = static_cast<int>(stride);
        samples.bytes = std::move(bytes);
        if (alignment == Packing::HighBits)
        {
            SampleArrangement arrangement;
            arrangement.slotRoles = {GraphicsChannelRole::Mono};
            arrangement.bits = static_cast<unsigned>(bits);
            arrangement.slotBits = 16U;
            arrangement.highBits = true;
            arrangement.type = GraphicsSampleType::Unsigned;
            samples.arrangement = arrangement;
        }
        else if (alignment == Packing::PackedPairs)
            samples.format = pairedFormat(bits);
        else if (alignment == Packing::LowBits)
            samples.format = wordFormat(bits);
        else
            samples.format = format;
        return publishedImage(samples);
    };
    const auto sourceCoordinate = [](const int coordinate, const int outputExtent,
                                     const int sourceExtent)
    {
        return std::min(
            sourceExtent - 1,
            static_cast<int>(
                static_cast<qint64>(coordinate) * sourceExtent / outputExtent));
    };
    // The reference decodes every sample with the generic reader, exactly the
    // behaviour the fast path must reproduce bit for bit.
    const auto referencePixels = [&](const GraphicsImageHandle& image, const int bits,
                                     const int outputWidth, const int outputHeight)
    {
        const GraphicsImageReader reader(image);
        QImage expected(outputWidth, outputHeight, QImage::Format_Grayscale16);
        for (int y = 0; y < outputHeight; ++y)
        {
            const int sourceY = outputHeight == reader.height
                ? y
                : sourceCoordinate(y, outputHeight, reader.height);
            const auto* row =
                reader.data() + static_cast<std::size_t>(sourceY) * reader.stride;
            auto* output = reinterpret_cast<quint16*>(expected.scanLine(y));
            for (int x = 0; x < outputWidth; ++x)
            {
                const int sourceX = outputWidth == reader.width
                    ? x
                    : sourceCoordinate(x, outputWidth, reader.width);
                output[x] = static_cast<quint16>(NativePixelDecoding::readComponent(
                    row, sourceX, bits, reader.packing));
            }
        }
        return expected;
    };
    const auto comparePixels = [](const QImage& actual, const QImage& expected)
    {
        if (actual.size() != expected.size() || actual.format() != expected.format())
        {
            return false;
        }
        for (int y = 0; y < actual.height(); ++y)
        {
            const auto* actualRow = reinterpret_cast<const quint16*>(actual.constScanLine(y));
            const auto* expectedRow = reinterpret_cast<const quint16*>(expected.constScanLine(y));
            for (int x = 0; x < actual.width(); ++x)
            {
                if (actualRow[x] != expectedRow[x])
                {
                    return false;
                }
            }
        }
        return true;
    };
    const auto convert = [](const GraphicsImageHandle& image)
    {
        QImage buffer;
        return NativeImageConversion::convertGraphicsImageToQImage(
            image, buffer, QSize(), 0, NativeImageConversion::kAllRgbChannels);
    };

    const int packedWidths[] = {
        1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 1023, 1025};
    int seed = 1;
    for (const auto& item : formats)
    {
        for (const int width : packedWidths)
        {
            for (const int height : {1, 2, 3})
            {
                const std::size_t minimalStride = packedRowBytes(width, item.bits);
                for (const std::size_t stride : {minimalStride, minimalStride + 5U})
                {
                    const GraphicsImageHandle image = makeImage(
                        item.format, item.bits, width, height, stride,
                        Packing::Packed, seed++);
                    QVERIFY2(image && image->isValid() && GraphicsImageReader(image).isValid(),
                             qPrintable(QStringLiteral("packed width %1 stride %2")
                                            .arg(width).arg(static_cast<qulonglong>(stride))));
                    const QImage converted = convert(image);
                    QVERIFY(!converted.isNull());
                    QCOMPARE(converted.format(), QImage::Format_Grayscale16);
                    QCOMPARE(converted.width(), width);
                    QCOMPARE(converted.height(), height);
                    QVERIFY2(comparePixels(converted, referencePixels(image, item.bits,
                                                                      width, height)),
                             qPrintable(QStringLiteral("packed %1 width %2 height %3 stride %4")
                                            .arg(width).arg(height)
                                            .arg(static_cast<qulonglong>(stride))));
                }
            }
        }
    }

    const Packing wordAlignments[] = {Packing::LowBits, Packing::HighBits};
    for (const auto& item : formats)
    {
        for (const auto alignment : wordAlignments)
        {
            for (const int width : {1, 4, 5, 8, 16, 17})
            {
                for (const int height : {1, 2})
                {
                    const std::size_t wordStride = static_cast<std::size_t>(width) * 2U;
                    for (const std::size_t stride : {wordStride, wordStride + 8U})
                    {
                        const GraphicsImageHandle image = makeImage(
                            item.format, item.bits, width, height, stride,
                            alignment, seed++);
                        QVERIFY2(image && image->isValid() && GraphicsImageReader(image).isValid(),
                                 qPrintable(QStringLiteral("word width %1 stride %2")
                                                .arg(width).arg(static_cast<qulonglong>(stride))));
                        const QImage converted = convert(image);
                        QVERIFY(!converted.isNull());
                        QVERIFY2(comparePixels(converted, referencePixels(image, item.bits,
                                                                          width, height)),
                                 qPrintable(QStringLiteral("word-aligned %1 width %2 height %3")
                                                .arg(width).arg(height)));
                    }
                }
            }
        }
    }

    for (const int bits : {10, 12})
    {
        for (const int width : packedWidths)
        {
            const auto rowBytes = packedRowBytes(width, 12);
            for (const std::size_t stride : {rowBytes, rowBytes + 5U})
            {
                const GraphicsImageHandle image = makeImage(
                    pairedFormat(bits), bits, width, 3, stride, Packing::PackedPairs, seed++);
                QVERIFY(image && image->isValid() && GraphicsImageReader(image).isValid());
                QVERIFY2(comparePixels(convert(image), referencePixels(image, bits, width, 3)),
                         qPrintable(QStringLiteral("paired %1 width %2").arg(bits).arg(width)));
            }
        }
    }

    for (const auto& item : formats)
    {
        for (const auto& size : std::array<std::pair<int, int>, 2>{
                 {{41, 17}, {1023, 300}}})
        {
            const GraphicsImageHandle image = makeImage(
                item.format, item.bits, size.first, 4,
                packedRowBytes(size.first, item.bits),
                Packing::Packed, seed++);
            QImage buffer;
            const QImage converted = NativeImageConversion::convertGraphicsImageToQImage(
                image, buffer, QSize(size.second, 3), 0,
                NativeImageConversion::kAllRgbChannels);
            QVERIFY(!converted.isNull());
            QVERIFY2(comparePixels(converted,
                                   referencePixels(image, item.bits, size.second, 3)),
                      qPrintable(QStringLiteral("sampled %1 from width %2")
                                     .arg(item.bits).arg(size.first)));
        }
    }

    // A later conversion of the same size must leave a retained raster intact
    // and write every sample of the new raster.
    const GraphicsImageHandle keptSource = makeImage(
        GraphicsPixelFormat::Mono12p, 12, 64, 64,
        packedRowBytes(64, 12), Packing::Packed, 99);
    const GraphicsImageHandle nextSource = makeImage(
        GraphicsPixelFormat::Mono12p, 12, 64, 64,
        packedRowBytes(64, 12), Packing::Packed, 100);
    {
        const QImage kept = convert(keptSource);
        const QImage keptCopy = kept.copy();
        const QImage next = convert(nextSource);
        QVERIFY(!kept.isNull());
        QVERIFY(!next.isNull());
        QVERIFY(comparePixels(kept, referencePixels(keptSource, 12, 64, 64)));
        QVERIFY(!comparePixels(keptCopy, referencePixels(nextSource, 12, 64, 64)));
        QVERIFY(comparePixels(kept, keptCopy));
        QVERIFY(comparePixels(next, referencePixels(nextSource, 12, 64, 64)));
    }
    const GraphicsImageHandle recycledSource = makeImage(
        GraphicsPixelFormat::Mono12p, 12, 64, 64,
        packedRowBytes(64, 12), Packing::Packed, 101);
    const QImage recycled = convert(recycledSource);
    QVERIFY(comparePixels(recycled, referencePixels(recycledSource, 12, 64, 64)));
}

namespace
{
class CountingAllocator final : public GraphicsFrameAllocator
{
public:
    GraphicsResult<GraphicsAllocationSlice> allocate(const std::size_t bytes,
                                                     const std::size_t alignment) noexcept override
    {
        ++allocateCalls;
        totalRequestedBytes += bytes;
        if (failWith.has_value())
        {
            return *failWith;
        }
        return GraphicsFrameContext::local().allocate(bytes, alignment);
    }

    GraphicsResult<GraphicsAllocationRef> admitExternal(
        const GraphicsAllocationOrigin origin, const std::size_t bytes,
        const ExternalAllocationFactory factory, void* const state) noexcept override
    {
        ++admitExternalCalls;
        if (failWith.has_value()) return *failWith;
        return GraphicsFrameAllocator::admitExternal(origin, bytes, factory, state);
    }

    GraphicsResult<GraphicsAllocationRef> admitExternal(
        const GraphicsAllocationRef& allocation) noexcept override
    {
        ++admitExternalCalls;
        if (failWith.has_value()) return *failWith;
        return GraphicsFrameAllocator::admitExternal(allocation);
    }

    std::size_t allocateCalls = 0;
    std::size_t admitExternalCalls = 0;
    std::size_t totalRequestedBytes = 0;
    std::optional<GraphicsFrameError> failWith;
};

class ManagedTestAllocator final : public GraphicsFrameAllocator,
                                   public std::enable_shared_from_this<ManagedTestAllocator>
{
public:
    explicit ManagedTestAllocator(const std::size_t budgetBytes, const std::uint64_t domain = 202U)
        : m_budgetBytes(budgetBytes), m_domainId(domain)
    {
    }

    [[nodiscard]] bool isManaged() const noexcept override { return true; }
    [[nodiscard]] std::uint64_t domainId() const noexcept override { return m_domainId; }
    void setFailAllocation(const bool enabled) noexcept { m_failAllocation = enabled; }
    void disconnect() noexcept { m_disconnected = true; }

    [[nodiscard]] std::size_t writableBytes() const noexcept { return m_writableBytes; }
    [[nodiscard]] std::size_t publishedBytes() const noexcept { return m_publishedBytes; }
    [[nodiscard]] std::size_t adoptedBytes() const noexcept { return m_adoptedBytes; }
    [[nodiscard]] std::size_t managedBytes() const noexcept
    {
        return m_writableBytes + m_publishedBytes + m_adoptedBytes;
    }

    GraphicsResult<GraphicsAllocationSlice> allocate(const std::size_t bytes,
                                                     const std::size_t alignment) noexcept override
    {
        if (m_disconnected) return GraphicsFrameError::Disconnected;
        if (bytes == 0U || alignment == 0U || (alignment & (alignment - 1U)) != 0U)
            return GraphicsFrameError::InvalidInput;
        if (m_failAllocation) return GraphicsFrameError::Allocation;
        if (bytes > m_budgetBytes || managedBytes() > m_budgetBytes - bytes)
            return GraphicsFrameError::Capacity;
        auto* alloc = TestManagedAllocation::create(weak_from_this(), m_domainId, bytes, alignment);
        if (!alloc) return GraphicsFrameError::Allocation;
        m_writableBytes += bytes;
        return GraphicsAllocationSlice{GraphicsAllocationRef::adoptNew(alloc), 0U, bytes};
    }

    GraphicsResult<GraphicsAllocationRef> admitExternal(
        const GraphicsAllocationOrigin origin, const std::size_t bytes,
        const ExternalAllocationFactory factory, void* const state) noexcept override
    {
        if (m_disconnected) return GraphicsFrameError::Disconnected;
        if (factory == nullptr || bytes == 0U || origin != GraphicsAllocationOrigin::Adopted)
            return GraphicsFrameError::InvalidInput;
        if (m_failAllocation) return GraphicsFrameError::Allocation;
        if (bytes > m_budgetBytes || managedBytes() > m_budgetBytes - bytes)
            return GraphicsFrameError::Capacity;
        auto* admission = new (std::nothrow) TestExternalAdmission(m_domainId, weak_from_this(), bytes);
        if (!admission) return GraphicsFrameError::Allocation;
        GraphicsAllocation* raw = factory(state);
        if (!raw)
        {
            delete admission;
            return GraphicsFrameError::Allocation;
        }
        GraphicsAllocationRef ref = GraphicsAllocationRef::adoptNew(raw);
        if (ref->origin() != origin || ref->capacity() != bytes
            || ref->state() != GraphicsAllocationState::Published
            || !tryInstallAdmission(ref, admission))
        {
            delete admission;
            return GraphicsFrameError::InvalidInput;
        }
        m_adoptedBytes += bytes;
        return ref;
    }

    GraphicsResult<GraphicsAllocationRef> admitExternal(
        const GraphicsAllocationRef& allocation) noexcept override
    {
        if (m_disconnected) return GraphicsFrameError::Disconnected;
        if (!allocation || !allocation->base() || allocation->capacity() == 0U
            || allocation->state() != GraphicsAllocationState::Published
            || (allocation->origin() != GraphicsAllocationOrigin::Adopted
                && allocation->origin() != GraphicsAllocationOrigin::Borrowed))
        {
            return GraphicsFrameError::InvalidInput;
        }
        if (allocation->domainId() == m_domainId) return allocation;
        if (allocation->domainId() != 0U) return GraphicsFrameError::InvalidInput;
        if (m_failAllocation) return GraphicsFrameError::Allocation;
        const std::size_t bytes = allocation->capacity();
        if (bytes > m_budgetBytes || managedBytes() > m_budgetBytes - bytes)
            return GraphicsFrameError::Capacity;
        auto* admission = new (std::nothrow) TestExternalAdmission(m_domainId, weak_from_this(), bytes);
        if (!admission) return GraphicsFrameError::Allocation;
        if (!tryInstallAdmission(allocation, admission))
        {
            delete admission;
            return GraphicsFrameError::InvalidInput;
        }
        m_adoptedBytes += bytes;
        return allocation;
    }

private:
    class TestManagedAllocation final : public GraphicsAllocation
    {
    public:
        static TestManagedAllocation* create(std::weak_ptr<ManagedTestAllocator> owner,
                                             const std::uint64_t domain,
                                             const std::size_t bytes,
                                             std::size_t alignment) noexcept
        {
            if (alignment < alignof(TestManagedAllocation)) alignment = alignof(TestManagedAllocation);
            const std::size_t header = graphics_frame_detail::roundUp(sizeof(TestManagedAllocation), alignment);
            if (bytes > (std::numeric_limits<std::size_t>::max)() - header) return nullptr;
            void* raw = ::operator new(header + bytes, std::align_val_t(alignment), std::nothrow);
            if (!raw) return nullptr;
            auto* data = static_cast<std::byte*>(raw) + header;
            return ::new (raw) TestManagedAllocation(std::move(owner), domain, data, bytes, alignment);
        }

    private:
        TestManagedAllocation(std::weak_ptr<ManagedTestAllocator> owner, const std::uint64_t domain,
                              std::byte* data, const std::size_t bytes, const std::size_t alignment) noexcept
            : GraphicsAllocation(data, bytes, GraphicsAllocationOrigin::Managed, 1U,
                                 GraphicsAllocationState::Writable, domain)
            , m_owner(std::move(owner)), m_alignment(alignment)
        {
        }
        void onPublish() noexcept override
        {
            if (auto owner = m_owner.lock())
            {
                owner->m_writableBytes -= capacity();
                owner->m_publishedBytes += capacity();
                m_published = true;
            }
        }
        void destroy() noexcept override
        {
            if (auto owner = m_owner.lock())
            {
                if (m_published) owner->m_publishedBytes -= capacity();
                else owner->m_writableBytes -= capacity();
            }
            const std::size_t alignment = m_alignment;
            this->~TestManagedAllocation();
            ::operator delete(static_cast<void*>(this), std::align_val_t(alignment));
        }

        std::weak_ptr<ManagedTestAllocator> m_owner;
        std::size_t m_alignment;
        bool m_published = false;
    };

    struct TestExternalAdmission final : GraphicsAllocationAdmission
    {
        TestExternalAdmission(const std::uint64_t domain, std::weak_ptr<ManagedTestAllocator> ownerRef,
                              const std::size_t bytes) noexcept
            : GraphicsAllocationAdmission{domain, &TestExternalAdmission::onRelease}
            , owner(std::move(ownerRef)), chargedBytes(bytes)
        {
        }
        static void onRelease(GraphicsAllocationAdmission* self) noexcept
        {
            auto* entry = static_cast<TestExternalAdmission*>(self);
            if (auto locked = entry->owner.lock())
            {
                locked->m_adoptedBytes -= entry->chargedBytes;
            }
            delete entry;
        }
        std::weak_ptr<ManagedTestAllocator> owner;
        std::size_t chargedBytes;
    };

    std::size_t m_budgetBytes = 0;
    std::uint64_t m_domainId = 0;
    bool m_failAllocation = false;
    bool m_disconnected = false;
    std::size_t m_writableBytes = 0;
    std::size_t m_publishedBytes = 0;
    std::size_t m_adoptedBytes = 0;
};

template <typename Span>
bool spanBelongsToManagedDomain(const Span& span, const std::uint64_t domainId) noexcept
{
    if (span.empty()) return true;
    return span.allocation()
        && span.allocation()->state() == GraphicsAllocationState::Published
        && span.allocation()->domainId() == domainId
        && (span.allocation()->origin() == GraphicsAllocationOrigin::Managed
            || span.allocation()->origin() == GraphicsAllocationOrigin::Adopted);
}

bool frameSpansBelongToDomain(const GraphicsFrame& frame, const std::uint64_t domainId) noexcept
{
    bool ok = frame.isValid();
    for (const auto& component : frame.sourceComponents())
        for (const auto& part : component.payload.partBytes) ok = ok && spanBelongsToManagedDomain(part, domainId);
    for (const auto& c : frame.pointClouds())
        graphics_frame_detail::forEachChannelRef(c.payload, [&](const GraphicsChannelRef& reference) {
            ok = ok && spanBelongsToManagedDomain(samplesOf(frame, reference), domainId);
        });
    for (const auto& s : frame.surfaces())
        graphics_frame_detail::forEachChannelRef(s.payload, [&](const GraphicsChannelRef& reference) {
            ok = ok && spanBelongsToManagedDomain(samplesOf(frame, reference), domainId);
        });
    return ok;
}
} // namespace

void GraphicsSceneFileLoaderTests::managedContextLoadsAllSupportedFormatsAndReleasesAccounting()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    // Prepare fixtures for every inventory row.
    const QString pngPath = directory.filePath(QStringLiteral("normal.png"));
    QImage pngImg(8, 6, QImage::Format_Grayscale8);
    pngImg.fill(42);
    QVERIFY(pngImg.save(pngPath, "PNG"));

    const QString tiffPath = directory.filePath(QStringLiteral("stack.tif"));
    QVERIFY(writeScalarTiff(tiffPath,
                            {sampleBytes<float>({1.0F, 2.0F, 3.0F, 4.0F}),
                             sampleBytes<float>({5.0F, 6.0F, 7.0F, 8.0F})},
                            {32, 32}, {3, 3}));

    const QString bilevelTiffPath = directory.filePath(QStringLiteral("bilevel.tif"));
    QVERIFY(writeDeclaredTiff(bilevelTiffPath, 16, 2, 4, QByteArray("\xff\x00\x00\xff", 4), std::nullopt, 1));

    const QString gfdPath = directory.filePath(QStringLiteral("scene.gfd"));
    {
        GraphicsFrameAssembler localBuilder(GraphicsFrameContext::local());
        makeRange().addTo(localBuilder, "range", "Range");
        addGraphicsImage(localBuilder, "image", graphicsImageFromQImage(localBuilder, pngImg).value(), "Image");
        makePointCloud().addTo(localBuilder, "cloud", "Cloud");
        makeSurface().addTo(localBuilder, "surface", "Surface");
        const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(
            std::move(localBuilder).publish().value(), gfdPath);
        QVERIFY2(saved.success, qPrintable(saved.error));
    }

    const QString vtiPath = directory.filePath(QStringLiteral("range.vti"));
    const QString vtsPath = directory.filePath(QStringLiteral("range.vts"));
    const QString vtpPath = directory.filePath(QStringLiteral("surface.vtp"));
    {
        GraphicsFrameAssembler localBuilder(GraphicsFrameContext::local());
        makeRange().addTo(localBuilder, "range", "Range");
        makeSurface().addTo(localBuilder, "surface", "Surface");
        const GraphicsFrame f = std::move(localBuilder).publish().value();
        QVERIFY(GraphicsSceneFileIO::saveVti(f, vtiPath).success);
        QVERIFY(GraphicsSceneFileIO::saveVts(f, vtsPath).success);
        QVERIFY(GraphicsSceneFileIO::saveVtp(f, vtpPath, GraphicsDisplayMode::Surface3D).success);
    }

    const QString plyPath = directory.filePath(QStringLiteral("grid.ply"));
    {
        QFile f(plyPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write("ply\nformat ascii 1.0\nelement vertex 4\n"
                "property float x\nproperty float y\nproperty float z\n"
                "element face 2\nproperty list uchar int vertex_indices\nend_header\n"
                "0 0 1\n1 0 2\n0 1 3\n1 1 4\n3 0 1 3\n3 0 3 2\n");
    }

    const QString stlPath = directory.filePath(QStringLiteral("tri.stl"));
    {
        QFile f(stlPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write("solid tri\nfacet normal 0 0 1\nouter loop\n"
                "vertex 0 0 0\nvertex 1 0 0\nvertex 0 1 0\n"
                "endloop\nendfacet\nendsolid tri\n");
    }

    const QString objPath = directory.filePath(QStringLiteral("pts.obj"));
    {
        QFile f(objPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write("v 0 0 1\nv 1 0 2\nv 0 1 3\n");
    }

    const QString xyzPath = directory.filePath(QStringLiteral("grid.xyz"));
    {
        QFile f(xyzPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write("0 0 1\n1 0 2\n0 1 3\n1 1 4\n");
    }

    const QString depthPngPath = directory.filePath(QStringLiteral("depth.png"));
    {
        QImage d(4, 3, QImage::Format_Grayscale16);
        d.fill(1000);
        QVERIFY(d.save(depthPngPath, "PNG"));
    }

    const QString pgmP2Path = directory.filePath(QStringLiteral("depth_p2.pgm"));
    {
        QFile f(pgmP2Path);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write("P2\n2 2\n65535\n10 20 30 40\n");
    }

    const QString pgmP5Path = directory.filePath(QStringLiteral("depth_p5.pgm"));
    {
        QFile f(pgmP5Path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QByteArray("P5\n2 2\n255\n").append("\x01\x02\x03\x04", 4));
    }

    const QString csvPath = directory.filePath(QStringLiteral("range.csv"));
    {
        QFile f(csvPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write("Part\nFrame\n1\nY\\X,0,1\n0,1.0,2.0\n1,3.0,4.0\nEnd\n");
    }

    auto allocator = std::make_shared<ManagedTestAllocator>(16U * 1024U * 1024U);
    GraphicsFrameContext managedContext(allocator);
    const std::uint64_t domainId = managedContext.domainId();
    QVERIFY(domainId != 0U);

    const auto checkLoaded = [&](const GraphicsFrameFileLoadResult& loaded, const char* label) {
        QVERIFY2(loaded.succeeded(), qPrintable(QString::fromLatin1(label) + ": " + loaded.diagnostic));
        QVERIFY2(frameSpansBelongToDomain(loaded.frame, domainId), label);
        QVERIFY2(allocator->publishedBytes() + allocator->adoptedBytes() > 0U, label);
    };

    {
        checkLoaded(GraphicsInputFileLoader::loadFrame(pngPath, managedContext), "png");
        checkLoaded(GraphicsInputFileLoader::loadFrame(tiffPath, managedContext), "tiff-stack");
        checkLoaded(GraphicsInputFileLoader::loadFrame(bilevelTiffPath, managedContext), "tiff-bilevel");
        checkLoaded(GraphicsSceneFileIO::loadGraphicsFrame(gfdPath, managedContext), "gfd");
        checkLoaded(GraphicsSceneFileIO::loadVti(vtiPath, managedContext), "vti");
        checkLoaded(GraphicsSceneFileIO::loadVts(vtsPath, managedContext), "vts");
        checkLoaded(GraphicsSceneFileLoader::load(vtpPath, managedContext), "vtp");
        {
            const auto plyRes = GraphicsSceneFileLoader::load(plyPath, managedContext);
            checkLoaded(plyRes, "ply-organized");
            QVERIFY(plyRes.frame.hasRangeFrame());
            QVERIFY(plyRes.frame.hasSurfaceMesh());
        }
        checkLoaded(GraphicsSceneFileLoader::load(stlPath, managedContext), "stl");
        checkLoaded(GraphicsSceneFileLoader::load(objPath, managedContext), "obj");
        {
            const auto xyzRes = GraphicsSceneFileLoader::load(xyzPath, managedContext);
            checkLoaded(xyzRes, "xyz-organized");
            QVERIFY(xyzRes.frame.hasRangeFrame());
            QVERIFY(xyzRes.frame.hasPointCloud());
        }
        checkLoaded(GraphicsSceneFileLoader::load(depthPngPath, managedContext), "depth-png");
        checkLoaded(GraphicsSceneFileLoader::load(pgmP2Path, managedContext), "depth-p2");
        checkLoaded(GraphicsSceneFileLoader::load(pgmP5Path, managedContext), "depth-p5");
        checkLoaded(GraphicsSceneFileLoader::load(csvPath, managedContext), "range-csv");
    }

    // All frames were dropped; active published/adopted bytes must return to 0.
    QCOMPARE(allocator->writableBytes(), std::size_t(0));
    QCOMPARE(allocator->publishedBytes(), std::size_t(0));
    QCOMPARE(allocator->adoptedBytes(), std::size_t(0));
}

void GraphicsSceneFileLoaderTests::managedRecordOwnershipAndAlias()
{
    GraphicsFrameAssembler builder;
    makeRange().addTo(builder, "range", "Range");
    const auto source = std::move(builder).publish().value();
    auto bytes = std::make_shared<QByteArray>();
    QBuffer device(bytes.get());
    QVERIFY(device.open(QIODevice::ReadWrite));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(source, device).success);
    auto allocator = std::make_shared<ManagedTestAllocator>(1024U * 1024U);
    GraphicsFrameContext managed(allocator);
    QVERIFY(device.seek(0));
    const auto refused = GraphicsSceneFileIO::readGraphicsFrame(device, managed, bytes);
    QVERIFY(!refused.succeeded());
    QCOMPARE(refused.frameError, GraphicsFrameError::InvalidInput);
    QCOMPARE(allocator->managedBytes(), std::size_t(0));
    QVERIFY(device.seek(0));
    auto decoded = GraphicsSceneFileIO::readGraphicsFrame(device, managed);
    QVERIFY2(decoded.succeeded(), qPrintable(decoded.diagnostic));
    QVERIFY(frameSpansBelongToDomain(decoded.frame, managed.domainId()));
    auto retained = decoded.frame;
    const auto& heights = retained.ranges().front().payload.z.samples;
    QCOMPARE(samplesOf(retained, heights).data(), samplesOf(decoded.frame, heights).data());
    decoded.frame = {};
    QVERIFY(allocator->managedBytes() > 0U);
    QVERIFY(rangeSamples(retained).zValues == rangeSamples(source).zValues);
    retained = {};
    QCOMPARE(allocator->managedBytes(), std::size_t(0));
}

void GraphicsSceneFileLoaderTests::normalImageDecodeAllocatesOnceInDestinationContext()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    for (const auto format : {QImage::Format_Grayscale8, QImage::Format_Grayscale16,
                              QImage::Format_RGB888, QImage::Format_RGBA8888})
    {
        const QString path = directory.filePath(QStringLiteral("img-%1.png").arg(int(format)));
        QImage src(16, 12, format);
        src.fill(format == QImage::Format_Grayscale16 ? 0x1234 : 0x44);
        QVERIFY(src.save(path, "PNG"));

        auto counting = std::make_shared<CountingAllocator>();
        GraphicsFrameContext context(counting);
        const auto loaded = GraphicsInputFileLoader::loadFrame(path, context);
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        QCOMPARE(counting->allocateCalls, std::size_t(1));
        QCOMPARE(counting->totalRequestedBytes, imageBytes(loaded.frame).size());
    }
}

void GraphicsSceneFileLoaderTests::gfdVertexChannelsAreBoundedByTheVertexCount_data()
{
    QTest::addColumn<QString>("channel");
    QTest::newRow("surface scalars") << QStringLiteral("scalars");
    QTest::newRow("surface rgb") << QStringLiteral("surface rgb");
    QTest::newRow("point cloud rgb") << QStringLiteral("cloud rgb");
}

void GraphicsSceneFileLoaderTests::gfdVertexChannelsAreBoundedByTheVertexCount()
{
    QFETCH(const QString, channel);
    GraphicsFrameAssembler builder;
    QByteArray samples;
    if (channel == QLatin1String("scalars"))
    {
        const std::vector<float> values{101.25F, 202.5F, 303.75F};
        samples = QByteArray(reinterpret_cast<const char*>(values.data()), int(values.size() * sizeof(float)));
        SurfaceSamples mesh = makeSurface();
        mesh.scalarFields.push_back({"Height", values, {}});
        mesh.addTo(builder, "surface");
    }
    else
    {
        const bool surface = channel == QLatin1String("surface rgb");
        std::vector<std::uint8_t> rgb;
        for (int index = 0; index < (surface ? 9 : 6); ++index) rgb.push_back(std::uint8_t(171 + index));
        samples = QByteArray(reinterpret_cast<const char*>(rgb.data()), int(rgb.size()));
        if (surface)
        {
            SurfaceSamples mesh = makeSurface();
            mesh.rgb = rgb;
            mesh.addTo(builder, "surface");
        }
        else
        {
            CloudSamples cloud = makePointCloud();
            cloud.rgb = rgb;
            cloud.addTo(builder, "cloud");
        }
    }
    const GraphicsFrame frame = std::move(builder).publish().value();
    QByteArray encoded;
    QBuffer output(&encoded);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame, output).success);
    output.close();

    // The samples are a source component part. Its layout record before the part carries the declared size.
    const qsizetype dataAt = encoded.indexOf(samples);
    QVERIFY(dataAt > 0);
    QCOMPARE(encoded.indexOf(samples, dataAt + 1), qsizetype(-1));
    const QByteArray versionField = QByteArray::fromHex("01000000080000000100000000000000");
    const quint64 expectedPoints = channel == QLatin1String("cloud rgb") ? 2U : 3U;
    qsizetype layoutAt = -1;
    quint64 layoutLength = 0;
    GraphicsSampleComponentLayout changed;
    bool foundLayout = false;
    for (qsizetype at = encoded.indexOf(versionField); at >= 0 && at < dataAt;
         at = encoded.indexOf(versionField, at + 1))
    {
        if (at < 8) continue;
        const quint64 length = qFromLittleEndian<quint64>(encoded.constData() + at - 8);
        if (length == 0 || length > quint64(dataAt - at)) continue;
        const auto layout = readGraphicsSampleLayoutRecord(
            encoded.constData() + at, static_cast<std::size_t>(length));
        if (!layout.hasValue() || !layout.value().extent
            || layout.value().extent->width != expectedPoints) continue;
        layoutAt = at;
        layoutLength = length;
        changed = layout.value();
        foundLayout = true;
        break;
    }
    QVERIFY(foundLayout);
    QVERIFY(layoutAt >= 8);
    QVERIFY(layoutLength > 0 && layoutAt + qsizetype(layoutLength) <= encoded.size());
    QVERIFY(changed.extent.has_value() && !changed.parts.empty());
    constexpr quint64 extraElements = 1024 * 1024;
    changed.extent->width += extraElements;
    for (auto& part : changed.parts)
        if (part.extent) part.extent->width = changed.extent->width;
    std::vector<std::uint8_t> reencoded;
    const auto written = writeGraphicsSampleLayoutRecord(changed, reencoded);
    QVERIFY(written.hasValue());
    QCOMPARE(qsizetype(reencoded.size()), qsizetype(layoutLength));
    std::memcpy(encoded.data() + layoutAt, reencoded.data(), reencoded.size());

    // The blob bytes stay small; the declared component width alone claims far more
    // elements than the geometry has and must be refused without publishing a frame.
    auto allocator = std::make_shared<ManagedTestAllocator>(64U * 1024U);
    GraphicsFrameContext context(allocator);
    QBuffer input(&encoded);
    QVERIFY(input.open(QIODevice::ReadOnly));
    const auto loaded = GraphicsSceneFileIO::readGraphicsFrame(input, context);
    QVERIFY(!loaded.succeeded());
    QCOMPARE(loaded.error, GraphicsSceneFileError::InvalidData);
    QCOMPARE(loaded.frameError, GraphicsFrameError::InvalidInput);
    QCOMPARE(allocator->managedBytes(), std::size_t(0));
}

void GraphicsSceneFileLoaderTests::gfdHugeStoredCountsFailBeforeAllocation_data()
{
    QTest::addColumn<QString>("field");
    QTest::addColumn<quint64>("value");
    QTest::newRow("array beyond the file") << QStringLiteral("array") << (quint64(1) << 40U);
    // The source blob now stores its byte length directly; an oversized value must not be trusted.
    QTest::newRow("array bytes wrap") << QStringLiteral("array") << (quint64(1) << 62U) + 6U;
    QTest::newRow("largest array") << QStringLiteral("array") << (std::numeric_limits<quint64>::max)();
    QTest::newRow("largest string") << QStringLiteral("string") << (std::numeric_limits<quint64>::max)();
    const quint64 most = (std::numeric_limits<quint32>::max)();
    QTest::newRow("layout record") << QStringLiteral("layout") << most;
    QTest::newRow("resources") << QStringLiteral("resources") << most;
    QTest::newRow("sources") << QStringLiteral("sources") << most;
}

void GraphicsSceneFileLoaderTests::gfdHugeStoredCountsFailBeforeAllocation()
{
    QFETCH(const QString, field);
    QFETCH(const quint64, value);
    GraphicsFrameAssembler builder;
    const std::vector<float> xyz{11.5F, 12.5F, 13.5F, 14.5F, 15.5F, 16.5F};
    CloudSamples cloud;
    cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
    cloud.xyz = xyz;
    cloud.addTo(builder, "cloud");
    const GraphicsFrame frame = std::move(builder).publish().value();
    QByteArray encoded;
    QBuffer output(&encoded);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame, output).success);
    output.close();

    // Offsets from the documented container: a 43-byte header, then three empty strings, a zero
    // byte for a frame without a number, and the frame attribute, image, range and cloud counts.
    // The cloud samples are a source component part: its aligned blob stores the byte size directly.
    const qsizetype dataAt = encoded.indexOf(QByteArray(reinterpret_cast<const char*>(xyz.data()), 24));
    QVERIFY(dataAt > 0);
    constexpr qsizetype sourceCountAt = 11;
    constexpr qsizetype firstStringAt = 43;
    constexpr qsizetype cloudCountAt = firstStringAt + 3 * 8 + 1 + 3 * 4;
    if (field == QLatin1String("array"))
    {
        qsizetype countAt = -1;
        for (int padding = 0; padding < 8; ++padding)
            if (quint8(encoded[dataAt - padding - 1]) == padding
                && qFromLittleEndian<quint64>(encoded.constData() + dataAt - padding - 9) == 24U)
                countAt = dataAt - padding - 9;
        QVERIFY(countAt > 0);
        qToLittleEndian<quint64>(value, encoded.data() + countAt);
    }
    else if (field == QLatin1String("string"))
    {
        QCOMPARE(qFromLittleEndian<quint64>(encoded.constData() + firstStringAt), quint64(0));
        qToLittleEndian<quint64>(value, encoded.data() + firstStringAt);
    }
    else if (field == QLatin1String("layout"))
    {
        const QByteArray versionField = QByteArray::fromHex("01000000080000000100000000000000");
        const qsizetype layoutAt = encoded.indexOf(versionField);
        QVERIFY(layoutAt >= 8);
        qToLittleEndian<quint64>(value, encoded.data() + layoutAt - 8);
    }
    else
    {
        const qsizetype at = field == QLatin1String("resources") ? cloudCountAt : sourceCountAt;
        QCOMPARE(qFromLittleEndian<quint32>(encoded.constData() + at), quint32(1));
        qToLittleEndian<quint32>(quint32(value), encoded.data() + at);
    }

    auto allocator = std::make_shared<ManagedTestAllocator>(64U * 1024U);
    GraphicsFrameContext context(allocator);
    QBuffer input(&encoded);
    QVERIFY(input.open(QIODevice::ReadOnly));
    const auto loaded = GraphicsSceneFileIO::readGraphicsScene(input, context);
    QVERIFY(!loaded.succeeded());
    // An attempt to reserve the claimed bytes would report Capacity instead.
    QVERIFY(loaded.error == GraphicsSceneFileError::InvalidData || loaded.error == GraphicsSceneFileError::DecodeFailed);
    QCOMPARE(allocator->managedBytes(), std::size_t(0));
}

void GraphicsSceneFileLoaderTests::admissionFailuresPropagateTypedErrorsWithoutUnmanagedFallback()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    const QString pngPath = directory.filePath(QStringLiteral("normal.png"));
    QImage pngImg(32, 32, QImage::Format_RGBA8888);
    pngImg.fill(Qt::green);
    QVERIFY(pngImg.save(pngPath, "PNG"));

    const QString tiffPath = directory.filePath(QStringLiteral("native.tif"));
    QVERIFY(writeScalarTiff(tiffPath, {sampleBytes<float>({1, 2, 3, 4, 5, 6, 7, 8})}, {32}, {3}));

    const QString bilevelTiffPath = directory.filePath(QStringLiteral("bilevel.tif"));
    QVERIFY(writeDeclaredTiff(bilevelTiffPath, 32, 4, 16, QByteArray(16, '\xff'), std::nullopt, 1));

    const QString gfdPath = directory.filePath(QStringLiteral("scene.gfd"));
    {
        GraphicsFrameAssembler localBuilder(GraphicsFrameContext::local());
        addGraphicsImage(localBuilder, "image", graphicsImageFromQImage(localBuilder, pngImg).value(), "Image");
        QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(
                    std::move(localBuilder).publish().value(), gfdPath).success);
    }

    const QString vtiPath = directory.filePath(QStringLiteral("range.vti"));
    {
        GraphicsFrameAssembler localBuilder(GraphicsFrameContext::local());
        makeRange().addTo(localBuilder, "range", "Range");
        QVERIFY(GraphicsSceneFileIO::saveVti(
                    std::move(localBuilder).publish().value(), vtiPath).success);
    }

    const QString xyzPath = directory.filePath(QStringLiteral("pts.xyz"));
    {
        QFile f(xyzPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write("0 0 1\n1 0 2\n0 1 3\n1 1 4\n");
    }

    const QString depthPngPath = directory.filePath(QStringLiteral("depth.png"));
    {
        QImage d(16, 16, QImage::Format_Grayscale16);
        d.fill(500);
        QVERIFY(d.save(depthPngPath, "PNG"));
    }

    const QString pgmPath = directory.filePath(QStringLiteral("depth.pgm"));
    {
        QFile f(pgmPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write("P2\n4 4\n65535\n1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16\n");
    }

    const QString csvPath = directory.filePath(QStringLiteral("range.csv"));
    {
        QFile f(csvPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write("Part\nFrame\n1\nY\\X,0,1,2,3\n0,1,2,3,4\n1,5,6,7,8\nEnd\n");
    }

    // 1. Capacity refusal on tight Managed budget.
    {
        auto allocator = std::make_shared<ManagedTestAllocator>(8U);
        GraphicsFrameContext tightContext(allocator);

        for (const QString& p : {pngPath, tiffPath, bilevelTiffPath})
        {
            const auto res = GraphicsInputFileLoader::loadFrame(p, tightContext);
            QVERIFY(!res.succeeded());
            QCOMPARE(res.error, GraphicsSceneFileError::Capacity);
            QCOMPARE(res.frameError, GraphicsFrameError::Capacity);
            QVERIFY(!res.frame.isValid());
        }
        for (const QString& p : {gfdPath, vtiPath, xyzPath, depthPngPath, pgmPath, csvPath})
        {
            const auto res = GraphicsSceneFileLoader::load(p, tightContext);
            QVERIFY2(!res.succeeded(), qPrintable(p));
            QCOMPARE(res.error, GraphicsSceneFileError::Capacity);
            QCOMPARE(res.frameError, GraphicsFrameError::Capacity);
            QVERIFY(!res.frame.isValid());
        }
        QCOMPARE(allocator->managedBytes(), std::size_t(0));
    }

    // 2. Disconnected context refusal.
    {
        GraphicsFrameContext disconnected(nullptr);
        for (const QString& p : {pngPath, tiffPath, bilevelTiffPath})
        {
            const auto res = GraphicsInputFileLoader::loadFrame(p, disconnected);
            QVERIFY(!res.succeeded());
            QCOMPARE(res.error, GraphicsSceneFileError::Disconnected);
            QCOMPARE(res.frameError, GraphicsFrameError::Disconnected);
        }
        for (const QString& p : {gfdPath, vtiPath, xyzPath, depthPngPath, pgmPath, csvPath})
        {
            const auto res = GraphicsSceneFileLoader::load(p, disconnected);
            QVERIFY(!res.succeeded());
            QCOMPARE(res.error, GraphicsSceneFileError::Disconnected);
            QCOMPARE(res.frameError, GraphicsFrameError::Disconnected);
        }
    }

    // 3. Allocation failure refusal.
    {
        auto failing = std::make_shared<CountingAllocator>();
        failing->failWith = GraphicsFrameError::Allocation;
        GraphicsFrameContext failingContext(failing);
        for (const QString& p : {pngPath, tiffPath, bilevelTiffPath})
        {
            const auto res = GraphicsInputFileLoader::loadFrame(p, failingContext);
            QVERIFY(!res.succeeded());
            QCOMPARE(res.error, GraphicsSceneFileError::Allocation);
            QCOMPARE(res.frameError, GraphicsFrameError::Allocation);
        }
        for (const QString& p : {gfdPath, vtiPath, xyzPath, depthPngPath, pgmPath, csvPath})
        {
            const auto res = GraphicsSceneFileLoader::load(p, failingContext);
            QVERIFY(!res.succeeded());
            QCOMPARE(res.error, GraphicsSceneFileError::Allocation);
            QCOMPARE(res.frameError, GraphicsFrameError::Allocation);
        }
    }
}

void GraphicsSceneFileLoaderTests::vtpArraysGetNamesOfTheirOwn()
{
    auto poly = vtkSmartPointer<vtkPolyData>::New();
    auto points = vtkSmartPointer<vtkPoints>::New();
    for (int index = 0; index < 2; ++index) points->InsertNextPoint(double(index), 0.0, 1.0);
    poly->SetPoints(points);
    // The array without a name is the second one, so its replacement name is already taken by the first.
    for (const char* const name : {"scalar_1", static_cast<const char*>(nullptr), "Width"})
    {
        auto array = vtkSmartPointer<vtkFloatArray>::New();
        array->SetName(name);
        const float first = float(10 * poly->GetPointData()->GetNumberOfArrays());
        array->InsertNextValue(first);
        array->InsertNextValue(first + 1.0F);
        poly->GetPointData()->AddArray(array);
    }
    GraphicsFrameAssembler builder;
    QCOMPARE(VtkPolyDataGeometry::addPointCloud(builder, "cloud", "", "", poly, GraphicsLengthUnit::Unspecified),
             GraphicsFrameError::NoError);
    const auto frame = std::move(builder).publish();
    QVERIFY2(frame, frame.reason().c_str());
    const auto fields = cloudSamples(frame.value()).scalarFields;
    QCOMPARE(fields.size(), std::size_t{3});
    QCOMPARE(fields[0].name, std::string("scalar_1"));
    QCOMPARE(fields[1].name, std::string("scalar_1_"));
    QCOMPARE(fields[2].name, std::string("Width"));
    QVERIFY(fields[0].values == (std::vector<float>{0.0F, 1.0F}));
    QVERIFY(fields[1].values == (std::vector<float>{10.0F, 11.0F}));
    QVERIFY(fields[2].values == (std::vector<float>{20.0F, 21.0F}));
}

void GraphicsSceneFileLoaderTests::optionalChannelsDistinguishAbsenceFromAdmissionFailure()
{
    // 1. VtkPolyDataGeometry: 4 points (48 B) without optional arrays fits in 64 B,
    //    while adding optional RGB (12 B) or scalar field (16 B) exceeds 48 B and fails with Capacity.
    auto polyWithoutOptional = vtkSmartPointer<vtkPolyData>::New();
    auto pts = vtkSmartPointer<vtkPoints>::New();
    for (int i = 0; i < 4; ++i) pts->InsertNextPoint(double(i), 0.0, 1.0);
    polyWithoutOptional->SetPoints(pts);

    {
        auto allocator = std::make_shared<ManagedTestAllocator>(48U);
        GraphicsFrameContext context(allocator);
        GraphicsFrameAssembler builder(context);
        const auto error = VtkPolyDataGeometry::addPointCloud(
            builder, "cloud", "", "", polyWithoutOptional, GraphicsLengthUnit::Unspecified);
        QCOMPARE(error, GraphicsFrameError::NoError);
        const auto ok = std::move(builder).publish();
        QVERIFY(ok.hasValue());
        const auto cloud = cloudSamples(ok.value());
        QVERIFY(cloud.rgb.empty());
        QVERIFY(cloud.scalarFields.empty());
    }

    auto polyWithRgb = vtkSmartPointer<vtkPolyData>::New();
    polyWithRgb->DeepCopy(polyWithoutOptional);
    auto rgb = vtkSmartPointer<vtkUnsignedCharArray>::New();
    rgb->SetName("RGB");
    rgb->SetNumberOfComponents(3);
    rgb->SetNumberOfTuples(4);
    for (int i = 0; i < 4; ++i) rgb->SetTuple3(i, 255, 0, 0);
    polyWithRgb->GetPointData()->AddArray(rgb);

    {
        auto allocator = std::make_shared<ManagedTestAllocator>(48U);
        GraphicsFrameContext context(allocator);
        GraphicsFrameAssembler builder(context);
        const auto refused = VtkPolyDataGeometry::addPointCloud(
            builder, "cloud", "", "", polyWithRgb, GraphicsLengthUnit::Unspecified);
        QCOMPARE(refused, GraphicsFrameError::Capacity);
    }

    // 2. VTI optional Intensity channel: absent succeeds in the 16 B of the Range,
    //    present Intensity (extra 16 B) fails with Capacity instead of silently dropping Intensity.
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString vtiNoOpt = directory.filePath(QStringLiteral("noopt.vti"));
    const QString vtiWithOpt = directory.filePath(QStringLiteral("withopt.vti"));
    {
        auto img = vtkSmartPointer<vtkImageData>::New();
        img->SetDimensions(2, 2, 1);
        auto z = vtkSmartPointer<vtkFloatArray>::New();
        z->SetName("Range");
        z->SetNumberOfComponents(1);
        for (int i = 0; i < 4; ++i) z->InsertNextValue(float(i + 1));
        img->GetPointData()->AddArray(z);
        auto w = vtkSmartPointer<vtkXMLImageDataWriter>::New();
        w->SetFileName(QFile::encodeName(vtiNoOpt).constData());
        w->SetInputData(img);
        QVERIFY(w->Write() != 0);

        auto intensity = vtkSmartPointer<vtkFloatArray>::New();
        intensity->SetName("Intensity");
        intensity->SetNumberOfComponents(1);
        for (int i = 0; i < 4; ++i) intensity->InsertNextValue(float(i + 10));
        img->GetPointData()->AddArray(intensity);
        w->SetFileName(QFile::encodeName(vtiWithOpt).constData());
        QVERIFY(w->Write() != 0);
    }

    {
        auto allocator = std::make_shared<ManagedTestAllocator>(16U);
        GraphicsFrameContext context(allocator);
        const auto ok = GraphicsSceneFileIO::loadVti(vtiNoOpt, context);
        QVERIFY2(ok.succeeded(), qPrintable(ok.diagnostic));
        QVERIFY(!ok.frame.ranges().front().payload.intensity);

        const auto refused = GraphicsSceneFileIO::loadVti(vtiWithOpt, context);
        QVERIFY(!refused.succeeded());
        QCOMPARE(refused.error, GraphicsSceneFileError::Capacity);
        QCOMPARE(refused.frameError, GraphicsFrameError::Capacity);
    }
}

void GraphicsSceneFileLoaderTests::derivedBuildersReserveDirectlyInManagedContextWithoutCopies()
{
    auto allocator = std::make_shared<ManagedTestAllocator>(1024U * 1024U);
    GraphicsFrameContext managed(allocator);
    const std::uint64_t domainId = managed.domainId();

    auto counting = std::make_shared<CountingAllocator>();
    GraphicsFrameContext countingCtx(counting);

    // 1. RangeFrameGeometryBuilder::buildPointCloud & buildSurfaceMesh
    {
        GraphicsFrameAssembler rangeBuilder(managed);
        const std::array<float, 4> zData{1.0F, 2.0F, 3.0F, 4.0F};
        auto zRes = rangeBuilder.copy<float>(zData.data(), zData.size());
        QVERIFY(zRes.hasValue());
        const std::array<std::uint8_t, 12> rgbData{
            10U, 20U, 30U, 40U, 50U, 60U, 70U, 80U, 90U, 100U, 110U, 120U};
        auto rgbRes = rangeBuilder.copy<std::uint8_t>(rgbData.data(), rgbData.size());
        QVERIFY(rgbRes.hasValue());
        const std::array<float, 4> intData{5.0F, 6.0F, 7.0F, 8.0F};
        auto intRes = rangeBuilder.copy<float>(intData.data(), intData.size());
        QVERIFY(intRes.hasValue());
        RangeFrame range;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.width = 2;
        range.height = 2;
        addPlacedRange(rangeBuilder, "range", range, zRes.value(), intRes.value(), rgbRes.value(), "Range");
        const GraphicsFrame sourceFrame = std::move(rangeBuilder).publish().value();
        const auto srcRange = rangeSamples(sourceFrame);
        const GraphicsRangeHandle srcRangeHandle(sourceFrame, sourceFrame.ranges().front());

        {
            auto cloud = RangeFrameGeometryBuilder::buildPointCloud(managed, srcRangeHandle);
            QVERIFY(cloud.hasValue());
            auto mesh = RangeFrameGeometryBuilder::buildSurfaceMesh(managed, srcRangeHandle);
            QVERIFY(mesh.hasValue());
            const auto meshSamples = pointSamples(mesh.value());
            QCOMPARE(meshSamples.scalarFields.size(), std::size_t(2));
            QCOMPARE(meshSamples.scalarFields[0].name, std::string("Height"));
            QCOMPARE(meshSamples.scalarFields[1].name, std::string("Intensity"));
            QCOMPARE(meshSamples.scalarFields[1].values, srcRange.intensityValues);
            QVERIFY(frameSpansBelongToDomain(cloud.value().frame(), domainId));
            QVERIFY(frameSpansBelongToDomain(mesh.value().frame(), domainId));
            QCOMPARE(allocator->adoptedBytes(), std::size_t(0));
            QVERIFY(allocator->publishedBytes() > 0U);
        }

        // Verify direct reservation count (zero admitExternal) with CountingAllocator.
        counting->allocateCalls = 0;
        counting->admitExternalCalls = 0;
        {
            QVERIFY(RangeFrameGeometryBuilder::buildPointCloud(countingCtx, srcRangeHandle).hasValue());
            QVERIFY(RangeFrameGeometryBuilder::buildSurfaceMesh(countingCtx, srcRangeHandle).hasValue());
            QCOMPARE(counting->admitExternalCalls, std::size_t(0));
            // Exactly one direct destination reservation per output array:
            // cloud xyz/rgb/intensity; mesh xyz/tri/rgb/intensity. The Height
            // field refers to the mesh z channel, so it reserves no array.
            QCOMPARE(counting->allocateCalls, std::size_t(7));
        }
    }
    QCOMPARE(allocator->managedBytes(), std::size_t(0));

    // 2. GeometryRangeBuilder::restoreGrid writes directly into builder (0 admitExternal)
    {
        GraphicsFrameAssembler geomBuilder(managed);
        const std::array<float, 12> gridXyz{0.0F, 0.0F, 1.0F,
                                            1.0F, 0.0F, 2.0F,
                                            0.0F, 1.0F, 3.0F,
                                            1.0F, 1.0F, 4.0F};
        CloudSamples cloud;
        cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
        cloud.xyz.assign(gridXyz.begin(), gridXyz.end());
        SurfaceSamples mesh;
        mesh.lengthUnit = GraphicsLengthUnit::Millimeter;
        mesh.xyz = cloud.xyz;
        mesh.triangles = {0U, 1U, 3U, 0U, 3U, 2U};
        cloud.addTo(geomBuilder, "cloud", "Cloud");
        mesh.addTo(geomBuilder, "surface", "Surface");
        const GraphicsFrame geomFrame = std::move(geomBuilder).publish().value();
        const GraphicsPointCloudHandle geomCloud(geomFrame, geomFrame.pointClouds().front());
        const GraphicsSurfaceHandle geomSurface(geomFrame, geomFrame.surfaces().front());

        {
            GraphicsFrameAssembler outBuilder(managed);
            auto rCloud = GeometryRangeBuilder::restoreGrid(outBuilder, geomCloud);
            QVERIFY(rCloud.hasValue());
            auto rMesh = GeometryRangeBuilder::restoreGrid(outBuilder, geomSurface);
            QVERIFY(rMesh.hasValue());
            addGraphicsRange(outBuilder, "r-cloud", std::move(rCloud).value(), "RC");
            addGraphicsRange(outBuilder, "r-mesh", std::move(rMesh).value(), "RM");
            const GraphicsFrame restoredFrame = std::move(outBuilder).publish().value();
            QVERIFY(frameSpansBelongToDomain(restoredFrame, domainId));
            QCOMPARE(allocator->adoptedBytes(), std::size_t(0));
        }

        counting->allocateCalls = 0;
        counting->admitExternalCalls = 0;
        {
            GraphicsFrameAssembler countBuilder(countingCtx);
            QVERIFY(GeometryRangeBuilder::restoreGrid(countBuilder, geomCloud).hasValue());
            QCOMPARE(counting->admitExternalCalls, std::size_t(0));
            QCOMPARE(counting->allocateCalls, std::size_t(1));
        }

        // 3. GeometryRangeBuilder::projectIntoFrame on Managed context
        GraphicsFrame projected = geomFrame;
        GeometryRangeBuilder::ProjectionOptions opts;
        opts.plane = GeometryRangeBuilder::Plane::XY;
        opts.spacing = 1.0;
        const auto id = GeometryRangeBuilder::projectIntoFrame(managed, projected, "surface", opts);
        QVERIFY(id.hasValue());
        QVERIFY(frameSpansBelongToDomain(projected, domainId));
        QCOMPARE(allocator->adoptedBytes(), std::size_t(0));
        QCOMPARE(projected.ranges().size(), std::size_t(1));
    }
    QCOMPARE(allocator->managedBytes(), std::size_t(0));
}

void GraphicsSceneFileLoaderTests::derivedBuildersRefuseBudgetDisconnectAndAllocationWithoutFallback()
{
    GraphicsFrameAssembler localBuilder(GraphicsFrameContext::local());
    const std::array<float, 4> zData{1.0F, 2.0F, 3.0F, 4.0F};
    RangeSamples range;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.width = 2;
    range.height = 2;
    range.zValues.assign(zData.begin(), zData.end());
    const GraphicsRangeHandle rangeHandle = publishedRange(range);

    const std::array<float, 12> gridXyz{0.0F, 0.0F, 1.0F,
                                        1.0F, 0.0F, 2.0F,
                                        0.0F, 1.0F, 3.0F,
                                        1.0F, 1.0F, 4.0F};
    CloudSamples cloud;
    cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
    cloud.xyz.assign(gridXyz.begin(), gridXyz.end());
    SurfaceSamples mesh;
    mesh.lengthUnit = GraphicsLengthUnit::Millimeter;
    mesh.xyz = cloud.xyz;
    mesh.triangles = {0U, 1U, 3U, 0U, 3U, 2U};
    cloud.addTo(localBuilder, "cloud", "Cloud");
    mesh.addTo(localBuilder, "surface", "Surface");
    const GraphicsFrame localMeshFrame = std::move(localBuilder).publish().value();
    const GraphicsPointCloudHandle localCloud(localMeshFrame, localMeshFrame.pointClouds().front());
    const GraphicsSurfaceHandle localSurface(localMeshFrame, localMeshFrame.surfaces().front());

    // 1. Capacity refusal on tight Managed budget
    {
        auto tight = std::make_shared<ManagedTestAllocator>(8U);
        GraphicsFrameContext tightCtx(tight);
        GraphicsFrameAssembler builder(tightCtx);

        std::vector<std::size_t> starts{99U};
        const auto pcRes = RangeFrameGeometryBuilder::buildPointCloud(tightCtx, rangeHandle, true, &starts);
        QVERIFY(!pcRes.hasValue());
        QCOMPARE(pcRes.error(), GraphicsFrameError::Capacity);
        QVERIFY(starts.empty());

        const auto smRes = RangeFrameGeometryBuilder::buildSurfaceMesh(tightCtx, rangeHandle);
        QVERIFY(!smRes.hasValue());
        QCOMPARE(smRes.error(), GraphicsFrameError::Capacity);

        const auto rgCloud = GeometryRangeBuilder::restoreGrid(builder, localCloud);
        QVERIFY(!rgCloud.hasValue());
        QCOMPARE(rgCloud.error(), GraphicsFrameError::Capacity);

        const auto rgMesh = GeometryRangeBuilder::restoreGrid(builder, localSurface);
        QVERIFY(!rgMesh.hasValue());
        QCOMPARE(rgMesh.error(), GraphicsFrameError::Capacity);

        GeometryRangeBuilder::ProjectionOptions opts;
        const auto projRes = GeometryRangeBuilder::project(builder, localCloud, opts);
        QVERIFY(!projRes.hasValue());
        QCOMPARE(projRes.error(), GraphicsFrameError::Capacity);

        QCOMPARE(builder.openWriteRegions(), std::size_t(0));
        QCOMPARE(tight->managedBytes(), std::size_t(0));
    }

    // 2. Disconnected context refusal
    {
        GraphicsFrameContext disconnected(nullptr);
        GraphicsFrameAssembler builder(disconnected);
        QCOMPARE(RangeFrameGeometryBuilder::buildPointCloud(disconnected, rangeHandle).error(), GraphicsFrameError::Disconnected);
        QCOMPARE(RangeFrameGeometryBuilder::buildSurfaceMesh(disconnected, rangeHandle).error(), GraphicsFrameError::Disconnected);
        QCOMPARE(GeometryRangeBuilder::restoreGrid(builder, localCloud).error(), GraphicsFrameError::Disconnected);
        QCOMPARE(GeometryRangeBuilder::restoreGrid(builder, localSurface).error(), GraphicsFrameError::Disconnected);
        GeometryRangeBuilder::ProjectionOptions opts;
        QCOMPARE(GeometryRangeBuilder::project(builder, localCloud, opts).error(), GraphicsFrameError::Disconnected);

        GraphicsFrame copy = localMeshFrame;
        const auto intoRes = GeometryRangeBuilder::projectIntoFrame(disconnected, copy, "surface", opts);
        QVERIFY(!intoRes.hasValue());
        QCOMPARE(intoRes.error(), GraphicsFrameError::Disconnected);
        QVERIFY(!copy.hasRangeFrame());
    }

    // 3. Allocation failure refusal
    {
        auto failing = std::make_shared<CountingAllocator>();
        failing->failWith = GraphicsFrameError::Allocation;
        GraphicsFrameContext failingCtx(failing);
        GraphicsFrameAssembler builder(failingCtx);
        QCOMPARE(RangeFrameGeometryBuilder::buildPointCloud(failingCtx, rangeHandle).error(), GraphicsFrameError::Allocation);
        QCOMPARE(RangeFrameGeometryBuilder::buildSurfaceMesh(failingCtx, rangeHandle).error(), GraphicsFrameError::Allocation);
        QCOMPARE(GeometryRangeBuilder::restoreGrid(builder, localCloud).error(), GraphicsFrameError::Allocation);
        QCOMPARE(GeometryRangeBuilder::restoreGrid(builder, localSurface).error(), GraphicsFrameError::Allocation);
        GeometryRangeBuilder::ProjectionOptions opts;
        QCOMPARE(GeometryRangeBuilder::project(builder, localCloud, opts).error(), GraphicsFrameError::Allocation);
    }

    // 4. File loader: organized grid refuses tight budget for restored RangeFrame without partial frame,
    //    whereas unorganized STL fits in geometry-only budget.
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString xyzPath = directory.filePath(QStringLiteral("grid.xyz"));
    {
        QFile f(xyzPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write("0 0 1\n1 0 2\n0 1 3\n1 1 4\n");
    }
    const QString stlPath = directory.filePath(QStringLiteral("tri.stl"));
    {
        QFile f(stlPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write("solid tri\nfacet normal 0 0 1\nouter loop\n"
                "vertex 0 0 0\nvertex 1 0 0\nvertex 0 1 0\n"
                "endloop\nendfacet\nendsolid tri\n");
    }

    // XYZ 4 points = 96 B adopted (double coordinates); restored RangeFrame = 32 B (double heights).
    // Budget 96 B allows cloud, refuses range.
    {
        auto tightForRange = std::make_shared<ManagedTestAllocator>(96U);
        GraphicsFrameContext tightCtx(tightForRange);
        const auto xyzRes = GraphicsSceneFileLoader::load(xyzPath, tightCtx);
        QVERIFY(!xyzRes.succeeded());
        QCOMPARE(xyzRes.error, GraphicsSceneFileError::Capacity);
        QCOMPARE(xyzRes.frameError, GraphicsFrameError::Capacity);
        QCOMPARE(tightForRange->managedBytes(), std::size_t(0));
    }

    // Unorganized STL: 3 points (36 B) + 1 triangle (12 B) = 48 B. Must succeed without attempting RangeFrame.
    {
        auto exactForStl = std::make_shared<ManagedTestAllocator>(48U);
        GraphicsFrameContext exactCtx(exactForStl);
        const auto stlRes = GraphicsSceneFileLoader::load(stlPath, exactCtx);
        QVERIFY2(stlRes.succeeded(), qPrintable(stlRes.diagnostic));
        QVERIFY(stlRes.frame.hasSurfaceMesh());
        QVERIFY(!stlRes.frame.hasRangeFrame());
    }
}


void GraphicsSceneFileLoaderTests::damagedDepthPngIsRejected()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("broken.png"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QVERIFY(file.write(QByteArray("\x89PNG\r\n\x1a\n", 8)) == 8);
    file.close();
    const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
    QVERIFY(!loaded.succeeded());
    QCOMPARE(loaded.error, GraphicsSceneFileError::DecodeFailed);
    QVERIFY(!loaded.diagnostic.isEmpty());
}

void GraphicsSceneFileLoaderTests::damagedPlyHeadersAndBodiesAreRejected()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const std::vector<QByteArray> inputs{
        QByteArray("ply\nformat ascii 1.0\nproperty float x\nelement vertex 1\nproperty float y\nproperty float z\nend_header\n0 0 0\n"),
        QByteArray("ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\nelement face 1\nproperty list uchar int vertex_indices\nproperty uchar intensity\nend_header\n0 0 0\n1 0 0\n0 1 0\n3 0 1 2\n"),
        QByteArray("ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\nelement face 1\nproperty list uchar int vertex_indices\nend_header\n0 0 0\n1 0 0\n0 1 0\n3 0 1 3\n"),
        QByteArray("ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\nelement face 1\nproperty list uchar int vertex_indices\nend_header\n0 0 0\n1 0 0\n0 1 0\n-1 0 1 2\n"),
        QByteArray("ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\nelement face 1\nproperty list uchar int vertex_indices\nend_header\n0 0 0\n1 0 0\n0 1 0\n2147483647 0 1 2\n"),
        QByteArray("ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\nelement face 1\nproperty list uchar int vertex_indices\nend_header\n0 0 0\n1 0 0\n0 1 0\n3 0 1 999999\n"),
        QByteArray("ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\nelement face -1\nproperty list uchar int vertex_indices\nend_header\n0 0 0\n1 0 0\n0 1 0\n"),
        QByteArray("ply\nformat ascii 1.0\nelement vertex 2147483647\nproperty float x\nproperty float y\nproperty float z\nend_header\n0 0 0\n"),
        QByteArray("ply\nformat binary_little_endian 1.0\nelement vertex 2\nproperty float x\nproperty float y\nproperty float z\nend_header\n12345678")
    };
    int index = 0;
    for (const QByteArray& bytes : inputs)
    {
        const QString path = directory.filePath(QStringLiteral("damaged_%1.ply").arg(index++));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(bytes), qint64(bytes.size()));
        file.close();
        const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
        QVERIFY2(!loaded.succeeded(), qPrintable(path));
        QVERIFY(!loaded.diagnostic.isEmpty());
    }
}

void GraphicsSceneFileLoaderTests::validPlyKeepsPrecisionPropertiesPolygonsAndUnits()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("polygon.ply"));
    const QByteArray content =
        "ply\nformat ascii 1.0\ncomment PlaygroundCoordinateUnit nm\n"
        "element vertex 4\nproperty double x\nproperty double y\nproperty double z\n"
        "property uchar red\nproperty uchar green\nproperty uchar blue\n"
        "property float nx\nproperty float ny\nproperty float nz\n"
        "property float Height\nproperty float Confidence\n"
        "element face 1\nproperty list uchar int vertex_indices\nend_header\n"
        "0 0 1 10 20 30 0 0 1 5 0.125\n1000 0 2 40 50 60 0 0 1 6 0.25\n"
        "0 1000 3 70 80 90 0 0 1 7 0.5\n1000 1000 4 100 110 120 0 0 1 8 0.875\n"
        "4 0 1 3 2\n";
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(content), qint64(content.size()));
    file.close();
    const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.kind, GraphicsSceneFileKind::SurfaceMesh);
    const SurfaceSamples mesh = surfaceSamples(loaded.frame);
    QCOMPARE(mesh.lengthUnit, GraphicsLengthUnit::Nanometer);
    QCOMPARE(mesh.triangles.size(), std::size_t(6));
    QCOMPARE(mesh.rgb.size(), std::size_t(12));
    QCOMPARE(mesh.rgb[0], std::uint8_t(10));
    QCOMPARE(mesh.rgb[11], std::uint8_t(120));
    QCOMPARE(mesh.scalarFields.size(), std::size_t(2));
    QCOMPARE(mesh.scalarFields[0].name, std::string("Height"));
    QCOMPARE(mesh.scalarFields[0].values.size(), std::size_t(4));
    QCOMPARE(mesh.scalarFields[0].values[0], 5.0F);
    QCOMPARE(mesh.scalarFields[0].values[3], 8.0F);
    QCOMPARE(mesh.scalarFields[1].name, std::string("Confidence"));
    QCOMPARE(mesh.xyz[3], 1000.0F);
    QVERIFY(loaded.frame.hasRangeFrame());

    const auto savedMesh = GraphicsSceneFileIO::savePly(
        loaded.frame, directory.filePath(QStringLiteral("mesh-roundtrip.ply")),
        GraphicsDisplayMode::Surface3D);
    QVERIFY2(savedMesh.success, qPrintable(savedMesh.error));
    const auto reopenedMesh = GraphicsSceneFileLoader::load(savedMesh.filePath, GraphicsFrameContext::local());
    QVERIFY2(reopenedMesh.succeeded(), qPrintable(reopenedMesh.diagnostic));
    QCOMPARE(reopenedMesh.kind, GraphicsSceneFileKind::SurfaceMesh);
    const auto meshAgain = surfaceSamples(reopenedMesh.frame);
    QCOMPARE(meshAgain.lengthUnit, mesh.lengthUnit);
    QVERIFY(meshAgain.xyz == mesh.xyz);
    QVERIFY(meshAgain.rgb == mesh.rgb);
    QVERIFY(meshAgain.triangles == mesh.triangles);
    QCOMPARE(mesh.scalarFields.size(), std::size_t{2});
    QCOMPARE(meshAgain.scalarFields.size(), mesh.scalarFields.size());
    for (std::size_t index = 0; index < mesh.scalarFields.size(); ++index)
    {
        QCOMPARE(meshAgain.scalarFields[index].name, mesh.scalarFields[index].name);
        QVERIFY(meshAgain.scalarFields[index].values == mesh.scalarFields[index].values);
    }

    // An explicitly selected points view of a mesh-only frame still contains
    // the same source vertex measurements, just without triangle topology.
    GraphicsFrameAssembler surfaceOnly;
    mesh.addTo(surfaceOnly, "surface", "Surface");
    const auto surfaceFrame = std::move(surfaceOnly).publish().value();
    const auto savedAsPoints = GraphicsSceneFileIO::savePly(
        surfaceFrame, directory.filePath(QStringLiteral("mesh-as-points.ply")),
        GraphicsDisplayMode::PointCloud3D);
    QVERIFY2(savedAsPoints.success, qPrintable(savedAsPoints.error));
    const auto meshPoints = GraphicsSceneFileLoader::load(savedAsPoints.filePath, GraphicsFrameContext::local());
    QVERIFY2(meshPoints.succeeded(), qPrintable(meshPoints.diagnostic));
    QCOMPARE(meshPoints.kind, GraphicsSceneFileKind::PointCloud);
    const auto pointData = cloudSamples(meshPoints.frame);
    QCOMPARE(pointData.lengthUnit, mesh.lengthUnit);
    QVERIFY(pointData.xyz == mesh.xyz);
    QVERIFY(pointData.rgb == mesh.rgb);
    QCOMPARE(pointData.scalarFields.size(), std::size_t{2});
    QCOMPARE(pointData.scalarFields[0].name, std::string("Height"));
    QVERIFY(pointData.scalarFields[0].values == mesh.scalarFields[0].values);
    QCOMPARE(pointData.scalarFields[1].name, std::string("Confidence"));
    QVERIFY(pointData.scalarFields[1].values == mesh.scalarFields[1].values);

    // Two Height fields in a surface are refused at publish before any export.
    SurfaceSamples twoHeights = mesh;
    twoHeights.scalarFields[1].name = "Height";
    GraphicsFrameAssembler twoHeightBuilder;
    twoHeights.addTo(twoHeightBuilder, "surface", "Surface");
    const auto twoHeightFrame = std::move(twoHeightBuilder).publish();
    QVERIFY(!twoHeightFrame);
    QVERIFY(twoHeightFrame.reason().find("surface") != std::string::npos);
    QVERIFY(twoHeightFrame.reason().find("two scalar fields have the same name") != std::string::npos);

    GraphicsFrameAssembler builder;
    CloudSamples cloud = makePointCloud();
    cloud.lengthUnit = GraphicsLengthUnit::Micrometer;
    cloud.rgb = {1U, 2U, 3U, 4U, 5U, 6U};
    cloud.scalarFields.push_back({"Intensity", {1.23456788F, -2.5F}, {}});
    cloud.scalarFields.push_back({"Confidence", {0.25F, 0.875F}, {}});
    cloud.addTo(builder, "cloud", "Cloud");
    const auto saved = GraphicsSceneFileIO::savePly(
        std::move(builder).publish().value(), directory.filePath(QStringLiteral("cloud.ply")),
        GraphicsDisplayMode::PointCloud3D);
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto roundTrip = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY2(roundTrip.succeeded(), qPrintable(roundTrip.diagnostic));
    const auto cloudAgain = cloudSamples(roundTrip.frame);
    QCOMPARE(cloudAgain.lengthUnit, GraphicsLengthUnit::Micrometer);
    QVERIFY(cloudAgain.xyz == cloud.xyz);
    QVERIFY(cloudAgain.rgb == cloud.rgb);
    QCOMPARE(cloudAgain.scalarFields.size(), cloud.scalarFields.size());
    for (std::size_t index = 0; index < cloud.scalarFields.size(); ++index)
    {
        QCOMPARE(cloudAgain.scalarFields[index].name, cloud.scalarFields[index].name);
        QVERIFY(cloudAgain.scalarFields[index].values == cloud.scalarFields[index].values);
    }

    cloud.scalarFields.front().name = "Mean Intensity";
    GraphicsFrameAssembler namedBuilder;
    cloud.addTo(namedBuilder, "cloud", "Cloud");
    const QString unavailablePath = directory.filePath(QStringLiteral("unrepresentable.ply"));
    const auto unavailable = GraphicsSceneFileIO::savePly(
        std::move(namedBuilder).publish().value(), unavailablePath, GraphicsDisplayMode::PointCloud3D);
    QVERIFY(!unavailable.success);
    QVERIFY(unavailable.error.contains(QStringLiteral("GFD")));
    QVERIFY(!QFile::exists(unavailablePath));
}

void GraphicsSceneFileLoaderTests::validPlyBinaryEndiannessAndTypes()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    for (const bool bigEndian : {false, true})
    {
        const QString path = directory.filePath(bigEndian ? QStringLiteral("big.ply") : QStringLiteral("little.ply"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        const QByteArray header = bigEndian
            ? "ply\nformat binary_big_endian 1.0\ncomment unit um\nelement vertex 3\nproperty double x\nproperty double y\nproperty double z\nproperty uchar red\nproperty uchar green\nproperty uchar blue\nproperty int group\nelement face 1\nproperty list uchar int vertex_indices\nend_header\n"
            : "ply\nformat binary_little_endian 1.0\ncomment unit um\nelement vertex 3\nproperty double x\nproperty double y\nproperty double z\nproperty uchar red\nproperty uchar green\nproperty uchar blue\nproperty int group\nelement face 1\nproperty list uchar int vertex_indices\nend_header\n";
        QVERIFY(file.write(header) == header.size());
        QDataStream stream(&file);
        stream.setByteOrder(bigEndian ? QDataStream::BigEndian : QDataStream::LittleEndian);
        stream.setFloatingPointPrecision(QDataStream::DoublePrecision);
        for (int index = 0; index < 3; ++index)
        {
            stream << double(0.5 * index) << double(index) << double(1.25 + index);
            stream << quint8(10 + index) << quint8(20 + index) << quint8(30 + index);
            stream << qint32(100 + index);
        }
        stream << quint8(3) << qint32(0) << qint32(1) << qint32(2);
        QCOMPARE(stream.status(), QDataStream::Ok);
        file.close();
        const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        QCOMPARE(loaded.kind, GraphicsSceneFileKind::SurfaceMesh);
        const auto mesh = surfaceSamples(loaded.frame);
        QCOMPARE(mesh.lengthUnit, GraphicsLengthUnit::Micrometer);
        QCOMPARE(mesh.triangles.size(), std::size_t(3));
        QCOMPARE(mesh.xyz[0], 0.0F);
        QCOMPARE(mesh.xyz[3], 0.5F);
        QCOMPARE(mesh.xyz[4], 1.0F);
        QCOMPARE(mesh.xyz[5], 2.25F);
        QCOMPARE(mesh.rgb[0], std::uint8_t(10));
        QCOMPARE(mesh.rgb[8], std::uint8_t(32));
        QCOMPARE(mesh.scalarFields.size(), std::size_t(1));
        QCOMPARE(mesh.scalarFields[0].name, std::string("group"));
        QCOMPARE(mesh.scalarFields[0].values[2], 102.0F);
    }
}

void GraphicsSceneFileLoaderTests::damagedPolydataTopologyIsRejected()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString objPath = directory.filePath(QStringLiteral("bad.obj"));
    {
        QFile file(objPath);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
        file.write("v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 999\n");
    }
    const auto obj = GraphicsSceneFileLoader::load(objPath, GraphicsFrameContext::local());
    QVERIFY(!obj.succeeded());
    QCOMPARE(obj.frameError, GraphicsFrameError::InvalidInput);
    const QString vtpPath = directory.filePath(QStringLiteral("bad.vtp"));
    {
        QFile file(vtpPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(R"XML(<?xml version="1.0"?>
<VTKFile type="PolyData" version="0.1" byte_order="LittleEndian">
<PolyData><Piece NumberOfPoints="3" NumberOfVerts="0" NumberOfLines="0" NumberOfStrips="0" NumberOfPolys="1">
<Points><DataArray type="Float32" Name="Points" NumberOfComponents="3" format="ascii">0 0 0 1 0 0 0 1 0</DataArray></Points>
<Polys><DataArray type="Int32" Name="connectivity" format="ascii">0 1 999</DataArray><DataArray type="Int32" Name="offsets" format="ascii">3</DataArray></Polys>
</Piece></PolyData></VTKFile>)XML");
    }
    const auto vtp = GraphicsSceneFileLoader::load(vtpPath, GraphicsFrameContext::local());
    QVERIFY(!vtp.succeeded());
    QCOMPARE(vtp.frameError, GraphicsFrameError::InvalidInput);
}

void GraphicsSceneFileLoaderTests::damagedVtkXmlInputsAreRejected()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QByteArray corruptedStringRaw;
    {
        QDataStream stream(&corruptedStringRaw, QIODevice::WriteOnly);
        stream.setByteOrder(QDataStream::LittleEndian);
        stream << quint32(11);
        corruptedStringRaw.append("RangeFrameX", 11);
    }
    const QByteArray corruptedStringBase64 = corruptedStringRaw.toBase64();
    std::vector<std::pair<QString, QByteArray>> inputs;
    inputs.push_back({QStringLiteral("huge_components.vtp"), QByteArray(
        "<?xml version=\"1.0\"?>\n<VTKFile type=\"PolyData\" version=\"0.1\" byte_order=\"LittleEndian\">\n"
        "<PolyData><Piece NumberOfPoints=\"4\" NumberOfVerts=\"0\" NumberOfLines=\"0\" NumberOfStrips=\"0\" NumberOfPolys=\"1\">\n"
        "<PointData><DataArray type=\"Float32\" Name=\"Height\" format=\"ascii\">1 2 3 4</DataArray></PointData>\n"
        "<Points><DataArray type=\"Float32\" Name=\"Points\" NumberOfComponents=\"2147483647\" format=\"ascii\">0 0 1 1 0 2 0 1 3 1 1 4</DataArray></Points>\n"
        "<Polys><DataArray type=\"Int32\" Name=\"connectivity\" format=\"ascii\">0 1 2</DataArray>"
        "<DataArray type=\"Int32\" Name=\"offsets\" format=\"ascii\">3</DataArray></Polys>\n"
        "</Piece></PolyData></VTKFile>")});
    inputs.push_back({QStringLiteral("huge_components.vts"), QByteArray(
        "<?xml version=\"1.0\"?>\n<VTKFile type=\"StructuredGrid\" version=\"0.1\" byte_order=\"LittleEndian\">\n"
        "<StructuredGrid WholeExtent=\"0 1 0 1 0 0\"><Piece Extent=\"0 1 0 1 0 0\">\n"
        "<PointData><DataArray type=\"Float32\" Name=\"Range\" format=\"ascii\">1 2 3 4</DataArray></PointData>\n"
        "<Points><DataArray type=\"Float32\" Name=\"Points\" NumberOfComponents=\"99999999999999999999\" format=\"ascii\">0 0 1 1 0 2 0 1 3 1 1 4</DataArray></Points>\n"
        "</Piece></StructuredGrid></VTKFile>")});
    inputs.push_back({QStringLiteral("huge_string_tuples.vti"), QByteArray(
        "<?xml version=\"1.0\"?>\n<VTKFile type=\"ImageData\" version=\"0.1\" byte_order=\"LittleEndian\">\n"
        "<ImageData WholeExtent=\"0 1 0 1 0 0\"><FieldData><Array type=\"String\" Name=\"X\" NumberOfTuples=\"2147483647\" format=\"ascii\">0</Array></FieldData>\n"
        "<Piece Extent=\"0 1 0 1 0 0\"><PointData><DataArray type=\"Float32\" Name=\"Range\" format=\"ascii\">1 2 3 4</DataArray></PointData></Piece>\n"
        "</ImageData></VTKFile>")});
    inputs.push_back({QStringLiteral("negative_tuples.vti"), QByteArray(
        "<?xml version=\"1.0\"?>\n<VTKFile type=\"ImageData\" version=\"0.1\" byte_order=\"LittleEndian\">\n"
        "<ImageData WholeExtent=\"0 1 0 1 0 0\"><FieldData><Array type=\"String\" Name=\"X\" NumberOfTuples=\"-1\" format=\"ascii\">0</Array></FieldData>\n"
        "<Piece Extent=\"0 1 0 1 0 0\"><PointData><DataArray type=\"Float32\" Name=\"Range\" format=\"ascii\">1 2 3 4</DataArray></PointData></Piece>\n"
        "</ImageData></VTKFile>")});
    inputs.push_back({QStringLiteral("negative_points.vtp"), QByteArray(
        "<?xml version=\"1.0\"?>\n<VTKFile type=\"PolyData\" version=\"0.1\" byte_order=\"LittleEndian\">\n"
        "<PolyData><Piece NumberOfPoints=\"-1\" NumberOfVerts=\"0\" NumberOfLines=\"0\" NumberOfStrips=\"0\" NumberOfPolys=\"0\">\n"
        "<Points><DataArray type=\"Float32\" Name=\"Points\" NumberOfComponents=\"3\" format=\"ascii\">0 0 0</DataArray></Points>\n"
        "</Piece></PolyData></VTKFile>")});
    inputs.push_back({QStringLiteral("huge_lines.vtp"), QByteArray(
        "<?xml version=\"1.0\"?>\n<VTKFile type=\"PolyData\" version=\"0.1\" byte_order=\"LittleEndian\">\n"
        "<PolyData><Piece NumberOfPoints=\"4\" NumberOfVerts=\"0\" NumberOfLines=\"4294967296\" NumberOfStrips=\"0\" NumberOfPolys=\"0\">\n"
        "<Points><DataArray type=\"Float32\" Name=\"Points\" NumberOfComponents=\"3\" format=\"ascii\">0 0 1 1 0 2 0 1 3 1 1 4</DataArray></Points>\n"
        "<Lines><DataArray type=\"Int32\" Name=\"connectivity\" format=\"ascii\">0 1</DataArray><DataArray type=\"Int32\" Name=\"offsets\" format=\"ascii\">2</DataArray></Lines>\n"
        "</Piece></PolyData></VTKFile>")});
    inputs.push_back({QStringLiteral("compressed_header.vti"), QByteArray(
        "<?xml version=\"1.0\"?>\n<VTKFile type=\"ImageData\" version=\"0.1\" byte_order=\"LittleEndian\" header_type=\"UInt32\" compressor=\"vtkZLibDataCompressor\">\n"
        "<ImageData WholeExtent=\"0 1 0 1 0 0\"><Piece Extent=\"0 1 0 1 0 0\"><PointData>\n"
        "<DataArray type=\"Float32\" Name=\"Range\" format=\"appended\" offset=\"0\"/>\n"
        "</PointData></Piece></ImageData>\n<AppendedData encoding=\"base64\">_AAAAQAQAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA==</AppendedData>\n</VTKFile>")});
    inputs.push_back({QStringLiteral("huge_extent.vti"), QByteArray(
        "<?xml version=\"1.0\"?>\n<VTKFile type=\"ImageData\" version=\"0.1\" byte_order=\"LittleEndian\">\n"
        "<ImageData WholeExtent=\"0 2147483647 0 1 0 0\"><Piece Extent=\"0 1 0 1 0 0\"><PointData>\n"
        "<DataArray type=\"Float32\" Name=\"Range\" format=\"ascii\">1 2 3 4</DataArray>\n"
        "</PointData></Piece></ImageData></VTKFile>")});
    inputs.push_back({QStringLiteral("misaligned_offset.vts"), QByteArray(
        "<?xml version=\"1.0\"?>\n<VTKFile type=\"StructuredGrid\" version=\"0.1\" byte_order=\"LittleEndian\">\n"
        "<StructuredGrid WholeExtent=\"0 1 0 1 0 0\"><FieldData><Array type=\"String\" Name=\"PlaygroundFormat\" NumberOfTuples=\"1\" format=\"appended\" offset=\"1\"/></FieldData>\n"
        "<Piece Extent=\"0 1 0 1 0 0\"><PointData><DataArray type=\"Float32\" Name=\"Range\" format=\"ascii\">1 2 3 4</DataArray></PointData>\n"
        "<Points><DataArray type=\"Float32\" Name=\"Points\" NumberOfComponents=\"3\" format=\"ascii\">0 0 0 1 0 0 0 1 0 1 1 0</DataArray></Points></Piece>\n"
        "</StructuredGrid><AppendedData encoding=\"base64\">_CwAAAFJhbmdlRnJhbWUA</AppendedData></VTKFile>")});
    {
        QByteArray badString;
        badString += "<?xml version=\"1.0\"?>\n<VTKFile type=\"ImageData\" version=\"0.1\" byte_order=\"LittleEndian\">\n";
        badString += "<ImageData WholeExtent=\"0 1 0 1 0 0\"><FieldData><Array type=\"String\" Name=\"PlaygroundFormat\" NumberOfTuples=\"1\" format=\"appended\" offset=\"0\"/></FieldData>\n";
        badString += "<Piece Extent=\"0 1 0 1 0 0\"><PointData><DataArray type=\"Float32\" Name=\"Range\" format=\"ascii\">1 2 3 4</DataArray></PointData></Piece>\n";
        badString += "</ImageData><AppendedData encoding=\"base64\">_";
        badString += corruptedStringBase64;
        badString += "</AppendedData></VTKFile>";
        inputs.push_back({QStringLiteral("bad_string.vti"), badString});
    }
    int index = 0;
    for (const auto& [name, bytes] : inputs)
    {
        const QString path = directory.filePath(name);
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(bytes), qint64(bytes.size()));
        file.close();
        const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
        QVERIFY2(!loaded.succeeded(), qPrintable(name));
        QVERIFY2(!loaded.diagnostic.isEmpty(), qPrintable(name));
        ++index;
    }
}

void GraphicsSceneFileLoaderTests::validVtkXmlWriterModesLoad()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(2, 2, 1);
    auto range = vtkSmartPointer<vtkFloatArray>::New();
    range->SetName("Range");
    range->SetNumberOfTuples(4);
    const std::vector<float> values{1.0F, 2.0F, 3.0F, 4.0F};
    for (int index = 0; index < 4; ++index) range->SetValue(index, values[static_cast<std::size_t>(index)]);
    image->GetPointData()->AddArray(range);
    int count = 0;
    for (const bool enabled : {true, false})
    {
        for (const int compressorType : {int(vtkXMLWriter::NONE), int(vtkXMLWriter::ZLIB),
                                          int(vtkXMLWriter::LZ4), int(vtkXMLWriter::LZMA)})
        {
            for (const int dataMode : {int(vtkXMLWriter::Ascii), int(vtkXMLWriter::Binary),
                                       int(vtkXMLWriter::Appended)})
            {
                auto writer = vtkSmartPointer<vtkXMLImageDataWriter>::New();
                const QString path = directory.filePath(QStringLiteral("mode_%1.vti").arg(count++));
                writer->SetFileName(QFile::encodeName(path).constData());
                writer->SetInputData(image);
                writer->SetDataMode(dataMode);
                writer->SetCompressorType(compressorType);
                writer->SetEncodeAppendedData(enabled);
                writer->SetHeaderType(count % 2 == 0 ? vtkXMLWriter::UInt64 : vtkXMLWriter::UInt32);
                QVERIFY2(writer->Write() == 1, qPrintable(path));
                const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
                QVERIFY2(loaded.succeeded(), qPrintable(path + QStringLiteral(": ") + loaded.diagnostic));
                QVERIFY(loaded.frame.hasRangeFrame());
                QVERIFY(rangeSamples(loaded.frame).zValues == values);
            }
        }
    }
}

void GraphicsSceneFileLoaderTests::damagedBmpAndJpegHeadersAreRejected()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString bmpPath = directory.filePath(QStringLiteral("huge.bmp"));
    {
        QByteArray header;
        QDataStream stream(&header, QIODevice::WriteOnly);
        stream.setByteOrder(QDataStream::LittleEndian);
        stream.writeRawData("BM", 2);
        stream << quint32(102) << quint32(0) << quint32(54);
        stream << quint32(40) << qint32(0x00FFFFFF) << qint32(8);
        stream << quint16(1) << quint16(24) << quint32(0) << quint32(0);
        stream << qint32(2835) << qint32(2835) << quint32(0) << quint32(0);
        header.append(QByteArray(102 - header.size(), '\0'));
        QFile file(bmpPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(header), qint64(header.size()));
    }
    const auto bmp = GraphicsInputFileLoader::loadFrame(bmpPath, GraphicsFrameContext::local());
    QVERIFY(!bmp.succeeded());
    QCOMPARE(bmp.error, GraphicsSceneFileError::DecodeFailed);
    QVERIFY(!bmp.diagnostic.isEmpty());
    const QString jpegPath = directory.filePath(QStringLiteral("huge.jpg"));
    {
        QByteArray jpeg("\xFF\xD8\xFF\xC0\x00\x08\x08\x4E\x20\x4E\x20\x01\xFF\xDA\x00\x02", 16);
        QFile file(jpegPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(jpeg), qint64(jpeg.size()));
    }
    const auto jpeg = GraphicsInputFileLoader::loadFrame(jpegPath, GraphicsFrameContext::local());
    QVERIFY(!jpeg.succeeded());
    QCOMPARE(jpeg.error, GraphicsSceneFileError::DecodeFailed);
    QVERIFY(!jpeg.diagnostic.isEmpty());
}

void GraphicsSceneFileLoaderTests::damagedTiffCompressedExpansionIsRejected()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("padded.tif"));
    QVERIFY(writeDeclaredTiff(path, 20000, 30000, 119992, QByteArray(119992, '\0'),
                              std::nullopt, 1, 5));
    const auto loaded = GraphicsInputFileLoader::loadFrame(path, GraphicsFrameContext::local());
    QVERIFY(!loaded.succeeded());
    QCOMPARE(loaded.error, GraphicsSceneFileError::DecodeFailed);
    QVERIFY(loaded.frame.images().empty());
}

void GraphicsSceneFileLoaderTests::damagedGfdTrailingDataAndCalibrationAreRejected()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    GraphicsFrameAssembler builder;
    auto range = makeRange();
    range.xScale = 0.7109375;
    range.addTo(builder, "range", "Range");
    const GraphicsFrame frame = std::move(builder).publish().value();
    const QString trailingPath = directory.filePath(QStringLiteral("trailing.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(frame, trailingPath).success);
    {
        QFile file(trailingPath);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Append));
        QVERIFY(file.write("extra", 5) == 5);
    }
    const auto trailing = GraphicsSceneFileLoader::load(trailingPath, GraphicsFrameContext::local());
    QVERIFY(!trailing.succeeded());
    QCOMPARE(trailing.error, GraphicsSceneFileError::DecodeFailed);
    QVERIFY(trailing.diagnostic.contains(QStringLiteral("after its declared sources")));

    const QString scalePath = directory.filePath(QStringLiteral("scale.gfd"));
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(frame, scalePath);
    QVERIFY(saved.success);
    QFile scaleFile(scalePath);
    QVERIFY(scaleFile.open(QIODevice::ReadWrite));
    QByteArray encodedScale = scaleFile.readAll();
    QByteArray xScale;
    {
        QDataStream stream(&xScale, QIODevice::WriteOnly);
        stream.setByteOrder(QDataStream::LittleEndian);
        stream << range.xScale;
    }
    const qsizetype scaleAt = encodedScale.indexOf(xScale);
    QVERIFY(scaleAt > 0);
    QByteArray badDouble;
    {
        QDataStream stream(&badDouble, QIODevice::WriteOnly);
        stream.setByteOrder(QDataStream::LittleEndian);
        stream << 1.e-308;
    }
    encodedScale.replace(scaleAt, 8, badDouble);
    QVERIFY(scaleFile.seek(0));
    QCOMPARE(scaleFile.write(encodedScale), qint64(encodedScale.size()));
    scaleFile.close();
    const auto scaled = GraphicsSceneFileLoader::load(scalePath, GraphicsFrameContext::local());
    QVERIFY(!scaled.succeeded());
    QCOMPARE(scaled.error, GraphicsSceneFileError::InvalidData);
}

void GraphicsSceneFileLoaderTests::headerImageDimensionContradictionIsRejected()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("cropped.bmp"));
    QImage image(8, 8, QImage::Format_RGB32);
    image.fill(QColor(200, 100, 50));
    QVERIFY(image.save(path, "BMP"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadWrite));
    QByteArray bytes = file.readAll();
    QVERIFY(bytes.size() > 54);
    bytes[18] = 1; bytes[19] = 0; bytes[20] = 0; bytes[21] = 0;
    bytes[22] = 1; bytes[23] = 0; bytes[24] = 0; bytes[25] = 0;
    QVERIFY(file.seek(0));
    QCOMPARE(file.write(bytes), qint64(bytes.size()));
    file.close();
    const auto loaded = GraphicsInputFileLoader::loadFrame(path, GraphicsFrameContext::local());
    QVERIFY(!loaded.succeeded());
    QCOMPARE(loaded.error, GraphicsSceneFileError::DecodeFailed);
}

void GraphicsSceneFileLoaderTests::nanAndInfPlyVerticesAreKept()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("nan.ply"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\n"
               "element face 1\nproperty list uchar int vertex_indices\nend_header\n"
               "nan inf -inf\n1 0 2\n0 1 3\n3 0 1 2\n");
    file.close();
    const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    const auto xyz = surfaceSamples(loaded.frame).xyz;
    QVERIFY(std::isnan(xyz[0]));
    QVERIFY(std::isinf(xyz[1]));
    QVERIFY(std::isinf(xyz[2]));
    QVERIFY(xyz[2] < 0.0F);
}


void GraphicsSceneFileLoaderTests::rangeCalibrationModesRoundTrip()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    for (const bool explicitXY : {false, true})
    {
        RangeSamples range = makeRange();
        if (explicitXY)
        {
            range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
            range.xValues = {1, 2, 3, 4};
            range.yValues = {5, 6, 7, 8};
            range.xScale = 0.0;
            range.yScale = 0.0;
            range.z.scale = 1.e-308;
        }
        else
        {
            range.xyCoordinateMode = RangeFrameXYCoordinateMode::PixelGrid;
            range.z.scale = -0.5;
        }
        GraphicsFrameAssembler builder;
        range.addTo(builder, "range", "Range");
        const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(
            std::move(builder).publish().value(),
            directory.filePath(explicitXY ? QStringLiteral("explicit.gfd") : QStringLiteral("pixel.gfd")));
        QVERIFY2(saved.success, qPrintable(saved.error));
        const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        const auto actual = rangeSamples(loaded.frame);
        QCOMPARE(actual.xyCoordinateMode, explicitXY ? RangeFrameXYCoordinateMode::ExplicitXY
                                                     : RangeFrameXYCoordinateMode::PixelGrid);
        QCOMPARE(actual.xScale, explicitXY ? 0.0 : 1.0);
        QCOMPARE(actual.yScale, explicitXY ? 0.0 : 1.0);
        QVERIFY(actual.zValues == makeRange().zValues);
        if (explicitXY)
        {
            QCOMPARE(actual.z.scale, 1.e-308);
            QVERIFY(actual.xValues == std::vector<float>({1, 2, 3, 4}));
            QVERIFY(actual.yValues == std::vector<float>({5, 6, 7, 8}));
        }
        else
        {
            QCOMPARE(actual.z.scale, -0.5);
        }
    }
}

void GraphicsSceneFileLoaderTests::gfdDeviceReadAllowsTrailingData()
{
    GraphicsFrameAssembler builder;
    makeRange().addTo(builder, "range", "Range");
    const GraphicsFrame frame = std::move(builder).publish().value();
    QByteArray encoded;
    QBuffer output(&encoded);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame, output).success);
    output.close();
    encoded.append(QByteArray(32, '\x7f'));
    QBuffer input(&encoded);
    QVERIFY(input.open(QIODevice::ReadOnly));
    const auto loaded = GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(rangeSamples(loaded.frame).zValues, rangeSamples(frame).zValues);
    QVERIFY(!input.atEnd());
}

void GraphicsSceneFileLoaderTests::depthPngAllowsTrailingDataAndRejectsOtherFormats()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString trailingPath = directory.filePath(QStringLiteral("trailing.png"));
    {
        QImage image(4, 2, QImage::Format_Grayscale16);
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 4; ++x)
                reinterpret_cast<quint16*>(image.scanLine(y))[x] = static_cast<quint16>(100 + y * 10 + x);
        QVERIFY(image.save(trailingPath, "PNG"));
        QFile file(trailingPath);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Append));
        QVERIFY(file.write("camera metadata", 15) == 15);
    }
    const auto trailing = GraphicsSceneFileLoader::load(trailingPath, GraphicsFrameContext::local());
    QVERIFY2(trailing.succeeded(), qPrintable(trailing.diagnostic));
    QCOMPARE(rangeSamples(trailing.frame).zValues, (std::vector<float>{110, 111, 112, 113, 100, 101, 102, 103}));

    const QString transparentPath = directory.filePath(QStringLiteral("transparent.png"));
    {
        QImage image(4, 1, QImage::Format_Grayscale8);
        for (int x = 0; x < 4; ++x) image.scanLine(0)[x] = static_cast<uchar>(10 + x);
        QVERIFY(image.save(transparentPath, "PNG"));
        QVERIFY(insertPngChunkAfterIhdr(transparentPath, "tRNS", QByteArray("\0\0", 2)));
    }
    const auto transparent = GraphicsSceneFileLoader::load(transparentPath, GraphicsFrameContext::local());
    if (!transparent.succeeded())
    {
        QCOMPARE(transparent.error, GraphicsSceneFileError::UnsupportedChannels);
    }
}

void GraphicsSceneFileLoaderTests::plyAcceptsVertexIndexEmptyFacesShortFacesAndFirstColorSet()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto writeText = [&](const QString& name, const QByteArray& bytes) {
        const QString path = directory.filePath(name);
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) return QString();
        return path;
    };
    const QString singleIndex = writeText(QStringLiteral("vertex_index.ply"), QByteArray(
        "ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\n"
        "element face 1\nproperty list uchar int vertex_index\nend_header\n"
        "0 0 0\n1 0 0\n0 1 0\n3 0 1 2\n"));
    QVERIFY(!singleIndex.isEmpty());
    auto loaded = GraphicsSceneFileLoader::load(singleIndex, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.kind, GraphicsSceneFileKind::SurfaceMesh);
    QCOMPARE(surfaceSamples(loaded.frame).triangles.size(), std::size_t(3));

    const QString emptyFace = writeText(QStringLiteral("empty_face.ply"), QByteArray(
        "ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\n"
        "element face 0\nproperty float arbitrary\nend_header\n0 0 0\n1 0 0\n0 1 0\n"));
    QVERIFY(!emptyFace.isEmpty());
    loaded = GraphicsSceneFileLoader::load(emptyFace, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.kind, GraphicsSceneFileKind::PointCloud);

    const QString shortFaces = writeText(QStringLiteral("short_faces.ply"), QByteArray(
        "ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\n"
        "element face 3\nproperty list uchar int vertex_indices\nend_header\n"
        "0 0 0\n1 0 0\n0 1 0\n1 0\n2 0 1\n3 0 1 2\n"));
    QVERIFY(!shortFaces.isEmpty());
    loaded = GraphicsSceneFileLoader::load(shortFaces, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.kind, GraphicsSceneFileKind::SurfaceMesh);
    QCOMPARE(surfaceSamples(loaded.frame).triangles.size(), std::size_t(3));

    const QString outOfRangeShort = writeText(QStringLiteral("short_bad.ply"), QByteArray(
        "ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\n"
        "element face 1\nproperty list uchar int vertex_indices\nend_header\n"
        "0 0 0\n1 0 0\n0 1 0\n1 99\n"));
    QVERIFY(!outOfRangeShort.isEmpty());
    loaded = GraphicsSceneFileLoader::load(outOfRangeShort, GraphicsFrameContext::local());
    QVERIFY(!loaded.succeeded());

    const QString duplicateColor = writeText(QStringLiteral("colors.ply"), QByteArray(
        "ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\n"
        "property uchar red\nproperty uchar green\nproperty uchar blue\n"
        "property uchar diffuse_red\nproperty uchar diffuse_green\nproperty uchar diffuse_blue\n"
        "element face 1\nproperty list uchar int vertex_indices\nend_header\n"
        "0 0 0 10 20 30 200 201 202\n1 0 0 11 21 31 210 211 212\n0 1 0 12 22 32 220 221 222\n3 0 1 2\n"));
    QVERIFY(!duplicateColor.isEmpty());
    loaded = GraphicsSceneFileLoader::load(duplicateColor, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    const auto rgb = surfaceSamples(loaded.frame).rgb;
    QCOMPARE(rgb[0], std::uint8_t(10));
    QCOMPARE(rgb[1], std::uint8_t(20));
    QCOMPARE(rgb[2], std::uint8_t(30));
    QCOMPARE(rgb[8], std::uint8_t(32));
}

void GraphicsSceneFileLoaderTests::validVtkXmlMultiplePiecesLoad()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const std::vector<float> values{1, 2, 3, 4, 5, 6, 7, 8};
    {
        auto source = vtkSmartPointer<TestRangeImageSource>::New();
        auto writer = vtkSmartPointer<vtkXMLImageDataWriter>::New();
        const QString path = directory.filePath(QStringLiteral("pieces.vti"));
        writer->SetFileName(QFile::encodeName(path).constData());
        writer->SetInputConnection(source->GetOutputPort());
        writer->SetNumberOfPieces(2);
        writer->SetDataModeToAppended();
        QVERIFY(writer->Write() == 1);
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(file.readAll().count("<Piece ") >= 2);
        const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        QVERIFY(rangeSamples(loaded.frame).zValues == values);
    }
    {
        auto source = vtkSmartPointer<TestRangeGridSource>::New();
        auto writer = vtkSmartPointer<vtkXMLStructuredGridWriter>::New();
        const QString path = directory.filePath(QStringLiteral("pieces.vts"));
        writer->SetFileName(QFile::encodeName(path).constData());
        writer->SetInputConnection(source->GetOutputPort());
        writer->SetNumberOfPieces(2);
        writer->SetDataModeToAppended();
        QVERIFY(writer->Write() == 1);
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(file.readAll().count("<Piece ") >= 2);
        const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        QVERIFY(rangeSamples(loaded.frame).zValues == values);
    }
}

void GraphicsSceneFileLoaderTests::bmpStatedPayloadToleranceIsApplied()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString basePath = directory.filePath(QStringLiteral("base.bmp"));
    QImage image(8, 8, QImage::Format_RGB32);
    image.fill(QColor(30, 60, 90));
    QVERIFY(image.save(basePath, "BMP"));
    QFile source(basePath);
    QVERIFY(source.open(QIODevice::ReadOnly));
    const QByteArray original = source.readAll();
    source.close();
    QVERIFY(original.size() > 54);
    const auto writePatched = [&](const QString& name, const int imageSizeDelta, const quint32 fileSize) {
        QByteArray bytes = original;
        if (fileSize != 0)
        {
            for (int b = 0; b < 4; ++b) bytes[2 + b] = char((fileSize >> (8 * b)) & 0xFFU);
        }
        if (imageSizeDelta != 999)
        {
            const quint32 width = static_cast<unsigned char>(bytes[18])
                | (quint32(static_cast<unsigned char>(bytes[19])) << 8U)
                | (quint32(static_cast<unsigned char>(bytes[20])) << 16U)
                | (quint32(static_cast<unsigned char>(bytes[21])) << 24U);
            const quint32 height = static_cast<unsigned char>(bytes[22])
                | (quint32(static_cast<unsigned char>(bytes[23])) << 8U)
                | (quint32(static_cast<unsigned char>(bytes[24])) << 16U)
                | (quint32(static_cast<unsigned char>(bytes[25])) << 24U);
            const quint32 bits = static_cast<unsigned char>(bytes[28])
                | (quint32(static_cast<unsigned char>(bytes[29])) << 8U);
            const quint32 rowBytes = ((width * bits + 31U) / 32U) * 4U;
            const quint32 stated = static_cast<quint32>(rowBytes * height)
                + static_cast<quint32>(imageSizeDelta);
            for (int b = 0; b < 4; ++b) bytes[34 + b] = char((stated >> (8 * b)) & 0xFFU);
        }
        const QString path = directory.filePath(name);
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) return QString();
        return path;
    };
    for (const int delta : {0, 2, 3})
    {
        const QString path = writePatched(QStringLiteral("delta%1.bmp").arg(delta), delta, 0);
        QVERIFY(!path.isEmpty());
        const auto loaded = GraphicsInputFileLoader::loadFrame(path, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(QStringLiteral("delta %1: %2").arg(delta).arg(loaded.diagnostic)));
        QCOMPARE(loaded.frame.images().size(), std::size_t(1));
    }
    for (const int delta : {-1, 4})
    {
        const QString path = writePatched(QStringLiteral("bad%1.bmp").arg(delta), delta, 0);
        const auto loaded = GraphicsInputFileLoader::loadFrame(path, GraphicsFrameContext::local());
        QVERIFY2(!loaded.succeeded(), qPrintable(QStringLiteral("delta %1").arg(delta)));
        QCOMPARE(loaded.error, GraphicsSceneFileError::DecodeFailed);
    }
    for (const int headerSize : {13, 16, 39})
    {
        QByteArray bytes = original;
        bytes[14] = char(headerSize);
        const QString path = directory.filePath(QStringLiteral("header%1.bmp").arg(headerSize));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size());
        file.close();
        const auto loaded = GraphicsInputFileLoader::loadFrame(path, GraphicsFrameContext::local());
        QVERIFY(!loaded.succeeded());
        QVERIFY2(loaded.diagnostic.contains(QStringLiteral("DIB header")), qPrintable(loaded.diagnostic));
    }
    const QString oversizedHeader = writePatched(QStringLiteral("header_size.bmp"), 0, quint32(original.size() + 1000));
    const auto loaded = GraphicsInputFileLoader::loadFrame(oversizedHeader, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
}

void GraphicsSceneFileLoaderTests::everyCompressedVtkBlockNeedsAPossibleRatio_data()
{
    QTest::addColumn<QByteArray>("compressor");
    QTest::addColumn<int>("firstBlockBytes");
    // The second block is large enough that the sum of both looks possible.
    QTest::newRow("zlib") << QByteArray("vtkZLibDataCompressor") << 8;
    QTest::newRow("lz4") << QByteArray("vtkLZ4DataCompressor") << 8;
    QTest::newRow("lzma") << QByteArray("vtkLZMADataCompressor") << 100;
}

void GraphicsSceneFileLoaderTests::everyCompressedVtkBlockNeedsAPossibleRatio()
{
    QFETCH(QByteArray, compressor);
    QFETCH(int, firstBlockBytes);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    constexpr quint32 blockBytes = 4U * 1024U * 1024U;
    const quint32 secondBlockBytes = 64U * 1024U;
    QByteArray header;
    for (const quint32 word : {2U, blockBytes, 0U, quint32(firstBlockBytes), secondBlockBytes})
        for (int shift = 0; shift < 32; shift += 8) header.append(char((word >> shift) & 0xFFU));
    const QByteArray payload(firstBlockBytes + int(secondBlockBytes), char(1));
    QByteArray bytes = "<?xml version=\"1.0\"?>\n<VTKFile type=\"ImageData\" version=\"0.1\" "
                       "byte_order=\"LittleEndian\" header_type=\"UInt32\" compressor=\"" + compressor + "\">\n"
        "<ImageData WholeExtent=\"0 2047 0 1023 0 0\"><Piece Extent=\"0 2047 0 1023 0 0\"><PointData>\n"
        "<DataArray type=\"Float32\" Name=\"Range\" format=\"appended\" offset=\"0\"/>\n"
        "</PointData></Piece></ImageData>\n<AppendedData encoding=\"base64\">_"
        + header.toBase64() + payload.toBase64() + "</AppendedData>\n</VTKFile>";
    const QString path = directory.filePath(QStringLiteral("blocks.vti"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size());
    file.close();
    const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
    QVERIFY(!loaded.succeeded());
    QVERIFY2(loaded.diagnostic.contains(QStringLiteral("implausible compression ratio")), qPrintable(loaded.diagnostic));
}

QTEST_MAIN(GraphicsSceneFileLoaderTests)

#include "GraphicsSceneFileLoaderTests.moc"
