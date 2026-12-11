#pragma once

#include <QObject>
#include <linux/input-event-codes.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include "InputInjector.hpp"
#include "TimingPolicy.hpp"

class ClickController : public QObject {
    Q_OBJECT
    Q_DISABLE_COPY_MOVE(ClickController)

public:
    enum class Mode : std::uint8_t {
        Click,
        MicroMovement,
    };
    Q_ENUM(Mode)

    enum class StopReason : std::uint8_t {
        Manual,
        AutoStopTimer,
        InjectionFailure,
        SessionClosed,
        SignalTerminated,
    };
    Q_ENUM(StopReason)

    explicit ClickController(InputInjector* injector, QObject* parent = nullptr);
    ~ClickController() override;

    // Configuration methods (thread-safe atomics)
    void setInterval(std::chrono::milliseconds interval) noexcept;
    void setJitter(std::chrono::milliseconds jitter) noexcept;
    void setMouseButton(uint32_t button) noexcept;
    void setMode(Mode mode) noexcept;
    void setAutoStopLimit(std::chrono::seconds limit) noexcept;
    void setStartCountdown(std::chrono::seconds countdown) noexcept;

    [[nodiscard]] std::chrono::milliseconds interval() const noexcept;
    [[nodiscard]] std::chrono::milliseconds jitter() const noexcept;
    [[nodiscard]] uint32_t mouseButton() const noexcept;
    [[nodiscard]] Mode mode() const noexcept;
    [[nodiscard]] std::chrono::seconds autoStopLimit() const noexcept;
    [[nodiscard]] std::chrono::seconds startCountdown() const noexcept;

    [[nodiscard]] bool isRunning() const noexcept;
    [[nodiscard]] uint64_t actionCount() const noexcept;

public slots:
    void start();
    void stop(StopReason reason = StopReason::Manual);

signals:
    void runStarted();
    void runFinished(ClickController::StopReason reason);
    void countdownTick(int remainingSeconds);
    void autoStopTick(int remainingSeconds);
    void injectionErrorOccurred(const QString& errorMessage);

private:
    class ButtonPressGuard;
    class MotionCompensationGuard;

    void workerLoop(const std::stop_token& stopToken);
    [[nodiscard]] bool runCountdown(const std::stop_token& stopToken);
    void waitInterruptible(const std::stop_token& stopToken, std::chrono::milliseconds duration);
    void waitUntilInterruptible(
        const std::stop_token& stopToken,
        std::chrono::steady_clock::time_point deadline
    );
    [[nodiscard]] bool recordInjectionFailure();
    [[nodiscard]] bool executeClickStep(
        const std::stop_token& stopToken,
        uint32_t button,
        std::chrono::milliseconds currentInterval,
        ButtonPressGuard& pressGuard
    );
    [[nodiscard]] bool executeMicroMovementStep(
        const std::stop_token& stopToken,
        MotionCompensationGuard& motionGuard
    );

    InputInjector* m_injector{nullptr};
    std::jthread m_workerThread;
    std::mutex m_cvMutex;
    std::condition_variable_any m_cv;

    std::atomic<int64_t> m_intervalMs{TimingPolicy::DefaultInterval.count()};
    std::atomic<int64_t> m_jitterMs{TimingPolicy::DefaultJitter.count()};
    std::atomic<uint32_t> m_mouseButton{static_cast<uint32_t>(BTN_LEFT)};
    std::atomic<Mode> m_mode{Mode::Click};
    std::atomic<int64_t> m_autoStopSec{TimingPolicy::DefaultAutoStop.count()};
    std::atomic<int64_t> m_countdownSec{TimingPolicy::DefaultCountdown.count()};

    std::atomic<bool> m_running{false};
    std::atomic<uint64_t> m_actionCount{0};
    int m_consecutiveFailures{0};
    static constexpr int kConsecutiveFailureThreshold = 3;
};
