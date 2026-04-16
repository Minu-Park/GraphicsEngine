#ifndef IMAGETOOLS_H
#define IMAGETOOLS_H
#include <QImage>
#include <QDebug>
#ifdef PYLON_ENABLED
#include <pylon/ImageFormatConverter.h>
#include <pylon/PylonImage.h>
#endif

namespace MQIT{
/// <summary>
/// Only effects for 16bit grayscale image.
/// shift value of 8 is equal to Higher 8bit image.
/// </summary>
QImage shiftImage(QImage original, int shift=8);
struct HistogramStatistic{
    double Mean;
    double StdDev;
    int N;
    int Mode;
    int MaxFrequency;
    int MinPixelValue;
    int MaxPixelValue;
};
std::vector<std::vector<int>> getHistogramData(const QImage &image, std::vector<HistogramStatistic> &info);
std::vector<std::vector<int>> getLineProfileData(const QImage &image, QLineF line);

}
#endif // IMAGETOOLS_H
