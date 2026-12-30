#include "TestHangLimit.h"
#include "backend/GraphicsEngine.h"
#include "backend/GraphicsEngineTestHooks.h"
#include "backend/GraphicsOpenAddressedTable.h"
#include "backend/GraphicsSharedAllocation.h"
#include "backend/GraphicsSharedBroker.h"
#include "GraphicsImageFixture.h"
#include "engine/GraphicsFrameInternals.h"

#include <QtTest>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <future>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr GraphicsPeerId kWriterPeer = 101;
constexpr GraphicsPeerId kReaderPeer1 = 201;
constexpr GraphicsPeerId kReaderPeer2 = 202;

void addMonoImageFromSpan(
    GraphicsFrameAssembler& builder, const std::string_view id,
    const GraphicsSpan<std::uint8_t>& pixels, const int width, const int height)
{
    ImageSamples{width, height, GraphicsPixelFormat::Mono8}.addTo(builder, pixels, id);
}

GraphicsBrokerResult<GraphicsWriterGrant> grantIntoWallet(
    GraphicsSharedBroker& broker,
    const GraphicsPeerId peerId,
    const GraphicsConnectionEpoch epoch,
    const std::size_t bytes,
    const std::size_t alignment,
    GraphicsSharedCreditWallet& wallet)
{
    auto grantRes = broker.grantWriter(peerId, epoch, bytes, alignment);
    if (!grantRes) return grantRes.error();
    GraphicsWriterGrant grant = std::move(grantRes).value();

    auto viewRes = broker.writableView(grant.leaseId, grant.generation, peerId, epoch);
    if (!viewRes)
    {
        (void)broker.releaseLease(grant.leaseId, grant.generation, peerId, epoch);
        return viewRes.error();
    }
    if (!wallet.depositCredit(grant, std::move(viewRes).value().backing))
    {
        (void)broker.releaseLease(grant.leaseId, grant.generation, peerId, epoch);
        return GraphicsLeaseError::InvalidInput;
    }
    return grant;
}

/** A table entry that only knows its home index, so a test can lay out any probe cluster it needs. */
struct ProbeEntry final
{
    std::size_t home = 0;
};

template <std::size_t N>
void insertByLinearProbe(std::array<ProbeEntry*, N>& table, ProbeEntry* const entry)
{
    std::size_t index = entry->home;
    while (table[index] != nullptr) index = (index + 1U) & (N - 1U);
    table[index] = entry;
}

/** True when a lookup that starts at the entry's home index and stops at the first empty slot finds it. */
template <std::size_t N>
bool reachableFromHome(const std::array<ProbeEntry*, N>& table, const ProbeEntry* const entry)
{
    std::size_t index = entry->home;
    for (std::size_t step = 0U; step < N; ++step, index = (index + 1U) & (N - 1U))
    {
        if (table[index] == entry) return true;
        if (table[index] == nullptr) return false;
    }
    return false;
}

template <std::size_t N>
void eraseByLinearProbe(std::array<ProbeEntry*, N>& table, const ProbeEntry* const entry)
{
    std::size_t index = entry->home;
    while (table[index] != entry) index = (index + 1U) & (N - 1U);
    graphics_backend_detail::eraseOpenAddressedSlot(
        table.data(), N, index, [](const ProbeEntry& candidate) noexcept { return candidate.home; });
}

} // namespace

class GraphicsEngineSharedBrokerTests final : public QObject
{
    Q_OBJECT

private slots:
    void grantWritePublishShareReleaseRegrantHappyPath();
    void noRegrantWhileLocalFrameOrRemoteReaderOutstanding();
    void staleAndDuplicateReleasesRejectedWithoutStateChange();
    void zeroAndWrongIdentityRejectedWithoutStateChange();
    void uncertainDisconnectQuarantineAndDeadEpochProof();
    void quarantinedIdleBackingIsReleasedByDeathProofOrShutdown();
    void quarantinedBackingOutlivesLocalFrameDropUntilDeathProof();
    void reservationDroppedBeforePublishReturnsItsCredit();
    void reservedTableEraseKeepsDisplacedEntriesReachable();
    void submittedLeasesCoverEveryReservedCreditOfOneFrame();
    void creditExhaustionReturnsCapacityWithoutCopy();
    void evictionDuringGrantUnderBudgetPressureDoesNotDeadlock();
    void newReaderLeaseOrLocalViewRePinsAfterPriorReaderRelease();
    void concurrentLocalFrameDropVsBrokerLifecycleAndUnregister();
    void concurrentAllocateAndReleaseUnderTsan();
    void retainedFrameAndReaderViewSurviveBrokerAndEngineDestruction();
    void terminalAccountingExact();
    void writerRetentionBlocksRegrantUntilWriterReleases();
    void writableDescriptorExportIsBoundToTheActiveWriterLease();
    void closeEpochRequiresEveryHolderReleased();
    void reuseOnlyGrantNeverAllocates();
    void lostWriterEpochLeavesTheNextWritersGrantAlone();
    void releasedBackingWaitsForTheUncertainWriterThatMapsIt();
    void everyUncertainWriterMustBeProvenDead();
    void regrantRefusedInItsGapReturnsTheBacking();
    void freedBackingCallbackNamesInstalledPeers();
    void leaseRecordsStayBoundedAcrossAcquireReleaseCycles();
    void secondBackingFreedCallbackRefusedUntilOwnerClears();
    void allocateEpochIsMonotonicSkipsUsedAndRejectsShutdown();
    void quarantinedBackingCountExcludesClearedRetiringBackingWithLocalHolder();
    void freedNotificationOomDeliveryAndRecursiveFree();
    void localPinReleaseOomAndRollback();
    void walletOomReserveReclaimShutdown();
    void walletForgetClassRefusesNonEmptyAndFixesBucketIndexes();
    void creditAndQuarantineAccountingPreservedAfterProducerRemoval();
    void duplicateRegistrationRefusedOwnerOnlyUnregisterAndColdOom();
    void rollbackUnsentShareClearsOnlyOwnInstallMarks();
    void classAboveOneGiBIsNotRefusedForSizeUnderBudget();
    void exactGrantIsChargedOutsideAnyClassRefusedOverBudgetAndRegrantedWhenIdle();
    void localViewIdentityIsRecognizedOnlyByTheBrokerThatCreatedIt();
    void readerOnlyDeathRestoresShareableStateWhenLiveHoldersRemain();
    void localReaderViewCarriesEngineDomainAndImportsWithoutCopy();
    void fixedBufferSetLifecycleBudgetAndClassIsolation();
    void endedEpochGivesBackItsOpenBufferSet_data();
    void endedEpochGivesBackItsOpenBufferSet();
    void fixedBufferSetHugeCountPreflight();
    void fixedBufferSetRegistrationFailureRollsBack();
};

void GraphicsEngineSharedBrokerTests::grantWritePublishShareReleaseRegrantHappyPath()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"broker-happy", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);

    const GraphicsConnectionEpoch writerEpoch = 1001U;
    const GraphicsConnectionEpoch readerEpoch = 2001U;
    QVERIFY(broker.registerPeer(
        kWriterPeer, writerEpoch, producer, {{256U, 64U, 1U}}).hasValue());
    QVERIFY(broker.registerReaderPeer(kReaderPeer1, readerEpoch).hasValue());

    // Grant -> Published -> Shared -> Idle -> Granted (regrant).
    auto grant1Res = broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U);
    QVERIFY(grant1Res.hasValue());
    const GraphicsWriterGrant grant1 = grant1Res.value();
    const GraphicsAllocationId allocId = grant1.allocationId;
    QCOMPARE(grant1.generation, std::uint32_t{1U});
    QCOMPARE(grant1.needsInstall, true);
    QCOMPARE(broker.backingState(allocId).value(), GraphicsBackingState::Granted);
    QCOMPARE(broker.backingGeneration(allocId).value(), std::uint32_t{1U});
    QCOMPARE(broker.totalGrantedCredits(), std::size_t{1U});
    QCOMPARE(engine.stats().grantedCredits, std::size_t{1U});

    // Writable access enforces lease identity and exposes the underlying writable descriptor.
    QCOMPARE(broker.writableView(grant1.leaseId, grant1.generation, kReaderPeer1, readerEpoch).error(),
             GraphicsLeaseError::WrongPeer);
    {
        auto viewRes = broker.writableView(grant1.leaseId, grant1.generation, kWriterPeer, writerEpoch);
        QVERIFY(viewRes.hasValue());
        auto view = std::move(viewRes).value();
        const auto* shared = dynamic_cast<const GraphicsSharedAllocation*>(view.backing.get());
        QVERIFY(shared != nullptr);
        QVERIFY(shared->sharedRegion() != nullptr);
        QVERIFY(shared->sharedRegion()->descriptor().valid());
        QCOMPARE(shared->loadPublishedGeneration(), std::uint32_t{0U});
        std::memset(view.data, 0x2A, view.size);
    }

    // Before publish, share must be rejected.
    QCOMPARE(broker.share(allocId, 1U, kReaderPeer1, readerEpoch).error(),
             GraphicsLeaseError::InvalidState);

    // Publish seals header generation word to 1 and transitions Granted -> Published.
    QVERIFY(broker.publish(grant1.leaseId, 1U, kWriterPeer, writerEpoch).hasValue());
    QCOMPARE(broker.backingState(allocId).value(), GraphicsBackingState::Published);
    QCOMPARE(broker.totalGrantedCredits(), std::size_t{0U});
    QCOMPARE(engine.stats().grantedCredits, std::size_t{0U});

    // Share transitions Published -> Shared; first share to readerEpoch sets needsInstall = true.
    auto share1Res = broker.share(allocId, 1U, kReaderPeer1, readerEpoch);
    QVERIFY(share1Res.hasValue());
    const GraphicsReaderLease reader1 = share1Res.value();
    QCOMPARE(reader1.allocationId, allocId);
    QCOMPARE(reader1.generation, std::uint32_t{1U});
    QCOMPARE(reader1.needsInstall, true);
    QCOMPARE(broker.backingState(allocId).value(), GraphicsBackingState::Shared);
    QCOMPARE(broker.activeLeaseCount(allocId), std::size_t{2U}); // reader lease + retained writer lease

    // Exported read-only descriptor enforces exact expected generation.
    auto roDesc = broker.exportReadOnlyDescriptor(allocId, 1U);
    QVERIFY(roDesc.hasValue());
    QCOMPARE(broker.exportReadOnlyDescriptor(allocId, 2U).error(), GraphicsLeaseError::StaleGeneration);
    auto openedRes = GraphicsSharedAllocation::openReadOnly(
        std::move(roDesc).value(), reader1.mappedBytes, reader1.payloadOffset,
        reader1.payloadCapacity, reader1.alignment, 1U);
    QVERIFY(openedRes.hasValue());
    QCOMPARE(openedRes.value()->base()[0], std::byte{0x2A});
    QCOMPARE(openedRes.value()->base()[255], std::byte{0x2A});
    openedRes = GraphicsFrameError::NoError;

    // Cannot regrant while remote reader lease is active.
    QCOMPARE(broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).error(),
             GraphicsLeaseError::Capacity);

    // The reader's release alone keeps the backing: the published writer lease still retains it.
    QVERIFY(broker.releaseLease(reader1.leaseId, 1U, kReaderPeer1, readerEpoch).hasValue());
    QCOMPARE(broker.backingState(allocId).value(), GraphicsBackingState::Shared);
    QCOMPARE(broker.activeLeaseCount(allocId), std::size_t{1U});
    QCOMPARE(broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).error(), GraphicsLeaseError::Capacity);

    // Writer retention ends only through releaseLease with the writer's proof: Shared -> Idle.
    QVERIFY(broker.releaseLease(grant1.leaseId, 1U, kWriterPeer, writerEpoch).hasValue());
    QCOMPARE(broker.backingState(allocId).value(), GraphicsBackingState::Idle);
    QCOMPARE(broker.activeLeaseCount(allocId), std::size_t{0U});

    // Regrant advances generation to 2, clears header generation word to 0, needsInstall = false.
    auto grant2Res = broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U);
    QVERIFY(grant2Res.hasValue());
    const GraphicsWriterGrant grant2 = grant2Res.value();
    QCOMPARE(grant2.allocationId, allocId);
    QCOMPARE(grant2.generation, std::uint32_t{2U});
    QCOMPARE(grant2.needsInstall, false);
    QVERIFY(grant2.leaseId != grant1.leaseId);
    QCOMPARE(broker.backingState(allocId).value(), GraphicsBackingState::Granted);

    {
        auto viewRes = broker.writableView(grant2.leaseId, 2U, kWriterPeer, writerEpoch);
        QVERIFY(viewRes.hasValue());
        const auto* shared = dynamic_cast<const GraphicsSharedAllocation*>(viewRes.value().backing.get());
        QVERIFY(shared != nullptr);
        QCOMPARE(shared->loadPublishedGeneration(), std::uint32_t{0U});
        std::memset(viewRes.value().data, 0x5B, viewRes.value().size);
    }

    QVERIFY(broker.publish(grant2.leaseId, 2U, kWriterPeer, writerEpoch).hasValue());
    auto share2Res = broker.share(allocId, 2U, kReaderPeer1, readerEpoch);
    QVERIFY(share2Res.hasValue());
    QCOMPARE(share2Res.value().needsInstall, false); // Already installed on readerEpoch.

    auto roDesc2 = broker.exportReadOnlyDescriptor(allocId, 2U);
    QVERIFY(roDesc2.hasValue());
    auto opened2 = GraphicsSharedAllocation::openReadOnly(
        std::move(roDesc2).value(), share2Res.value().mappedBytes, share2Res.value().payloadOffset,
        share2Res.value().payloadCapacity, share2Res.value().alignment, 2U);
    QVERIFY(opened2.hasValue());
    QCOMPARE(opened2.value()->base()[0], std::byte{0x5B});
    opened2 = GraphicsFrameError::NoError;

    QVERIFY(broker.releaseLease(share2Res.value().leaseId, 2U, kReaderPeer1, readerEpoch).hasValue());
    QCOMPARE(broker.backingState(allocId).value(), GraphicsBackingState::Shared);
    QVERIFY(broker.releaseLease(grant2.leaseId, 2U, kWriterPeer, writerEpoch).hasValue());
    QCOMPARE(broker.backingState(allocId).value(), GraphicsBackingState::Idle);
}

void GraphicsEngineSharedBrokerTests::noRegrantWhileLocalFrameOrRemoteReaderOutstanding()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"regrant-guard", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);

    const GraphicsConnectionEpoch writerEpoch = 1010U;
    const GraphicsConnectionEpoch reader1Epoch = 2010U;
    const GraphicsConnectionEpoch reader2Epoch = 2011U;
    QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch, producer, {{256U, 64U, 1U}}).hasValue());

    const GraphicsWriterGrant grant1 = broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).value();
    {
        auto view = broker.writableView(grant1.leaseId, 1U, kWriterPeer, writerEpoch).value();
        std::memset(view.data, 0x77, view.size);
    }
    QVERIFY(broker.publish(grant1.leaseId, 1U, kWriterPeer, writerEpoch).hasValue());

    // Create a local reader GraphicsFrame AND two remote reader leases.
    GraphicsFrame localReaderFrame;
    {
        auto localView = broker.createLocalReaderView(grant1.allocationId, 1U).value();
        auto imported = GraphicsSharedAllocation::importReadOnlyBytes(localView, 0U, 256U, 64U).value();
        GraphicsFrameAssembler fb;
        addMonoImageFromSpan(fb, "local-ro", imported, 256, 1);
        localReaderFrame = std::move(fb).publish().value();
        QVERIFY(localReaderFrame.isValid());
    }

    const GraphicsReaderLease r1 = broker.share(grant1.allocationId, 1U, kReaderPeer1, reader1Epoch).value();
    const GraphicsReaderLease r2 = broker.share(grant1.allocationId, 1U, kReaderPeer2, reader2Epoch).value();
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Shared);
    QCOMPARE(broker.activeLeaseCount(grant1.allocationId), std::size_t{3U}); // two readers + retained writer

    // Release remote reader 1: reader 2 and localReaderFrame still outstanding -> no regrant.
    QVERIFY(broker.releaseLease(r1.leaseId, 1U, kReaderPeer1, reader1Epoch).hasValue());
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Shared);
    QCOMPARE(broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).error(),
             GraphicsLeaseError::Capacity);

    // Release remote reader 2: localReaderFrame STILL outstanding -> no regrant.
    QVERIFY(broker.releaseLease(r2.leaseId, 1U, kReaderPeer2, reader2Epoch).hasValue());
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Shared);
    QCOMPARE(broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).error(),
             GraphicsLeaseError::Capacity);

    // Dropping the local reader GraphicsFrame leaves only the writer's retaining lease -> still no regrant.
    localReaderFrame = {};
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Shared);
    QCOMPARE(broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).error(),
             GraphicsLeaseError::Capacity);

    // The writer's release is the last holder: Idle -> regrant works.
    QVERIFY(broker.releaseLease(grant1.leaseId, 1U, kWriterPeer, writerEpoch).hasValue());
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Idle);

    auto grant2 = broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U);
    QVERIFY(grant2.hasValue());
    QCOMPARE(grant2.value().allocationId, grant1.allocationId);
    QCOMPARE(grant2.value().generation, std::uint32_t{2U});
}

void GraphicsEngineSharedBrokerTests::staleAndDuplicateReleasesRejectedWithoutStateChange()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"stale-reject", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);

    const GraphicsConnectionEpoch writerEpoch = 3001U;
    const GraphicsConnectionEpoch readerEpoch = 4001U;
    QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch, producer, {{256U, 64U, 1U}}).hasValue());
    QVERIFY(broker.registerReaderPeer(kReaderPeer1, readerEpoch).hasValue());

    // Epoch reuse rejected even across roles.
    QCOMPARE(broker.registerReaderPeer(kReaderPeer2, writerEpoch).error(), GraphicsLeaseError::EpochReused);
    QCOMPARE(broker.registerPeer(kWriterPeer, readerEpoch, producer, {{256U, 64U, 1U}}).error(),
             GraphicsLeaseError::EpochReused);

    const GraphicsWriterGrant grant1 = broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).value();
    QVERIFY(broker.publish(grant1.leaseId, 1U, kWriterPeer, writerEpoch).hasValue());

    // A published writer lease is a retaining holder: it can neither publish nor write again.
    QCOMPARE(broker.publish(grant1.leaseId, 1U, kWriterPeer, writerEpoch).error(),
             GraphicsLeaseError::AlreadyReleased);
    QCOMPARE(broker.writableView(grant1.leaseId, 1U, kWriterPeer, writerEpoch).error(),
             GraphicsLeaseError::AlreadyReleased);
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Published);

    const GraphicsReaderLease reader = broker.share(grant1.allocationId, 1U, kReaderPeer1, readerEpoch).value();
    const auto beforeStats = engine.stats();

    // Unknown lease -> UnknownLease.
    QCOMPARE(broker.releaseLease(999999ULL, 1U, kReaderPeer1, readerEpoch).error(),
             GraphicsLeaseError::UnknownLease);
    // Wrong generation -> StaleGeneration.
    QCOMPARE(broker.releaseLease(reader.leaseId, 2U, kReaderPeer1, readerEpoch).error(),
             GraphicsLeaseError::StaleGeneration);
    // Wrong epoch -> WrongEpoch.
    QCOMPARE(broker.releaseLease(reader.leaseId, 1U, kReaderPeer1, readerEpoch + 1U).error(),
             GraphicsLeaseError::WrongEpoch);
    // Wrong peer -> WrongPeer.
    QCOMPARE(broker.releaseLease(reader.leaseId, 1U, kReaderPeer2, readerEpoch).error(),
             GraphicsLeaseError::WrongPeer);

    // State and stats unchanged after all rejections.
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Shared);
    QCOMPARE(broker.activeLeaseCount(grant1.allocationId), std::size_t{2U});
    QCOMPARE(engine.stats().publishedBytes, beforeStats.publishedBytes);
    QCOMPARE(engine.stats().idleBytes, beforeStats.idleBytes);

    // Valid reader release succeeds (the writer lease still retains the backing), then a double release
    // -> AlreadyReleased with no state change.
    QVERIFY(broker.releaseLease(reader.leaseId, 1U, kReaderPeer1, readerEpoch).hasValue());
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Shared);
    QCOMPARE(broker.releaseLease(reader.leaseId, 1U, kReaderPeer1, readerEpoch).error(),
             GraphicsLeaseError::AlreadyReleased);
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Shared);

    // The retained writer lease is checked like any other lease; wrong identity changes nothing.
    QCOMPARE(broker.releaseLease(grant1.leaseId, 2U, kWriterPeer, writerEpoch).error(),
             GraphicsLeaseError::StaleGeneration);
    QCOMPARE(broker.releaseLease(grant1.leaseId, 1U, kWriterPeer, readerEpoch).error(),
             GraphicsLeaseError::WrongEpoch);
    QCOMPARE(broker.releaseLease(grant1.leaseId, 1U, kReaderPeer1, writerEpoch).error(),
             GraphicsLeaseError::WrongPeer);
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Shared);
    QVERIFY(broker.releaseLease(grant1.leaseId, 1U, kWriterPeer, writerEpoch).hasValue());
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Idle);
    QCOMPARE(broker.releaseLease(grant1.leaseId, 1U, kWriterPeer, writerEpoch).error(),
             GraphicsLeaseError::AlreadyReleased);
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Idle);

    // Invalid dead-epoch proof rejected with no state change.
    GraphicsDeadEpochProof unverifiedProof;
    unverifiedProof.osProcessId = 12345U;
    unverifiedProof.verified = false;
    QCOMPARE(broker.declareEpochDead(kReaderPeer1, readerEpoch, unverifiedProof).error(),
             GraphicsLeaseError::InvalidInput);
    GraphicsDeadEpochProof zeroPidProof;
    zeroPidProof.osProcessId = 0U;
    zeroPidProof.verified = true;
    QCOMPARE(broker.declareEpochDead(kReaderPeer1, readerEpoch, zeroPidProof).error(),
             GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.backingState(grant1.allocationId).value(), GraphicsBackingState::Idle);
}

void GraphicsEngineSharedBrokerTests::zeroAndWrongIdentityRejectedWithoutStateChange()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"identity-guard", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);

    const GraphicsConnectionEpoch writerEpoch = 3101U;
    const GraphicsConnectionEpoch readerEpoch = 4101U;
    QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch, producer, {{256U, 64U, 1U}}).hasValue());
    QVERIFY(broker.registerReaderPeer(kReaderPeer1, readerEpoch).hasValue());

    const GraphicsWriterGrant grant = broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).value();

    // Zero lease/gen/peer/epoch on writableView and publish must fail with InvalidInput.
    QCOMPARE(broker.writableView(0U, 1U, kWriterPeer, writerEpoch).error(), GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.writableView(grant.leaseId, 0U, kWriterPeer, writerEpoch).error(), GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.writableView(grant.leaseId, 1U, 0U, writerEpoch).error(), GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.writableView(grant.leaseId, 1U, kWriterPeer, 0U).error(), GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.writableView(grant.leaseId, 1U, kReaderPeer1, writerEpoch).error(), GraphicsLeaseError::WrongPeer);
    QCOMPARE(broker.writableView(grant.leaseId, 1U, kWriterPeer, readerEpoch).error(), GraphicsLeaseError::WrongEpoch);

    QCOMPARE(broker.publish(0U, 1U, kWriterPeer, writerEpoch).error(), GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.publish(grant.leaseId, 0U, kWriterPeer, writerEpoch).error(), GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.publish(grant.leaseId, 1U, 0U, writerEpoch).error(), GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.publish(grant.leaseId, 1U, kWriterPeer, 0U).error(), GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.publish(grant.leaseId, 1U, kReaderPeer1, writerEpoch).error(), GraphicsLeaseError::WrongPeer);
    QCOMPARE(broker.publish(grant.leaseId, 1U, kWriterPeer, readerEpoch).error(), GraphicsLeaseError::WrongEpoch);
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Granted);

    // Zero identity on releaseLease of an active Writer lease must fail with InvalidInput.
    QCOMPARE(broker.releaseLease(0U, 1U, kWriterPeer, writerEpoch).error(), GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.releaseLease(grant.leaseId, 0U, kWriterPeer, writerEpoch).error(), GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.releaseLease(grant.leaseId, 1U, 0U, writerEpoch).error(), GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.releaseLease(grant.leaseId, 1U, kWriterPeer, 0U).error(), GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.releaseLease(grant.leaseId, 1U, kReaderPeer1, writerEpoch).error(), GraphicsLeaseError::WrongPeer);
    QCOMPARE(broker.releaseLease(grant.leaseId, 1U, kWriterPeer, readerEpoch).error(), GraphicsLeaseError::WrongEpoch);
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Granted);

    QVERIFY(broker.publish(grant.leaseId, 1U, kWriterPeer, writerEpoch).hasValue());
    const GraphicsReaderLease reader = broker.share(grant.allocationId, 1U, kReaderPeer1, readerEpoch).value();

    // Zero or wrong peer/epoch on releaseLease of a Reader lease must fail without changing state.
    QCOMPARE(broker.releaseLease(0U, 1U, kReaderPeer1, readerEpoch).error(), GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.releaseLease(reader.leaseId, 0U, kReaderPeer1, readerEpoch).error(), GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.releaseLease(reader.leaseId, 1U, 0U, readerEpoch).error(), GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.releaseLease(reader.leaseId, 1U, kReaderPeer1, 0U).error(), GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.releaseLease(reader.leaseId, 1U, kWriterPeer, readerEpoch).error(), GraphicsLeaseError::WrongPeer);
    QCOMPARE(broker.releaseLease(reader.leaseId, 1U, kReaderPeer1, writerEpoch).error(), GraphicsLeaseError::WrongEpoch);
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Shared);
    QCOMPARE(broker.activeLeaseCount(grant.allocationId), std::size_t{2U});

    QVERIFY(broker.releaseLease(reader.leaseId, 1U, kReaderPeer1, readerEpoch).hasValue());
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Shared);

    // Zero or wrong identity on the retained writer lease fails without releasing it.
    QCOMPARE(broker.releaseLease(grant.leaseId, 1U, kReaderPeer1, writerEpoch).error(), GraphicsLeaseError::WrongPeer);
    QCOMPARE(broker.releaseLease(grant.leaseId, 1U, kWriterPeer, readerEpoch).error(), GraphicsLeaseError::WrongEpoch);
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Shared);
    QVERIFY(broker.releaseLease(grant.leaseId, 1U, kWriterPeer, writerEpoch).hasValue());
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Idle);
}

