#include "backend/GraphicsMemoryBudget.h"

#include <algorithm>
#include <atomic>
#include <limits>
#include <new>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#elif defined(__APPLE__)
#include <dispatch/dispatch.h>
#include <mach/mach.h>
#include <sys/sysctl.h>
#include <unistd.h>
#elif defined(__linux__)
#include <charconv>
#include <climits>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <unistd.h>
#endif

namespace graphics_backend_detail {
namespace {

constexpr auto maxSize = (std::numeric_limits<std::size_t>::max)();

bool asBytes(std::uint64_t value, std::size_t unit, std::size_t& bytes) noexcept
{
    if (unit == 0U || value > maxSize / unit) return false;
    bytes = static_cast<std::size_t>(value) * unit;
    return true;
}

#if defined(__linux__)
bool hasWord(std::string_view list, std::string_view word, const char separator)
{
    while (!list.empty())
    {
        const auto end = list.find(separator);
        if (list.substr(0U, end) == word) return true;
        if (end == list.npos) break;
        list.remove_prefix(end + 1U);
    }
    return false;
}

bool parseBytes(std::string_view text, std::uint64_t& value)
{
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc() && result.ptr == text.data() + text.size();
}

std::string decodeMountPath(std::string_view input)
{
    std::string path;
    for (std::size_t i = 0; i < input.size(); ++i)
    {
        if (input[i] != '\\')
        {
            path += input[i];
            continue;
        }
        if (input.size() - i < 4U) return {};
        unsigned int code = 0;
        for (std::size_t digit = 1U; digit <= 3U; ++digit)
        {
            const char c = input[i + digit];
            if (c < '0' || c > '7') return {};
            code = code * 8U + static_cast<unsigned int>(c - '0');
        }
        if (code == 0U || code > 255U) return {};
        path += static_cast<char>(code);
        i += 3U;
    }
    return path;
}

struct ControllerMount
{
    std::filesystem::path mount;
    std::filesystem::path path;
};

bool resolveControllerMount(
    const std::string& membership, bool unified, ControllerMount& controller)
{
    std::ifstream mounts("/proc/self/mountinfo");
    if (!mounts) return false;
    const std::filesystem::path group(membership);
    std::size_t bestDepth = 0;
    for (std::string line; std::getline(mounts, line);)
    {
        const auto separator = line.find(" - ");
        if (separator == line.npos) return false;
        std::istringstream mountFields(line.substr(0U, separator));
        std::string id, parent, device, rootText, mountText;
        if (!(mountFields >> id >> parent >> device >> rootText >> mountText)) return false;
        std::istringstream fsFields(line.substr(separator + 3U));
        std::string type, source, options;
        if (!(fsFields >> type >> source >> options)) return false;
        if (unified ? type != "cgroup2" : type != "cgroup" || !hasWord(options, "memory", ',')) continue;

        const std::filesystem::path root(decodeMountPath(rootText));
        const std::filesystem::path mount(decodeMountPath(mountText));
        if (!root.is_absolute() || !mount.is_absolute()) return false;
        const auto relative = group.lexically_relative(root);
        if (relative.empty()) continue;
        if (std::any_of(relative.begin(), relative.end(), [](const auto& part) { return part == ".."; })) continue;
        const auto leaf = relative == "." ? mount : (mount / relative).lexically_normal();
        const auto depth = static_cast<std::size_t>(std::distance(root.begin(), root.end()));
        // Prefer the mount that exposes the most ancestors.
        if (bestDepth != 0U && bestDepth <= depth) continue;
        controller = {mount, leaf};
        bestDepth = depth;
    }
    return !mounts.bad();
}

bool readLinuxController(MemoryBudgetSample& sample)
{
    std::ifstream groups("/proc/self/cgroup");
    if (!groups) return false;
    std::string v1;
    std::string v2;
    for (std::string line; std::getline(groups, line);)
    {
        const auto first = line.find(':');
        const auto second = first == line.npos ? line.npos : line.find(':', first + 1U);
        if (second == line.npos || second + 1U == line.size() || line[second + 1U] != '/') return false;
        const auto controllers = std::string_view(line).substr(first + 1U, second - first - 1U);
        if (controllers.empty()) v2 = line.substr(second + 1U);
        else if (hasWord(controllers, "memory", ',')) v1 = line.substr(second + 1U);
    }
    if (groups.bad()) return false;
    if (v1.empty() && v2.empty()) return true;
    const bool unified = v1.empty();
    ControllerMount controller;
    if (!resolveControllerMount(unified ? v2 : v1, unified, controller)) return false;
    if (controller.mount.empty()) return false;

    MemoryConstraint tightest;
    bool hasFiniteLimit = false;
    for (auto path = controller.path;; path = path.parent_path())
    {
        const auto limitPath = path / (unified ? "memory.max" : "memory.limit_in_bytes");
        std::error_code error;
        const bool hasLimit = std::filesystem::exists(limitPath, error);
        if (error || (!hasLimit && !unified)) return false;
        if (hasLimit)
        {
            std::string limitText;
            std::uint64_t limit = 0;
            if (!(std::ifstream(limitPath) >> limitText)) return false;
            if (limitText != "max")
            {
                if (!parseBytes(limitText, limit)) return false;
                // v1's page-aligned LONG_MAX represents an unbounded hard limit.
                const bool finite = unified || limit < static_cast<std::uint64_t>(LONG_MAX) - memoryPageSize();
                if (finite)
                {
                    std::uint64_t usage = 0;
                    if (!(std::ifstream(path / (unified ? "memory.current" : "memory.usage_in_bytes")) >> usage))
                        return false;
                    bool applies = true;
                    if (!unified && path != controller.path)
                    {
                        unsigned int hierarchy = 0;
                        if (!(std::ifstream(path / "memory.use_hierarchy") >> hierarchy)) return false;
                        applies = hierarchy != 0U;
                    }
                    if (applies)
                    {
                        MemoryConstraint constraint;
                        if (!asBytes(limit, 1U, constraint.total)
                            || !asBytes(limit > usage ? limit - usage : 0U, 1U, constraint.available)) return false;
                        // Compare A - H without signed overflow.
                        const auto h = memoryHeadroom(constraint.total);
                        const auto oldH = memoryHeadroom(tightest.total);
                        const auto newer = constraintAllowance(maxSize, constraint.available, h, 0U);
                        const auto older = constraintAllowance(maxSize, tightest.available, oldH, 0U);
                        if (!hasFiniteLimit || newer.ceiling < older.ceiling
                            || (newer.ceiling == older.ceiling && newer.room < older.room))
                        {
                            tightest = constraint;
                            hasFiniteLimit = true;
                        }
                    }
                }
            }
        }
        else if (!std::filesystem::is_directory(path, error) || error)
        {
            return false;
        }
        if (path == controller.mount) break;
    }
    if (hasFiniteLimit) sample.constraints[sample.count++] = tightest;
    return true;
}
#endif

} // namespace

std::size_t memoryPageSize() noexcept
{
#if defined(_WIN32)
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    return info.dwPageSize;
#elif defined(__APPLE__) || defined(__linux__)
    const auto size = sysconf(_SC_PAGESIZE);
    return size > 0 ? static_cast<std::size_t>(size) : 0U;
#else
    return 0U;
#endif
}

MemoryBudgetSample readMemoryBudgetSample() noexcept
{
    MemoryBudgetSample sample;
#if defined(_WIN32)
    MEMORYSTATUSEX physical{};
    physical.dwLength = static_cast<DWORD>(sizeof(physical));
    PERFORMANCE_INFORMATION commit{};
    if (!GlobalMemoryStatusEx(&physical) || !K32GetPerformanceInfo(&commit, static_cast<DWORD>(sizeof(commit)))
        || commit.CommitLimit < commit.CommitTotal) return {};
    if (!asBytes(physical.ullTotalPhys, 1U, sample.constraints[0].total)
        || !asBytes(physical.ullAvailPhys, 1U, sample.constraints[0].available)
        || !asBytes(commit.CommitLimit, commit.PageSize, sample.constraints[1].total)
        || !asBytes(commit.CommitLimit - commit.CommitTotal, commit.PageSize, sample.constraints[1].available))
        return {};
    sample.constraints[1].sectionCommit = true;
    sample.count = 2;
    if (physical.ullAvailPageFile < sample.constraints[1].available)
    {
        auto& process = sample.constraints[sample.count++];
        if (!asBytes(physical.ullTotalPageFile, 1U, process.total)
            || !asBytes(physical.ullAvailPageFile, 1U, process.available)) return {};
        // A process-specific restriction need not account for section commit the same way.
    }
#elif defined(__APPLE__)
    std::uint64_t total = 0;
    std::size_t size = sizeof(total);
    vm_statistics64_data_t stats{};
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    const auto host = mach_host_self();
    const auto status = host_statistics64(host, HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&stats), &count);
    mach_port_deallocate(mach_task_self(), host);
    if (status != KERN_SUCCESS || count < HOST_VM_INFO64_COUNT
        || sysctlbyname("hw.memsize", &total, &size, nullptr, 0) != 0 || size != sizeof(total)) return {};
    const auto freePages = stats.free_count >= stats.speculative_count ? stats.free_count - stats.speculative_count : 0U;
    const auto availablePages = static_cast<std::uint64_t>(freePages) + stats.external_page_count;
    auto& physical = sample.constraints[0];
    if (!asBytes(total, 1U, physical.total) || !asBytes(availablePages, memoryPageSize(), physical.available))
        return {};
    physical.available = std::min(physical.total, physical.available);
    sample.count = 1;
#elif defined(__linux__)
    try
    {
        std::ifstream meminfo("/proc/meminfo");
        auto& physical = sample.constraints[0];
        bool hasAvailable = false;
        for (std::string line; std::getline(meminfo, line);)
        {
            std::istringstream fields(line);
            std::string key, unit;
            std::uint64_t value = 0;
            fields >> key;
            if (key != "MemTotal:" && key != "MemAvailable:") continue;
            if (!(fields >> value >> unit) || unit != "kB") return {};
            if (key == "MemAvailable:") hasAvailable = true;
            if (!asBytes(value, 1024U, key == "MemTotal:" ? physical.total : physical.available)) return {};
        }
        if (meminfo.bad() || physical.total == 0U || !hasAvailable) return {};
        sample.count = 1;
        if (!readLinuxController(sample)) return {};
    }
    catch (...)
    {
        return {};
    }
#endif
    return sample;
}

