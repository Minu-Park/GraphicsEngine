#pragma once

#include "GraphicsEngineLocalIpcExport.h"
#include "ipc/RegionDescriptor.h"

#include <QString>
#include <QtGlobal>

#include <memory>

namespace Ipc
{
/**
 * @brief One anonymous shared byte region with its Host-owned descriptors.
 *
 * Windows creates an unnamed file mapping; POSIX creates a short-named shared
 * memory object, opens a separate read-only descriptor before unlinking, and
 * unlinks the name before any descriptor leaves this object. A region created
 * here keeps its writable descriptor for writer grants and its read-only
 * descriptor for `readOnlyDescriptor()` / `exportReadOnlyDescriptor()`, the
 * rights-restricted reader capability: the creator must retain both because
 * exports can be requested at any later grant or offer.
 *
 * A region opened from a received descriptor (`open()` / `openReadOnly()`)
 * retains no writable descriptor: once the mapping exists it pins the
 * object, so an owned writable descriptor is closed immediately and
 * `descriptor()` reports none. A read-only opened region keeps exactly its
 * received descriptor as its `readOnlyDescriptor()` (moved, never
 * duplicated), so local reader views keep a valid rights-restricted
 * descriptor at one descriptor (POSIX) or handle (Windows) per backing
 * instead of two. Producer backings therefore install without holding any
 * descriptor for the region's lifetime.
 */
class GRAPHICSENGINELOCALIPC_EXPORT SharedRegion final
{
public:
    enum class CreateFailure { Platform, Capacity, BackingStoreCapacity };

    /** Requires a platform-backed, fallible commitment before mapping access or descriptor transfer. */
    static std::shared_ptr<SharedRegion> createCommitted(
        qsizetype sizeBytes, CreateFailure& failure, QString* error = nullptr);

    static std::shared_ptr<SharedRegion> create(qsizetype sizeBytes, QString* error = nullptr);
    static std::shared_ptr<SharedRegion> open(RegionDescriptor descriptor, qsizetype sizeBytes,
                                              bool writable, QString* error = nullptr);
    static std::shared_ptr<SharedRegion> openReadOnly(RegionDescriptor descriptor, qsizetype sizeBytes,
                                                      QString* error = nullptr);

    ~SharedRegion();
    SharedRegion(const SharedRegion&) = delete;
    SharedRegion& operator=(const SharedRegion&) = delete;

    [[nodiscard]] std::shared_ptr<SharedRegion> mapReadOnly(QString* error = nullptr) const;
    [[nodiscard]] RegionDescriptor exportReadOnlyDescriptor(QString* error = nullptr) const;
    /** Duplicates the writable descriptor of a writable region for a writer grant; invalid for a read-only view. */
    [[nodiscard]] RegionDescriptor exportWritableDescriptor(QString* error = nullptr) const;

    [[nodiscard]] bool isWritable() const { return _writable; }
    /** Writable bytes, or `nullptr` for a read-only view; readers use `constData()`. */
    [[nodiscard]] void* data() const { return _writable ? _data : nullptr; }
    [[nodiscard]] const void* constData() const { return _data; }
    [[nodiscard]] qsizetype size() const { return _size; }
    [[nodiscard]] const RegionDescriptor& descriptor() const { return _descriptor; }
    [[nodiscard]] const RegionDescriptor& readOnlyDescriptor() const { return _readOnlyDescriptor; }

private:
    SharedRegion() = default;
    static std::shared_ptr<SharedRegion> createInternal(
        qsizetype sizeBytes, CreateFailure* commitment, QString* error);
    static std::shared_ptr<SharedRegion> openInternal(RegionDescriptor descriptor, qsizetype sizeBytes,
                                                      bool writable, bool requireReadOnlyDescriptor,
                                                      QString* error);

    RegionDescriptor _descriptor;
    RegionDescriptor _readOnlyDescriptor;
    qsizetype _size = 0;
    void* _data = nullptr;
    bool _writable = false;
};
}