void GraphicsEngineSharedBrokerTests::uncertainDisconnectQuarantineAndDeadEpochProof()
{
    GraphicsEngine engine({1024U});
    auto producer = engine.registerProducer({"quarantine", 0U, 1024U}).value();
    GraphicsSharedBroker broker(engine);

    const GraphicsConnectionEpoch writerEpoch1 = 5001U;
    const GraphicsConnectionEpoch readerEpoch1 = 6001U;
    QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch1, producer, {{256U, 64U, 2U}}).hasValue());
    QVERIFY(broker.registerReaderPeer(kReaderPeer1, readerEpoch1).hasValue());

    // Backing A: Granted (Writable) when writer disconnects uncertainly.
    const GraphicsWriterGrant grantA = broker.grantWriter(kWriterPeer, writerEpoch1, 256U, 64U).value();
    // Backing B: Published + Shared with readerEpoch1 AND held by a local GraphicsFrame.
    const GraphicsWriterGrant grantB = broker.grantWriter(kWriterPeer, writerEpoch1, 256U, 64U).value();
    {
        auto view = broker.writableView(grantB.leaseId, 1U, kWriterPeer, writerEpoch1).value();
        std::memset(view.data, 0x33, view.size);
    }
    QVERIFY(broker.publish(grantB.leaseId, 1U, kWriterPeer, writerEpoch1).hasValue());
    const GraphicsReaderLease readerB = broker.share(grantB.allocationId, 1U, kReaderPeer1, readerEpoch1).value();

    GraphicsFrame localFrameB;
    {
        auto localViewB = broker.createLocalReaderView(grantB.allocationId, 1U).value();
        auto importedB = GraphicsSharedAllocation::importReadOnlyBytes(localViewB, 0U, 256U, 64U).value();
        GraphicsFrameAssembler fb;
        addMonoImageFromSpan(fb, "b", importedB, 256, 1);
        localFrameB = std::move(fb).publish().value();
    }

    // Reader 1 disconnects uncertainly -> B transitions to Retiring (quarantined).
    QVERIFY(broker.markEpochDisconnectedUncertain(kReaderPeer1, readerEpoch1).hasValue());
    QCOMPARE(broker.backingState(grantB.allocationId).value(), GraphicsBackingState::Retiring);
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{256U});
    QCOMPARE(engine.stats().writableBytes, std::size_t{256U});
    QCOMPARE(engine.stats().mappedRegions, std::size_t{2U});
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{1U});

    // Late release from the uncertainly disconnected reader is rejected and does not clear quarantine.
    QCOMPARE(broker.releaseLease(readerB.leaseId, 1U, kReaderPeer1, readerEpoch1).error(),
             GraphicsLeaseError::WrongEpoch);
    QCOMPARE(broker.backingState(grantB.allocationId).value(), GraphicsBackingState::Retiring);

    // Writer 1 disconnects uncertainly -> A transitions from Granted to Retiring; grantedCredits -> 0.
    QVERIFY(broker.markEpochDisconnectedUncertain(kWriterPeer, writerEpoch1).hasValue());
    QCOMPARE(broker.backingState(grantA.allocationId).value(), GraphicsBackingState::Retiring);
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{512U});
    QCOMPARE(engine.stats().writableBytes, std::size_t{0U});
    QCOMPARE(engine.stats().grantedCredits, std::size_t{0U});
    QCOMPARE(broker.totalGrantedCredits(), std::size_t{0U});
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{2U});

    // The retained writer lease of B is quarantined with its epoch: a late release is rejected.
    QCOMPARE(broker.releaseLease(grantB.leaseId, 1U, kWriterPeer, writerEpoch1).error(),
             GraphicsLeaseError::WrongEpoch);

    // Reconnecting writer with a new epoch cannot reuse old epoch or bypass quarantined budget (512 used of 1024).
    QCOMPARE(broker.registerPeer(kWriterPeer, writerEpoch1, producer, {{256U, 64U, 2U}}).error(),
             GraphicsLeaseError::EpochReused);
    const GraphicsConnectionEpoch writerEpoch2 = 5002U;
    QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch2, producer, {{512U, 64U, 2U}}).hasValue());
    // 512 quarantined + 512 new = 1024 fits; second 512 exceeds 1024 budget -> Capacity.
    QVERIFY(broker.grantWriter(kWriterPeer, writerEpoch2, 512U, 64U).hasValue());
    QCOMPARE(broker.grantWriter(kWriterPeer, writerEpoch2, 512U, 64U).error(),
             GraphicsLeaseError::Capacity);
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{512U});

    // Declaring readerEpoch1 dead alone cannot free B because writerEpoch1 is still uncertain AND localFrameB is alive.
    const GraphicsDeadEpochProof validProof{
        GraphicsEpochDeathReason::ProcessExited, 4242U, 0, true};
    QVERIFY(broker.declareEpochDead(kReaderPeer1, readerEpoch1, validProof).hasValue());
    QCOMPARE(broker.backingState(grantB.allocationId).value(), GraphicsBackingState::Retiring);
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{512U});

    // Declaring writerEpoch1 dead frees A immediately (no local ref). B's quarantine clears, but localFrameB keeps it
    // alive and charged as Published until it drops.
    const GraphicsDeadEpochProof writerDeadProof{
        GraphicsEpochDeathReason::ProcessTerminated, 4243U, 9, true};
    QVERIFY(broker.declareEpochDead(kWriterPeer, writerEpoch1, writerDeadProof).hasValue());
    QCOMPARE(broker.backingState(grantA.allocationId).error(), GraphicsLeaseError::UnknownBacking);
    QCOMPARE(broker.backingState(grantB.allocationId).value(), GraphicsBackingState::Retiring);
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{0U});
    QCOMPARE(engine.stats().publishedBytes, std::size_t{256U});
    QCOMPARE(engine.stats().mappedRegions, std::size_t{2U}); // B + epoch2's 512 backing.

    // Dropping localFrameB now frees B cleanly.
    localFrameB = {};
    QCOMPARE(broker.backingState(grantB.allocationId).error(), GraphicsLeaseError::UnknownBacking);
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{0U});
    QCOMPARE(engine.stats().publishedBytes, std::size_t{0U});
    QCOMPARE(engine.stats().mappedRegions, std::size_t{1U});
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{0U});
}

void GraphicsEngineSharedBrokerTests::quarantinedIdleBackingIsReleasedByDeathProofOrShutdown()
{
    const GraphicsDeadEpochProof proof{GraphicsEpochDeathReason::ProcessExited, 4300U, 0, true};
    for (const bool useShutdown : {false, true})
    {
        GraphicsEngine engine({1024U});
        auto producer = engine.registerProducer({"quarantine-idle", 0U, 1024U}).value();
        GraphicsSharedBroker broker(engine);
        const GraphicsConnectionEpoch writerEpoch = 9101U;
        const GraphicsConnectionEpoch readerEpoch = 9201U;
        QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch, producer, {{512U, 64U, 1U}}).hasValue());
        QVERIFY(broker.registerReaderPeer(kReaderPeer1, readerEpoch).hasValue());

        // Granted -> Published -> Shared -> Idle while the writer epoch keeps its installed mapping.
        const GraphicsWriterGrant grant = broker.grantWriter(kWriterPeer, writerEpoch, 512U, 64U).value();
        QVERIFY(broker.publish(grant.leaseId, grant.generation, kWriterPeer, writerEpoch).hasValue());
        const GraphicsReaderLease reader = broker.share(
            grant.allocationId, grant.generation, kReaderPeer1, readerEpoch).value();
        QVERIFY(broker.releaseLease(reader.leaseId, reader.generation, kReaderPeer1, readerEpoch).hasValue());
        QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Shared);
        QVERIFY(broker.releaseLease(grant.leaseId, grant.generation, kWriterPeer, writerEpoch).hasValue());
        QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Idle);

        // The uncertain writer may still map the Idle backing: it stays charged and is never regranted.
        QVERIFY(broker.markEpochDisconnectedUncertain(kWriterPeer, writerEpoch).hasValue());
        QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Retiring);
        QCOMPARE(engine.stats().quarantinedBytes, std::size_t{512U});
        QCOMPARE(engine.stats().mappedRegions, std::size_t{1U});

        if (useShutdown)
        {
            broker.shutdown();
        }
        else
        {
            QVERIFY(broker.declareEpochDead(kWriterPeer, writerEpoch, proof).hasValue());
            QCOMPARE(broker.backingState(grant.allocationId).error(), GraphicsLeaseError::UnknownBacking);
        }
        QCOMPARE(engine.stats().quarantinedBytes, std::size_t{0U});
        QCOMPARE(engine.stats().mappedRegions, std::size_t{0U});
        QCOMPARE(engine.stats().mappedBytes, std::size_t{0U});

        if (!useShutdown)
        {
            // The released budget is available to a new epoch.
            const GraphicsConnectionEpoch nextEpoch = 9102U;
            QVERIFY(broker.registerPeer(kWriterPeer, nextEpoch, producer, {{1024U, 64U, 1U}}).hasValue());
            QVERIFY(broker.grantWriter(kWriterPeer, nextEpoch, 1024U, 64U).hasValue());
        }
    }
}

void GraphicsEngineSharedBrokerTests::quarantinedBackingOutlivesLocalFrameDropUntilDeathProof()
{
    GraphicsEngine engine({1024U});
    auto producer = engine.registerProducer({"quarantine-local", 0U, 1024U}).value();
    GraphicsSharedBroker broker(engine);
    const GraphicsConnectionEpoch writerEpoch = 9301U;
    QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch, producer, {{256U, 64U, 1U}}).hasValue());

    const GraphicsWriterGrant grant = broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).value();
    QVERIFY(broker.publish(grant.leaseId, grant.generation, kWriterPeer, writerEpoch).hasValue());
    GraphicsFrame localFrame;
    {
        auto localView = broker.createLocalReaderView(grant.allocationId, grant.generation).value();
        auto imported = GraphicsSharedAllocation::importReadOnlyBytes(localView, 0U, 256U, 64U).value();
        GraphicsFrameAssembler fb;
        addMonoImageFromSpan(fb, "local", imported, 256, 1);
        localFrame = std::move(fb).publish().value();
    }
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Shared);

    QVERIFY(broker.markEpochDisconnectedUncertain(kWriterPeer, writerEpoch).hasValue());
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Retiring);
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{256U});

    // Dropping the last local frame must not release storage an uncertain epoch may still map.
    localFrame = {};
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Retiring);
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{256U});
    QCOMPARE(engine.stats().mappedRegions, std::size_t{1U});

    const GraphicsDeadEpochProof proof{GraphicsEpochDeathReason::ProcessExited, 4301U, 0, true};
    QVERIFY(broker.declareEpochDead(kWriterPeer, writerEpoch, proof).hasValue());
    QCOMPARE(broker.backingState(grant.allocationId).error(), GraphicsLeaseError::UnknownBacking);
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{0U});
    QCOMPARE(engine.stats().mappedRegions, std::size_t{0U});
}

void GraphicsEngineSharedBrokerTests::reservationDroppedBeforePublishReturnsItsCredit()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"abandoned-reserve", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    const GraphicsConnectionEpoch writerEpoch = 9401U;
    const std::vector<GraphicsBackingClass> classes = {{256U, 64U, 1U}};
    QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch, producer, classes).hasValue());
    GraphicsSharedCreditWallet wallet(kWriterPeer, writerEpoch, producer.context().domainId(), classes);
    const GraphicsWriterGrant grant = grantIntoWallet(broker, kWriterPeer, writerEpoch, 256U, 64U, wallet).value();

    for (int round = 0; round < 3; ++round)
    {
        GraphicsFrameAssembler abandoned(wallet.context());
        auto region = abandoned.reserve<std::uint8_t>(256U, 64U);
        QVERIFY(region.hasValue());
        // Dropped without publication.
    }
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Granted);
    QCOMPARE(broker.totalGrantedCredits(), std::size_t{1U});

    // The next reservation reuses the same credit instead of returning Capacity.
    GraphicsFrameAssembler builder(wallet.context());
    auto region = builder.reserve<std::uint8_t>(256U, 64U);
    QVERIFY(region.hasValue());
    std::fill(region.value().begin(), region.value().end(), std::uint8_t{0x5AU});
    addMonoImageFromSpan(builder, "kept", builder.seal(std::move(region).value()), 256, 1);
    GraphicsFrame frame = std::move(builder).publish().value();
    const auto submitted = wallet.takeSubmittedLeases(frame);
    QCOMPARE(submitted.size(), std::size_t{1U});
    QCOMPARE(submitted[0].allocationId, grant.allocationId);
    QCOMPARE(submitted[0].leaseId, grant.leaseId);
    QCOMPARE(submitted[0].generation, grant.generation);
    QVERIFY(broker.publish(grant.leaseId, grant.generation, kWriterPeer, writerEpoch).hasValue());
}

void GraphicsEngineSharedBrokerTests::reservedTableEraseKeepsDisplacedEntriesReachable()
{
    // Y sits at its own home index between X and Z, so the scan must continue past Y: Z was displaced across the hole.
    {
        std::array<ProbeEntry*, 16> table{};
        ProbeEntry x{5U};
        ProbeEntry y{6U};
        ProbeEntry z{5U};
        insertByLinearProbe(table, &x);
        insertByLinearProbe(table, &y);
        insertByLinearProbe(table, &z);
        QVERIFY(table[5] == &x && table[6] == &y && table[7] == &z);
        eraseByLinearProbe(table, &x);
        QVERIFY(reachableFromHome(table, &y));
        QVERIFY(reachableFromHome(table, &z));
        QVERIFY(!reachableFromHome(table, &x));
    }

    // The same cluster across the wrap-around: the home-0 entry stays, the home-7 entry moves back to slot 7.
    {
        std::array<ProbeEntry*, 8> table{};
        ProbeEntry x{7U};
        ProbeEntry y{0U};
        ProbeEntry z{7U};
        insertByLinearProbe(table, &x);
        insertByLinearProbe(table, &y);
        insertByLinearProbe(table, &z);
        QVERIFY(table[7] == &x && table[0] == &y && table[1] == &z);
        eraseByLinearProbe(table, &x);
        QVERIFY(table[7] == &z);
        QVERIFY(reachableFromHome(table, &y));
        QVERIFY(reachableFromHome(table, &z));
    }

    // Dense clusters in every erase order keep each remaining entry reachable.
    std::mt19937 rng(0x5EEDU);
    for (int round = 0; round < 500; ++round)
    {
        std::array<ProbeEntry*, 16> table{};
        std::array<ProbeEntry, 10> entries{};
        for (ProbeEntry& entry : entries)
        {
            entry.home = static_cast<std::size_t>(rng() % 16U);
            insertByLinearProbe(table, &entry);
        }
        std::array<std::size_t, 10> order{};
        std::iota(order.begin(), order.end(), std::size_t{0U});
        std::shuffle(order.begin(), order.end(), rng);
        for (std::size_t erased = 0U; erased < order.size(); ++erased)
        {
            eraseByLinearProbe(table, &entries[order[erased]]);
            QVERIFY(!reachableFromHome(table, &entries[order[erased]]));
            for (std::size_t kept = erased + 1U; kept < order.size(); ++kept)
            {
                QVERIFY(reachableFromHome(table, &entries[order[kept]]));
            }
        }
    }
}

void GraphicsEngineSharedBrokerTests::submittedLeasesCoverEveryReservedCreditOfOneFrame()
{
    // The reserved table hashes allocation addresses, so each round lays its probe clusters out differently.
    constexpr std::size_t kCredits = 6U;
    constexpr int kRounds = 32;
    for (int round = 0; round < kRounds; ++round)
    {
        GraphicsEngine engine({1024U * 1024U});
        auto producer = engine.registerProducer({"reserved-table", 0U, 1024U * 1024U}).value();
        GraphicsSharedBroker broker(engine);
        const GraphicsConnectionEpoch writerEpoch = 9601U + static_cast<GraphicsConnectionEpoch>(round);
        const std::vector<GraphicsBackingClass> classes = {{256U, 64U, kCredits}};
        QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch, producer, classes).hasValue());
        GraphicsSharedCreditWallet wallet(kWriterPeer, writerEpoch, producer.context().domainId(), classes);

        std::vector<GraphicsAllocationId> granted;
        for (std::size_t index = 0U; index < kCredits; ++index)
        {
            auto grant = grantIntoWallet(broker, kWriterPeer, writerEpoch, 256U, 64U, wallet);
            QVERIFY(grant.hasValue());
            granted.push_back(grant.value().allocationId);
        }

        GraphicsFrameAssembler builder(wallet.context());
        for (std::size_t index = 0U; index < kCredits; ++index)
        {
            auto region = builder.reserve<std::uint8_t>(256U, 64U);
            QVERIFY(region.hasValue());
            std::fill(region.value().begin(), region.value().end(), static_cast<std::uint8_t>(index + 1U));
            addMonoImageFromSpan(
                builder, "img" + std::to_string(index),
                builder.seal(std::move(region).value()), 256, 1);
        }
        GraphicsFrame frame = std::move(builder).publish().value();

        const auto submitted = wallet.takeSubmittedLeases(frame);
        QCOMPARE(submitted.size(), kCredits);
        std::vector<GraphicsAllocationId> taken;
        for (const GraphicsSubmittedLease& lease : submitted) taken.push_back(lease.allocationId);
        std::sort(granted.begin(), granted.end());
        std::sort(taken.begin(), taken.end());
        QVERIFY(granted == taken);
        for (const GraphicsSubmittedLease& lease : submitted)
        {
            QVERIFY(broker.publish(lease.leaseId, lease.generation, kWriterPeer, writerEpoch).hasValue());
        }
    }
}

void GraphicsEngineSharedBrokerTests::creditExhaustionReturnsCapacityWithoutCopy()
{
    GraphicsEngine engine({8192U});
    auto producer = engine.registerProducer({"credit-wallet", 0U, 8192U}).value();
    GraphicsSharedBroker broker(engine);

    const GraphicsConnectionEpoch writerEpoch = 7001U;
    const GraphicsConnectionEpoch readerEpoch = 8001U;
    const std::vector<GraphicsBackingClass> classes = {
        {256U, 64U, 2U},
        {1024U, 64U, 1U}
    };
    QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch, producer, classes).hasValue());
    QVERIFY(broker.registerReaderPeer(kReaderPeer1, readerEpoch).hasValue());

    std::atomic<std::size_t> callbackCount{0};
    GraphicsSharedCreditWallet wallet(
        kWriterPeer,
        writerEpoch,
        producer.context().domainId(),
        classes,
        [&](const GraphicsPeerId peer, const GraphicsConnectionEpoch ep,
            const std::size_t bytes, const std::size_t align) {
            QCOMPARE(peer, kWriterPeer);
            QCOMPARE(ep, writerEpoch);
            QVERIFY(bytes > 0U && align > 0U);
            callbackCount.fetch_add(1U, std::memory_order_relaxed);
        });

    // Cold start: reserve() has no free credits -> Capacity immediately (no wait, no copy fallback).
    {
        GraphicsFrameAssembler builder(wallet.context());
        auto r = builder.reserve<std::uint8_t>(256U, 64U);
        QVERIFY(!r);
        QCOMPARE(r.error(), GraphicsFrameError::NoReadyCredit);
        QCOMPARE(wallet.asyncRequestCount(), std::size_t{1U});
        QCOMPARE(callbackCount.load(std::memory_order_relaxed), std::size_t{1U});
    }

    // Pre-grant 2 credits for the 256-byte class; 3rd grant hits slotCount=2 -> Capacity.
    QVERIFY(grantIntoWallet(broker, kWriterPeer, writerEpoch, 256U, 64U, wallet).hasValue());
    QVERIFY(grantIntoWallet(broker, kWriterPeer, writerEpoch, 256U, 64U, wallet).hasValue());
    QCOMPARE(grantIntoWallet(broker, kWriterPeer, writerEpoch, 256U, 64U, wallet).error(),
             GraphicsLeaseError::Capacity);
    QCOMPARE(wallet.availableCreditsFor(256U, 64U), std::size_t{2U});
    QCOMPARE(engine.stats().grantedCredits, std::size_t{2U});

    // Reserve & submit 2 frames without any synchronous round-trip to the broker.
    GraphicsFrame frame1;
    GraphicsSubmittedLease sub1;
    {
        GraphicsFrameAssembler b1(wallet.context());
        auto reg1 = b1.reserve<std::uint8_t>(256U, 64U).value();
        std::fill(reg1.begin(), reg1.end(), std::uint8_t{11U});
        addMonoImageFromSpan(b1, "f1", b1.seal(std::move(reg1)), 256, 1);
        frame1 = std::move(b1).publish().value();
        auto subs = wallet.takeSubmittedLeases(frame1);
        QCOMPARE(subs.size(), std::size_t{1U});
        sub1 = subs[0];
    }

    GraphicsFrame frame2;
    GraphicsSubmittedLease sub2;
    {
        GraphicsFrameAssembler b2(wallet.context());
        auto reg2 = b2.reserve<std::uint8_t>(128U, 64U).value(); // Fits 256-byte class.
        std::fill(reg2.begin(), reg2.end(), std::uint8_t{22U});
        addMonoImageFromSpan(b2, "f2", b2.seal(std::move(reg2)), 128, 1);
        frame2 = std::move(b2).publish().value();
        auto subs = wallet.takeSubmittedLeases(frame2);
        QCOMPARE(subs.size(), std::size_t{1U});
        sub2 = subs[0];
    }
    QCOMPARE(wallet.availableCreditsFor(256U, 64U), std::size_t{0U});

    // 3rd reserve() must return Capacity without copying or hitting the 1024-byte class unless 1024 has credits.
    {
        GraphicsFrameAssembler b3(wallet.context());
        auto r3 = b3.reserve<std::uint8_t>(256U, 64U);
        QVERIFY(!r3);
        QCOMPARE(r3.error(), GraphicsFrameError::NoReadyCredit);
    }

    // Deliver published notifications and share frame1.
    QVERIFY(broker.publish(sub1.leaseId, sub1.generation, kWriterPeer, writerEpoch).hasValue());
    QVERIFY(broker.publish(sub2.leaseId, sub2.generation, kWriterPeer, writerEpoch).hasValue());
    const GraphicsReaderLease reader1 = broker.share(
        sub1.allocationId, sub1.generation, kReaderPeer1, readerEpoch).value();

    // Even after frame1 drops, reader1 still holds sub1.allocationId -> credit cannot be re-issued yet.
    frame1 = {};
    QCOMPARE(grantIntoWallet(broker, kWriterPeer, writerEpoch, 256U, 64U, wallet).error(),
             GraphicsLeaseError::Capacity);

    // reader1's release leaves the writer's retained lease, which still blocks the regrant.
    QVERIFY(broker.releaseLease(reader1.leaseId, reader1.generation, kReaderPeer1, readerEpoch).hasValue());
    QCOMPARE(grantIntoWallet(broker, kWriterPeer, writerEpoch, 256U, 64U, wallet).error(),
             GraphicsLeaseError::Capacity);

    // Once the writer releases its retained lease too, the credit is re-issued at gen 2.
    QVERIFY(broker.releaseLease(sub1.leaseId, sub1.generation, kWriterPeer, writerEpoch).hasValue());
    auto reissued = grantIntoWallet(broker, kWriterPeer, writerEpoch, 256U, 64U, wallet);
    QVERIFY(reissued.hasValue());
    QCOMPARE(reissued.value().allocationId, sub1.allocationId);
    QCOMPARE(reissued.value().generation, std::uint32_t{2U});
    QCOMPARE(reissued.value().needsInstall, false);
    QCOMPARE(wallet.availableCreditsFor(256U, 64U), std::size_t{1U});

    // Sharing and releasing sub2 after dropping frame2 returns sub2 to Idle.
    const GraphicsReaderLease reader2 = broker.share(
        sub2.allocationId, sub2.generation, kReaderPeer1, readerEpoch).value();
    frame2 = {};
    QVERIFY(broker.releaseLease(reader2.leaseId, reader2.generation, kReaderPeer1, readerEpoch).hasValue());
    QCOMPARE(broker.backingState(sub2.allocationId).value(), GraphicsBackingState::Shared);
    QVERIFY(broker.releaseLease(sub2.leaseId, sub2.generation, kWriterPeer, writerEpoch).hasValue());
    QCOMPARE(broker.backingState(sub2.allocationId).value(), GraphicsBackingState::Idle);
}

