#include "TimingPolicy.hpp"
#include <random>

using namespace std::chrono_literals;

namespace {
[[nodiscard]] std::mt19937_64& threadRng() noexcept {
    thread_local std::mt19937_64 rng = []() noexcept {
        try {
            return std::mt19937_64{std::random_device{}()};
        } catch (...) {
            const auto seed = static_cast<std::mt19937_64::result_type>(
                std::chrono::steady_clock::now().time_since_epoch().count()
            );
            return std::mt19937_64{seed};
        }
    }();
    return rng;
}
} // namespace

std::chrono::milliseconds TimingPolicy::randomPressDuration(std::chrono::milliseconds interval) {
    const auto [minBound, maxBound] = calculatePressDurationBounds(interval);
    if (minBound >= maxBound) {
        return minBound;
    }
    std::uniform_int_distribution<long long> dist(minBound.count(), maxBound.count());
    return std::chrono::milliseconds{dist(threadRng())};
}

void TimingPolicy::resetGrid(
    std::chrono::steady_clock::time_point start,
    std::chrono::milliseconds interval
) noexcept {
    m_gridInterval = clampInterval(interval);
    m_currentDeadline = start;
}

std::chrono::steady_clock::time_point TimingPolicy::nextNominalDeadline() noexcept {
    m_currentDeadline += m_gridInterval;
    return m_currentDeadline;
}

std::chrono::steady_clock::time_point TimingPolicy::applyJitter(
    std::chrono::steady_clock::time_point nominal,
    std::chrono::milliseconds clampedJitter
) {
    if (clampedJitter <= 0ms) {
        return nominal;
    }
    std::uniform_int_distribution<long long> dist(-clampedJitter.count(), clampedJitter.count());
    return nominal + std::chrono::milliseconds{dist(threadRng())};
}

std::chrono::steady_clock::time_point TimingPolicy::computeNextExecution(
    std::chrono::steady_clock::time_point now,
    std::chrono::milliseconds interval, // NOLINT(bugprone-easily-swappable-parameters) -- public API preserved
    std::chrono::milliseconds jitter
) {
    m_gridInterval = clampInterval(interval);
    const auto clampedJitter = clampJitter(jitter, m_gridInterval);

    if (m_currentDeadline < now) {
        const auto diff = now - m_currentDeadline;
        const auto missedSteps = (diff / m_gridInterval) + 1;
        m_currentDeadline += missedSteps * m_gridInterval;
    } else {
        m_currentDeadline += m_gridInterval;
    }

    auto executionTime = applyJitter(m_currentDeadline, clampedJitter);
    if (executionTime < now) {
        executionTime = now;
    }
    return executionTime;
}
