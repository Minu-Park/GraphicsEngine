#include "QtTestHangLimit.h"
#include "GraphicsRangeFixture.h"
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
#include "engine/backends/NativePixelDecoding.h"
#include "engine/backends/ImageHoverSampler.h"
#include "engine/backends/ImageDisplayTransform.h"
#include "engine/backends/NativeTileScheduler.h"
#include "engine/analysis/AnalysisCalculator.h"
#include "data/GraphicsCpuProcessing.h"
#include "data/GraphicsCpuRangeProfile.h"
#include "data/GraphicsRangeGeometry.h"
#include "data/GraphicsCpuProjection.h"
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
                    uint16_t photometric = PHOTOMETRIC_RGB, uint16_t orientation = ORIENTATION_TOPLEFT)
{
    const int channels = (photometric == PHOTOMETRIC_MINISBLACK ? 1 : 3) + (alphaKind ? 1 : 0);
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
        || (alphaKind && !TIFFSetField(handle, TIFFTAG_EXTRASAMPLES, 1, &*alphaKind)))
        return false;

    if (tiled)
    {
        std::array<Sample, 16U * 16U * 4U> tile{};
        std::copy_n(row.begin(), 3 * channels, tile.begin());
        if (!TIFFSetField(handle, TIFFTAG_TILEWIDTH, 16U)
            || !TIFFSetField(handle, TIFFTAG_TILELENGTH, 16U)
            || TIFFWriteEncodedTile(handle, 0, tile.data(), 16U * 16U * channels * sizeof(Sample)) < 0)
            return false;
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
GraphicsSpan<T> makeSpan(std::vector<T> values)
{
    GraphicsFrameAssembler builder;
    return builder.adopt(std::move(values)).value();
}

template <typename T>
std::vector<T> toVector(const GraphicsSpan<T>& span)
{
    return std::vector<T>(span.begin(), span.end());
}

template <typename T>
bool sameSpan(const GraphicsSpan<T>& a, const GraphicsSpan<T>& b)
{
    return std::equal(a.begin(), a.end(), b.begin(), b.end());
}

template <typename T>
bool sameSpanVec(const GraphicsSpan<T>& a, const std::vector<T>& b)
{
    return std::equal(a.begin(), a.end(), b.begin(), b.end());
}

RangeFrame makeRange()
{
    RangeFrame frame;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    frame.width = 2;
    frame.height = 2;
    frame.zValues = makeSpan<float>({1.0F, 2.0F, 3.0F, 4.0F});
    return frame;
}

PointCloudData makePointCloud()
{
    PointCloudData cloud;
    cloud.xyz = makeSpan<float>({0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F});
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

SurfaceMeshData makeSurface()
{
    SurfaceMeshData mesh;
    mesh.xyz = makeSpan<float>({0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F});
    mesh.triangles = makeSpan<std::uint32_t>({0U, 1U, 2U});
    return mesh;
}

/** One resource of every kind, each with capture information of its own. */
GraphicsFrame makeCaptureFrame()
{
    // Tilted, so that every plane can project it.
    SurfaceMeshData surface = makeSurface();
    surface.xyz = makeSpan<float>({0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 1.0F});
    GraphicsFrameAssembler builder;
    builder.addImage("image", graphicsImageFromQImage(builder, makeImage()).value())
        .addRange("range", makeRange())
        .addPointCloud("cloud", makePointCloud())
        .addSurface("surface", std::move(surface));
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
            QCOMPARE(graphicsImageScalarAt(imageInput.frame.images().front().payload, 2, 0), 1024.0);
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
        const auto& range = loaded.frame.ranges().front().payload;
        QCOMPARE(range.width, 4);
        QCOMPARE(range.height, 1);
        QCOMPARE(range.xScale, 0.5);
        QCOMPARE(range.yScale, 0.25);
        QCOMPARE(range.zValues[0], -1.F);
        QVERIFY(std::isnan(range.zValues[1]));
        QCOMPARE(range.zValues[2], 255.F);
        QCOMPARE(range.zValues[3], 16382.75F);
        QCOMPARE(toVector(range.validMask), (std::vector<std::uint8_t>{1, 0, 1, 1}));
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
            QCOMPARE(loaded.frame.images().front().payload.pixelFormat, GraphicsImagePixelFormat::Mono32Float);
            QCOMPARE(graphicsImageScalarAt(loaded.frame.images().front().payload, 0, 0), -3.0);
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
        const auto& range = loaded.frame.ranges().front().payload;
        QCOMPARE(range.width, 3);
        QCOMPARE(range.height, 2);
        QCOMPARE(range.rangeBits, std::uint8_t(bits));
        QCOMPARE(range.rangeField.id, std::string("file.depth"));
        QCOMPARE(range.rangeField.unitSymbol, std::string("mm"));
        QCOMPARE(range.zScale, 1.0);
        QCOMPARE(range.zOffset, 0.0);
        QCOMPARE(range.rangeRaw.size(), samples.size());
        for (std::size_t index = 0; index < samples.size(); ++index)
        {
            QCOMPARE(range.validMask[index], std::uint8_t(samples[index] != 7));
            QCOMPARE(range.rangeRaw[index], samples[index] == 7 ? std::uint16_t(0) : samples[index]);
            if (samples[index] == 7) QVERIFY(std::isnan(range.zValues[index]));
            else QCOMPARE(range.zValues[index], float(samples[index] * -0.5 + 2.0));
        }
        // A finite calibration can still overflow the stored float sample domain.
        options.zScaleMmPerUnit = (std::numeric_limits<double>::max)();
        const auto overflow = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local(), options);
        QVERIFY2(overflow.succeeded(), qPrintable(overflow.diagnostic));
        const auto& overflowRange = overflow.frame.ranges().front().payload;
        for (std::size_t index = 0; index < samples.size(); ++index)
        {
            QCOMPARE(overflowRange.validMask[index], std::uint8_t(samples[index] == 0));
            if (samples[index] == 0) QCOMPARE(overflowRange.zValues[index], 2.F);
            else QVERIFY(std::isnan(overflowRange.zValues[index]));
        }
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
        const auto compareSamples = [](const std::vector<std::uint16_t>& expected, const RangeFrame& range) {
            QCOMPARE(range.rangeRaw.size(), expected.size());
            for (std::size_t index = 0; index < expected.size(); ++index)
            {
                QCOMPARE(range.rangeRaw[index], expected[index]);
                QCOMPARE(range.zValues[index], float(expected[index]));
            }
        };

        // A 16-bit PNG without sBIT reports its container width and preserves stored codes.
        const std::vector<std::uint16_t> codes{0, 1, 4095, 100, 2048, 4000};
        std::vector<std::uint16_t> pngOrder = codes;
        std::rotate(pngOrder.begin(), pngOrder.begin() + 3, pngOrder.end());
        const QString plainPath = writePng(QStringLiteral("plain.png"), codes, 0);
        QVERIFY(!plainPath.isEmpty());
        auto loaded = GraphicsSceneFileLoader::load(plainPath, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        const auto& plain = loaded.frame.ranges().front().payload;
        QCOMPARE(plain.rangeBits, std::uint8_t(16));
        QCOMPARE(plain.rangeField.bitsPerSample, std::uint8_t(16));
        compareSamples(pngOrder, plain);

        // sBIT reports the significant precision without changing stored values.
        const QString sbitPath = writePng(QStringLiteral("sbit.png"), codes, 12);
        QVERIFY(!sbitPath.isEmpty());
        loaded = GraphicsSceneFileLoader::load(sbitPath, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        const auto& sbit = loaded.frame.ranges().front().payload;
        QCOMPARE(sbit.rangeBits, std::uint8_t(12));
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
            const auto& fallback = loaded.frame.ranges().front().payload;
            QCOMPARE(fallback.rangeBits, std::uint8_t(16));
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
        const auto& shiftedRange = loaded.frame.ranges().front().payload;
        QCOMPARE(shiftedRange.rangeBits, std::uint8_t(12));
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
            const auto& pgm = loaded.frame.ranges().front().payload;
            QCOMPARE(pgm.rangeBits, std::uint8_t(expectedBits));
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
        const auto& exactRange = exact.frame.ranges().front().payload;
        QCOMPARE(exactRange.zValues.size(), std::size_t(2048 * 1024));
        QCOMPARE(exactRange.rangeRaw.back(), std::uint16_t(0x0101));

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
        const auto& rgba = bitPage.frame.images().front().payload;
        QCOMPARE(rgba.pixelFormat, GraphicsImagePixelFormat::RGBA32);
        QCOMPARE(rgba.width, 16);
        const auto pixelAt = [&rgba](int x, int y) {
            const std::uint8_t* pixel = rgba.data() + y * rgba.stride + x * 4;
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
    void tiffMiniswhitePolarityIsNormalizedAtDecode();
    void tiffAssociatedAlphaMatchesStraightColor_data();
    void tiffAssociatedAlphaMatchesStraightColor();
    void tiffColorReadoutUsesSourceCodes_data();
    void tiffColorReadoutUsesSourceCodes();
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
    void savesOrthogonalAffineRangeAsVti_data();
    void savesOrthogonalAffineRangeAsVti();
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
    void standardC32fAuthoredRangeStaysNativeAlias();
    void standardC16DiagnosticGfdKeepsExplicitRole_data();
    void standardC16DiagnosticGfdKeepsExplicitRole();
    void standardLowBitContinuousOriginalRoundTrip_data();
    void standardLowBitContinuousOriginalRoundTrip();
    void viewerFileServiceRetainsCompleteContinuousOriginalWithUnreportedOrder_data();
    void viewerFileServiceRetainsCompleteContinuousOriginalWithUnreportedOrder();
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
    QCOMPARE(frame.value().xScale, 2.0);
    QCOMPARE(frame.value().yScale, 2.0);
    for (int row = 0; row < frame.value().height; ++row)
    {
        for (int column = 0; column < frame.value().width; ++column)
        {
            const double x = frame.value().xOffset + frame.value().xScale * column;
            const double y = frame.value().yOffset + frame.value().yScale * row;
            const std::size_t index = static_cast<std::size_t>(row * frame.value().width + column);
            QCOMPARE(static_cast<double>(frame.value().zValues[index]), y * 10.0 + x);
        }
    }
}

// GE-45: a truncated file fails cleanly instead of allocating from its counts.
void GraphicsSceneFileLoaderTests::rejectsTruncatedGraphicsFrame()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    GraphicsFrameAssembler builder;
    builder.addRange("range", makeRange(), "Range");
    builder.addPointCloud("cloud", makePointCloud(), "Cloud");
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
    QCOMPARE(result.frame.pointClouds().front().payload.xyz.size(), std::size_t(6));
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
    QCOMPARE(result.frame.surfaces().front().payload.triangles.size(), std::size_t(3));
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
    QCOMPARE(toVector(range.payload.zValues), (std::vector<float>{10, 11, 12, 13}));
}

void GraphicsSceneFileLoaderTests::preservesUnspecifiedRangeUnitsOnDisk()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    auto range = makeRange();
    range.lengthUnit = GraphicsLengthUnit::Unspecified;
    GraphicsFrameAssembler builder;
    builder.addRange("range", std::move(range));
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
        QCOMPARE(toVector(loaded.frame.firstRange()->payload.zValues), toVector(frame.firstRange()->payload.zValues));
    }
}

void GraphicsSceneFileLoaderTests::vtsKeepsPhysicalXYWhenDepthIsMissing()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    // A calibrated camera grid has a missing depth return at an otherwise
    // located sample. Its independent light and confidence values are valid.
    RangeFrame range;
    range.width = 3;
    range.height = 2;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    range.lengthUnit = GraphicsLengthUnit::Micrometer;
    range.zScale = 250.0;
    range.zOffset = 500.0;
    range.xValues = makeSpan<float>({0, 3000, 6000, 0, 3000, 6000});
    range.yValues = makeSpan<float>({0, 4000, 4000, 1000, 5000, 5000});
    range.zValues = makeSpan<float>({2, std::numeric_limits<float>::quiet_NaN(), 4, 5, 6, 7});
    range.validMask = makeSpan<std::uint8_t>({1, 0, 1, 1, 1, 1});
    range.intensity = makeSpan<float>({10, 20, 30, 40, 50, 60});
    range.confidence = makeSpan<float>({1, 0.5F, 0.25F, 1, 0.5F, 0.25F});
    range.intensityValidMask = makeSpan<std::uint8_t>({1, 1, 1, 1, 0, 1});
    range.confidenceValidMask = makeSpan<std::uint8_t>({1, 1, 1, 0, 1, 1});
    GraphicsFrameAssembler builder;
    builder.addRange("range", range, "Range");
    auto frame = std::move(builder).publish();
    QVERIFY(frame);

    const auto saved = GraphicsSceneFileIO::saveVts(frame.value(), directory.filePath("explicit.vts"));
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QVERIFY(loaded.frame.hasRangeFrame());
    const auto& restored = loaded.frame.firstRange()->payload;
    QCOMPARE(restored.xyCoordinateMode, RangeFrameXYCoordinateMode::ExplicitXY);
    QCOMPARE(restored.lengthUnit, GraphicsLengthUnit::Micrometer);
    QCOMPARE(restored.zScale, 250.0);
    QCOMPARE(restored.zOffset, 500.0);
    QCOMPARE(toVector(restored.validMask), toVector(range.validMask));
    QCOMPARE(toVector(restored.intensityValidMask), toVector(range.intensityValidMask));
    QCOMPARE(toVector(restored.confidenceValidMask), toVector(range.confidenceValidMask));
    QVERIFY(std::isnan(restored.zValues[1]));
    QVERIFY(!restored.rangeSampleIsValid(1));
    QVERIFY(restored.intensitySampleIsValid(1));
    QVERIFY(restored.confidenceSampleIsValid(1));
    QCOMPARE(toVector(restored.intensity), toVector(range.intensity));
    QCOMPARE(toVector(restored.confidence), toVector(range.confidence));

    // The distance oracle is independent of the writer: the first row has
    // a 3-4-5 mm step followed by a 3 mm step, even at the missing depth.
    QCOMPARE(restored.xValues[1], 3000.0F);
    QCOMPARE(restored.yValues[1], 4000.0F);
    QCOMPARE(toVector(restored.xValues), toVector(range.xValues));
    QCOMPARE(toVector(restored.yValues), toVector(range.yValues));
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
    const auto& range = loaded.frame.firstRange()->payload;
    QCOMPARE(range.lengthUnit, GraphicsLengthUnit::Unspecified);
    QVERIFY(range.rangeField.unitSymbol.empty());
    QCOMPARE(range.physicalZAt(0U), 10.0F);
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
    const auto& range = root->firstRange()->payload;
    QCOMPARE(range.width, 3);
    QCOMPARE(range.height, 2);
    QCOMPARE(range.lengthUnit, GraphicsLengthUnit::Unspecified);
    QCOMPARE(range.xyCoordinateMode, RangeFrameXYCoordinateMode::UniformPhysical);
    QCOMPARE(range.xScale, 0.25);
    QCOMPARE(range.yScale, 1.5);
    QCOMPARE(range.xOffset, first[0]);
    QCOMPARE(range.yOffset, first[1]);
    QCOMPARE(range.physicalXAt(5U, 2, GraphicsLengthUnit::Unspecified), static_cast<float>(last[0]));
    QCOMPARE(range.physicalYAt(5U, 1, GraphicsLengthUnit::Unspecified), static_cast<float>(last[1]));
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
    const auto& range = root->firstRange()->payload;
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
    QCOMPARE(range.intensity.size(), samples.size());
    for (std::size_t sample = 0; sample < samples.size(); ++sample)
    {
        QCOMPARE(range.zValues[sample], samples[sample]);
        QCOMPARE(range.intensity[sample], samples[sample] * 2.0F);
        QVERIFY(range.rangeSampleIsValid(sample));
        QVERIFY(range.intensitySampleIsValid(sample));
    }
    for (vtkIdType sample = 0; sample < vtkIdType(samples.size()); ++sample)
    {
        double coordinates[3]{};
        reader->GetOutput()->GetPoint(sample, coordinates);
        const auto xy = range.precisePhysicalXYAt(std::size_t(sample), GraphicsLengthUnit::Unspecified);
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
    const auto& roundtrip = reopened.frame.firstRange()->payload;
    QCOMPARE(roundtrip.xyCoordinateMode, RangeFrameXYCoordinateMode::AffinePhysical);
    QCOMPARE(roundtrip.lengthUnit, GraphicsLengthUnit::Unspecified);
    QVERIFY(roundtrip.xValues.empty() && roundtrip.yValues.empty());
    for (std::size_t sample = 0; sample < samples.size(); ++sample)
    {
        QCOMPARE(roundtrip.precisePhysicalXYAt(sample), range.precisePhysicalXYAt(sample));
        QCOMPARE(roundtrip.zValues[sample], range.zValues[sample]);
        QCOMPARE(roundtrip.intensity[sample], range.intensity[sample]);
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
    const auto& legacy = authored.frame.firstRange()->payload;
    QCOMPARE(legacy.xyCoordinateMode, RangeFrameXYCoordinateMode::UniformPhysical);
    const auto lastAuthored = legacy.precisePhysicalXYAt(5U);
    QCOMPARE(lastAuthored[0], 14.0);
    QCOMPARE(lastAuthored[1], 23.0);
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
    RangeFrame range;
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
    range.zScale = 0.5; range.zOffset = 2.0;
    range.zValues = makeSpan<float>({10,11,12,13,14,15});
    range.intensity = makeSpan<float>({20,22,24,26,28,30});
    range.validMask = makeSpan<std::uint8_t>({1,0,1,1,1,1});
    range.intensityValidMask = makeSpan<std::uint8_t>({1,1,1,0,1,1});
    GraphicsFrameAssembler builder;
    builder.addRange("affine", range);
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
            QCOMPARE(intensity->GetTuple1(vtkIdType(sample)), double(range.intensity[sample]));
            const double calibrated = (2.0 + 0.5 * double(range.zValues[sample]))
                * (quarterTurn ? 1.0 : 0.001);
            QVERIFY(std::abs(z->GetTuple1(vtkIdType(sample)) - calibrated) < 1.e-12);
        }

        const auto reopened = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
        QVERIFY2(reopened.succeeded(), qPrintable(reopened.diagnostic));
        QVERIFY(reopened.frame.firstRange());
        const auto& actual = reopened.frame.firstRange()->payload;
        QVERIFY(actual.hasAffinePhysicalXY());
        QCOMPARE(actual.lengthUnit, unit);
        QVERIFY(actual.xOffset == range.xOffset && actual.yOffset == range.yOffset);
        QVERIFY(actual.xScale == range.xScale && actual.yScale == range.yScale);
        QVERIFY(actual.xRowStep == range.xRowStep && actual.yColumnStep == range.yColumnStep);
        QVERIFY(actual.zScale == range.zScale && actual.zOffset == range.zOffset);
        QVERIFY(actual.xValues.empty() && actual.yValues.empty());
        QCOMPARE(toVector(actual.zValues), toVector(range.zValues));
        QCOMPARE(toVector(actual.intensity), toVector(range.intensity));
        QCOMPARE(toVector(actual.validMask), toVector(range.validMask));
        QCOMPARE(toVector(actual.intensityValidMask), toVector(range.intensityValidMask));
    };
    // Check both the direct writer and the production Save offer/dispatch.
    checkFile(GraphicsSceneFileIO::saveVti(published.value(), directory.filePath("direct.vti")));
    GraphicsSaveFormatPlan::Request request;
    request.snapshot.frame = std::make_shared<const GraphicsFrame>(published.value());
    request.snapshot.selected.rangeId = "affine";
    request.snapshot.selected.range = GraphicsRangeHandle(*request.snapshot.frame,
        *request.snapshot.frame->firstRange());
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
        RangeFrame range;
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
            range.xValues = makeSpan<float>({17.F,17.F,17.F,15.5F,15.5F,15.5F});
            range.yValues = makeSpan<float>({-6.25F,-6.F,-5.75F,-6.25F,-6.F,-5.75F});
        }
        range.zValues = makeSpan<float>({10, 11, 12, 13, 14, 15});
        range.intensity = makeSpan<float>({20, 22, 24, 26, 28, 30});
        GraphicsFrameAssembler sourceBuilder;
        sourceBuilder.addRange("range", range);
        const auto frame = std::move(sourceBuilder).publish();
        QVERIFY(frame);
        const auto expectedUnit = unit == GraphicsLengthUnit::Unspecified
            ? GraphicsLengthUnit::Unspecified : GraphicsLengthUnit::Millimeter;
        const GraphicsRangeHandle rangeHandle(frame.value(), frame.value().ranges().front());
        GraphicsFrameAssembler cloudBuilder, meshBuilder;
        const auto cloud = RangeFrameGeometryBuilder::buildPointCloud(cloudBuilder, rangeHandle);
        const auto mesh = RangeFrameGeometryBuilder::buildSurfaceMesh(meshBuilder, rangeHandle);
        QVERIFY(cloud && mesh);
        const auto checkUnit = [&](GraphicsLengthUnit actual) {
            QCOMPARE(actual, expectedUnit);
        };
        checkUnit(cloud.value().coordinateUnit);
        checkUnit(mesh.value().coordinateUnit);
        const auto check = [&](const GraphicsSpan<float>& xyz) {
            QCOMPARE(xyz.size(), std::size_t(18));
            for (std::size_t sample = 0; sample < 6U; ++sample)
            {
                const auto xy = range.precisePhysicalXYAt(sample, GraphicsLengthUnit::Millimeter);
                QCOMPARE(xyz[3U * sample], static_cast<float>(xy[0]));
                QCOMPARE(xyz[3U * sample + 1U], static_cast<float>(xy[1]));
                QCOMPARE(xyz[3U * sample + 2U], range.physicalZAt(sample));
            }
        };
        check(cloud.value().xyz);
        check(mesh.value().xyz);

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
                const auto xy = range.precisePhysicalXYAt(sample, GraphicsLengthUnit::Millimeter);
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
                    checkUnit(reopened.frame.firstSurface()->payload.coordinateUnit);
                }
                else
                {
                    QVERIFY(reopened.frame.firstPointCloud());
                    checkUnit(reopened.frame.firstPointCloud()->payload.coordinateUnit);
                }
            }
        }
    }
}

void GraphicsSceneFileLoaderTests::affineRangeMeasurementIsTranslationInvariant()
{
    RangeFrame range;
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
    range.zValues = makeSpan<float>({10,11,12,13,14,15});
    range.intensity = makeSpan<float>({20,22,24,26,28,30});
    const auto check = [&](double originX, double originY) {
        range.xOffset = originX; range.yOffset = originY;
        const GraphicsRangeHandle rangeHandle = publishedRange(range);
        const auto first = range.precisePhysicalXYAt(0U);
        const auto last = range.precisePhysicalXYAt(5U);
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
    const auto one = range.precisePhysicalXYAt(1U);
    const auto zero = range.precisePhysicalXYAt(0U);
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
<DataArray type="Float32" Name="ConfidenceRaw" format="ascii">nan -5 7 1e30</DataArray>
<DataArray type="Float32" Name="RGB" NumberOfComponents="3" format="ascii">nan 1 2 3 4 5 6 7 8 9 300 -1</DataArray>
</PointData></Piece></ImageData></VTKFile>)";
        QCOMPARE(file.write(content), content.size());
        file.close();
        const auto loaded = GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        const auto& range = loaded.frame.firstRange()->payload;
        QCOMPARE(range.xyCoordinateMode, RangeFrameXYCoordinateMode::UniformPhysical);
        using Raw = std::decay_t<decltype(range.confidenceRaw[0])>;
        QCOMPARE(toVector(range.confidenceRaw),
                 (std::vector<Raw>{0, 0, 7, (std::numeric_limits<Raw>::max)()}));
        QCOMPARE(toVector(range.rgb), (std::vector<std::uint8_t>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 255, 0}));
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
    SurfaceMeshData mesh;
    mesh.coordinateUnit = GraphicsLengthUnit::Unspecified;
    mesh.xyz = makeSpan<float>({0, 0, 2, 2, 0, 2, 0, 2, 2, 0, 0, 10, 2, 0, 10, 0, 2, 10});
    mesh.triangles = makeSpan<std::uint32_t>({0, 1, 2, 3, 4, 5});
    ProjectionOptions options;
    GraphicsFrameAssembler builder(GraphicsFrameContext::local());
    const auto top = project(builder, mesh, options);
    QVERIFY(top.hasValue());
    QCOMPARE(top.value().lengthUnit, GraphicsLengthUnit::Unspecified);
    QCOMPARE(top.value().width, 3);
    QCOMPARE(top.value().height, 3);
    QCOMPARE(top.value().zValues[0], 10.0F);
    QCOMPARE(top.value().validMask[0], std::uint8_t{1});
    QCOMPARE(top.value().validMask[8], std::uint8_t{0});
    QVERIFY(std::isnan(top.value().zValues[8]));

    options.side = Side::Negative;
    const auto bottom = project(builder, mesh, options);
    QVERIFY(bottom.hasValue());
    QCOMPARE(bottom.value().zValues[0], 2.0F);

    PointCloudData cloud;
    cloud.coordinateUnit = GraphicsLengthUnit::Micrometer;
    cloud.xyz = makeSpan<float>({2, 0, 0, 10, 0, 0, 14, 2, 2});
    options.plane = Plane::YZ;
    options.side = Side::Positive;
    const auto pointRange = project(builder, cloud, options);
    QVERIFY(pointRange.hasValue());
    QCOMPARE(pointRange.value().lengthUnit, GraphicsLengthUnit::Micrometer);
    QCOMPARE(pointRange.value().zValues[0], 10.0F);
    QCOMPARE(pointRange.value().validMask[1], std::uint8_t{0});
    QCOMPARE(pointRange.value().zValues[8], 14.0F);

    const std::atomic_bool cancelled{true};
    QVERIFY(!project(builder, cloud, options, &cancelled).hasValue());
    options.spacing = 0;
    QVERIFY(!projectionGrid(cloud.xyz, options));
    options.spacing = 0.0001;
    QVERIFY(!projectionGrid(cloud.xyz, options));
}

void GraphicsSceneFileLoaderTests::roundTripsGraphicsFrame()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    GraphicsFrameAssembler builder;
    builder.addRange("range.a", makeRange(), "Range A", "a")
        .addRange("range.b", makeRange(), "Range B", "b")
        .addSurface("surface.a", makeSurface(), "Surface A", "a")
        .addPointCloud("cloud.a", makePointCloud(), "Cloud A", "a");
    GraphicsFrameContent& content = builder.content();
    content.surfaces.front().descriptor.sourceGridResourceId = "range.a";
    content.pointClouds.front().descriptor.sourceGridResourceId = "range.a";
    content.ranges.front().payload.rangeBits = 12;
    content.ranges.front().payload.rangeField.bitsPerSample = 12;
    InitialView3D view;
    view.distanceScale = 2.5;
    content.surfaces.front().initialView = view;
    content.metadata.sourceName = "test-source";
    QImage image(2, 2, QImage::Format_RGB888);
    image.fill(Qt::red);
    builder.addImage("image.a", graphicsImageFromQImage(builder, image).value(), "Image A", "a");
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
    QCOMPARE(loaded.frame.ranges().front().payload.rangeBits, std::uint8_t(12));
    QCOMPARE(loaded.frame.ranges().front().payload.rangeField.bitsPerSample, std::uint8_t(12));
    QVERIFY(loaded.frame.surfaces().front().initialView.has_value());
    QCOMPARE(loaded.frame.surfaces().front().initialView->distanceScale, 2.5);
    QCOMPARE(loaded.frame.metadata().sourceName, std::string("test-source"));
    QCOMPARE(GraphicsFrameAccess::fileOrigin(loaded.frame).component, GraphicsFrameComponent::None);
}

void GraphicsSceneFileLoaderTests::alignedRecordAtNonzeroOffsetAndTruncation()
{
    GraphicsFrameAssembler builder;
    builder.addRange("range", makeRange(), "Range");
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
    const auto& values = loaded.frame.ranges().front().payload.zValues;
    QCOMPARE(reinterpret_cast<std::uintptr_t>(values.data()) % alignof(float), std::uintptr_t(0));
    QVERIFY(sameSpan(values, frame.ranges().front().payload.zValues));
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
    builder.addImage("image.a", graphicsImageFromQImage(builder, makeImage()).value(), "Image A", "a")
        .addRange("range.a", makeRange(), "Range A", "a")
        .addPointCloud("cloud.a", makePointCloud(), "Cloud A", "a")
        .addSurface("surface.a", makeSurface(), "Surface A", "a");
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
    QVERIFY(sameSpan(decoded.frame.ranges().front().payload.zValues, makeRange().zValues));
    QVERIFY(sameSpan(decoded.frame.pointClouds().front().payload.xyz, makePointCloud().xyz));
    QVERIFY(sameSpan(decoded.frame.surfaces().front().payload.triangles, makeSurface().triangles));
    const auto* pixel = decoded.frame.images().front().payload.data();
    QCOMPARE(pixel[0], std::uint8_t(255));
    QCOMPARE(pixel[1], std::uint8_t(0));
    QCOMPARE(pixel[2], std::uint8_t(0));
}

void GraphicsSceneFileLoaderTests::binaryImageViewsRetainOwnerAndRespectTypedAlignment()
{
    GraphicsFrameAssembler builder;
    const auto samples = std::make_shared<QByteArray>(sampleBytes<float>({3.25F, -7.5F}));
    GraphicsImage image;
    image.pixels = builder.borrow<std::uint8_t>(
        samples, reinterpret_cast<const std::uint8_t*>(samples->constData()),
        static_cast<std::size_t>(samples->size()), GraphicsBorrow::Immutable).value();
    image.width = 2; image.height = 1; image.stride = 8;
    image.bitsPerPixel = 32; image.pixelFormat = GraphicsImagePixelFormat::Mono32Float;
    builder.addImage("float", image);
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
        const auto address = reinterpret_cast<std::uintptr_t>(decoded.frame.images().front().payload.data());
        QCOMPARE(address % alignof(float), std::uintptr_t(0));
        const bool borrowed = address >= begin && address < end;
        if (borrowed) ++aliased;
        input.close(); span.clear(); owner.reset();
        QCOMPARE(lifetime.expired(), !borrowed);
        QCOMPARE(graphicsImageScalarAt(decoded.frame.images().front().payload, 0, 0), 3.25);
        QCOMPARE(graphicsImageScalarAt(decoded.frame.images().front().payload, 1, 0), -7.5);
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
    RangeFrame range = makeRange();
    range.intensity = makeSpan<float>({5.0F, 6.0F, 7.0F, 8.0F});
    range.validMask = makeSpan<std::uint8_t>({1U, 0U, 1U, 1U});
    builder.addImage("image.a", graphicsImageFromQImage(builder, makeImage()).value(), "Image A")
        .addRange("range.a", std::move(range), "Range A");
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
        payloadOffset = qsizetype(decoded.frame.images().front().payload.data()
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
    QCOMPARE(decoded.frame.images().front().payload.data(),
             reinterpret_cast<const std::uint8_t*>(slot->constData()) + headroom);

    const RangeFrame& decodedRange = decoded.frame.ranges().front().payload;
    QVERIFY(decodedRange.zValues.allocation()
            && decodedRange.zValues.allocation()->origin() == GraphicsAllocationOrigin::Borrowed);
    QVERIFY(decodedRange.intensity.allocation()
            && decodedRange.intensity.allocation()->origin() == GraphicsAllocationOrigin::Borrowed);
    QVERIFY(decodedRange.validMask.allocation()
            && decodedRange.validMask.allocation()->origin() == GraphicsAllocationOrigin::Borrowed);
    QCOMPARE(reinterpret_cast<std::uintptr_t>(decodedRange.zValues.data())
                 % std::uintptr_t(alignof(float)),
             std::uintptr_t(0));
    QVERIFY(sameSpan(decodedRange.zValues, makeRange().zValues));
    QVERIFY(sameSpanVec(decodedRange.intensity, std::vector<float>({5.0F, 6.0F, 7.0F, 8.0F})));
}

void GraphicsSceneFileLoaderTests::binaryImageBlobPaddingMustStayBelowPayloadAlignment()
{
    // The padding before an image payload is part of the file format: it is
    // always smaller than kPayloadAlignment, so a padding byte at or above it is
    // corrupt (or written by a build with a wider alignment) and fails the read.
    GraphicsFrameAssembler builder;
    builder.addImage("image.a", graphicsImageFromQImage(builder, makeImage()).value(), "Image A");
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
    const qsizetype payloadSize = qsizetype(intact.frame.images().front().payload.pixels.size());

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
    RangeFrame range = makeRange();
    range.xValues = makeSpan<float>({10.0F, 20.0F, 30.0F, 40.0F});
    range.yValues = makeSpan<float>({50.0F, 60.0F, 70.0F, 80.0F});
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    range.validMask = makeSpan<std::uint8_t>({1U, 0U, 1U, 1U});
    range.intensity = makeSpan<float>({1.0F, 2.0F, 3.0F, 4.0F});
    range.intensityValidMask = makeSpan<std::uint8_t>({1U, 1U, 0U, 1U});
    range.rangeRaw = makeSpan<std::uint16_t>({100U, 200U, 300U, 400U});
    range.rgb = makeSpan<std::uint8_t>({1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U});
    PointCloudData cloud = makePointCloud();
    cloud.scalarFields.push_back({"Intensity", makeSpan<float>({7.0F, 8.0F}), {}});
    SurfaceMeshData mesh = makeSurface();
    mesh.scalars = makeSpan<float>({1.0F, 2.0F, 3.0F});
    mesh.rgb = makeSpan<std::uint8_t>({9U, 8U, 7U, 6U, 5U, 4U, 3U, 2U, 1U});
    builder.addRange("range", std::move(range), "Range")
        .addPointCloud("cloud", std::move(cloud), "Cloud")
        .addSurface("surface", std::move(mesh), "Surface");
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

    const RangeFrame& decodedRange = decoded.frame.ranges().front().payload;
    for (const auto* values : {std::addressof(decodedRange.zValues), std::addressof(decodedRange.xValues),
                               std::addressof(decodedRange.yValues), std::addressof(decodedRange.intensity),
                               std::addressof(decodedRange.confidence)})
    {
        if (!values->empty()) QVERIFY(borrowedWithin(*values));
    }
    for (const auto* mask : {std::addressof(decodedRange.validMask),
                             std::addressof(decodedRange.intensityValidMask),
                             std::addressof(decodedRange.confidenceValidMask),
                             std::addressof(decodedRange.rgb)})
    {
        if (!mask->empty()) QVERIFY(borrowedWithin(*mask));
    }
    for (const auto* raw : {std::addressof(decodedRange.rangeRaw),
                            std::addressof(decodedRange.intensityRaw),
                            std::addressof(decodedRange.confidenceRaw)})
    {
        if (!raw->empty()) QVERIFY(borrowedWithin(*raw));
    }
    QVERIFY(sameSpan(decodedRange.zValues, makeRange().zValues));
    QVERIFY(sameSpanVec(decodedRange.rgb, std::vector<std::uint8_t>({1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U})));

    const PointCloudData& decodedCloud = decoded.frame.pointClouds().front().payload;
    QVERIFY(borrowedWithin(decodedCloud.xyz));
    QVERIFY(borrowedWithin(decodedCloud.scalarFields.front().values));
    QVERIFY(sameSpan(decodedCloud.xyz, makePointCloud().xyz));
    QVERIFY(sameSpanVec(decodedCloud.scalarFields.front().values, std::vector<float>({7.0F, 8.0F})));

    const SurfaceMeshData& decodedMesh = decoded.frame.surfaces().front().payload;
    QVERIFY(borrowedWithin(decodedMesh.xyz));
    QVERIFY(borrowedWithin(decodedMesh.triangles));
    QVERIFY(borrowedWithin(decodedMesh.scalars));
    QVERIFY(borrowedWithin(decodedMesh.rgb));
    QVERIFY(sameSpan(decodedMesh.triangles, makeSurface().triangles));

    decoded.frame = {};
    owner.reset();
    QVERIFY(lifetime.expired());
}

void GraphicsSceneFileLoaderTests::binarySampleArraysRejectUnalignedBorrow()
{
    GraphicsFrameAssembler builder;
    builder.addRange("range", makeRange(), "Range");
    const GraphicsFrame frame = std::move(builder).publish().value();
    QByteArray encoded;
    QBuffer output(&encoded);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame, output).success);

    auto owner = std::make_shared<QByteArray>(QByteArray(1, '\0') + encoded);
    auto span = QByteArray::fromRawData(owner->constData() + 1, encoded.size());
    QBuffer input(&span);
    QVERIFY(input.open(QIODevice::ReadOnly));
    const auto decoded = GraphicsSceneFileIO::readGraphicsFrame(input, GraphicsFrameContext::local(), owner);
    QVERIFY(!decoded.succeeded());
    QCOMPARE(decoded.error, GraphicsSceneFileError::InvalidData);
}