void GraphicsEngineSharedBrokerTests::evictionDuringGrantUnderBudgetPressureDoesNotDeadlock()
{
    auto future = std::async(std::launch::async, []() -> bool {
        GraphicsEngine engine({512U});
        auto p1 = engine.registerProducer({"evict-p1", 0U, 512U}).value();
        auto p2 = engine.registerProducer({"evict-p2", 0U, 512U}).value();
        GraphicsSharedBroker broker(engine);

        const GraphicsConnectionEpoch w1Epoch = 8101U;
        const GraphicsConnectionEpoch w2Epoch = 8102U;
        const GraphicsConnectionEpoch rEpoch = 8201U;
        if (!broker.registerPeer(1U, w1Epoch, p1, {{256U, 64U, 2U}}).hasValue()) return false;
        if (!broker.registerPeer(2U, w2Epoch, p2, {{512U, 64U, 1U}}).hasValue()) return false;
        if (!broker.registerReaderPeer(3U, rEpoch).hasValue()) return false;

        // Allocate two 256-byte backings on p1 and release both to Idle (fills 512-byte budget).
        const auto g1 = broker.grantWriter(1U, w1Epoch, 256U, 64U).value();
        const auto g2 = broker.grantWriter(1U, w1Epoch, 256U, 64U).value();
        if (!broker.publish(g1.leaseId, 1U, 1U, w1Epoch).hasValue()) return false;
        if (!broker.publish(g2.leaseId, 1U, 1U, w1Epoch).hasValue()) return false;
        const auto r1 = broker.share(g1.allocationId, 1U, 3U, rEpoch).value();
        const auto r2 = broker.share(g2.allocationId, 1U, 3U, rEpoch).value();
        if (!broker.releaseLease(r1.leaseId, 1U, 3U, rEpoch).hasValue()) return false;
        if (!broker.releaseLease(r2.leaseId, 1U, 3U, rEpoch).hasValue()) return false;
        if (!broker.releaseLease(g1.leaseId, 1U, 1U, w1Epoch).hasValue()) return false;
        if (!broker.releaseLease(g2.leaseId, 1U, 1U, w1Epoch).hasValue()) return false;
        if (engine.stats().idleBytes != 512U) return false;

        // Granting 512 bytes on p2 forces ensureCapacityLocked to evict both idle broker backings.
        auto g3 = broker.grantWriter(2U, w2Epoch, 512U, 64U);
        if (!g3.hasValue()) return false;
        if (broker.backingState(g1.allocationId).error() != GraphicsLeaseError::UnknownBacking) return false;
        if (broker.backingState(g2.allocationId).error() != GraphicsLeaseError::UnknownBacking) return false;
        if (engine.stats().idleBytes != 0U || engine.stats().writableBytes != 512U) return false;
        return true;
    });

    QCOMPARE(future.wait_for(graphics_test::hangLimit), std::future_status::ready);
    QVERIFY(future.get());
}

void GraphicsEngineSharedBrokerTests::newReaderLeaseOrLocalViewRePinsAfterPriorReaderRelease()
{
    // Subcase A: share() gives reader B a lease after reader A released while local frame is alive.
    {
        GraphicsEngine engine({4096U});
        auto producer = engine.registerProducer({"f2-share", 0U, 4096U}).value();
        GraphicsSharedBroker broker(engine);

        const GraphicsConnectionEpoch wEpoch = 8301U;
        const GraphicsConnectionEpoch rAEpoch = 8401U;
        const GraphicsConnectionEpoch rBEpoch = 8402U;
        QVERIFY(broker.registerPeer(kWriterPeer, wEpoch, producer, {{256U, 64U, 1U}}).hasValue());

        GraphicsSharedCreditWallet wallet(
            kWriterPeer, wEpoch, producer.context().domainId(), {{256U, 64U, 1U}});
        const auto grant = grantIntoWallet(broker, kWriterPeer, wEpoch, 256U, 64U, wallet).value();

        GraphicsFrame localFrame;
        GraphicsSubmittedLease sub;
        {
            GraphicsFrameAssembler fb(wallet.context());
            auto reg = fb.reserve<std::uint8_t>(256U, 64U).value();
            std::fill(reg.begin(), reg.end(), std::uint8_t{0x42U});
            addMonoImageFromSpan(fb, "f2", fb.seal(std::move(reg)), 256, 1);
            localFrame = std::move(fb).publish().value();
            sub = wallet.takeSubmittedLeases(localFrame)[0];
        }
        QVERIFY(broker.publish(sub.leaseId, 1U, kWriterPeer, wEpoch).hasValue());

        // 1. Reader A shares then releases while localFrame stays alive -> pin drops, state stays Shared.
        const auto readerA = broker.share(sub.allocationId, 1U, kReaderPeer1, rAEpoch).value();
        QVERIFY(broker.releaseLease(readerA.leaseId, 1U, kReaderPeer1, rAEpoch).hasValue());
        QCOMPARE(broker.backingState(sub.allocationId).value(), GraphicsBackingState::Shared);

        // 2. share() gives reader B a lease -> must re-pin the arena block.
        const auto readerB = broker.share(sub.allocationId, 1U, kReaderPeer2, rBEpoch).value();
        auto roDescB = broker.exportReadOnlyDescriptor(sub.allocationId, 1U).value();
        auto openedB = GraphicsSharedAllocation::openReadOnly(
            std::move(roDescB), readerB.mappedBytes, readerB.payloadOffset,
            readerB.payloadCapacity, readerB.alignment, 1U).value();

        // 3. Last local ref drops -> block MUST stay Shared (not Idle) while B's lease is live.
        localFrame = {};
        QCOMPARE(broker.backingState(sub.allocationId).value(), GraphicsBackingState::Shared);
        QCOMPARE(broker.backingGeneration(sub.allocationId).value(), std::uint32_t{1U});

        // 4. Regrant must be impossible while B's lease is live; B's bytes remain unchanged.
        QCOMPARE(broker.grantWriter(kWriterPeer, wEpoch, 256U, 64U).error(), GraphicsLeaseError::Capacity);
        QCOMPARE(openedB->base()[0], std::byte{0x42});
        QCOMPARE(openedB->base()[255], std::byte{0x42});
        openedB = {};

        // 5. Only after B and the writer's retained lease release does the backing return to Idle.
        QVERIFY(broker.releaseLease(readerB.leaseId, 1U, kReaderPeer2, rBEpoch).hasValue());
        QCOMPARE(broker.backingState(sub.allocationId).value(), GraphicsBackingState::Shared);
        QCOMPARE(broker.grantWriter(kWriterPeer, wEpoch, 256U, 64U).error(), GraphicsLeaseError::Capacity);
        QVERIFY(broker.releaseLease(sub.leaseId, 1U, kWriterPeer, wEpoch).hasValue());
        QCOMPARE(broker.backingState(sub.allocationId).value(), GraphicsBackingState::Idle);
        auto regrant = broker.grantWriter(kWriterPeer, wEpoch, 256U, 64U);
        QVERIFY(regrant.hasValue());
        QCOMPARE(regrant.value().allocationId, sub.allocationId);
        QCOMPARE(regrant.value().generation, std::uint32_t{2U});
    }

    // Subcase B: createLocalReaderView() re-pins after reader A released while local frame is alive.
    {
        GraphicsEngine engine({4096U});
        auto producer = engine.registerProducer({"f2-localview", 0U, 4096U}).value();
        GraphicsSharedBroker broker(engine);

        const GraphicsConnectionEpoch wEpoch = 8501U;
        const GraphicsConnectionEpoch rAEpoch = 8601U;
        QVERIFY(broker.registerPeer(kWriterPeer, wEpoch, producer, {{256U, 64U, 1U}}).hasValue());

        GraphicsSharedCreditWallet wallet(
            kWriterPeer, wEpoch, producer.context().domainId(), {{256U, 64U, 1U}});
        (void)grantIntoWallet(broker, kWriterPeer, wEpoch, 256U, 64U, wallet).value();

        GraphicsFrame localFrame;
        GraphicsSubmittedLease sub;
        {
            GraphicsFrameAssembler fb(wallet.context());
            auto reg = fb.reserve<std::uint8_t>(256U, 64U).value();
            std::fill(reg.begin(), reg.end(), std::uint8_t{0x61U});
            addMonoImageFromSpan(fb, "f2v", fb.seal(std::move(reg)), 256, 1);
            localFrame = std::move(fb).publish().value();
            sub = wallet.takeSubmittedLeases(localFrame)[0];
        }
        QVERIFY(broker.publish(sub.leaseId, 1U, kWriterPeer, wEpoch).hasValue());

        const auto readerA = broker.share(sub.allocationId, 1U, kReaderPeer1, rAEpoch).value();
        QVERIFY(broker.releaseLease(readerA.leaseId, 1U, kReaderPeer1, rAEpoch).hasValue());
        QCOMPARE(broker.backingState(sub.allocationId).value(), GraphicsBackingState::Shared);

        // createLocalReaderView() must re-pin the arena block.
        GraphicsAllocationRef localRoView = broker.createLocalReaderView(sub.allocationId, 1U).value();
        localFrame = {};

        QCOMPARE(broker.backingState(sub.allocationId).value(), GraphicsBackingState::Shared);
        QCOMPARE(broker.grantWriter(kWriterPeer, wEpoch, 256U, 64U).error(), GraphicsLeaseError::Capacity);
        QCOMPARE(localRoView->base()[0], std::byte{0x61});
        QCOMPARE(localRoView->base()[255], std::byte{0x61});

        localRoView = {};
        QCOMPARE(broker.backingState(sub.allocationId).value(), GraphicsBackingState::Shared);
        QVERIFY(broker.releaseLease(sub.leaseId, 1U, kWriterPeer, wEpoch).hasValue());
        QCOMPARE(broker.backingState(sub.allocationId).value(), GraphicsBackingState::Idle);
        auto regrant = broker.grantWriter(kWriterPeer, wEpoch, 256U, 64U);
        QVERIFY(regrant.hasValue());
        QCOMPARE(regrant.value().generation, std::uint32_t{2U});
    }
}

void GraphicsEngineSharedBrokerTests::concurrentLocalFrameDropVsBrokerLifecycleAndUnregister()
{
    // 1. 1000 iterations racing last local GraphicsFrame drop vs releaseLease / quarantine / dead-epoch proof.
    {
        GraphicsEngine engine({64U * 1024U});
        auto producer = engine.registerProducer({"f3-race", 0U, 64U * 1024U}).value();
        GraphicsSharedBroker broker(engine);

        const GraphicsConnectionEpoch wEpoch = 8701U;
        QVERIFY(broker.registerPeer(kWriterPeer, wEpoch, producer, {{256U, 64U, 4U}}).hasValue());
        GraphicsSharedCreditWallet wallet(
            kWriterPeer, wEpoch, producer.context().domainId(), {{256U, 64U, 4U}});

        for (int iter = 0; iter < 1000; ++iter)
        {
            const auto grantRes = grantIntoWallet(broker, kWriterPeer, wEpoch, 256U, 64U, wallet);
            QVERIFY(grantRes.hasValue());

            GraphicsFrame localFrame;
            GraphicsSubmittedLease sub;
            {
                GraphicsFrameAssembler fb(wallet.context());
                auto reg = fb.reserve<std::uint8_t>(256U, 64U).value();
                std::fill(reg.begin(), reg.end(), static_cast<std::uint8_t>(iter & 0xFF));
                addMonoImageFromSpan(fb, "race", fb.seal(std::move(reg)), 256, 1);
                localFrame = std::move(fb).publish().value();
                sub = wallet.takeSubmittedLeases(localFrame)[0];
            }
            QVERIFY(broker.publish(sub.leaseId, sub.generation, kWriterPeer, wEpoch).hasValue());

            const GraphicsConnectionEpoch rEpoch = 880000ULL + static_cast<std::uint64_t>(iter);
            const auto reader = broker.share(sub.allocationId, sub.generation, kReaderPeer1, rEpoch).value();

            std::atomic<bool> go{false};
            std::thread dropThread([&] {
                while (!go.load(std::memory_order_acquire)) {}
                localFrame = {};
            });
            std::thread brokerThread([&] {
                while (!go.load(std::memory_order_acquire)) {}
                if ((iter % 3) == 0)
                {
                    (void)broker.markEpochDisconnectedUncertain(kReaderPeer1, rEpoch);
                    const GraphicsDeadEpochProof proof{
                        GraphicsEpochDeathReason::ProcessExited, 9001U, 0, true};
                    (void)broker.declareEpochDead(kReaderPeer1, rEpoch, proof);
                }
                else
                {
                    (void)broker.releaseLease(reader.leaseId, reader.generation, kReaderPeer1, rEpoch);
                }
            });

            go.store(true, std::memory_order_release);
            dropThread.join();
            brokerThread.join();

            // The writer's retained lease is the last holder; its release frees or idles the backing.
            QVERIFY(broker.releaseLease(sub.leaseId, sub.generation, kWriterPeer, wEpoch).hasValue());
        }

        broker.shutdown();
        QCOMPARE(engine.stats().managedBytes, std::size_t{0U});
        QCOMPARE(engine.stats().mappedRegions, std::size_t{0U});
    }

    // 2. Producer unregistration with a backing still recorded, racing local frame drop vs releaseLease.
    {
        GraphicsEngine engine({8192U});
        GraphicsSharedBroker broker(engine);
        auto producer = engine.registerProducer({"f3-unreg", 0U, 8192U}).value();

        const GraphicsConnectionEpoch wEpoch = 8901U;
        const GraphicsConnectionEpoch rEpoch = 8902U;
        QVERIFY(broker.registerPeer(kWriterPeer, wEpoch, producer, {{256U, 64U, 2U}}).hasValue());

        GraphicsSharedCreditWallet wallet(
            kWriterPeer, wEpoch, producer.context().domainId(), {{256U, 64U, 2U}});
        (void)grantIntoWallet(broker, kWriterPeer, wEpoch, 256U, 64U, wallet).value();

        GraphicsFrame localFrame;
        GraphicsSubmittedLease sub;
        {
            GraphicsFrameAssembler fb(wallet.context());
            auto reg = fb.reserve<std::uint8_t>(256U, 64U).value();
            std::fill(reg.begin(), reg.end(), std::uint8_t{0x3CU});
            addMonoImageFromSpan(fb, "unreg", fb.seal(std::move(reg)), 256, 1);
            localFrame = std::move(fb).publish().value();
            sub = wallet.takeSubmittedLeases(localFrame)[0];
        }
        QVERIFY(broker.publish(sub.leaseId, sub.generation, kWriterPeer, wEpoch).hasValue());
        const auto reader = broker.share(sub.allocationId, sub.generation, kReaderPeer1, rEpoch).value();

        // Also create a second Idle backing owned by this producer before unregistering.
        const auto gIdle = broker.grantWriter(kWriterPeer, wEpoch, 256U, 64U).value();
        QVERIFY(broker.publish(gIdle.leaseId, 1U, kWriterPeer, wEpoch).hasValue());
        const auto rIdle = broker.share(gIdle.allocationId, 1U, kReaderPeer1, rEpoch).value();
        QVERIFY(broker.releaseLease(rIdle.leaseId, 1U, kReaderPeer1, rEpoch).hasValue());
        QVERIFY(broker.releaseLease(gIdle.leaseId, 1U, kWriterPeer, wEpoch).hasValue());
        QCOMPARE(broker.backingState(gIdle.allocationId).value(), GraphicsBackingState::Idle);

        // Unregister producer while gIdle is Idle and sub is Shared + held by localFrame.
        producer = {};
        QCOMPARE(broker.backingState(gIdle.allocationId).error(), GraphicsLeaseError::UnknownBacking);
        QCOMPARE(broker.backingState(sub.allocationId).value(), GraphicsBackingState::Shared);

        std::atomic<bool> go{false};
        std::thread dropThread([&] {
            while (!go.load(std::memory_order_acquire)) {}
            localFrame = {};
        });
        std::thread releaseThread([&] {
            while (!go.load(std::memory_order_acquire)) {}
            (void)broker.releaseLease(reader.leaseId, reader.generation, kReaderPeer1, rEpoch);
            (void)broker.releaseLease(sub.leaseId, sub.generation, kWriterPeer, wEpoch);
        });
        go.store(true, std::memory_order_release);
        dropThread.join();
        releaseThread.join();

        QCOMPARE(broker.backingState(sub.allocationId).error(), GraphicsLeaseError::UnknownBacking);
        QCOMPARE(engine.stats().managedBytes, std::size_t{0U});
        QCOMPARE(engine.stats().mappedRegions, std::size_t{0U});
    }
}

void GraphicsEngineSharedBrokerTests::concurrentAllocateAndReleaseUnderTsan()
{
    GraphicsEngine engine({64U * 1024U});
    auto p1 = engine.registerProducer({"tsan-p1", 0U, 32U * 1024U}).value();
    auto p2 = engine.registerProducer({"tsan-p2", 0U, 32U * 1024U}).value();
    GraphicsSharedBroker broker(engine);

    const GraphicsConnectionEpoch wEpoch1 = 9001U;
    const GraphicsConnectionEpoch wEpoch2 = 9002U;
    const GraphicsConnectionEpoch rEpoch1 = 9101U;
    const GraphicsConnectionEpoch rEpoch2 = 9102U;
    QVERIFY(broker.registerPeer(1U, wEpoch1, p1, {{512U, 64U, 4U}}).hasValue());
    QVERIFY(broker.registerPeer(2U, wEpoch2, p2, {{512U, 64U, 4U}}).hasValue());
    QVERIFY(broker.registerReaderPeer(3U, rEpoch1).hasValue());
    QVERIFY(broker.registerReaderPeer(4U, rEpoch2).hasValue());

    auto worker = [&](const GraphicsPeerId wPeer, const GraphicsConnectionEpoch wEpoch,
                      const GraphicsPeerId rPeer, const GraphicsConnectionEpoch rEpoch,
                      const std::uint8_t seed) {
        for (int iter = 0; iter < 40; ++iter)
        {
            auto grantRes = broker.grantWriter(wPeer, wEpoch, 512U, 64U);
            if (!grantRes) continue;
            const GraphicsWriterGrant grant = grantRes.value();

            {
                auto viewRes = broker.writableView(grant.leaseId, grant.generation, wPeer, wEpoch);
                if (viewRes)
                {
                    std::memset(viewRes.value().data, static_cast<int>(seed + iter), viewRes.value().size);
                }
            }

            if (!broker.publish(grant.leaseId, grant.generation, wPeer, wEpoch)) continue;

            GraphicsAllocationRef localView;
            if (auto viewRes = broker.createLocalReaderView(grant.allocationId, grant.generation))
            {
                localView = std::move(viewRes).value();
                QCOMPARE(localView->base()[0], std::byte{static_cast<unsigned char>(seed + iter)});
            }

            if (auto shareRes = broker.share(grant.allocationId, grant.generation, rPeer, rEpoch))
            {
                const auto rLease = shareRes.value();
                if ((iter % 3) == 0) localView = {};
                QVERIFY(broker.releaseLease(rLease.leaseId, rLease.generation, rPeer, rEpoch).hasValue());
            }
            localView = {};
            QVERIFY(broker.releaseLease(grant.leaseId, grant.generation, wPeer, wEpoch).hasValue());
        }
    };

    std::thread t1(worker, 1U, wEpoch1, 3U, rEpoch1, std::uint8_t{10U});
    std::thread t2(worker, 2U, wEpoch2, 4U, rEpoch2, std::uint8_t{80U});
    std::thread t3([&] {
        for (int i = 0; i < 60; ++i)
        {
            const auto stats = engine.stats();
            QVERIFY(stats.managedBytes <= stats.globalBudgetBytes);
            QCOMPARE(stats.quarantinedBytes, std::size_t{0U});
            std::this_thread::yield();
        }
    });

    t1.join();
    t2.join();
    t3.join();

    // Also exercise concurrent wallet reserve/publish/share/release across threads.
    {
        const GraphicsConnectionEpoch wEpoch3 = 9003U;
        const GraphicsConnectionEpoch rEpoch3 = 9103U;
        QVERIFY(broker.registerPeer(5U, wEpoch3, p1, {{256U, 64U, 4U}}).hasValue());
        QVERIFY(broker.registerReaderPeer(6U, rEpoch3).hasValue());
        GraphicsSharedCreditWallet wallet(5U, wEpoch3, p1.context().domainId(), {{256U, 64U, 4U}});

        std::thread feeder([&] {
            for (int i = 0; i < 40; ++i)
            {
                (void)grantIntoWallet(broker, 5U, wEpoch3, 256U, 64U, wallet);
                std::this_thread::yield();
            }
        });
        std::thread producerWorker([&] {
            for (int i = 0; i < 40; ++i)
            {
                GraphicsFrameAssembler fb(wallet.context());
                auto reg = fb.reserve<std::uint8_t>(256U, 64U);
                if (!reg)
                {
                    std::this_thread::yield();
                    continue;
                }
                std::fill(reg.value().begin(), reg.value().end(), std::uint8_t{55U});
                addMonoImageFromSpan(fb, "w", fb.seal(std::move(reg).value()), 256, 1);
                auto frame = std::move(fb).publish().value();
                auto subs = wallet.takeSubmittedLeases(frame);
                for (const auto& s : subs)
                {
                    if (broker.publish(s.leaseId, s.generation, 5U, wEpoch3))
                    {
                        if (auto sh = broker.share(s.allocationId, s.generation, 6U, rEpoch3))
                        {
                            QVERIFY(broker.releaseLease(
                                sh.value().leaseId, sh.value().generation, 6U, rEpoch3).hasValue());
                        }
                    }
                }
                // The writer releases its retained lease once its own frame is gone.
                frame = {};
                for (const auto& s : subs)
                {
                    (void)broker.releaseLease(s.leaseId, s.generation, 5U, wEpoch3);
                }
            }
        });
        feeder.join();
        producerWorker.join();
    }

    broker.shutdown();
    const auto end = engine.stats();
    QCOMPARE(end.writableBytes, std::size_t{0U});
    QCOMPARE(end.publishedBytes, std::size_t{0U});
    QCOMPARE(end.idleBytes, std::size_t{0U});
    QCOMPARE(end.quarantinedBytes, std::size_t{0U});
    QCOMPARE(end.managedBytes, std::size_t{0U});
    QCOMPARE(end.mappedBytes, std::size_t{0U});
    QCOMPARE(end.mappedRegions, std::size_t{0U});
    QCOMPARE(end.grantedCredits, std::size_t{0U});
}

void GraphicsEngineSharedBrokerTests::retainedFrameAndReaderViewSurviveBrokerAndEngineDestruction()
{
    // Case A: Broker destroyed before Engine; retained frames & views survive both.
    {
        GraphicsFrame retainedWriterFrame;
        GraphicsFrame retainedLocalReaderFrame;
        GraphicsAllocationRef openedRemoteView;

        {
            GraphicsEngine engine({4096U});
            {
                auto producer = engine.registerProducer({"life-a", 0U, 4096U}).value();
                GraphicsSharedBroker broker(engine);
                QVERIFY(broker.registerPeer(kWriterPeer, 10U, producer, {{256U, 64U, 1U}}).hasValue());

                GraphicsSharedCreditWallet wallet(
                    kWriterPeer, 10U, producer.context().domainId(), {{256U, 64U, 1U}});
                const GraphicsWriterGrant grant = grantIntoWallet(
                    broker, kWriterPeer, 10U, 256U, 64U, wallet).value();
                {
                    GraphicsFrameAssembler wb(wallet.context());
                    auto reg = wb.reserve<std::uint8_t>(256U, 64U).value();
                    std::fill(reg.begin(), reg.end(), std::uint8_t{0x4CU});
                    addMonoImageFromSpan(wb, "w", wb.seal(std::move(reg)), 256, 1);
                    retainedWriterFrame = std::move(wb).publish().value();
                    (void)wallet.takeSubmittedLeases(retainedWriterFrame);
                }
                QVERIFY(broker.publish(grant.leaseId, 1U, kWriterPeer, 10U).hasValue());

                auto localRo = broker.createLocalReaderView(grant.allocationId, 1U).value();
                auto roImported = GraphicsSharedAllocation::importReadOnlyBytes(localRo, 0U, 256U, 64U).value();
                GraphicsFrameAssembler rb;
                addMonoImageFromSpan(rb, "r", roImported, 256, 1);
                retainedLocalReaderFrame = std::move(rb).publish().value();

                auto desc = broker.exportReadOnlyDescriptor(grant.allocationId, 1U).value();
                openedRemoteView = GraphicsSharedAllocation::openReadOnly(
                    std::move(desc), grant.mappedBytes, grant.payloadOffset, 256U, 64U, 1U).value();

                // Broker destroys here while Engine is still alive; retained frames remain valid.
            }
            QVERIFY(engine.stats().mappedRegions == 1U);
            QVERIFY(retainedWriterFrame.isValid());
            QCOMPARE(imageBytesRef(retainedWriterFrame)[0], std::uint8_t{0x4CU});
        }

        // Both Broker and Engine are now destroyed.
        QVERIFY(retainedWriterFrame.isValid());
        QVERIFY(retainedLocalReaderFrame.isValid());
        QCOMPARE(imageBytesRef(retainedWriterFrame)[0], std::uint8_t{0x4CU});
        QCOMPARE(imageBytesRef(retainedWriterFrame)[255], std::uint8_t{0x4CU});
        QCOMPARE(imageBytesRef(retainedLocalReaderFrame)[0], std::uint8_t{0x4CU});
        QCOMPARE(imageBytesRef(retainedLocalReaderFrame)[255], std::uint8_t{0x4CU});
        QCOMPARE(openedRemoteView->base()[0], std::byte{0x4C});
        QCOMPARE(openedRemoteView->base()[255], std::byte{0x4C});

        retainedWriterFrame = {};
        retainedLocalReaderFrame = {};
        openedRemoteView = {};
    }

    // Case B: Engine destroyed before Broker; remote-only & locally-held backings do not hang or leak.
    {
        GraphicsFrame retainedReaderFrame;
        GraphicsAllocationRef openedRemoteView;
        std::unique_ptr<GraphicsSharedBroker> broker;
        {
            GraphicsEngine engine({4096U});
            broker = std::make_unique<GraphicsSharedBroker>(engine);
            auto producer = engine.registerProducer({"life-b", 0U, 4096U}).value();
            QVERIFY(broker->registerPeer(kWriterPeer, 20U, producer, {{256U, 64U, 2U}}).hasValue());

            // Backing 1: remote-only Granted (never published); must not hang ~GraphicsEngine().
            (void)broker->grantWriter(kWriterPeer, 20U, 256U, 64U).value();

            // Backing 2: Published with retained reader frame + remote opened view.
            const GraphicsWriterGrant g2 = broker->grantWriter(kWriterPeer, 20U, 256U, 64U).value();
            {
                auto view = broker->writableView(g2.leaseId, 1U, kWriterPeer, 20U).value();
                std::memset(view.data, 0x6E, 256U);
            }
            QVERIFY(broker->publish(g2.leaseId, 1U, kWriterPeer, 20U).hasValue());
            auto localRo = broker->createLocalReaderView(g2.allocationId, 1U).value();
            auto roImported = GraphicsSharedAllocation::importReadOnlyBytes(localRo, 0U, 256U, 64U).value();
            GraphicsFrameAssembler rb;
            addMonoImageFromSpan(rb, "r2", roImported, 256, 1);
            retainedReaderFrame = std::move(rb).publish().value();

            auto desc = broker->exportReadOnlyDescriptor(g2.allocationId, 1U).value();
            openedRemoteView = GraphicsSharedAllocation::openReadOnly(
                std::move(desc), g2.mappedBytes, g2.payloadOffset, 256U, 64U, 1U).value();
        }
        // Engine is gone; Broker destroys next.
        broker.reset();

        QVERIFY(retainedReaderFrame.isValid());
        QCOMPARE(imageBytesRef(retainedReaderFrame)[0], std::uint8_t{0x6EU});
        QCOMPARE(openedRemoteView->base()[255], std::byte{0x6E});
        retainedReaderFrame = {};
        openedRemoteView = {};
    }
}

