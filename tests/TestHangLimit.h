#pragma once

#include <chrono>

/**
 * @file TestHangLimit.h
 * @brief The one limit for tests that wait for something to happen.
 *
 * A wait ends as soon as its condition holds, so the limit costs nothing when a test passes. It only ends a test
 * that hangs, and it must not decide a verdict: a busy computer may be slow for many seconds.
 */
namespace graphics_test {

inline constexpr std::chrono::seconds hangLimit{60};
inline constexpr int hangLimitMs = 60000;

} // namespace graphics_test