#if defined(__APPLE__)
struct BudgetPressureMonitor::State
{
    // Pressure occupies two low bits. Each critical event advances the high
    // bits, so a later NORMAL cannot reopen an older memory sample.
    std::atomic<std::uint64_t> reading{0};
    dispatch_group_t stopped = dispatch_group_create();
    dispatch_queue_t queue = dispatch_queue_create("GraphicsEngine.memory-pressure", DISPATCH_QUEUE_SERIAL);
    dispatch_source_t source = nullptr;
};
#endif

BudgetPressureMonitor::BudgetPressureMonitor() noexcept
{
#if defined(__APPLE__)
    m_state = new (std::nothrow) State;
    if (!m_state || !m_state->queue || !m_state->stopped) return;
    m_state->source = dispatch_source_create(DISPATCH_SOURCE_TYPE_MEMORYPRESSURE, 0U,
        DISPATCH_MEMORYPRESSURE_NORMAL | DISPATCH_MEMORYPRESSURE_WARN | DISPATCH_MEMORYPRESSURE_CRITICAL,
        m_state->queue);
    if (!m_state->source) return;
    dispatch_group_enter(m_state->stopped);
    dispatch_set_context(m_state->source, m_state);
    dispatch_source_set_cancel_handler_f(m_state->source, [](void* context) {
        dispatch_group_leave(static_cast<State*>(context)->stopped);
    });
    dispatch_source_set_event_handler_f(m_state->source, [](void* context) {
        auto& state = *static_cast<State*>(context);
        const auto events = dispatch_source_get_data(state.source);
        const auto pressure = (events & DISPATCH_MEMORYPRESSURE_CRITICAL) != 0U ? MemoryPressure::Critical
            : (events & DISPATCH_MEMORYPRESSURE_WARN) != 0U ? MemoryPressure::Warning : MemoryPressure::Normal;
        auto revision = state.reading.load(std::memory_order_relaxed) >> 2U;
        if (pressure == MemoryPressure::Critical) ++revision;
        state.reading.store((revision << 2U) | static_cast<std::uint64_t>(pressure), std::memory_order_release);
    });
    dispatch_activate(m_state->source);
#endif
}

BudgetPressureMonitor::~BudgetPressureMonitor()
{
#if defined(__APPLE__)
    if (!m_state) return;
    if (m_state->source)
    {
        dispatch_source_cancel(m_state->source);
        dispatch_group_wait(m_state->stopped, DISPATCH_TIME_FOREVER);
        dispatch_release(m_state->source);
    }
    if (m_state->queue) dispatch_release(m_state->queue);
    if (m_state->stopped) dispatch_release(m_state->stopped);
    delete m_state;
#endif
}

PressureReading BudgetPressureMonitor::reading() const noexcept
{
#if defined(__APPLE__)
    if (!m_state || !m_state->source) return {MemoryPressure::Critical, 0U};
    const auto encoded = m_state->reading.load(std::memory_order_acquire);
    return {static_cast<MemoryPressure>(encoded & 3U), encoded >> 2U};
#else
    return {};
#endif
}

} // namespace graphics_backend_detail
