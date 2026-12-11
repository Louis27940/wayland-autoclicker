#include "ClickController.hpp"
#include <QMetaObject>
#include <algorithm>
#include <optional>

using namespace std::chrono_literals;

namespace {
constexpr int64_t kMaxCountdownSeconds = 30;
constexpr std::chrono::milliseconds kMicroMovementHoldDuration{25};
} // namespace

class ClickController::ButtonPressGuard {
public:
    explicit ButtonPressGuard(InputInjector* injector) noexcept : m_injector(injector) {}

    ~ButtonPressGuard() {
        release();
    }

    ButtonPressGuard(const ButtonPressGuard&) = delete;
    ButtonPressGuard& operator=(const ButtonPressGuard&) = delete;
    ButtonPressGuard(ButtonPressGuard&&) = delete;
    ButtonPressGuard& operator=(ButtonPressGuard&&) = delete;

    void arm(uint32_t button) noexcept {
        m_pressedButton = button;
    }

    [[nodiscard]] bool isArmed() const noexcept {
        return m_pressedButton.has_value();
    }

    void release() {
        if (m_pressedButton.has_value() && m_injector != nullptr) {
            [[maybe_unused]] const bool sent = m_injector->sendButton(*m_pressedButton, false);
            m_pressedButton.reset();
        }
    }

private:
    InputInjector* m_injector{nullptr};
    std::optional<uint32_t> m_pressedButton;
};

class ClickController::MotionCompensationGuard {
public:
    explicit MotionCompensationGuard(InputInjector* injector) noexcept : m_injector(injector) {}

    ~MotionCompensationGuard() {
        compensate();
    }

    MotionCompensationGuard(const MotionCompensationGuard&) = delete;
    MotionCompensationGuard& operator=(const MotionCompensationGuard&) = delete;
    MotionCompensationGuard(MotionCompensationGuard&&) = delete;
    MotionCompensationGuard& operator=(MotionCompensationGuard&&) = delete;

    void record(double dx) noexcept {
        m_pendingDx = dx;
    }

    [[nodiscard]] bool hasPending() const noexcept {
        return m_pendingDx != 0.0;
    }

    void compensate() {
        if (m_pendingDx != 0.0 && m_injector != nullptr) {
            [[maybe_unused]] const bool sent = m_injector->sendMotion(-m_pendingDx, 0.0);
            m_pendingDx = 0.0;
        }
    }

private:
    InputInjector* m_injector{nullptr};
    double m_pendingDx{0.0};
};

ClickController::ClickController(InputInjector* injector, QObject* parent)
    : QObject(parent), m_injector(injector) {}

ClickController::~ClickController() {
    stop(StopReason::Manual);
}

void ClickController::setInterval(std::chrono::milliseconds interval) noexcept {
    m_intervalMs.store(TimingPolicy::clampInterval(interval).count(), std::memory_order_relaxed);
}

void ClickController::setJitter(std::chrono::milliseconds jitter) noexcept {
    const auto currentInterval = std::chrono::milliseconds(m_intervalMs.load(std::memory_order_relaxed));
    m_jitterMs.store(TimingPolicy::clampJitter(jitter, currentInterval).count(), std::memory_order_relaxed);
}

void ClickController::setMouseButton(uint32_t button) noexcept {
    m_mouseButton.store(button, std::memory_order_relaxed);
}

void ClickController::setMode(Mode mode) noexcept {
    m_mode.store(mode, std::memory_order_relaxed);
}

void ClickController::setAutoStopLimit(std::chrono::seconds limit) noexcept {
    m_autoStopSec.store(std::max<int64_t>(0, limit.count()), std::memory_order_relaxed);
}

void ClickController::setStartCountdown(std::chrono::seconds countdown) noexcept {
    m_countdownSec.store(std::clamp<int64_t>(countdown.count(), 0, kMaxCountdownSeconds), std::memory_order_relaxed);
}

