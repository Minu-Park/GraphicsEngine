#include "GocatorLiveSource.h"

#include "engine/adapters/LMI/Gocator/GocatorDataSetScene3DAdapter.h"

#include <GoApi/GoApiLib.h>
#include <GoPxLSdk/GoDataSet.h>
#include <GoPxLSdk/GoDiscoveryClient.h>
#include <GoPxLSdk/GoGdpClient.h>
#include <GoPxLSdk/GoInstance.h>
#include <GoPxLSdk/GoJson.h>
#include <GoPxLSdk/GoSystem.h>
#include <kApi/Io/kNetwork.h>
#include <kApi/kApiDef.h>

#include <atomic>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>

namespace
{
constexpr const char* GOCATOR_CONTROL_PATH = "/controls/gocator";
constexpr const char* GOCATOR_ADD_OUTPUT_PATH = "/controls/gocator/outputs/commands/add";
constexpr const char* GOCATOR_REMOVE_ALL_OUTPUT_PATH = "/controls/gocator/outputs/commands/removeAll";

struct GocatorTarget
{
    kIpAddress address{};
    k16u controlPort = GO_PXL_SDK_DEFAULT_CONTROL_PORT;
};

[[nodiscard]] GocatorTarget parseTarget(const std::string& ipAddress)
{
    GocatorTarget target;
    if (kIpAddress_Parse(&target.address, ipAddress.c_str()) != kOK)
    {
        throw std::runtime_error("invalid Gocator IP address: " + ipAddress);
    }

    return target;
}

[[nodiscard]] GocatorTarget discoverTarget(const int timeoutMs)
{
    GoPxLSdk::GoDiscoveryClient discovery;
    discovery.BlockingDiscover(static_cast<k64u>(timeoutMs), false);
    const std::vector<GoPxLSdk::GoInstance>& instances = discovery.InstanceList();
    for (const GoPxLSdk::GoInstance& instance : instances)
    {
        if (!instance.GetIsRemote())
        {
            return {instance.GetIpAddress(), instance.GetControlPort()};
        }
    }

    throw std::runtime_error("no local Gocator/GoPxL instance discovered");
}

[[nodiscard]] GocatorTarget resolveTarget(const GocatorLiveSource::Options& options)
{
    if (!options.ipAddress.empty())
    {
        return parseTarget(options.ipAddress);
    }

    return discoverTarget(options.discoveryTimeoutMs);
}

[[nodiscard]] std::string detectEngineId(GoPxLSdk::GoSystem& system)
{
    try
    {
        GoPxLSdk::GoJson sensorsResponse = system.Client().Read("/scan/visibleSensors/").GetResponse().Payload();
        GoPxLSdk::GoJson sensors = sensorsResponse.At("/sensors");
        if (sensors.Size() > 0U)
        {
            return sensors.At("/0/engineId").Get<std::string>();
        }
    }
    catch (const std::exception&)
    {
    }

    return "LMIConfocalLineProfiler";
}

void enableGocatorProtocol(GoPxLSdk::GoSystem& system, const int timeoutMs)
{
    system.Client()
        .Update(GOCATOR_CONTROL_PATH, GoPxLSdk::GoJson(R"({"enabled": true})"))
        .CheckResponse(static_cast<k64u>(timeoutMs));
}

void configureProfileOutput(GoPxLSdk::GoSystem& system, const int timeoutMs)
{
    try
    {
        system.Stop();
    }
    catch (const std::exception&)
    {
    }

    const std::string engineId = detectEngineId(system);
    const std::string scannerPath = "/scan/engines/" + engineId + "/scanners/scanner-0";
    const std::string profileSourceId = engineId == "LMIConfocalLineProfiler"
        ? "scan:" + engineId + ":scanner-0:topUniformProfileLayer0"
        : "scan:" + engineId + ":scanner-0:topUniformProfile";

    try
    {
        system.Client()
            .Update(scannerPath,
                    GoPxLSdk::GoJson(R"({
                        "parameters" : {
                            "scanModeSettings" : {
                                "scanMode" : 2,
                                "intensityEnabled" : true,
                                "uniformSpacingEnabled" : true
                            }
                        }
                    })"))
            .CheckResponse(static_cast<k64u>(timeoutMs));
    }
    catch (const std::exception&)
    {
    }

    enableGocatorProtocol(system, timeoutMs);

    try
    {
        system.Client()
            .Call(GOCATOR_REMOVE_ALL_OUTPUT_PATH, GoPxLSdk::GoJson("{}"))
            .CheckResponse(static_cast<k64u>(timeoutMs));
    }
    catch (const std::exception&)
    {
    }

    const std::string payload = R"({"source":")" + profileSourceId + R"(","outputId":0,"autoShift":true})";
    system.Client()
        .Call(GOCATOR_ADD_OUTPUT_PATH, GoPxLSdk::GoJson(payload))
        .CheckResponse(static_cast<k64u>(timeoutMs));
}
}

