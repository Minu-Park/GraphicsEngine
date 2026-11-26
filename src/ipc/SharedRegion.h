#pragma once

#include "GraphicsEngineLocalIpcExport.h"
#include "ipc/RegionDescriptor.h"

#include <QString>
#include <QtGlobal>

#include <memory>

namespace Ipc
{
/**
 * @brief One anonymous shared byte region with its Host-owned descriptor.
 *
 * Windows creates an unnamed file mapping; POSIX creates a short-named shared
 * memory object and unlinks the name before the descriptor leaves this object.
 * The descriptor is kept so the Host can hand a duplicate to a worker through
 * IpcChannel. A worker maps only descriptors it receives.
 */
class GRAPHICSENGINELOCALIPC_EXPORT SharedRegion final
{
public:
    static std::shared_ptr<SharedRegion> create(qsizetype sizeBytes, QString* error = nullptr);
    static std::shared_ptr<SharedRegion> open(RegionDescriptor descriptor, qsizetype sizeBytes,
                                              bool writable, QString* error = nullptr);

    ~SharedRegion();
    SharedRegion(const SharedRegion&) = delete;
    SharedRegion& operator=(const SharedRegion&) = delete;

    [[nodiscard]] void* data() const { return _data; }
    [[nodiscard]] qsizetype size() const { return _size; }
    [[nodiscard]] const RegionDescriptor& descriptor() const { return _descriptor; }

private:
    SharedRegion() = default;

    RegionDescriptor _descriptor;
    qsizetype _size = 0;
    void* _data = nullptr;
};
}
