#include "ImageTools.h"
#include <cmath>

QImage MQIT::shiftImage(QImage original, int shift){
    if(shift==0) return original;

    int width = original.width();
    int height = original.height();
    QImage output = QImage(width, height, QImage::Format_Grayscale8);

    for(int y=0; y < height; ++y){
        const uint16_t* srcLine = reinterpret_cast<const uint16_t*>(original.scanLine(y));
        uint8_t* outputByteLine = output.scanLine(y);
        for (int x = 0; x < width; ++x) {
            uint16_t pixelValue = srcLine[x];
            // shift = 8 is equal to Higher 8bits image.
            outputByteLine[x] = static_cast<uint8_t>((pixelValue >> shift) & 0xFF);
        }
    }
    return output;
}

std::vector<std::vector<int> > MQIT::getHistogramData(const QImage &image, std::vector<HistogramStatistic> &info){
    std::vector<std::vector<int>> histogram;
    if(image.isNull()) return histogram;
    if(image.pixelFormat().channelCount() == 0){
        qDebug() << "Histogram Analyzing error. Image channel size is 0";
        return histogram;
    }
    QImage normalized = image;
    bool grayscale = normalized.isGrayscale();
    if(grayscale){
        if(normalized.format() != QImage::Format_Grayscale8 &&
           normalized.format() != QImage::Format_Grayscale16){
            normalized = normalized.convertToFormat(QImage::Format_Grayscale8);
        }
    }else{
        if(normalized.format() != QImage::Format_RGB32 &&
           normalized.format() != QImage::Format_ARGB32 &&
           normalized.format() != QImage::Format_ARGB32_Premultiplied){
            normalized = normalized.convertToFormat(QImage::Format_RGB32);
        }
    }

    int colorChannel = (grayscale ? 1 : 3);
    int bitDepth = normalized.depth()/normalized.pixelFormat().channelCount();
    int imageSize = normalized.width() * normalized.height();

    info.resize(colorChannel);
    histogram.resize(colorChannel);
    for(int channel=0; channel < colorChannel; ++channel){
        histogram[channel].resize(1ULL <<bitDepth);
        long long sum=0;
        long long sumSquaredDiffs = 0;
        int maxFrequency = 0;
        int minPixelValue = -1;
        int maxPixelValue = 0;
        int mode = 0;
        for(int y = 0; y < normalized.height(); ++y){
            const void* line = normalized.scanLine(y);
            for(int x = 0; x < normalized.width(); ++x){
                int value;
                if(!grayscale){ // Color
                    QRgb color = reinterpret_cast<const QRgb*>(line)[x];
                    int rgb[3] = {qRed(color), qGreen(color), qBlue(color)};
                    value = rgb[channel];
                }else if(bitDepth ==8) value = reinterpret_cast<const uchar*>(line)[x];
                else value = reinterpret_cast<const quint16*>(line)[x];
                histogram[channel][value]++;


                // Calculating histogram statistic
                sum += value;
                if(minPixelValue ==- 1 || value < minPixelValue) minPixelValue = value;
                if(value > maxPixelValue){ maxPixelValue = value;}
                if(histogram[channel][value] > maxFrequency){
                    maxFrequency = histogram[channel][value];
                    mode = value;
                }
            }
        }
        int channelMean = (double)sum/imageSize;
        for(int i = 0; i < histogram[channel].size(); ++i) {
            if(histogram[channel][i] > 0) sumSquaredDiffs += histogram[channel][i] * pow(i - channelMean, 2);
        }

        info[channel].N = imageSize;
        info[channel].Mean = channelMean;
        info[channel].StdDev = sqrt((double)sumSquaredDiffs/imageSize);
        info[channel].Mode = mode;
        info[channel].MinPixelValue = minPixelValue;
        info[channel].MaxPixelValue = maxPixelValue;
        info[channel].MaxFrequency = maxFrequency;
    }
    return histogram;
}

std::vector<std::vector<int> > MQIT::getLineProfileData(const QImage &image, QLineF line){
    std::vector<std::vector<int>> lineProfile;
    if (image.isNull()) return lineProfile;

    QImage normalized = image;
    int numSteps = (int)line.length()+1;
    bool grayscale = normalized.isGrayscale();
    if(grayscale){
        if(normalized.format() != QImage::Format_Grayscale8 &&
           normalized.format() != QImage::Format_Grayscale16){
            normalized = normalized.convertToFormat(QImage::Format_Grayscale8);
        }
    }else{
        if(normalized.format() != QImage::Format_RGB32 &&
           normalized.format() != QImage::Format_ARGB32 &&
           normalized.format() != QImage::Format_ARGB32_Premultiplied){
            normalized = normalized.convertToFormat(QImage::Format_RGB32);
        }
    }
    int bitDepth = normalized.depth()/normalized.pixelFormat().channelCount();
    int colorChannel = (grayscale ? 1 : (normalized.pixelFormat().channelCount() - normalized.pixelFormat().alphaUsage()));
    bool reverse = (int)line.p1().x() > (int)line.p2().x();

    lineProfile.resize(colorChannel);
    for(int channel = 0; channel <colorChannel; ++channel){
        for (int i = 0; i < numSteps; ++i) {
            double t = (numSteps > 1) ? i / (double)(numSteps - 1) : 0.0;
            QPointF point = line.pointAt(reverse ? 1.-t : t);
            QPoint pixelPoint = point.toPoint();
            if (normalized.rect().contains(pixelPoint)) {
                int value =0;
                if(bitDepth!=8 && grayscale){
                    value = reinterpret_cast<const quint16*>(normalized.scanLine(pixelPoint.y()))[pixelPoint.x()];
                }else if(!grayscale){ // Color Channel
                    QColor color = QColor::fromRgb(reinterpret_cast<const QRgb*>(normalized.scanLine(pixelPoint.y()))[pixelPoint.x()]);
                    int rgb[3] = {color.red(), color.green(), color.blue()};
                    value = rgb[channel];
                }else{
                    value = qGray(normalized.pixel(pixelPoint));
                }
                lineProfile[channel].push_back(value);
            }
        }
    }
    return lineProfile;
}