void GraphicsEngineSharedBrokerTests::terminalAccountingExact()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"accounting", 0U, 4096U}).value();
    std::size_t mappedPerBacking = 0U;

    {
        GraphicsSharedBroker broker(engine);
        QVERIFY(broker.registerPeer(kWriterPeer, 100U, producer, {{256U, 64U, 2U}}).hasValue());
        QVERIFY(broker.registerReaderPeer(kReaderPeer1, 200U).hasValue());

        const GraphicsWriterGrant g1 = broker.grantWriter(kWriterPeer, 100U, 256U, 64U).value();
        mappedPerBacking = g1.mappedBytes;
        {
            const auto s = engine.stats();
            QCOMPARE(s.writableBytes, std::size_t{256U});
            QCOMPARE(s.publishedBytes, std::size_t{0U});
            QCOMPARE(s.idleBytes, std::size_t{0U});
            QCOMPARE(s.quarantinedBytes, std::size_t{0U});
            QCOMPARE(s.managedBytes, std::size_t{256U});
            QCOMPARE(s.mappedBytes, mappedPerBacking);
            QCOMPARE(s.mappedIdleBytes, std::size_t{0U});
            QCOMPARE(s.mappedRegions, std::size_t{1U});
            QCOMPARE(s.grantedCredits, std::size_t{1U});
        }

        QVERIFY(broker.publish(g1.leaseId, 1U, kWriterPeer, 100U).hasValue());
        {
            const auto s = engine.stats();
            QCOMPARE(s.writableBytes, std::size_t{0U});
            QCOMPARE(s.publishedBytes, std::size_t{256U});
            QCOMPARE(s.managedBytes, std::size_t{256U});
            QCOMPARE(s.grantedCredits, std::size_t{0U});
        }

        const GraphicsReaderLease r1 = broker.share(g1.allocationId, 1U, kReaderPeer1, 200U).value();
        QVERIFY(broker.releaseLease(r1.leaseId, 1U, kReaderPeer1, 200U).hasValue());
        QCOMPARE(engine.stats().publishedBytes, std::size_t{256U}); // retained by the writer lease
        QVERIFY(broker.releaseLease(g1.leaseId, 1U, kWriterPeer, 100U).hasValue());
        {
            const auto s = engine.stats();
            QCOMPARE(s.publishedBytes, std::size_t{0U});
            QCOMPARE(s.idleBytes, std::size_t{256U});
            QCOMPARE(s.mappedBytes, mappedPerBacking);
            QCOMPARE(s.mappedIdleBytes, mappedPerBacking);
            QCOMPARE(s.mappedRegions, std::size_t{1U});
            QCOMPARE(s.managedBytes, std::size_t{256U});
        }

        // Grant g2 (reuses idle g1) + allocate a second backing g3, then quarantine g3.
        const GraphicsWriterGrant g2 = broker.grantWriter(kWriterPeer, 100U, 256U, 64U).value();
        QCOMPARE(g2.allocationId, g1.allocationId);
        const GraphicsWriterGrant g3 = broker.grantWriter(kWriterPeer, 100U, 256U, 64U).value();
        QVERIFY(g3.allocationId != g2.allocationId);
        {
            const auto s = engine.stats();
            QCOMPARE(s.writableBytes, std::size_t{512U});
            QCOMPARE(s.idleBytes, std::size_t{0U});
            QCOMPARE(s.mappedBytes, mappedPerBacking * 2U);
            QCOMPARE(s.mappedRegions, std::size_t{2U});
            QCOMPARE(s.grantedCredits, std::size_t{2U});
        }

        // Broker destruction retires everything and balances all engine counters to 0.
    }

    const auto end = engine.stats();
    QCOMPARE(end.writableBytes, std::size_t{0U});
    QCOMPARE(end.publishedBytes, std::size_t{0U});
    QCOMPARE(end.idleBytes, std::size_t{0U});
    QCOMPARE(end.quarantinedBytes, std::size_t{0U});
    QCOMPARE(end.adoptedBytes, std::size_t{0U});
    QCOMPARE(end.borrowedBytes, std::size_t{0U});
    QCOMPARE(end.managedBytes, std::size_t{0U});
    QCOMPARE(end.mappedBytes, std::size_t{0U});
    QCOMPARE(end.mappedIdleBytes, std::size_t{0U});
    QCOMPARE(end.mappedRegions, std::size_t{0U});
    QCOMPARE(end.grantedCredits, std::size_t{0U});
    QCOMPARE(end.producers.size(), std::size_t{1U});
    QCOMPARE(end.producers[0].managedBytes, std::size_t{0U});
    QCOMPARE(end.producers[0].mappedRegions, std::size_t{0U});
    QCOMPARE(end.producers[0].grantedCredits, std::size_t{0U});
}

void GraphicsEngineSharedBrokerTests::writerRetentionBlocksRegrantUntilWriterReleases()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"writer-retention", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    const GraphicsConnectionEpoch writerEpoch = 11001U;
    QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch, producer, {{256U, 64U, 1U}}).hasValue());

    GraphicsSharedCreditWallet wallet(kWriterPeer, writerEpoch, producer.context().domainId(), {{256U, 64U, 1U}});
    const GraphicsWriterGrant grant = grantIntoWallet(broker, kWriterPeer, writerEpoch, 256U, 64U, wallet).value();

    // The writer keeps its own published frame, which aliases the backing's storage.
    GraphicsFrame writerFrame;
    {
        GraphicsFrameAssembler fb(wallet.context());
        auto reg = fb.reserve<std::uint8_t>(256U, 64U).value();
        std::fill(reg.begin(), reg.end(), std::uint8_t{0x31U});
        addMonoImageFromSpan(fb, "w", fb.seal(std::move(reg)), 256, 1);
        writerFrame = std::move(fb).publish().value();
    }
    const auto subs = wallet.takeSubmittedLeases(writerFrame);
    QCOMPARE(subs.size(), std::size_t{1U});
    QVERIFY(broker.publish(grant.leaseId, grant.generation, kWriterPeer, writerEpoch).hasValue());

    // A local reader view comes and goes; the writer's retained lease alone keeps the backing pinned.
    {
        auto view = broker.createLocalReaderView(grant.allocationId, grant.generation).value();
        QCOMPARE(view->base()[0], std::byte{0x31});
    }
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Shared);
    QCOMPARE(broker.activeLeaseCount(grant.allocationId), std::size_t{1U});
    QCOMPARE(broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).error(), GraphicsLeaseError::Capacity);
    QCOMPARE(broker.backingGeneration(grant.allocationId).value(), grant.generation);
    QCOMPARE(imageBytesRef(writerFrame)[0], std::uint8_t{0x31U});
    QCOMPARE(imageBytesRef(writerFrame)[255], std::uint8_t{0x31U});

    // Dropping the frame does not end retention; only the writer's explicit release does.
    writerFrame = {};
    QCOMPARE(broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).error(), GraphicsLeaseError::Capacity);
    QVERIFY(broker.releaseLease(grant.leaseId, grant.generation, kWriterPeer, writerEpoch).hasValue());
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Idle);
    const auto regrant = broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U);
    QVERIFY(regrant.hasValue());
    QCOMPARE(regrant.value().allocationId, grant.allocationId);
    QCOMPARE(regrant.value().generation, grant.generation + 1U);
}

void GraphicsEngineSharedBrokerTests::writableDescriptorExportIsBoundToTheActiveWriterLease()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"writable-export", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    const GraphicsConnectionEpoch writerEpoch = 11101U;
    const GraphicsConnectionEpoch otherEpoch = 11102U;
    QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch, producer, {{256U, 64U, 1U}}).hasValue());
    QVERIFY(broker.registerReaderPeer(kReaderPeer1, otherEpoch).hasValue());
    const GraphicsWriterGrant grant = broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).value();

    QCOMPARE(broker.exportWritableDescriptor(0U, 1U, kWriterPeer, writerEpoch).error(), GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.exportWritableDescriptor(grant.leaseId, 0U, kWriterPeer, writerEpoch).error(),
             GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.exportWritableDescriptor(grant.leaseId, 2U, kWriterPeer, writerEpoch).error(),
             GraphicsLeaseError::StaleGeneration);
    QCOMPARE(broker.exportWritableDescriptor(grant.leaseId, 1U, kReaderPeer1, writerEpoch).error(),
             GraphicsLeaseError::WrongPeer);
    QCOMPARE(broker.exportWritableDescriptor(grant.leaseId, 1U, kWriterPeer, otherEpoch).error(),
             GraphicsLeaseError::WrongEpoch);
    QCOMPARE(broker.exportWritableDescriptor(999999ULL, 1U, kWriterPeer, writerEpoch).error(),
             GraphicsLeaseError::UnknownLease);

    // The owner's descriptor maps writable, and its stores are visible through the broker's own view.
    auto exported = broker.exportWritableDescriptor(grant.leaseId, grant.generation, kWriterPeer, writerEpoch);
    QVERIFY(exported.hasValue());
    const GraphicsSharedAllocation::SharedLayout layout{grant.mappedBytes, grant.payloadOffset, grant.classBytes, grant.alignment};
    auto mapping = GraphicsSharedAllocation::mapBacking(std::move(exported).value(), layout, true);
    QVERIFY(mapping.hasValue());
    auto bound = GraphicsSharedAllocation::bindWritable(mapping.value(), layout, grant.generation, 77U);
    QVERIFY(bound.hasValue());
    QCOMPARE(bound.value()->state(), GraphicsAllocationState::Writable);
    QCOMPARE(bound.value()->generation(), grant.generation);
    std::memset(const_cast<std::byte*>(bound.value()->base()), 0x6B, 256U);
    {
        auto view = broker.writableView(grant.leaseId, grant.generation, kWriterPeer, writerEpoch).value();
        QCOMPARE(view.data[0], std::byte{0x6B});
        QCOMPARE(view.data[255], std::byte{0x6B});
    }

    // After publication the lease can no longer obtain a writable descriptor.
    QVERIFY(broker.publish(grant.leaseId, grant.generation, kWriterPeer, writerEpoch).hasValue());
    QCOMPARE(broker.exportWritableDescriptor(grant.leaseId, grant.generation, kWriterPeer, writerEpoch).error(),
             GraphicsLeaseError::AlreadyReleased);
    bound = GraphicsFrameError::NoError;
    mapping = GraphicsFrameError::NoError;
}

void GraphicsEngineSharedBrokerTests::reuseOnlyGrantNeverAllocates()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"reuse-only", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    constexpr GraphicsPeerId kOtherWriter = 102;
    const GraphicsConnectionEpoch epochA = 12001U;
    const GraphicsConnectionEpoch epochB = 12002U;
    QVERIFY(broker.registerPeer(kWriterPeer, epochA, producer, {{256U, 64U, 2U}}).hasValue());
    QVERIFY(broker.registerPeer(kOtherWriter, epochB, producer, {{256U, 64U, 2U}}).hasValue());

    // Nothing Idle: a reuse-only grant fails with Capacity and allocates nothing.
    QCOMPARE(broker.grantWriter(kWriterPeer, epochA, 256U, 64U, true).error(), GraphicsLeaseError::Capacity);
    QCOMPARE(engine.stats().managedBytes, std::size_t{0U});

    const GraphicsWriterGrant first = broker.grantWriter(kWriterPeer, epochA, 256U, 64U).value();
    QVERIFY(first.newBacking);
    QVERIFY(broker.releaseLease(first.leaseId, first.generation, kWriterPeer, epochA).hasValue());
    QCOMPARE(broker.backingState(first.allocationId).value(), GraphicsBackingState::Idle);

    // Two writers of the producer contend for the one Idle backing: the first regrants it, the second gets Capacity
    // instead of a new backing.
    const GraphicsWriterGrant reused = broker.grantWriter(kOtherWriter, epochB, 256U, 64U, true).value();
    QCOMPARE(reused.allocationId, first.allocationId);
    QVERIFY(!reused.newBacking);
    QVERIFY(reused.needsInstall);
    QCOMPARE(broker.grantWriter(kWriterPeer, epochA, 256U, 64U, true).error(), GraphicsLeaseError::Capacity);
    QCOMPARE(engine.stats().managedBytes, std::size_t{256U});

    // The refused reuse-only grants kept no slot: the class still admits its two ordinary grants.
    QVERIFY(broker.grantWriter(kWriterPeer, epochA, 256U, 64U).hasValue());
    QVERIFY(broker.grantWriter(kWriterPeer, epochA, 256U, 64U).hasValue());
    QCOMPARE(broker.grantWriter(kWriterPeer, epochA, 256U, 64U).error(), GraphicsLeaseError::Capacity);
}

void GraphicsEngineSharedBrokerTests::lostWriterEpochLeavesTheNextWritersGrantAlone()
{
    // The replacement process of a hung writer regrants the backing that the hung one still maps.
    for (const bool declareOnly : {false, true})
    {
        GraphicsEngine engine({4096U});
        auto producer = engine.registerProducer({"replaced-writer", 0U, 4096U}).value();
        GraphicsSharedBroker broker(engine);
        constexpr GraphicsPeerId kReplacement = 102;
        const GraphicsConnectionEpoch oldEpoch = 12101U;
        const GraphicsConnectionEpoch newEpoch = 12102U;
        const GraphicsConnectionEpoch readerEpoch = 12103U;
        const GraphicsDeadEpochProof proof{GraphicsEpochDeathReason::ProcessExited, 4401U, 0, true};
        QVERIFY(broker.registerPeer(kWriterPeer, oldEpoch, producer, {{256U, 64U, 1U}}).hasValue());
        QVERIFY(broker.registerPeer(kReplacement, newEpoch, producer, {{256U, 64U, 1U}}).hasValue());
        QVERIFY(broker.registerReaderPeer(kReaderPeer1, readerEpoch).hasValue());
        const auto first = broker.grantWriter(kWriterPeer, oldEpoch, 256U, 64U).value();
        QVERIFY(broker.releaseLease(first.leaseId, first.generation, kWriterPeer, oldEpoch).hasValue());
        const auto next = broker.grantWriter(kReplacement, newEpoch, 256U, 64U).value();
        QCOMPARE(next.allocationId, first.allocationId);

        if (!declareOnly)
        {
            QVERIFY(broker.markEpochDisconnectedUncertain(kWriterPeer, oldEpoch).hasValue());
            QCOMPARE(broker.backingState(next.allocationId).value(), GraphicsBackingState::Granted);
            QCOMPARE(broker.quarantinedBackingCount(), std::size_t{0U});
        }
        QVERIFY(broker.publish(next.leaseId, next.generation, kReplacement, newEpoch).hasValue());
        const auto reader = broker.share(next.allocationId, next.generation, kReaderPeer1, readerEpoch).value();
        QVERIFY(broker.releaseLease(next.leaseId, next.generation, kReplacement, newEpoch).hasValue());
        // The writer released its lease; the frame still belongs to its reader.
        QVERIFY(broker.declareEpochDead(kWriterPeer, oldEpoch, proof).hasValue());
        QCOMPARE(broker.backingState(next.allocationId).value(), GraphicsBackingState::Shared);
        QVERIFY(broker.releaseLease(reader.leaseId, reader.generation, kReaderPeer1, readerEpoch).hasValue());
        QCOMPARE(broker.backingState(next.allocationId).value(), GraphicsBackingState::Idle);
        const auto again = broker.grantWriter(kReplacement, newEpoch, 256U, 64U).value();
        QCOMPARE(again.allocationId, next.allocationId);
        QVERIFY(!again.needsInstall);
    }
}

void GraphicsEngineSharedBrokerTests::releasedBackingWaitsForTheUncertainWriterThatMapsIt()
{
    // The order in which the replacement lets go and the old writer disconnects does not matter.
    enum class Holder { Writer, Reader, LocalFrameOnly };
    for (const Holder holder : {Holder::Writer, Holder::Reader, Holder::LocalFrameOnly})
    {
        GraphicsEngine engine({512U});
        auto producer = engine.registerProducer({"uncertain-release", 0U, 512U}).value();
        GraphicsSharedBroker broker(engine);
        auto capacitySignals = std::make_shared<std::atomic<int>>(0);
        const auto capacity = broker.setCapacityAvailableCallback({capacitySignals, [](void* context) noexcept {
            ++*static_cast<std::atomic<int>*>(context);
        }});
        QVERIFY(capacity.hasValue());
        constexpr GraphicsPeerId kReplacement = 102;
        const GraphicsConnectionEpoch oldEpoch = 12201U;
        const GraphicsConnectionEpoch newEpoch = 12202U;
        const GraphicsConnectionEpoch readerEpoch = 12203U;
        const GraphicsDeadEpochProof proof{GraphicsEpochDeathReason::ProcessExited, 4402U, 0, true};
        QVERIFY(broker.registerPeer(kWriterPeer, oldEpoch, producer, {{256U, 64U, 1U}}).hasValue());
        QVERIFY(broker.registerPeer(kReplacement, newEpoch, producer, {{256U, 64U, 1U}}).hasValue());
        QVERIFY(broker.registerReaderPeer(kReaderPeer1, readerEpoch).hasValue());
        const auto first = broker.grantWriter(kWriterPeer, oldEpoch, 256U, 64U).value();
        QVERIFY(broker.releaseLease(first.leaseId, first.generation, kWriterPeer, oldEpoch).hasValue());
        const auto next = broker.grantWriter(kReplacement, newEpoch, 256U, 64U).value();
        QCOMPARE(next.allocationId, first.allocationId);

        if (holder == Holder::LocalFrameOnly)
        {
            // Every lease is gone and only a frame of this process keeps the block when the old writer disconnects.
            auto view = broker.writableView(next.leaseId, next.generation, kReplacement, newEpoch).value();
            QVERIFY(broker.releaseLease(next.leaseId, next.generation, kReplacement, newEpoch).hasValue());
            QVERIFY(broker.markEpochDisconnectedUncertain(kWriterPeer, oldEpoch).hasValue());
        }
        else
        {
            QVERIFY(broker.markEpochDisconnectedUncertain(kWriterPeer, oldEpoch).hasValue());
            QCOMPARE(engine.stats().quarantinedBytes, std::size_t{0U});
            capacitySignals->store(0);
            if (holder == Holder::Reader)
            {
                QVERIFY(broker.publish(next.leaseId, next.generation, kReplacement, newEpoch).hasValue());
                const auto reader = broker.share(next.allocationId, next.generation, kReaderPeer1, readerEpoch).value();
                QVERIFY(broker.releaseLease(next.leaseId, next.generation, kReplacement, newEpoch).hasValue());
                QCOMPARE(broker.backingState(next.allocationId).value(), GraphicsBackingState::Shared);
                QVERIFY(broker.releaseLease(reader.leaseId, reader.generation, kReaderPeer1, readerEpoch).hasValue());
            }
            else
            {
                QVERIFY(broker.releaseLease(next.leaseId, next.generation, kReplacement, newEpoch).hasValue());
            }
            QCOMPARE(capacitySignals->load(), 1);
        }
        QCOMPARE(broker.backingState(next.allocationId).value(), GraphicsBackingState::Retiring);
        QCOMPARE(broker.quarantinedBackingCount(), std::size_t{1U});
        QCOMPARE(engine.stats().quarantinedBytes, std::size_t{256U});
        QCOMPARE(engine.stats().idleBytes, std::size_t{0U});

        // The replacement got its only slot back, but neither a shrink nor a full budget frees the quarantined block.
        const auto fresh = broker.grantWriter(kReplacement, newEpoch, 256U, 64U).value();
        QVERIFY(fresh.allocationId != next.allocationId);
        QVERIFY(broker.setClassTargets(kReplacement, newEpoch, {{256U, 64U, 1U}, {128U, 64U, 1U}}).hasValue());
        QCOMPARE(broker.grantWriter(kReplacement, newEpoch, 128U, 64U).error(), GraphicsLeaseError::Capacity);
        QVERIFY(broker.setClassTargets(kReplacement, newEpoch, {{256U, 64U, 0U}, {128U, 64U, 0U}}).hasValue());
        QCOMPARE(broker.retireExcessBackings(kReplacement, newEpoch).value().retiredBackings, std::size_t{0U});
        QCOMPARE(broker.backingState(next.allocationId).value(), GraphicsBackingState::Retiring);
        QCOMPARE(engine.stats().quarantinedBytes, std::size_t{256U});
        QCOMPARE(engine.stats().mappedRegions, std::size_t{2U});

        QVERIFY(broker.declareEpochDead(kWriterPeer, oldEpoch, proof).hasValue());
        QCOMPARE(broker.backingState(next.allocationId).error(), GraphicsLeaseError::UnknownBacking);
        QCOMPARE(engine.stats().quarantinedBytes, std::size_t{0U});
        QCOMPARE(engine.stats().mappedRegions, std::size_t{1U});
        QCOMPARE(broker.backingState(fresh.allocationId).value(), GraphicsBackingState::Granted);
    }
}

void GraphicsEngineSharedBrokerTests::everyUncertainWriterMustBeProvenDead()
{
    // Two writers that map one backing disconnect in either order and are proven dead in either order.
    for (const bool ownerDisconnectsFirst : {false, true})
    {
        for (const bool ownerDiesFirst : {false, true})
        {
            GraphicsEngine engine({4096U});
            auto producer = engine.registerProducer({"two-uncertain", 0U, 4096U}).value();
            GraphicsSharedBroker broker(engine);
            constexpr GraphicsPeerId kReplacement = 102;
            struct Epoch { GraphicsPeerId peer; GraphicsConnectionEpoch epoch; GraphicsDeadEpochProof proof; };
            const Epoch old{kWriterPeer, 12401U, {GraphicsEpochDeathReason::ProcessExited, 4404U, 0, true}};
            const Epoch owner{kReplacement, 12402U, {GraphicsEpochDeathReason::ProcessExited, 4405U, 0, true}};
            QVERIFY(broker.registerPeer(old.peer, old.epoch, producer, {{256U, 64U, 1U}}).hasValue());
            QVERIFY(broker.registerPeer(owner.peer, owner.epoch, producer, {{256U, 64U, 1U}}).hasValue());
            const auto first = broker.grantWriter(old.peer, old.epoch, 256U, 64U).value();
            QVERIFY(broker.releaseLease(first.leaseId, first.generation, old.peer, old.epoch).hasValue());
            const auto next = broker.grantWriter(owner.peer, owner.epoch, 256U, 64U).value();
            QCOMPARE(next.allocationId, first.allocationId);

            const Epoch& lostFirst = ownerDisconnectsFirst ? owner : old;
            const Epoch& lostSecond = ownerDisconnectsFirst ? old : owner;
            QVERIFY(broker.markEpochDisconnectedUncertain(lostFirst.peer, lostFirst.epoch).hasValue());
            QVERIFY(broker.markEpochDisconnectedUncertain(lostSecond.peer, lostSecond.epoch).hasValue());
            QCOMPARE(engine.stats().quarantinedBytes, std::size_t{256U});

            const Epoch& deadFirst = ownerDiesFirst ? owner : old;
            const Epoch& deadSecond = ownerDiesFirst ? old : owner;
            QVERIFY(broker.declareEpochDead(deadFirst.peer, deadFirst.epoch, deadFirst.proof).hasValue());
            QCOMPARE(broker.backingState(next.allocationId).value(), GraphicsBackingState::Retiring);
            QCOMPARE(broker.quarantinedBackingCount(), std::size_t{1U});
            QCOMPARE(engine.stats().quarantinedBytes, std::size_t{256U});
            QCOMPARE(engine.stats().mappedRegions, std::size_t{1U});
            QVERIFY(broker.declareEpochDead(deadSecond.peer, deadSecond.epoch, deadSecond.proof).hasValue());
            QCOMPARE(broker.backingState(next.allocationId).error(), GraphicsLeaseError::UnknownBacking);
            QCOMPARE(engine.stats().managedBytes, std::size_t{0U});
        }
    }
}