void GraphicsSceneFileLoaderTests::binaryImageResolverRetainsExternalTypedStorage()
{
    GraphicsFrameAssembler builder;
    auto pixels = std::make_shared<QByteArray>(sampleBytes<float>({3.25F, -7.5F}));
    GraphicsImage image;
    image.pixels = builder.borrow<std::uint8_t>(
        pixels, reinterpret_cast<const std::uint8_t*>(pixels->constData()), 8U, GraphicsBorrow::Immutable).value();
    image.width = 2; image.height = 1; image.stride = 8;
    image.bitsPerPixel = 32; image.pixelFormat = GraphicsImagePixelFormat::Mono32Float;
    builder.addImage("float", image);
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
    QCOMPARE(decoded.frame.images().front().payload.data(), image.data());
    frame = {}; image = {}; pixels.reset(); encoded.fill('\0'); encoded.clear();
    QCOMPARE(graphicsImageScalarAt(decoded.frame.images().front().payload, 0, 0), 3.25);
    QCOMPARE(graphicsImageScalarAt(decoded.frame.images().front().payload, 1, 0), -7.5);
}

void GraphicsSceneFileLoaderTests::binarySampleResolverRetainsExternalTypedStorage()
{
    GraphicsFrameAssembler builder;
    auto samples = std::make_shared<std::vector<float>>(std::vector<float>{3.25F, -7.5F, 1.0F, 2.0F});
    RangeFrame range;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.width = 2; range.height = 2;
    range.zValues = builder.borrow<float>(samples, samples->data(), samples->size(), GraphicsBorrow::Immutable).value();
    builder.addRange("range", range);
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
    const auto& zValues = decoded.frame.ranges().front().payload.zValues;
    QVERIFY(zValues.allocation() && zValues.allocation()->origin() == GraphicsAllocationOrigin::Borrowed);
    QCOMPARE(zValues.data(), samples->data());
    QVERIFY(sameSpanVec(zValues, *samples));

    // A resolved sample array must be naturally aligned; refuse it explicitly.
    auto shifted = std::make_shared<QByteArray>(QByteArray(1, '\0')
        + QByteArray(reinterpret_cast<const char*>(samples->data()), qsizetype(samples->size() * sizeof(float))));
    QBuffer misalignedInput(&encoded); QVERIFY(misalignedInput.open(QIODevice::ReadOnly));
    const auto misaligned = GraphicsSceneFileIO::readGraphicsFrame(misalignedInput, GraphicsFrameContext::local(), {},
        [shifted](const std::uint8_t*, std::size_t) {
            return std::shared_ptr<const std::uint8_t>(shifted,
                reinterpret_cast<const std::uint8_t*>(shifted->constData()) + 1);
        });
    QVERIFY(!misaligned.succeeded());
    QCOMPARE(misaligned.error, GraphicsSceneFileError::InvalidData);
}

void GraphicsSceneFileLoaderTests::binaryDeviceRejectsTruncationAndInvalidModes()
{
    GraphicsFrameAssembler builder;
    builder.addRange("range", makeRange());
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
        cloud.xyz = builder.seal(std::move(region));
        builder.addPointCloud("cloud", std::move(cloud));
        frame = std::move(builder).publish().value();
    }
    QCOMPARE(frame.pointClouds().front().payload.xyz.size(), xyzCount);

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
    const auto& xyz = loaded.frame.pointClouds().front().payload.xyz;
    QCOMPARE(xyz.size(), xyzCount);
    QVERIFY(sameSpan(xyz, frame.pointClouds().front().payload.xyz));
}

void GraphicsSceneFileLoaderTests::gfdSurfaceArraysBeyondScalarLimitWrite()
{
    constexpr std::size_t pointCount = 4100U * 4100U;

    // Triangle indices past the scalar count, referencing three vertices.
    {
        GraphicsFrameAssembler builder;
        SurfaceMeshData mesh;
        mesh.xyz = makeSpan<float>({0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F});
        auto region = builder.reserve<std::uint32_t>(pointCount * 3U).value();
        std::uint32_t next = 0U;
        for (std::uint32_t* sample = region.begin(); sample != region.end(); ++sample)
        {
            *sample = next;
            next = next == 2U ? 0U : next + 1U;
        }
        mesh.triangles = builder.seal(std::move(region));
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
        mesh.xyz = filledSpan<float>(builder, pointCount * 3U, 3.0F);
        mesh.triangles = makeSpan<std::uint32_t>({0U, 1U, 2U});
        mesh.scalars = filledSpan<float>(builder, pointCount, 4.0F);
        mesh.rgb = filledSpan<std::uint8_t>(builder, pointCount * 3U, std::uint8_t{9});
        mesh.scalarFields.push_back({"field", filledSpan<float>(builder, pointCount, 5.0F), {}});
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
    range.zValues = filledSpan<float>(builder, sampleCount, 1.0F);
    range.rgb = filledSpan<std::uint8_t>(builder, sampleCount * 3U, std::uint8_t{7});
    QVERIFY(range.isValid());
    builder.addRange("range", std::move(range));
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
        for (const auto& image : frame.images())
            result.push_back({image.payload.data(), image.payload.pixels.size()});
        for (const auto& range : frame.ranges())
        {
            result.push_back({range.payload.zValues.data(), range.payload.zValues.sizeBytes()});
            result.push_back({range.payload.rgb.data(), range.payload.rgb.sizeBytes()});
        }
        for (const auto& cloud : frame.pointClouds())
        {
            result.push_back({cloud.payload.xyz.data(), cloud.payload.xyz.sizeBytes()});
            result.push_back({cloud.payload.rgb.data(), cloud.payload.rgb.sizeBytes()});
        }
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
            range.zValues = unfilledSpan<float>(builder, samples);
            range.rgb = unfilledSpan<std::uint8_t>(builder, samples * 3U);
            builder.addRange("range", std::move(range));
        }
        else if (kind == QLatin1String("image"))
        {
            GraphicsImage image;
            image.width = 50000;
            image.height = 45000;
            image.stride = 50000;
            image.pixelFormat = GraphicsImagePixelFormat::Mono8;
            image.pixels = unfilledSpan<std::uint8_t>(builder, std::size_t(50000) * 45000U);
            builder.addImage("image", std::move(image));
        }
        else
        {
            constexpr std::size_t points = 180000000U;
            PointCloudData cloud;
            cloud.xyz = unfilledSpan<float>(builder, points * 3U);
            cloud.rgb = unfilledSpan<std::uint8_t>(builder, points * 3U);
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
    // Above the former caps of 1024 sources, 64 scalar fields and 1 MiB strings.
    constexpr int sourceCount = 1100;
    constexpr int fieldCount = 100;
    const std::string longName(3U * 1024U * 1024U, 'n');
    GraphicsFrameAssembler builder;
    PointCloudData cloud = makePointCloud();
    for (int index = 0; index < fieldCount; ++index)
        cloud.scalarFields.push_back({"field " + std::to_string(index),
                                      makeSpan<float>({float(index), float(-index)}), {}});
    builder.addPointCloud("cloud", std::move(cloud), longName);
    SurfaceMeshData mesh = makeSurface();
    for (int index = 0; index < fieldCount; ++index)
        mesh.scalarFields.push_back({"field " + std::to_string(index),
                                     makeSpan<float>({float(index), 1.0F, 2.0F}), {}});
    builder.addSurface("surface", std::move(mesh));
    const auto root = std::make_shared<const GraphicsFrame>(std::move(builder).publish().value());
    GraphicsFrameAssembler smallBuilder;
    smallBuilder.addPointCloud("cloud", makePointCloud());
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
    const auto& cloudFields = frame.pointClouds().front().payload.scalarFields;
    const auto& surfaceFields = frame.surfaces().front().payload.scalarFields;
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
            range.zValues = numbered(builder, std::size_t(13376) * 9528U);
            builder.addRange("range", std::move(range));
        }
        else if (kind == QLatin1String("triangles"))
        {
            SurfaceMeshData mesh = makeSurface();
            auto region = builder.reserve<std::uint32_t>(50000001U * std::size_t(3)).value();
            std::uint32_t state = 1U;
            for (std::uint32_t& index : region)
            {
                state = state * 1664525U + 1013904223U;
                index = (state >> 16U) % 3U;
            }
            mesh.triangles = builder.seal(std::move(region));
            builder.addSurface("surface", std::move(mesh));
        }
        else
        {
            PointCloudData cloud;
            cloud.xyz = numbered(builder, (kind == QLatin1String("points") ? 50000001U : 180000000U) * std::size_t(3));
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
        QVERIFY(sameSpan(loaded.frame.ranges().front().payload.zValues, frame.ranges().front().payload.zValues));
    else if (kind == QLatin1String("triangles"))
        QVERIFY(sameSpan(loaded.frame.surfaces().front().payload.triangles, frame.surfaces().front().payload.triangles));
    else
        QVERIFY(sameSpan(loaded.frame.pointClouds().front().payload.xyz, frame.pointClouds().front().payload.xyz));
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
        builder.addImage("image", graphicsImageFromQImage(builder, makeImage()).value(), "Image");
    }
    if (hasComponent(componentMask, 2))
    {
        builder.addRange("range", makeRange(), "Range");
    }
    if (hasComponent(componentMask, 4))
    {
        builder.addPointCloud("point-cloud", makePointCloud(), "Point Cloud");
    }
    if (hasComponent(componentMask, 8))
    {
        builder.addSurface("surface", makeSurface(), "Surface");
    }
    builder.content().metadata.sourceName = "combination";
    const GraphicsFrame frame = std::move(builder).publish().value();

    const QString path = directory.filePath(QStringLiteral("frame-%1.gfd").arg(componentMask));
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(frame, path);
    QVERIFY2(saved.success, qPrintable(saved.error));

    const GraphicsFrameFileLoadResult loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(GraphicsFrameAccess::fileOrigin(loaded.frame).component, GraphicsFrameComponent::None);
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
        QVERIFY(sameSpan(loaded.frame.ranges().front().payload.zValues, frame.ranges().front().payload.zValues));
    }
    if (frame.hasPointCloud())
    {
        QCOMPARE(loaded.frame.pointClouds().front().payload.coordinateUnit, frame.pointClouds().front().payload.coordinateUnit);
        QVERIFY(sameSpan(loaded.frame.pointClouds().front().payload.xyz, frame.pointClouds().front().payload.xyz));
    }
    if (frame.hasSurfaceMesh())
    {
        QCOMPARE(loaded.frame.surfaces().front().payload.coordinateUnit, frame.surfaces().front().payload.coordinateUnit);
        QVERIFY(sameSpan(loaded.frame.surfaces().front().payload.xyz, frame.surfaces().front().payload.xyz));
        QVERIFY(sameSpan(loaded.frame.surfaces().front().payload.triangles, frame.surfaces().front().payload.triangles));
    }
}

void GraphicsSceneFileLoaderTests::roundTripsNativeMono16Image()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    GraphicsFrameAssembler builder;
    auto region = builder.reserve<std::uint8_t>(8U, alignof(std::uint16_t)).value();
    auto* samples = reinterpret_cast<std::uint16_t*>(region.data());
    samples[0] = 16U;
    samples[1] = 32U;
    samples[2] = 48U;
    samples[3] = 64U;

    GraphicsImage image;
    image.pixels = builder.seal(std::move(region));
    image.width = 2;
    image.height = 2;
    image.stride = 4;
    image.bitsPerPixel = 16;
    image.declaredMonoSourceBits = 12;
    image.pixelFormat = GraphicsImagePixelFormat::Mono16;
    image.frameSequence = 7U;

    builder.addImage("image", std::move(image), "Image");
    const GraphicsFrame frame = std::move(builder).publish().value();
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(
        frame, directory.filePath(QStringLiteral("mono16.gfd")));
    QVERIFY2(saved.success, qPrintable(saved.error));

    const GraphicsFrameFileLoadResult loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY(loaded.succeeded());
    QVERIFY(loaded.frame.hasImage());
    QCOMPARE(loaded.frame.images().front().payload.pixelFormat, GraphicsImagePixelFormat::Mono16);
    QCOMPARE(loaded.frame.images().front().payload.declaredMonoSourceBits, std::uint8_t(12));
    QCOMPARE(loaded.frame.images().front().payload.frameSequence, std::uint64_t(7));
    QCOMPARE(loaded.frame.images().front().payload.stride, 4);
    const auto* loadedSamples = reinterpret_cast<const std::uint16_t*>(loaded.frame.images().front().payload.data());
    QCOMPARE(loadedSamples[0], std::uint16_t(16));
    QCOMPARE(loadedSamples[3], std::uint16_t(64));
}

void GraphicsSceneFileLoaderTests::keepsRangeWithoutDerivedGeometry()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    GraphicsFrameAssembler builder;
    builder.addRange("range", makeRange(), "Range");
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
        builder.addImage("image", graphicsImageFromQImage(builder, image).value(), "Image");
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
        QVERIFY(sameSpan(restored.root->images().front().payload.pixels, original.root->images().front().payload.pixels));
    }
    QVERIFY(!sameSpan(loaded.sources[0].root->images().front().payload.pixels,
                      loaded.sources[1].root->images().front().payload.pixels));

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
        PointCloudData cloud = makePointCloud();
        cloud.coordinateUnit = unit;
        SurfaceMeshData mesh = makeSurface();
        mesh.coordinateUnit = unit;
        builder.addPointCloud("cloud", std::move(cloud), "Cloud")
            .addSurface("surface", std::move(mesh), "Surface");
        const GraphicsFrame frame = std::move(builder).publish().value();

        const QString path = directory.filePath(QStringLiteral("units-%1.gfd").arg(static_cast<int>(unit)));
        const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(frame, path);
        QVERIFY2(saved.success, qPrintable(saved.error));
        const auto loaded = GraphicsSceneFileIO::loadGraphicsFrame(path, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        QVERIFY(loaded.frame.pointClouds().front().payload.coordinateUnit == unit);
        QVERIFY(loaded.frame.surfaces().front().payload.coordinateUnit == unit);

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
        QVERIFY(borrowed.frame.pointClouds().front().payload.coordinateUnit == unit);
        QVERIFY(borrowed.frame.surfaces().front().payload.coordinateUnit == unit);
    }
}

void GraphicsSceneFileLoaderTests::gfdAffineRangeRoundTrip()
{
    GraphicsFrameBuilder builder;
    auto range = builder.addRange("affine", 3, 2, GraphicsRangeChannel::Intensity);
    QVERIFY(range);
    range->lengthUnit = GraphicsLengthUnit::Unspecified;
    range->xyCoordinateMode = RangeFrameXYCoordinateMode::AffinePhysical;
    range->xOffset = 17.000000125; range->yOffset = -6.25;
    range->xScale = 0.0; range->yScale = 0.0;
    range->xRowStep = -1.5; range->yColumnStep = 0.25;
    for (std::size_t sample = 0; sample < 6U; ++sample)
    {
        range.z()[sample] = static_cast<float>(10U + sample);
        range.intensity()[sample] = static_cast<float>(20U + sample * 2U);
    }
    const auto source = std::move(builder).publish();
    QVERIFY(source);
    const auto check = [&](const GraphicsFrame& frame) {
        QVERIFY(frame.hasRangeFrame());
        const RangeFrame& payload = frame.firstRange()->payload;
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
        const auto first = payload.precisePhysicalXYAt(0U);
        const auto last = payload.precisePhysicalXYAt(5U);
        QVERIFY(first[0] == 17.000000125 && first[1] == -6.25);
        QVERIFY(last[0] == 17.000000125 - 1.5 && last[1] == -5.75);
        QCOMPARE(payload.zValues[5], 15.F);
        QCOMPARE(payload.intensity[5], 30.F);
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
    const auto cloud = builder.addPointCloud("cloud",3U,GraphicsPointCloudChannel::Rgb,"Measured cloud");
    const MeasurementFieldDescriptor intensity{"geometry.i","Intensity","ADU",MeasurementValueDomain::Native,
                                              MeasurementSampleKind::Point,16};
    const MeasurementFieldDescriptor confidence{"geometry.c","Confidence","%",MeasurementValueDomain::Decoded,
                                               MeasurementSampleKind::Point,32};
    QVERIFY(cloud.addScalarField("Intensity",intensity));
    QVERIFY(cloud.addScalarField("Confidence",confidence));
    const std::array<float,9> xyz{1.f,2.f,3.f,4.f,5.f,6.f,7.f,8.f,9.f};
    const std::array<std::uint8_t,9> rgb{1,2,3,4,5,6,7,8,9};
    const std::array<float,3> i{4.f,5.f,6.f}, c{.25f,.5f,.75f};
    QVERIFY(cloud.xyz() && cloud.rgb() && cloud.scalarValues("Intensity") && cloud.scalarValues("Confidence"));
    std::copy(xyz.begin(),xyz.end(),cloud.xyz());
    std::copy(rgb.begin(),rgb.end(),cloud.rgb());
    std::copy(i.begin(),i.end(),cloud.scalarValues("Intensity"));
    std::copy(c.begin(),c.end(),cloud.scalarValues("Confidence"));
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
    const auto& actual=reloaded[0].payload;
    const auto& original=frame.pointClouds()[0].payload;
    QVERIFY(sameSpan(actual.xyz,original.xyz) && sameSpan(actual.rgb,original.rgb));
    QCOMPARE(actual.scalarFields.size(),std::size_t{2});
    for (std::size_t index=0;index<2;++index) {
        const auto& decoded=actual.scalarFields[index];
        const auto& expected=original.scalarFields[index];
        QCOMPARE(decoded.name,expected.name);
        QVERIFY(sameSpan(decoded.values,expected.values));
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
            SurfaceMeshData mesh = makeSurface();
            mesh.coordinateUnit = unit;
            builder.addSurface("surface", std::move(mesh), "Surface");
        }
        else
        {
            PointCloudData cloud = makePointCloud();
            cloud.coordinateUnit = unit;
            builder.addPointCloud("cloud", std::move(cloud), "Cloud");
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
        const QByteArray millimeter = encodeWithUnit(GraphicsLengthUnit::Millimeter, surface);
        const QByteArray nanometer = encodeWithUnit(GraphicsLengthUnit::Nanometer, surface);
        QVERIFY(!millimeter.isEmpty());
        QCOMPARE(millimeter.size(), nanometer.size());
        // The unit is the only byte that changes between the two encodings.
        qsizetype differing = -1;
        int differences = 0;
        for (qsizetype index = 0; index < millimeter.size(); ++index)
        {
            if (millimeter[index] != nanometer[index])
            {
                differing = index;
                ++differences;
            }
        }
        QCOMPARE(differences, 1);
        QByteArray corrupted = millimeter;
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
                                    "field domain", "field sample kind", "image packing"})
    {
        QTest::newRow(field) << QString::fromLatin1(field);
    }
}

void GraphicsSceneFileLoaderTests::gfdStoresEveryFrameThatCanBePublished()
{
    QFETCH(const QString, field);
    GraphicsFrameAssembler builder;
    RangeFrame range = makeRange();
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
    builder.addRange("range", std::move(range), "Range");
    GraphicsImage image = graphicsImageFromQImage(builder, makeImage()).value();
    if (field == QLatin1String("image packing"))
        image.packing = static_cast<GraphicsImagePacking>(200);
    builder.addImage("image", std::move(image), "Image");
    const auto published = std::move(builder).publish();
    const bool valid = field == QLatin1String("none");
    QCOMPARE(published.hasValue(), valid);
    QCOMPARE(published.reason().empty(), valid);
    if (!valid) return;

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("scene.gfd"));
    const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(published.value(), path);
    QVERIFY2(saved.success, qPrintable(saved.error));
    QVERIFY(GraphicsSceneFileIO::loadGraphicsFrame(path, GraphicsFrameContext::local()).succeeded());
}

