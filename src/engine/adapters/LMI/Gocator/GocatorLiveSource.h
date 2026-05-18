#pragma once

/**
 * @file GocatorLiveSource.h
 * @brief Runtime GoPxL/Gocator connection wrapper hidden behind GraphicsScene3D.
 */

#include "engine/GraphicsSceneTypes.h"

#include <functional>
#include <memory>
#include <string>

class GocatorLiveSource final
{
public:
    struct Options
    {
        std::string ipAddress;
        double scanLengthMm = 20.0;
        bool configureProfileOutput = false;
        int discoveryTimeoutMs = 3000;
        int restTimeoutMs = 30000;
    };

    using SceneHandler = std::function<void(GraphicsScene3D&&)>;

    GocatorLiveSource();
    ~GocatorLiveSource();

    GocatorLiveSource(const GocatorLiveSource&) = delete;
    GocatorLiveSource& operator=(const GocatorLiveSource&) = delete;

    void start(const Options& options, SceneHandler sceneHandler);
    void stop() noexcept;

    [[nodiscard]] bool isRunning() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