void GraphicsEngineSharedBrokerTests::regrantRefusedInItsGapReturnsTheBacking()
{
    constexpr GraphicsPeerId kReplacement = 102;
    const GraphicsConnectionEpoch oldEpoch = 12301U;
    const GraphicsConnectionEpoch newEpoch = 12302U;
    for (const bool disconnect : {false, true})
    {
        GraphicsEngine engine({4096U});
        auto producer = engine.registerProducer({"regrant-gap", 0U, 4096U}).value();
        GraphicsSharedBroker broker(engine);
        QVERIFY(broker.registerPeer(kWriterPeer, oldEpoch, producer, {{256U, 64U, 1U}}).hasValue());
        QVERIFY(broker.registerPeer(kReplacement, newEpoch, producer, {{256U, 64U, 1U}}).hasValue());
        const auto first = broker.grantWriter(kWriterPeer, oldEpoch, 256U, 64U).value();
        QVERIFY(broker.releaseLease(first.leaseId, first.generation, kWriterPeer, oldEpoch).hasValue());

        if (disconnect)
        {
            // The old writer disconnects inside the gap: its backing is quarantined and the grant takes a new one.
            const graphics_backend_testing::ScopedRegrantGap gap([](void* context) {
                QVERIFY(static_cast<GraphicsSharedBroker*>(context)->markEpochDisconnectedUncertain(kWriterPeer, 12301U).hasValue());
            }, &broker);
            const auto next = broker.grantWriter(kReplacement, newEpoch, 256U, 64U).value();
            QVERIFY(next.allocationId != first.allocationId);
            QCOMPARE(broker.backingState(first.allocationId).value(), GraphicsBackingState::Retiring);
            QCOMPARE(engine.stats().quarantinedBytes, std::size_t{256U});
            const GraphicsDeadEpochProof proof{GraphicsEpochDeathReason::ProcessExited, 4403U, 0, true};
            QVERIFY(broker.declareEpochDead(kWriterPeer, oldEpoch, proof).hasValue());
            QCOMPARE(broker.backingState(first.allocationId).error(), GraphicsLeaseError::UnknownBacking);
            QCOMPARE(engine.stats().managedBytes, std::size_t{256U});
        }
        else
        {
            // The class is deactivated inside the gap: the grant is refused and the arena takes its pin back.
            {
                const graphics_backend_testing::ScopedRegrantGap gap([](void* context) {
                    QVERIFY(static_cast<GraphicsSharedBroker*>(context)->setClassTargets(kReplacement, 12302U, {{256U, 64U, 0U}}).hasValue());
                }, &broker);
                QCOMPARE(broker.grantWriter(kReplacement, newEpoch, 256U, 64U).error(), GraphicsLeaseError::Capacity);
            }
            QCOMPARE(broker.backingState(first.allocationId).value(), GraphicsBackingState::Idle);
            QCOMPARE(engine.stats().idleBytes, std::size_t{256U});
            const auto again = broker.grantWriter(kWriterPeer, oldEpoch, 256U, 64U, true).value();
            QCOMPARE(again.allocationId, first.allocationId);
        }
    }
}

void GraphicsEngineSharedBrokerTests::closeEpochRequiresEveryHolderReleased()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"close-epoch", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    const GraphicsConnectionEpoch writerEpoch = 11201U;
    const GraphicsConnectionEpoch readerEpoch = 11202U;
    QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch, producer, {{256U, 64U, 1U}}).hasValue());
    QVERIFY(broker.registerReaderPeer(kReaderPeer1, readerEpoch).hasValue());

    QCOMPARE(broker.closeEpoch(0U, writerEpoch).error(), GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.closeEpoch(kWriterPeer, 999999ULL).error(), GraphicsLeaseError::WrongEpoch);
    QCOMPARE(broker.closeEpoch(kReaderPeer1, writerEpoch).error(), GraphicsLeaseError::WrongPeer);

    const GraphicsWriterGrant grant = broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).value();
    QCOMPARE(broker.closeEpoch(kWriterPeer, writerEpoch).error(), GraphicsLeaseError::OutstandingHolders);
    QVERIFY(broker.publish(grant.leaseId, grant.generation, kWriterPeer, writerEpoch).hasValue());
    const GraphicsReaderLease reader = broker.share(
        grant.allocationId, grant.generation, kReaderPeer1, readerEpoch).value();
    QCOMPARE(broker.closeEpoch(kReaderPeer1, readerEpoch).error(), GraphicsLeaseError::OutstandingHolders);
    QCOMPARE(broker.closeEpoch(kWriterPeer, writerEpoch).error(), GraphicsLeaseError::OutstandingHolders);

    QVERIFY(broker.releaseLease(reader.leaseId, reader.generation, kReaderPeer1, readerEpoch).hasValue());
    QVERIFY(broker.closeEpoch(kReaderPeer1, readerEpoch).hasValue());
    QCOMPARE(broker.closeEpoch(kWriterPeer, writerEpoch).error(), GraphicsLeaseError::OutstandingHolders);
    QVERIFY(broker.releaseLease(grant.leaseId, grant.generation, kWriterPeer, writerEpoch).hasValue());
    QVERIFY(broker.closeEpoch(kWriterPeer, writerEpoch).hasValue());

    // A closed epoch is final: no new grants or leases, no reuse of the epoch, no second close.
    QCOMPARE(broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).error(), GraphicsLeaseError::Disconnected);
    QCOMPARE(broker.registerPeer(kWriterPeer, writerEpoch, producer, {{256U, 64U, 1U}}).error(),
             GraphicsLeaseError::EpochReused);
    QCOMPARE(broker.closeEpoch(kWriterPeer, writerEpoch).error(), GraphicsLeaseError::WrongEpoch);

    // The Idle backing is no longer installed for the closed epoch: a new epoch must install it again.
    const GraphicsConnectionEpoch nextEpoch = 11203U;
    QVERIFY(broker.registerPeer(kWriterPeer, nextEpoch, producer, {{256U, 64U, 1U}}).hasValue());
    const auto regrant = broker.grantWriter(kWriterPeer, nextEpoch, 256U, 64U).value();
    QCOMPARE(regrant.allocationId, grant.allocationId);
    QCOMPARE(regrant.needsInstall, true);

    // An uncertainly disconnected epoch cannot be closed cleanly.
    QVERIFY(broker.markEpochDisconnectedUncertain(kWriterPeer, nextEpoch).hasValue());
    QCOMPARE(broker.closeEpoch(kWriterPeer, nextEpoch).error(), GraphicsLeaseError::InvalidState);
}

void GraphicsEngineSharedBrokerTests::freedBackingCallbackNamesInstalledPeers()
{
    GraphicsEngine engine({512U});
    auto p1 = engine.registerProducer({"freed-p1", 0U, 512U}).value();
    auto p2 = engine.registerProducer({"freed-p2", 0U, 512U}).value();
    GraphicsSharedBroker broker(engine);

    struct FreedCollector
    {
        std::mutex mutex;
        std::vector<GraphicsFreedBacking> entries;

        static void notify(void* const ctx, const GraphicsFreedBacking freed) noexcept
        {
            auto* self = static_cast<FreedCollector*>(ctx);
            std::lock_guard<std::mutex> lock(self->mutex);
            self->entries.push_back(freed);
        }
    };
    auto collector = std::make_shared<FreedCollector>();
    auto reg = broker.setBackingFreedCallback(
        GraphicsSharedBroker::BackingFreedCallback{collector, &FreedCollector::notify});
    QVERIFY(reg.hasValue());

    const GraphicsConnectionEpoch w1Epoch = 11301U;
    const GraphicsConnectionEpoch w2Epoch = 11302U;
    const GraphicsConnectionEpoch rEpoch = 11303U;
    QVERIFY(broker.registerPeer(1U, w1Epoch, p1, {{256U, 64U, 2U}}).hasValue());
    QVERIFY(broker.registerPeer(2U, w2Epoch, p2, {{512U, 64U, 1U}}).hasValue());
    QVERIFY(broker.registerReaderPeer(3U, rEpoch).hasValue());

    const auto g1 = broker.grantWriter(1U, w1Epoch, 256U, 64U).value();
    QVERIFY(broker.publish(g1.leaseId, 1U, 1U, w1Epoch).hasValue());
    const auto r1 = broker.share(g1.allocationId, 1U, 3U, rEpoch).value();
    QVERIFY(broker.releaseLease(r1.leaseId, 1U, 3U, rEpoch).hasValue());
    QVERIFY(broker.releaseLease(g1.leaseId, 1U, 1U, w1Epoch).hasValue());
    QCOMPARE(broker.backingState(g1.allocationId).value(), GraphicsBackingState::Idle);
    {
        std::lock_guard<std::mutex> lock(collector->mutex);
        QVERIFY(collector->entries.empty());
    }

    // Granting 512 bytes on p2 evicts the Idle backing; the callback emits one record per installed peer/epoch.
    QVERIFY(broker.grantWriter(2U, w2Epoch, 512U, 64U).hasValue());
    QCOMPARE(broker.backingState(g1.allocationId).error(), GraphicsLeaseError::UnknownBacking);
    std::lock_guard<std::mutex> lock(collector->mutex);
    QCOMPARE(collector->entries.size(), std::size_t{2U});
    bool sawWriter = false;
    bool sawReader = false;
    for (const auto& entry : collector->entries)
    {
        QCOMPARE(entry.allocationId, g1.allocationId);
        sawWriter = sawWriter || (entry.peerId == 1U && entry.epoch == w1Epoch);
        sawReader = sawReader || (entry.peerId == 3U && entry.epoch == rEpoch);
    }
    QVERIFY(sawWriter);
    QVERIFY(sawReader);
}

void GraphicsEngineSharedBrokerTests::leaseRecordsStayBoundedAcrossAcquireReleaseCycles()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"bounded-leases", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);

    const GraphicsConnectionEpoch writerEpoch = 11401U;
    const GraphicsConnectionEpoch readerEpoch = 11501U;
    QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch, producer, {{256U, 64U, 2U}}).hasValue());
    QVERIFY(broker.registerReaderPeer(kReaderPeer1, readerEpoch).hasValue());
    QCOMPARE(broker.leaseRecordCount(), std::size_t{0U});

    GraphicsLeaseId lastWriterLease = 0;
    GraphicsLeaseId lastReaderLease = 0;
    constexpr int kCycles = 1500;
    for (int cycle = 0; cycle < kCycles; ++cycle)
    {
        const auto grant = broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).value();
        QCOMPARE(broker.leaseRecordCount(), std::size_t{1U});
        QVERIFY(broker.publish(grant.leaseId, grant.generation, kWriterPeer, writerEpoch).hasValue());
        const auto reader = broker.share(grant.allocationId, grant.generation, kReaderPeer1, readerEpoch).value();
        QCOMPARE(broker.leaseRecordCount(), std::size_t{2U});

        QVERIFY(broker.releaseLease(reader.leaseId, reader.generation, kReaderPeer1, readerEpoch).hasValue());
        QCOMPARE(broker.leaseRecordCount(), std::size_t{1U});
        QVERIFY(broker.releaseLease(grant.leaseId, grant.generation, kWriterPeer, writerEpoch).hasValue());
        QCOMPARE(broker.leaseRecordCount(), std::size_t{0U});

        lastWriterLease = grant.leaseId;
        lastReaderLease = reader.leaseId;
    }

    // Released ids keep reporting AlreadyReleased without retained tombstones, while never-issued ids stay UnknownLease.
    QCOMPARE(broker.releaseLease(lastWriterLease, 1U, kWriterPeer, writerEpoch).error(),
             GraphicsLeaseError::AlreadyReleased);
    QCOMPARE(broker.releaseLease(lastReaderLease, 1U, kReaderPeer1, readerEpoch).error(),
             GraphicsLeaseError::AlreadyReleased);
    QCOMPARE(broker.writableView(lastWriterLease, 1U, kWriterPeer, writerEpoch).error(),
             GraphicsLeaseError::AlreadyReleased);
    QCOMPARE(broker.publish(lastWriterLease, 1U, kWriterPeer, writerEpoch).error(),
             GraphicsLeaseError::AlreadyReleased);
    QCOMPARE(broker.exportWritableDescriptor(lastWriterLease, 1U, kWriterPeer, writerEpoch).error(),
             GraphicsLeaseError::AlreadyReleased);
    const GraphicsLeaseId neverIssued = lastReaderLease + 1U;
    QCOMPARE(broker.releaseLease(neverIssued, 1U, kReaderPeer1, readerEpoch).error(),
             GraphicsLeaseError::UnknownLease);
    QCOMPARE(broker.writableView(neverIssued, 1U, kWriterPeer, writerEpoch).error(),
             GraphicsLeaseError::UnknownLease);

    // Dead-epoch cleanup also erases the epoch's lease records instead of keeping tombstones.
    const GraphicsConnectionEpoch deadEpoch = 11601U;
    QVERIFY(broker.registerReaderPeer(kReaderPeer2, deadEpoch).hasValue());
    const auto gDead = broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).value();
    QVERIFY(broker.publish(gDead.leaseId, gDead.generation, kWriterPeer, writerEpoch).hasValue());
    const auto rDead = broker.share(gDead.allocationId, gDead.generation, kReaderPeer2, deadEpoch).value();
    QCOMPARE(broker.leaseRecordCount(), std::size_t{2U});
    QVERIFY(broker.markEpochDisconnectedUncertain(kReaderPeer2, deadEpoch).hasValue());
    const GraphicsDeadEpochProof proof{GraphicsEpochDeathReason::ProcessExited, 4400U, 0, true};
    QVERIFY(broker.declareEpochDead(kReaderPeer2, deadEpoch, proof).hasValue());
    QCOMPARE(broker.leaseRecordCount(), std::size_t{1U});
    QCOMPARE(broker.releaseLease(rDead.leaseId, rDead.generation, kReaderPeer2, deadEpoch).error(),
             GraphicsLeaseError::AlreadyReleased);
    QVERIFY(broker.releaseLease(gDead.leaseId, gDead.generation, kWriterPeer, writerEpoch).hasValue());
    QCOMPARE(broker.leaseRecordCount(), std::size_t{0U});
}

void GraphicsEngineSharedBrokerTests::secondBackingFreedCallbackRefusedUntilOwnerClears()
{
    GraphicsEngine engine({512U});
    auto p1 = engine.registerProducer({"cb-p1", 0U, 512U}).value();
    auto p2 = engine.registerProducer({"cb-p2", 0U, 512U}).value();
    GraphicsSharedBroker broker(engine);

    struct FreedLog
    {
        std::mutex mutex;
        std::vector<GraphicsAllocationId> firstFreed;
        std::vector<GraphicsAllocationId> secondFreed;

        static void recordFirst(void* const ctx, const GraphicsFreedBacking freed) noexcept
        {
            auto* self = static_cast<FreedLog*>(ctx);
            std::lock_guard<std::mutex> lock(self->mutex);
            self->firstFreed.push_back(freed.allocationId);
        }

        static void recordSecond(void* const ctx, const GraphicsFreedBacking freed) noexcept
        {
            auto* self = static_cast<FreedLog*>(ctx);
            std::lock_guard<std::mutex> lock(self->mutex);
            self->secondFreed.push_back(freed.allocationId);
        }
    };
    auto log = std::make_shared<FreedLog>();

    // Empty callback is rejected with InvalidInput.
    QCOMPARE(broker.setBackingFreedCallback({}).error(), GraphicsLeaseError::InvalidInput);

    auto firstReg = broker.setBackingFreedCallback(
        GraphicsSharedBroker::BackingFreedCallback{log, &FreedLog::recordFirst});
    QVERIFY(firstReg.hasValue());
    QVERIFY(static_cast<bool>(firstReg.value()));

    // Second registration is refused without replacing the first callback.
    QCOMPARE(broker.setBackingFreedCallback(
        GraphicsSharedBroker::BackingFreedCallback{log, &FreedLog::recordSecond}).error(),
        GraphicsLeaseError::CallbackAlreadySet);

    // An unrelated empty handle cannot unregister the active owner.
    GraphicsSharedBroker::BackingFreedRegistration nonOwner;
    nonOwner.unregister();

    const GraphicsConnectionEpoch w1Epoch = 11701U;
    const GraphicsConnectionEpoch w2Epoch = 11702U;
    QVERIFY(broker.registerPeer(1U, w1Epoch, p1, {{256U, 64U, 2U}}).hasValue());
    QVERIFY(broker.registerPeer(2U, w2Epoch, p2, {{512U, 64U, 1U}}).hasValue());

    const auto g1 = broker.grantWriter(1U, w1Epoch, 256U, 64U).value();
    QVERIFY(broker.publish(g1.leaseId, g1.generation, 1U, w1Epoch).hasValue());
    QVERIFY(broker.releaseLease(g1.leaseId, g1.generation, 1U, w1Epoch).hasValue());
    QVERIFY(broker.grantWriter(2U, w2Epoch, 512U, 64U).hasValue());

    {
        std::lock_guard<std::mutex> lock(log->mutex);
        QCOMPARE(log->firstFreed, std::vector<GraphicsAllocationId>{g1.allocationId});
        QVERIFY(log->secondFreed.empty());
    }

    // Owner unregister clears only itself and allows a new registration; stale handle cannot clear the new one.
    firstReg.value().unregister();
    QVERIFY(!firstReg.value().isRegistered());
    auto secondReg = broker.setBackingFreedCallback(
        GraphicsSharedBroker::BackingFreedCallback{log, &FreedLog::recordSecond});
    QVERIFY(secondReg.hasValue());
    firstReg.value().unregister();
    QVERIFY(secondReg.value().isRegistered());

    broker.shutdown();
    QVERIFY(!secondReg.value().isRegistered());
    QCOMPARE(broker.setBackingFreedCallback(
        GraphicsSharedBroker::BackingFreedCallback{log, &FreedLog::recordFirst}).error(),
        GraphicsLeaseError::Disconnected);
}

void GraphicsEngineSharedBrokerTests::allocateEpochIsMonotonicSkipsUsedAndRejectsShutdown()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"epoch-alloc", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);

    const auto e1 = broker.allocateEpoch();
    QVERIFY(e1.hasValue());
    QCOMPARE(e1.value(), GraphicsConnectionEpoch{1U});
    QVERIFY(broker.registerReaderPeer(kReaderPeer1, e1.value()).hasValue());

    // Register epoch 2 directly before calling allocateEpoch(): allocateEpoch() must skip it.
    QVERIFY(broker.registerPeer(kWriterPeer, 2U, producer, {{256U, 64U, 1U}}).hasValue());
    const auto e2 = broker.allocateEpoch();
    QVERIFY(e2.hasValue());
    QCOMPARE(e2.value(), GraphicsConnectionEpoch{3U});

    // Allocated epochs are never reused even if never registered.
    const auto e3 = broker.allocateEpoch();
    QVERIFY(e3.hasValue());
    QCOMPARE(e3.value(), GraphicsConnectionEpoch{4U});

    broker.shutdown();
    QCOMPARE(broker.allocateEpoch().error(), GraphicsLeaseError::Disconnected);
}

void GraphicsEngineSharedBrokerTests::quarantinedBackingCountExcludesClearedRetiringBackingWithLocalHolder()
{
    GraphicsEngine engine({1024U});
    auto producer = engine.registerProducer({"quarantine-count", 0U, 1024U}).value();
    GraphicsSharedBroker broker(engine);

    struct FreedCollector
    {
        std::mutex mutex;
        std::vector<GraphicsAllocationId> ids;

        static void notify(void* const ctx, const GraphicsFreedBacking freed) noexcept
        {
            auto* self = static_cast<FreedCollector*>(ctx);
            std::lock_guard<std::mutex> lock(self->mutex);
            self->ids.push_back(freed.allocationId);
        }
    };
    auto freed = std::make_shared<FreedCollector>();
    auto reg = broker.setBackingFreedCallback(
        GraphicsSharedBroker::BackingFreedCallback{freed, &FreedCollector::notify});
    QVERIFY(reg.hasValue());

    const GraphicsConnectionEpoch writerEpoch = broker.allocateEpoch().value();
    QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch, producer, {{256U, 64U, 1U}}).hasValue());
    const GraphicsWriterGrant grant = broker.grantWriter(kWriterPeer, writerEpoch, 256U, 64U).value();
    {
        auto view = broker.writableView(grant.leaseId, grant.generation, kWriterPeer, writerEpoch).value();
        std::memset(view.data, 0x4DU, view.size);
    }
    QVERIFY(broker.publish(grant.leaseId, grant.generation, kWriterPeer, writerEpoch).hasValue());

    GraphicsFrame localFrame;
    {
        auto localView = broker.createLocalReaderView(grant.allocationId, grant.generation).value();
        auto imported = GraphicsSharedAllocation::importReadOnlyBytes(localView, 0U, 256U, 64U).value();
        GraphicsFrameAssembler fb;
        addMonoImageFromSpan(fb, "q", imported, 256, 1);
        localFrame = std::move(fb).publish().value();
    }

    QVERIFY(broker.markEpochDisconnectedUncertain(kWriterPeer, writerEpoch).hasValue());
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{1U});
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Retiring);

    // Clearing the quarantine drops quarantinedBackingCount() to 0 while the local holder keeps it Retiring.
    const GraphicsDeadEpochProof proof{GraphicsEpochDeathReason::ProcessExited, 4500U, 0, true};
    QVERIFY(broker.declareEpochDead(kWriterPeer, writerEpoch, proof).hasValue());
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{0U});
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Retiring);
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{0U});
    QVERIFY(localFrame.isValid());
    QCOMPARE(imageBytesRef(localFrame)[0], std::uint8_t{0x4DU});
    QCOMPARE(imageBytesRef(localFrame)[255], std::uint8_t{0x4DU});

    // Dropping the last local holder frees the backing.
    localFrame = {};
    QCOMPARE(broker.backingState(grant.allocationId).error(), GraphicsLeaseError::UnknownBacking);
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{0U});
    QCOMPARE(engine.stats().managedBytes, std::size_t{0U});
    std::lock_guard<std::mutex> lock(freed->mutex);
    QCOMPARE(freed->ids, std::vector<GraphicsAllocationId>{grant.allocationId});
}