void GraphicsSceneFileLoaderTests::gfdGoldenSceneLoadsLiteralContent()
{
    // Every version from 1.0.0 must keep reading this layout, so the expected
    // content stays literal and never follows the running version.
    const auto loaded = GraphicsSceneFileIO::loadGraphicsFrame(
        QStringLiteral(GFD_GOLDEN_PATH), GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));

    const RangeFrame& range = loaded.frame.ranges().front().payload;
    QCOMPARE(range.width, 2);
    QCOMPARE(range.height, 2);
    QVERIFY(range.lengthUnit == GraphicsLengthUnit::Micrometer);
    QVERIFY(sameSpanVec(range.zValues, std::vector<float>({1.0F, 2.0F, 3.0F, 4.0F})));

    const PointCloudData& cloud = loaded.frame.pointClouds().front().payload;
    QVERIFY(cloud.coordinateUnit == GraphicsLengthUnit::Micrometer);
    QVERIFY(sameSpanVec(cloud.xyz, std::vector<float>({0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F})));

    const SurfaceMeshData& surface = loaded.frame.surfaces().front().payload;
    QVERIFY(surface.coordinateUnit == GraphicsLengthUnit::Nanometer);
    QVERIFY(sameSpanVec(surface.xyz, std::vector<float>({0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F})));
    QVERIFY(sameSpanVec(surface.triangles, std::vector<std::uint32_t>({0U, 1U, 2U})));
    QVERIFY(sameSpanVec(surface.scalars, std::vector<float>({5.0F, 6.0F, 7.0F})));

    const GraphicsImage& image = loaded.frame.images().front().payload;
    QCOMPARE(image.width, 2);
    QCOMPARE(image.height, 2);
    QCOMPARE(image.stride, 8);
    QCOMPARE(image.pixels.size(), std::size_t(16));
    QCOMPARE(image.pixels.data()[0], std::uint8_t{255});
    QCOMPARE(image.pixels.data()[1], std::uint8_t{0});
    QCOMPARE(image.pixels.data()[8], std::uint8_t{255});

    GraphicsCaptureInfo capture;
    GraphicsCaptureFixture::fill(capture, 7U);
    QVERIFY(GraphicsCaptureFixture::same(loaded.frame.images().front().descriptor.capture, capture));
    QVERIFY(GraphicsCaptureFixture::same(loaded.frame.ranges().front().descriptor.capture, GraphicsCaptureInfo{}));
    QCOMPARE(loaded.frame.metadata().attributes.size(), std::size_t(1));
    QCOMPARE(loaded.frame.metadata().attributes[0].name, std::string("Station"));
    QCOMPARE(loaded.frame.metadata().attributes[0].integer, std::int64_t{7});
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
        QCOMPARE(candidate.sourceComponents().size(), std::size_t(1));
        QCOMPARE(candidate.images().size(), std::size_t(1));
        const auto& original = candidate.firstSourceComponent()->payload;
        const auto& display = *candidate.firstImage();
        QVERIFY(original.layout.format == fixture.layout.format);
        QCOMPARE(original.partBytes.size(), std::size_t(1));
        QCOMPARE(original.partBytes[0].size(), fixture.bytes.size());
        QVERIFY(std::equal(fixture.bytes.begin(), fixture.bytes.end(), original.partBytes[0].data()));
        QCOMPARE(display.payload.pixelFormat, GraphicsImagePixelFormat::YCbCr422_8);
        QCOMPARE(display.payload.stride, fixture.stride);
        QCOMPARE(display.payload.pixels.size(), fixture.bytes.size());
        QVERIFY(std::equal(fixture.bytes.begin(), fixture.bytes.end(), display.payload.data()));
        QVERIFY(display.descriptor.sampleAliases.empty());
        QCOMPARE(display.descriptor.derivedFromSources.size(), std::size_t(1));
        QCOMPARE(display.descriptor.derivedFromSources.front().sourceComponentId, std::string("original"));
    };
    check(frame);
    QCOMPARE(frame.firstImage()->payload.data(), slot.data());
    QCOMPARE(frame.firstSourceComponent()->payload.partBytes[0].data(), slot.data());
    QCOMPARE(slot.fallbackRequests, std::size_t(0));
    const GraphicsFrame copiedReference = frame;
    check(copiedReference);
    QCOMPARE(copiedReference.firstImage()->payload.data(), slot.data());

    // Exercise the real record's existing two sample references with a normal
    // locator that identifies their one storage address. The provider retains
    // an actual relocated copy of that complete byte extent. This does not
    // invent an exact standard alias or change the generic traversal contract.
    struct SharedStorage final : GraphicsSampleLocator, GraphicsSampleProvider
    {
        GraphicsSpan<std::uint8_t> input, relocated;
        mutable std::size_t located = 0U, provided = 0U;
        GraphicsResult<GraphicsStoragePlace> locate(const void* data, std::size_t size,
            std::size_t alignment) const noexcept override
        {
            if (data != input.data() || size != input.size() || alignment == 0U
                || reinterpret_cast<std::uintptr_t>(data) % alignment != 0U)
                return GraphicsFrameError::InvalidInput;
            ++located;
            return GraphicsStoragePlace{0U, 0U};
        }
        GraphicsResult<GraphicsSpan<std::uint8_t>> samples(const GraphicsStoragePlace& place,
            std::uint64_t size, std::size_t alignment) const noexcept override
        {
            if (place.storage != 0U || place.offset != 0U || size != relocated.size() || alignment == 0U
                || reinterpret_cast<std::uintptr_t>(relocated.data()) % alignment != 0U)
                return GraphicsFrameError::InvalidInput;
            ++provided;
            return relocated;
        }
    } storage;
    storage.input = frame.firstSourceComponent()->payload.partBytes[0];
    auto context = GraphicsFrameContext::local();
    GraphicsSampleComponentLayout copiedLayout;
    copiedLayout.parts.resize(1U);
    GraphicsFrameBuilder backing(context);
    backing.addSourceComponent("record-storage", copiedLayout, {{storage.input.data(), storage.input.size()}});
    const auto copied = backing.publish();
    QVERIFY(copied);
    storage.relocated = copied.value().firstSourceComponent()->payload.partBytes[0];
    std::vector<std::uint8_t> record;
    QVERIFY(writeGraphicsFrameRecord(frame, storage, record));
    QCOMPARE(storage.located, std::size_t(2));
    const auto restored = readGraphicsFrameRecord(record.data(), record.size(), storage, context);
    QVERIFY(restored);
    QCOMPARE(storage.provided, std::size_t(2));
    check(restored.value());
    QCOMPARE(restored.value().firstImage()->payload.data(), storage.relocated.data());
    QCOMPARE(restored.value().firstSourceComponent()->payload.partBytes[0].data(), storage.relocated.data());
    QVERIFY(storage.relocated.data() != slot.data());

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
    builder.addImage("display", {slot.data(), width, height, GraphicsImagePixelFormat::Mono8, 0, delivered});
    if (!originalFirst) original();
    const auto published = builder.publish();
    QVERIFY(published);
    const auto& frame = published.value();
    const auto check = [&](const GraphicsFrame& candidate) {
        QVERIFY(candidate.hasSourceComponents() && candidate.hasImage());
        QCOMPARE(candidate.sourceComponents().size(), std::size_t(1));
        QCOMPARE(candidate.images().size(), std::size_t(1));
        const auto& part = candidate.firstSourceComponent()->payload.partBytes[0];
        QCOMPARE(part.size(), std::size_t(8));
        for (std::size_t index = 0U; index < part.size(); ++index)
            QCOMPARE(part.data()[index], pattern(8U + index));
        const auto& image = candidate.firstImage()->payload;
        QVERIFY(image.isValid());
        QCOMPARE(image.width, width);
        QCOMPARE(image.height, height);
        QCOMPARE(image.pixelFormat, GraphicsImagePixelFormat::Mono8);
        QCOMPARE(image.stride, width);
        QCOMPARE(image.pixels.size(), std::size_t(width * height));
        for (std::size_t index = 0U; index < image.pixels.size(); ++index)
            QCOMPARE(image.data()[index], index < delivered ? pattern(index) : std::uint8_t{0});
    };
    check(frame);
    QCOMPARE(frame.firstSourceComponent()->payload.partBytes[0].data(), slot.data() + 8);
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
    storage.source = {frame.firstSourceComponent()->payload.partBytes[0], frame.firstImage()->payload.pixels};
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
    QVERIFY(restored.value().firstSourceComponent()->payload.partBytes[0].data() != storage.source[0].data());
    QVERIFY(restored.value().firstImage()->payload.data() != storage.source[1].data());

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
    builder.addSourceImageView("image", "native", 0U);
    const GraphicsImageSource ownSamples{derived.data(), 5, 2, GraphicsImagePixelFormat::Mono8};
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
    QCOMPARE(frame.sourceComponents().size(), std::size_t(1));
    QCOMPARE(frame.images().size(), std::size_t(4));
    const auto& original = *frame.firstSourceComponent();
    QVERIFY(original.payload.layout.format == layout.format);
    QVERIFY(original.payload.layout.source.sourceId == 0U);
    QVERIFY(original.payload.layout.parts[0].source.partId == 0U);
    QVERIFY(std::equal(raw.begin(), raw.end(), original.payload.partBytes[0].begin()));
    QCOMPARE(frame.firstImage()->payload.pixels.data(), original.payload.partBytes[0].data());
    QVERIFY(frame.firstImage()->payload.pixels.allocation() == original.payload.partBytes[0].allocation());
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
        const auto& singleImage = *readSingle.frame.firstImage();
        QVERIFY(std::equal(derived.begin(), derived.end(), singleImage.payload.pixels.begin()));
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
        static_cast<int>(height), GraphicsImagePixelFormat::Mono8});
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
    builder.addSourceComponent("native-mono", mono, {{monoBytes.data(), sizeof(monoBytes)}});
    const auto rawHeight = builder.addSourceComponent("native-height", height, {{heights.data(), sizeof(heights)}});
    rawHeight.capture().attributes.setText("Station", "seven");
    builder.addSourceComponent("auxiliary", opaque, {{opaqueBytes.data(), sizeof(opaqueBytes)}});
    builder.addSourceImageView("image", "native-mono", 0U);
    const auto range = builder.addSourceRangeView("range", "native-height", 0U, GraphicsRangeChannel::ValidMask);
    range->zScale = 2.0;
    range->zOffset = 10.0;
    range->lengthUnit = GraphicsLengthUnit::Micrometer;
    std::memcpy(range.validMask(), mask.data(), sizeof(mask));
    builder.metadata().frameIndex = 0U;
    const auto result = builder.publish();
    QVERIFY(result);
    const auto frame = result.value();

    const auto verify = [&](const GraphicsFrame& restored) {
        QVERIFY(restored.isValid());
        QCOMPARE(restored.sourceComponents().size(), std::size_t(3));
        QCOMPARE(restored.images().size(), std::size_t(1));
        QCOMPARE(restored.ranges().size(), std::size_t(1));
        const auto sources = restored.sourceComponents();
        const auto& image = restored.firstImage()->payload;
        const auto& range = restored.firstRange()->payload;
        QCOMPARE(image.stride, 4);
        QCOMPARE(image.pixels.data(), sources[0].payload.partBytes[0].data());
        QVERIFY(image.pixels.allocation() == sources[0].payload.partBytes[0].allocation());
        QVERIFY(std::equal(monoBytes.begin(), monoBytes.end(), image.pixels.begin()));
        QCOMPARE(static_cast<const void*>(range.zValues.data()),
                 static_cast<const void*>(sources[1].payload.partBytes[0].data()));
        QVERIFY(range.zValues.allocation() == sources[1].payload.partBytes[0].allocation());
        QVERIFY(std::equal(heights.begin(), heights.end(), range.zValues.begin()));
        QVERIFY(std::equal(mask.begin(), mask.end(), range.validMask.begin()));
        QCOMPARE(range.physicalZAt(0U, GraphicsLengthUnit::Micrometer), 13.0F);
        QVERIFY(std::isnan(range.physicalZAt(2, 0)));
        QVERIFY(sources[1].payload.layout.format == height.format);
        QVERIFY(sources[1].payload.layout.source.sourceId == 0U);
        QVERIFY(sources[1].descriptor.capture.attributes.find("Station"));
        QVERIFY(sources[2].payload.layout.format == opaque.format && !sources[2].payload.layout.extent);
        QVERIFY(std::equal(opaqueBytes.begin(), opaqueBytes.end(), sources[2].payload.partBytes[0].begin()));
        QVERIFY(restored.metadata().frameIndex == 0U);
        QCOMPARE(restored.firstImage()->descriptor.sampleAliases.front().sourceComponentId, std::string("native-mono"));
        QCOMPARE(restored.firstRange()->descriptor.sampleAliases.front().sourceComponentId, std::string("native-height"));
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
    // The typed aliases point at those source arrays, not extra stream records.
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
    const auto& borrowedZ = borrowed.frame.firstRange()->payload.zValues;
    const auto begin = reinterpret_cast<std::uintptr_t>(bytes->constData());
    const auto address = reinterpret_cast<std::uintptr_t>(borrowedZ.data());
    QVERIFY(address >= begin && address < begin + static_cast<std::uintptr_t>(bytes->size()));
    QCOMPARE(address % alignof(float), std::uintptr_t(0));
    const std::weak_ptr<QByteArray> owner = bytes;
    auto kept = borrowedZ;
    input.close();
    input.setBuffer(nullptr);
    output.setBuffer(nullptr);
    bytes.reset();
    borrowed.frame = {};
    QVERIFY(!owner.expired() && kept[3] == -3.5F);
    kept = {};
    QVERIFY(owner.expired());

    // Saving a selected range retains its original source. A replaced measured
    // Z plane remains a different derived value without relabeling original bytes.
    GraphicsSaveSnapshot snapshot;
    snapshot.frame = std::make_shared<const GraphicsFrame>(frame);
    snapshot.selected.rangeId = "range";
    const auto leaf = snapshot.materializeSelection();
    QVERIFY(leaf.isValid() && leaf.sourceComponents().size() == 1U);
    QCOMPARE(static_cast<const void*>(leaf.firstRange()->payload.zValues.data()),
             static_cast<const void*>(leaf.firstSourceComponent()->payload.partBytes[0].data()));
    RangeFrame changed = frame.firstRange()->payload;
    changed.zValues = makeSpan<float>({11, 12, 13, 14, 15, 16});
    snapshot.selected.range = publishedRange(changed);
    const auto derived = snapshot.materializeFrame();
    QVERIFY(derived.isValid() && derived.sourceComponents().size() == 3U);
    QVERIFY(derived.firstRange()->descriptor.sampleAliases.empty());
    QCOMPARE(derived.firstRange()->descriptor.derivedFromSources.size(), std::size_t(1));
    QCOMPARE(derived.firstRange()->descriptor.derivedFromSources[0].sourceComponentId, std::string("native-height"));
    QVERIFY(derived.firstRange()->descriptor.derivedFromSources[0].partIndex == 0U);
    QCOMPARE(derived.firstRange()->payload.zValues[0], 11.0F);
    QCOMPARE(derived.sourceComponents()[1].payload.partBytes[0].data(),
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

    // A Local external resolver may supply a valid unaligned source byte
    // buffer when there is no typed view requiring natural float alignment.
    GraphicsFrameBuilder rawCoordinate;
    rawCoordinate.addSourceComponent("height-bytes", height, {{heights.data(), sizeof(heights)}});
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
    QVERIFY(!rawView.frame.hasRangeFrame());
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
    QVERIFY(!graphicsSourceCanAliasImage(unreported, 0U, auxiliary.size()));
    QVERIFY(graphicsSourceCanAliasImage(vendor, 0U, wordBytes.size()));
    QVERIFY(graphicsSourceCanAliasRangeZ(part, 0U, sizeof(z)));

    GraphicsFrameBuilder builder;
    builder.addSourceComponent("unreported", unreported, {{auxiliary.data(), auxiliary.size()}});
    builder.addSourceComponent("vendor-image", vendor, {{wordBytes.data(), wordBytes.size()}});
    builder.addSourceComponent("vendor-part", part, {{z.data(), sizeof(z)}});
    builder.addSourceImageView("image", "vendor-image", 0U);
    const auto range = builder.addSourceRangeView("range", "vendor-part", 0U, GraphicsRangeChannel::ValidMask);
    range->zOffset = 10.0; range->zScale = 2.0; range->lengthUnit = GraphicsLengthUnit::Micrometer;
    std::memcpy(range.validMask(), mask.data(), mask.size());
    const auto frame = builder.publish();
    QVERIFY(frame);

    const auto check = [&](const GraphicsFrame& restored) {
        QCOMPARE(restored.sourceComponents().size(), std::size_t(3));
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
        const auto& image = restored.firstImage()->payload;
        const auto& measured = restored.firstRange()->payload;
        QCOMPARE(image.data(), sources[1].payload.partBytes[0].data());
        QVERIFY(std::equal(wordBytes.begin(), wordBytes.end(), image.pixels.begin()));
        QCOMPARE(graphicsImageScalarAt(image, 1, 1), double(0x0807));
        QCOMPARE(static_cast<const void*>(measured.zValues.data()),
                 static_cast<const void*>(sources[2].payload.partBytes[0].data()));
        QVERIFY(std::equal(z.begin(), z.end(), measured.zValues.begin()));
        QVERIFY(std::equal(mask.begin(), mask.end(), measured.validMask.begin()));
        QCOMPARE(measured.physicalZAt(3U, GraphicsLengthUnit::Micrometer), 19.0F);
        QCOMPARE(measured.physicalZAt(1, 1), 0.019F); // default display unit is millimetres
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
    const auto image = builder.addImage("decoded", 3, 2, GraphicsImagePixelFormat::Mono16);
    image->declaredMonoSourceBits = 12U;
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
    QVERIFY(decoded.descriptor.sampleAliases.empty());
    QCOMPARE(decoded.descriptor.derivedFromSources.size(), std::size_t(1));
    QCOMPARE(decoded.descriptor.derivedFromSources[0].sourceComponentId, original.descriptor.id);
    QVERIFY(decoded.descriptor.derivedFromSources[0].partIndex == 0U);
    QVERIFY(original.payload.layout.format == layout.format && original.payload.layout.parts[0].raster->rowStrideBits == 48U);
    QVERIFY(std::equal(packed.begin(), packed.end(), original.payload.partBytes[0].begin()));
    QVERIFY(decoded.payload.pixels.data() != original.payload.partBytes[0].data());
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 3; ++x)
            QCOMPARE(graphicsImageScalarAt(decoded.payload, x, y), static_cast<double>(codes[y * 3 + x]));
}

void GraphicsSceneFileLoaderTests::standardEncodedJpegAliasRetainsPixelsAndSource()
{
    using namespace GraphicsJpegSourceFixture;
    using F = GraphicsImagePixelFormat;
    const GraphicsFormatIdentity payloadType{GraphicsFormatAuthority::GenTLPayloadType, 5U, std::nullopt, {}};
    const GraphicsFormatIdentity partType{GraphicsFormatAuthority::GenTLPartDataType, 10U, std::nullopt, {}};
    const GraphicsFormatIdentity logicalRgb{GraphicsFormatAuthority::Pfnc, 0x02180014U, std::nullopt, {}};
    const auto legacy = GraphicsFrame::fromImage({bytes.data(), width, height, F::Jpeg, width, bytes.size()});
    QVERIFY(legacy);
    QImage legacyBuffer;
    const auto former = NativeImageConversion::convertGraphicsImageToQImage(
        legacy.value().firstImage()->payload, legacyBuffer, QSize{}, 1);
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
        QVERIFY(graphicsSourceCanAliasImage(layout, 0U, bytes.size()));
        GraphicsFrameBuilder builder;
        auto* reserved = builder.reserve(bytes.size());
        QVERIFY(reserved);
        std::memcpy(reserved, bytes.data(), bytes.size());
        builder.addSourceComponent("jpeg-original", layout, {{reserved, bytes.size()}});
        const auto view = builder.addSourceImageView("image", "jpeg-original", 0U);
        QVERIFY(!view.data());
        const auto published = builder.publish();
        QVERIFY(published);
        QCOMPARE(published.value().firstImage()->payload.pixels.data(), static_cast<const std::uint8_t*>(reserved));
        const auto verify = [&](const GraphicsFrame& frame) {
            QVERIFY(frame.hasImage() && frame.hasSourceComponents());
            const auto& image = frame.firstImage()->payload;
            const auto& original = frame.firstSourceComponent()->payload;
            QVERIFY(original.layout.format == layout.format);
            QVERIFY(original.layout.parts[0].format == part.format);
            QVERIFY(original.layout.parts[0].encoding == part.encoding);
            QVERIFY(!original.layout.parts[0].raster);
            QCOMPARE(image.pixelFormat, F::Jpeg);
            QCOMPARE(image.width, width); QCOMPARE(image.height, height);
            QCOMPARE(image.pixels.data(), original.partBytes[0].data());
            QVERIFY(image.pixels.allocation() == original.partBytes[0].allocation());
            QCOMPARE(image.pixels.size(), bytes.size());
            QVERIFY(std::equal(bytes.begin(), bytes.end(), image.pixels.begin()));
            std::size_t spans = 0U, size = 0U;
            auto count = [&](const auto& span, std::size_t, std::size_t) {
                if (!span.empty()) { ++spans; size += span.sizeBytes(); }
            };
            graphics_frame_detail::forEachSpan(frame, count);
            QCOMPARE(spans, std::size_t(1)); QCOMPARE(size, bytes.size());
            QImage buffer;
            const auto raster = NativeImageConversion::convertGraphicsImageToQImage(image, buffer, QSize{}, 1);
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
    QVERIFY(!graphicsSourceCanAliasImage(layout, 0U, bytes.size()));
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
    using F = GraphicsImagePixelFormat;
    using P = GraphicsImagePacking;
    struct Fixture
    {
        std::uint32_t code; F format; P packing; int bits; int channels;
        bool checkColor = false; bool bgr = false; bool checkBiColor = false; bool gev = false;
    };
    // Exact official PFNC identifiers + independently stated typed semantics.
    std::vector<Fixture> fixtures = {
        {0x01080001U, F::Mono8, P::Packed, 8, 1},
        {0x01100003U, F::Mono10, P::LowBits, 10, 1},
        {0x01100005U, F::Mono12, P::LowBits, 12, 1},
        {0x01100025U, F::Mono14, P::LowBits, 14, 1},
        {0x01100007U, F::Mono16, P::Packed, 16, 1},
        {0x010A0046U, F::Mono10, P::Packed, 10, 1},
        {0x010C0047U, F::Mono12, P::Packed, 12, 1},
        {0x010E0104U, F::Mono14, P::Packed, 14, 1},
        {0x01080008U, F::BayerGR8, P::Packed, 8, 1},
        {0x0110000CU, F::BayerGR10, P::LowBits, 10, 1},
        {0x01100010U, F::BayerGR12, P::LowBits, 12, 1},
        {0x01100109U, F::BayerGR14, P::LowBits, 14, 1},
        {0x0110002EU, F::BayerGR16, P::Packed, 16, 1},
        {0x010A0056U, F::BayerGR10, P::Packed, 10, 1},
        {0x010C0057U, F::BayerGR12, P::Packed, 12, 1},
        {0x010E0105U, F::BayerGR14, P::Packed, 14, 1},
        {0x01080009U, F::BayerRG8, P::Packed, 8, 1},
        {0x0110000DU, F::BayerRG10, P::LowBits, 10, 1},
        {0x01100011U, F::BayerRG12, P::LowBits, 12, 1},
        {0x0110010AU, F::BayerRG14, P::LowBits, 14, 1},
        {0x0110002FU, F::BayerRG16, P::Packed, 16, 1},
        {0x010A0058U, F::BayerRG10, P::Packed, 10, 1},
        {0x010C0059U, F::BayerRG12, P::Packed, 12, 1},
        {0x010E0106U, F::BayerRG14, P::Packed, 14, 1},
        {0x0108000AU, F::BayerGB8, P::Packed, 8, 1},
        {0x0110000EU, F::BayerGB10, P::LowBits, 10, 1},
        {0x01100012U, F::BayerGB12, P::LowBits, 12, 1},
        {0x0110010BU, F::BayerGB14, P::LowBits, 14, 1},
        {0x01100030U, F::BayerGB16, P::Packed, 16, 1},
        {0x010A0054U, F::BayerGB10, P::Packed, 10, 1},
        {0x010C0055U, F::BayerGB12, P::Packed, 12, 1},
        {0x010E0107U, F::BayerGB14, P::Packed, 14, 1},
        {0x0108000BU, F::BayerBG8, P::Packed, 8, 1},
        {0x0110000FU, F::BayerBG10, P::LowBits, 10, 1},
        {0x01100013U, F::BayerBG12, P::LowBits, 12, 1},
        {0x0110010CU, F::BayerBG14, P::LowBits, 14, 1},
        {0x01100031U, F::BayerBG16, P::Packed, 16, 1},
        {0x010A0052U, F::BayerBG10, P::Packed, 10, 1},
        {0x010C0053U, F::BayerBG12, P::Packed, 12, 1},
        {0x010E0108U, F::BayerBG14, P::Packed, 14, 1},
        {0x02180014U, F::RGB24, P::Packed, 8, 3},
        {0x02300033U, F::RGB48, P::Packed, 16, 3},
        {0x02180015U, F::BGR24, P::Packed, 8, 3},
        {0x0230004BU, F::BGR48, P::Packed, 16, 3},
        // PFNC 2.5 §§3.2, 6.1.1, 7.3: named component sequence,
        // 8-bit alpha last, and independent low-bit 16-bit words for RGB10/12.
        {0x02200016U, F::RGBA32, P::Packed, 8, 4, true},
        {0x02200017U, F::BGRA32, P::Packed, 8, 4, true, true},
        {0x02300018U, F::RGB10, P::LowBits, 10, 3, true},
        {0x02300019U, F::BGR10, P::LowBits, 10, 3, true, true},
        {0x0230001AU, F::RGB12, P::LowBits, 12, 3, true},
        {0x0230001BU, F::BGR12, P::LowBits, 12, 3, true, true},
        // PFNC 2.5 §3.1.8: two components at each pixel, with a
        // repeated horizontal RGBG or BGRG phase, not a Bayer-like row phase.
        {0x021000A5U, F::BiColorRGBG8, P::Packed, 8, 2, false, false, true},
        {0x022000A7U, F::BiColorRGBG10, P::LowBits, 10, 2, false, false, true},
        {0x021400A8U, F::BiColorRGBG10, P::Packed, 10, 2, false, false, true},
        {0x022000ABU, F::BiColorRGBG12, P::LowBits, 12, 2, false, false, true},
        {0x021800ACU, F::BiColorRGBG12, P::Packed, 12, 2, false, false, true},
        {0x021000A6U, F::BiColorBGRG8, P::Packed, 8, 2, false, true, true},
        {0x022000A9U, F::BiColorBGRG10, P::LowBits, 10, 2, false, true, true},
        {0x021400AAU, F::BiColorBGRG10, P::Packed, 10, 2, false, true, true},
        {0x022000ADU, F::BiColorBGRG12, P::LowBits, 12, 2, false, true, true},
        {0x021800AEU, F::BiColorBGRG12, P::Packed, 12, 2, false, true, true},
        // GigE Vision paired samples; deliberately distinct from PFNC p.
        {0x010C0004U, F::Mono10, P::PackedPairs, 10, 1, false, false, false, true},
        {0x010C0006U, F::Mono12, P::PackedPairs, 12, 1, false, false, false, true},
        {0x010C0026U, F::BayerGR10, P::PackedPairs, 10, 1, false, false, false, true},
        {0x010C0027U, F::BayerRG10, P::PackedPairs, 10, 1, false, false, false, true},
        {0x010C0028U, F::BayerGB10, P::PackedPairs, 10, 1, false, false, false, true},
        {0x010C0029U, F::BayerBG10, P::PackedPairs, 10, 1, false, false, false, true},
        {0x010C002AU, F::BayerGR12, P::PackedPairs, 12, 1, false, false, false, true},
        {0x010C002BU, F::BayerRG12, P::PackedPairs, 12, 1, false, false, false, true},
        {0x010C002CU, F::BayerGB12, P::PackedPairs, 12, 1, false, false, false, true},
        {0x010C002DU, F::BayerBG12, P::PackedPairs, 12, 1, false, false, false, true},
    };
    for (const auto& fixture : GraphicsStandardHighDepthColorFixture::cases)
        fixtures.push_back({fixture.code, fixture.format, fixture.bitPacked || fixture.bits == 16 ? P::Packed : P::LowBits,
            fixture.bits, fixture.channels, true, fixture.bgr});
    constexpr int height = 4;
    for (const auto& fixture : fixtures)
    {
        const int width = fixture.gev ? 6 : 5;
        const auto comment = QByteArray(fixture.gev ? "GigEVision 0x" : "PFNC 0x") + QByteArray::number(fixture.code, 16);
        const bool words = fixture.packing == P::LowBits || fixture.bits == 16;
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
        part.bitOrder = fixture.packing == P::Packed && fixture.bits > 8 && !words
            ? GraphicsSampleBitOrder::LeastSignificantFirst : GraphicsSampleBitOrder::NotApplicable;
        QVERIFY2(graphicsSourceCanAliasImage(layout, 0U, raw.size()), comment.constData());
        // Only the corresponding GenTL namespace resolves the standard.
        auto transport = layout;
        transport.format = GraphicsFormatIdentity{GraphicsFormatAuthority::GenTL, fixture.code, fixture.gev ? 1U : 4U, {}};
        QVERIFY2(graphicsSourceCanAliasImage(transport, 0U, raw.size()), comment.constData());
        if (fixture.gev)
        {
            auto otherNamespace = transport;
            otherNamespace.format->namespaceCode = 4U;
            // This declared namespace is not a qualified GEV interpretation.
            QVERIFY(!graphicsSourceCanAliasImage(otherNamespace, 0U, raw.size()));
        }

        GraphicsFrameBuilder builder;
        auto* reserved = builder.reserve(raw.size());
        QVERIFY(reserved);
        std::memcpy(reserved, raw.data(), raw.size());
        builder.addSourceComponent("original", transport, {{reserved, raw.size()}});
        const auto view = builder.addSourceImageView("view", "original", 0U);
        QVERIFY(!view.data());
        const auto published = builder.publish();
        QVERIFY2(published, comment.constData());
        const auto& native = published.value().firstImage()->payload;
        QCOMPARE(native.pixelFormat, fixture.format);
        QCOMPARE(native.packing, fixture.packing);
        QCOMPARE(native.stride, stride);
        QCOMPARE(native.data(), static_cast<const std::uint8_t*>(reserved));
        QCOMPARE(native.data(), published.value().firstSourceComponent()->payload.partBytes[0].data());
        QVERIFY(std::equal(raw.begin(), raw.end(), native.pixels.begin()));
        std::size_t spans = 0U, bytes = 0U;
        auto count = [&](const auto& span, std::size_t, std::size_t) {
            if (!span.empty()) { ++spans; bytes += span.sizeBytes(); }
        };
        graphics_frame_detail::forEachSpan(published.value(), count);
        QCOMPARE(spans, std::size_t(1)); QCOMPARE(bytes, raw.size());

        // Compare the actual existing decoder's native sample reads and raster
        // output against the former typed path from the identical source.
        GraphicsImageSource typed{raw.data(), width, height, fixture.format, stride, raw.size()};
        typed.packing = fixture.packing;
        const auto legacy = GraphicsFrame::fromImage(typed);
        QVERIFY2(legacy, comment.constData());
        const auto& legacyImage = legacy.value().firstImage()->payload;
        for (int y = 0; y < height; ++y)
            for (int i = 0; i < width * fixture.channels; ++i)
                QCOMPARE(NativePixelDecoding::readComponent(native.data() + y * native.stride, i, fixture.bits, native.packing),
                         sampleCode(y, i));
        QImage nativeBuffer, legacyBuffer;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(native, nativeBuffer, QSize{}, 1);
        const auto former = NativeImageConversion::convertGraphicsImageToQImage(legacyImage, legacyBuffer, QSize{}, 1);
        QVERIFY2(!raster.isNull() && raster.size() == former.size(), comment.constData());
        if (fixture.format == F::RGBA32)
            QCOMPARE(raster.constBits(), native.data()); // aligned RGBA uses the current direct QImage view
        for (int y = 0; y < raster.height(); ++y)
            for (int x = 0; x < raster.width(); ++x)
            {
                const auto color = raster.pixelColor(x, y);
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
                    QVERIFY(GraphicsCpu::sampleAnalysisPixel(native, x, y, C::Green) == greenCode);
                    QVERIFY(GraphicsCpu::sampleAnalysisPixel(native, x, y, C::RedOrBlue) == chromaticCode);
                    QVERIFY(!GraphicsCpu::sampleAnalysisPixel(native, x, y, C::Red));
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
            const auto plan = ImageDisplayPlan::resolve(native, {});
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                {
                    const auto r = sampleCode(y, x * fixture.channels + (fixture.bgr ? 2 : 0));
                    const auto g = sampleCode(y, x * fixture.channels + 1);
                    const auto b = sampleCode(y, x * fixture.channels + (fixture.bgr ? 0 : 2));
                    using C = GraphicsCpu::AnalysisPixelChannel;
                    QVERIFY(GraphicsCpu::sampleAnalysisPixel(native, x, y, C::Red) == r);
                    QVERIFY(GraphicsCpu::sampleAnalysisPixel(native, x, y, C::Green) == g);
                    QVERIFY(GraphicsCpu::sampleAnalysisPixel(native, x, y, C::Blue) == b);
                    const QPoint pixel(x, y);
                    auto hover = QStringLiteral("X%1 Y%2 | RGB %3 %4 %5").arg(x).arg(y).arg(r).arg(g).arg(b);
                    auto label = QStringLiteral("R %1\nG %2\nB %3").arg(r).arg(g).arg(b);
                    if (fixture.channels == 4)
                    {
                        const auto a = sampleCode(y, x * fixture.channels + 3);
                        QVERIFY(GraphicsCpu::sampleAnalysisPixel(native, x, y, C::Alpha) == a);
                        hover += QStringLiteral(" | A %1").arg(a);
                        label += QStringLiteral("\nA %1").arg(a);
                    }
                    QCOMPARE(ImageHoverSampler::nativeHoverText(native, plan, pixel), hover);
                    QCOMPARE(ImageHoverSampler::nativePixelValueText(native, plan, pixel), label);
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
        const auto& restoredImage = restored.frame.firstImage()->payload;
        const auto& restoredRaw = restored.frame.firstSourceComponent()->payload;
        QCOMPARE(restoredImage.pixelFormat, fixture.format);
        QCOMPARE(restoredImage.packing, fixture.packing);
        QCOMPARE(restoredImage.stride, stride);
        QCOMPARE(restoredImage.data(), restoredRaw.partBytes[0].data());
        QVERIFY(restoredRaw.layout.format == transport.format);
        QVERIFY(std::equal(raw.begin(), raw.end(), restoredRaw.partBytes[0].begin()));
    }

    // A valid image-continuous packed Mono12p raster can be preserved but
    // cannot be projected as byte-strided rows by the existing typed reader.
    GraphicsSampleComponentLayout continuous;
    continuous.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x010C0047U, std::nullopt, {}};
    continuous.extent = GraphicsSampleExtent{3U, 2U};
    continuous.parts.resize(1U);
    continuous.parts[0].kind = GraphicsSampleStorageKind::Raster;
    continuous.parts[0].extent = continuous.extent;
    continuous.parts[0].raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::ImageContinuous, std::nullopt};
    continuous.parts[0].bitOrder = GraphicsSampleBitOrder::LeastSignificantFirst;
    constexpr std::array<std::uint8_t, 9> packed{0x12, 0x50, 0x34, 0x78, 0xB6, 0x9A, 0xDE, 0x1C, 0xF0};
    QVERIFY(!graphicsSourceCanAliasImage(continuous, 0U, packed.size()));
    GraphicsFrameBuilder rawBuilder;
    rawBuilder.addSourceComponent("original", continuous, {{packed.data(), packed.size()}});
    const auto rawOnly = rawBuilder.publish();
    QVERIFY(rawOnly && !rawOnly.value().hasImage());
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
    QVERIFY(!graphicsSourceCanAliasImage(continuous, 0U, tightColor.size()));
    GraphicsFrameBuilder tightBuilder;
    tightBuilder.addSourceComponent("original", continuous, {{tightColor.data(), tightColor.size()}});
    const auto tightFrame = tightBuilder.publish();
    QVERIFY(tightFrame && !tightFrame.value().hasImage());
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
    QVERIFY(!graphicsSourceCanAliasImage(continuous, 0U, paddedPixels.size()));
}

void GraphicsSceneFileLoaderTests::standardWideMonoAliasesKeepOriginalValues()
{
    using namespace GraphicsStandardWideMonoSourceFixture;
    using C = GraphicsCpu::AnalysisPixelChannel;
    for (const auto& fixture : cases)
    {
        const auto raw = bytes(fixture);
        auto reported = layout(fixture.code);
        QVERIFY(graphicsSourceCanAliasImage(reported, 0U, raw.size()));
        GraphicsFrameBuilder builder;
        auto* original = builder.reserve(raw.size());
        QVERIFY(original);
        std::memcpy(original, raw.data(), raw.size());
        builder.addSourceComponent("original", reported, {{original, raw.size()}});
        builder.addSourceImageView("view", "original", 0U);
        const auto frame = builder.publish();
        QVERIFY(frame);
        QCOMPARE(frame.value().firstImage()->payload.data(), static_cast<const std::uint8_t*>(original));
        const auto check = [&](const GraphicsFrame& value) {
            const auto& source = value.firstSourceComponent()->payload;
            const auto& image = value.firstImage()->payload;
            QVERIFY(source.layout.format == reported.format);
            QCOMPARE(source.layout.parts[0].byteOrder, nativeOrder());
            QCOMPARE(image.pixelFormat, fixture.format);
            QCOMPARE(image.packing, GraphicsImagePacking::Packed);
            QCOMPARE(image.stride, stride);
            QCOMPARE(image.data(), source.partBytes[0].data());
            QVERIFY(std::equal(raw.begin(), raw.end(), source.partBytes[0].begin()));
            const auto plan = ImageDisplayPlan::resolve(image, {});
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                {
                    const auto expected = fixture.values[y * width + x];
                    QVERIFY(graphicsImageScalarAt(image, x, y) == expected);
                    QVERIFY(GraphicsCpu::sampleAnalysisPixel(image, x, y, C::Raw) == expected);
                    const auto hover = ImageHoverSampler::nativeHoverText(image, plan, QPoint(x, y));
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
                        QCOMPARE(ImageHoverSampler::nativePixelValueText(image, plan, QPoint(x, y)), code);
                    }
                }
            const auto firstHover = ImageHoverSampler::nativeHoverText(image, plan, QPoint(0, 0));
            const auto secondHover = ImageHoverSampler::nativeHoverText(image, plan, QPoint(1, 0));
            QVERIFY(firstHover.section(QStringLiteral(" | Mono "), 1)
                != secondHover.section(QStringLiteral(" | Mono "), 1));
            if (fixture.floating)
            {
                // Preserve and distinguish the existing intentional compact
                // overlay policy from the authoritative hover/sample access.
                QCOMPARE(ImageHoverSampler::nativePixelValueText(image, plan, QPoint(0, 0)), QStringLiteral("1"));
                QCOMPARE(ImageHoverSampler::nativePixelValueText(image, plan, QPoint(1, 0)), QStringLiteral("1"));
            }
            else
            {
                QCOMPARE(ImageHoverSampler::nativePixelValueText(image, plan, QPoint(0, 0)), QStringLiteral("16777216"));
                QCOMPARE(ImageHoverSampler::nativePixelValueText(image, plan, QPoint(1, 0)), QStringLiteral("16777217"));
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
            frame.value().firstImage()->payload, nativeBuffer, QSize{}, 1);
        const auto before = NativeImageConversion::convertGraphicsImageToQImage(
            reference.value().firstImage()->payload, referenceBuffer, QSize{}, 1);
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
            QVERIFY(!graphicsSourceCanAliasImage(other, 0U, otherBytes.size()));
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
        QVERIFY(graphicsSourceCanAliasImage(reported, 0U, raw.size()));
        GraphicsFrameBuilder builder;
        auto* original = builder.reserve(raw.size());
        QVERIFY(original);
        std::memcpy(original, raw.data(), raw.size());
        builder.addSourceComponent("original", reported, {{original, raw.size()}});
        builder.addSourceImageView("view", "original", 0U);
        const auto frame = builder.publish();
        QVERIFY(frame);
        QCOMPARE(frame.value().firstImage()->payload.data(), static_cast<const std::uint8_t*>(original));
        const auto check = [&](const GraphicsFrame& value) {
            const auto& source = value.firstSourceComponent()->payload;
            const auto& image = value.firstImage()->payload;
            QVERIFY(source.layout.format == reported.format);
            QCOMPARE(source.layout.parts[0].raster->rowStrideBits.value(), std::uint64_t(stride * 8));
            QCOMPARE(image.pixelFormat, fixture.format);
            QCOMPARE(image.packing, GraphicsImagePacking::Packed);
            QCOMPARE(image.stride, stride);
            QCOMPARE(image.data(), source.partBytes[0].data());
            QVERIFY(std::equal(raw.begin(), raw.end(), source.partBytes[0].begin()));
            QImage buffer;
            const auto raster = NativeImageConversion::convertGraphicsImageToQImage(image, buffer, QSize{}, 1);
            QCOMPARE(raster.size(), QSize(width, height));
            auto context = GraphicsFrameContext::local();
            const auto decoded = GraphicsCpu::decodeYcbcr422(context, image);
            QVERIFY(decoded);
            QCOMPARE(decoded.value().pixelFormat, GraphicsImagePixelFormat::RGBA32);
            QCOMPARE(decoded.value().stride, width * 4);
            QVERIFY(decoded.value().pixels.allocation() != image.pixels.allocation());
            const auto plan = ImageDisplayPlan::resolve(image, {});
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                {
                    const auto expected = codes[y * width + x];
                    QVERIFY(GraphicsCpu::sampleAnalysisPixel(image, x, y, C::Luma) == expected.y);
                    QVERIFY(GraphicsCpu::sampleAnalysisPixel(image, x, y, C::ChromaBlue) == expected.cb);
                    QVERIFY(GraphicsCpu::sampleAnalysisPixel(image, x, y, C::ChromaRed) == expected.cr);
                    const auto& color = rgb[y * width + x];
                    QCOMPARE(raster.pixelColor(x, y), QColor(color[0], color[1], color[2], 255));
                    const auto* rgba = decoded.value().data() + y * decoded.value().stride + 4 * x;
                    for (std::size_t ch = 0U; ch < 3U; ++ch) QCOMPARE(int(rgba[ch]), color[ch]);
                    QCOMPARE(int(rgba[3]), 255);
                    const auto hover = ImageHoverSampler::nativeHoverText(image, plan, QPoint(x, y));
                    QCOMPARE(hover, QStringLiteral("X%1 Y%2 | YCbCr %3 %4 %5 | RGB %6 %7 %8")
                        .arg(x).arg(y).arg(expected.y).arg(expected.cb).arg(expected.cr)
                        .arg(color[0]).arg(color[1]).arg(color[2]));
                    QCOMPARE(ImageHoverSampler::nativePixelValueText(image, plan, QPoint(x, y)),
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
    // identities must stay original-only rather than inherit full-scale RGB.
    for (const auto code : {0x0210003EU, 0x02100041U, 0x02100044U, 0x02100045U})
    {
        auto raw = bytes(cases[0]);
        raw[11] = 16; raw[13] = 235; raw[15] = 200; raw[16] = 16; raw[17] = 20; raw[18] = 240;
        if (code == 0x02100044U || code == 0x02100045U)
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width * 2; x += 2)
                    std::swap(raw[y * stride + x], raw[y * stride + x + 1]);
        const auto reported = layout(code);
        QVERIFY(!graphicsSourceCanAliasImage(reported, 0U, raw.size()));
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
    // Both original and derived physical sample spans are transported once.
    struct RelocatedSpans final : GraphicsSampleLocator, GraphicsSampleProvider
    {
        std::array<GraphicsSpan<std::uint8_t>, 2> source, destination;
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
    relocation.source = {frame.firstSourceComponent()->payload.partBytes[0],
                         frame.firstImage()->payload.pixels};
    GraphicsSampleComponentLayout rawLayout;
    rawLayout.parts.resize(relocation.source.size());
    GraphicsFrameBuilder storage(context);
    storage.addSourceComponent("record-storage", rawLayout,
        {{relocation.source[0].data(), relocation.source[0].size()},
         {relocation.source[1].data(), relocation.source[1].size()}});
    const auto copied = storage.publish();
    QVERIFY(copied);
    std::copy_n(copied.value().firstSourceComponent()->payload.partBytes.begin(),
        relocation.destination.size(), relocation.destination.begin());
    std::vector<std::uint8_t> record;
    QVERIFY(writeGraphicsFrameRecord(frame, relocation, record));
    QCOMPARE(relocation.located, std::size_t(2));
    const auto transported = readGraphicsFrameRecord(record.data(), record.size(), relocation, context);
    QVERIFY(transported);
    QCOMPARE(relocation.provided, std::size_t(2));
    check(transported.value());
    QVERIFY(transported.value().firstSourceComponent()->payload.partBytes[0].data() != relocation.source[0].data());
    QVERIFY(transported.value().firstImage()->payload.data() != relocation.source[1].data());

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
    // Both the direct projection and the file-open qualifier accept the
    // documented complete ordinary source (including its last partial byte).
    QVERIFY(GraphicsCpu::canDeriveLowBitMonoView(original.value().firstSourceComponent()->payload));
    const auto projected = GraphicsCpu::deriveLowBitMonoView(context, original.value(), "mono-source", "mono-view");
    QVERIFY(projected && !original.value().hasImage());
    QCOMPARE(projected.value().firstSourceComponent()->payload.partBytes[0].data(),
        original.value().firstSourceComponent()->payload.partBytes[0].data());
    const auto check = [&](const GraphicsFrame& frame) {
        QCOMPARE(frame.images().size(), std::size_t(1));
        QCOMPARE(frame.sourceComponents().size(), std::size_t(1));
        const auto& source = *frame.firstSourceComponent();
        const auto& output = *frame.firstImage();
        QCOMPARE(output.descriptor.derivedFromSources.size(), std::size_t(1));
        QVERIFY(output.descriptor.derivedFromSources.front().sourceComponentId == source.descriptor.id);
        QVERIFY(!output.descriptor.derivedFromSources.front().partIndex && output.descriptor.sampleAliases.empty());
        QVERIFY(source.payload.layout.format == declared.format);
        QCOMPARE(source.payload.layout.parts[0].source.partId.value(), std::uint64_t(3));
        QCOMPARE(source.payload.layout.parts[0].raster->boundary, declared.parts[0].raster->boundary);
        QVERIFY(source.payload.layout.parts[0].raster->rowStrideBits == declared.parts[0].raster->rowStrideBits);
        QCOMPARE(source.payload.layout.parts[0].bitOrder, GraphicsSampleBitOrder::LeastSignificantFirst);
        QCOMPARE(source.payload.partBytes[0].size(), raw.size());
        QVERIFY(std::equal(raw.begin(), raw.end(), source.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(source.descriptor.capture, original.value().firstSourceComponent()->descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(output.descriptor.capture, source.descriptor.capture));
        QCOMPARE(frame.metadata().frameIndex.value(), std::uint64_t(31));
        const auto& image = output.payload;
        QCOMPARE(image.pixelFormat, GraphicsImagePixelFormat::Mono16);
        QCOMPARE(image.declaredMonoSourceBits, std::uint8_t(spec.bits));
        QCOMPARE(image.pixels.size(), std::size_t(width * height * 2));
        QCOMPARE(image.stride, width * 2);
        QVERIFY(image.data() != source.payload.partBytes[0].data());
        const auto plan = ImageDisplayPlan::resolve(image, {});
        QImage scratch;
        ImageDisplayTransform transform;
        transform.setNativeSourceImage(image, plan, scratch, {}, 1);
        const auto raster = transform.displayImage();
        QCOMPARE(raster.size(), QSize(width, height));
        QCOMPARE(raster.format(), QImage::Format_Grayscale8);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto code = spec.samples[y * width + x];
                QCOMPARE(qFromLittleEndian<quint16>(image.data() + y * image.stride + 2 * x), code);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image, x, y, GraphicsCpu::AnalysisPixelChannel::Raw) == code);
                QCOMPARE(ImageHoverSampler::nativeHoverText(image, plan, QPoint(x, y)),
                    QStringLiteral("X%1 Y%2 | Mono %3 (%4)").arg(x).arg(y).arg(code)
                        .arg(QString::number(code, 16).rightJustified(4, QLatin1Char('0')).toUpper()));
                QCOMPARE(ImageHoverSampler::nativePixelValueText(image, plan, QPoint(x, y)), QString::number(code));
                const int shade = int(code) << (8 - spec.bits); // Existing low-bit Mono window policy.
                QCOMPARE(raster.pixelColor(x, y), QColor(shade, shade, shade));
            }
    };
    check(projected.value());

    checkMonoSourceContainers(projected.value(), context, check);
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
    QVERIFY(!graphicsSourceCanAliasImage(declared, 0U, spec.bytes.size()));
    const auto& originalSource = *original.value().firstSourceComponent();
    QVERIFY(GraphicsCpu::canDeriveContinuousHighBitMonoView(originalSource.payload));
    const auto projected = GraphicsCpu::deriveContinuousHighBitMonoView(
        context, original.value(), originalSource.descriptor.id, "highbit-view");
    QVERIFY(projected && !original.value().hasImage());
    QCOMPARE(projected.value().firstSourceComponent()->payload.partBytes[0].data(),
        originalSource.payload.partBytes[0].data());

    const auto check = [&](const GraphicsFrame& frame) {
        QCOMPARE(frame.images().size(), std::size_t(1));
        QCOMPARE(frame.sourceComponents().size(), std::size_t(1));
        const auto& source = *frame.firstSourceComponent();
        const auto& output = *frame.firstImage();
        QVERIFY(source.payload.layout.format == declared.format);
        QCOMPARE(source.payload.layout.parts[0].source.partId.value(), std::uint64_t(3));
        QCOMPARE(source.payload.layout.parts[0].raster->boundary, GraphicsSampleRowBoundary::ImageContinuous);
        QVERIFY(!source.payload.layout.parts[0].raster->rowStrideBits);
        QCOMPARE(source.payload.layout.parts[0].bitOrder, GraphicsSampleBitOrder::LeastSignificantFirst);
        QCOMPARE(source.payload.partBytes[0].size(), spec.bytes.size());
        QVERIFY(std::equal(spec.bytes.begin(), spec.bytes.end(), source.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(source.descriptor.capture, originalSource.descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(output.descriptor.capture, source.descriptor.capture));
        QCOMPARE(frame.metadata().frameIndex.value(), std::uint64_t(81));
        QCOMPARE(output.descriptor.derivedFromSources.size(), std::size_t(1));
        QCOMPARE(output.descriptor.derivedFromSources.front().sourceComponentId, source.descriptor.id);
        QVERIFY(!output.descriptor.derivedFromSources.front().partIndex && output.descriptor.sampleAliases.empty());

        const auto coverage = frame.imageRasterCoverage(output.descriptor.id);
        QCOMPARE(coverage.has_value(), reportMode != 0);
        QCOMPARE(source.descriptor.rasterCoverage.has_value(), reportMode != 0);
        if (coverage)
        {
            QCOMPARE(coverage->resourceId, std::string_view(output.descriptor.id));
            QVERIFY(!coverage->report->sourcePartIndex);
            QVERIFY(source.descriptor.rasterCoverage->sourcePartIndex ==
                originalSource.descriptor.rasterCoverage->sourcePartIndex);
        }
        const auto& image = output.payload;
        QCOMPARE(image.pixelFormat, GraphicsImagePixelFormat::Mono16);
        QCOMPARE(image.declaredMonoSourceBits, static_cast<std::uint8_t>(spec.bits));
        QCOMPARE(image.width, High::width);
        QCOMPARE(image.height, High::height);
        QCOMPARE(image.stride, High::width * 2);
        QCOMPARE(image.pixels.size(), std::size_t(High::width * High::height * 2));
        QVERIFY(image.data() != source.payload.partBytes[0].data());
        const auto plan = ImageDisplayPlan::resolve(image, {});
        QImage scratch;
        ImageDisplayTransform transform;
        transform.setNativeSourceImage(image, plan, scratch, {}, 1);
        const auto raster = transform.displayImage();
        QCOMPARE(raster.size(), QSize(High::width, High::height));
        QCOMPARE(raster.format(), QImage::Format_Grayscale8);
        for (int y = 0; y < High::height; ++y)
            for (int x = 0; x < High::width; ++x)
            {
                const auto code = spec.samples[y * High::width + x];
                QCOMPARE(qFromLittleEndian<quint16>(image.data() + y * image.stride + 2 * x), code);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image, x, y, GraphicsCpu::AnalysisPixelChannel::Raw) == code);
                const int shade = int(code) >> (spec.bits - 8);
                QCOMPARE(raster.pixelColor(x, y), QColor(shade, shade, shade));
                if (coverage)
                    QCOMPARE(graphicsRasterCoverageAt(coverage->report->coverage, x, y),
                        graphicsRasterCoverageAt(originalSource.descriptor.rasterCoverage->coverage, x, y));
                const QString pixelLabel = reportMode && x == 2
                    ? (y == 0 ? QStringLiteral("Unavailable") : QStringLiteral("Unknown"))
                    : QString::number(code);
                QCOMPARE(ImageHoverSampler::nativePixelValueText(image, plan, QPoint(x, y), coverage), pixelLabel);
            }
    };
    check(projected.value());
    checkMonoSourceContainers(projected.value(), context, check);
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
    QVERIFY(graphicsSourceCanAliasImage(layout, 0U, bytes.size()));
    GraphicsFrameBuilder builder;
    builder.addSourceComponent("highbit-line", layout, {{bytes.data(), bytes.size()}});
    builder.addSourceImageView("native", "highbit-line", 0U);
    const auto frame = builder.publish();
    QVERIFY(frame && frame.value().hasImage());
    const auto& source = *frame.value().firstSourceComponent();
    const auto& output = *frame.value().firstImage();
    QCOMPARE(output.payload.pixelFormat, spec.wordView);
    QCOMPARE(output.payload.packing, GraphicsImagePacking::Packed);
    QCOMPARE(output.payload.stride, stride);
    QCOMPARE(output.payload.data(), source.payload.partBytes.front().data());
    QVERIFY(output.descriptor.derivedFromSources.empty());
    QCOMPARE(output.descriptor.sampleAliases.size(), std::size_t(1));
    QVERIFY(std::equal(bytes.begin(), bytes.end(), source.payload.partBytes.front().begin()));
    for (int y = 0; y < High::height; ++y)
        for (int x = 0; x < High::width; ++x)
            QVERIFY(GraphicsCpu::sampleAnalysisPixel(output.payload, x, y, GraphicsCpu::AnalysisPixelChannel::Raw)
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
    QVERIFY(!graphicsSourceCanAliasImage(declared, 0U, depth.bytes.size()));
    const auto& originalSource = *original.value().firstSourceComponent();
    QVERIFY(GraphicsCpu::canDeriveContinuousBayerView(originalSource.payload));
    const auto projected = GraphicsCpu::deriveContinuousBayerView(
        context, original.value(), originalSource.descriptor.id, "bayer-view");
    QVERIFY(projected && !original.value().hasImage());
    QCOMPARE(projected.value().firstSourceComponent()->payload.partBytes[0].data(),
        originalSource.payload.partBytes[0].data());

    const auto check = [&](const GraphicsFrame& frame) {
        QCOMPARE(frame.images().size(), std::size_t(1));
        QCOMPARE(frame.sourceComponents().size(), std::size_t(1));
        const auto& source = *frame.firstSourceComponent();
        const auto& output = *frame.firstImage();
        QVERIFY(source.payload.layout.format == declared.format);
        QCOMPARE(source.payload.layout.parts[0].source.partId.value(), std::uint64_t(5));
        QCOMPARE(source.payload.layout.parts[0].raster->boundary, GraphicsSampleRowBoundary::ImageContinuous);
        QVERIFY(!source.payload.layout.parts[0].raster->rowStrideBits);
        QCOMPARE(source.payload.layout.parts[0].bitOrder, GraphicsSampleBitOrder::LeastSignificantFirst);
        QCOMPARE(source.payload.partBytes[0].size(), depth.bytes.size());
        QVERIFY(std::equal(depth.bytes.begin(), depth.bytes.end(), source.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(source.descriptor.capture, originalSource.descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(output.descriptor.capture, source.descriptor.capture));
        QCOMPARE(frame.metadata().frameIndex.value(), std::uint64_t(82));
        QCOMPARE(output.descriptor.derivedFromSources.size(), std::size_t(1));
        QCOMPARE(output.descriptor.derivedFromSources.front().sourceComponentId, source.descriptor.id);
        QVERIFY(!output.descriptor.derivedFromSources.front().partIndex && output.descriptor.sampleAliases.empty());

        const auto coverage = frame.imageRasterCoverage(output.descriptor.id);
        QCOMPARE(coverage.has_value(), reportMode != 0);
        QCOMPARE(source.descriptor.rasterCoverage.has_value(), reportMode != 0);
        if (coverage)
        {
            QCOMPARE(coverage->resourceId, std::string_view(output.descriptor.id));
            QVERIFY(!coverage->report->sourcePartIndex);
            QVERIFY(source.descriptor.rasterCoverage->sourcePartIndex ==
                originalSource.descriptor.rasterCoverage->sourcePartIndex);
        }
        const auto& image = output.payload;
        QCOMPARE(image.pixelFormat, spec.wordView);
        QCOMPARE(image.packing, GraphicsImagePacking::LowBits);
        QCOMPARE(image.width, Bayer::width);
        QCOMPARE(image.height, Bayer::height);
        QCOMPARE(image.stride, Bayer::width * 2);
        QCOMPARE(image.pixels.size(), std::size_t(Bayer::width * Bayer::height * 2));
        QVERIFY(image.data() != source.payload.partBytes[0].data());
        const auto plan = ImageDisplayPlan::resolve(image, {});
        for (int y = 0; y < Bayer::height; ++y)
            for (int x = 0; x < Bayer::width; ++x)
            {
                const auto code = depth.samples[y * Bayer::width + x];
                QCOMPARE(qFromLittleEndian<quint16>(image.data() + y * image.stride + 2 * x), code);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image, x, y, GraphicsCpu::AnalysisPixelChannel::Raw) == code);
                if (coverage)
                    QCOMPARE(graphicsRasterCoverageAt(coverage->report->coverage, x, y),
                        graphicsRasterCoverageAt(originalSource.descriptor.rasterCoverage->coverage, x, y));
                const QChar phase = QChar::fromLatin1(spec.tile[(y % 2) * 2 + x % 2]);
                const QString pixelLabel = reportMode && x == 2
                    ? (y < 2 ? QStringLiteral("Unavailable") : QStringLiteral("Unknown"))
                    : QStringLiteral("Raw %1 %2").arg(phase).arg(code);
                QCOMPARE(ImageHoverSampler::nativePixelValueText(image, plan, QPoint(x, y), coverage), pixelLabel);
            }
    };
    check(projected.value());
    checkMonoSourceContainers(projected.value(), context, check);
}

void GraphicsSceneFileLoaderTests::standardSignedMonoDerivedViewKeepsOriginalCodes()
{
    using namespace GraphicsStandardSignedMonoSourceFixture;
    const auto declared = layout();
    auto context = GraphicsFrameContext::local();
    const auto original = sourceFrame(context);
    QVERIFY(original && !original.value().hasImage());
    const auto projected = GraphicsCpu::deriveSignedMonoView(context, original.value(), "signed-source", "signed-view");
    QVERIFY(projected && !original.value().hasImage());
    QCOMPARE(projected.value().firstSourceComponent()->payload.partBytes[0].data(),
        original.value().firstSourceComponent()->payload.partBytes[0].data());
    const auto check = [&](const GraphicsFrame& frame) {
        QCOMPARE(frame.sourceComponents().size(), std::size_t(1));
        QCOMPARE(frame.images().size(), std::size_t(1));
        const auto& src = *frame.firstSourceComponent();
        const auto& output = *frame.firstImage();
        QVERIFY(src.payload.layout.format == declared.format);
        QCOMPARE(src.payload.layout.parts[0].raster->rowStrideBits.value(), std::uint64_t(stride * 8));
        QCOMPARE(src.payload.partBytes[0].size(), bytes.size());
        QVERIFY(std::equal(bytes.begin(), bytes.end(), src.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(src.descriptor.capture, original.value().firstSourceComponent()->descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(output.descriptor.capture, src.descriptor.capture));
        QCOMPARE(frame.metadata().frameIndex.value(), std::uint64_t(51));
        QCOMPARE(output.descriptor.derivedFromSources.size(), std::size_t(1));
        QVERIFY(output.descriptor.derivedFromSources.front().sourceComponentId == src.descriptor.id);
        QVERIFY(!output.descriptor.derivedFromSources.front().partIndex && output.descriptor.sampleAliases.empty());
        const auto& image = output.payload;
        QCOMPARE(image.pixelFormat, GraphicsImagePixelFormat::Mono32Signed);
        QCOMPARE(image.stride, width * 4);
        QCOMPARE(image.declaredMonoSourceBits, std::uint8_t(8));
        QCOMPARE(image.pixels.size(), std::size_t(width * height * 4));
        QVERIFY(image.data() != src.payload.partBytes[0].data());
        QImage scratch;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(image, scratch, {}, 1);
        QCOMPARE(raster.size(), QSize(width, height));
        const auto plan = ImageDisplayPlan::resolve(image, {});
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto value = samples[y * width + x];
                std::int32_t stored;
                std::memcpy(&stored, image.data() + y * image.stride + x * 4, sizeof(stored));
                QCOMPARE(stored, value);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image, x, y, GraphicsCpu::AnalysisPixelChannel::Raw) == value);
                QCOMPARE(ImageHoverSampler::nativeHoverText(image, plan, QPoint(x, y)),
                    QStringLiteral("X%1 Y%2 | Mono %3").arg(x).arg(y).arg(value));
                QCOMPARE(ImageHoverSampler::nativePixelValueText(image, plan, QPoint(x, y)), QString::number(value));
                // Auto grayscale uses the observed min/max; this normal
                // fixture contains both signed extrema, hence shade = code+128.
                QCOMPARE(raster.pixelColor(x, y), QColor(value + 128, value + 128, value + 128));
            }
    };
    check(projected.value());
    checkMonoSourceContainers(projected.value(), context, check);
}

void GraphicsSceneFileLoaderTests::standardMono1pAliasKeepsOriginalCodes()
{
    using namespace GraphicsStandardMono1pSourceFixture;
    for (const int stride : strides)
    {
        const auto raw = bytes(stride);
        const auto reported = layout(stride);
        QVERIFY(graphicsSourceCanAliasImage(reported, 0U, raw.size()));
        GraphicsFrameBuilder builder;
        auto* original = builder.reserve(raw.size());
        QVERIFY(original);
        std::memcpy(original, raw.data(), raw.size());
        builder.addSourceComponent("original", reported, {{original, raw.size()}});
        builder.addSourceImageView("view", "original", 0U);
        const auto frame = builder.publish();
        QVERIFY(frame);
        QCOMPARE(frame.value().firstImage()->payload.data(), static_cast<const std::uint8_t*>(original));
        const auto check = [&](const GraphicsFrame& value) {
            const auto& source = value.firstSourceComponent()->payload;
            const auto& image = value.firstImage()->payload;
            QVERIFY(source.layout.format == reported.format);
            QCOMPARE(source.layout.parts[0].raster->rowStrideBits.value(), std::uint64_t(stride * 8));
            QCOMPARE(source.layout.parts[0].bitOrder, GraphicsSampleBitOrder::LeastSignificantFirst);
            QCOMPARE(image.pixelFormat, GraphicsImagePixelFormat::Binary);
            QCOMPARE(image.packing, GraphicsImagePacking::Packed);
            QCOMPARE(image.width, width);
            QCOMPARE(image.height, height);
            QCOMPARE(image.stride, stride);
            QCOMPARE(image.data(), source.partBytes[0].data());
            QImage buffer;
            const auto raster = NativeImageConversion::convertGraphicsImageToQImage(image, buffer, QSize{}, 1);
            QCOMPARE(raster.size(), QSize(width, height));
            auto context = GraphicsFrameContext::local();
            const auto unpacked = GraphicsCpu::unpackImageCodes(context, image);
            QVERIFY(unpacked);
            QCOMPARE(unpacked.value().pixelFormat, GraphicsImagePixelFormat::Mono16);
            QCOMPARE(unpacked.value().declaredMonoSourceBits, std::uint8_t{1});
            const auto plan = ImageDisplayPlan::resolve(image, {});
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                {
                    const int expected = codes[y][x];
                    QVERIFY(GraphicsCpu::sampleAnalysisPixel(image, x, y, GraphicsCpu::AnalysisPixelChannel::Raw) == expected);
                    QCOMPARE(int(qFromLittleEndian<quint16>(unpacked.value().data() + y * unpacked.value().stride + x * 2)), expected);
                    QCOMPARE(raster.pixelColor(x, y), QColor(expected * 255, expected * 255, expected * 255));
                    QCOMPARE(ImageHoverSampler::nativeHoverText(image, plan, QPoint(x, y)),
                        QStringLiteral("X%1 Y%2 | Mono %3").arg(x).arg(y).arg(expected));
                    QCOMPARE(ImageHoverSampler::nativePixelValueText(image, plan, QPoint(x, y)), QString::number(expected));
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
    // an ordinary alternative PFNC layout, but not the existing Binary view.
    const std::array<std::uint8_t, 4> continuousBytes{0xA9, 0x4D, 0x4A, 0x02};
    auto continuous = layout(2);
    continuous.parts[0].raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::ImageContinuous, std::nullopt};
    QVERIFY(!graphicsSourceCanAliasImage(continuous, 0U, continuousBytes.size()));
    GraphicsFrameBuilder builder;
    builder.addSourceComponent("original", continuous, {{continuousBytes.data(), continuousBytes.size()}});
    const auto frame = builder.publish();
    QVERIFY(frame && !frame.value().hasImage());
    QVERIFY(frame.value().firstSourceComponent()->payload.layout.format == continuous.format);
    QVERIFY(std::equal(continuousBytes.begin(), continuousBytes.end(), frame.value().firstSourceComponent()->payload.partBytes[0].begin()));
}

void GraphicsSceneFileLoaderTests::standardRgb8a32AliasKeepsThreeOriginalCodes()
{
    using namespace GraphicsStandardRgbAlignedSourceFixture;
    using C = GraphicsCpu::AnalysisPixelChannel;
    const auto raw = bytes();
    const auto reported = layout();
    QVERIFY(graphicsSourceCanAliasImage(reported, 0U, raw.size()));
    GraphicsFrameBuilder builder;
    auto* original = builder.reserve(raw.size());
    QVERIFY(original);
    std::memcpy(original, raw.data(), raw.size());
    builder.addSourceComponent("original", reported, {{original, raw.size()}});
    builder.addSourceImageView("view", "original", 0U);
    const auto frame = builder.publish();
    QVERIFY(frame);
    QCOMPARE(frame.value().firstImage()->payload.data(), static_cast<const std::uint8_t*>(original));
    const auto check = [&](const GraphicsFrame& value) {
        const auto& source = value.firstSourceComponent()->payload;
        const auto& image = value.firstImage()->payload;
        QVERIFY(source.layout.format == reported.format);
        QCOMPARE(source.layout.parts[0].raster->rowStrideBits.value(), std::uint64_t(stride * 8));
        QCOMPARE(image.pixelFormat, GraphicsImagePixelFormat::RGBX32);
        QCOMPARE(image.packing, GraphicsImagePacking::Packed);
        QCOMPARE(image.stride, stride);
        QCOMPARE(image.data(), source.partBytes[0].data());
        QImage buffer;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(image, buffer, QSize{}, 1);
        QCOMPARE(raster.size(), QSize(width, height));
        auto context = GraphicsFrameContext::local();
        const auto unpacked = GraphicsCpu::unpackImageCodes(context, image);
        QVERIFY(unpacked);
        QCOMPARE(unpacked.value().pixelFormat, GraphicsImagePixelFormat::RGB48);
        const auto plan = ImageDisplayPlan::resolve(image, {});
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto r = colors[y][x][0], g = colors[y][x][1], b = colors[y][x][2];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image, x, y, C::Red) == r);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image, x, y, C::Green) == g);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image, x, y, C::Blue) == b);
                QVERIFY(!GraphicsCpu::sampleAnalysisPixel(image, x, y, C::Alpha));
                const auto* unpackedPixel = unpacked.value().data() + y * unpacked.value().stride + 6 * x;
                for (int ch = 0; ch < 3; ++ch)
                    QCOMPARE(int(qFromLittleEndian<quint16>(unpackedPixel + 2 * ch)), colors[y][x][ch]);
                QCOMPARE(raster.pixelColor(x, y), QColor(r, g, b, 255));
                QCOMPARE(ImageHoverSampler::nativeHoverText(image, plan, QPoint(x, y)),
                    QStringLiteral("X%1 Y%2 | RGB %3 %4 %5").arg(x).arg(y).arg(r).arg(g).arg(b));
                QCOMPARE(ImageHoverSampler::nativePixelValueText(image, plan, QPoint(x, y)),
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

    // A valid BGR8a32 has different channel order and an alignment byte
    // (not BGRA alpha). It now has its own exact native BGRX view. Merely
    // declaring the original still does not create a typed view.
    const auto bgrBytes = bytes(true);
    const auto bgrLayout = layout(bgrCode);
    QVERIFY(graphicsSourceCanAliasImage(bgrLayout, 0U, bgrBytes.size()));
    GraphicsFrameBuilder sourceOnly;
    sourceOnly.addSourceComponent("original", bgrLayout, {{bgrBytes.data(), bgrBytes.size()}});
    const auto bgr = sourceOnly.publish();
    QVERIFY(bgr && !bgr.value().hasImage());
    QVERIFY(bgr.value().firstSourceComponent()->payload.layout.format == bgrLayout.format);
    QVERIFY(std::equal(bgrBytes.begin(), bgrBytes.end(), bgr.value().firstSourceComponent()->payload.partBytes[0].begin()));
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
    const auto expected = words(spec);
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
        const auto& image = *frame.firstImage();
        QVERIFY(raw.payload.layout.format == source.payload.layout.format);
        QCOMPARE(raw.payload.layout.parts[0].byteOrder, source.payload.layout.parts[0].byteOrder);
        QCOMPARE(raw.payload.layout.parts[0].source.partId.value(), std::uint64_t(2));
        QCOMPARE(raw.payload.partBytes[0].size(), spec.bytes.size());
        QVERIFY(std::equal(spec.bytes.begin(),spec.bytes.end(),raw.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture, source.descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor.capture.attributes, raw.descriptor.capture.attributes));
        QCOMPARE(image.descriptor.capture.content, GraphicsContentKind::Confidence);
        QVERIFY(image.descriptor.displayName.find("Confidence") != std::string::npos);
        QCOMPARE(image.descriptor.derivedFromSources.size(), std::size_t(1));
        QCOMPARE(image.descriptor.derivedFromSources.front().sourceComponentId, raw.descriptor.id);
        QVERIFY(!image.descriptor.derivedFromSources.front().partIndex && image.descriptor.sampleAliases.empty());
        QCOMPARE(image.payload.pixelFormat, GraphicsImagePixelFormat::Mono16);
        QCOMPARE(image.payload.declaredMonoSourceBits, std::uint8_t(spec.bits));
        QCOMPARE(image.payload.pixels.size(), expected.size());
        QVERIFY(std::equal(expected.begin(), expected.end(), image.payload.pixels.begin()));
        const auto coverage = frame.imageRasterCoverage(image.descriptor.id);
        QCOMPARE(coverage.has_value(), spec.reportMode != 0);
        QCOMPARE(raw.descriptor.rasterCoverage.has_value(),spec.reportMode != 0);
        if (coverage)
        {
            QVERIFY(!coverage->report->sourcePartIndex);
            QCOMPARE(coverage->resourceId,std::string_view(image.descriptor.id));
            QVERIFY(raw.descriptor.rasterCoverage->sourcePartIndex == source.descriptor.rasterCoverage->sourcePartIndex);
        }
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto value=spec.samples[y*width+x];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image.payload,x,y,GraphicsCpu::AnalysisPixelChannel::Raw)==value);
                if (coverage) QCOMPARE(graphicsRasterCoverageAt(coverage->report->coverage,x,y),expectedCoverage(spec,x,y));
            }
    };
    check(projected);
    checkRelocatedSourceFrame(projected, context, 2U, check);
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
    // PFNC's exact Confidence component designation is not a Range or
    // Disparity measurement. Check the actual typed-selection predicate on
    // the ordinary content categories, independently of any raw source.
    using Kind=GraphicsContentKind;
    QVERIFY(GraphicsCpu::hasConfidence32fContent(Kind::Unspecified));
    QVERIFY(GraphicsCpu::hasConfidence32fContent(Kind::Confidence));
    QVERIFY(!GraphicsCpu::hasConfidence32fContent(Kind::Range));
    QVERIFY(!GraphicsCpu::hasConfidence32fContent(Kind::Disparity));
    QVERIFY(!GraphicsCpu::hasConfidence32fContent(Kind::Intensity));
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
    // Exact PFNC Confidence32f native binary32 words. Two adjacent finite
    // measured values share compact text; measured zero is not missing.
    constexpr Wide::Case fixture{0x012000C8U,GraphicsImagePixelFormat::Mono32Float,true,
        {0x00000000U,0x3F000000U,0x3F000001U,0x3F800000U,0x00000000U,0x00000000U},
        {0.0,0.5,0.5+1.0/16777216.0,1.0,0.0,0.0}};
    auto raw=Wide::bytes(fixture);
    auto declared=Wide::layout(fixture.code);
    if(alternateOrder)
    {
        // PFNC does not prescribe multi-byte word order. This complete
        // original actually encodes the same IEEE values in the explicitly
        // reported opposite word order; row padding is unchanged.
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
    QVERIFY(!graphicsSourceCanAliasImage(declared,0U,raw.size()));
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
    if(alternateOrder)
    {
        // This valid original is outside the explicit native-order view
        // contract. Preserve it with its actual report; do not byte-swap
        // implicitly or present it as a native diagnostic.
        QVERIFY(!GraphicsCpu::canDeriveConfidence32fView(originalResource.payload));
        QVERIFY(!frame.hasImage() && frame.ranges().empty());
        QCOMPARE(frame.sourceComponents().size(),std::size_t(1));
        const auto& kept=*frame.firstSourceComponent();
        QVERIFY(kept.payload.layout.format==declared.format);
        QCOMPARE(kept.payload.layout.parts[0].byteOrder,declared.parts[0].byteOrder);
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
    // Independent ordinary native Float32 typed control, using the original
    // measured values without interpreting them as a normalized confidence.
    const float referenceValues[]{0.0F,0.5F,0x1.000002p-1F,1.0F,0.0F,0.0F};
    const GraphicsImageSource referenceSource{referenceValues,width,height,GraphicsImagePixelFormat::Mono32Float,
        width*4,sizeof(referenceValues)};
    const auto reference=GraphicsFrame::fromImage(referenceSource);
    QVERIFY(reference);
    QImage referenceBuffer;
    const auto referenceRaster=NativeImageConversion::convertGraphicsImageToQImage(
        reference.value().firstImage()->payload,referenceBuffer,{},1);
    const std::array<QString,6> fullValues{QStringLiteral("0"),QStringLiteral("0.5"),QStringLiteral("0.50000006"),
        QStringLiteral("1"),QStringLiteral("0"),QStringLiteral("0")};
    const std::array<QString,6> compactValues{QStringLiteral("0"),QStringLiteral("0.5"),QStringLiteral("0.5"),
        QStringLiteral("1"),QStringLiteral("0"),QStringLiteral("0")};
    const auto check=[&](const GraphicsFrame& value) {
        QCOMPARE(value.images().size(),std::size_t(1));
        QCOMPARE(value.sourceComponents().size(),std::size_t(1));
        QVERIFY(value.ranges().empty() && value.pointClouds().empty() && value.surfaces().empty());
        const auto& original=*value.firstSourceComponent();
        const auto& output=*value.firstImage();
        const auto& image=output.payload;
        QVERIFY(original.payload.layout.format==declared.format);
        QCOMPARE(original.payload.layout.parts[0].byteOrder,declared.parts[0].byteOrder);
        QCOMPARE(original.payload.layout.parts[0].source.partId.value(),std::uint64_t(14));
        QCOMPARE(original.payload.layout.parts[0].raster->rowStrideBits.value(),std::uint64_t(stride*8));
        QCOMPARE(original.payload.partBytes[0].size(),raw.size());
        QVERIFY(std::equal(raw.begin(),raw.end(),original.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(original.descriptor.capture,originalResource.descriptor.capture));
        QCOMPARE(original.descriptor.capture.content,explicitRole?Kind::Confidence:Kind::Unspecified);
        QCOMPARE(output.descriptor.capture.content,Kind::Confidence);
        QVERIFY(GraphicsCaptureFixture::same(output.descriptor.capture.attributes,original.descriptor.capture.attributes));
        QCOMPARE(output.descriptor.groupId,original.descriptor.groupId);
        QCOMPARE(value.metadata().frameIndex.value(),std::uint64_t(134));
        QVERIFY(output.descriptor.sampleAliases.empty());
        QCOMPARE(output.descriptor.derivedFromSources.size(),std::size_t(1));
        QCOMPARE(output.descriptor.derivedFromSources.front().sourceComponentId,original.descriptor.id);
        QVERIFY(!output.descriptor.derivedFromSources.front().partIndex);
        QCOMPARE(image.pixelFormat,GraphicsImagePixelFormat::Mono32Float);
        QCOMPARE(image.packing,GraphicsImagePacking::Packed);
        QCOMPARE(image.width,width); QCOMPARE(image.height,height); QCOMPARE(image.stride,width*4);
        QCOMPARE(image.pixels.size(),sizeof(referenceValues));
        QVERIFY(image.data()!=original.payload.partBytes[0].data());
        QVERIFY(std::memcmp(image.data(),fixture.words.data(),sizeof(referenceValues))==0);
        QCOMPARE(original.descriptor.rasterCoverage.has_value(),reportMode!=0);
        const auto coverage=value.imageRasterCoverage(output.descriptor.id);
        QCOMPARE(coverage.has_value(),reportMode!=0);
        if(coverage)
        {
            QVERIFY(!coverage->report->sourcePartIndex);
            QCOMPARE(coverage->resourceId,std::string_view(output.descriptor.id));
            QVERIFY(original.descriptor.rasterCoverage->sourcePartIndex==originalResource.descriptor.rasterCoverage->sourcePartIndex);
        }
        const auto plan=ImageDisplayPlan::resolve(image,{});
        QImage buffer;
        const auto raster=NativeImageConversion::convertGraphicsImageToQImage(image,buffer,{},1);
        QCOMPARE(raster,referenceRaster);
        for(int y=0;y<height;++y)
            for(int x=0;x<width;++x)
            {
                const int i=y*width+x;
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image,x,y,C::Raw)==fixture.values[i]);
                const auto hidden=reportMode && y==1 && x>0;
                const auto full=hidden?QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y)
                    .arg(x==1?QStringLiteral("Unavailable"):QStringLiteral("Unknown coverage"))
                    :QStringLiteral("X%1 Y%2 | Confidence %3").arg(x).arg(y).arg(fullValues[i]);
                const auto compact=hidden?(x==1?QStringLiteral("Unavailable"):QStringLiteral("Unknown")):compactValues[i];
                QCOMPARE(ImageHoverSampler::nativeHoverText(image,plan,QPoint(x,y),{},coverage,output.descriptor.capture.content),full);
                QCOMPARE(ImageHoverSampler::nativePixelValueText(image,plan,QPoint(x,y),coverage),compact);
            }
    };
    check(frame);
    if(QTest::currentTestFailed()) return;
    QVERIFY(GraphicsCpu::canDeriveConfidence32fView(originalResource.payload));
    const auto direct=GraphicsCpu::deriveConfidence32fView(context,published.value(),originalResource.descriptor.id,"confidence32f-direct");
    QVERIFY(direct && !published.value().hasImage());
    QCOMPARE(direct.value().firstSourceComponent()->payload.partBytes[0].data(),originalResource.payload.partBytes[0].data());
    check(direct.value());
    checkRelocatedSourceFrame(frame,context,2U,check);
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
    QVERIFY(!graphicsSourceCanAliasImage(source.payload.layout, 0U, continuousBytes.size()));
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
        const auto& image = *frame.firstImage();
        QVERIFY(raw.payload.layout.format == source.payload.layout.format);
        QCOMPARE(raw.payload.layout.parts[0].raster->boundary, GraphicsSampleRowBoundary::ImageContinuous);
        QCOMPARE(raw.payload.layout.parts[0].source.partId.value(), std::uint64_t(3));
        QCOMPARE(raw.payload.partBytes[0].size(), continuousBytes.size());
        QVERIFY(std::equal(continuousBytes.begin(), continuousBytes.end(), raw.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture, source.descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor.capture, raw.descriptor.capture));
        QCOMPARE(image.descriptor.derivedFromSources.size(), std::size_t(1));
        QCOMPARE(image.descriptor.derivedFromSources.front().sourceComponentId, raw.descriptor.id);
        QVERIFY(!image.descriptor.derivedFromSources.front().partIndex && image.descriptor.sampleAliases.empty());
        QCOMPARE(image.payload.pixelFormat, GraphicsImagePixelFormat::Binary);
        QCOMPARE(image.payload.packing, GraphicsImagePacking::Packed);
        QCOMPARE(image.payload.width, width);
        QCOMPARE(image.payload.height, height);
        QCOMPARE(image.payload.stride, 2);
        QCOMPARE(image.payload.pixels.size(), binaryRows.size());
        QVERIFY(image.payload.data() != raw.payload.partBytes[0].data());
        QVERIFY(std::equal(binaryRows.begin(), binaryRows.end(), image.payload.pixels.begin()));
        const auto coverage = frame.imageRasterCoverage(image.descriptor.id);
        QCOMPARE(coverage.has_value(), reportMode != 0);
        if (coverage) QVERIFY(!coverage->report->sourcePartIndex);
        QImage scratch;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(image.payload, scratch, {}, 1);
        QCOMPARE(raster.size(), QSize(width, height));
        const auto plan = ImageDisplayPlan::resolve(image.payload, {});
        using State = GraphicsRasterSampleCoverage;
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto value = codes[y][x];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image.payload, x, y, GraphicsCpu::AnalysisPixelChannel::Raw) == value);
                QCOMPARE(raster.pixelColor(x, y), QColor(value * 255, value * 255, value * 255));
                QCOMPARE(ImageHoverSampler::nativeHoverText(image.payload, plan, QPoint(x, y)),
                    QStringLiteral("X%1 Y%2 | Mono %3").arg(x).arg(y).arg(value));
                if (coverage) QCOMPARE(graphicsRasterCoverageAt(coverage->report->coverage, x, y),
                    x < 11 ? State::Measured : y == 0 ? State::Unavailable : State::Unknown);
            }
    };
    check(projected);
    const auto direct = GraphicsCpu::deriveContinuousBinaryView(context, original.value(), source.descriptor.id, "binary-view");
    QVERIFY(direct);
    QCOMPARE(direct.value().firstSourceComponent()->payload.partBytes[0].data(), source.payload.partBytes[0].data());
    check(direct.value());
    checkRelocatedSourceFrame(projected, context, 2U, check);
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
    QVERIFY(!graphicsSourceCanAliasImage(source.payload.layout, 0U, expected.size()));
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
        const auto& image = *frame.firstImage();
        QVERIFY(raw.payload.layout.format);
        QCOMPARE(raw.payload.layout.format->code, std::uint64_t(code));
        QVERIFY(raw.payload.layout.format == source.payload.layout.format);
        QCOMPARE(raw.payload.layout.parts[0].raster->boundary, source.payload.layout.parts[0].raster->boundary);
        QCOMPARE(raw.payload.layout.parts[0].source.partId.value(), std::uint64_t(7));
        QCOMPARE(raw.payload.partBytes[0].size(), expected.size());
        QVERIFY(std::equal(expected.begin(), expected.end(), raw.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture, source.descriptor.capture));
        QCOMPARE(raw.descriptor.capture.content, GraphicsContentKind::Unspecified);
        auto capture = raw.descriptor.capture;
        capture.content = GraphicsContentKind::Confidence;
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor.capture, capture));
        QVERIFY(image.descriptor.displayName.find("Confidence") != std::string::npos);
        QCOMPARE(image.descriptor.derivedFromSources.size(), std::size_t(1));
        QCOMPARE(image.descriptor.derivedFromSources.front().sourceComponentId, raw.descriptor.id);
        QVERIFY(!image.descriptor.derivedFromSources.front().partIndex && image.descriptor.sampleAliases.empty());
        QCOMPARE(image.payload.pixelFormat, GraphicsImagePixelFormat::Binary);
        QCOMPARE(image.payload.stride, 2);
        QCOMPARE(image.payload.pixels.size(), Binary::binaryRows.size());
        QVERIFY(image.payload.data() != raw.payload.partBytes[0].data());
        QVERIFY(std::equal(Binary::binaryRows.begin(), Binary::binaryRows.end(), image.payload.pixels.begin()));
        const auto report = frame.imageRasterCoverage(image.descriptor.id);
        QCOMPARE(report.has_value(), spec.reportMode != 0);
        if (report) QVERIFY(!report->report->sourcePartIndex);
        QImage scratch;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(image.payload, scratch, {}, 1);
        QCOMPARE(raster.size(), QSize(width, height));
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto value = Binary::codes[y][x];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image.payload, x, y, GraphicsCpu::AnalysisPixelChannel::Raw) == value);
                QCOMPARE(raster.pixelColor(x, y), QColor(value * 255, value * 255, value * 255));
                if (report) QCOMPARE(graphicsRasterCoverageAt(report->report->coverage, x, y), coverageAt(spec, x, y));
            }
    };
    check(projected);
    const auto direct = GraphicsCpu::deriveConfidence1pView(context, original.value(), source.descriptor.id, "confidence-view");
    QVERIFY(direct);
    QCOMPARE(direct.value().firstSourceComponent()->payload.partBytes[0].data(), source.payload.partBytes[0].data());
    check(direct.value());
    checkRelocatedSourceFrame(projected, context, 2U, check);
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
    QVERIFY(!graphicsSourceCanAliasImage(source.payload.layout, 0U, expected.size()));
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
        const auto& image = *frame.firstImage();
        QVERIFY(raw.payload.layout.format);
        QCOMPARE(raw.payload.layout.format->code, std::uint64_t(code));
        QVERIFY(raw.payload.layout.format == source.payload.layout.format);
        QCOMPARE(raw.payload.layout.parts[0].raster->boundary, source.payload.layout.parts[0].raster->boundary);
        QCOMPARE(raw.payload.layout.parts[0].source.partId.value(), std::uint64_t(11));
        QCOMPARE(raw.payload.partBytes[0].size(), expected.size());
        QVERIFY(std::equal(expected.begin(), expected.end(), raw.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture, source.descriptor.capture));
        QCOMPARE(raw.descriptor.capture.content, GraphicsContentKind::Unspecified);
        auto capture = raw.descriptor.capture;
        capture.content = GraphicsContentKind::Confidence;
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor.capture, capture));
        QVERIFY(image.descriptor.displayName.find("Confidence") != std::string::npos);
        QCOMPARE(image.descriptor.derivedFromSources.size(), std::size_t(1));
        QCOMPARE(image.descriptor.derivedFromSources.front().sourceComponentId, raw.descriptor.id);
        QVERIFY(!image.descriptor.derivedFromSources.front().partIndex && image.descriptor.sampleAliases.empty());
        QCOMPARE(image.payload.pixelFormat, GraphicsImagePixelFormat::Binary);
        QCOMPARE(image.payload.stride, 2);
        QCOMPARE(image.payload.pixels.size(), Binary::binaryRows.size());
        QVERIFY(image.payload.data() != raw.payload.partBytes[0].data());
        QVERIFY(std::equal(Binary::binaryRows.begin(), Binary::binaryRows.end(), image.payload.pixels.begin()));
        const auto report = frame.imageRasterCoverage(image.descriptor.id);
        QCOMPARE(report.has_value(), spec.reportMode != 0);
        if (report) QVERIFY(!report->report->sourcePartIndex);
        QImage scratch;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(image.payload, scratch, {}, 1);
        QCOMPARE(raster.size(), QSize(width, height));
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto value = Binary::codes[y][x];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image.payload, x, y, GraphicsCpu::AnalysisPixelChannel::Raw) == value);
                QCOMPARE(raster.pixelColor(x, y), QColor(value * 255, value * 255, value * 255));
                if (report) QCOMPARE(graphicsRasterCoverageAt(report->report->coverage, x, y), coverageAt(spec, x, y));
            }
    };
    check(projected);
    const auto direct = GraphicsCpu::deriveConfidence1View(context, original.value(), source.descriptor.id, "confidence-view");
    QVERIFY(direct);
    QCOMPARE(direct.value().firstSourceComponent()->payload.partBytes[0].data(), source.payload.partBytes[0].data());
    check(direct.value());
    checkRelocatedSourceFrame(projected, context, 2U, check);
    const auto typedPath = dir.filePath(QStringLiteral("confidence-view.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(projected, typedPath).success);
    const auto reopened = service->load(typedPath, context);
    QVERIFY(reopened.succeeded() && reopened.sources.size() == 1U);
    check(*reopened.sources.front().root);
    QCOMPARE(reopened.sources.front().root->firstImage()->descriptor.id, projected.firstImage()->descriptor.id);
}

void GraphicsSceneFileLoaderTests::confidence1ScalarCodeClassification()
{
    // Pure scalar classification, independent of any frame or source buffer.
    const auto zero = GraphicsCpu::confidence1MeasuredBit(0U);
    const auto one = GraphicsCpu::confidence1MeasuredBit(1U);
    QVERIFY(zero && *zero == 0U);
    QVERIFY(one && *one == 1U);
    QVERIFY(!GraphicsCpu::confidence1MeasuredBit(2U));
    QVERIFY(!GraphicsCpu::confidence1MeasuredBit(7U));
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
    // PFNC 2.5 §3.1.4, §8.2.1. Independent complete generic full-scale
    // four-column groups, two per line. The two named orders differ in
    // serialization, not in their shared chroma sample association.
    const std::array<std::uint8_t, stride * height> raw = cbFirst
        ? std::array<std::uint8_t, stride * height>{
            128,0,64,128,128,255,96,100,120,160,140,160,0xA1,0xA2,
            128,16,235,128,75,180,160,75,100,96,125,150,0xB1,0xB2}
        : std::array<std::uint8_t, stride * height>{
            0,64,128,128,255,128,100,120,96,140,160,160,0xA1,0xA2,
            16,235,128,75,180,128,75,100,160,125,150,96,0xB1,0xB2};
    // Presentation-only 422 pairs repeat the original group chroma while
    // every independently measured luma code remains exactly the same.
    constexpr std::array<std::uint8_t, width * height * 2> expanded{
        0,128,64,128,128,128,255,128,100,96,120,160,140,96,160,160,
        16,128,235,128,75,128,180,128,75,160,100,96,125,160,150,96};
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
        const auto& image = *value.firstImage();
        QVERIFY(source.payload.layout.format == layout.format);
        QCOMPARE(source.payload.layout.parts[0].raster->rowStrideBits.value(),std::uint64_t(stride*8));
        QCOMPARE(source.payload.layout.parts[0].source.partId.value(),std::uint64_t(7));
        QCOMPARE(source.payload.partBytes[0].size(),raw.size());
        QVERIFY(std::equal(raw.begin(),raw.end(),source.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(source.descriptor.capture,originalResource.descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor.capture,source.descriptor.capture));
        QCOMPARE(value.metadata().frameIndex.value(),std::uint64_t(86));
        QVERIFY(image.descriptor.sampleAliases.empty());
        QCOMPARE(image.descriptor.derivedFromSources.size(),std::size_t(1));
        QCOMPARE(image.descriptor.derivedFromSources.front().sourceComponentId,source.descriptor.id);
        QVERIFY(!image.descriptor.derivedFromSources.front().partIndex);
        QCOMPARE(image.payload.pixelFormat,GraphicsImagePixelFormat::YCbCr422_8);
        QCOMPARE(image.payload.packing,GraphicsImagePacking::Packed);
        QCOMPARE(image.payload.width,width);
        QCOMPARE(image.payload.height,height);
        QCOMPARE(image.payload.stride,width*2);
        QCOMPARE(image.payload.pixels.size(),expanded.size());
        QVERIFY(image.payload.data()!=source.payload.partBytes[0].data());
        QVERIFY(std::equal(expanded.begin(),expanded.end(),image.payload.pixels.begin()));
        QCOMPARE(source.descriptor.rasterCoverage.has_value(),reportMode!=0);
        const auto coverage = value.imageRasterCoverage(image.descriptor.id);
        QCOMPARE(coverage.has_value(),reportMode!=0);
        if (coverage)
        {
            QVERIFY(!coverage->report->sourcePartIndex);
            QCOMPARE(coverage->resourceId,std::string_view(image.descriptor.id));
            QVERIFY(source.descriptor.rasterCoverage->sourcePartIndex ==
                originalResource.descriptor.rasterCoverage->sourcePartIndex);
            for (int y=0;y<height;++y)
                for (int x=0;x<width;++x)
                {
                    const auto state=x<6 ? State::Measured : y==0 ? State::Unavailable : State::Unknown;
                    QCOMPARE(graphicsRasterCoverageAt(source.descriptor.rasterCoverage->coverage,x,y),state);
                    QCOMPARE(graphicsRasterCoverageAt(coverage->report->coverage,x,y),state);
                }
        }
        const auto plan = ImageDisplayPlan::resolve(image.payload,{});
        QImage scratch;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(image.payload,scratch,QSize{},1);
        QCOMPARE(raster.size(),QSize(width,height));
        for (int y=0;y<height;++y)
            for (int x=0;x<width;++x)
            {
                const int i = y*width+x, group = 2*y+x/4;
                const auto& color = rgb[i];
                const QPoint pixel(x,y);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image.payload,x,y,C::Luma)==luma[i]);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image.payload,x,y,C::ChromaBlue)==blue[group]);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image.payload,x,y,C::ChromaRed)==red[group]);
                QCOMPARE(raster.pixelColor(x,y),QColor(color[0],color[1],color[2]));
                const auto unavailable = reportMode && x>=6;
                const auto full = unavailable
                    ? QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y).arg(y==0 ? QStringLiteral("Unavailable")
                        : QStringLiteral("Unknown coverage"))
                    : QStringLiteral("X%1 Y%2 | YCbCr %3 %4 %5 | RGB %6 %7 %8").arg(x).arg(y)
                        .arg(luma[i]).arg(blue[group]).arg(red[group]).arg(color[0]).arg(color[1]).arg(color[2]);
                const auto compact = unavailable ? (y==0 ? QStringLiteral("Unavailable") : QStringLiteral("Unknown"))
                    : QStringLiteral("Y %1\nCb %2\nCr %3").arg(luma[i]).arg(blue[group]).arg(red[group]);
                QCOMPARE(ImageHoverSampler::nativeHoverText(image.payload,plan,pixel,{},coverage,image.descriptor.capture.content),full);
                QCOMPARE(ImageHoverSampler::nativePixelValueText(image.payload,plan,pixel,coverage),compact);
            }
    };
    check(frame);
    // The direct CPU projection also shares the original immutable span;
    // the separate output does not change the original publication.
    QVERIFY(GraphicsCpu::canDeriveYcbcr411View(originalResource.payload));
    const auto direct = GraphicsCpu::deriveYcbcr411View(
        context,published.value(),originalResource.descriptor.id,"direct-411");
    QVERIFY(direct);
    QCOMPARE(direct.value().firstSourceComponent()->payload.partBytes[0].data(),
             originalResource.payload.partBytes[0].data());
    QVERIFY(!published.value().hasImage());
    check(direct.value());
    checkRelocatedSourceFrame(frame,context,2U,check);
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
        QCOMPARE(frame.firstImage()->payload.pixelFormat,GraphicsImagePixelFormat::RGB24);
        QCOMPARE(frame.sourceComponents().size(),std::size_t(1));
        const auto& original=*frame.firstSourceComponent();
        QVERIFY(original.payload.layout.format==layout.format);
        QCOMPARE(original.payload.partBytes[0].size(),bytes.size());
        QVERIFY(std::equal(bytes.begin(),bytes.end(),original.payload.partBytes[0].begin()));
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
    // Basler blaze's documented Intensity output is little-endian Mono16;
    // stereo ace also documents an explicit Mono8 Intensity component.
    // These complete authored rows independently retain measured zero,
    // original whole-word codes and non-sample row padding.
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
    const auto& image = *frame.firstImage();
    QVERIFY(raw.payload.layout.format == layout.format);
    QCOMPARE(raw.payload.partBytes[0].size(),bytes.size());
    QVERIFY(std::equal(bytes.begin(),bytes.end(),raw.payload.partBytes[0].begin()));
    QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture,image.descriptor.capture));
    QCOMPARE(image.descriptor.capture.content,reportedIntensity ? Kind::Intensity : Kind::Unspecified);
    QCOMPARE(image.descriptor.sampleAliases.size(),std::size_t(1));
    QCOMPARE(image.descriptor.sampleAliases.front().sourceComponentId,raw.descriptor.id);
    QVERIFY(image.descriptor.derivedFromSources.empty());
    QCOMPARE(image.payload.data(),raw.payload.partBytes[0].data());
    QCOMPARE(image.payload.stride,stride);
    QCOMPARE(image.payload.pixelFormat,wide ? GraphicsImagePixelFormat::Mono16 : GraphicsImagePixelFormat::Mono8);
    const auto coverage = frame.imageRasterCoverage(image.descriptor.id);
    QCOMPARE(coverage.has_value(),reportedCoverage);
    const auto plan = ImageDisplayPlan::resolve(image.payload,{});
    const auto role = reportedIntensity ? QStringLiteral("Intensity") : QStringLiteral("Mono");
    for (int y=0;y<2;++y)
        for (int x=0;x<3;++x)
        {
            const auto code = codes[y*3+x];
            const auto pixel = QPoint(x,y);
            QCOMPARE(GraphicsCpu::sampleAnalysisPixel(image.payload,x,y,GraphicsCpu::AnalysisPixelChannel::Raw),
                     static_cast<double>(code));
            const auto absent = reportedCoverage && x==2;
            QString full = absent ? (y==0 ? QStringLiteral("Unavailable") : QStringLiteral("Unknown coverage"))
                                  : QStringLiteral("%1 %2").arg(role).arg(code);
            if (wide && !absent)
                full += QStringLiteral(" (%1)").arg(QString::number(code,16).rightJustified(4,QLatin1Char('0')).toUpper());
            QCOMPARE(ImageHoverSampler::nativeHoverText(image.payload,plan,pixel,{},coverage,image.descriptor.capture.content),
                     QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y).arg(full));
            QCOMPARE(ImageHoverSampler::nativePixelValueText(image.payload,plan,pixel,coverage),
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

    // Authored producer contract: a disparity-error component reports the
    // documented vendor Error8 identity and supplies a separate native code
    // image. Never reinterpret Error8 as a reported PFNC Mono8 source.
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
    // Role alone does not establish a vendor decoder or manufacture a typed view.
    QVERIFY(!opaque.sources.front().root->hasImage());
    QCOMPARE(opaque.sources.front().root->sourceComponents().size(),std::size_t(1));
    const auto& opaqueSource = *opaque.sources.front().root->firstSourceComponent();
    QCOMPARE(opaqueSource.descriptor.capture.content,Kind::DisparityError);
    QVERIFY(opaqueSource.payload.layout.format == identity);
    QCOMPARE(opaqueSource.payload.partBytes[0].size(),bytes.size());
    QVERIFY(std::equal(bytes.begin(),bytes.end(),opaqueSource.payload.partBytes[0].begin()));

    GraphicsFrameAssembler assembler(context);
    assembler.revise(rawOnly.value());
    GraphicsImage image;
    image.width = 3;
    image.height = 2;
    image.stride = 3;
    image.pixelFormat = GraphicsImagePixelFormat::Mono8;
    const auto copied = assembler.copy<std::uint8_t>(codes.data(),codes.size());
    QVERIFY(copied);
    image.pixels = copied.value();
    assembler.addImage("error-codes",std::move(image),"Disparity error codes");
    auto& descriptor = assembler.content().images.back().descriptor;
    descriptor.capture = rawOnly.value().firstSourceComponent()->descriptor.capture;
    descriptor.derivedFromSources.push_back({"original-error",0U});
    if (reportedCoverage)
        descriptor.rasterCoverage = GraphicsRasterCoverageReport{std::nullopt,report};
    const auto published = std::move(assembler).publish();
    QVERIFY(published);

    const auto check = [&](const GraphicsFrame& frame) {
        QCOMPARE(frame.sourceComponents().size(),std::size_t(1));
        QCOMPARE(frame.images().size(),std::size_t(1));
        QVERIFY(frame.ranges().empty() && frame.pointClouds().empty());
        const auto& raw = *frame.firstSourceComponent();
        const auto& typed = *frame.firstImage();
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
        QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture,typed.descriptor.capture));
        QVERIFY(!typed.descriptor.capture.camera.calibration);
        QCOMPARE(typed.descriptor.derivedFromSources.size(),std::size_t(1));
        QCOMPARE(typed.descriptor.derivedFromSources.front().sourceComponentId,raw.descriptor.id);
        QCOMPARE(typed.descriptor.derivedFromSources.front().partIndex.value(),std::uint32_t(0));
        QVERIFY(typed.descriptor.sampleAliases.empty());
        QCOMPARE(typed.payload.pixelFormat,GraphicsImagePixelFormat::Mono8);
        QCOMPARE(typed.payload.stride,3);
        QCOMPARE(typed.payload.pixels.size(),codes.size());
        QVERIFY(std::equal(codes.begin(),codes.end(),typed.payload.pixels.begin()));
        QCOMPARE(raw.descriptor.rasterCoverage.has_value(),reportedCoverage);
        const auto coverage = frame.imageRasterCoverage(typed.descriptor.id);
        QCOMPARE(coverage.has_value(),reportedCoverage);
        if (reportedCoverage)
        {
            QCOMPARE(raw.descriptor.rasterCoverage->sourcePartIndex.value(),std::uint32_t(0));
            QCOMPARE(coverage->resourceId,typed.descriptor.id);
            QVERIFY(!coverage->report->sourcePartIndex);
        }
        const auto plan = ImageDisplayPlan::resolve(typed.payload,{});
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
                QCOMPARE(GraphicsCpu::sampleAnalysisPixel(typed.payload,x,y,GraphicsCpu::AnalysisPixelChannel::Raw),
                         static_cast<double>(code));
                const auto label = unreported ? (y==0 ? QStringLiteral("Unavailable") : QStringLiteral("Unknown coverage"))
                    : QStringLiteral("Disparity error code %1").arg(code);
                QCOMPARE(ImageHoverSampler::nativeHoverText(typed.payload,plan,pixel,{},coverage,typed.descriptor.capture.content),
                         QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y).arg(label));
                QCOMPARE(ImageHoverSampler::nativePixelValueText(typed.payload,plan,pixel,coverage),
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
    // Independent standard code and literal complete LSB rows, not
    // calibrated coordinates; C8 is byte-aligned, C10p/C12p packed.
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
    QVERIFY(!graphicsSourceCanAliasImage(declared,0U,raw.size()));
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
    QVERIFY(frame.ranges().empty() && frame.pointClouds().empty() && frame.surfaces().empty());
    if(kind==Kind::Unspecified)
    {
        // The ordinary raw-only original has no independently reported
        // Range/Disparity meaning; do not infer one from coordinate C.
        QVERIFY(!frame.hasImage());
        QCOMPARE(frame.firstSourceComponent()->descriptor.capture.content,Kind::Unspecified);
        QVERIFY(frame.firstSourceComponent()->payload.layout.format==declared.format);
        QCOMPARE(frame.firstSourceComponent()->payload.partBytes[0].size(),raw.size());
        QVERIFY(std::equal(raw.begin(),raw.end(),frame.firstSourceComponent()->payload.partBytes[0].begin()));
        return;
    }
    QCOMPARE(frame.images().size(),std::size_t(1));
    const auto check=[&](const GraphicsFrame& value) {
        QCOMPARE(value.images().size(),std::size_t(1));
        QCOMPARE(value.sourceComponents().size(),std::size_t(1));
        QVERIFY(value.ranges().empty() && value.pointClouds().empty() && value.surfaces().empty());
        const auto& source=*value.firstSourceComponent();
        const auto& output=*value.firstImage();
        const auto& image=output.payload;
        QVERIFY(source.payload.layout.format==declared.format);
        QCOMPARE(source.payload.layout.parts[0].bitOrder,part.bitOrder);
        QCOMPARE(source.payload.layout.parts[0].byteOrder,part.byteOrder);
        QCOMPARE(source.payload.layout.parts[0].source.partId.value(),std::uint64_t(15));
        QCOMPARE(source.payload.layout.parts[0].raster->rowStrideBits.value(),std::uint64_t(stride)*8U);
        QCOMPARE(source.payload.partBytes[0].size(),raw.size());
        QVERIFY(std::equal(raw.begin(),raw.end(),source.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(source.descriptor.capture,originalResource.descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(output.descriptor.capture,source.descriptor.capture));
        QCOMPARE(output.descriptor.capture.content,kind);
        const auto label=kind==Kind::Range?QStringLiteral("Range code"):QStringLiteral("Disparity code");
        QVERIFY(QString::fromStdString(output.descriptor.displayName).contains(label));
        QCOMPARE(output.descriptor.groupId,source.descriptor.groupId);
        QCOMPARE(value.metadata().frameIndex.value(),std::uint64_t(138));
        QVERIFY(output.descriptor.sampleAliases.empty());
        QCOMPARE(output.descriptor.derivedFromSources.size(),std::size_t(1));
        QCOMPARE(output.descriptor.derivedFromSources.front().sourceComponentId,source.descriptor.id);
        QVERIFY(!output.descriptor.derivedFromSources.front().partIndex);
        QCOMPARE(image.pixelFormat,GraphicsImagePixelFormat::Mono16);
        QCOMPARE(image.declaredMonoSourceBits,std::uint8_t(spec.bits));
        QCOMPARE(image.width,width); QCOMPARE(image.height,height); QCOMPARE(image.stride,width*2);
        QCOMPARE(image.pixels.size(),std::size_t(width*height*2));
        QVERIFY(image.data()!=source.payload.partBytes[0].data());
        QCOMPARE(source.descriptor.rasterCoverage.has_value(),report);
        const auto coverage=value.imageRasterCoverage(output.descriptor.id);
        QCOMPARE(coverage.has_value(),report);
        if(coverage)
        {
            QVERIFY(!coverage->report->sourcePartIndex);
            QCOMPARE(coverage->resourceId,std::string_view(output.descriptor.id));
        }
        const auto plan=ImageDisplayPlan::resolve(image,{});
        QImage scratch;
        ImageDisplayTransform transform;
        transform.setNativeSourceImage(image,plan,scratch,{},1);
        const auto raster=transform.displayImage();
        QCOMPARE(raster.size(),QSize(width,height));
        for(int y=0;y<height;++y)
            for(int x=0;x<width;++x)
            {
                const auto code=spec.codes[y*width+x];
                QCOMPARE(qFromLittleEndian<quint16>(image.data()+y*image.stride+2*x),code);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image,x,y,C::Raw)==code);
                const int shade=code>>(spec.bits-8);
                QCOMPARE(raster.pixelColor(x,y),QColor(shade,shade,shade));
                const bool hidden=report && x==3;
                const auto full=hidden?QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y)
                    .arg(y==0?QStringLiteral("Unavailable"):QStringLiteral("Unknown coverage"))
                    :QStringLiteral("X%1 Y%2 | %3 %4 (%5)").arg(x).arg(y).arg(label).arg(code)
                    .arg(QString::number(code,16).rightJustified(4,QLatin1Char('0')).toUpper());
                const auto compact=hidden?(y==0?QStringLiteral("Unavailable"):QStringLiteral("Unknown")):QString::number(code);
                QCOMPARE(ImageHoverSampler::nativeHoverText(image,plan,QPoint(x,y),{},coverage,output.descriptor.capture.content),full);
                QCOMPARE(ImageHoverSampler::nativePixelValueText(image,plan,QPoint(x,y),coverage),compact);
            }
    };
    check(frame);
    if(QTest::currentTestFailed()) return;
    QVERIFY(GraphicsCpu::canDeriveShortCoordinateCodeView(originalResource.payload));
    const auto direct=GraphicsCpu::deriveShortCoordinateCodeView(context,published.value(),originalResource.descriptor.id,"c-code-direct");
    QVERIFY(direct && !published.value().hasImage());
    QCOMPARE(direct.value().firstSourceComponent()->payload.partBytes[0].data(),originalResource.payload.partBytes[0].data());
    check(direct.value());
    checkRelocatedSourceFrame(frame,context,2U,check);
    const auto typedPath=dir.filePath(QStringLiteral("coordinate-code-derived.gfd"));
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
    // Literal exact native IEEE Float32 codes, not a physical calibration,
    // unit, or numeric invalid-data assertion.
    constexpr Wide::Case fixture{0x012000BFU,GraphicsImagePixelFormat::Mono32Float,true,
        {0x00000000U,0x3F000000U,0x3F000001U,0x41480000U,0x40500000U,0x00000000U},
        {0.0,0.5,0.5+1.0/16777216.0,12.5,3.25,0.0}};
    auto raw=Wide::bytes(fixture);
    auto declared=Wide::layout(fixture.code);
    if(orderMode==1)
    {
        // Complete documented Float32 words in their actual opposite byte
        // order, retaining the original row padding and reported identity.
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
    QVERIFY(!graphicsSourceCanAliasImage(declared,0U,raw.size()));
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
    if(orderMode!=0)
    {
        // A valid original with alternate or unreported byte order does
        // not authorize a native Float32 code view, even with an explicit
        // Range/Disparity role. Preserve the source without reinterpretation.
        QVERIFY(!GraphicsCpu::canDeriveC32fDiagnosticView(originalResource.payload));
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
    if(kind==Kind::Unspecified)
    {
        QVERIFY(!frame.hasImage());
        const auto& kept=*frame.firstSourceComponent();
        QVERIFY(kept.payload.layout.format==declared.format);
        QCOMPARE(kept.descriptor.capture.content,Kind::Unspecified);
        QCOMPARE(kept.payload.partBytes[0].size(),raw.size());
        QVERIFY(std::equal(raw.begin(),raw.end(),kept.payload.partBytes[0].begin()));
        return;
    }
    QCOMPARE(frame.images().size(),std::size_t(1));
    const float referenceValues[]{0.0F,0.5F,0x1.000002p-1F,12.5F,3.25F,0.0F};
    const GraphicsImageSource referenceSource{referenceValues,width,height,GraphicsImagePixelFormat::Mono32Float,
        width*4,sizeof(referenceValues)};
    const auto reference=GraphicsFrame::fromImage(referenceSource);
    QVERIFY(reference);
    QImage referenceBuffer;
    const auto referenceRaster=NativeImageConversion::convertGraphicsImageToQImage(
        reference.value().firstImage()->payload,referenceBuffer,{},1);
    const std::array<QString,6> fullValues{QStringLiteral("0"),QStringLiteral("0.5"),QStringLiteral("0.50000006"),
        QStringLiteral("12.5"),QStringLiteral("3.25"),QStringLiteral("0")};
    const std::array<QString,6> compactValues{QStringLiteral("0"),QStringLiteral("0.5"),QStringLiteral("0.5"),
        QStringLiteral("12.5"),QStringLiteral("3.25"),QStringLiteral("0")};
    const auto check=[&](const GraphicsFrame& value) {
        QCOMPARE(value.images().size(),std::size_t(1));
        QCOMPARE(value.sourceComponents().size(),std::size_t(1));
        QVERIFY(value.ranges().empty() && value.pointClouds().empty() && value.surfaces().empty());
        const auto& rawSource=*value.firstSourceComponent();
        const auto& output=*value.firstImage();
        const auto& image=output.payload;
        QVERIFY(rawSource.payload.layout.format==declared.format);
        QCOMPARE(rawSource.payload.layout.parts[0].byteOrder,declared.parts[0].byteOrder);
        QCOMPARE(rawSource.payload.layout.parts[0].source.partId.value(),std::uint64_t(16));
        QCOMPARE(rawSource.payload.layout.parts[0].raster->rowStrideBits.value(),std::uint64_t(stride*8));
        QCOMPARE(rawSource.payload.partBytes[0].size(),raw.size());
        QVERIFY(std::equal(raw.begin(),raw.end(),rawSource.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(rawSource.descriptor.capture,originalResource.descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(output.descriptor.capture,rawSource.descriptor.capture));
        QCOMPARE(output.descriptor.capture.content,kind);
        const auto label=kind==Kind::Range?QStringLiteral("Range code"):QStringLiteral("Disparity code");
        QVERIFY(QString::fromStdString(output.descriptor.displayName).contains(label));
        QCOMPARE(value.metadata().frameIndex.value(),std::uint64_t(142));
        QVERIFY(output.descriptor.sampleAliases.empty());
        QCOMPARE(output.descriptor.derivedFromSources.size(),std::size_t(1));
        QCOMPARE(output.descriptor.derivedFromSources.front().sourceComponentId,rawSource.descriptor.id);
        QVERIFY(!output.descriptor.derivedFromSources.front().partIndex);
        QCOMPARE(image.pixelFormat,GraphicsImagePixelFormat::Mono32Float);
        QCOMPARE(image.width,width); QCOMPARE(image.height,height); QCOMPARE(image.stride,width*4);
        QCOMPARE(image.pixels.size(),sizeof(referenceValues));
        QVERIFY(image.data()!=rawSource.payload.partBytes[0].data());
        QVERIFY(std::memcmp(image.data(),fixture.words.data(),sizeof(referenceValues))==0);
        QCOMPARE(rawSource.descriptor.rasterCoverage.has_value(),reportMode!=0);
        const auto coverage=value.imageRasterCoverage(output.descriptor.id);
        QCOMPARE(coverage.has_value(),reportMode!=0);
        if(coverage)
        {
            QVERIFY(!coverage->report->sourcePartIndex);
            QCOMPARE(coverage->resourceId,std::string_view(output.descriptor.id));
        }
        const auto plan=ImageDisplayPlan::resolve(image,{});
        QImage buffer;
        QCOMPARE(NativeImageConversion::convertGraphicsImageToQImage(image,buffer,{},1),referenceRaster);
        for(int y=0;y<height;++y)
            for(int x=0;x<width;++x)
            {
                const int i=y*width+x;
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image,x,y,C::Raw)==fixture.values[i]);
                const bool hidden=reportMode && y==1 && x>0;
                const auto full=hidden?QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y)
                    .arg(x==1?QStringLiteral("Unavailable"):QStringLiteral("Unknown coverage"))
                    :QStringLiteral("X%1 Y%2 | %3 %4").arg(x).arg(y).arg(label).arg(fullValues[i]);
                const auto compact=hidden?(x==1?QStringLiteral("Unavailable"):QStringLiteral("Unknown")):compactValues[i];
                QCOMPARE(ImageHoverSampler::nativeHoverText(image,plan,QPoint(x,y),{},coverage,output.descriptor.capture.content),full);
                QCOMPARE(ImageHoverSampler::nativePixelValueText(image,plan,QPoint(x,y),coverage),compact);
            }
    };
    check(frame);
    if(QTest::currentTestFailed()) return;
    QVERIFY(GraphicsCpu::canDeriveC32fDiagnosticView(originalResource.payload));
    const auto direct=GraphicsCpu::deriveC32fDiagnosticView(context,published.value(),originalResource.descriptor.id,"c32f-direct");
    QVERIFY(direct && !published.value().hasImage());
    QCOMPARE(direct.value().firstSourceComponent()->payload.partBytes[0].data(),originalResource.payload.partBytes[0].data());
    check(direct.value());
    checkRelocatedSourceFrame(frame,context,2U,check);
    const auto typedPath=dir.filePath(QStringLiteral("c32f-derived.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(frame,typedPath).success);
    const auto reopened=service->load(typedPath,context);
    QVERIFY(reopened.succeeded() && reopened.sources.size()==1U);
    check(*reopened.sources.front().root);
}

void GraphicsSceneFileLoaderTests::standardC32fAuthoredRangeStaysNativeAlias()
{
    namespace Wide=GraphicsStandardWideMonoSourceFixture;
    constexpr int width=3,height=2;
    const std::array<float,width*height> z{0.F,0.5F,1.25F,2.F,3.25F,4.5F};
    const std::array<std::uint8_t,width*height> mask{1,1,1,1,0,1};
    auto context=GraphicsFrameContext::local();
    const auto layout=Wide::layout(0x012000BFU,width,height,width*4);
    QVERIFY(graphicsSourceCanAliasRangeZ(layout,0U,sizeof(z)));
    GraphicsFrameBuilder builder(context);
    auto source=builder.addSourceComponent("original-z",layout,{{z.data(),sizeof(z)}},"Calibrated original","capture");
    source.capture().content=GraphicsContentKind::Range;
    auto authored=builder.addSourceRangeView("producer-range","original-z",0U,GraphicsRangeChannel::ValidMask);
    authored->zScale=2.0;
    authored->zOffset=10.0;
    authored->lengthUnit=GraphicsLengthUnit::Micrometer;
    std::memcpy(authored.validMask(),mask.data(),sizeof(mask));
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
    QCOMPARE(frame.sourceComponents().size(),std::size_t(1));
    QCOMPARE(frame.ranges().size(),std::size_t(1));
    const auto& raw=*frame.firstSourceComponent();
    const auto& range=*frame.firstRange();
    QCOMPARE(range.descriptor.id,std::string("producer-range"));
    QCOMPARE(range.descriptor.sampleAliases.size(),std::size_t(1));
    QCOMPARE(static_cast<const void*>(range.payload.zValues.data()),static_cast<const void*>(raw.payload.partBytes[0].data()));
    QVERIFY(std::equal(z.begin(),z.end(),range.payload.zValues.begin()));
    QVERIFY(std::equal(mask.begin(),mask.end(),range.payload.validMask.begin()));
    QCOMPARE(range.payload.zScale,2.0);
    QCOMPARE(range.payload.zOffset,10.0);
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
    QVERIFY(projected.ranges().empty() && projected.pointClouds().empty() && projected.surfaces().empty());
    if(spec.kind==Kind::Unspecified)
    {
        QVERIFY(!projected.hasImage());
        const auto& raw=*projected.firstSourceComponent();
        QVERIFY(raw.payload.layout.format==source.payload.layout.format);
        QCOMPARE(raw.descriptor.capture.content,Kind::Unspecified);
        QCOMPARE(raw.payload.partBytes[0].size(),bytes.size());
        QVERIFY(std::equal(bytes.begin(),bytes.end(),raw.payload.partBytes[0].begin()));
        return;
    }
    QCOMPARE(projected.images().size(),std::size_t(1));
    const auto expected=words();
    const auto check=[&](const GraphicsFrame& frame) {
        QCOMPARE(frame.images().size(),std::size_t(1));
        QVERIFY(frame.ranges().empty() && frame.pointClouds().empty() && frame.surfaces().empty());
        const auto& raw=*frame.firstSourceComponent();
        const auto& image=*frame.firstImage();
        QVERIFY(raw.payload.layout.format==source.payload.layout.format);
        QCOMPARE(raw.payload.layout.parts[0].byteOrder,GraphicsSampleByteOrder::LittleEndian);
        QCOMPARE(raw.payload.layout.parts[0].source.partId.value(),std::uint64_t(4));
        QCOMPARE(raw.payload.partBytes[0].size(),bytes.size());
        QVERIFY(std::equal(bytes.begin(),bytes.end(),raw.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture,source.descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor.capture,raw.descriptor.capture));
        QCOMPARE(image.descriptor.capture.content,spec.kind);
        const std::string label=spec.kind==Kind::Range ? "Range code" : "Disparity code";
        QVERIFY(image.descriptor.displayName.find(label)!=std::string::npos);
        QCOMPARE(image.descriptor.derivedFromSources.size(),std::size_t(1));
        QCOMPARE(image.descriptor.derivedFromSources.front().sourceComponentId,raw.descriptor.id);
        QVERIFY(!image.descriptor.derivedFromSources.front().partIndex && image.descriptor.sampleAliases.empty());
        QCOMPARE(image.payload.pixelFormat,GraphicsImagePixelFormat::Mono16);
        QCOMPARE(image.payload.declaredMonoSourceBits,std::uint8_t(16));
        QCOMPARE(image.payload.pixels.size(),expected.size());
        QVERIFY(std::equal(expected.begin(),expected.end(),image.payload.pixels.begin()));
        const auto coverage=frame.imageRasterCoverage(image.descriptor.id);
        QCOMPARE(coverage.has_value(),spec.coverage);
        if(coverage) QVERIFY(!coverage->report->sourcePartIndex);
        for(int y=0;y<height;++y)
            for(int x=0;x<width;++x)
            {
                const auto value=samples[y*width+x];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image.payload,x,y,GraphicsCpu::AnalysisPixelChannel::Raw)==value);
                if(coverage) QCOMPARE(graphicsRasterCoverageAt(coverage->report->coverage,x,y),coverageAt(spec,x,y));
            }
    };
    check(projected);
    checkRelocatedSourceFrame(projected,context,2U,check);
    const auto typedPath=dir.filePath(QStringLiteral("existing-typed.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(projected,typedPath).success);
    const auto reopened=service->load(typedPath,context);
    QVERIFY(reopened.succeeded() && reopened.sources.size()==1U);
    check(*reopened.sources.front().root);
    QCOMPARE(reopened.sources.front().root->firstImage()->descriptor.id,projected.firstImage()->descriptor.id);
    if(spec.kind==Kind::Range && !spec.coverage)
    {
        // A producer-authored typed Range is a complete existing view, not
        // a request to derive another image or infer geometry from C16.
        // Its independent declared Z samples are not converted by Open.
        GraphicsFrameAssembler builder(context);
        builder.revise(original.value());
        const std::array<float,width*height> authoredZ{1.F,2.F,3.F,4.F,5.F,6.F};
        const auto values=builder.copy<float>(authoredZ.data(),authoredZ.size());
        QVERIFY(values);
        RangeFrame range;
        range.width=width;
        range.height=height;
        range.xyCoordinateMode=RangeFrameXYCoordinateMode::PixelGrid;
        range.zValues=values.value();
        builder.addRange("producer-range",std::move(range));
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
        QVERIFY(std::equal(authoredZ.begin(),authoredZ.end(),root.firstRange()->payload.zValues.begin()));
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
    // A complete legal original need not have a byte-strided typed alias.
    QVERIFY(!graphicsSourceCanAliasImage(declared, 0U, raw.size()));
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

void GraphicsSceneFileLoaderTests::viewerFileServiceRetainsCompleteContinuousOriginalWithUnreportedOrder_data()
{
    QTest::addColumn<int>("formatIndex");
    QTest::newRow("mono2p-unreported-order") << 0;
    QTest::newRow("mono4p-unreported-order") << 1;
}

void GraphicsSceneFileLoaderTests::viewerFileServiceRetainsCompleteContinuousOriginalWithUnreportedOrder()
{
    using namespace GraphicsStandardLowBitMonoSourceFixture;
    QFETCH(int, formatIndex);
    const auto& spec = formats[formatIndex];
    const auto bytes = continuousBytes(spec);
    auto declared = continuousLayout(spec);
    // An ordinary complete original may not report a bit order. This is a
    // valid raw source, not an invitation to invent an interpreted view.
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
    QVERIFY(!frame.hasImage());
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
    // PFNC 2.5 section 6.3.1 Figure 6-7: each pixel contains three
    // successive 10-bit LSB-packed components, then two zero alignment
    // bits. Distinct normal RGB codes and literal wire bytes are the oracle.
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
    QVERIFY(!graphicsSourceCanAliasImage(layout,0U,raw.size()));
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
        const auto& output=*value.firstImage();
        const auto& image=output.payload;
        QVERIFY(source.payload.layout.format==layout.format);
        QCOMPARE(source.payload.layout.parts[0].raster->rowStrideBits.value(),std::uint64_t(stride)*8U);
        QCOMPARE(source.payload.layout.parts[0].byteOrder,part.byteOrder);
        QCOMPARE(source.payload.layout.parts[0].bitOrder,part.bitOrder);
        QCOMPARE(source.payload.layout.parts[0].source.partId.value(),std::uint64_t(13));
        QCOMPARE(source.payload.partBytes[0].size(),raw.size());
        QVERIFY(std::equal(raw.begin(),raw.end(),source.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(source.descriptor.capture,originalResource.descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(output.descriptor.capture,source.descriptor.capture));
        QCOMPARE(output.descriptor.groupId,source.descriptor.groupId);
        QCOMPARE(value.metadata().frameIndex.value(),std::uint64_t(128));
        QVERIFY(output.descriptor.sampleAliases.empty());
        QCOMPARE(output.descriptor.derivedFromSources.size(),std::size_t(1));
        QCOMPARE(output.descriptor.derivedFromSources[0].sourceComponentId,source.descriptor.id);
        QVERIFY(!output.descriptor.derivedFromSources[0].partIndex);
        QCOMPARE(image.pixelFormat,GraphicsImagePixelFormat::RGB10);
        QCOMPARE(image.packing,GraphicsImagePacking::LowBits);
        QCOMPARE(image.width,width); QCOMPARE(image.height,height); QCOMPARE(image.stride,width*6);
        QCOMPARE(image.pixels.size(),std::size_t(width*height*6));
        QVERIFY(image.data()!=source.payload.partBytes[0].data());
        QCOMPARE(source.descriptor.rasterCoverage.has_value(),reportMode!=0);
        const auto coverage=value.imageRasterCoverage(output.descriptor.id);
        QCOMPARE(coverage.has_value(),reportMode!=0);
        if(coverage)
        {
            QVERIFY(!coverage->report->sourcePartIndex);
            QCOMPARE(coverage->resourceId,std::string_view(output.descriptor.id));
            QVERIFY(source.descriptor.rasterCoverage->sourcePartIndex==originalResource.descriptor.rasterCoverage->sourcePartIndex);
        }
        QImage buffer;
        const auto raster=NativeImageConversion::convertGraphicsImageToQImage(image,buffer,{},1);
        QCOMPARE(raster.size(),QSize(width,height));
        const auto plan=ImageDisplayPlan::resolve(image,{});
        for(int y=0;y<height;++y)
            for(int x=0;x<width;++x)
            {
                const auto& rgb=codes[y*width+x];
                const auto& color=display[y*width+x];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image,x,y,C::Red)==rgb[0]);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image,x,y,C::Green)==rgb[1]);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image,x,y,C::Blue)==rgb[2]);
                QVERIFY(!GraphicsCpu::sampleAnalysisPixel(image,x,y,C::Alpha));
                QCOMPARE(raster.pixelColor(x,y),QColor(color[0],color[1],color[2]));
                const bool hidden=reportMode && x==2;
                const auto full=hidden ? QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y).arg(y==0
                    ? QStringLiteral("Unavailable"):QStringLiteral("Unknown coverage"))
                    : QStringLiteral("X%1 Y%2 | RGB %3 %4 %5").arg(x).arg(y).arg(rgb[0]).arg(rgb[1]).arg(rgb[2]);
                const auto compact=hidden ? (y==0 ? QStringLiteral("Unavailable"):QStringLiteral("Unknown"))
                    : QStringLiteral("R %1\nG %2\nB %3").arg(rgb[0]).arg(rgb[1]).arg(rgb[2]);
                QCOMPARE(ImageHoverSampler::nativeHoverText(image,plan,QPoint(x,y),{},coverage),full);
                QCOMPARE(ImageHoverSampler::nativePixelValueText(image,plan,QPoint(x,y),coverage),compact);
            }
    };
    check(frame);
    if(QTest::currentTestFailed()) return;
    QVERIFY(GraphicsCpu::canDeriveRgb10p32View(originalResource.payload));
    const auto direct=GraphicsCpu::deriveRgb10p32View(context,published.value(),originalResource.descriptor.id,"direct-rgb10p32");
    QVERIFY(direct && !published.value().hasImage());
    QCOMPARE(direct.value().firstSourceComponent()->payload.partBytes[0].data(),originalResource.payload.partBytes[0].data());
    check(direct.value());
    checkRelocatedSourceFrame(frame,context,2U,check);
    const auto typedPath=directory.filePath(QStringLiteral("rgb10p32-derived.gfd"));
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
    const auto original = bytes(true); // PFNC a32 alignment bytes are zero.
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
    QVERIFY(graphicsSourceCanAliasImage(declared,0U,original.size()));
    GraphicsFrameBuilder direct(context);
    auto* fixed = direct.reserve(original.size());
    QVERIFY(fixed);
    std::copy(original.begin(),original.end(),fixed);
    auto source = direct.addSourceComponent("bgr-original",declared,{{fixed,original.size()}},
        "BGR8a32 native","capture");
    source.capture() = published.value().firstSourceComponent()->descriptor.capture;
    source.descriptor().rasterCoverage = published.value().firstSourceComponent()->descriptor.rasterCoverage;
    direct.addSourceImageView("bgr-view","bgr-original",0U);
    const auto aliased = direct.publish();
    QVERIFY(aliased && aliased.value().hasImage());
    QCOMPARE(aliased.value().firstImage()->payload.data(),static_cast<const std::uint8_t*>(fixed));
    const auto check = [&](const GraphicsFrame& frame) {
        QCOMPARE(frame.sourceComponents().size(),std::size_t(1));
        QCOMPARE(frame.images().size(),std::size_t(1));
        const auto& raw = *frame.firstSourceComponent();
        const auto& output = *frame.firstImage();
        const auto& image = output.payload;
        QVERIFY(raw.payload.layout.format == declared.format);
        QCOMPARE(raw.payload.partBytes[0].size(),original.size());
        QCOMPARE(raw.payload.layout.parts[0].raster->rowStrideBits.value(),std::uint64_t(stride*8U));
        QVERIFY(std::equal(original.begin(),original.end(),raw.payload.partBytes[0].begin()));
        QCOMPARE(image.data(),raw.payload.partBytes[0].data());
        QCOMPARE(image.stride,stride);
        QCOMPARE(image.pixels.size(),original.size());
        QCOMPARE(output.descriptor.sampleAliases.size(),std::size_t(1));
        QVERIFY(output.descriptor.sampleAliases[0].sourceComponentId == raw.descriptor.id);
        QVERIFY(output.descriptor.derivedFromSources.empty());
        QCOMPARE(image.pixelFormat,GraphicsImagePixelFormat::BGRX32);
        const auto& info = graphicsImagePixelFormatInfo(image.pixelFormat);
        QVERIFY(info.bgr && !info.alpha && info.componentCount==4 && info.componentBits==8);
        const auto coverage = frame.imageRasterCoverage(output.descriptor.id);
        QCOMPARE(coverage.has_value(),report);
        if (coverage)
        {
            QCOMPARE(coverage->resourceId,std::string_view(raw.descriptor.id));
            QVERIFY(coverage->report->sourcePartIndex == 0U);
        }
        QImage buffer;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(image,buffer,{},1);
        const auto plan = ImageDisplayPlan::resolve(image,{});
        QCOMPARE(raster.size(),QSize(width,height));
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto r=colors[y][x][0], g=colors[y][x][1], b=colors[y][x][2];
                QCOMPARE(raster.pixelColor(x,y),QColor(r,g,b,255));
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image,x,y,C::Red)==r);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image,x,y,C::Green)==g);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image,x,y,C::Blue)==b);
                QVERIFY(!GraphicsCpu::sampleAnalysisPixel(image,x,y,C::Alpha));
                const auto expected = report && x == 2
                    ? QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y)
                        .arg(y == 0 ? QStringLiteral("Unknown coverage") : QStringLiteral("Unavailable"))
                    : QStringLiteral("X%1 Y%2 | RGB %3 %4 %5").arg(x).arg(y).arg(r).arg(g).arg(b);
                QCOMPARE(ImageHoverSampler::nativeHoverText(image,plan,QPoint(x,y),{},coverage),expected);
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
    const auto& output = *root.firstImage();
    QVERIFY(raw.payload.layout.format == declared.format);
    QCOMPARE(raw.payload.partBytes.size(), original.size());
    for (std::size_t p = 0; p < original.size(); ++p)
    {
        QCOMPARE(raw.payload.layout.parts[p].raster->rowStrideBits.value(), declared.parts[p].raster->rowStrideBits.value());
        QCOMPARE(raw.payload.partBytes[p].size(), original[p].size());
        QVERIFY(std::equal(original[p].begin(), original[p].end(), raw.payload.partBytes[p].begin()));
        QVERIFY(output.payload.data() != raw.payload.partBytes[p].data());
    }
    QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture, source.value().firstSourceComponent()->descriptor.capture));
    QVERIFY(GraphicsCaptureFixture::same(output.descriptor.capture, raw.descriptor.capture));
    QCOMPARE(root.metadata().frameIndex.value(), std::uint64_t(42));
    QVERIFY(output.descriptor.sampleAliases.empty());
    QCOMPARE(output.descriptor.derivedFromSources.size(), std::size_t(1));
    QVERIFY(output.descriptor.derivedFromSources.front().sourceComponentId == raw.descriptor.id);
    QVERIFY(!output.descriptor.derivedFromSources.front().partIndex);
    QVERIFY(output.descriptor.rasterCoverage &&
        std::holds_alternative<GraphicsCompleteRasterCoverage>(output.descriptor.rasterCoverage->coverage));
    const auto& image = output.payload;
    QCOMPARE(image.pixelFormat, GraphicsImagePixelFormat::YCbCr422_8);
    QCOMPARE(image.width, width);
    QCOMPARE(image.height, height);
    QCOMPARE(image.stride, width * 2);
    QCOMPARE(image.pixels.size(), derivedCodes.size());
    QVERIFY(std::equal(derivedCodes.begin(), derivedCodes.end(), image.pixels.begin()));
    QImage buffer;
    const auto raster = NativeImageConversion::convertGraphicsImageToQImage(image, buffer, {}, 1);
    QCOMPARE(raster.size(), QSize(width,height));
    const auto plan = ImageDisplayPlan::resolve(image, {});
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            const auto& rgbValue = rgb[y][x];
            const auto cb = chroma[y/2][(x/2)*2], cr = chroma[y/2][(x/2)*2+1];
            QCOMPARE(raster.pixelColor(x,y), QColor(rgbValue[0],rgbValue[1],rgbValue[2],255));
            QCOMPARE(ImageHoverSampler::nativeHoverText(image, plan, QPoint(x,y)),
                QStringLiteral("X%1 Y%2 | YCbCr %3 %4 %5 | RGB %6 %7 %8")
                .arg(x).arg(y).arg(luma[y][x]).arg(cb).arg(cr).arg(rgbValue[0]).arg(rgbValue[1]).arg(rgbValue[2]));
            QCOMPARE(ImageHoverSampler::nativePixelValueText(image, plan, QPoint(x,y)),
                QStringLiteral("Y %1\nCb %2\nCr %3").arg(luma[y][x]).arg(cb).arg(cr));
        }
    // A saved interpreted frame keeps the original two planes, the separate
    // derived code raster, and the whole-component reference on normal reopen.
    const auto derivedPath = directory.filePath(QStringLiteral("dart-e-view.gfd"));
    QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(root, derivedPath).success);
    const auto restored = GraphicsSceneFileIO::loadGraphicsFrame(derivedPath, context);
    QVERIFY2(restored.succeeded(), qPrintable(restored.diagnostic));
    QCOMPARE(restored.frame.sourceComponents().size(), std::size_t(1));
    QCOMPARE(restored.frame.images().size(), std::size_t(1));
    const auto& restoredSource = *restored.frame.firstSourceComponent();
    const auto& restoredView = *restored.frame.firstImage();
    QVERIFY(restoredSource.payload.layout.format == declared.format);
    QCOMPARE(restoredSource.payload.partBytes.size(), original.size());
    for (std::size_t p = 0; p < original.size(); ++p)
    {
        QCOMPARE(restoredSource.payload.partBytes[p].size(), original[p].size());
        QVERIFY(std::equal(original[p].begin(), original[p].end(), restoredSource.payload.partBytes[p].begin()));
    }
    QCOMPARE(restoredView.payload.pixels.size(), derivedCodes.size());
    QVERIFY(std::equal(derivedCodes.begin(), derivedCodes.end(), restoredView.payload.pixels.begin()));
    QCOMPARE(restoredView.descriptor.derivedFromSources.size(), std::size_t(1));
    QVERIFY(restoredView.descriptor.derivedFromSources.front().sourceComponentId == restoredSource.descriptor.id);
    QVERIFY(!restoredView.descriptor.derivedFromSources.front().partIndex && restoredView.descriptor.sampleAliases.empty());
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
    // 422 deliberately has three normal rows, selecting reference rows
    // whose chroma alternates; unlike 420, no pair shares vertical chroma.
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
        const auto& output=*value.firstImage();
        const auto& image=output.payload;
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
            QVERIFY(image.data()!=source.payload.partBytes[p].data());
        }
        QVERIFY(GraphicsCaptureFixture::same(source.descriptor.capture,originalResource.descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(output.descriptor.capture,source.descriptor.capture));
        QCOMPARE(value.metadata().frameIndex.value(),std::uint64_t(132));
        QVERIFY(output.descriptor.sampleAliases.empty());
        QCOMPARE(output.descriptor.derivedFromSources.size(),std::size_t(1));
        QCOMPARE(output.descriptor.derivedFromSources[0].sourceComponentId,source.descriptor.id);
        QVERIFY(!output.descriptor.derivedFromSources[0].partIndex);
        QCOMPARE(image.pixelFormat,GraphicsImagePixelFormat::YCbCr422_8);
        QCOMPARE(image.width,width); QCOMPARE(image.height,height); QCOMPARE(image.stride,width*2);
        QCOMPARE(image.pixels.size(),std::size_t(width*height*2));
        QCOMPARE(source.descriptor.rasterCoverage.has_value(),reportedCoverage);
        const auto coverage=value.imageRasterCoverage(output.descriptor.id);
        QCOMPARE(coverage.has_value(),reportedCoverage);
        if(coverage)
        {
            QVERIFY(!coverage->report->sourcePartIndex);
            QCOMPARE(coverage->resourceId,std::string_view(output.descriptor.id));
        }
        QImage buffer;
        const auto raster=NativeImageConversion::convertGraphicsImageToQImage(image,buffer,{},1);
        QCOMPARE(raster.size(),QSize(width,height));
        const auto plan=ImageDisplayPlan::resolve(image,{});
        for(int y=0;y<height;++y)
            for(int x=0;x<width;++x)
            {
                const auto luma=Known::luma[ref[y]][x];
                const auto cb=Known::chroma[ref[y]/2][(x/2)*2], cr=Known::chroma[ref[y]/2][(x/2)*2+1];
                const auto& rgb=Known::rgb[ref[y]][x];
                QCOMPARE(image.pixels.at(std::size_t((y*width+x)*2)),luma);
                QCOMPARE(image.pixels.at(std::size_t((y*width+x)*2+1)),x%2?cr:cb);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image,x,y,C::Luma)==luma);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image,x,y,C::ChromaBlue)==cb);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image,x,y,C::ChromaRed)==cr);
                QCOMPARE(raster.pixelColor(x,y),QColor(rgb[0],rgb[1],rgb[2]));
                const bool hidden=reportedCoverage && x==3;
                const auto full=hidden?QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y)
                    .arg(y==0?QStringLiteral("Unavailable"):QStringLiteral("Unknown coverage"))
                    :QStringLiteral("X%1 Y%2 | YCbCr %3 %4 %5 | RGB %6 %7 %8")
                    .arg(x).arg(y).arg(luma).arg(cb).arg(cr).arg(rgb[0]).arg(rgb[1]).arg(rgb[2]);
                const auto compact=hidden?(y==0?QStringLiteral("Unavailable"):QStringLiteral("Unknown"))
                    :QStringLiteral("Y %1\nCb %2\nCr %3").arg(luma).arg(cb).arg(cr);
                QCOMPARE(ImageHoverSampler::nativeHoverText(image,plan,QPoint(x,y),{},coverage),full);
                QCOMPARE(ImageHoverSampler::nativePixelValueText(image,plan,QPoint(x,y),coverage),compact);
            }
    };
    check(frame);
    if(QTest::currentTestFailed()) return;
    QVERIFY(subsampledVertically?GraphicsCpu::canDeriveYcbcr420View(originalResource.payload)
        :GraphicsCpu::canDeriveYcbcr422SemiplanarView(originalResource.payload));
    const auto direct=subsampledVertically
        ?GraphicsCpu::deriveYcbcr420View(context,published.value(),originalResource.descriptor.id,"semiplanar-direct")
        :GraphicsCpu::deriveYcbcr422SemiplanarView(context,published.value(),originalResource.descriptor.id,"semiplanar-direct");
    QVERIFY(direct && !published.value().hasImage());
    for(std::size_t p=0;p<2;++p)
        QCOMPARE(direct.value().firstSourceComponent()->payload.partBytes[p].data(),originalResource.payload.partBytes[p].data());
    check(direct.value());
    checkRelocatedSourceFrame(frame,context,3U,check);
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
        for (const auto& bytes : raw.payload.partBytes)
            for (const auto* coordinates : {&range.xValues,&range.yValues,&range.zValues})
                QVERIFY(static_cast<const void*>(coordinates->data()) != static_cast<const void*>(bytes.data()));
        QCOMPARE(range.xyCoordinateMode,RangeFrameXYCoordinateMode::ExplicitXY);
        QCOMPARE(range.lengthUnit,GraphicsLengthUnit::Millimeter);
        QCOMPARE(range.width,width);
        QCOMPARE(range.height,height);
        QVERIFY(range.validMask.empty() && range.intensity.empty() && range.confidence.empty());
        QVERIFY(view.descriptor.sampleAliases.empty());
        QCOMPARE(view.descriptor.derivedFromSources.size(),std::size_t(1));
        QVERIFY(view.descriptor.derivedFromSources[0].sourceComponentId == raw.descriptor.id);
        QVERIFY(!view.descriptor.derivedFromSources[0].partIndex);
        QVERIFY(GraphicsCaptureFixture::same(view.descriptor.capture,raw.descriptor.capture));
        QCOMPARE(view.descriptor.rasterCoverage.has_value(),report != 0);
        if (report)
            QVERIFY(std::holds_alternative<GraphicsCompleteRasterCoverage>(view.descriptor.rasterCoverage->coverage)
                && !view.descriptor.rasterCoverage->sourcePartIndex);
        for (std::size_t i = 0; i < 4U; ++i)
        {
            QCOMPARE(range.xValues[i],values[0][i]);
            QCOMPARE(range.yValues[i],values[1][i]);
            QCOMPARE(range.zValues[i],values[2][i]);
            const auto xy = range.precisePhysicalXYAt(i,GraphicsLengthUnit::Millimeter);
            QCOMPARE(xy[0],double(values[0][i]));
            QCOMPARE(xy[1],double(values[1][i]));
            QCOMPARE(range.physicalZAt(i,GraphicsLengthUnit::Millimeter),values[2][i]);
        }
        QCOMPARE(ImageHoverSampler::rangeHoverText(rangeHandle,RangeFrameChannel::Range,
            GraphicsLengthDisplayUnit::Millimeter,QPoint(0,0)),QStringLiteral("X-1.25 mm Y2 mm | Range 0 mm"));
        GraphicsFrameAssembler cloudBuilder, meshBuilder;
        const auto cloud = RangeFrameGeometryBuilder::buildPointCloud(cloudBuilder,rangeHandle);
        const auto mesh = RangeFrameGeometryBuilder::buildSurfaceMesh(meshBuilder,rangeHandle);
        QVERIFY(cloud && mesh);
        QCOMPARE(cloud.value().coordinateUnit,GraphicsLengthUnit::Millimeter);
        QCOMPARE(mesh.value().coordinateUnit,GraphicsLengthUnit::Millimeter);
        for (const auto* xyz : {&cloud.value().xyz,&mesh.value().xyz})
        {
            QCOMPARE(xyz->size(),std::size_t(12));
            for (std::size_t i = 0; i < 4U; ++i)
                for (std::size_t a = 0; a < 3U; ++a)
                    QCOMPARE((*xyz)[i*3U+a],values[a][i]);
        }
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
        checkRelocatedSourceFrame(projected.value(),context,partCount + 3U,check);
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
    constexpr int width = 4, height = 2;
    int stride = 0;
    std::vector<std::uint8_t> original;
    using Rgb = std::array<std::uint8_t,width * height * 3>;
    Rgb expected;
    // Independently evaluated PFNC 2.5 §§8.2.1/2/3, full-scale
    // RGB with nearest-code rounding and saturation.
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
        // Equal adjacent luma with independent chroma must stay distinct:
        // unlike 4:2:2, all three components here belong to each pixel.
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
        const auto& output = *frame.firstImage();
        QVERIFY(raw.payload.layout.format == layout.format);
        QCOMPARE(raw.payload.layout.parts[0].raster->rowStrideBits.value(),std::uint64_t(std::uint64_t(stride)*8U));
        QCOMPARE(raw.payload.partBytes[0].size(),original.size());
        QVERIFY(std::equal(raw.payload.partBytes[0].begin(),raw.payload.partBytes[0].end(),original.begin()));
        QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture,published.value().firstSourceComponent()->descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(output.descriptor.capture,raw.descriptor.capture));
        QVERIFY(output.descriptor.sampleAliases.empty());
        QCOMPARE(output.descriptor.derivedFromSources.size(),std::size_t(1));
        QVERIFY(output.descriptor.derivedFromSources[0].sourceComponentId == raw.descriptor.id);
        QVERIFY(!output.descriptor.derivedFromSources[0].partIndex);
        const auto& image = output.payload;
        QCOMPARE(image.pixelFormat,GraphicsImagePixelFormat::RGB24);
        QCOMPARE(image.width,width);
        QCOMPARE(image.height,height);
        QCOMPARE(image.stride,width*3);
        QCOMPARE(image.pixels.size(),expected.size());
        QVERIFY(std::equal(image.pixels.begin(),image.pixels.end(),expected.begin()));
        QVERIFY(image.data() != raw.payload.partBytes[0].data());
        QCOMPARE(raw.descriptor.rasterCoverage.has_value(),reportedCoverage);
        auto coverage = frame.imageRasterCoverage(output.descriptor.id);
        QCOMPARE(coverage.has_value(),reportedCoverage);
        if (coverage) QVERIFY(!coverage->report->sourcePartIndex);
        QImage buffer;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(image,buffer,{},1);
        QCOMPARE(raster.size(),QSize(width,height));
        const auto plan = ImageDisplayPlan::resolve(image,{});
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto p = std::size_t(y * width + x) * 3U;
                const int r = expected[p], g = expected[p+1U], b = expected[p+2U];
                QCOMPARE(raster.pixelColor(x,y),QColor(r,g,b,255));
                // This is derived RGB presentation readout, not original Y/Cb/Cr.
                const auto state = x != 3 ? State::Measured : (y == 0 ? State::Unknown : State::Unavailable);
                if (coverage)
                {
                    QCOMPARE(graphicsRasterCoverageAt(raw.descriptor.rasterCoverage->coverage,x,y),state);
                    QCOMPARE(graphicsRasterCoverageAt(coverage->report->coverage,x,y),state);
                }
                const auto readout = !coverage || state == State::Measured
                    ? QStringLiteral("X%1 Y%2 | RGB %3 %4 %5").arg(x).arg(y).arg(r).arg(g).arg(b)
                    : QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y)
                        .arg(state == State::Unknown ? QStringLiteral("Unknown coverage") : QStringLiteral("Unavailable"));
                QCOMPARE(ImageHoverSampler::nativeHoverText(image,plan,QPoint(x,y),{},coverage,output.descriptor.capture.content),
                    readout);
            }
    };
    const auto& root = *opened.sources.front().root;
    check(root);
    if (QTest::currentTestFailed()) return;
    const auto projected = GraphicsCpu::deriveYcbcrRgbPresentation(
        context,published.value(),"original-ycbcr","derived-rgb");
    QVERIFY(projected && !published.value().hasImage());
    QCOMPARE(projected.value().firstSourceComponent()->payload.partBytes[0].data(),
             published.value().firstSourceComponent()->payload.partBytes[0].data());
    check(projected.value());
    checkRelocatedSourceFrame(projected.value(),context,2U,check);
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
    const auto projected = GraphicsCpu::deriveBgrAlignedView(context, source.value(), "aligned-bgr", "bgr-view");
    QVERIFY(projected && !source.value().hasImage());
    QCOMPARE(projected.value().firstSourceComponent()->payload.partBytes[0].data(),
        source.value().firstSourceComponent()->payload.partBytes[0].data());
    const auto check = [&](const GraphicsFrame& frame) {
        QCOMPARE(frame.sourceComponents().size(), std::size_t(1));
        QCOMPARE(frame.images().size(), std::size_t(1));
        const auto& src = *frame.firstSourceComponent();
        const auto& output = *frame.firstImage();
        QVERIFY(src.payload.layout.format == declared.format);
        QCOMPARE(src.payload.layout.parts[0].raster->rowStrideBits.value(), std::uint64_t(stride * 8));
        QCOMPARE(src.payload.partBytes[0].size(), raw.size());
        QVERIFY(std::equal(raw.begin(), raw.end(), src.payload.partBytes[0].begin()));
        QVERIFY(GraphicsCaptureFixture::same(src.descriptor.capture, source.value().firstSourceComponent()->descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(output.descriptor.capture, src.descriptor.capture));
        QCOMPARE(frame.metadata().frameIndex.value(), std::uint64_t(42));
        QCOMPARE(output.descriptor.derivedFromSources.size(), std::size_t(1));
        QVERIFY(output.descriptor.derivedFromSources.front().sourceComponentId == src.descriptor.id);
        QVERIFY(!output.descriptor.derivedFromSources.front().partIndex && output.descriptor.sampleAliases.empty());
        const auto& image = output.payload;
        QCOMPARE(image.pixelFormat, GraphicsImagePixelFormat::BGR24);
        QCOMPARE(image.stride, width * 3);
        QCOMPARE(image.pixels.size(), std::size_t(width * height * 3));
        QVERIFY(image.data() != src.payload.partBytes[0].data());
        QImage buffer;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(image, buffer, {}, 1);
        QCOMPARE(raster.size(), QSize(width, height));
        const auto plan = ImageDisplayPlan::resolve(image, {});
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto r = colors[y][x][0], g = colors[y][x][1], b = colors[y][x][2];
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image, x, y, C::Red) == r);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image, x, y, C::Green) == g);
                QVERIFY(GraphicsCpu::sampleAnalysisPixel(image, x, y, C::Blue) == b);
                QVERIFY(!GraphicsCpu::sampleAnalysisPixel(image, x, y, C::Alpha));
                QCOMPARE(raster.pixelColor(x, y), QColor(r, g, b, 255));
                QCOMPARE(ImageHoverSampler::nativeHoverText(image, plan, QPoint(x, y)),
                    QStringLiteral("X%1 Y%2 | RGB %3 %4 %5").arg(x).arg(y).arg(r).arg(g).arg(b));
                QCOMPARE(ImageHoverSampler::nativePixelValueText(image, plan, QPoint(x, y)),
                    QStringLiteral("R %1\nG %2\nB %3").arg(r).arg(g).arg(b));
            }
    };
    check(projected.value());
    checkRelocatedSourceFrame(projected.value(), context, 2U, check);

    QByteArray encoded;
    QBuffer output(&encoded);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(projected.value(), output).success);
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
    const auto format = spec ? spec->output : GraphicsImagePixelFormat::RGB24;
    const auto packing = spec ? spec->packing : GraphicsImagePacking::Packed;
    auto context = GraphicsFrameContext::local();
    const auto source = sourceFrame(context, original, declared);
    QVERIFY(source && !source.value().hasImage());
    const auto projected = GraphicsCpu::deriveRgbPlanarView(context, source.value(), "rgb-source", "rgb-view");
    QVERIFY(projected && !source.value().hasImage());
    for (std::size_t p = 0; p < original.size(); ++p)
        QCOMPARE(projected.value().firstSourceComponent()->payload.partBytes[p].data(),
                 source.value().firstSourceComponent()->payload.partBytes[p].data());
    const auto check = [&](const GraphicsFrame& value) {
        QCOMPARE(value.sourceComponents().size(), std::size_t(1));
        QCOMPARE(value.images().size(), std::size_t(1));
        const auto& src = *value.firstSourceComponent();
        const auto& output = *value.firstImage();
        QCOMPARE(output.descriptor.derivedFromSources.size(), std::size_t(1));
        QVERIFY(output.descriptor.derivedFromSources.front().sourceComponentId == src.descriptor.id);
        QVERIFY(!output.descriptor.derivedFromSources.front().partIndex && output.descriptor.sampleAliases.empty());
        QVERIFY(src.payload.layout.format == declared.format);
        QVERIFY(GraphicsCaptureFixture::same(src.descriptor.capture, source.value().firstSourceComponent()->descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(output.descriptor.capture, src.descriptor.capture));
        QVERIFY(value.metadata().frameIndex == source.value().metadata().frameIndex);
        for (std::size_t p = 0; p < original.size(); ++p)
        {
            QCOMPARE(src.payload.partBytes[p].size(), original[p].size());
            QVERIFY(std::equal(original[p].begin(), original[p].end(), src.payload.partBytes[p].begin()));
            QVERIFY(src.payload.layout.parts[p].format == declared.parts[p].format);
            QCOMPARE(src.payload.layout.parts[p].raster->rowStrideBits.value(), std::uint64_t(rowStrides[p] * 8));
            QCOMPARE(src.payload.layout.parts[p].byteOrder, declared.parts[p].byteOrder);
        }
        const auto& image = output.payload;
        const auto expected = interleavedCodes(original, rowStrides, componentBytes);
        QCOMPARE(image.pixelFormat, format);
        QCOMPARE(image.packing, packing);
        QCOMPARE(image.stride, width * 3 * componentBytes);
        QCOMPARE(image.pixels.size(), expected.size());
        QVERIFY(std::equal(expected.begin(), expected.end(), image.pixels.begin()));
        QImage buffer;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(image, buffer, QSize{}, 1);
        QCOMPARE(raster.size(), QSize(width, height));
        const auto plan = ImageDisplayPlan::resolve(image, {});
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto code = [&](std::size_t ch) {
                    return spec ? wordCode(*spec, x, y, ch) : std::uint16_t(colors[y][x][ch]);
                };
                const auto r = code(0), g = code(1), b = code(2);
                QCOMPARE(raster.pixelColor(x, y), QColor(colors[y][x][0], colors[y][x][1], colors[y][x][2], 255));
                QCOMPARE(ImageHoverSampler::nativeHoverText(image, plan, QPoint(x, y)),
                    QStringLiteral("X%1 Y%2 | RGB %3 %4 %5").arg(x).arg(y).arg(r).arg(g).arg(b));
                QCOMPARE(ImageHoverSampler::nativePixelValueText(image, plan, QPoint(x, y)),
                    QStringLiteral("R %1\nG %2\nB %3").arg(r).arg(g).arg(b));
            }
        std::size_t spans = 0U, readable = 0U;
        auto count = [&](const auto& span, std::size_t, std::size_t) {
            if (!span.empty()) { ++spans; readable += span.sizeBytes(); }
        };
        graphics_frame_detail::forEachSpan(value, count);
        QCOMPARE(spans, std::size_t(4));
        QCOMPARE(readable, std::size_t(spec ? 86 : 48));
    };
    check(projected.value());

    checkRelocatedSourceFrame(projected.value(), context, 4U, check);

    QByteArray encoded;
    QBuffer output(&encoded);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(projected.value(), output).success);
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
    QFETCH(int, caseIndex);
    const auto& spec = cases[caseIndex];
    auto context = GraphicsFrameContext::local();
    const auto source = sourceFrame(context, spec);
    QVERIFY(source && !source.value().hasImage());
    const auto& original = *source.value().firstSourceComponent();
    const auto projected = isAligned(spec)
        ? GraphicsCpu::deriveBgrAlignedView(context, source.value(), original.descriptor.id, "view")
        : GraphicsCpu::deriveRgbPlanarView(context, source.value(), original.descriptor.id, "view");
    QVERIFY(projected && projected.value().hasImage());
    for (std::size_t p = 0; p < original.payload.partBytes.size(); ++p)
        QCOMPARE(projected.value().firstSourceComponent()->payload.partBytes[p].data(),
            original.payload.partBytes[p].data());
    const auto expected = imageCodes(spec);
    const auto check = [&](const GraphicsFrame& frame) {
        const auto& raw = *frame.firstSourceComponent();
        const auto& image = *frame.firstImage();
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
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor.capture, raw.descriptor.capture));
        QCOMPARE(image.descriptor.derivedFromSources.size(), std::size_t(1));
        QCOMPARE(image.descriptor.derivedFromSources[0].sourceComponentId, raw.descriptor.id);
        QVERIFY(!image.descriptor.derivedFromSources[0].partIndex && image.descriptor.sampleAliases.empty());
        QCOMPARE(image.payload.pixelFormat, pixelFormat(spec));
        QCOMPARE(image.payload.packing, packing(spec));
        QCOMPARE(image.payload.pixels.size(), expected.size());
        QVERIFY(std::equal(expected.begin(), expected.end(), image.payload.pixels.begin()));
        QCOMPARE(raw.descriptor.rasterCoverage.has_value(), spec.report != Report::Absent);
        if (raw.descriptor.rasterCoverage)
        {
            QVERIFY(raw.descriptor.rasterCoverage->sourcePartIndex == original.descriptor.rasterCoverage->sourcePartIndex);
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                    QCOMPARE(graphicsRasterCoverageAt(raw.descriptor.rasterCoverage->coverage, x, y),
                        graphicsRasterCoverageAt(original.descriptor.rasterCoverage->coverage, x, y));
        }
        const auto coverage = frame.imageRasterCoverage(image.descriptor.id);
        QCOMPARE(coverage.has_value(), projectsCoverage(spec));
        if (coverage)
        {
            QVERIFY(!coverage->report->sourcePartIndex);
            QCOMPARE(coverage->resourceId, std::string_view(image.descriptor.id));
            QCOMPARE(coverage->report->coverage.index(), raw.descriptor.rasterCoverage->coverage.index());
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                    QCOMPARE(graphicsRasterCoverageAt(coverage->report->coverage, x, y), expectedCoverage(spec, x, y));
        }
    };
    check(projected.value());
    checkRelocatedSourceFrame(projected.value(), context, original.payload.partBytes.size() + 1U, check);
    QByteArray encoded;
    QBuffer output(&encoded);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(projected.value(), output).success);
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
        // The general codec still returns the original, not an implicit projection.
        const auto generic = GraphicsSceneFileIO::loadGraphicsFrame(path, context);
        QVERIFY(generic.succeeded() && !generic.frame.hasImage());
        const auto opened = service->load(path, context);
        QVERIFY2(opened.succeeded(), qPrintable(opened.diagnostic));
        QCOMPARE(opened.sources.size(), std::size_t(1));
        const auto& root = *opened.sources.front().root;
        QCOMPARE(root.sourceComponents().size(), std::size_t(1));
        QCOMPARE(root.images().size(), std::size_t(1));
        const auto& image = *root.firstImage();
        const auto& raw = *root.firstSourceComponent();
        QVERIFY(image.descriptor.sampleAliases.empty());
        QCOMPARE(image.descriptor.derivedFromSources.size(), std::size_t(1));
        QCOMPARE(image.descriptor.derivedFromSources.front().sourceComponentId, raw.descriptor.id);
        QVERIFY(!image.descriptor.derivedFromSources.front().partIndex);
        QVERIFY(GraphicsCaptureFixture::same(raw.descriptor.capture, source.value().firstSourceComponent()->descriptor.capture));
        QVERIFY(GraphicsCaptureFixture::same(image.descriptor.capture, raw.descriptor.capture));
        QVERIFY(root.metadata().frameIndex == source.value().metadata().frameIndex);
        QVERIFY(GraphicsFrameAccess::fileOrigin(root).loaded);
        QCOMPARE(image.payload.pixelFormat, spec ? spec->output : GraphicsImagePixelFormat::RGB24);
        QCOMPARE(image.payload.packing, spec ? spec->packing : GraphicsImagePacking::Packed);
        for (std::size_t p = 0; p < original.size(); ++p)
        {
            QVERIFY(raw.payload.layout.parts[p].format == declared.parts[p].format);
            QCOMPARE(raw.payload.layout.parts[p].raster->rowStrideBits.value(), declared.parts[p].raster->rowStrideBits.value());
            QCOMPARE(raw.payload.partBytes[p].size(), original[p].size());
            QVERIFY(std::equal(original[p].begin(), original[p].end(), raw.payload.partBytes[p].begin()));
        }
        const auto expected = interleavedCodes(original, spec ? wordStrides : strides, spec ? 2 : 1);
        QCOMPARE(image.payload.pixels.size(), expected.size());
        QVERIFY(std::equal(expected.begin(), expected.end(), image.payload.pixels.begin()));
        const auto plan = ImageDisplayPlan::resolve(image.payload, {});
        const auto code = [&](std::size_t ch) {
            return spec ? wordCode(*spec, 2, 1, ch) : std::uint16_t(colors[1][2][ch]);
        };
        QCOMPARE(ImageHoverSampler::nativeHoverText(image.payload, plan, QPoint(2,1)),
            QStringLiteral("X2 Y1 | RGB %1 %2 %3").arg(code(0)).arg(code(1)).arg(code(2)));
        // Opening does not write the file or alter its generic raw-only meaning.
        const auto originalAfterOpen = GraphicsSceneFileIO::loadGraphicsFrame(path, context);
        QVERIFY(originalAfterOpen.succeeded() && !originalAfterOpen.frame.hasImage());
        QVERIFY(input.open(QIODevice::ReadOnly));
        QCOMPARE(input.readAll(), contents);
        input.close();

        // A producer-projected resource remains exactly one existing view, with its ID.
        const auto already = GraphicsCpu::deriveRgbPlanarView(context, source.value(), "rgb-source", "producer-view");
        QVERIFY(already);
        const auto untouched = saveAndOpen(QStringLiteral("already-%1").arg(i), already.value());
        QVERIFY(untouched.succeeded());
        QCOMPARE(untouched.sources.size(), std::size_t(1));
        QCOMPARE(untouched.sources.front().root->images().size(), std::size_t(1));
        QCOMPARE(untouched.sources.front().root->firstImage()->descriptor.id, std::string("producer-view"));
    }

    // Ordinary direct alias opens unchanged and never turns into a derived copy.
    const auto aligned = GraphicsStandardRgbAlignedSourceFixture::bytes();
    GraphicsFrameBuilder directBuilder(context);
    directBuilder.addSourceComponent("direct", GraphicsStandardRgbAlignedSourceFixture::layout(), {{aligned.data(), aligned.size()}});
    directBuilder.addSourceImageView("direct-view", "direct", 0U);
    const auto direct = directBuilder.publish();
    QVERIFY(direct);
    const auto openedDirect = saveAndOpen(QStringLiteral("direct"), direct.value());
    QVERIFY(openedDirect.succeeded());
    QCOMPARE(openedDirect.sources.size(), std::size_t(1));
    const auto& directRoot = *openedDirect.sources.front().root;
    QCOMPARE(directRoot.images().size(), std::size_t(1));
    QCOMPARE(directRoot.firstImage()->descriptor.id, std::string("direct-view"));
    QCOMPARE(directRoot.firstImage()->payload.data(), directRoot.firstSourceComponent()->payload.partBytes[0].data());
    QVERIFY(directRoot.firstImage()->descriptor.derivedFromSources.empty());

    const auto unknown = sourceFrame(context, bytes(), false, false);
    QVERIFY(unknown);
    const auto openedUnknown = saveAndOpen(QStringLiteral("ambiguous"), unknown.value());
    QVERIFY(openedUnknown.succeeded());
    QCOMPARE(openedUnknown.sources.size(), std::size_t(1));
    QVERIFY(!openedUnknown.sources.front().root->hasImage());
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
        QVERIFY(!capture.camera.calibration && capture.region.x == 0U && capture.region.y == 0U);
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
        builder.addImage("image", graphicsImageFromQImage(builder, image).value(), "Image");
        const std::array<float, 4> samples{1.F, 2.F, 3.F, float(pixel)};
        const GraphicsSpan<float> shared = builder.copy<float>(samples.data(), samples.size()).value();
        RangeFrame range;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.width = 2;
        range.height = 2;
        range.zValues = shared;
        range.intensity = shared;
        builder.addRange("grid", std::move(range), "Grid", "group");
        PointCloudData cloud;
        const std::array<float, 6> xyz{0.F, 0.F, 1.F, 1.F, 0.F, 2.F};
        cloud.xyz = builder.copy<float>(xyz.data(), xyz.size()).value();
        builder.addPointCloud("cloud", std::move(cloud), "Cloud", "group");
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
    QCOMPARE(sources[0].root->ranges().front().payload.zValues.data(),
             sources[0].root->ranges().front().payload.intensity.data());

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
        QVERIFY(sameSpan(restored.root->ranges().front().payload.zValues, original.root->ranges().front().payload.zValues));
        QVERIFY(sameSpan(restored.root->ranges().front().payload.intensity, original.root->ranges().front().payload.intensity));
        QVERIFY(sameSpan(restored.root->pointClouds().front().payload.xyz, original.root->pointClouds().front().payload.xyz));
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
        const auto* const z = reinterpret_cast<const std::uint8_t*>(source.root->ranges().front().payload.zValues.data());
        const auto* const intensity = reinterpret_cast<const std::uint8_t*>(source.root->ranges().front().payload.intensity.data());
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
    RangeFrame range;
    range.width = 3;
    range.height = 2;
    range.lengthUnit = GraphicsLengthUnit::Millimeter;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.xScale = range.yScale = range.zScale = 1.e-6;
    range.xOffset = 100.0;
    range.yOffset = -200.0;
    range.zOffset = 50.0;
    range.zValues = makeSpan<float>({0.0F, 1.0F, 2.0F, 3.0F, 4.0F, 5.0F});
    // The gap checks that each point keeps its own sample.
    range.validMask = makeSpan<std::uint8_t>({1U, 1U, 1U, 0U, 1U, 1U});
    const std::array<int, 5> samples{0, 1, 2, 4, 5};
    const auto checkPoint = [&](const std::size_t point, const std::array<double, 3>& actual) {
        const int sample = samples[point];
        const std::array<double, 3> expected{100.0 + 1.e-6 * (sample % 3), -200.0 + 1.e-6 * (sample / 3), 50.0 + 1.e-6 * sample};
        for (std::size_t axis = 0; axis < 3U; ++axis)
            QVERIFY2(std::abs(actual[axis] - expected[axis]) < 1.e-12,
                     qPrintable(QStringLiteral("point %1 axis %2 off by %3 mm").arg(point).arg(axis).arg(actual[axis] - expected[axis])));
    };
    GraphicsFrameAssembler builder;
    builder.addRange("range", range, "Range");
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
        QCOMPARE(lines.contains("property float Height"), surface);
        const auto first = lines.indexOf("end_header") + 1;
        QVERIFY(first > 0 && lines.size() >= first + 5);
        for (std::size_t point = 0; point < samples.size(); ++point)
        {
            const auto words = lines[first + static_cast<qsizetype>(point)].split(' ');
            QCOMPARE(words.size(), surface ? 4 : 3);
            checkPoint(point, {words[0].toDouble(), words[1].toDouble(), words[2].toDouble()});
            if (surface)
                QCOMPARE(words[3].toFloat(), range.physicalZAt(samples[point]));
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
    shifted.addRange("range", range, "Range");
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
        auto mesh = makeSurface();
        mesh.coordinateUnit = unit;
        mesh.rgb = makeSpan<std::uint8_t>({1, 2, 3, 4, 5, 6, 7, 8, 9});
        mesh.scalars = makeSpan<float>({11.25F, 22.5F, 33.75F});
        mesh.scalarFields.push_back({"Confidence", makeSpan<float>({0.125F, 0.5F, 1.0F}), {}});
        GraphicsFrameAssembler builder;
        builder.addSurface("surface", mesh, "Surface");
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
            const auto& cloud = loaded.frame.pointClouds().front().payload;
            QCOMPARE(cloud.coordinateUnit, unit);
            QVERIFY(sameSpan(cloud.xyz, mesh.xyz));
            QVERIFY(sameSpan(cloud.rgb, mesh.rgb));
            const auto findField = [&](const char* name) {
                return std::find_if(cloud.scalarFields.cbegin(), cloud.scalarFields.cend(),
                                    [name](const auto& field) { return field.name == name; });
            };
            const auto confidence = findField("Confidence");
            QVERIFY(confidence != cloud.scalarFields.cend());
            QVERIFY(sameSpan(confidence->values, mesh.scalarFields.front().values));
            const auto height = findField("Height");
            QVERIFY2(height != cloud.scalarFields.cend(), qPrintable(saved.filePath));
            QVERIFY(sameSpan(height->values, mesh.scalars));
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
        const auto& surface = loadedSurface.frame.surfaces().front().payload;
        QCOMPARE(surface.coordinateUnit, unit);
        QVERIFY(sameSpan(surface.xyz, mesh.xyz));
        QVERIFY(sameSpan(surface.rgb, mesh.rgb));
        QVERIFY(sameSpan(surface.triangles, mesh.triangles));
        QVERIFY(sameSpan(surface.scalars, mesh.scalars));
        QCOMPARE(surface.scalarFields.size(), std::size_t{1});
        QCOMPARE(surface.scalarFields.front().name, std::string("Confidence"));
        QVERIFY(sameSpan(surface.scalarFields.front().values, mesh.scalarFields.front().values));
    }
}

