#pragma once

/**
 * @file GraphicsFrameAdapter.h
 * @brief Thin compile-time adapter contract for source-specific converters.
 */

#include "engine/GraphicsFrame.h"

#include <cstddef>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

/** Neutral synchronous callback used by device-owned adapter streams. */
using GraphicsFrameCallback = std::function<void(GraphicsFrame&&, unsigned int sourceIndex)>;

/**
 * Shared lifetime fence for callbacks copied by SDK dispatchers.
 *
 * A late callback keeps the token alive and exits before touching its adapter;
 * callbacks that already entered are drained before the owning stream dies.
 */
class GraphicsFrameCallbackGate final
{
private:
    struct State
    {
        std::mutex mutex;
        std::condition_variable changed;
        std::size_t active = 0U;
        bool stopping = false;
    };

public:
    using Token = std::shared_ptr<State>;

    class Lease final
    {
    public:
        explicit Lease(Token state) noexcept
            : _state(std::move(state))
        {
            if (!_state)
            {
                return;
            }

            std::lock_guard<std::mutex> lock(_state->mutex);
            if (_state->stopping)
            {
                return;
            }
            ++_state->active;
            _entered = true;
        }

        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;

        Lease(Lease&& other) noexcept
            : _state(std::move(other._state)),
              _entered(std::exchange(other._entered, false))
        {
        }

        Lease& operator=(Lease&& other) noexcept
        {
            if (this == &other)
            {
                return *this;
            }
            release();
            _state = std::move(other._state);
            _entered = std::exchange(other._entered, false);
            return *this;
        }

        ~Lease()
        {
            release();
        }

        explicit operator bool() const noexcept { return _entered; }

    private:
        void release() noexcept
        {
            if (!_entered || !_state)
            {
                return;
            }

            std::lock_guard<std::mutex> lock(_state->mutex);
            if (_state->active > 0U)
            {
                --_state->active;
            }
            _entered = false;
            if (_state->active == 0U)
            {
                _state->changed.notify_all();
            }
        }

        Token _state;
        bool _entered = false;
    };

    GraphicsFrameCallbackGate()
        : _state(std::make_shared<State>())
    {
    }

    GraphicsFrameCallbackGate(const GraphicsFrameCallbackGate&) = delete;
    GraphicsFrameCallbackGate& operator=(const GraphicsFrameCallbackGate&) = delete;

    [[nodiscard]] Token token() const noexcept { return _state; }

    void beginShutdown() noexcept
    {
        const Token state = _state;
        if (!state)
        {
            return;
        }
        std::lock_guard<std::mutex> lock(state->mutex);
        state->stopping = true;
    }

    void waitForDrain() noexcept
    {
        const Token state = _state;
        if (!state)
        {
            return;
        }
        std::unique_lock<std::mutex> lock(state->mutex);
        state->changed.wait(lock, [&state]() { return state->active == 0U; });
    }

private:
    Token _state;
};

template <typename Derived, typename Source>
class GraphicsFrameAdapter
{
public:
    [[nodiscard]] std::optional<GraphicsFrame> convertFrame(
        const Source& source,
        const GraphicsFrameRequest& request) const
    {
        auto result = static_cast<const Derived&>(*this).convertGraphicsFrame(source, request);
        if (!result.has_value() || !result->isValid())
        {
            return std::nullopt;
        }
        return result;
    }

protected:
    constexpr GraphicsFrameAdapter() noexcept = default;
    ~GraphicsFrameAdapter() = default;
};