void GraphicsEngineSharedBrokerTests::freedNotificationOomDeliveryAndRecursiveFree()
{
    GraphicsEngine engine({1024U});
    auto p1 = engine.registerProducer({"freed-oom-p1", 0U, 512U}).value();
    auto p2 = engine.registerProducer({"freed-oom-p2", 0U, 512U}).value();
    auto p3 = engine.registerProducer({"freed-oom-p3", 0U, 512U}).value();
    GraphicsSharedBroker broker(engine);

    struct FixedFreedLog
    {
        std::mutex mutex;
        std::array<GraphicsFreedBacking, 32> entries{};
        std::size_t count = 0;
        GraphicsSharedBroker* brokerPtr = nullptr;
        GraphicsSharedBroker::BackingFreedRegistration* selfUnregOnIdReg = nullptr;
        GraphicsAllocationId selfUnregOnId = 0;
        GraphicsAllocationRef recursiveDropView;
        GraphicsAllocationId recursiveTriggerId = 0;
        GraphicsAllocationId queriedId = 0;
        bool recursiveQueriedOk = false;

        static void notify(void* const ctx, const GraphicsFreedBacking freed) noexcept
        {
            auto* self = static_cast<FixedFreedLog*>(ctx);
            GraphicsAllocationRef toDrop;
            {
                std::lock_guard<std::mutex> lock(self->mutex);
                if (self->count < self->entries.size())
                {
                    self->entries[self->count++] = freed;
                }
                if (freed.allocationId == self->recursiveTriggerId && self->recursiveDropView)
                {
                    toDrop = std::move(self->recursiveDropView);
                }
            }
            if (toDrop)
            {
                // Drop an active local view of another backing inside the callback to verify no deadlock.
                toDrop = {};
                if (self->brokerPtr != nullptr && self->queriedId != 0U)
                {
                    const auto st = self->brokerPtr->backingState(self->queriedId);
                    std::lock_guard<std::mutex> lock(self->mutex);
                    self->recursiveQueriedOk = !st.hasValue()
                        || st.value() == GraphicsBackingState::Idle
                        || st.value() == GraphicsBackingState::Freed;
                }
            }
            if (self->selfUnregOnIdReg != nullptr && freed.allocationId == self->selfUnregOnId)
            {
                self->selfUnregOnIdReg->unregister();
            }
        }
    };

    auto log = std::make_shared<FixedFreedLog>();
    log->brokerPtr = &broker;
    auto regRes = broker.setBackingFreedCallback(
        GraphicsSharedBroker::BackingFreedCallback{log, &FixedFreedLog::notify});
    QVERIFY(regRes.hasValue());
    auto reg = std::move(regRes).value();

    // Same reader peer across two epochs: alloc1 is installed on rE1 only, never rE2.
    const GraphicsConnectionEpoch w1Epoch = broker.allocateEpoch().value();
    const GraphicsConnectionEpoch w2Epoch = broker.allocateEpoch().value();
    const GraphicsConnectionEpoch w3Epoch = broker.allocateEpoch().value();
    const GraphicsConnectionEpoch rEpoch1 = broker.allocateEpoch().value();
    const GraphicsConnectionEpoch rEpoch2 = broker.allocateEpoch().value();

    QVERIFY(broker.registerPeer(kWriterPeer, w1Epoch, p1, {{256U, 64U, 1U}}).hasValue());
    QVERIFY(broker.registerPeer(102U, w2Epoch, p2, {{256U, 64U, 1U}}).hasValue());
    QVERIFY(broker.registerPeer(103U, w3Epoch, p3, {{512U, 64U, 1U}}).hasValue());
    QVERIFY(broker.registerReaderPeer(kReaderPeer1, rEpoch1).hasValue());
    QVERIFY(broker.registerReaderPeer(kReaderPeer1, rEpoch2).hasValue());

    const auto g1 = broker.grantWriter(kWriterPeer, w1Epoch, 256U, 64U).value();
    QVERIFY(broker.publish(g1.leaseId, g1.generation, kWriterPeer, w1Epoch).hasValue());
    const auto r1 = broker.share(g1.allocationId, g1.generation, kReaderPeer1, rEpoch1).value();
    QVERIFY(broker.releaseLease(r1.leaseId, r1.generation, kReaderPeer1, rEpoch1).hasValue());
    QVERIFY(broker.releaseLease(g1.leaseId, g1.generation, kWriterPeer, w1Epoch).hasValue());

    const auto g2 = broker.grantWriter(102U, w2Epoch, 256U, 64U).value();
    QVERIFY(broker.publish(g2.leaseId, g2.generation, 102U, w2Epoch).hasValue());
    const auto r2 = broker.share(g2.allocationId, g2.generation, kReaderPeer1, rEpoch2).value();
    QVERIFY(broker.releaseLease(r2.leaseId, r2.generation, kReaderPeer1, rEpoch2).hasValue());
    auto g2Local = broker.createLocalReaderView(g2.allocationId, g2.generation).value();
    QVERIFY(broker.releaseLease(g2.leaseId, g2.generation, 102U, w2Epoch).hasValue());

    {
        std::lock_guard<std::mutex> lock(log->mutex);
        log->recursiveDropView = std::move(g2Local);
        log->recursiveTriggerId = g1.allocationId;
        log->queriedId = g2.allocationId;
    }

    // Grant 512B on p3 while allocation failure hook is enabled after p3 creation: evicts Idle g1 and
    // triggers Freed notifications for g1 AND recursive local-view release on g2 without deadlocking.
    // Close g2's writer epoch cleanly? Leave active so p2 evicts next, or unregister p1 under OOM.
    {
        graphics_backend_testing::ScopedAllocationFailure oom(true);
        p1 = {}; // Unregisters p1 -> evicts g1 under OOM hook, triggering Freed notification for g1!
    }
    QCOMPARE(broker.backingState(g1.allocationId).error(), GraphicsLeaseError::UnknownBacking);
    // g2 local view was dropped recursively inside g1's notification -> g2 returned to Idle.
    QCOMPARE(broker.backingState(g2.allocationId).value(), GraphicsBackingState::Idle);
    QVERIFY(log->recursiveQueriedOk);

    // Check g1 notifications delivered ONLY recorded epochs (kWriterPeer/w1Epoch and kReaderPeer1/rEpoch1),
    // never rEpoch2 on the same peerId.
    bool sawG1Writer = false;
    bool sawG1Reader1 = false;
    bool sawG1Reader2 = false;
    {
        std::lock_guard<std::mutex> lock(log->mutex);
        for (std::size_t i = 0; i < log->count; ++i)
        {
            if (log->entries[i].allocationId == g1.allocationId)
            {
                sawG1Writer = sawG1Writer || (log->entries[i].peerId == kWriterPeer && log->entries[i].epoch == w1Epoch);
                sawG1Reader1 = sawG1Reader1 || (log->entries[i].peerId == kReaderPeer1 && log->entries[i].epoch == rEpoch1);
                sawG1Reader2 = sawG1Reader2 || (log->entries[i].peerId == kReaderPeer1 && log->entries[i].epoch == rEpoch2);
            }
        }
    }
    QVERIFY(sawG1Writer);
    QVERIFY(sawG1Reader1);
    QVERIFY(!sawG1Reader2);

    // Now test recursive free of p2's Idle backing when p2 unregisters -> self-unregister inside notify.
    {
        std::lock_guard<std::mutex> lock(log->mutex);
        log->selfUnregOnId = g2.allocationId;
        log->selfUnregOnIdReg = &reg;
    }
    {
        graphics_backend_testing::ScopedAllocationFailure oom(true);
        p2 = {}; // Evicts g2 under OOM, notifies and self-unregisters cleanly.
        reg.unregister();
        broker.shutdown();
    }
    QVERIFY(!reg.isRegistered());
}

void GraphicsEngineSharedBrokerTests::localPinReleaseOomAndRollback()
{
    GraphicsEngine engine({1024U});
    auto producer = engine.registerProducer({"pin-oom", 0U, 1024U}).value();
    GraphicsSharedBroker broker(engine);

    const GraphicsConnectionEpoch wEpoch = broker.allocateEpoch().value();
    QVERIFY(broker.registerPeer(kWriterPeer, wEpoch, producer, {{256U, 64U, 1U}}).hasValue());
    const auto grant = broker.grantWriter(kWriterPeer, wEpoch, 256U, 64U).value();
    QVERIFY(broker.publish(grant.leaseId, grant.generation, kWriterPeer, wEpoch).hasValue());

    // createLocalReaderView OOM fails before incrementing localViewPins or mutating state.
    {
        graphics_backend_testing::ScopedAllocationFailure oom(true);
        QCOMPARE(broker.createLocalReaderView(grant.allocationId, grant.generation).error(),
                 GraphicsLeaseError::Allocation);
    }
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Published);

    // Succeeds once OOM clears, then holds pin across releaseLease.
    auto localView = broker.createLocalReaderView(grant.allocationId, grant.generation).value();
    QVERIFY(broker.releaseLease(grant.leaseId, grant.generation, kWriterPeer, wEpoch).hasValue());
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Shared);
    QCOMPARE(engine.stats().publishedBytes, std::size_t{256U});

    // Dropping localView during injected allocation failure still unpins the backing cleanly.
    {
        graphics_backend_testing::ScopedAllocationFailure oom(true);
        localView = {};
    }
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Idle);
    QCOMPARE(engine.stats().publishedBytes, std::size_t{0U});
    QCOMPARE(engine.stats().idleBytes, std::size_t{256U});

    // Backing remains regrantable after OOM unpin.
    const auto regrant = broker.grantWriter(kWriterPeer, wEpoch, 256U, 64U);
    QVERIFY(regrant.hasValue());
    QCOMPARE(regrant.value().allocationId, grant.allocationId);
    QVERIFY(broker.releaseLease(regrant.value().leaseId, regrant.value().generation, kWriterPeer, wEpoch).hasValue());
}

void GraphicsEngineSharedBrokerTests::walletOomReserveReclaimShutdown()
{
    GraphicsEngine engine({2048U});
    auto producer = engine.registerProducer({"wallet-oom", 0U, 2048U}).value();
    GraphicsSharedBroker broker(engine);

    const GraphicsConnectionEpoch wEpoch = broker.allocateEpoch().value();
    QVERIFY(broker.registerPeer(kWriterPeer, wEpoch, producer, {{256U, 64U, 2U}}).hasValue());

    std::atomic<int> requests{0};
    GraphicsSharedCreditWallet wallet(
        kWriterPeer, wEpoch, producer.context().domainId(), {{256U, 64U, 2U}},
        [&requests](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t, std::size_t) {
            requests.fetch_add(1, std::memory_order_relaxed);
        });

    const auto g1 = broker.grantWriter(kWriterPeer, wEpoch, 256U, 64U).value();
    auto bv1 = broker.writableView(g1.leaseId, g1.generation, kWriterPeer, wEpoch).value();
    const auto g2 = broker.grantWriter(kWriterPeer, wEpoch, 256U, 64U).value();
    auto bv2 = broker.writableView(g2.leaseId, g2.generation, kWriterPeer, wEpoch).value();

    QVERIFY(wallet.depositCredit(g1, bv1.backing));
    QCOMPARE(wallet.availableCredits(), std::size_t{1U});

    // Forced allocation failure during cold depositCredit fails cleanly without mutating slot counts.
    {
        graphics_backend_testing::ScopedAllocationFailure oom(true);
        QVERIFY(!wallet.depositCredit(g2, bv2.backing));
    }
    QCOMPARE(wallet.availableCredits(), std::size_t{1U});
    QVERIFY(wallet.depositCredit(g2, bv2.backing));
    QCOMPARE(wallet.availableCredits(), std::size_t{2U});
    bv1 = {};
    bv2 = {};

    // Under OOM: reserve -> abandon -> reserve reclaims without allocating -> capacity request -> shutdown.
    {
        graphics_backend_testing::ScopedAllocationFailure oom(true);
        auto slice1 = wallet.context().allocate(256U, 64U);
        auto slice2 = wallet.context().allocate(256U, 64U);
        QVERIFY(slice1.hasValue());
        QVERIFY(slice2.hasValue());
        QCOMPARE(wallet.availableCredits(), std::size_t{0U});

        // Empty wallet invokes requestCallback and returns NoReadyCredit without OOM error.
        QCOMPARE(wallet.context().allocate(256U, 64U).error(), GraphicsFrameError::NoReadyCredit);
        QCOMPARE(requests.load(std::memory_order_relaxed), 1);

        // Drop slice1 (abandon without publish), then reserve again -> reclaims slice1 under OOM.
        slice1 = GraphicsFrameError::NoError;
        auto slice3 = wallet.context().allocate(256U, 64U);
        QVERIFY(slice3.hasValue());

        // Shut down wallet while credits are actively reserved and another wallet has free+reserved slots.
        wallet.shutdown();
        QCOMPARE(wallet.availableCredits(), std::size_t{0U});
        QCOMPARE(wallet.availableCreditsFor(256U, 64U), std::size_t{0U});
        QCOMPARE(wallet.context().allocate(256U, 64U).error(), GraphicsFrameError::Disconnected);

        slice2 = GraphicsFrameError::NoError;
        slice3 = GraphicsFrameError::NoError;
    }

    QVERIFY(broker.releaseLease(g1.leaseId, g1.generation, kWriterPeer, wEpoch).hasValue());
    QVERIFY(broker.releaseLease(g2.leaseId, g2.generation, kWriterPeer, wEpoch).hasValue());
    {
        graphics_backend_testing::ScopedAllocationFailure oom(true);
        broker.shutdown();
    }
    QCOMPARE(engine.stats().managedBytes, std::size_t{0U});
}

void GraphicsEngineSharedBrokerTests::walletForgetClassRefusesNonEmptyAndFixesBucketIndexes()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"wallet-forget", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    const GraphicsConnectionEpoch epoch = broker.allocateEpoch().value();
    const std::vector<GraphicsBackingClass> classes{{128U, 64U, 2U}, {256U, 64U, 2U}};
    QVERIFY(broker.registerPeer(kWriterPeer, epoch, producer, classes).hasValue());
    GraphicsSharedCreditWallet wallet(kWriterPeer, epoch, producer.context().domainId(), classes);
    const auto grant128 = grantIntoWallet(broker, kWriterPeer, epoch, 128U, 64U, wallet);
    QVERIFY(grant128.hasValue());
    const auto grant256 = grantIntoWallet(broker, kWriterPeer, epoch, 256U, 64U, wallet);
    QVERIFY(grant256.hasValue());
    QCOMPARE(wallet.availableCreditsFor(128U, 64U), std::size_t{1U});
    QCOMPARE(wallet.availableCreditsFor(256U, 64U), std::size_t{1U});
    QVERIFY(!wallet.forgetClass(128U, 64U));
    QVERIFY(!wallet.forgetClass(256U, 64U));

    QCOMPARE(wallet.reclaimCredits(128U, 64U, 1U), std::size_t{1U});
    QVERIFY(wallet.forgetClass(128U, 64U));
    QCOMPARE(wallet.availableCreditsFor(256U, 64U), std::size_t{1U});

    auto reserved = wallet.reserveFrameCredit(256U);
    QVERIFY(reserved.hasValue());
    const GraphicsWalletClassProbe probe = wallet.probeClass(256U, 64U);
    QCOMPARE(probe.freeCredits, std::size_t{0U});
    QCOMPARE(probe.reservedCredits, std::size_t{1U});
    QVERIFY(!wallet.forgetClass(256U, 64U));
    reserved = GraphicsFrameError::NoError;
    const GraphicsWalletClassProbe reclaimed = wallet.probeClass(256U, 64U);
    QCOMPARE(reclaimed.reservedCredits, std::size_t{0U});
    QCOMPARE(reclaimed.freeCredits, std::size_t{1U});
    QCOMPARE(wallet.reclaimCredits(256U, 64U, 1U), std::size_t{1U});
    QVERIFY(wallet.forgetClass(256U, 64U));
    QVERIFY(!wallet.probeClass(256U, 64U).prepared);
    QVERIFY(broker.releaseLease(grant128.value().leaseId, grant128.value().generation, kWriterPeer, epoch).hasValue());
    QVERIFY(broker.releaseLease(grant256.value().leaseId, grant256.value().generation, kWriterPeer, epoch).hasValue());
}

void GraphicsEngineSharedBrokerTests::creditAndQuarantineAccountingPreservedAfterProducerRemoval()
{
    GraphicsEngine engine({2048U});
    auto p1 = engine.registerProducer({"acct-p1", 0U, 1024U}).value();
    auto p2 = engine.registerProducer({"acct-p2", 0U, 1024U}).value();
    GraphicsSharedBroker broker(engine);

    struct CountingLog
    {
        std::atomic<int> count{0};
        static void notify(void* const ctx, const GraphicsFreedBacking) noexcept
        {
            static_cast<CountingLog*>(ctx)->count.fetch_add(1, std::memory_order_relaxed);
        }
    };
    auto freedLog = std::make_shared<CountingLog>();
    auto reg = broker.setBackingFreedCallback(
        GraphicsSharedBroker::BackingFreedCallback{freedLog, &CountingLog::notify}).value();

    const GraphicsConnectionEpoch e1 = broker.allocateEpoch().value();
    const GraphicsConnectionEpoch e2 = broker.allocateEpoch().value();
    QVERIFY(broker.registerPeer(kWriterPeer, e1, p1, {{256U, 64U, 2U}}).hasValue());
    QVERIFY(broker.registerPeer(102U, e2, p2, {{256U, 64U, 1U}}).hasValue());

    const auto g1 = broker.grantWriter(kWriterPeer, e1, 256U, 64U).value();
    const auto g2 = broker.grantWriter(102U, e2, 256U, 64U).value();
    QCOMPARE(engine.stats().grantedCredits, std::size_t{2U});
    QCOMPARE(broker.totalGrantedCredits(), std::size_t{2U});

    // Remove p1 while g1 is still Granted; g1's credit cell stays valid.
    p1 = {};
    QCOMPARE(engine.stats().grantedCredits, std::size_t{2U});
    QCOMPARE(engine.stats().writableBytes, std::size_t{512U});

    // Quarantining e1 decrements p1's granted credit cleanly and moves g1 into quarantinedBytes.
    QVERIFY(broker.markEpochDisconnectedUncertain(kWriterPeer, e1).hasValue());
    QCOMPARE(engine.stats().grantedCredits, std::size_t{1U});
    QCOMPARE(broker.totalGrantedCredits(), std::size_t{1U});
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{256U});
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{1U});

    // Publish g2 -> remaining granted credit drops to 0.
    QVERIFY(broker.publish(g2.leaseId, g2.generation, 102U, e2).hasValue());
    QCOMPARE(engine.stats().grantedCredits, std::size_t{0U});
    QCOMPARE(broker.totalGrantedCredits(), std::size_t{0U});

    // Death proof retires g1 completely even though p1 was already removed; p2's published g2 stays alive.
    const GraphicsDeadEpochProof proof{GraphicsEpochDeathReason::ProcessExited, 4600U, 0, true};
    QVERIFY(broker.declareEpochDead(kWriterPeer, e1, proof).hasValue());
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{0U});
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{0U});
    QCOMPARE(engine.stats().grantedCredits, std::size_t{0U});
    QCOMPARE(engine.stats().managedBytes, std::size_t{256U});
    QCOMPARE(freedLog->count.load(std::memory_order_relaxed), 1);

    // Direct release of p2 after removing p2 as well clears all remaining managed bytes and credits.
    p2 = {};
    QVERIFY(broker.releaseLease(g2.leaseId, g2.generation, 102U, e2).hasValue());
    QCOMPARE(engine.stats().managedBytes, std::size_t{0U});
    QCOMPARE(engine.stats().grantedCredits, std::size_t{0U});
    QCOMPARE(freedLog->count.load(std::memory_order_relaxed), 2);
}

void GraphicsEngineSharedBrokerTests::duplicateRegistrationRefusedOwnerOnlyUnregisterAndColdOom()
{
    GraphicsEngine engine({8192U});
    auto p1 = engine.registerProducer({"reg-oom", 0U, 8192U}).value();
    GraphicsSharedBroker broker(engine);

    struct DummyLog
    {
        std::atomic<int> calls{0};
        static void notify(void* const ctx, const GraphicsFreedBacking) noexcept
        {
            static_cast<DummyLog*>(ctx)->calls.fetch_add(1, std::memory_order_relaxed);
        }
    };
    auto log1 = std::make_shared<DummyLog>();
    auto log2 = std::make_shared<DummyLog>();

    // setBackingFreedCallback OOM refuses cleanly without claiming the registration slot.
    {
        graphics_backend_testing::ScopedAllocationFailure oom(true);
        QCOMPARE(broker.setBackingFreedCallback(
            GraphicsSharedBroker::BackingFreedCallback{log1, &DummyLog::notify}).error(),
            GraphicsLeaseError::Allocation);
    }

    auto reg1 = broker.setBackingFreedCallback(
        GraphicsSharedBroker::BackingFreedCallback{log1, &DummyLog::notify}).value();
    QVERIFY(reg1.isRegistered());
    QCOMPARE(broker.setBackingFreedCallback(
        GraphicsSharedBroker::BackingFreedCallback{log2, &DummyLog::notify}).error(),
        GraphicsLeaseError::CallbackAlreadySet);

    // Move transfers ownership; moved-from handle cannot unregister active owner.
    GraphicsSharedBroker::BackingFreedRegistration regMoved(std::move(reg1));
    QVERIFY(!reg1.isRegistered());
    QVERIFY(regMoved.isRegistered());
    reg1.unregister();
    QVERIFY(regMoved.isRegistered());

    // Cold registerPeer OOM rolls back completely and does NOT mark the epoch as used.
    const GraphicsConnectionEpoch e1 = broker.allocateEpoch().value();
    {
        graphics_backend_testing::ScopedAllocationFailure oom(true);
        QCOMPARE(broker.registerPeer(kWriterPeer, e1, p1, {{256U, 64U, 18U}}).error(),
                 GraphicsLeaseError::Allocation);
    }
    QVERIFY(broker.registerPeer(kWriterPeer, e1, p1, {{256U, 64U, 18U}}).hasValue());

    // PinSyncBatch overflow (>16 backings) rolls back atomically on OOM without partial state mutation.
    for (int i = 0; i < 17; ++i)
    {
        QVERIFY(broker.grantWriter(kWriterPeer, e1, 256U, 64U).hasValue());
    }
    {
        graphics_backend_testing::ScopedAllocationFailure oom(true);
        QCOMPARE(broker.markEpochDisconnectedUncertain(kWriterPeer, e1).error(),
                 GraphicsLeaseError::Allocation);
    }
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{0U});
    QCOMPARE(broker.grantedCredits(kWriterPeer, e1), std::size_t{17U});
    QVERIFY(broker.markEpochDisconnectedUncertain(kWriterPeer, e1).hasValue());
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{17U});

    // Unregistering regMoved allows replacement registration; old handle still cannot unregister replacement.
    regMoved.unregister();
    QVERIFY(!regMoved.isRegistered());
    auto regReplacement = broker.setBackingFreedCallback(
        GraphicsSharedBroker::BackingFreedCallback{log2, &DummyLog::notify}).value();
    regMoved.unregister();
    QVERIFY(regReplacement.isRegistered());

    // Cold GraphicsSharedAllocation factories return Allocation under OOM instead of aborting.
    {
        auto writableOk = GraphicsSharedAllocation::createWritable(256U, 64U, 1U, p1.context().domainId()).value();
        graphics_backend_testing::ScopedAllocationFailure oom(true);
        QCOMPARE(GraphicsSharedAllocation::createWritable(256U, 64U, 1U, 1U).error(),
                 GraphicsFrameError::Allocation);
        QCOMPARE(GraphicsSharedAllocation::createWritableAlias(writableOk).error(),
                 GraphicsFrameError::Allocation);
        regReplacement.unregister();
        broker.shutdown();
    }
    QCOMPARE(engine.stats().managedBytes, std::size_t{0U});
}

void GraphicsEngineSharedBrokerTests::rollbackUnsentShareClearsOnlyOwnInstallMarks()
{
    GraphicsEngine engine({1024U});
    auto producer = engine.registerProducer({"rollback-share", 0U, 1024U}).value();
    GraphicsSharedBroker broker(engine);

    std::mutex freedMutex;
    std::vector<GraphicsFreedBacking> freed;
    struct Recorder
    {
        std::mutex* mtx = nullptr;
        std::vector<GraphicsFreedBacking>* log = nullptr;
        static void notify(void* ctx, const GraphicsFreedBacking f) noexcept
        {
            auto* self = static_cast<Recorder*>(ctx);
            std::lock_guard<std::mutex> lock(*self->mtx);
            self->log->push_back(f);
        }
    };
    auto recorder = std::make_shared<Recorder>(Recorder{&freedMutex, &freed});
    auto reg = broker.setBackingFreedCallback(
        GraphicsSharedBroker::BackingFreedCallback{recorder, &Recorder::notify}).value();

    const GraphicsConnectionEpoch wEpoch = broker.allocateEpoch().value();
    const GraphicsConnectionEpoch rEpoch = broker.allocateEpoch().value();
    QVERIFY(broker.registerPeer(kWriterPeer, wEpoch, producer, {{256U, 64U, 1U}}).hasValue());
    QVERIFY(broker.registerReaderPeer(kReaderPeer1, rEpoch).hasValue());

    const auto grant1 = broker.grantWriter(kWriterPeer, wEpoch, 256U, 64U).value();
    QVERIFY(broker.publish(grant1.leaseId, grant1.generation, kWriterPeer, wEpoch).hasValue());

    // First share creates the reader install mark (needsInstall = true); rolling it back clears that mark.
    const GraphicsReaderLease firstShare = broker.share(grant1.allocationId, grant1.generation, kReaderPeer1, rEpoch).value();
    QVERIFY(firstShare.needsInstall);
    QCOMPARE(broker.activeLeaseCount(grant1.allocationId), std::size_t{2U});
    QVERIFY(broker.rollbackUnsentShare(firstShare).hasValue());
    QCOMPARE(broker.activeLeaseCount(grant1.allocationId), std::size_t{1U});

    // Sharing again still reports needsInstall = true because the rolled-back install was cleared.
    const GraphicsReaderLease secondShare = broker.share(grant1.allocationId, grant1.generation, kReaderPeer1, rEpoch).value();
    QVERIFY(secondShare.needsInstall);

    // Releasing writer and committed reader lease keeps the backing installed for rEpoch, then another share says needsInstall = false.
    QVERIFY(broker.releaseLease(grant1.leaseId, grant1.generation, kWriterPeer, wEpoch).hasValue());
    QVERIFY(broker.releaseLease(secondShare.leaseId, secondShare.generation, kReaderPeer1, rEpoch).hasValue());
    const auto regrant = broker.grantWriter(kWriterPeer, wEpoch, 256U, 64U).value();
    QCOMPARE(regrant.allocationId, grant1.allocationId);
    QVERIFY(broker.publish(regrant.leaseId, regrant.generation, kWriterPeer, wEpoch).hasValue());
    const GraphicsReaderLease thirdShare = broker.share(regrant.allocationId, regrant.generation, kReaderPeer1, rEpoch).value();
    QVERIFY(!thirdShare.needsInstall);

    // Rolling back a share that did not create the install mark preserves the existing install mark for rEpoch.
    QVERIFY(broker.rollbackUnsentShare(thirdShare).hasValue());
    QVERIFY(broker.releaseLease(regrant.leaseId, regrant.generation, kWriterPeer, wEpoch).hasValue());

    // Evicting the idle backing proves rEpoch remained installed while no rolled-back duplicate remains.
    auto producer2 = engine.registerProducer({"rollback-share-2", 0U, 1024U}).value();
    const GraphicsConnectionEpoch wEpoch2 = broker.allocateEpoch().value();
    QVERIFY(broker.registerPeer(kWriterPeer + 1U, wEpoch2, producer2, {{1024U, 64U, 1U}}).hasValue());
    const auto evictor = broker.grantWriter(kWriterPeer + 1U, wEpoch2, 1024U, 64U).value();
    QVERIFY(broker.releaseLease(evictor.leaseId, evictor.generation, kWriterPeer + 1U, wEpoch2).hasValue());
    broker.shutdown();

    int readerNotifications = 0;
    {
        std::lock_guard<std::mutex> lock(freedMutex);
        for (const auto& f : freed) {
            if (f.allocationId == grant1.allocationId && f.peerId == kReaderPeer1 && f.epoch == rEpoch) {
                ++readerNotifications;
            }
        }
    }
    QCOMPARE(readerNotifications, 1);
}

