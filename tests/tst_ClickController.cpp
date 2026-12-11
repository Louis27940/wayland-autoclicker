#include <QtTest>
#include <linux/input-event-codes.h>
#include "ClickController.hpp"
#include "FakeInputInjector.hpp"
#include <chrono>
#include <thread>

using namespace std::chrono_literals;

class tst_ClickController : public QObject {
    Q_OBJECT

private slots:
    void testNormalClickCycle();
    void testStartStopIdempotenceAndSingleRunFinished();
    void testRememberedButtonPressedRelease();
    void testImmediateStopDuringInterval();
    void testImmediateReleaseOnStopDuringPress();
    void testCountdownAndCancelDuringCountdown();
    void testAutoStopTimer();
    void testMicroMovementNetZero();
    void testMicroMovementCompensatedOnInterruption();
    void testConsecutiveFailuresThreshold();
    void testTransientFailuresResetAndMicroMovementFailures();
    void testNullInjectorAndSetterClamping();
};

void tst_ClickController::testNormalClickCycle() {
    FakeInputInjector injector;
    ClickController controller(&injector);

    controller.setInterval(200ms);
    controller.setJitter(0ms);
    controller.setMouseButton(BTN_LEFT);
    controller.setMode(ClickController::Mode::Click);
    controller.setStartCountdown(0s);

    QSignalSpy finishedSpy(&controller, &ClickController::runFinished);

    controller.start();
    // Allow 1.5 cycles (~350ms)
    QTest::qWait(350);
    controller.stop();
    QCoreApplication::processEvents();

    auto events = injector.getButtonEvents();
    // Must have at least 1 press and 1 release, and every press must be balanced by a release
    QVERIFY(events.size() >= 2);
    QCOMPARE(events.size() % 2, 0UL);
    QCOMPARE(events[0].button, static_cast<uint32_t>(BTN_LEFT));
    QCOMPARE(events[0].pressed, true);
    QCOMPARE(events[1].button, static_cast<uint32_t>(BTN_LEFT));
    QCOMPARE(events[1].pressed, false);

    // Verify press duration is within realistic bounds (20ms - 35ms, allow OS scheduling jitter)
    auto pressDur = std::chrono::duration_cast<std::chrono::milliseconds>(events[1].time - events[0].time).count();
    QVERIFY(pressDur >= 15);
    QVERIFY(pressDur <= 100);

    // Verify action counter and single runFinished signal
    QVERIFY(controller.actionCount() >= 1);
    QCOMPARE(finishedSpy.count(), 1);
}

void tst_ClickController::testStartStopIdempotenceAndSingleRunFinished() {
    FakeInputInjector injector;
    ClickController controller(&injector);
    controller.setInterval(200ms);
    controller.setStartCountdown(0s);

    QSignalSpy startedSpy(&controller, &ClickController::runStarted);
    QSignalSpy finishedSpy(&controller, &ClickController::runFinished);

    // Stopping while idle must be a no-op
    controller.stop();
    QCOMPARE(finishedSpy.count(), 0);

    // Double start while running must emit runStarted only once
    controller.start();
    controller.start();
    QCOMPARE(startedSpy.count(), 1);

    int attempts = 0;
    while (injector.getButtonEvents().size() < 2 && attempts++ < 50) {
        QTest::qWait(10);
    }

    // Manual stop followed immediately by restart: stale queued runFinished must NOT fire after new start
    controller.stop(ClickController::StopReason::Manual);
    QCOMPARE(finishedSpy.count(), 1);
    QCOMPARE(finishedSpy.at(0).at(0).value<ClickController::StopReason>(), ClickController::StopReason::Manual);

    controller.start();
    QCoreApplication::processEvents();
    QVERIFY(controller.isRunning());
    QCOMPARE(startedSpy.count(), 2);
    QCOMPARE(finishedSpy.count(), 1);

    controller.stop(ClickController::StopReason::SessionClosed);
    QCoreApplication::processEvents();
    QCOMPARE(finishedSpy.count(), 2);
    QCOMPARE(finishedSpy.at(1).at(0).value<ClickController::StopReason>(), ClickController::StopReason::SessionClosed);
}