void GraphicsSceneFileLoaderTests::meshPointExportKeepsSeparateHeightMeasurements()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    // A primary measured surface scalar and a named Height field are
    // legitimate independent native measurements. An interchange point array
    // must not silently replace either when both require the same name.
    auto mesh = makeSurface();
    mesh.scalars = makeSpan<float>({11.25F, 22.5F, 33.75F});
    mesh.scalarFields.push_back({"Height", makeSpan<float>({100.0F, 200.0F, 300.0F}), {}});
    GraphicsFrameAssembler builder;
    builder.addSurface("surface", mesh, "Surface");
    const auto frame = std::move(builder).publish().value();
    const auto gfd = GraphicsSceneFileIO::saveGraphicsFrame(frame, directory.filePath("two-heights.gfd"));
    QVERIFY2(gfd.success, qPrintable(gfd.error));
    const auto native = GraphicsSceneFileLoader::load(gfd.filePath, GraphicsFrameContext::local());
    QVERIFY2(native.succeeded(), qPrintable(native.diagnostic));
    QVERIFY(native.frame.hasSurfaceMesh());
    const auto& restored = native.frame.surfaces().front().payload;
    QVERIFY(sameSpan(restored.scalars, mesh.scalars));
    QCOMPARE(restored.scalarFields.size(), std::size_t{1});
    QCOMPARE(restored.scalarFields.front().name, std::string("Height"));
    QVERIFY(sameSpan(restored.scalarFields.front().values, mesh.scalarFields.front().values));

    const QString plyPath = directory.filePath("two-heights.ply");
    const QString vtpPath = directory.filePath("two-heights.vtp");
    const auto ply = GraphicsSceneFileIO::savePly(frame, plyPath, GraphicsDisplayMode::PointCloud3D);
    QVERIFY(!ply.success);
    QVERIFY(ply.error.contains(QStringLiteral("GFD")));
    QVERIFY(!QFile::exists(plyPath));
    const auto vtp = GraphicsSceneFileIO::saveVtp(frame, vtpPath, GraphicsDisplayMode::PointCloud3D);
    QVERIFY(!vtp.success);
    QVERIFY(vtp.error.contains(QStringLiteral("GFD")));
    QVERIFY(!QFile::exists(vtpPath));

    // The same valid source also cannot be represented with both names in
    // direct Surface3D interchange. A successful VTP write must not hide
    // the replacement of the primary measured value by the other field.
    const QString surfacePlyPath = directory.filePath("surface-heights.ply");
    const QString surfaceVtpPath = directory.filePath("surface-heights.vtp");
    const auto surfacePly = GraphicsSceneFileIO::savePly(frame, surfacePlyPath, GraphicsDisplayMode::Surface3D);
    QVERIFY(!surfacePly.success);
    QVERIFY(surfacePly.error.contains(QStringLiteral("GFD")));
    QVERIFY(!QFile::exists(surfacePlyPath));
    const auto surfaceVtp = GraphicsSceneFileIO::saveVtp(frame, surfaceVtpPath, GraphicsDisplayMode::Surface3D);
    if (surfaceVtp.success)
    {
        const auto reopened = GraphicsSceneFileLoader::load(surfaceVtp.filePath, GraphicsFrameContext::local());
        QVERIFY2(reopened.succeeded(), qPrintable(reopened.diagnostic));
        QVERIFY(reopened.frame.hasSurfaceMesh());
        const auto& surface = reopened.frame.surfaces().front().payload;
        QVERIFY(!surface.scalars.empty());
        qInfo() << "Unexpected successful two-Height VTP: reopened primary values"
                << toVector(surface.scalars) << "source primary values" << toVector(mesh.scalars)
                << "reopened named fields" << surface.scalarFields.size();
    }
    QVERIFY(!surfaceVtp.success);
    QVERIFY(surfaceVtp.error.contains(QStringLiteral("GFD")));
    QVERIFY(!QFile::exists(surfaceVtpPath));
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
    calibratedRange.zScale = 0.5;
    calibratedRange.zOffset = 10.0;
    GraphicsFrameAssembler rangeBuilder;
    rangeBuilder.addRange("range", calibratedRange, "Range");
    const GraphicsFrame rangeFrame = std::move(rangeBuilder).publish().value();
    const auto vti = GraphicsSceneFileIO::saveVti(
        rangeFrame, directory.filePath(QStringLiteral("range.vti")));
    QVERIFY2(vti.success, qPrintable(vti.error));
    const auto loadedVti = GraphicsSceneFileLoader::load(vti.filePath, GraphicsFrameContext::local());
    QVERIFY(loadedVti.succeeded());
    QCOMPARE(loadedVti.kind, GraphicsSceneFileKind::DepthRaster);
    QVERIFY(loadedVti.frame.hasRangeFrame());
    const auto& restoredRange = loadedVti.frame.firstRange()->payload;
    QCOMPARE(restoredRange.lengthUnit, calibratedRange.lengthUnit);
    QCOMPARE(restoredRange.xScale, calibratedRange.xScale);
    QCOMPARE(restoredRange.yScale, calibratedRange.yScale);
    QCOMPARE(restoredRange.xOffset, calibratedRange.xOffset);
    QCOMPARE(restoredRange.yOffset, calibratedRange.yOffset);
    QCOMPARE(restoredRange.zScale, calibratedRange.zScale);
    QCOMPARE(restoredRange.zOffset, calibratedRange.zOffset);
    QVERIFY(sameSpan(restoredRange.zValues, calibratedRange.zValues));

    const auto vts = GraphicsSceneFileIO::saveVts(
        rangeFrame, directory.filePath(QStringLiteral("range.vts")));
    QVERIFY2(vts.success, qPrintable(vts.error));
    const auto loadedVts = GraphicsSceneFileLoader::load(vts.filePath, GraphicsFrameContext::local());
    QVERIFY(loadedVts.succeeded());
    QVERIFY(loadedVts.frame.hasRangeFrame());

    GraphicsFrameAssembler pointBuilder;
    pointBuilder.addPointCloud("point-cloud", makePointCloud(), "Point Cloud");
    const GraphicsFrame pointFrame = std::move(pointBuilder).publish().value();
    const auto vtpPoint = GraphicsSceneFileIO::saveVtp(
        pointFrame, directory.filePath(QStringLiteral("points.vtp")),
        GraphicsDisplayMode::PointCloud3D);
    QVERIFY2(vtpPoint.success, qPrintable(vtpPoint.error));
    const auto loadedPoint = GraphicsSceneFileLoader::load(vtpPoint.filePath, GraphicsFrameContext::local());
    QVERIFY(loadedPoint.succeeded());
    QCOMPARE(loadedPoint.kind, GraphicsSceneFileKind::PointCloud);
    QVERIFY(loadedPoint.frame.hasPointCloud());
    QVERIFY(sameSpan(loadedPoint.frame.pointClouds().front().payload.xyz, pointFrame.pointClouds().front().payload.xyz));

    const auto plyPoint = GraphicsSceneFileIO::savePly(
        pointFrame, directory.filePath(QStringLiteral("points.ply")),
        GraphicsDisplayMode::PointCloud3D);
    QVERIFY2(plyPoint.success, qPrintable(plyPoint.error));
    const auto loadedPlyPoint = GraphicsSceneFileLoader::load(plyPoint.filePath, GraphicsFrameContext::local());
    QVERIFY(loadedPlyPoint.succeeded());
    QCOMPARE(loadedPlyPoint.kind, GraphicsSceneFileKind::PointCloud);
    QVERIFY(loadedPlyPoint.frame.hasPointCloud());
    QVERIFY(sameSpan(loadedPlyPoint.frame.pointClouds().front().payload.xyz, pointFrame.pointClouds().front().payload.xyz));

    GraphicsFrameAssembler surfaceBuilder;
    surfaceBuilder.addSurface("surface", makeSurface(), "Surface");
    const GraphicsFrame surfaceFrame = std::move(surfaceBuilder).publish().value();
    const auto vtpSurface = GraphicsSceneFileIO::saveVtp(
        surfaceFrame, directory.filePath(QStringLiteral("surface.vtp")),
        GraphicsDisplayMode::Surface3D);
    QVERIFY2(vtpSurface.success, qPrintable(vtpSurface.error));
    const auto loadedSurface = GraphicsSceneFileLoader::load(vtpSurface.filePath, GraphicsFrameContext::local());
    QVERIFY(loadedSurface.succeeded());
    QCOMPARE(loadedSurface.kind, GraphicsSceneFileKind::SurfaceMesh);
    QVERIFY(loadedSurface.frame.hasSurfaceMesh());
    QVERIFY(sameSpan(loadedSurface.frame.surfaces().front().payload.xyz, surfaceFrame.surfaces().front().payload.xyz));
    QVERIFY(sameSpan(loadedSurface.frame.surfaces().front().payload.triangles, surfaceFrame.surfaces().front().payload.triangles));

    const auto plySurface = GraphicsSceneFileIO::savePly(
        surfaceFrame, directory.filePath(QStringLiteral("surface.ply")),
        GraphicsDisplayMode::Surface3D);
    QVERIFY2(plySurface.success, qPrintable(plySurface.error));
    const auto loadedPlySurface = GraphicsSceneFileLoader::load(plySurface.filePath, GraphicsFrameContext::local());
    QVERIFY(loadedPlySurface.succeeded());
    QCOMPARE(loadedPlySurface.kind, GraphicsSceneFileKind::SurfaceMesh);
    QVERIFY(loadedPlySurface.frame.hasSurfaceMesh());
    QVERIFY(sameSpan(loadedPlySurface.frame.surfaces().front().payload.xyz, surfaceFrame.surfaces().front().payload.xyz));
    QVERIFY(sameSpan(loadedPlySurface.frame.surfaces().front().payload.triangles, surfaceFrame.surfaces().front().payload.triangles));

    const auto noGeometry = GraphicsSceneFileIO::saveVtp(
        GraphicsFrame{}, directory.filePath(QStringLiteral("empty.vtp")));
    QVERIFY(!noGeometry.success);
}