void GraphicsEngineSharedBrokerTests::classAboveOneGiBIsNotRefusedForSizeUnderBudget()
{
    if constexpr (sizeof(void*) < 8U) QSKIP("A class above 1 GiB needs a 64-bit address space.");
    constexpr std::size_t kGiB = 1024ULL * 1024ULL * 1024ULL;
    constexpr std::size_t kLargeClass = kGiB + kGiB / 4U;
    GraphicsEngine engine({kGiB + kGiB / 2U});
    auto producer = engine.registerProducer({"broker-large-class", 0U, 2U * kGiB}).value();
    GraphicsSharedBroker broker(engine);

    // Mapping feasibility uses the platform mapping bound and the independent producer cap.
    QVERIFY(GraphicsSharedAllocation::canAllocateSize(kLargeClass, 64U));
    const GraphicsConnectionEpoch writerEpoch = 9101U;
    QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch, producer, {{kLargeClass, 64U, 1U}}).hasValue());
    QCOMPARE(broker.classFeasibility(kWriterPeer, writerEpoch, kLargeClass, 64U),
             GraphicsClassFeasibility::Supported);
    QCOMPARE(broker.classFeasibility(kWriterPeer, writerEpoch, 2U * kGiB + 1U, 64U),
             GraphicsClassFeasibility::Unsupported);
    // A structurally valid class may exceed the current arena ceiling.
    QCOMPARE(broker.classFeasibility(kWriterPeer, writerEpoch, 2U * kGiB, 64U),
             GraphicsClassFeasibility::Supported);
    QCOMPARE(broker.classFeasibility(kWriterPeer, writerEpoch, kLargeClass, 3U),
             GraphicsClassFeasibility::Unsupported);
    QCOMPARE(broker.classFeasibility(kWriterPeer, writerEpoch + 1U, kLargeClass, 64U),
             GraphicsClassFeasibility::Disconnected);

    // The real mapping commits memory, so it only runs when the host opts in.
    if (qEnvironmentVariableIntValue("GRAPHICSENGINE_TEST_LARGE_MEMORY") == 0) return;
    auto grant = broker.grantWriter(kWriterPeer, writerEpoch, kLargeClass, 64U);
    QVERIFY(grant.hasValue());
    QVERIFY(grant.value().mappedBytes > kLargeClass);
    QVERIFY(broker.releaseLease(grant.value().leaseId, grant.value().generation, kWriterPeer, writerEpoch).hasValue());
}

void GraphicsEngineSharedBrokerTests::exactGrantIsChargedOutsideAnyClassRefusedOverBudgetAndRegrantedWhenIdle()
{
    GraphicsEngine engine({4096U});
    auto host = engine.registerProducer({"exact-host", 0U, 4096U}).value();
    auto other = engine.registerProducer({"exact-other", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    const GraphicsConnectionEpoch epoch = 9501U;
    // A host-owned materialization peer registers with no class at all.
    QVERIFY(broker.registerPeer(kWriterPeer, epoch, host, {}).hasValue());
    QCOMPARE(broker.grantWriter(kWriterPeer, epoch, 1000U, 64U).error(), GraphicsLeaseError::Capacity); // no class, no slot
    QCOMPARE(broker.grantWriterExact(kWriterPeer, epoch, 0U, 64U).error(), GraphicsLeaseError::InvalidInput);
    QCOMPARE(broker.grantWriterExact(kWriterPeer, epoch, 1000U, 48U).error(), GraphicsLeaseError::InvalidInput);

    const auto grantRes = broker.grantWriterExact(kWriterPeer, epoch, 1000U, 64U);
    QVERIFY(grantRes.hasValue());
    const GraphicsWriterGrant grant = grantRes.value();
    QCOMPARE(grant.classBytes, std::size_t{1000U});
    QCOMPARE(grant.alignment, std::size_t{64U});
    QCOMPARE(grant.generation, std::uint32_t{1U});
    QVERIFY(grant.needsInstall);
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Granted);
    // No class credit is counted, but the bytes are charged to the host producer and the global budget.
    QCOMPARE(broker.totalGrantedCredits(), std::size_t{0U});
    QCOMPARE(broker.grantedCredits(kWriterPeer, epoch), std::size_t{0U});
    QCOMPARE(engine.stats().writableBytes, std::size_t{1000U});
    std::size_t hostWritable = 0U;
    for (const GraphicsProducerStats& stats : engine.stats().producers) {
        if (stats.name == "exact-host") hostWritable = stats.writableBytes;
    }
    QCOMPARE(hostWritable, std::size_t{1000U});

    // The budgets alone bound it: a second exact grant beyond the producer budget is refused typed.
    QCOMPARE(broker.grantWriterExact(kWriterPeer, epoch, 4000U, 64U).error(), GraphicsLeaseError::Capacity);
    QCOMPARE(engine.stats().writableBytes, std::size_t{1000U});

    // The writer view is writable; publishing seals it and a reader can then be shared in.
    {
        const auto view = broker.writableView(grant.leaseId, grant.generation, kWriterPeer, epoch);
        QVERIFY(view.hasValue());
        std::memset(view.value().data, 0x3C, 1000U);
    }
    QVERIFY(broker.publish(grant.leaseId, grant.generation, kWriterPeer, epoch).hasValue());
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Published);
    const GraphicsConnectionEpoch readerEpoch = 9502U;
    QVERIFY(broker.registerReaderPeer(kReaderPeer1, readerEpoch).hasValue());
    const auto shared = broker.share(grant.allocationId, grant.generation, kReaderPeer1, readerEpoch);
    QVERIFY(shared.hasValue());
    QCOMPARE(shared.value().payloadCapacity, std::size_t{1000U});
    QVERIFY(broker.releaseLease(grant.leaseId, grant.generation, kWriterPeer, epoch).hasValue());
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Shared); // the reader still holds it
    QVERIFY(broker.releaseLease(shared.value().leaseId, shared.value().generation, kReaderPeer1, readerEpoch).hasValue());
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Idle);
    QCOMPARE(engine.stats().idleBytes, std::size_t{1000U});

    // An idle exact backing of the same size is regranted instead of allocating, as a new generation.
    const auto regrant = broker.grantWriterExact(kWriterPeer, epoch, 1000U, 64U);
    QVERIFY(regrant.hasValue());
    QCOMPARE(regrant.value().allocationId, grant.allocationId);
    QCOMPARE(regrant.value().generation, std::uint32_t{2U});
    QVERIFY(!regrant.value().needsInstall);
    QCOMPARE(engine.stats().writableBytes, std::size_t{1000U});
    QCOMPARE(engine.stats().idleBytes, std::size_t{0U});
    QVERIFY(broker.releaseLease(regrant.value().leaseId, regrant.value().generation, kWriterPeer, epoch).hasValue());
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Idle);

    // Under budget pressure the arena evicts the idle exact backing like any idle backing.
    const GraphicsConnectionEpoch otherEpoch = 9503U;
    QVERIFY(broker.registerPeer(kReaderPeer2, otherEpoch, other, {{4096U, 64U, 1U}}).hasValue());
    QVERIFY(broker.grantWriter(kReaderPeer2, otherEpoch, 4096U, 64U).hasValue());
    QCOMPARE(broker.backingState(grant.allocationId).error(), GraphicsLeaseError::UnknownBacking);
    QCOMPARE(engine.stats().idleBytes, std::size_t{0U});
}

void GraphicsEngineSharedBrokerTests::localViewIdentityIsRecognizedOnlyByTheBrokerThatCreatedIt()
{
    GraphicsEngine engine({4096U});
    auto host = engine.registerProducer({"identity-host", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    GraphicsSharedBroker otherBroker(engine);
    const GraphicsConnectionEpoch epoch = 9601U;
    QVERIFY(broker.registerPeer(kWriterPeer, epoch, host, {}).hasValue());
    const GraphicsWriterGrant grant = broker.grantWriterExact(kWriterPeer, epoch, 512U, 64U).value();
    QVERIFY(broker.publish(grant.leaseId, grant.generation, kWriterPeer, epoch).hasValue());

    auto view = broker.createLocalReaderView(grant.allocationId, grant.generation).value();
    QVERIFY(view.get() != nullptr);
    const auto identity = broker.identifyLocalView(*view.get());
    QVERIFY(identity.hasValue());
    QCOMPARE(identity.value().allocationId, grant.allocationId);
    QCOMPARE(identity.value().generation, grant.generation);
    // Another broker never recognizes it, whatever the allocation ids are.
    QCOMPARE(otherBroker.identifyLocalView(*view.get()).error(), GraphicsLeaseError::InvalidInput);

    // Plain storage has no identity at all: a Local heap frame is not broker-visible.
    GraphicsFrameAssembler builder;
    auto region = builder.reserve<std::uint8_t>(64U, 64U);
    QVERIFY(region.hasValue());
    const auto sealed = builder.seal(std::move(region).value());
    addMonoImageFromSpan(builder, "heap", sealed, 64, 1);
    const GraphicsFrame heapFrame = std::move(builder).publish().value();
    QCOMPARE(broker.identifyLocalView(*imageBytesRef(heapFrame).allocation().get()).error(),
             GraphicsLeaseError::InvalidInput);

    // The view pins its generation: it stays recognized while the broker still records the backing there.
    QVERIFY(broker.releaseLease(grant.leaseId, grant.generation, kWriterPeer, epoch).hasValue());
    QVERIFY(broker.identifyLocalView(*view.get()).hasValue());
    view = {};
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Idle);

    // A view of an epoch that was marked uncertain is this broker's but no longer current: a typed refusal, not "unknown".
    const GraphicsConnectionEpoch epoch2 = 9602U;
    QVERIFY(broker.registerPeer(kWriterPeer, epoch2, host, {}).hasValue());
    const GraphicsWriterGrant grant2 = broker.grantWriterExact(kWriterPeer, epoch2, 512U, 64U).value();
    QVERIFY(broker.publish(grant2.leaseId, grant2.generation, kWriterPeer, epoch2).hasValue());
    auto view2 = broker.createLocalReaderView(grant2.allocationId, grant2.generation).value();
    QVERIFY(broker.identifyLocalView(*view2.get()).hasValue());
    QVERIFY(broker.markEpochDisconnectedUncertain(kWriterPeer, epoch2).hasValue());
    QCOMPARE(broker.backingState(grant2.allocationId).value(), GraphicsBackingState::Retiring);
    QCOMPARE(broker.identifyLocalView(*view2.get()).error(), GraphicsLeaseError::InvalidState);

    // Nobody can write any more once its exit is proven, so the view has an identity again until it is dropped.
    const GraphicsDeadEpochProof proof{GraphicsEpochDeathReason::ProcessExited, 4600U, 1, true};
    QVERIFY(broker.declareEpochDead(kWriterPeer, epoch2, proof).hasValue());
    QVERIFY(broker.identifyLocalView(*view2.get()).hasValue());
    view2 = {};
    QCOMPARE(broker.backingState(grant2.allocationId).error(), GraphicsLeaseError::UnknownBacking);
}

void GraphicsEngineSharedBrokerTests::readerOnlyDeathRestoresShareableStateWhenLiveHoldersRemain()
{
    GraphicsEngine engine({1024U});
    auto producer = engine.registerProducer({"reader-recovery-host", 0U, 1024U}).value();
    GraphicsSharedBroker broker(engine);

    const GraphicsConnectionEpoch writerEpoch = 9701U;
    const GraphicsConnectionEpoch readerEpoch1 = 9702U;
    const GraphicsConnectionEpoch readerEpoch2 = 9703U;
    QVERIFY(broker.registerPeer(kWriterPeer, writerEpoch, producer, {}).hasValue());
    QVERIFY(broker.registerReaderPeer(kReaderPeer1, readerEpoch1).hasValue());
    QVERIFY(broker.registerReaderPeer(kReaderPeer2, readerEpoch2).hasValue());

    const GraphicsWriterGrant grant = broker.grantWriterExact(kWriterPeer, writerEpoch, 256U, 64U).value();
    {
        auto view = broker.writableView(grant.leaseId, grant.generation, kWriterPeer, writerEpoch).value();
        std::memset(view.data, 0x5A, view.size);
    }
    QVERIFY(broker.publish(grant.leaseId, grant.generation, kWriterPeer, writerEpoch).hasValue());

    GraphicsFrame localFrame;
    {
        auto localView = broker.createLocalReaderView(grant.allocationId, grant.generation).value();
        auto imported = GraphicsSharedAllocation::importReadOnlyBytes(localView, 0U, 256U, 64U).value();
        GraphicsFrameAssembler fb;
        addMonoImageFromSpan(fb, "r", imported, 256, 1);
        localFrame = std::move(fb).publish().value();
    }
    const GraphicsReaderLease reader1 = broker.share(grant.allocationId, grant.generation, kReaderPeer1, readerEpoch1).value();
    QVERIFY(reader1.leaseId != 0U);

    // Reader crash quarantines the backing while it is uncertain.
    QVERIFY(broker.markEpochDisconnectedUncertain(kReaderPeer1, readerEpoch1).hasValue());
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Retiring);
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{1U});
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{256U});
    QCOMPARE(broker.identifyLocalView(*imageBytesRef(localFrame).allocation().get()).error(),
             GraphicsLeaseError::InvalidState);

    // Proof of reader death restores Shared state while live holders remain, so a new reader can use the retained backing.
    const GraphicsDeadEpochProof readerDeadProof{GraphicsEpochDeathReason::ProcessExited, 4601U, 1, true};
    QVERIFY(broker.declareEpochDead(kReaderPeer1, readerEpoch1, readerDeadProof).hasValue());
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{0U});
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{0U});
    QCOMPARE(engine.stats().publishedBytes, std::size_t{256U});
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Shared);
    const auto identity = broker.identifyLocalView(*imageBytesRef(localFrame).allocation().get());
    QVERIFY(identity.hasValue());
    QCOMPARE(identity.value().allocationId, grant.allocationId);
    QCOMPARE(identity.value().generation, grant.generation);

    const auto reader2Res = broker.share(grant.allocationId, grant.generation, kReaderPeer2, readerEpoch2);
    QVERIFY(reader2Res.hasValue());
    QVERIFY(broker.exportReadOnlyDescriptor(grant.allocationId, grant.generation).hasValue());

    // Once every live holder releases, the backing returns cleanly to Idle.
    QVERIFY(broker.releaseLease(reader2Res.value().leaseId, grant.generation, kReaderPeer2, readerEpoch2).hasValue());
    QVERIFY(broker.releaseLease(grant.leaseId, grant.generation, kWriterPeer, writerEpoch).hasValue());
    localFrame = {};
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Idle);
    QCOMPARE(engine.stats().idleBytes, std::size_t{256U});

    // Direct death of a reader holding the sole reference (no writer/local holder left) still frees the backing.
    const GraphicsConnectionEpoch readerEpoch3 = 9704U;
    QVERIFY(broker.registerReaderPeer(kReaderPeer1, readerEpoch3).hasValue());
    const GraphicsWriterGrant grant2 = broker.grantWriterExact(kWriterPeer, writerEpoch, 256U, 64U).value();
    QVERIFY(broker.publish(grant2.leaseId, grant2.generation, kWriterPeer, writerEpoch).hasValue());
    QVERIFY(broker.share(grant2.allocationId, grant2.generation, kReaderPeer1, readerEpoch3).hasValue());
    QVERIFY(broker.releaseLease(grant2.leaseId, grant2.generation, kWriterPeer, writerEpoch).hasValue());
    const GraphicsDeadEpochProof reader3DeadProof{GraphicsEpochDeathReason::ProcessExited, 4602U, 1, true};
    QVERIFY(broker.declareEpochDead(kReaderPeer1, readerEpoch3, reader3DeadProof).hasValue());
    QCOMPARE(broker.backingState(grant2.allocationId).error(), GraphicsLeaseError::UnknownBacking);
    QCOMPARE(engine.stats().idleBytes, std::size_t{0U});
}