struct GocatorLiveSource::Impl
{
    ~Impl()
    {
        stop();
    }

    void start(const Options& options, SceneHandler handler)
    {
        if (!handler)
        {
            throw std::invalid_argument("Gocator scene handler is empty");
        }

        stop();

        const kStatus constructStatus = GoApiLib_Construct(&goApiLib);
        if (constructStatus != kOK)
        {
            goApiLib = kNULL;
            throw std::runtime_error("GoApiLib_Construct failed: " + std::to_string(constructStatus));
        }

        try
        {
            {
                std::lock_guard lock(sceneHandlerMutex);
                sceneHandler = std::move(handler);
            }

            const GocatorTarget target = resolveTarget(options);
            system = std::make_unique<GoPxLSdk::GoSystem>(target.address, target.controlPort);
            system->Connect();

            if (options.configureProfileOutput)
            {
                configureProfileOutput(*system, options.restTimeoutMs);
            }
            else
            {
                enableGocatorProtocol(*system, options.restTimeoutMs);
            }

            gdpClient = std::make_unique<GoPxLSdk::GoGdpClient>();
            gdpClient->Connect(system->Address(), system->GdpPort());

            running.store(true);
            dataCallback = [this](const GoPxLSdk::GoDataSet& dataSet)
            {
                handleData(dataSet);
            };
            gdpClient->ReceiveDataAsync(dataCallback);
            system->Start();
        }
        catch (...)
        {
            stop();
            throw;
        }
    }

    void stop() noexcept
    {
        running.store(false);

        if (gdpClient)
        {
            try
            {
                gdpClient->Close();
            }
            catch (const std::exception&)
            {
            }
            gdpClient.reset();
        }

        if (system)
        {
            try
            {
                system->Stop();
            }
            catch (const std::exception&)
            {
            }
            try
            {
                system->Disconnect();
            }
            catch (const std::exception&)
            {
            }
            system.reset();
        }

        dataCallback = {};
        {
            std::lock_guard lock(sceneHandlerMutex);
            sceneHandler = {};
        }

        if (goApiLib != kNULL)
        {
            kDestroyRef(&goApiLib);
            goApiLib = kNULL;
        }
    }

    void handleData(const GoPxLSdk::GoDataSet& dataSet)
    {
        if (!running.load())
        {
            return;
        }

        GraphicsScene3DRequest request;
        request.content = GraphicsScene3DContent::RangeFrame;
        request.includeRangeAuxiliaryChannels = true;
        request.includePointCloudColors = true;
        request.retainSurfaceMesh = false;

        auto scene = adapter.convert(dataSet, request);
        if (!scene.has_value())
        {
            return;
        }

        SceneHandler handler;
        {
            std::lock_guard lock(sceneHandlerMutex);
            handler = sceneHandler;
        }

        if (handler)
        {
            handler(std::move(*scene));
        }
    }

    std::atomic_bool running = false;
    kAssembly goApiLib = kNULL;
    std::unique_ptr<GoPxLSdk::GoSystem> system;
    std::unique_ptr<GoPxLSdk::GoGdpClient> gdpClient;
    GocatorDataSetScene3DAdapter adapter;
    std::function<void(const GoPxLSdk::GoDataSet&)> dataCallback;
    std::mutex sceneHandlerMutex;
    SceneHandler sceneHandler;
};

GocatorLiveSource::GocatorLiveSource()
    : m_impl(std::make_unique<Impl>())
{
}

GocatorLiveSource::~GocatorLiveSource() = default;

void GocatorLiveSource::start(const Options& options, SceneHandler sceneHandler)
{
    m_impl->start(options, std::move(sceneHandler));
}

void GocatorLiveSource::stop() noexcept
{
    m_impl->stop();
}

bool GocatorLiveSource::isRunning() const noexcept
{
    return m_impl->running.load();
}