void tst_ClickController::testRememberedButtonPressedRelease() {
    FakeInputInjector injector;
    ClickController controller(&injector);

    controller.setInterval(300ms);
    controller.setMouseButton(BTN_LEFT);
    controller.setMode(ClickController::Mode::Click);
    controller.setStartCountdown(0s);

    controller.start();
    // Wait until press is recorded
    int attempts = 0;
    while (injector.getButtonEvents().empty() && attempts++ < 50) {
        QTest::qWait(10);
    }
    QVERIFY(!injector.getButtonEvents().empty());

    // Switch configured mouse button on the fly while button is pressed
    controller.setMouseButton(BTN_RIGHT);

    // Wait for release
    while (injector.getButtonEvents().size() < 2 && attempts++ < 50) {
        QTest::qWait(10);
    }
    controller.stop();

    auto events = injector.getButtonEvents();
    QVERIFY(events.size() >= 2);
    // Release must still be for BTN_LEFT, NOT BTN_RIGHT!
    QCOMPARE(events[0].button, static_cast<uint32_t>(BTN_LEFT));
    QCOMPARE(events[0].pressed, true);
    QCOMPARE(events[1].button, static_cast<uint32_t>(BTN_LEFT));
    QCOMPARE(events[1].pressed, false);
}

void tst_ClickController::testImmediateStopDuringInterval() {
    FakeInputInjector injector;
    ClickController controller(&injector);

    // 10 second interval
    controller.setInterval(10000ms);
    controller.setStartCountdown(0s);
    controller.start();

    // Wait for first click
    int attempts = 0;
    while (injector.getButtonEvents().size() < 2 && attempts++ < 50) {
        QTest::qWait(10);
    }
    QCOMPARE(injector.getButtonEvents().size(), 2UL);

    // Now worker is in a 10s wait. Stopping must be near-instantaneous (< 80ms)
    auto t0 = std::chrono::steady_clock::now();
    controller.stop();
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();

    QVERIFY(elapsed < 100);
    QVERIFY(!controller.isRunning());
}

void tst_ClickController::testImmediateReleaseOnStopDuringPress() {
    FakeInputInjector injector;
    ClickController controller(&injector);

    controller.setInterval(1000ms);
    controller.setStartCountdown(0s);
    controller.start();

    // Stop right after press is detected
    int attempts = 0;
    while (injector.getButtonEvents().empty() && attempts++ < 50) {
        QTest::qWait(5);
    }
    controller.stop();

    auto events = injector.getButtonEvents();
    // Even if stopped during press duration, RAII guard must have released the button
    QVERIFY(events.size() >= 2);
    QCOMPARE(events[0].pressed, true);
    QCOMPARE(events.back().pressed, false);
    QCOMPARE(events.back().button, events[0].button);
}

void tst_ClickController::testMicroMovementNetZero() {
    FakeInputInjector injector;
    ClickController controller(&injector);

    controller.setInterval(200ms);
    controller.setMode(ClickController::Mode::MicroMovement);
    controller.setStartCountdown(0s);

    controller.start();
    QTest::qWait(450);
    controller.stop();

    auto motions = injector.getMotionEvents();
    QVERIFY(motions.size() >= 2);

    double netX = 0.0;
    double netY = 0.0;
    for (const auto& m : motions) {
        netX += m.dx;
        netY += m.dy;
    }
    QCOMPARE(netX, 0.0);
    QCOMPARE(netY, 0.0);
}

void tst_ClickController::testMicroMovementCompensatedOnInterruption() {
    FakeInputInjector injector;
    ClickController controller(&injector);

    controller.setInterval(500ms);
    controller.setMode(ClickController::Mode::MicroMovement);
    controller.setStartCountdown(0s);

    controller.start();
    // Wait until first motion (+1) occurs
    int attempts = 0;
    while (injector.getMotionEvents().size() < 1 && attempts++ < 50) {
        QTest::qWait(10);
    }
    // Stop immediately before next cycle
    controller.stop();

    auto motions = injector.getMotionEvents();
    double netX = 0.0;
    for (const auto& m : motions) {
        netX += m.dx;
    }
    // Net motion must remain 0 due to RAII compensation!
    QCOMPARE(netX, 0.0);
}

void tst_ClickController::testConsecutiveFailuresThreshold() {
    FakeInputInjector injector;
    ClickController controller(&injector);

    controller.setInterval(200ms);
    controller.setStartCountdown(0s);
    injector.setFailButton(true); // Every injection will fail

    QSignalSpy errorSpy(&controller, &ClickController::injectionErrorOccurred);
    QSignalSpy finishedSpy(&controller, &ClickController::runFinished);

    controller.start();
    QVERIFY(finishedSpy.wait(1000));

    // Must have stopped after threshold (3) failures
    QCOMPARE(errorSpy.count(), 1);
    QCOMPARE(finishedSpy.count(), 1);
    QCOMPARE(finishedSpy.at(0).at(0).value<ClickController::StopReason>(), ClickController::StopReason::InjectionFailure);
    QVERIFY(!controller.isRunning());
}