void GraphicsEngineSharedBrokerTests::localReaderViewCarriesEngineDomainAndImportsWithoutCopy()
{
    GraphicsEngine engine({4096U});
    auto host = engine.registerProducer({"local-view-domain-host", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    const GraphicsConnectionEpoch epoch = 9801U;
    QVERIFY(broker.registerPeer(kWriterPeer, epoch, host, {}).hasValue());

    const GraphicsWriterGrant grant = broker.grantWriterExact(kWriterPeer, epoch, 256U, 64U).value();
    {
        auto writable = broker.writableView(grant.leaseId, grant.generation, kWriterPeer, epoch).value();
        std::memset(writable.data, 0x3C, writable.size);
    }
    QVERIFY(broker.publish(grant.leaseId, grant.generation, kWriterPeer, epoch).hasValue());

    GraphicsEngine otherEngine({4096U});
    auto otherProducer = otherEngine.registerProducer({"foreign-domain-consumer", 0U, 4096U}).value();
    GraphicsFrame foreignFrame;
    {
        auto view = broker.createLocalReaderView(grant.allocationId, grant.generation).value();
        QVERIFY(view.get() != nullptr);
        QVERIFY(view->domainId() != 0U);
        QCOMPARE(view->domainId(), host.context().domainId());

        auto imported = GraphicsSharedAllocation::importReadOnlyBytes(view, 0U, 256U, 64U);
        QVERIFY(imported.hasValue());
        GraphicsFrameAssembler fb(host.context());
        addMonoImageFromSpan(fb, "local-view", std::move(imported).value(), 256, 1);
        auto publishedRes = std::move(fb).publish();
        QVERIFY(publishedRes.hasValue());
        GraphicsFrame published = std::move(publishedRes).value();

        GraphicsImportReport sameReport{};
        auto sameRes = host.importFrame(published, {}, &sameReport);
        QVERIFY(sameRes.hasValue());
        GraphicsFrame same = std::move(sameRes).value();
        QCOMPARE(sameReport.sameFrame, true);
        QCOMPARE(sameReport.reboundBackings, std::size_t{0U});
        QCOMPARE(sameReport.materializedBackings, std::size_t{0U});
        QCOMPARE(sameReport.copyBytes, std::size_t{0U});
        QVERIFY(same.isValid());

        GraphicsImportReport foreignReport{};
        auto foreignRes = otherProducer.importFrame(published, {}, &foreignReport);
        QVERIFY(foreignRes.hasValue());
        foreignFrame = std::move(foreignRes).value();
        QCOMPARE(foreignReport.sameFrame, false);
        QCOMPARE(foreignReport.materializedFor(GraphicsMaterializeReason::ForeignDomain), std::size_t{1U});
        QCOMPARE(imageBytesRef(foreignFrame).allocation()->domainId(), otherProducer.context().domainId());

        QVERIFY(broker.releaseLease(grant.leaseId, grant.generation, kWriterPeer, epoch).hasValue());
    }
    QCOMPARE(broker.backingState(grant.allocationId).value(), GraphicsBackingState::Idle);
    QCOMPARE(imageBytesRef(foreignFrame).data()[0], std::uint8_t{0x3C});
}

void GraphicsEngineSharedBrokerTests::endedEpochGivesBackItsOpenBufferSet_data()
{
    QTest::addColumn<bool>("clean");
    QTest::newRow("clean close") << true;
    QTest::newRow("dead epoch") << false;
}

void GraphicsEngineSharedBrokerTests::endedEpochGivesBackItsOpenBufferSet()
{
    QFETCH(bool, clean);
    constexpr std::size_t kSlotBytes = 4096U;
    GraphicsEngine engine({kSlotBytes * 4U});
    auto producer = engine.registerProducer({"broker-open-set", 0U, kSlotBytes * 4U}).value();
    GraphicsSharedBroker broker(engine);
    const GraphicsConnectionEpoch epoch = 9902U;
    QVERIFY(broker.registerPeer(kWriterPeer, epoch, producer, {}).hasValue());
    const auto managed = [&] { return broker.globalArenaStats()->managedBytes; };
    const std::size_t before = managed();

    // Every buffer has gone round once: published, given up by the writer and, but for one, by its reader.
    const auto created = broker.createBufferSet(kWriterPeer, epoch, {kSlotBytes, 4096U, 3U});
    QVERIFY(created.hasValue());
    std::vector<GraphicsAllocationRef> readers;
    for (const GraphicsBufferSetSlotGrant& slot : created.value().grants)
    {
        const auto view = broker.writableView(slot.grant.leaseId, slot.grant.generation, kWriterPeer, epoch);
        QVERIFY(view.hasValue());
        std::memset(view.value().data, 0x66, view.value().size);
        QVERIFY(broker.publish(slot.grant.leaseId, slot.grant.generation, kWriterPeer, epoch).hasValue());
        readers.push_back(broker.createLocalReaderView(slot.grant.allocationId, slot.grant.generation).value());
        QVERIFY(broker.releaseLease(slot.grant.leaseId, slot.grant.generation, kWriterPeer, epoch).hasValue());
    }
    readers.resize(1U);
    QVERIFY(managed() > before);
    const std::size_t oneSlot = (managed() - before) / 3U;

    // The producer ends without releasing the set. No lease is left that could keep the epoch open.
    if (clean)
    {
        QVERIFY(broker.closeEpoch(kWriterPeer, epoch).hasValue());
    }
    else
    {
        const GraphicsDeadEpochProof proof{GraphicsEpochDeathReason::ProcessTerminated, 4244U, 10, true};
        QVERIFY(broker.declareEpochDead(kWriterPeer, epoch, proof).hasValue());
    }
    QCOMPARE(managed(), before + oneSlot);
    QCOMPARE(readers.front()->base()[0], std::byte{0x66});
    readers.clear();
    QCOMPARE(managed(), before);
    QCOMPARE(broker.trackedBufferSetCount(), std::size_t{0U});
}

void GraphicsEngineSharedBrokerTests::fixedBufferSetLifecycleBudgetAndClassIsolation()
{
    // Global budget holds 5 x 4096 = 20480 bytes.
    constexpr std::size_t kSlotBytes = 4096U;
    GraphicsEngine engine({kSlotBytes * 5U});
    auto producer = engine.registerProducer({"broker-fixed-set", 0U, kSlotBytes * 5U}).value();
    GraphicsSharedBroker broker(engine);
    const GraphicsConnectionEpoch epoch = 9901U;
    QVERIFY(broker.registerPeer(kWriterPeer, epoch, producer, {{kSlotBytes, 64U, 2U}}).hasValue());

    auto returned = std::make_shared<std::vector<GraphicsBufferSetReturnedSlot>>();
    auto reg = broker.setFixedSlotReturnedCallback({
        returned,
        [](void* ctx, const GraphicsBufferSetReturnedSlot info) noexcept {
            static_cast<std::vector<GraphicsBufferSetReturnedSlot>*>(ctx)->push_back(info);
        }});
    QVERIFY(reg.hasValue());

    // Hold one elastic frame (4096 bytes) so only 4 x 4096 remain in budget.
    const GraphicsWriterGrant elastic = broker.grantWriter(kWriterPeer, epoch, kSlotBytes, 64U).value();
    {
        auto w = broker.writableView(elastic.leaseId, elastic.generation, kWriterPeer, epoch).value();
        std::memset(w.data, 0x5A, w.size);
    }
    QVERIFY(broker.publish(elastic.leaseId, elastic.generation, kWriterPeer, epoch).hasValue());
    auto heldElasticView = broker.createLocalReaderView(elastic.allocationId, elastic.generation).value();
    QVERIFY(broker.releaseLease(elastic.leaseId, elastic.generation, kWriterPeer, epoch).hasValue());

    // All-or-nothing refusal: requesting 5 x 4096 exceeds remaining 4 x 4096 and must NOT evict heldElasticView.
    const auto tooBig = broker.createBufferSet(kWriterPeer, epoch, {kSlotBytes, 4096U, 5U});
    QVERIFY(!tooBig.hasValue());
    QCOMPARE(tooBig.error(), GraphicsLeaseError::Capacity);
    QCOMPARE(heldElasticView->base()[0], std::byte{0x5A});
    QCOMPARE(broker.classBackingCount(kWriterPeer, epoch, kSlotBytes, 64U), std::size_t{1U});

    // A count the 32-bit wire field and slot indexes cannot represent is invalid input,
    // refused before the broker allocates its backing list; the held elastic frame stays.
    if constexpr (sizeof(std::size_t) > sizeof(std::uint32_t))
    {
        const auto unrepresentable = broker.createBufferSet(kWriterPeer, epoch,
            {kSlotBytes, 4096U, static_cast<std::size_t>((std::numeric_limits<std::uint32_t>::max)()) + 1U});
        QVERIFY(!unrepresentable.hasValue());
        QCOMPARE(unrepresentable.error(), GraphicsLeaseError::InvalidInput);
        QCOMPARE(broker.trackedBufferSetCount(), std::size_t{0U});
        QCOMPARE(heldElasticView->base()[0], std::byte{0x5A});
    }

    // Creating a 3-slot fixed set fits (1 elastic + 3 fixed = 4 x 4096 <= 5 x 4096).
    const auto createdRes = broker.createBufferSet(kWriterPeer, epoch, {kSlotBytes, 4096U, 3U});
    QVERIFY(createdRes.hasValue());
    const GraphicsCreatedBufferSet& created = createdRes.value();
    QCOMPARE(created.grants.size(), std::size_t{3U});
    QCOMPARE(created.bytes, kSlotBytes);
    QCOMPARE(created.alignment, std::size_t{4096U});

    // Elastic class path must not see fixed-set backings.
    QCOMPARE(broker.classBackingCount(kWriterPeer, epoch, kSlotBytes, 64U), std::size_t{1U});
    QCOMPARE(broker.classBackingCount(kWriterPeer, epoch, kSlotBytes, 4096U), std::size_t{0U});
    const auto retired = broker.retireExcessBackings(kWriterPeer, epoch, true);
    QVERIFY(retired.hasValue());
    QCOMPARE(retired.value().retiredBackings, std::size_t{0U});

    const auto stats0 = broker.bufferSetStats(kWriterPeer, epoch);
    QCOMPARE(stats0.size(), std::size_t{1U});
    QCOMPARE(stats0[0].setId, created.setId);
    QCOMPARE(stats0[0].withProducer, std::size_t{3U});
    QCOMPARE(stats0[0].withReaders, std::size_t{0U});
    QCOMPARE(stats0[0].allocatedBackings, std::size_t{3U});

    // Publish slot 0, take local reader view, fill remaining budget (5th slot) with another elastic grant
    // so the arena is at 100% capacity when slot 0 returns.
    const auto& slot0 = created.grants[0];
    {
        auto w = broker.writableView(slot0.grant.leaseId, slot0.grant.generation, kWriterPeer, epoch).value();
        std::memset(w.data, 0x77, w.size);
    }
    QVERIFY(broker.publish(slot0.grant.leaseId, slot0.grant.generation, kWriterPeer, epoch).hasValue());
    auto reader0 = broker.createLocalReaderView(slot0.grant.allocationId, slot0.grant.generation).value();
    QVERIFY(broker.releaseLease(slot0.grant.leaseId, slot0.grant.generation, kWriterPeer, epoch).hasValue());

    const auto statsHeld = broker.bufferSetStats(kWriterPeer, epoch);
    QCOMPARE(statsHeld.size(), std::size_t{1U});
    QCOMPARE(statsHeld[0].withProducer, std::size_t{2U});
    QCOMPARE(statsHeld[0].withReaders, std::size_t{1U});

    // Exhaust remaining 1 slot of global budget with a second elastic frame.
    const GraphicsWriterGrant elastic2 = broker.grantWriter(kWriterPeer, epoch, kSlotBytes, 64U).value();
    QVERIFY(broker.publish(elastic2.leaseId, elastic2.generation, kWriterPeer, epoch).hasValue());
    auto heldElasticView2 = broker.createLocalReaderView(elastic2.allocationId, elastic2.generation).value();
    QVERIFY(broker.releaseLease(elastic2.leaseId, elastic2.generation, kWriterPeer, epoch).hasValue());
    QCOMPARE(broker.grantWriter(kWriterPeer, epoch, kSlotBytes, 64U).error(), GraphicsLeaseError::Capacity);

    // Drop reader0 -> FixedReturned fires AND regrantBufferSetSlot succeeds even at 100% budget utilization!
    reader0 = {};
    QCOMPARE(returned->size(), std::size_t{1U});
    QCOMPARE((*returned)[0].setId, created.setId);
    QCOMPARE((*returned)[0].slotIndex, std::uint32_t{0U});
    QCOMPARE((*returned)[0].allocationId, slot0.grant.allocationId);

    const auto regranted = broker.regrantBufferSetSlot(created.setId, 0U, kWriterPeer, epoch);
    QVERIFY(regranted.hasValue());
    QCOMPARE(regranted.value().allocationId, slot0.grant.allocationId);
    QCOMPARE(regranted.value().generation, slot0.grant.generation + 1U);
    QCOMPARE(regranted.value().needsInstall, false);

    // Publish slot 1 and hold reader1, then releaseBufferSet: slots 0 & 2 free immediately,
    // reader1 stays readable and frees when dropped without emitting FixedReturned.
    const auto& slot1 = created.grants[1];
    {
        auto w = broker.writableView(slot1.grant.leaseId, slot1.grant.generation, kWriterPeer, epoch).value();
        std::memset(w.data, 0x99, w.size);
    }
    QVERIFY(broker.publish(slot1.grant.leaseId, slot1.grant.generation, kWriterPeer, epoch).hasValue());
    auto reader1 = broker.createLocalReaderView(slot1.grant.allocationId, slot1.grant.generation).value();
    QVERIFY(broker.releaseLease(slot1.grant.leaseId, slot1.grant.generation, kWriterPeer, epoch).hasValue());

    // Release writer leases for unused slots 0 (regranted) and 2, then release the set.
    QVERIFY(broker.releaseLease(regranted.value().leaseId, regranted.value().generation, kWriterPeer, epoch).hasValue());
    QVERIFY(broker.releaseLease(created.grants[2].grant.leaseId, created.grants[2].grant.generation, kWriterPeer, epoch).hasValue());
    QVERIFY(broker.releaseBufferSet(created.setId, kWriterPeer, epoch).hasValue());

    // Reader1 still readable, and the samples can have more readers as long as there is one.
    QCOMPARE(reader1->base()[0], std::byte{0x99});
    QCOMPARE(broker.backingState(slot1.grant.allocationId).value(), GraphicsBackingState::Retiring);
    const auto identity = broker.identifyLocalView(*reader1.get());
    QVERIFY(identity.hasValue());
    QCOMPARE(identity.value().allocationId, slot1.grant.allocationId);
    const GraphicsConnectionEpoch lateEpoch = epoch + 100U;
    QVERIFY(broker.registerReaderPeer(kReaderPeer1, lateEpoch).hasValue());
    const auto late = broker.share(slot1.grant.allocationId, slot1.grant.generation, kReaderPeer1, lateEpoch);
    QVERIFY(late.hasValue());
    QVERIFY(broker.exportReadOnlyDescriptor(slot1.grant.allocationId, slot1.grant.generation).hasValue());
    auto lateView = broker.createLocalReaderView(slot1.grant.allocationId, slot1.grant.generation).value();

    // Dropping the last one frees the buffer and does NOT emit FixedReturned.
    const std::size_t returnedBefore = returned->size();
    reader1 = {};
    QCOMPARE(lateView->base()[0], std::byte{0x99});
    lateView = {};
    QCOMPARE(broker.backingState(slot1.grant.allocationId).value(), GraphicsBackingState::Retiring);
    QVERIFY(broker.releaseLease(late.value().leaseId, slot1.grant.generation, kReaderPeer1, lateEpoch).hasValue());
    QCOMPARE(returned->size(), returnedBefore);
    QCOMPARE(broker.backingState(slot1.grant.allocationId).error(), GraphicsLeaseError::UnknownBacking);
    // Released buffer set metadata must be pruned once its last backing frees.
    QCOMPARE(broker.trackedBufferSetCount(), std::size_t{0U});

    // Dead-epoch cleanup must also prune buffer set entries immediately.
    const auto deadSet = broker.createBufferSet(kWriterPeer, epoch, {kSlotBytes, 4096U, 2U});
    QVERIFY(deadSet.hasValue());
    QCOMPARE(broker.trackedBufferSetCount(), std::size_t{1U});
    const GraphicsDeadEpochProof deadProof{GraphicsEpochDeathReason::ProcessTerminated, 4243U, 9, true};
    QVERIFY(broker.declareEpochDead(kWriterPeer, epoch, deadProof).hasValue());
    QCOMPARE(broker.trackedBufferSetCount(), std::size_t{0U});

    heldElasticView = {};
    heldElasticView2 = {};
    reg.value().unregister();
}

void GraphicsEngineSharedBrokerTests::fixedBufferSetHugeCountPreflight()
{
    const auto releaseSet = [](GraphicsSharedBroker& broker, const GraphicsConnectionEpoch epoch,
                               const GraphicsCreatedBufferSet& created) {
        for (const GraphicsBufferSetSlotGrant& slot : created.grants)
        {
            QVERIFY2(broker.releaseLease(slot.grant.leaseId, slot.grant.generation, kWriterPeer, epoch).hasValue(),
                "writer lease release failed");
        }
        QVERIFY2(broker.releaseBufferSet(created.setId, kWriterPeer, epoch).hasValue(), "buffer set release failed");
    };

    // A huge representable count of tiny buffers refuses at once, before any
    // count-scaled allocation, and a legal set still works afterwards.
    {
        constexpr std::size_t kBudget = 16U << 20;
        GraphicsEngine engine({kBudget});
        auto producer = engine.registerProducer({"broker-preflight-huge", 0U, kBudget}).value();
        GraphicsSharedBroker broker(engine);
        const GraphicsConnectionEpoch epoch = 9911U;
        QVERIFY(broker.registerPeer(kWriterPeer, epoch, producer, {}).hasValue());
        const std::size_t managedBefore = broker.globalArenaStats()->managedBytes;

        GraphicsResourceEvidence hugeEvidence;
        const auto huge = broker.createBufferSet(kWriterPeer, epoch,
            {64U, 64U, static_cast<std::size_t>((std::numeric_limits<std::uint32_t>::max)())}, &hugeEvidence);
        QVERIFY(!huge.hasValue());
        QCOMPARE(huge.error(), GraphicsLeaseError::Capacity);
        QCOMPARE(hugeEvidence.cause, GraphicsResourceCause::MetadataExhaustion);
        QCOMPARE(broker.trackedBufferSetCount(), std::size_t{0U});
        QCOMPARE(broker.globalArenaStats()->managedBytes, managedBefore);

        const auto legal = broker.createBufferSet(kWriterPeer, epoch, {64U, 64U, 2U});
        QVERIFY(legal.hasValue());
        QCOMPARE(legal.value().grants.size(), std::size_t{2U});
        QVERIFY(legal.value().grants[0].grant.allocationId != 0U);
        QVERIFY(legal.value().grants[1].grant.allocationId != 0U);
        QVERIFY(legal.value().grants[0].grant.allocationId != legal.value().grants[1].grant.allocationId);
        releaseSet(broker, epoch, legal.value());
        QCOMPARE(broker.trackedBufferSetCount(), std::size_t{0U});
    }

    // The payload fits the ceiling (200000 x 64 bytes under 16 MiB) but the
    // management lists and records for the slots alone exceed it, so admission
    // refuses before creating any backing.
    {
        constexpr std::size_t kBudget = 16U << 20;
        GraphicsEngine engine({kBudget});
        auto producer = engine.registerProducer({"broker-preflight-metadata", 0U, kBudget}).value();
        GraphicsSharedBroker broker(engine);
        const GraphicsConnectionEpoch epoch = 9912U;
        QVERIFY(broker.registerPeer(kWriterPeer, epoch, producer, {}).hasValue());
        const std::size_t managedBefore = broker.globalArenaStats()->managedBytes;

        GraphicsResourceEvidence refusedEvidence;
        const auto refused = broker.createBufferSet(kWriterPeer, epoch, {64U, 64U, 200000U}, &refusedEvidence);
        QVERIFY(!refused.hasValue());
        QCOMPARE(refused.error(), GraphicsLeaseError::Capacity);
        QCOMPARE(refusedEvidence.cause, GraphicsResourceCause::MetadataExhaustion);
        QCOMPARE(broker.trackedBufferSetCount(), std::size_t{0U});
        QCOMPARE(broker.globalArenaStats()->managedBytes, managedBefore);

        const auto legal = broker.createBufferSet(kWriterPeer, epoch, {64U, 64U, 2U});
        QVERIFY(legal.hasValue());
        releaseSet(broker, epoch, legal.value());
        QCOMPARE(broker.trackedBufferSetCount(), std::size_t{0U});
    }

    // Same separation against the producer cap alone: the payload fits the cap
    // and the global budget, but the management storage exceeds the cap.
    {
        constexpr std::size_t kGlobalBudget = 64U << 20;
        constexpr std::size_t kProducerCap = 1U << 20;
        GraphicsEngine engine({kGlobalBudget});
        auto producer = engine.registerProducer({"broker-preflight-producer", 0U, kProducerCap}).value();
        GraphicsSharedBroker broker(engine);
        const GraphicsConnectionEpoch epoch = 9913U;
        QVERIFY(broker.registerPeer(kWriterPeer, epoch, producer, {}).hasValue());
        const std::size_t managedBefore = broker.globalArenaStats()->managedBytes;

        GraphicsResourceEvidence refusedEvidence;
        const auto refused = broker.createBufferSet(kWriterPeer, epoch, {64U, 64U, 8000U}, &refusedEvidence);
        QVERIFY(!refused.hasValue());
        QCOMPARE(refused.error(), GraphicsLeaseError::Capacity);
        QCOMPARE(refusedEvidence.cause, GraphicsResourceCause::MetadataExhaustion);
        QCOMPARE(broker.trackedBufferSetCount(), std::size_t{0U});
        QCOMPARE(broker.globalArenaStats()->managedBytes, managedBefore);

        const auto legal = broker.createBufferSet(kWriterPeer, epoch, {4096U, 4096U, 1U});
        QVERIFY(legal.hasValue());
        releaseSet(broker, epoch, legal.value());
    }

    // Boundary: a payload that exactly fills the budget still fits, because the
    // management estimate is feasible on its own and consumes no payload budget.
    {
        constexpr std::size_t kSlotBytes = 4096U;
        constexpr std::size_t kBudget = kSlotBytes * 4U;
        GraphicsEngine engine({kBudget});
        auto producer = engine.registerProducer({"broker-preflight-exact", 0U, kBudget}).value();
        GraphicsSharedBroker broker(engine);
        const GraphicsConnectionEpoch epoch = 9914U;
        QVERIFY(broker.registerPeer(kWriterPeer, epoch, producer, {}).hasValue());

        const auto exact = broker.createBufferSet(kWriterPeer, epoch, {kSlotBytes, 4096U, 4U});
        QVERIFY(exact.hasValue());
        QCOMPARE(exact.value().grants.size(), std::size_t{4U});

        GraphicsResourceEvidence oneMoreEvidence;
        const auto oneMore = broker.createBufferSet(kWriterPeer, epoch, {kSlotBytes, 4096U, 1U}, &oneMoreEvidence);
        QVERIFY(!oneMore.hasValue());
        QCOMPARE(oneMore.error(), GraphicsLeaseError::Capacity);
        // An ordinary payload refusal is not a management-storage refusal.
        QVERIFY(oneMoreEvidence.cause != GraphicsResourceCause::MetadataExhaustion);

        releaseSet(broker, epoch, exact.value());
        QCOMPARE(broker.trackedBufferSetCount(), std::size_t{0U});
        const auto again = broker.createBufferSet(kWriterPeer, epoch, {kSlotBytes, 4096U, 4U});
        QVERIFY(again.hasValue());
        releaseSet(broker, epoch, again.value());
        QCOMPARE(broker.trackedBufferSetCount(), std::size_t{0U});
    }

    // Adaptive monotonicity: the same count gets one metadata verdict regardless
    // of payload size. The metadata estimate for the slots sits between the
    // 4096-byte floor and the 256 MiB effective budget of a covering sample, so
    // the floor-sized payload must not be refused while a larger payload passes.
    // Only 64 real shared mappings are created on provisioning platforms.
    {
        using namespace graphics_backend_detail;
        constexpr std::size_t kFloor = 4096U;
        constexpr std::size_t kEffective = 256U * 1024U * 1024U;
        constexpr std::size_t kCount = 64U;
        auto engine = SharedArenaAccess::createSampledTestEngine(kFloor);
        GraphicsSharedBroker broker(*engine);
        auto producer = engine->registerProducer({"broker-preflight-adaptive"}).value();
        const GraphicsConnectionEpoch epoch = 9915U;
        QVERIFY(broker.registerPeer(kWriterPeer, epoch, producer, {}).hasValue());
        const auto arena = SharedArenaAccess::arenaOf(*engine).lock();
        QVERIFY(arena != nullptr);

        MemoryBudgetSample covering;
        covering.constraints[0] = {1024U * 1024U * 1024U, 512U * 1024U * 1024U, false};
        covering.count = 1U;
        SharedArenaAccess::sampleForTesting(*engine, covering, BudgetClock::now());
        QCOMPARE(engine->stats().globalBudgetBytes, kEffective);
        QCOMPARE(SharedArenaAccess::reclaimTargetBytes(arena), std::optional<std::size_t>{kEffective});

        const auto tiny = broker.createBufferSet(kWriterPeer, epoch, {64U, 64U, kCount});
        const auto larger = [&] {
            if (tiny.hasValue()) releaseSet(broker, epoch, tiny.value());
            return broker.createBufferSet(kWriterPeer, epoch, {4096U, 4096U, kCount});
        }();
#if defined(__APPLE__)
        // Adaptive shared provisioning fails closed on macOS, so passing the
        // metadata gate shows as Allocation and never as the old Capacity refusal.
        QVERIFY(!tiny.hasValue());
        QCOMPARE(tiny.error(), GraphicsLeaseError::Allocation);
        QVERIFY(!larger.hasValue());
        QCOMPARE(larger.error(), GraphicsLeaseError::Allocation);
#else
        QVERIFY(tiny.hasValue());
        QCOMPARE(tiny.value().grants.size(), kCount);
        QVERIFY(larger.hasValue());
        QCOMPARE(larger.value().grants.size(), kCount);
        releaseSet(broker, epoch, larger.value());
#endif
        QCOMPARE(broker.trackedBufferSetCount(), std::size_t{0U});

        // With no valid sample the reclaim target falls back to the floor, and
        // the same count's metadata alone exceeds it again.
        SharedArenaAccess::sampleForTesting(*engine, {}, BudgetClock::now());
        QCOMPARE(engine->stats().globalBudgetBytes, kFloor);
        QCOMPARE(SharedArenaAccess::reclaimTargetBytes(arena), std::optional<std::size_t>{kFloor});
        const std::size_t managedBefore = broker.globalArenaStats()->managedBytes;
        GraphicsResourceEvidence refusedEvidence;
        const auto refused = broker.createBufferSet(kWriterPeer, epoch, {64U, 64U, kCount}, &refusedEvidence);
        QVERIFY(!refused.hasValue());
        QCOMPARE(refused.error(), GraphicsLeaseError::Capacity);
        QCOMPARE(refusedEvidence.cause, GraphicsResourceCause::MetadataExhaustion);
        QCOMPARE(broker.trackedBufferSetCount(), std::size_t{0U});
        QCOMPARE(broker.globalArenaStats()->managedBytes, managedBefore);
    }

    // Simultaneous payload-total overflow and management excess: the management
    // refusal wins. kHugeBytes is the 4096-aligned floor of SIZE_MAX / 4096, so
    // 4102 buffers overflow the payload total, and their management estimate
    // exceeds the 256 KiB budget without any large allocation being attempted.
    {
        constexpr std::size_t kHugeBytes =
            ((std::numeric_limits<std::size_t>::max)() / 4096U / 4096U) * 4096U;
        constexpr std::size_t kBudget = 256U * 1024U;
        GraphicsEngine engine({kBudget});
        auto producer = engine.registerProducer({"broker-preflight-overflow", 0U, kBudget}).value();
        GraphicsSharedBroker broker(engine);
        const GraphicsConnectionEpoch epoch = 9916U;
        QVERIFY(broker.registerPeer(kWriterPeer, epoch, producer, {}).hasValue());
        const std::size_t managedBefore = broker.globalArenaStats()->managedBytes;

        GraphicsResourceEvidence evidence;
        const auto refused = broker.createBufferSet(kWriterPeer, epoch, {kHugeBytes, 4096U, 4102U}, &evidence);
        QVERIFY(!refused.hasValue());
        QCOMPARE(refused.error(), GraphicsLeaseError::Capacity);
        QCOMPARE(evidence.cause, GraphicsResourceCause::MetadataExhaustion);
        QCOMPARE(broker.trackedBufferSetCount(), std::size_t{0U});
        QCOMPARE(broker.globalArenaStats()->managedBytes, managedBefore);

        const auto legal = broker.createBufferSet(kWriterPeer, epoch, {64U, 64U, 2U});
        QVERIFY(legal.hasValue());
        releaseSet(broker, epoch, legal.value());
    }

    // The same overflowing total with management storage inside the budget
    // keeps the ordinary Capacity refusal and its ordinary evidence.
    {
        constexpr std::size_t kHugeBytes =
            ((std::numeric_limits<std::size_t>::max)() / 4096U / 4096U) * 4096U;
        constexpr std::size_t kBudget = 64U << 20;
        GraphicsEngine engine({kBudget});
        auto producer = engine.registerProducer({"broker-preflight-overflow-fit"}).value();
        GraphicsSharedBroker broker(engine);
        const GraphicsConnectionEpoch epoch = 9917U;
        QVERIFY(broker.registerPeer(kWriterPeer, epoch, producer, {}).hasValue());

        GraphicsResourceEvidence evidence;
        const auto refused = broker.createBufferSet(kWriterPeer, epoch, {kHugeBytes, 4096U, 4102U}, &evidence);
        QVERIFY(!refused.hasValue());
        QCOMPARE(refused.error(), GraphicsLeaseError::Capacity);
        QCOMPARE(evidence.cause, GraphicsResourceCause::Unknown);
        QCOMPARE(broker.trackedBufferSetCount(), std::size_t{0U});

        const auto legal = broker.createBufferSet(kWriterPeer, epoch, {64U, 64U, 2U});
        QVERIFY(legal.hasValue());
        releaseSet(broker, epoch, legal.value());
    }
}

void GraphicsEngineSharedBrokerTests::fixedBufferSetRegistrationFailureRollsBack()
{
    // Registration points per slot are the backing insert, then the lease insert,
    // with the set insert last: calls 1/2 are the first slot, 4 the middle lease,
    // 6 the last lease and 7 the set record of a 3-slot set. 20 slots puts the
    // last lease (call 40) beyond the inline pin-cleanup batch capacity.
    const auto releaseSet = [](GraphicsSharedBroker& broker, const GraphicsConnectionEpoch epoch,
                               const GraphicsCreatedBufferSet& created) {
        for (const GraphicsBufferSetSlotGrant& slot : created.grants)
        {
            QVERIFY2(broker.releaseLease(slot.grant.leaseId, slot.grant.generation, kWriterPeer, epoch).hasValue(),
                "writer lease release failed");
        }
        QVERIFY2(broker.releaseBufferSet(created.setId, kWriterPeer, epoch).hasValue(), "buffer set release failed");
    };

    struct Case
    {
        std::size_t failCall;
        std::size_t count;
    };
    const Case cases[] = {{1U, 3U}, {2U, 3U}, {4U, 3U}, {6U, 3U}, {7U, 3U}, {40U, 20U}};
    for (const Case& c : cases)
    {
        GraphicsEngine engine({1U << 20});
        auto producer = engine.registerProducer({"broker-register-oom", 0U, 1U << 20}).value();
        GraphicsSharedBroker broker(engine);
        const GraphicsConnectionEpoch epoch = 9921U;
        QVERIFY(broker.registerPeer(kWriterPeer, epoch, producer, {}).hasValue());
        const std::size_t managedBefore = broker.globalArenaStats()->managedBytes;
        const std::size_t leasesBefore = broker.leaseRecordCount();

        const auto refused = [&] {
            graphics_backend_testing::ScopedRegistrationFailure fail(c.failCall);
            return broker.createBufferSet(kWriterPeer, epoch, {4096U, 4096U, c.count});
        }();
        QVERIFY(!refused.hasValue());
        QCOMPARE(refused.error(), GraphicsLeaseError::Allocation);

        // Nothing of the failed batch stays registered: no set, backing, lease,
        // pin or charge survives, and a legal batch still succeeds afterwards.
        QCOMPARE(broker.trackedBufferSetCount(), std::size_t{0U});
        QVERIFY(broker.bufferSetStats(kWriterPeer, epoch).empty());
        QCOMPARE(broker.leaseRecordCount(), leasesBefore);
        QCOMPARE(broker.globalArenaStats()->managedBytes, managedBefore);
        for (std::size_t i = 0; i < c.count; ++i)
        {
            const GraphicsAllocationId allocId = static_cast<GraphicsAllocationId>(i + 1U);
            QCOMPARE(broker.backingState(allocId).error(), GraphicsLeaseError::UnknownBacking);
            QCOMPARE(broker.activeLeaseCount(allocId), std::size_t{0U});
        }

        const auto legal = broker.createBufferSet(kWriterPeer, epoch, {4096U, 4096U, 2U});
        QVERIFY(legal.hasValue());
        QVERIFY(legal.value().grants[0].grant.allocationId > c.count);
        releaseSet(broker, epoch, legal.value());
        QCOMPARE(broker.trackedBufferSetCount(), std::size_t{0U});
        QCOMPARE(broker.leaseRecordCount(), leasesBefore);
        QCOMPARE(broker.globalArenaStats()->managedBytes, managedBefore);
    }

    // A failed next batch leaves an already registered set untouched: its
    // backings stay Granted under their writer leases and only its charge remains.
    {
        GraphicsEngine engine({1U << 20});
        auto producer = engine.registerProducer({"broker-register-oom-kept", 0U, 1U << 20}).value();
        GraphicsSharedBroker broker(engine);
        const GraphicsConnectionEpoch epoch = 9922U;
        QVERIFY(broker.registerPeer(kWriterPeer, epoch, producer, {}).hasValue());

        const auto kept = broker.createBufferSet(kWriterPeer, epoch, {4096U, 4096U, 3U});
        QVERIFY(kept.hasValue());
        const std::size_t managedKept = broker.globalArenaStats()->managedBytes;
        const std::size_t leasesKept = broker.leaseRecordCount();

        const auto refused = [&] {
            graphics_backend_testing::ScopedRegistrationFailure fail(4U);
            return broker.createBufferSet(kWriterPeer, epoch, {4096U, 4096U, 3U});
        }();
        QVERIFY(!refused.hasValue());
        QCOMPARE(refused.error(), GraphicsLeaseError::Allocation);

        QCOMPARE(broker.trackedBufferSetCount(), std::size_t{1U});
        const auto stats = broker.bufferSetStats(kWriterPeer, epoch);
        QCOMPARE(stats.size(), std::size_t{1U});
        QCOMPARE(stats[0].setId, kept.value().setId);
        QCOMPARE(broker.leaseRecordCount(), leasesKept);
        QCOMPARE(broker.globalArenaStats()->managedBytes, managedKept);
        for (const GraphicsBufferSetSlotGrant& slot : kept.value().grants)
        {
            QCOMPARE(broker.backingState(slot.grant.allocationId).value(), GraphicsBackingState::Granted);
            QCOMPARE(broker.activeLeaseCount(slot.grant.allocationId), std::size_t{1U});
        }

        const auto legal = broker.createBufferSet(kWriterPeer, epoch, {4096U, 4096U, 2U});
        QVERIFY(legal.hasValue());
        releaseSet(broker, epoch, legal.value());
        releaseSet(broker, epoch, kept.value());
        QCOMPARE(broker.trackedBufferSetCount(), std::size_t{0U});
        QCOMPARE(broker.leaseRecordCount(), std::size_t{0U});
    }
}

QTEST_GUILESS_MAIN(GraphicsEngineSharedBrokerTests)
#include "GraphicsSharedBrokerTests.moc"
