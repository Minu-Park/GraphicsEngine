// Keep runtime contract assertions active in optimized test builds.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "engine/GraphicsFrameBuilder.h"

#include <cassert>
#include <cstdint>
#include <memory>
#include <numeric>
#include <type_traits>
#include <vector>

// Published samples are read-only: no mutable accessor and no vector bridge.
static_assert(std::is_same_v<decltype(std::declval<GraphicsSpan<float>&>().data()), const float*>);
static_assert(std::is_same_v<decltype(std::declval<GraphicsSpan<float>&>()[0]), const float&>);
static_assert(!std::is_convertible_v<GraphicsSpan<float>, std::vector<float>>);
static_assert(!std::is_constructible_v<GraphicsSpan<float>, const float*, std::size_t>);
// Write authority is unique: regions move but never copy, and the builder never moves.
static_assert(!std::is_copy_constructible_v<GraphicsWriteRegion<float>>);
static_assert(std::is_nothrow_move_constructible_v<GraphicsWriteRegion<float>>);
static_assert(!std::is_move_constructible_v<GraphicsFrameBuilder>);

namespace {

struct CountingOwner
{
    std::vector<std::uint16_t> samples;
};

void reserveAndSeal()
{
    GraphicsFrameBuilder builder;
    auto region = builder.reserve<float>(1024, 64);
    assert(region);
    assert(builder.openWriteRegions() == 1);
    assert(reinterpret_cast<std::uintptr_t>(region.value().data()) % 64 == 0);
    std::iota(region.value().begin(), region.value().end(), 0.0f);
    const float* written = region.value().data();
    auto span = builder.seal(std::move(region).value());
    assert(builder.openWriteRegions() == 0);
    assert(span.size() == 1024 && span.data() == written && span[1023] == 1023.0f);
    assert(span.allocation()->origin() == GraphicsAllocationOrigin::LocalHeap);
    assert(span.allocation()->capacity() == 1024 * sizeof(float));
    assert(span.byteOffset() == 0);
}

void abandonedRegionClosesAndFrees()
{
    GraphicsFrameBuilder builder;
    {
        auto region = builder.reserve<std::uint8_t>(16);
        assert(region && builder.openWriteRegions() == 1);
        auto moved = std::move(region).value();
        assert(moved.isOpen() && builder.openWriteRegions() == 1);
    }
    assert(builder.openWriteRegions() == 0);
}

void sealRejectsForeignRegion()
{
    GraphicsFrameBuilder first;
    GraphicsFrameBuilder second;
    auto region = first.reserve<int>(4);
    assert(region);
    auto span = second.seal(std::move(region).value());
    assert(span.empty());
    assert(first.openWriteRegions() == 1);
}

void copySharesNothingWithSource()
{
    GraphicsFrameBuilder builder;
    std::vector<double> source{1.0, 2.0, 3.0};
    auto span = builder.copy(source.data(), source.size());
    assert(span && span.value().size() == 3);
    source[0] = 9.0;
    assert(span.value()[0] == 1.0);
    assert(!builder.copy<double>(nullptr, 2));
    assert(builder.copy<double>(nullptr, 0).value().empty());
}

void adoptMovesWithoutCopy()
{
    GraphicsFrameBuilder builder;
    std::vector<std::uint32_t> values(1000, 7U);
    values.reserve(2000);
    const auto* original = values.data();
    auto span = builder.adopt(std::move(values));
    assert(span && span.value().data() == original && span.value().size() == 1000);
    // The allocation keeps the vector's whole block alive and accounts for it.
    assert(span.value().allocation()->capacity() == 2000 * sizeof(std::uint32_t));
    assert(span.value().allocation()->origin() == GraphicsAllocationOrigin::Adopted);
    assert(span.value().allocation()->state() == GraphicsAllocationState::Published);
}

void borrowReferencesImmutableAndCopiesMutable()
{
    GraphicsFrameBuilder builder;
    auto owner = std::make_shared<CountingOwner>();
    owner->samples.assign(64, 5U);
    std::weak_ptr<CountingOwner> watch = owner;
    const auto* samples = owner->samples.data();

    auto shared = builder.borrow(owner, samples, 64, GraphicsBorrow::Immutable);
    assert(shared && shared.value().data() == samples);
    assert(shared.value().allocation()->origin() == GraphicsAllocationOrigin::Borrowed);

    auto copied = builder.borrow(owner, samples, 64, GraphicsBorrow::Mutable);
    assert(copied && copied.value().data() != samples && copied.value()[63] == 5U);

    owner.reset();
    assert(!watch.expired());
    {
        auto keep = std::move(shared).value();
        assert(keep[0] == 5U);
    }
    assert(watch.expired());

    std::uint8_t bytes[8] = {};
    assert(!builder.borrow<std::uint16_t>(nullptr, reinterpret_cast<const std::uint16_t*>(bytes + 1), 2,
                                          GraphicsBorrow::Immutable));
}

void spanCopiesShareTheAllocation()
{
    GraphicsFrameBuilder builder;
    auto span = builder.adopt(std::vector<float>(8, 1.0f)).value();
    GraphicsSpan<float> copy = span;
    assert(copy.allocation() == span.allocation() && copy.data() == span.data());
    auto tail = span.subspan(6, 2);
    assert(tail.size() == 2 && tail.allocation() == span.allocation() && tail.byteOffset() == 6 * sizeof(float));
    assert(span.subspan(7, 2).empty());
}

void spansOutliveTheirBuilder()
{
    GraphicsSpan<int> kept;
    {
        GraphicsFrameBuilder builder;
        auto region = builder.reserve<int>(3).value();
        region[0] = 4; region[1] = 5; region[2] = 6;
        kept = builder.seal(std::move(region));
    }
    assert(kept.size() == 3 && kept[2] == 6);
}

void invalidRequestsAreTyped()
{
    GraphicsFrameBuilder builder;
    assert(builder.reserve<float>(1, 2).error() == GraphicsFrameError::InvalidInput);
    assert(builder.reserve<float>((std::numeric_limits<std::size_t>::max)()).error()
           == GraphicsFrameError::InvalidInput);
    assert(builder.reserve<std::uint8_t>(1, 3).error() == GraphicsFrameError::InvalidInput);
}

} // namespace

int main()
{
    reserveAndSeal();
    abandonedRegionClosesAndFrees();
    sealRejectsForeignRegion();
    copySharesNothingWithSource();
    adoptMovesWithoutCopy();
    borrowReferencesImmutableAndCopiesMutable();
    spanCopiesShareTheAllocation();
    spansOutliveTheirBuilder();
    invalidRequestsAreTyped();
    return 0;
}