std::chrono::milliseconds ClickController::interval() const noexcept {
    return std::chrono::milliseconds{m_intervalMs.load(std::memory_order_relaxed)};
}

std::chrono::milliseconds ClickController::jitter() const noexcept {
    return std::chrono::milliseconds{m_jitterMs.load(std::memory_order_relaxed)};
}

uint32_t ClickController::mouseButton() const noexcept {
    return m_mouseButton.load(std::memory_order_relaxed);
}

ClickController::Mode ClickController::mode() const noexcept {
    return m_mode.load(std::memory_order_relaxed);
}

std::chrono::seconds ClickController::autoStopLimit() const noexcept {
    return std::chrono::seconds{m_autoStopSec.load(std::memory_order_relaxed)};
}

std::chrono::seconds ClickController::startCountdown() const noexcept {
    return std::chrono::seconds{m_countdownSec.load(std::memory_order_relaxed)};
}

bool ClickController::isRunning() const noexcept {
    return m_running.load(std::memory_order_relaxed);
}

uint64_t ClickController::actionCount() const noexcept {
    return m_actionCount.load(std::memory_order_relaxed);
}

void ClickController::start() {
    if (m_running.load(std::memory_order_relaxed)) {
        return;
    }

    if (m_workerThread.joinable()) {
        m_workerThread.request_stop();
        m_workerThread.join();
    }

    m_running.store(true, std::memory_order_relaxed);
    m_consecutiveFailures = 0;

    emit runStarted();

    m_workerThread = std::jthread([this](const std::stop_token& stopToken) {
        workerLoop(stopToken);
    });
}