// W1.6: PLY and VTP select the same display-mode geometry. Before this, PLY
// always preferred a surface even when PointCloud3D showed the point cloud.
void GraphicsSceneFileLoaderTests::plyAndVtpExportSameDisplayGeometry()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    GraphicsFrameAssembler frameBuilder;
    frameBuilder.addPointCloud("point-cloud", makePointCloud(), "Point Cloud");
    frameBuilder.addSurface("surface", makeSurface(), "Surface");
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
            QVERIFY(sameSpan(loadedPly.frame.pointClouds().front().payload.xyz, makePointCloud().xyz));
            QVERIFY(sameSpan(loadedVtp.frame.pointClouds().front().payload.xyz, makePointCloud().xyz));
        }
        else
        {
            QCOMPARE(loadedPly.kind, GraphicsSceneFileKind::SurfaceMesh);
            QVERIFY(sameSpan(loadedPly.frame.surfaces().front().payload.xyz, makeSurface().xyz));
            QVERIFY(sameSpan(loadedPly.frame.surfaces().front().payload.triangles, makeSurface().triangles));
            QVERIFY(sameSpan(loadedVtp.frame.surfaces().front().payload.triangles, makeSurface().triangles));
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
    RangeFrame range;
    range.width = 3;
    range.height = 2;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.lengthUnit = GraphicsLengthUnit::Micrometer;
    range.xOffset = 1000.0;
    range.yOffset = -500.0;
    range.xScale = 250.0;
    range.yScale = 500.0;
    range.zOffset = 1000.0;
    range.zScale = 125.0;
    range.zValues = makeSpan<float>({2, 4, 6, 8, 10, 12});
    range.validMask = makeSpan<std::uint8_t>({1, 1, 1, 0, 1, 1});
    range.rgb = makeSpan<std::uint8_t>({1, 11, 21, 2, 12, 22, 3, 13, 23,
                                        4, 14, 24, 5, 15, 25, 6, 16, 26});
    range.intensity = makeSpan<float>({10.25F, 20.5F, 30.75F, 40.F, 50.125F, 60.5F});
    range.intensityValidMask = makeSpan<std::uint8_t>({1, 0, 1, 1, 1, 1});
    range.intensityField = {"reflectance", "Reflectance", "count", MeasurementValueDomain::Native,
                            MeasurementSampleKind::GridSample, 16};
    range.confidence = makeSpan<float>({0.125F, 0.25F, 0.375F, 0.5F, 0.625F, 0.75F});
    range.confidenceValidMask = makeSpan<std::uint8_t>({1, 1, 1, 1, 0, 1});
    range.confidenceField = {"confidence", "Quality", "", MeasurementValueDomain::Decoded,
                             MeasurementSampleKind::GridSample, 8};

    GraphicsFrameAssembler builder;
    builder.addRange("range", range, "Range");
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
    const auto checkFields = [&](const std::vector<ScalarField>& fields, const bool descriptors) {
        QCOMPARE(fields.size(), std::size_t(2));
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
    const auto checkGeometry = [&](const auto& data) {
        QCOMPARE(data.coordinateUnit, GraphicsLengthUnit::Millimeter);
        QCOMPARE(toVector(data.xyz), (std::vector<float>{
            1, -0.5F, 1.25F, 1.25F, -0.5F, 1.5F, 1.5F, -0.5F, 1.75F,
            1.25F, 0, 2.25F, 1.5F, 0, 2.5F}));
        QCOMPARE(toVector(data.rgb), (std::vector<std::uint8_t>{
            1, 11, 21, 2, 12, 22, 3, 13, 23, 5, 15, 25, 6, 16, 26}));
    };
    const auto checkSurface = [&](const SurfaceMeshData& data, const bool descriptors) {
        checkGeometry(data);
        QCOMPARE(toVector(data.triangles), (std::vector<std::uint32_t>{0, 1, 3, 1, 2, 4, 1, 4, 3}));
        QCOMPARE(toVector(data.scalars), (std::vector<float>{1.25F, 1.5F, 1.75F, 2.25F, 2.5F}));
        checkFields(data.scalarFields, descriptors);
    };

    if (route == QStringLiteral("materialized"))
    {
        GraphicsFrameAssembler output;
        const auto cloud = RangeFrameGeometryBuilder::buildPointCloud(output, rangeHandle);
        QVERIFY(cloud);
        checkGeometry(cloud.value());
        checkFields(cloud.value().scalarFields, true);
        const auto mesh = RangeFrameGeometryBuilder::buildSurfaceMesh(output, rangeHandle);
        QVERIFY(mesh);
        checkSurface(mesh.value(), true);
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
        const auto& restored = loaded.frame.firstRange()->payload;
        QCOMPARE(restored.lengthUnit, range.lengthUnit);
        QCOMPARE(restored.xScale, range.xScale);
        QCOMPARE(restored.yScale, range.yScale);
        QCOMPARE(restored.zScale, range.zScale);
        QCOMPARE(restored.xOffset, range.xOffset);
        QCOMPARE(restored.yOffset, range.yOffset);
        QCOMPARE(restored.zOffset, range.zOffset);
        QVERIFY(sameSpan(restored.zValues, range.zValues));
        QVERIFY(sameSpan(restored.rgb, range.rgb));
        QVERIFY(sameSpan(restored.validMask, range.validMask));
        QVERIFY(sameSpan(restored.intensity, range.intensity));
        QVERIFY(sameSpan(restored.intensityValidMask, range.intensityValidMask));
        QVERIFY(sameSpan(restored.confidence, range.confidence));
        QVERIFY(sameSpan(restored.confidenceValidMask, range.confidenceValidMask));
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
        checkSurface(loaded.frame.firstSurface()->payload, false);
    }
    else
    {
        QCOMPARE(loaded.kind, GraphicsSceneFileKind::PointCloud);
        QVERIFY(loaded.frame.firstPointCloud());
        const auto& cloud = loaded.frame.firstPointCloud()->payload;
        checkGeometry(cloud);
        checkFields(cloud.scalarFields, false);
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
    RangeFrame range = makeRange();
    range.intensity = makeSpan<float>({1.25F, 2.5F, 3.75F, 5.0F});
    range.confidence = makeSpan<float>({0.1F, 0.2F, 0.3F, 0.4F});
    if (sparse) range.validMask = makeSpan<std::uint8_t>({1U, 0U, 0U, 0U});
    const GraphicsRangeHandle rangeHandle = publishedRange(range);
    GraphicsFrameAssembler rangeGeomBuilder(GraphicsFrameContext::local());
    const auto mesh = RangeFrameGeometryBuilder::buildSurfaceMesh(rangeGeomBuilder, rangeHandle);
    QCOMPARE(mesh.hasValue(), !sparse);
    const PointCloudData points = RangeFrameGeometryBuilder::buildPointCloud(rangeGeomBuilder, rangeHandle).value();
    QVERIFY(points.isValid());
    GraphicsFrameAssembler frameBuilder;
    frameBuilder.addRange("range", range, "Range");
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
        QVERIFY(sameSpan(loaded.frame.surfaces().front().payload.xyz, mesh.value().xyz));
        QVERIFY(sameSpan(loaded.frame.surfaces().front().payload.triangles, mesh.value().triangles));
        QVERIFY(sameSpan(loaded.frame.surfaces().front().payload.scalars, mesh.value().scalars));
    }
    else
    {
        QCOMPARE(loaded.kind, GraphicsSceneFileKind::PointCloud);
        const auto& cloud = loaded.frame.pointClouds().front().payload;
        QVERIFY(sameSpan(cloud.xyz, points.xyz));
        QCOMPARE(cloud.scalarFields.size(), points.scalarFields.size());
        for (std::size_t index = 0; index < points.scalarFields.size(); ++index)
        {
            QCOMPARE(cloud.scalarFields[index].name, points.scalarFields[index].name);
            QVERIFY(sameSpan(cloud.scalarFields[index].values, points.scalarFields[index].values));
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
    RangeFrame range = makeRange();
    range.rgb = makeSpan<std::uint8_t>({10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110, 120});
    range.intensity = makeSpan<float>({1.25F, 2.5F, 3.75F, 5.0F});
    range.confidence = makeSpan<float>({0.1F, 0.2F, 0.3F, 0.4F});
    range.intensityValidMask = makeSpan<std::uint8_t>({1U, 1U, 1U, 0U});
    if (sparse) range.validMask = makeSpan<std::uint8_t>({1U, 0U, 0U, 1U});
    const GraphicsRangeHandle rangeHandle = publishedRange(range);
    GraphicsFrameAssembler rangeGeomBuilder(GraphicsFrameContext::local());
    const auto mesh = RangeFrameGeometryBuilder::buildSurfaceMesh(rangeGeomBuilder, rangeHandle);
    QCOMPARE(mesh.hasValue(), !sparse);
    const PointCloudData points = RangeFrameGeometryBuilder::buildPointCloud(rangeGeomBuilder, rangeHandle).value();
    QVERIFY(points.isValid());
    GraphicsFrameAssembler frameBuilder;
    frameBuilder.addRange("range", range, "Range");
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
        const auto& actual = loaded.frame.surfaces().front().payload;
        QVERIFY(sameSpan(actual.xyz, mesh.value().xyz));
        QVERIFY(sameSpan(actual.triangles, mesh.value().triangles));
        QVERIFY(sameSpan(actual.rgb, mesh.value().rgb));
    }
    else
    {
        QCOMPARE(loaded.kind, GraphicsSceneFileKind::PointCloud);
        const auto& actual = loaded.frame.pointClouds().front().payload;
        QVERIFY(sameSpan(actual.xyz, points.xyz));
        QVERIFY(sameSpan(actual.rgb, points.rgb));
        QCOMPARE(actual.scalarFields.size(), points.scalarFields.size());
        for (std::size_t field = 0; field < points.scalarFields.size(); ++field)
        {
            QCOMPARE(actual.scalarFields[field].name, points.scalarFields[field].name);
            const auto& expected = points.scalarFields[field].values;
            const auto& values = actual.scalarFields[field].values;
            QCOMPARE(values.size(), expected.size());
            for (std::size_t sample = 0; sample < expected.size(); ++sample)
                if (std::isnan(expected[sample])) QVERIFY(std::isnan(values[sample]));
                else QCOMPARE(values[sample], expected[sample]);
        }
    }
}

void GraphicsSceneFileLoaderTests::geometryExportsRejectRangeWithoutFinitePoints()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    RangeFrame range = makeRange();
    range.validMask = makeSpan<std::uint8_t>({0U, 0U, 0U, 0U});
    GraphicsFrameAssembler frameBuilder;
    frameBuilder.addRange("range", range, "Range");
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
    QCOMPARE(image.payload.pixelFormat,GraphicsImagePixelFormat::Mono32Float);
    QCOMPARE(graphicsImageScalarAt(image.payload,0,0),-199.875);
    QVERIFY(std::isnan(graphicsImageScalarAt(image.payload,2,0)));
    const auto scene=GraphicsSceneFileLoader::load(path, GraphicsFrameContext::local());
    QVERIFY(scene.succeeded()); QCOMPARE(scene.frame.images().size(),std::size_t(2)); QVERIFY(scene.frame.ranges().empty());
    for(std::size_t i=0;i<2;++i) QCOMPARE(QByteArray(reinterpret_cast<const char*>(scene.frame.images()[i].payload.data()),16),QByteArray(reinterpret_cast<const char*>(loaded.frame.images()[i].payload.data()),16));
    QVERIFY(GraphicsInputFileLoader::loadImage(path).isNull()); // A singular compatibility view cannot discard a page.
    AnalysisRequest request; request.mode=AnalysisMode::Histogram; request.region.shape=AnalysisRegionShape::Rectangle;
    request.region.center=QPointF(1.5,0.0); request.region.width=4; request.region.height=1;
    const auto histogram=AnalysisCalculator::fromGraphicsImage(image.payload,request);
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
        QCOMPARE(loaded.frame.images()[0].payload.pixelFormat,GraphicsImagePixelFormat::Mono32);
        QCOMPARE(loaded.frame.images()[1].payload.pixelFormat,GraphicsImagePixelFormat::Mono32Signed);
        QCOMPARE(graphicsImageScalarAt(loaded.frame.images()[0].payload,1,0),16777217.0);
        QCOMPARE(graphicsImageScalarAt(loaded.frame.images()[0].payload,3,0),4294967295.0);
        QCOMPARE(graphicsImageScalarAt(loaded.frame.images()[1].payload,0,0),-2147483648.0);
        QCOMPARE(graphicsImageScalarAt(loaded.frame.images()[1].payload,3,0),2147483647.0);
    }
    const QString path=directory.filePath("flipped.tif"); QVERIFY(writeScalarTiff(path,{u},{32},{1},2));
    const auto flipped=GraphicsInputFileLoader::loadFrame(path, GraphicsFrameContext::local()); QVERIFY(flipped.succeeded());
    QCOMPARE(graphicsImageScalarAt(flipped.frame.images()[0].payload,0,0),4294967295.0);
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
    const auto& straightPayload = straight.sources[0].root->images().front().payload;
    const auto& associatedPayload = associated.sources[0].root->images().front().payload;
    const auto pixelFormat = wide ? GraphicsImagePixelFormat::RGBA64 : GraphicsImagePixelFormat::RGBA32;
    QCOMPARE(straightPayload.pixelFormat, pixelFormat);
    QCOMPARE(associatedPayload.pixelFormat, pixelFormat);
    const auto composite = [](const GraphicsImage& image) {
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
    const auto straightDisplay = composite(straightPayload);
    const auto associatedDisplay = composite(associatedPayload);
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
    if (gray) {
        QCOMPARE(straightPayload.bitsPerPixel, 32);
        QCOMPARE(associatedPayload.bitsPerPixel, 32);
        QCOMPARE(straightPayload.stride, 12);
        QCOMPARE(associatedPayload.stride, 12);
        const std::array<uint8_t, 12> straightBytes{204, 204, 204, 85, 93, 93, 93, 255, 57, 57, 57, 0};
        const std::array<uint8_t, 12> associatedBytes{204, 204, 204, 85, 93, 93, 93, 255, 0, 0, 0, 0};
        QCOMPARE(straightPayload.pixels.size(), straightBytes.size());
        QCOMPARE(associatedPayload.pixels.size(), associatedBytes.size());
        QVERIFY(std::equal(straightBytes.begin(), straightBytes.end(), straightPayload.pixels.data()));
        QVERIFY(std::equal(associatedBytes.begin(), associatedBytes.end(), associatedPayload.pixels.data()));
        for (const auto* source : {&straightPayload, &associatedPayload}) {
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
    const auto& source = opened.sources.front().root->images().front().payload;
    QCOMPARE(source.pixelFormat, wide ? (alpha ? GraphicsImagePixelFormat::RGBA64 : GraphicsImagePixelFormat::RGB48)
                                      : (alpha ? GraphicsImagePixelFormat::RGBA32 : GraphicsImagePixelFormat::RGB24));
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

void GraphicsSceneFileLoaderTests::tiffMiniswhitePolarityIsNormalizedAtDecode()
{
    // TIFF PHOTOMETRIC_MINISWHITE (0) means sample 0 is white; GE frames are min-is-black
    // (larger is brighter), so an unsigned mono page loads as maximum-sample, independently
    // of strips/tiles, orientation and page. Signed/float pages keep their samples.
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const auto bytesOf=[](const GraphicsImage& image){
        return QByteArray(reinterpret_cast<const char*>(image.data()),image.stride*image.height); };
    const auto load=[](const QString& path){ return GraphicsInputFileLoader::loadFrame(path,GraphicsFrameContext::local()); };

    const QString strip8=directory.filePath(QStringLiteral("white8.tif"));
    QVERIFY(writeScalarTiff(strip8,{sampleBytes<std::uint8_t>({0,10,200,255})},{8},{1},1,false,{0}));
    auto loaded=load(strip8); QVERIFY2(loaded.succeeded(),qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.frame.images().front().payload.pixelFormat,GraphicsImagePixelFormat::Mono8);
    QCOMPARE(bytesOf(loaded.frame.images().front().payload),sampleBytes<std::uint8_t>({255,245,55,0}));

    const QString strip16=directory.filePath(QStringLiteral("white16.tif"));
    QVERIFY(writeScalarTiff(strip16,{sampleBytes<std::uint16_t>({0,1000,32768,65535})},{16},{1},1,false,{0}));
    loaded=load(strip16); QVERIFY2(loaded.succeeded(),qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.frame.images().front().payload.pixelFormat,GraphicsImagePixelFormat::Mono16);
    QCOMPARE(bytesOf(loaded.frame.images().front().payload),sampleBytes<std::uint16_t>({65535,64535,32767,0}));

    const QString strip32=directory.filePath(QStringLiteral("white32.tif"));
    QVERIFY(writeScalarTiff(strip32,{sampleBytes<std::uint32_t>({0U,16777217U,400000000U,4294967295U})},{32},{1},1,false,{0}));
    loaded=load(strip32); QVERIFY2(loaded.succeeded(),qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.frame.images().front().payload.pixelFormat,GraphicsImagePixelFormat::Mono32);
    QCOMPARE(bytesOf(loaded.frame.images().front().payload),sampleBytes<std::uint32_t>({4294967295U,4278190078U,3894967295U,0U}));

    // Orientation 2 mirrors columns; polarity normalization applies to the sample either way.
    const QString flipped=directory.filePath(QStringLiteral("white-flipped.tif"));
    QVERIFY(writeScalarTiff(flipped,{sampleBytes<std::uint8_t>({0,10,200,255})},{8},{1},2,false,{0}));
    loaded=load(flipped); QVERIFY2(loaded.succeeded(),qPrintable(loaded.diagnostic));
    QCOMPARE(bytesOf(loaded.frame.images().front().payload),sampleBytes<std::uint8_t>({0,55,245,255}));

    // 4x2 image in 2x2 tiles: rows [0,10,200,255] / [30,40,50,60].
    const QString tiled=directory.filePath(QStringLiteral("white-tiled.tif"));
    QVERIFY(writeTiledScalarTiff(tiled,sampleBytes<std::uint8_t>({0,10,30,40,200,255,50,60}),8,1,0,4,2,2,2));
    loaded=load(tiled); QVERIFY2(loaded.succeeded(),qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.frame.images().front().payload.width,4);
    QCOMPARE(loaded.frame.images().front().payload.height,2);
    QCOMPARE(bytesOf(loaded.frame.images().front().payload),sampleBytes<std::uint8_t>({255,245,55,0,225,215,205,195}));

    // The same stored samples in a mixed file: only the MINISWHITE page is normalized.
    const auto shared=sampleBytes<std::uint8_t>({0,10,200,255});
    const QString mixed=directory.filePath(QStringLiteral("mixed.tif"));
    QVERIFY(writeScalarTiff(mixed,{shared,shared},{8,8},{1,1},1,false,{0,1}));
    loaded=load(mixed); QVERIFY2(loaded.succeeded(),qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.frame.images().size(),std::size_t(2));
    QCOMPARE(bytesOf(loaded.frame.images()[0].payload),sampleBytes<std::uint8_t>({255,245,55,0}));
    QCOMPARE(bytesOf(loaded.frame.images()[1].payload),shared);

    // Float and signed MINISWHITE pages have no white point and keep their samples.
    const auto floats=sampleBytes<float>({-3.5F,0.0F,2.5F,1.0e30F});
    const auto signedSamples=sampleBytes<std::int32_t>({-5,0,7,-2147483647-1});
    const QString wide=directory.filePath(QStringLiteral("white-wide.tif"));
    QVERIFY(writeScalarTiff(wide,{floats,signedSamples},{32,32},{3,2},1,false,{0,0}));
    loaded=load(wide); QVERIFY2(loaded.succeeded(),qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.frame.images().size(),std::size_t(2));
    QCOMPARE(bytesOf(loaded.frame.images()[0].payload),floats);
    QCOMPARE(bytesOf(loaded.frame.images()[1].payload),signedSamples);
}

void GraphicsSceneFileLoaderTests::unsupportedOrBrokenPageRejectsTheEntireFile()
{
    QTemporaryDir directory; const QString path=directory.filePath("unsupported.tif");
    QVERIFY(writeScalarTiff(path,{sampleBytes<float>({1,2,3,4}),sampleBytes<double>({1,2,3,4})},{32,64},{3,3}));
    auto result=GraphicsInputFileLoader::loadFrame(path, GraphicsFrameContext::local());
    QVERIFY(!result.succeeded()); QVERIFY(result.frame.images().empty()); QVERIFY(result.diagnostic.contains("page 2")); QVERIFY(result.diagnostic.contains("64"));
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
    const auto& image=loaded.frame.images()[0].payload; QImage buffer;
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
    RangeFrame range; range.width=2; range.height=1; range.zValues=makeSpan<float>({1,std::numeric_limits<float>::quiet_NaN()});
    QVERIFY(range.rangeSampleIsValid(0)); QVERIFY(!range.rangeSampleIsValid(1)); range.validMask=makeSpan<std::uint8_t>({1,1}); QVERIFY(!range.rangeSampleIsValid(1));
}

void GraphicsSceneFileLoaderTests::nativeTiffAndFrameRoundTripsKeepFloatBits()
{
    QTemporaryDir directory; const QString path=directory.filePath("source.tif");
    QVERIFY(writeScalarTiff(path,{sampleBytes<float>({-10,1.0e30F,std::numeric_limits<float>::quiet_NaN(),-0.0F}),sampleBytes<float>({1,2,3,4})},{32,32},{3,3}));
    const auto source=GraphicsInputFileLoader::loadFrame(path, GraphicsFrameContext::local()); QVERIFY(source.succeeded());
    const auto saved=GraphicsImageFileWriter::saveImage(source.frame.images()[0].payload,directory.filePath(QString::fromUtf8("원본.tif")));
    QVERIFY2(saved.success,qPrintable(saved.error)); const auto reread=GraphicsInputFileLoader::loadFrame(saved.filePath, GraphicsFrameContext::local()); QVERIFY(reread.succeeded());
    QCOMPARE(QByteArray(reinterpret_cast<const char*>(reread.frame.images()[0].payload.data()),16),QByteArray(reinterpret_cast<const char*>(source.frame.images()[0].payload.data()),16));
    QVERIFY(!GraphicsImageFileWriter::saveImage(source.frame.images()[0].payload,directory.filePath("bad.png")).success);
    const auto frameSave=GraphicsSceneFileIO::saveGraphicsFrame(source.frame,directory.filePath("stack.gfd")); QVERIFY(frameSave.success);
    const auto frameRead=GraphicsSceneFileIO::loadGraphicsFrame(frameSave.filePath, GraphicsFrameContext::local()); QVERIFY(frameRead.succeeded()); QCOMPARE(frameRead.frame.images().size(),std::size_t(2));
    QCOMPARE(frameRead.frame.images()[0].payload.pixelFormat,GraphicsImagePixelFormat::Mono32Float);
    QCOMPARE(frameRead.frame.images()[0].descriptor.groupId,source.frame.images()[0].descriptor.groupId);
    QCOMPARE(QByteArray(reinterpret_cast<const char*>(frameRead.frame.images()[0].payload.data()),16),QByteArray(reinterpret_cast<const char*>(source.frame.images()[0].payload.data()),16));
}

void GraphicsSceneFileLoaderTests::bayerFullFrameFastPathMatchesReferencePixels()
{
    const auto makeImage = [](const GraphicsImagePixelFormat format, const int width,
                              const int height, const int seed)
    {
        auto bytes = std::make_shared<std::vector<std::uint8_t>>(
            static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
        for (int y = 0; y < height; ++y)
        {
            for (int x = 0; x < width; ++x)
            {
                (*bytes)[static_cast<std::size_t>(y) * width + x] =
                    static_cast<std::uint8_t>((x * 17 + y * 31 + seed) & 0xFF);
            }
        }
        GraphicsFrameAssembler builder;
        GraphicsImage image;
        image.pixels = builder.borrow<std::uint8_t>(bytes, bytes->data(), bytes->size(), GraphicsBorrow::Immutable).value();
        image.width = width;
        image.height = height;
        image.stride = width;
        image.bitsPerPixel = 8;
        image.pixelFormat = format;
        image.packing = GraphicsImagePacking::Packed;
        image.frameSequence = 1;
        return image;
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
    const auto referenceBayer = [](const GraphicsImage& image)
    {
        const auto pattern = NativePixelDecoding::bayerPatternFor(
            graphicsImagePixelFormatInfo(image.pixelFormat).cfa);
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
        GraphicsImagePixelFormat format;
        int width;
        int height;
        std::uint64_t expected;
    };
    const Case cases[] = {
        {GraphicsImagePixelFormat::BayerRG8, 7, 5, 0xD1D182FD7DBE3CEBULL},
        {GraphicsImagePixelFormat::BayerRG8, 16, 8, 0xEAA77803BFAF57E3ULL},
        {GraphicsImagePixelFormat::BayerRG8, 31, 17, 0x55BBCCA2649958E8ULL},
        {GraphicsImagePixelFormat::BayerRG8, 64, 64, 0xB85FF6996CB02A76ULL},
        {GraphicsImagePixelFormat::BayerGR8, 7, 5, 0x8DFA82567CA98349ULL},
        {GraphicsImagePixelFormat::BayerGR8, 16, 8, 0xE9E5F239F49B9680ULL},
        {GraphicsImagePixelFormat::BayerGR8, 31, 17, 0x49779C4DD6A87C70ULL},
        {GraphicsImagePixelFormat::BayerGR8, 64, 64, 0xA56ADCCE09CC6532ULL},
        {GraphicsImagePixelFormat::BayerGB8, 7, 5, 0x5491C8F92711694DULL},
        {GraphicsImagePixelFormat::BayerGB8, 16, 8, 0xF3C634B669FEF600ULL},
        {GraphicsImagePixelFormat::BayerGB8, 31, 17, 0xA134A71771E64706ULL},
        {GraphicsImagePixelFormat::BayerGB8, 64, 64, 0xBEEB687C6AFCFCA8ULL},
        {GraphicsImagePixelFormat::BayerBG8, 7, 5, 0x6E3C30A8B371C257ULL},
        {GraphicsImagePixelFormat::BayerBG8, 16, 8, 0xB0A43428BA3C21CAULL},
        {GraphicsImagePixelFormat::BayerBG8, 31, 17, 0xD3636BBFE282CB82ULL},
        {GraphicsImagePixelFormat::BayerBG8, 64, 64, 0xC55A8F0B727ED6F3ULL},
    };
    int seed = 1;
    for (const auto& item : cases)
    {
        const GraphicsImage image = makeImage(item.format, item.width, item.height, seed++);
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

    const GraphicsImagePixelFormat formats[] = {
        GraphicsImagePixelFormat::BayerRG8,
        GraphicsImagePixelFormat::BayerGR8,
        GraphicsImagePixelFormat::BayerGB8,
        GraphicsImagePixelFormat::BayerBG8,
    };
    const std::pair<int, int> boundarySizes[] = {
        {1, 1}, {2, 2}, {1, 5}, {2, 1}, {3, 2}, {2, 5}, {5, 2},
    };
    for (const auto format : formats)
    {
        for (const auto& size : boundarySizes)
        {
            const GraphicsImage image = makeImage(format, size.first, size.second, seed++);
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
        const GraphicsImage image =
            makeImage(GraphicsImagePixelFormat::BayerRG8, 64, 64, seed);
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
    struct FormatBits
    {
        GraphicsImagePixelFormat format;
        int bits;
    };
    const FormatBits formats[] = {
        {GraphicsImagePixelFormat::Mono10, 10},
        {GraphicsImagePixelFormat::Mono12, 12},
        {GraphicsImagePixelFormat::Mono14, 14},
    };
    const auto packedRowBytes = [](const int width, const int bits)
    {
        return (static_cast<std::size_t>(width) * static_cast<std::size_t>(bits) + 7U) / 8U;
    };
    const auto makeImage = [&](const GraphicsImagePixelFormat format, const int bits,
                               const int width, const int height, const std::size_t stride,
                               const GraphicsImagePacking alignment, const int seed)
    {
        auto bytes = std::make_shared<std::vector<std::uint8_t>>(
            stride * static_cast<std::size_t>(height));
        std::uint32_t state = static_cast<std::uint32_t>(seed) * 2654435761U + 1U;
        for (auto& byte : *bytes)
        {
            state = state * 1664525U + 1013904223U;
            byte = static_cast<std::uint8_t>(state >> 16);
        }
        GraphicsFrameAssembler builder;
        GraphicsImage image;
        image.pixels = builder.borrow<std::uint8_t>(
            bytes, bytes->data(), bytes->size(), GraphicsBorrow::Immutable).value();
        image.width = width;
        image.height = height;
        image.stride = static_cast<int>(stride);
        image.bitsPerPixel = bits;
        image.pixelFormat = format;
        image.packing = alignment;
        image.frameSequence = 1;
        return image;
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
    const auto referencePixels = [&](const GraphicsImage& image, const int bits,
                                     const int outputWidth, const int outputHeight)
    {
        QImage expected(outputWidth, outputHeight, QImage::Format_Grayscale16);
        for (int y = 0; y < outputHeight; ++y)
        {
            const int sourceY = outputHeight == image.height
                ? y
                : sourceCoordinate(y, outputHeight, image.height);
            const auto* row =
                image.data() + static_cast<std::size_t>(sourceY) * image.stride;
            auto* output = reinterpret_cast<quint16*>(expected.scanLine(y));
            for (int x = 0; x < outputWidth; ++x)
            {
                const int sourceX = outputWidth == image.width
                    ? x
                    : sourceCoordinate(x, outputWidth, image.width);
                output[x] = static_cast<quint16>(NativePixelDecoding::readComponent(
                    row, sourceX, bits, image.packing));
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
    const auto convert = [](const GraphicsImage& image)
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
                    const GraphicsImage image = makeImage(
                        item.format, item.bits, width, height, stride,
                        GraphicsImagePacking::Packed, seed++);
                    QVERIFY2(image.isValid(),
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

    const GraphicsImagePacking wordAlignments[] = {
        GraphicsImagePacking::LowBits,
        GraphicsImagePacking::HighBits};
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
                        const GraphicsImage image = makeImage(
                            item.format, item.bits, width, height, stride,
                            alignment, seed++);
                        QVERIFY2(image.isValid(),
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

    for (const auto& item : formats)
    {
        if (!GraphicsImageValidation::supportsPacking(item.format, GraphicsImagePacking::PackedPairs))
            continue;
        for (const int width : packedWidths)
        {
            const auto rowBytes = GraphicsImageValidation::minimumRowBytes(
                item.format, GraphicsImagePacking::PackedPairs, width);
            for (const std::size_t stride : {rowBytes, rowBytes + 5U})
            {
                const GraphicsImage image = makeImage(
                    item.format, item.bits, width, 3, stride, GraphicsImagePacking::PackedPairs, seed++);
                QVERIFY(image.isValid());
                QVERIFY2(comparePixels(convert(image), referencePixels(image, item.bits, width, 3)),
                         qPrintable(QStringLiteral("paired %1 width %2").arg(item.bits).arg(width)));
            }
        }
    }

    for (const auto& item : formats)
    {
        for (const auto& size : std::array<std::pair<int, int>, 2>{
                 {{41, 17}, {1023, 300}}})
        {
            const GraphicsImage image = makeImage(
                item.format, item.bits, size.first, 4,
                packedRowBytes(size.first, item.bits),
                GraphicsImagePacking::Packed, seed++);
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
    const GraphicsImage keptSource = makeImage(
        GraphicsImagePixelFormat::Mono12, 12, 64, 64,
        packedRowBytes(64, 12), GraphicsImagePacking::Packed, 99);
    const GraphicsImage nextSource = makeImage(
        GraphicsImagePixelFormat::Mono12, 12, 64, 64,
        packedRowBytes(64, 12), GraphicsImagePacking::Packed, 100);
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
    const GraphicsImage recycledSource = makeImage(
        GraphicsImagePixelFormat::Mono12, 12, 64, 64,
        packedRowBytes(64, 12), GraphicsImagePacking::Packed, 101);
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
    for (const auto& img : frame.images()) ok = ok && spanBelongsToManagedDomain(img.payload.pixels, domainId);
    for (const auto& r : frame.ranges())
    {
        ok = ok && spanBelongsToManagedDomain(r.payload.zValues, domainId)
            && spanBelongsToManagedDomain(r.payload.xValues, domainId)
            && spanBelongsToManagedDomain(r.payload.yValues, domainId)
            && spanBelongsToManagedDomain(r.payload.validMask, domainId)
            && spanBelongsToManagedDomain(r.payload.intensity, domainId)
            && spanBelongsToManagedDomain(r.payload.confidence, domainId)
            && spanBelongsToManagedDomain(r.payload.rangeRaw, domainId)
            && spanBelongsToManagedDomain(r.payload.rgb, domainId);
    }
    for (const auto& c : frame.pointClouds())
    {
        ok = ok && spanBelongsToManagedDomain(c.payload.xyz, domainId)
            && spanBelongsToManagedDomain(c.payload.rgb, domainId);
        for (const auto& f : c.payload.scalarFields) ok = ok && spanBelongsToManagedDomain(f.values, domainId);
    }
    for (const auto& s : frame.surfaces())
    {
        ok = ok && spanBelongsToManagedDomain(s.payload.xyz, domainId)
            && spanBelongsToManagedDomain(s.payload.triangles, domainId)
            && spanBelongsToManagedDomain(s.payload.scalars, domainId)
            && spanBelongsToManagedDomain(s.payload.rgb, domainId);
        for (const auto& f : s.payload.scalarFields) ok = ok && spanBelongsToManagedDomain(f.values, domainId);
    }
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
        localBuilder.addImage("image", graphicsImageFromQImage(localBuilder, pngImg).value(), "Image")
            .addRange("range", makeRange(), "Range")
            .addPointCloud("cloud", makePointCloud(), "Cloud")
            .addSurface("surface", makeSurface(), "Surface");
        const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(
            std::move(localBuilder).publish().value(), gfdPath);
        QVERIFY2(saved.success, qPrintable(saved.error));
    }

    const QString vtiPath = directory.filePath(QStringLiteral("range.vti"));
    const QString vtsPath = directory.filePath(QStringLiteral("range.vts"));
    const QString vtpPath = directory.filePath(QStringLiteral("surface.vtp"));
    {
        GraphicsFrameAssembler localBuilder(GraphicsFrameContext::local());
        localBuilder.addRange("range", makeRange(), "Range")
            .addSurface("surface", makeSurface(), "Surface");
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
    builder.addRange("range", makeRange(), "Range");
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
    const auto* data = retained.ranges().front().payload.zValues.data();
    QCOMPARE(data, decoded.frame.ranges().front().payload.zValues.data());
    decoded.frame = {};
    QVERIFY(allocator->managedBytes() > 0U);
    QVERIFY(sameSpan(retained.ranges().front().payload.zValues, source.ranges().front().payload.zValues));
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
        QCOMPARE(counting->totalRequestedBytes, loaded.frame.images().front().payload.pixels.size());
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
        SurfaceMeshData mesh = makeSurface();
        mesh.scalars = makeSpan<float>(values);
        builder.addSurface("surface", std::move(mesh));
    }
    else
    {
        const bool surface = channel == QLatin1String("surface rgb");
        std::vector<std::uint8_t> rgb;
        for (int index = 0; index < (surface ? 9 : 6); ++index) rgb.push_back(std::uint8_t(171 + index));
        samples = QByteArray(reinterpret_cast<const char*>(rgb.data()), int(rgb.size()));
        if (surface)
        {
            SurfaceMeshData mesh = makeSurface();
            mesh.rgb = makeSpan<std::uint8_t>(rgb);
            builder.addSurface("surface", std::move(mesh));
        }
        else
        {
            PointCloudData cloud = makePointCloud();
            cloud.rgb = makeSpan<std::uint8_t>(rgb);
            builder.addPointCloud("cloud", std::move(cloud));
        }
    }
    const GraphicsFrame frame = std::move(builder).publish().value();
    QByteArray encoded;
    QBuffer output(&encoded);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame, output).success);
    output.close();

    // The array is stored as a little-endian element count, one padding length and the padding.
    const qsizetype dataAt = encoded.indexOf(samples);
    QVERIFY(dataAt > 0);
    QCOMPARE(encoded.indexOf(samples, dataAt + 1), qsizetype(-1));
    const qsizetype elementBytes = channel == QLatin1String("scalars") ? 4 : 1;
    const auto stored = quint64(samples.size() / elementBytes);
    qsizetype countAt = -1;
    for (int padding = 0; padding < 8 && countAt < 0; ++padding)
    {
        const qsizetype candidate = dataAt - padding - 9;
        if (candidate >= 0 && quint8(encoded[candidate + 8]) == padding
            && qFromLittleEndian<quint64>(encoded.constData() + candidate) == stored) countAt = candidate;
    }
    QVERIFY(countAt > 0);

    // Claim far more elements than the geometry has, with the bytes really present.
    constexpr qsizetype extraBytes = 1024 * 1024;
    qToLittleEndian<quint64>(stored + quint64(extraBytes / elementBytes), encoded.data() + countAt);
    encoded.insert(dataAt, QByteArray(extraBytes, '\0'));

    // The budget holds the geometry but not the oversized array, so an attempt to
    // allocate it would be reported as Capacity.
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
    // 4 * (2^62 + 6) wraps to 24, the bytes really stored.
    QTest::newRow("array bytes wrap") << QStringLiteral("array") << (quint64(1) << 62U) + 6U;
    QTest::newRow("largest array") << QStringLiteral("array") << (std::numeric_limits<quint64>::max)();
    QTest::newRow("largest string") << QStringLiteral("string") << (std::numeric_limits<quint64>::max)();
    const quint64 most = (std::numeric_limits<quint32>::max)();
    QTest::newRow("scalar fields") << QStringLiteral("fields") << most;
    QTest::newRow("resources") << QStringLiteral("resources") << most;
    QTest::newRow("sources") << QStringLiteral("sources") << most;
}

void GraphicsSceneFileLoaderTests::gfdHugeStoredCountsFailBeforeAllocation()
{
    QFETCH(const QString, field);
    QFETCH(const quint64, value);
    GraphicsFrameAssembler builder;
    PointCloudData cloud;
    const std::vector<float> xyz{11.5F, 12.5F, 13.5F, 14.5F, 15.5F, 16.5F};
    cloud.xyz = makeSpan<float>(xyz);
    builder.addPointCloud("cloud", std::move(cloud));
    const GraphicsFrame frame = std::move(builder).publish().value();
    QByteArray encoded;
    QBuffer output(&encoded);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame, output).success);
    output.close();

    // Offsets from the documented container: a 43-byte header, then three empty strings, a zero
    // byte for a frame without a number, and the frame attribute, image, range and cloud counts. An empty rgb array follows xyz before the fields.
    const qsizetype dataAt = encoded.indexOf(QByteArray(reinterpret_cast<const char*>(xyz.data()), 24));
    QVERIFY(dataAt > 0);
    constexpr qsizetype sourceCountAt = 11;
    constexpr qsizetype firstStringAt = 43;
    constexpr qsizetype cloudCountAt = firstStringAt + 3 * 8 + 1 + 3 * 4;
    const qsizetype fieldCountAt = dataAt + 24 + 9;
    if (field == QLatin1String("array"))
    {
        qsizetype countAt = -1;
        for (int padding = 0; padding < 4; ++padding)
            if (quint8(encoded[dataAt - padding - 1]) == padding
                && qFromLittleEndian<quint64>(encoded.constData() + dataAt - padding - 9) == 6U)
                countAt = dataAt - padding - 9;
        QVERIFY(countAt > 0);
        qToLittleEndian<quint64>(value, encoded.data() + countAt);
    }
    else if (field == QLatin1String("string"))
    {
        QCOMPARE(qFromLittleEndian<quint64>(encoded.constData() + firstStringAt), quint64(0));
        qToLittleEndian<quint64>(value, encoded.data() + firstStringAt);
    }
    else
    {
        const qsizetype at = field == QLatin1String("fields") ? fieldCountAt
            : field == QLatin1String("resources") ? cloudCountAt : sourceCountAt;
        QCOMPARE(qFromLittleEndian<quint32>(encoded.constData() + at),
                 quint32(field == QLatin1String("fields") ? 0 : 1));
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
        localBuilder.addImage("image", graphicsImageFromQImage(localBuilder, pngImg).value(), "Image");
        QVERIFY(GraphicsSceneFileIO::saveGraphicsFrame(
                    std::move(localBuilder).publish().value(), gfdPath).success);
    }

    const QString vtiPath = directory.filePath(QStringLiteral("range.vti"));
    {
        GraphicsFrameAssembler localBuilder(GraphicsFrameContext::local());
        localBuilder.addRange("range", makeRange(), "Range");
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
        const auto ok = VtkPolyDataGeometry::pointCloudFrom(builder, polyWithoutOptional);
        QVERIFY(ok.hasValue());
        QVERIFY(ok.value().rgb.empty());
        QVERIFY(ok.value().scalarFields.empty());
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
        const auto refused = VtkPolyDataGeometry::pointCloudFrom(builder, polyWithRgb);
        QVERIFY(!refused.hasValue());
        QCOMPARE(refused.error(), GraphicsFrameError::Capacity);
    }

    // 2. VTI optional Intensity channel: absent succeeds in 20 B (16 B Range + 4 B ValidMask),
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
        auto allocator = std::make_shared<ManagedTestAllocator>(24U);
        GraphicsFrameContext context(allocator);
        const auto ok = GraphicsSceneFileIO::loadVti(vtiNoOpt, context);
        QVERIFY2(ok.succeeded(), qPrintable(ok.diagnostic));
        QVERIFY(ok.frame.ranges().front().payload.intensity.empty());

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
        range.zValues = std::move(zRes).value();
        range.rgb = std::move(rgbRes).value();
        range.intensity = std::move(intRes).value();
        rangeBuilder.addRange("range", range, "Range");
        const GraphicsFrame sourceFrame = std::move(rangeBuilder).publish().value();
        const RangeFrame& srcRange = sourceFrame.ranges().front().payload;
        const GraphicsRangeHandle srcRangeHandle(sourceFrame, sourceFrame.ranges().front());

        {
            GraphicsFrameAssembler outBuilder(managed);
            auto cloud = RangeFrameGeometryBuilder::buildPointCloud(outBuilder, srcRangeHandle);
            QVERIFY(cloud.hasValue());
            auto mesh = RangeFrameGeometryBuilder::buildSurfaceMesh(outBuilder, srcRangeHandle);
            QVERIFY(mesh.hasValue());
            QCOMPARE(mesh.value().scalarFields.size(), std::size_t(1));
            QCOMPARE(mesh.value().scalarFields.front().name, std::string("Intensity"));
            QVERIFY(sameSpan(mesh.value().scalarFields.front().values, srcRange.intensity));
            outBuilder.addPointCloud("cloud", std::move(cloud).value(), "Cloud")
                .addSurface("surface", std::move(mesh).value(), "Surface");
            const GraphicsFrame derivedFrame = std::move(outBuilder).publish().value();
            QVERIFY(frameSpansBelongToDomain(derivedFrame, domainId));
            QCOMPARE(allocator->adoptedBytes(), std::size_t(0));
            QVERIFY(allocator->publishedBytes() > 0U);
        }

        // Verify direct reservation count (zero admitExternal) with CountingAllocator.
        counting->allocateCalls = 0;
        counting->admitExternalCalls = 0;
        {
            GraphicsFrameAssembler countBuilder(countingCtx);
            QVERIFY(RangeFrameGeometryBuilder::buildPointCloud(countBuilder, srcRangeHandle).hasValue());
            QVERIFY(RangeFrameGeometryBuilder::buildSurfaceMesh(countBuilder, srcRangeHandle).hasValue());
            QCOMPARE(counting->admitExternalCalls, std::size_t(0));
            // Exactly one direct destination reservation per output array:
            // cloud xyz/rgb/intensity; mesh xyz/tri/height/rgb/intensity.
            QCOMPARE(counting->allocateCalls, std::size_t(8));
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
        PointCloudData cloud;
        cloud.xyz = geomBuilder.copy<float>(gridXyz.data(), gridXyz.size()).value();
        SurfaceMeshData mesh;
        mesh.xyz = cloud.xyz;
        const std::array<std::uint32_t, 6> gridTris{0U, 1U, 3U, 0U, 3U, 2U};
        mesh.triangles = geomBuilder.copy<std::uint32_t>(gridTris.data(), gridTris.size()).value();
        geomBuilder.addPointCloud("cloud", cloud, "Cloud")
            .addSurface("surface", mesh, "Surface");
        const GraphicsFrame geomFrame = std::move(geomBuilder).publish().value();

        {
            GraphicsFrameAssembler outBuilder(managed);
            auto rCloud = GeometryRangeBuilder::restoreGrid(outBuilder, geomFrame.pointClouds().front().payload);
            QVERIFY(rCloud.hasValue());
            auto rMesh = GeometryRangeBuilder::restoreGrid(outBuilder, geomFrame.surfaces().front().payload);
            QVERIFY(rMesh.hasValue());
            outBuilder.addRange("r-cloud", std::move(rCloud).value(), "RC")
                .addRange("r-mesh", std::move(rMesh).value(), "RM");
            const GraphicsFrame restoredFrame = std::move(outBuilder).publish().value();
            QVERIFY(frameSpansBelongToDomain(restoredFrame, domainId));
            QCOMPARE(allocator->adoptedBytes(), std::size_t(0));
        }

        counting->allocateCalls = 0;
        counting->admitExternalCalls = 0;
        {
            GraphicsFrameAssembler countBuilder(countingCtx);
            QVERIFY(GeometryRangeBuilder::restoreGrid(countBuilder, geomFrame.pointClouds().front().payload).hasValue());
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
    RangeFrame range;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.width = 2;
    range.height = 2;
    range.zValues = localBuilder.copy<float>(zData.data(), zData.size()).value();
    const GraphicsRangeHandle rangeHandle = publishedRange(range);

    const std::array<float, 12> gridXyz{0.0F, 0.0F, 1.0F,
                                        1.0F, 0.0F, 2.0F,
                                        0.0F, 1.0F, 3.0F,
                                        1.0F, 1.0F, 4.0F};
    PointCloudData cloud;
    cloud.xyz = localBuilder.copy<float>(gridXyz.data(), gridXyz.size()).value();
    SurfaceMeshData mesh;
    mesh.xyz = cloud.xyz;
    const std::array<std::uint32_t, 6> gridTris{0U, 1U, 3U, 0U, 3U, 2U};
    mesh.triangles = localBuilder.copy<std::uint32_t>(gridTris.data(), gridTris.size()).value();
    localBuilder.addSurface("surface", mesh, "Surface");
    const GraphicsFrame localMeshFrame = std::move(localBuilder).publish().value();

    // 1. Capacity refusal on tight Managed budget
    {
        auto tight = std::make_shared<ManagedTestAllocator>(8U);
        GraphicsFrameContext tightCtx(tight);
        GraphicsFrameAssembler builder(tightCtx);

        std::vector<std::size_t> starts{99U};
        const auto pcRes = RangeFrameGeometryBuilder::buildPointCloud(builder, rangeHandle, true, &starts);
        QVERIFY(!pcRes.hasValue());
        QCOMPARE(pcRes.error(), GraphicsFrameError::Capacity);
        QVERIFY(starts.empty());

        const auto smRes = RangeFrameGeometryBuilder::buildSurfaceMesh(builder, rangeHandle);
        QVERIFY(!smRes.hasValue());
        QCOMPARE(smRes.error(), GraphicsFrameError::Capacity);

        const auto rgCloud = GeometryRangeBuilder::restoreGrid(builder, cloud);
        QVERIFY(!rgCloud.hasValue());
        QCOMPARE(rgCloud.error(), GraphicsFrameError::Capacity);

        const auto rgMesh = GeometryRangeBuilder::restoreGrid(builder, mesh);
        QVERIFY(!rgMesh.hasValue());
        QCOMPARE(rgMesh.error(), GraphicsFrameError::Capacity);

        GeometryRangeBuilder::ProjectionOptions opts;
        const auto projRes = GeometryRangeBuilder::project(builder, cloud, opts);
        QVERIFY(!projRes.hasValue());
        QCOMPARE(projRes.error(), GraphicsFrameError::Capacity);

        QCOMPARE(builder.openWriteRegions(), std::size_t(0));
        QCOMPARE(tight->managedBytes(), std::size_t(0));
    }

    // 2. Disconnected context refusal
    {
        GraphicsFrameContext disconnected(nullptr);
        GraphicsFrameAssembler builder(disconnected);
        QCOMPARE(RangeFrameGeometryBuilder::buildPointCloud(builder, rangeHandle).error(), GraphicsFrameError::Disconnected);
        QCOMPARE(RangeFrameGeometryBuilder::buildSurfaceMesh(builder, rangeHandle).error(), GraphicsFrameError::Disconnected);
        QCOMPARE(GeometryRangeBuilder::restoreGrid(builder, cloud).error(), GraphicsFrameError::Disconnected);
        QCOMPARE(GeometryRangeBuilder::restoreGrid(builder, mesh).error(), GraphicsFrameError::Disconnected);
        GeometryRangeBuilder::ProjectionOptions opts;
        QCOMPARE(GeometryRangeBuilder::project(builder, cloud, opts).error(), GraphicsFrameError::Disconnected);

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
        QCOMPARE(RangeFrameGeometryBuilder::buildPointCloud(builder, rangeHandle).error(), GraphicsFrameError::Allocation);
        QCOMPARE(RangeFrameGeometryBuilder::buildSurfaceMesh(builder, rangeHandle).error(), GraphicsFrameError::Allocation);
        QCOMPARE(GeometryRangeBuilder::restoreGrid(builder, cloud).error(), GraphicsFrameError::Allocation);
        QCOMPARE(GeometryRangeBuilder::restoreGrid(builder, mesh).error(), GraphicsFrameError::Allocation);
        GeometryRangeBuilder::ProjectionOptions opts;
        QCOMPARE(GeometryRangeBuilder::project(builder, cloud, opts).error(), GraphicsFrameError::Allocation);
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

    // XYZ 4 points = 48 B adopted; restored RangeFrame = 16 B. Budget 48 B allows cloud, refuses range.
    {
        auto tightForRange = std::make_shared<ManagedTestAllocator>(48U);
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
    const auto& mesh = loaded.frame.surfaces().front().payload;
    QCOMPARE(mesh.coordinateUnit, GraphicsLengthUnit::Nanometer);
    QCOMPARE(mesh.triangles.size(), std::size_t(6));
    QCOMPARE(mesh.rgb.size(), std::size_t(12));
    QCOMPARE(mesh.rgb[0], std::uint8_t(10));
    QCOMPARE(mesh.rgb[11], std::uint8_t(120));
    QCOMPARE(mesh.scalars.size(), std::size_t(4));
    QCOMPARE(mesh.scalars[0], 5.0F);
    QCOMPARE(mesh.scalars[3], 8.0F);
    QCOMPARE(mesh.xyz[3], 1000.0F);
    QVERIFY(loaded.frame.hasRangeFrame());

    const auto savedMesh = GraphicsSceneFileIO::savePly(
        loaded.frame, directory.filePath(QStringLiteral("mesh-roundtrip.ply")),
        GraphicsDisplayMode::Surface3D);
    QVERIFY2(savedMesh.success, qPrintable(savedMesh.error));
    const auto reopenedMesh = GraphicsSceneFileLoader::load(savedMesh.filePath, GraphicsFrameContext::local());
    QVERIFY2(reopenedMesh.succeeded(), qPrintable(reopenedMesh.diagnostic));
    QCOMPARE(reopenedMesh.kind, GraphicsSceneFileKind::SurfaceMesh);
    const auto& meshAgain = reopenedMesh.frame.surfaces().front().payload;
    QCOMPARE(meshAgain.coordinateUnit, mesh.coordinateUnit);
    QVERIFY(sameSpan(meshAgain.xyz, mesh.xyz));
    QVERIFY(sameSpan(meshAgain.rgb, mesh.rgb));
    QVERIFY(sameSpan(meshAgain.triangles, mesh.triangles));
    QVERIFY(sameSpan(meshAgain.scalars, mesh.scalars));
    QCOMPARE(mesh.scalarFields.size(), std::size_t{1});
    QCOMPARE(meshAgain.scalarFields.size(), mesh.scalarFields.size());
    QCOMPARE(meshAgain.scalarFields.front().name, std::string("Confidence"));
    QVERIFY(sameSpan(meshAgain.scalarFields.front().values, mesh.scalarFields.front().values));

    // An explicitly selected points view of a mesh-only frame still contains
    // the same source vertex measurements, just without triangle topology.
    GraphicsFrameAssembler surfaceOnly;
    surfaceOnly.addSurface("surface", mesh, "Surface");
    const auto surfaceFrame = std::move(surfaceOnly).publish().value();
    const auto savedAsPoints = GraphicsSceneFileIO::savePly(
        surfaceFrame, directory.filePath(QStringLiteral("mesh-as-points.ply")),
        GraphicsDisplayMode::PointCloud3D);
    QVERIFY2(savedAsPoints.success, qPrintable(savedAsPoints.error));
    const auto meshPoints = GraphicsSceneFileLoader::load(savedAsPoints.filePath, GraphicsFrameContext::local());
    QVERIFY2(meshPoints.succeeded(), qPrintable(meshPoints.diagnostic));
    QCOMPARE(meshPoints.kind, GraphicsSceneFileKind::PointCloud);
    const auto& pointData = meshPoints.frame.pointClouds().front().payload;
    QCOMPARE(pointData.coordinateUnit, mesh.coordinateUnit);
    QVERIFY(sameSpan(pointData.xyz, mesh.xyz));
    QVERIFY(sameSpan(pointData.rgb, mesh.rgb));
    QCOMPARE(pointData.scalarFields.size(), std::size_t{2});
    QCOMPARE(pointData.scalarFields[0].name, std::string("Height"));
    QVERIFY(sameSpan(pointData.scalarFields[0].values, mesh.scalars));
    QCOMPARE(pointData.scalarFields[1].name, std::string("Confidence"));
    QVERIFY(sameSpan(pointData.scalarFields[1].values, mesh.scalarFields.front().values));

    // Both fields are legitimate in a native surface, but PLY cannot name
    // primary surface Height and a separate named Height without losing one.
    SurfaceMeshData twoHeights = mesh;
    twoHeights.scalarFields.front().name = "Height";
    GraphicsFrameAssembler twoHeightBuilder;
    twoHeightBuilder.addSurface("surface", std::move(twoHeights), "Surface");
    const auto twoHeightFrame = std::move(twoHeightBuilder).publish().value();
    const QString twoHeightPath = directory.filePath(QStringLiteral("two-heights.ply"));
    const auto twoHeightResult = GraphicsSceneFileIO::savePly(
        twoHeightFrame, twoHeightPath, GraphicsDisplayMode::PointCloud3D);
    QVERIFY(!twoHeightResult.success);
    QVERIFY(twoHeightResult.error.contains(QStringLiteral("GFD")));
    QVERIFY(!QFile::exists(twoHeightPath));

    GraphicsFrameAssembler builder;
    PointCloudData cloud = makePointCloud();
    cloud.coordinateUnit = GraphicsLengthUnit::Micrometer;
    cloud.rgb = makeSpan<std::uint8_t>({1U, 2U, 3U, 4U, 5U, 6U});
    cloud.scalarFields.push_back({"Intensity", makeSpan<float>({1.23456788F, -2.5F}), {}});
    cloud.scalarFields.push_back({"Confidence", makeSpan<float>({0.25F, 0.875F}), {}});
    builder.addPointCloud("cloud", cloud, "Cloud");
    const auto saved = GraphicsSceneFileIO::savePly(
        std::move(builder).publish().value(), directory.filePath(QStringLiteral("cloud.ply")),
        GraphicsDisplayMode::PointCloud3D);
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto roundTrip = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY2(roundTrip.succeeded(), qPrintable(roundTrip.diagnostic));
    QCOMPARE(roundTrip.frame.pointClouds().front().payload.coordinateUnit,
             GraphicsLengthUnit::Micrometer);
    const auto& cloudAgain = roundTrip.frame.pointClouds().front().payload;
    QVERIFY(sameSpan(cloudAgain.xyz, cloud.xyz));
    QVERIFY(sameSpan(cloudAgain.rgb, cloud.rgb));
    QCOMPARE(cloudAgain.scalarFields.size(), cloud.scalarFields.size());
    for (std::size_t index = 0; index < cloud.scalarFields.size(); ++index)
    {
        QCOMPARE(cloudAgain.scalarFields[index].name, cloud.scalarFields[index].name);
        QVERIFY(sameSpan(cloudAgain.scalarFields[index].values, cloud.scalarFields[index].values));
    }

    cloud.scalarFields.front().name = "Mean Intensity";
    GraphicsFrameAssembler namedBuilder;
    namedBuilder.addPointCloud("cloud", std::move(cloud), "Cloud");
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
        const auto& mesh = loaded.frame.surfaces().front().payload;
        QCOMPARE(mesh.coordinateUnit, GraphicsLengthUnit::Micrometer);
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
                QVERIFY(sameSpanVec(loaded.frame.ranges().front().payload.zValues, values));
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
    builder.addRange("range", makeRange(), "Range");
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
    QByteArray unitDouble;
    {
        QDataStream stream(&unitDouble, QIODevice::WriteOnly);
        stream.setByteOrder(QDataStream::LittleEndian);
        stream << 1.0;
    }
    const qsizetype scaleAt = encodedScale.indexOf(unitDouble);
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
    const auto& xyz = loaded.frame.surfaces().front().payload.xyz;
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
        RangeFrame range = makeRange();
        if (explicitXY)
        {
            range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
            range.xValues = makeSpan<float>({1, 2, 3, 4});
            range.yValues = makeSpan<float>({5, 6, 7, 8});
            range.xScale = 0.0;
            range.yScale = 0.0;
            range.zScale = 1.e-308;
        }
        else
        {
            range.xyCoordinateMode = RangeFrameXYCoordinateMode::PixelGrid;
            range.zScale = 0.0;
        }
        GraphicsFrameAssembler builder;
        builder.addRange("range", std::move(range), "Range");
        const auto saved = GraphicsSceneFileIO::saveGraphicsFrame(
            std::move(builder).publish().value(),
            directory.filePath(explicitXY ? QStringLiteral("explicit.gfd") : QStringLiteral("pixel.gfd")));
        QVERIFY2(saved.success, qPrintable(saved.error));
        const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        const auto& actual = loaded.frame.ranges().front().payload;
        QCOMPARE(actual.xyCoordinateMode, explicitXY ? RangeFrameXYCoordinateMode::ExplicitXY
                                                     : RangeFrameXYCoordinateMode::PixelGrid);
        QCOMPARE(actual.xScale, explicitXY ? 0.0 : 1.0);
        QCOMPARE(actual.yScale, explicitXY ? 0.0 : 1.0);
        QVERIFY(sameSpan(actual.zValues, makeRange().zValues));
        if (explicitXY)
        {
            QCOMPARE(actual.zScale, 1.e-308);
            QVERIFY(sameSpanVec(actual.xValues, std::vector<float>({1, 2, 3, 4})));
            QVERIFY(sameSpanVec(actual.yValues, std::vector<float>({5, 6, 7, 8})));
        }
        else
        {
            QCOMPARE(actual.zScale, 0.0);
        }
    }
}

void GraphicsSceneFileLoaderTests::gfdDeviceReadAllowsTrailingData()
{
    GraphicsFrameAssembler builder;
    builder.addRange("range", makeRange(), "Range");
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
    QVERIFY(sameSpan(loaded.frame.ranges().front().payload.zValues,
                     frame.ranges().front().payload.zValues));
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
    QVERIFY(sameSpanVec(trailing.frame.ranges().front().payload.zValues,
                        std::vector<float>({110, 111, 112, 113, 100, 101, 102, 103})));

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
    QCOMPARE(loaded.frame.surfaces().front().payload.triangles.size(), std::size_t(3));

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
    QCOMPARE(loaded.frame.surfaces().front().payload.triangles.size(), std::size_t(3));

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
    const auto& rgb = loaded.frame.surfaces().front().payload.rgb;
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
        QVERIFY(sameSpanVec(loaded.frame.ranges().front().payload.zValues, values));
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
        QVERIFY(sameSpanVec(loaded.frame.ranges().front().payload.zValues, values));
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