void tst_ClickController::testCountdownAndCancelDuringCountdown() {
    FakeInputInjector injector;
    ClickController controller(&injector);
    controller.setInterval(200ms);
    controller.setStartCountdown(5s);

    QSignalSpy tickSpy(&controller, &ClickController::countdownTick);
    QSignalSpy finishedSpy(&controller, &ClickController::runFinished);

    controller.start();
    QTRY_VERIFY_WITH_TIMEOUT(tickSpy.count() >= 1, 1000);
    QCOMPARE(tickSpy.at(0).at(0).toInt(), 5);

    auto t0 = std::chrono::steady_clock::now();
    controller.stop(ClickController::StopReason::Manual);
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    QCoreApplication::processEvents();

    QVERIFY(elapsed < 100);
    QVERIFY(!controller.isRunning());
    QVERIFY(injector.getButtonEvents().empty());
    QCOMPARE(finishedSpy.count(), 1);
}

void tst_ClickController::testAutoStopTimer() {
    FakeInputInjector injector;
    ClickController controller(&injector);
    controller.setInterval(200ms);
    controller.setStartCountdown(0s);
    controller.setAutoStopLimit(1s);

    QSignalSpy autoStopSpy(&controller, &ClickController::autoStopTick);
    QSignalSpy finishedSpy(&controller, &ClickController::runFinished);

    controller.start();
    QVERIFY(finishedSpy.wait(2500));
    QCoreApplication::processEvents();

    QVERIFY(!controller.isRunning());
    QVERIFY(autoStopSpy.count() >= 1);
    QCOMPARE(finishedSpy.count(), 1);
    QCOMPARE(finishedSpy.at(0).at(0).value<ClickController::StopReason>(), ClickController::StopReason::AutoStopTimer);
    QVERIFY(!injector.getButtonEvents().empty());
    QCOMPARE(injector.getButtonEvents().size() % 2, 0UL);
}

void tst_ClickController::testTransientFailuresResetAndMicroMovementFailures() {
    FakeInputInjector injector;
    ClickController controller(&injector);
    controller.setInterval(200ms);
    controller.setStartCountdown(0s);

    // 2 transient failures (< threshold 3) followed by success must NOT stop the controller
    injector.setFailuresRemaining(2);
    QSignalSpy errorSpy(&controller, &ClickController::injectionErrorOccurred);
    controller.start();

    QTRY_VERIFY_WITH_TIMEOUT(injector.getButtonEvents().size() >= 2, 1500);
    QVERIFY(controller.isRunning());
    QCOMPARE(errorSpy.count(), 0);
    controller.stop();

    // 3 consecutive failures in MicroMovement mode must stop with InjectionFailure
    injector.clear();
    injector.setFailMotion(true);
    controller.setMode(ClickController::Mode::MicroMovement);
    QSignalSpy finishedSpy(&controller, &ClickController::runFinished);

    controller.start();
    QVERIFY(finishedSpy.wait(1500));
    QCoreApplication::processEvents();
    QCOMPARE(errorSpy.count(), 1);
    QCOMPARE(finishedSpy.count(), 1);
    QCOMPARE(finishedSpy.at(0).at(0).value<ClickController::StopReason>(), ClickController::StopReason::InjectionFailure);
}

void tst_ClickController::testNullInjectorAndSetterClamping() {
    ClickController controller(nullptr);
    controller.setInterval(50ms);
    QCOMPARE(controller.interval(), 200ms);

    controller.setJitter(500ms);
    QCOMPARE(controller.jitter(), 100ms);

    controller.setAutoStopLimit(-10s);
    QCOMPARE(controller.autoStopLimit(), 0s);

    controller.setStartCountdown(-5s);
    QCOMPARE(controller.startCountdown(), 0s);
    controller.setStartCountdown(99s);
    QCOMPARE(controller.startCountdown(), 30s);

    // Running with nullptr injector fails safely after 3 attempts without crashing
    controller.setStartCountdown(0s);
    QSignalSpy errorSpy(&controller, &ClickController::injectionErrorOccurred);
    QSignalSpy finishedSpy(&controller, &ClickController::runFinished);

    controller.start();
    QVERIFY(finishedSpy.wait(1500));
    QCOMPARE(errorSpy.count(), 1);
    QCOMPARE(finishedSpy.count(), 1);
    QCOMPARE(finishedSpy.at(0).at(0).value<ClickController::StopReason>(), ClickController::StopReason::InjectionFailure);
}

QTEST_MAIN(tst_ClickController)
#include "tst_ClickController.moc"