void ClickController::stop(StopReason reason) {
    if (!m_running.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    m_workerThread.request_stop();
    m_cv.notify_all();

    if (m_workerThread.joinable()) {
        m_workerThread.join();
    }

    emit runFinished(reason);
}

void ClickController::waitInterruptible(const std::stop_token& stopToken, std::chrono::milliseconds duration) {
    std::unique_lock<std::mutex> lock(m_cvMutex);
    m_cv.wait_for(lock, stopToken, duration, [&stopToken] {
        return stopToken.stop_requested();
    });
}

void ClickController::waitUntilInterruptible(
    const std::stop_token& stopToken,
    std::chrono::steady_clock::time_point deadline
) {
    std::unique_lock<std::mutex> lock(m_cvMutex);
    m_cv.wait_until(lock, stopToken, deadline, [&stopToken] {
        return stopToken.stop_requested();
    });
}

bool ClickController::runCountdown(const std::stop_token& stopToken) {
    const auto countdownTotal = m_countdownSec.load(std::memory_order_relaxed);
    for (int64_t remaining = countdownTotal; remaining > 0; --remaining) {
        if (stopToken.stop_requested()) {
            return false;
        }
        QMetaObject::invokeMethod(
            this,
            [this, remaining] { emit countdownTick(static_cast<int>(remaining)); },
            Qt::QueuedConnection
        );
        waitInterruptible(stopToken, 1s);
    }

    if (stopToken.stop_requested()) {
        return false;
    }

    QMetaObject::invokeMethod(
        this,
        [this] { emit countdownTick(0); },
        Qt::QueuedConnection
    );
    return true;
}

bool ClickController::recordInjectionFailure() {
    ++m_consecutiveFailures;
    if (m_consecutiveFailures < kConsecutiveFailureThreshold) {
        return false;
    }
    QMetaObject::invokeMethod(
        this,
        [this] { emit injectionErrorOccurred(QStringLiteral("Injection failed 3 consecutive times")); },
        Qt::QueuedConnection
    );
    return true;
}

bool ClickController::executeClickStep(
    const std::stop_token& stopToken,
    uint32_t button,
    std::chrono::milliseconds currentInterval,
    ButtonPressGuard& pressGuard
) {
    if (m_injector == nullptr || !m_injector->sendButton(button, true)) {
        if (recordInjectionFailure()) {
            return false;
        }
    } else {
        pressGuard.arm(button);
        m_consecutiveFailures = 0;
    }

    waitInterruptible(stopToken, TimingPolicy::randomPressDuration(currentInterval));

    if (!stopToken.stop_requested() && pressGuard.isArmed()) {
        pressGuard.release();
        m_actionCount.fetch_add(1, std::memory_order_relaxed);
    }
    return true;
}

bool ClickController::executeMicroMovementStep(
    const std::stop_token& stopToken,
    MotionCompensationGuard& motionGuard
) {
    if (m_injector == nullptr || !m_injector->sendMotion(1.0, 0.0)) {
        if (recordInjectionFailure()) {
            return false;
        }
    } else {
        motionGuard.record(1.0);
        m_consecutiveFailures = 0;
    }

    waitInterruptible(stopToken, kMicroMovementHoldDuration);

    if (!stopToken.stop_requested() && motionGuard.hasPending()) {
        motionGuard.compensate();
        m_actionCount.fetch_add(1, std::memory_order_relaxed);
    }
    return true;
}

void ClickController::workerLoop(const std::stop_token& stopToken) {
    if (!runCountdown(stopToken)) {
        m_running.store(false, std::memory_order_relaxed);
        return;
    }

    const auto runStartTime = std::chrono::steady_clock::now();
    TimingPolicy timingPolicy;
    timingPolicy.resetGrid(runStartTime, std::chrono::milliseconds(m_intervalMs.load(std::memory_order_relaxed)));

    ButtonPressGuard pressGuard(m_injector);
    MotionCompensationGuard motionGuard(m_injector);
    StopReason stopReason = StopReason::Manual;

    while (!stopToken.stop_requested()) {
        const auto now = std::chrono::steady_clock::now();
        const auto currentInterval = TimingPolicy::clampInterval(
            std::chrono::milliseconds(m_intervalMs.load(std::memory_order_relaxed))
        );
        const auto currentJitter = TimingPolicy::clampJitter(
            std::chrono::milliseconds(m_jitterMs.load(std::memory_order_relaxed)),
            currentInterval
        );
        const auto currentAutoStop = std::chrono::seconds(m_autoStopSec.load(std::memory_order_relaxed));

        if (TimingPolicy::isAutoStopExceeded(runStartTime, now, currentAutoStop)) {
            stopReason = StopReason::AutoStopTimer;
            break;
        }

        if (currentAutoStop > 0s) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - runStartTime);
            const auto remainingSec = static_cast<int>(std::max<int64_t>(0, (currentAutoStop - elapsed).count()));
            QMetaObject::invokeMethod(
                this,
                [this, remainingSec] { emit autoStopTick(remainingSec); },
                Qt::QueuedConnection
            );
        }

        const bool stepOk = (m_mode.load(std::memory_order_relaxed) == Mode::Click)
            ? executeClickStep(stopToken, m_mouseButton.load(std::memory_order_relaxed), currentInterval, pressGuard)
            : executeMicroMovementStep(stopToken, motionGuard);

        if (!stepOk) {
            stopReason = StopReason::InjectionFailure;
            break;
        }
        if (stopToken.stop_requested()) {
            break;
        }

        const auto nextDeadline = timingPolicy.computeNextExecution(
            std::chrono::steady_clock::now(),
            currentInterval,
            currentJitter
        );
        waitUntilInterruptible(stopToken, nextDeadline);
    }

    // Atomically claim runFinished emission so either stop() or workerLoop()
    // emits it exactly once, never twice and never racing with a new start().
    if (m_running.exchange(false, std::memory_order_acq_rel)) {
        QMetaObject::invokeMethod(
            this,
            [this, stopReason] { emit runFinished(stopReason); },
            Qt::QueuedConnection
        );
    }
}
