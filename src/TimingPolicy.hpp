#pragma once

#include <algorithm>
#include <chrono>
#include <utility>

class TimingPolicy {
public:
    static constexpr std::chrono::milliseconds MinInterval{200};
    static constexpr std::chrono::milliseconds MaxInterval{600000};
    static constexpr std::chrono::milliseconds DefaultInterval{1000};
    static constexpr std::chrono::milliseconds DefaultJitter{80};
    static constexpr std::chrono::seconds DefaultCountdown{3};
    static constexpr std::chrono::seconds DefaultAutoStop{0};

    [[nodiscard]] static constexpr std::chrono::milliseconds clampInterval(
        std::chrono::milliseconds interval
    ) noexcept {
        return std::clamp(interval, MinInterval, MaxInterval);
    }

    [[nodiscard]] static constexpr std::chrono::milliseconds clampJitter(
        std::chrono::milliseconds jitter, // NOLINT(bugprone-easily-swappable-parameters) -- public API preserved
        std::chrono::milliseconds interval
    ) noexcept {
        const auto clampedInterval = clampInterval(interval);
        const auto maxJitter = clampedInterval / 2;
        return std::clamp(jitter, std::chrono::milliseconds{0}, maxJitter);
    }

    [[nodiscard]] static constexpr std::pair<std::chrono::milliseconds, std::chrono::milliseconds>
    calculatePressDurationBounds(std::chrono::milliseconds interval) noexcept {
        constexpr std::chrono::milliseconds kMaxPressDuration{35};
        constexpr std::chrono::milliseconds kMinPressDuration{20};
        const auto percent35 = std::chrono::duration_cast<std::chrono::milliseconds>(interval * 35 / 100);
        const auto maxBound = std::min(kMaxPressDuration, percent35);
        const auto minBound = std::min(kMinPressDuration, maxBound);
        return {minBound, maxBound};
    }

    [[nodiscard]] static std::chrono::milliseconds randomPressDuration(std::chrono::milliseconds interval);

    [[nodiscard]] static constexpr bool isAutoStopExceeded(
        std::chrono::steady_clock::time_point startTime,
        std::chrono::steady_clock::time_point currentTime,
        std::chrono::seconds autoStopLimit
    ) noexcept {
        if (autoStopLimit <= std::chrono::seconds{0}) {
            return false;
        }
        return (currentTime - startTime) >= autoStopLimit;
    }

    [[nodiscard]] static std::chrono::steady_clock::time_point applyJitter(
        std::chrono::steady_clock::time_point nominal,
        std::chrono::milliseconds clampedJitter
    );

    void resetGrid(std::chrono::steady_clock::time_point start, std::chrono::milliseconds interval) noexcept;
    [[nodiscard]] std::chrono::steady_clock::time_point nextNominalDeadline() noexcept;
    [[nodiscard]] std::chrono::steady_clock::time_point computeNextExecution(
        std::chrono::steady_clock::time_point now,
        std::chrono::milliseconds interval,
        std::chrono::milliseconds jitter
    );

private:
    std::chrono::steady_clock::time_point m_currentDeadline;
    std::chrono::milliseconds m_gridInterval{DefaultInterval};
};
