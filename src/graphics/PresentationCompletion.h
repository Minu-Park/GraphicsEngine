#pragma once

#include <utility>

/**
 * @brief Completes the current waiter batch in order on the presentation thread.
 * @note Clears the source before callbacks so reentrant registrations wait for
 *       the next batch. Empty callbacks are ignored; exceptions propagate.
 */
template <typename Waiters>
void drainPresentationCompletions(Waiters& waiters)
{
    if (waiters.empty())
    {
        return;
    }
    auto completions = std::move(waiters);
    waiters.clear();
    for (auto& completion : completions)
    {
        if (completion)
        {
            completion();
        }
    }
}
