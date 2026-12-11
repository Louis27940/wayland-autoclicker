#include <QtTest>
#include <QDBusConnection>
#include <QDBusObjectPath>
#include <QSignalSpy>
#include "FakePortalDesktop.hpp"
#include "PortalManager.hpp"

class tst_PortalManager : public QObject {
    Q_OBJECT

private slots:
    void testMissingServiceReportsError();
    void testTimeoutAndRecoveryWithoutDeadlock();
    void testNonInteractiveTimeoutsCloseResources();
    void testMalformedSessionHandleAndMissingDevices();
    void testCancelRefuseAndSessionClosed();
    void testRestoreTokenPassedInSelectDevicesAndRotated();
    void testRestoreTokenEdgeCasesAndNoInfiniteRetryLoop();
    void testRapidRetryStaleResponseAndNonPredictedPath();
    void testCloseSessionsCleansUpPendingAndActive();
    void testGlobalShortcutsLifecycleAndEdgeCases();
};

void tst_PortalManager::testMissingServiceReportsError() {
    PortalManager pm;
    pm.setPortalServiceForTesting(QStringLiteral("fr.perso.NonExistentPortalService.Test"));
    pm.setRequestTimeoutsForTesting(500, 500);

    QSignalSpy stateSpy(&pm, &PortalManager::stateChanged);
    pm.initRemoteDesktopSession();

    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Error, 2000);
    QVERIFY(!pm.hasActiveSession());
    QVERIFY(stateSpy.count() >= 2);
    QVERIFY(!pm.lastStatusMessage().isEmpty());
    QVERIFY(!pm.sendButton(272, true));
    QVERIFY(!pm.sendMotion(1.0, 0.0));
}

void tst_PortalManager::testTimeoutAndRecoveryWithoutDeadlock() {
    auto bus = QDBusConnection::sessionBus();
    QVERIFY(bus.isConnected());

    FakePortalDesktop fake;
    fake.startBehavior = FakePortalDesktop::StartBehavior::Hang;
    QVERIFY(fake.registerOnSessionBus());

    PortalManager pm;
    pm.setPortalServiceForTesting(bus.baseService());
    pm.setRequestTimeoutsForTesting(500, 80);

    // Reading all getters inside stateChanged must never deadlock
    int callbackReads = 0;
    connect(&pm, &PortalManager::stateChanged, this, [&](PortalManager::PortalState s, const QString& msg) {
        Q_UNUSED(s);
        Q_UNUSED(msg);
        (void)pm.state();
        (void)pm.stateString();
        (void)pm.lastStatusMessage();
        (void)pm.hasActiveSession();
        (void)pm.remoteDesktopSessionPath();
        (void)pm.lastRestoreToken();
        ++callbackReads;
    });

    pm.initRemoteDesktopSession();
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Error, 2000);
    QVERIFY(!pm.hasActiveSession());
    QCOMPARE(fake.createSessionCount, 1);
    QCOMPARE(fake.selectDevicesCount, 1);
    QCOMPARE(fake.startCount, 1);
    QVERIFY(pm.remoteDesktopSessionPath().isEmpty());
    QVERIFY(pm.lastStatusMessage().contains(QStringLiteral("authorization dialog")));
    // Verify portal Request.Close and Session.Close were actually sent on timeout
    QTRY_VERIFY_WITH_TIMEOUT(fake.requestCloseCount >= 1, 1000);
    QTRY_VERIFY_WITH_TIMEOUT(fake.sessionCloseCount >= 1, 1000);

    // Simulate portal recovery and user retry
    fake.startBehavior = FakePortalDesktop::StartBehavior::ApprovePointer;
    pm.retryRemoteDesktopSession();
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Active, 2000);
    QVERIFY(pm.hasActiveSession());
    QVERIFY(pm.sendButton(272, true));
    QTRY_COMPARE_WITH_TIMEOUT(fake.buttonCalls, 1, 1000);
    QCOMPARE(fake.lastButton, 272);
    QCOMPARE(fake.lastButtonState, 1u);

    QVERIFY(pm.sendButton(272, false));
    QTRY_COMPARE_WITH_TIMEOUT(fake.buttonCalls, 2, 1000);
    QCOMPARE(fake.lastButton, 272);
    QCOMPARE(fake.lastButtonState, 0u);

    QVERIFY(pm.sendMotion(1.5, -2.25));
    QTRY_COMPARE_WITH_TIMEOUT(fake.motionCalls, 1, 1000);
    QCOMPARE(fake.lastDx, 1.5);
    QCOMPARE(fake.lastDy, -2.25);
    QVERIFY(callbackReads > 0);
}

void tst_PortalManager::testNonInteractiveTimeoutsCloseResources() {
    auto bus = QDBusConnection::sessionBus();
    QVERIFY(bus.isConnected());

    FakePortalDesktop fake;
    QVERIFY(fake.registerOnSessionBus());

    PortalManager pm;
    pm.setPortalServiceForTesting(bus.baseService());
    pm.setRequestTimeoutsForTesting(70, 500);

    // 1. CreateSession hangs -> non-interactive timeout + Request.Close()
    fake.createSessionBehavior = FakePortalDesktop::CreateSessionBehavior::Hang;
    pm.initRemoteDesktopSession();
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Error, 2000);
    QVERIFY(pm.lastStatusMessage().contains(QStringLiteral("communicating with the Wayland portal")));
    QTRY_COMPARE_WITH_TIMEOUT(fake.requestCloseCount, 1, 1000);

    // 2. SelectDevices hangs -> non-interactive timeout + Request.Close() + Session.Close()
    fake.createSessionBehavior = FakePortalDesktop::CreateSessionBehavior::Succeed;
    fake.selectDevicesBehavior = FakePortalDesktop::SelectDevicesBehavior::Hang;
    pm.retryRemoteDesktopSession();
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Error, 2000);
    QTRY_COMPARE_WITH_TIMEOUT(fake.requestCloseCount, 2, 1000);
    QTRY_COMPARE_WITH_TIMEOUT(fake.sessionCloseCount, 1, 1000);
    QVERIFY(pm.remoteDesktopSessionPath().isEmpty());
}

void tst_PortalManager::testMalformedSessionHandleAndMissingDevices() {
    auto bus = QDBusConnection::sessionBus();
    QVERIFY(bus.isConnected());

    FakePortalDesktop fake;
    QVERIFY(fake.registerOnSessionBus());

    PortalManager pm;
    pm.setPortalServiceForTesting(bus.baseService());
    pm.setRequestTimeoutsForTesting(500, 500);

    // 1. Missing session_handle in CreateSession response
    fake.createSessionBehavior = FakePortalDesktop::CreateSessionBehavior::MissingSessionHandle;
    pm.initRemoteDesktopSession();
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Error, 2000);
    QCOMPARE(fake.selectDevicesCount, 0);

    // 2. Empty session_handle string in CreateSession response
    fake.createSessionBehavior = FakePortalDesktop::CreateSessionBehavior::EmptySessionHandle;
    pm.initRemoteDesktopSession();
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Error, 2000);
    QCOMPARE(fake.selectDevicesCount, 0);

    // 3. Invalid D-Bus path (no leading '/')
    fake.createSessionBehavior = FakePortalDesktop::CreateSessionBehavior::InvalidSessionHandle;
    pm.initRemoteDesktopSession();
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Error, 2000);
    QCOMPARE(fake.selectDevicesCount, 0);

    // 4. Start succeeds with responseCode=0 but omits "devices" key
    fake.createSessionBehavior = FakePortalDesktop::CreateSessionBehavior::Succeed;
    fake.startBehavior = FakePortalDesktop::StartBehavior::RefuseMissingDevices;
    pm.initRemoteDesktopSession();
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Refused, 2000);
    QVERIFY(!pm.hasActiveSession());
    QTRY_COMPARE_WITH_TIMEOUT(fake.sessionCloseCount, 1, 1000);
}

void tst_PortalManager::testCancelRefuseAndSessionClosed() {
    auto bus = QDBusConnection::sessionBus();
    QVERIFY(bus.isConnected());

    FakePortalDesktop fake;
    QVERIFY(fake.registerOnSessionBus());

    PortalManager pm;
    pm.setPortalServiceForTesting(bus.baseService());
    pm.setRequestTimeoutsForTesting(500, 500);

    connect(&pm, &PortalManager::stateChanged, this, [&](PortalManager::PortalState, const QString&) {
        (void)pm.state();
        (void)pm.stateString();
        (void)pm.lastStatusMessage();
        (void)pm.hasActiveSession();
    });

    // 1. User cancels -> session closed on portal, injection refused
    fake.startBehavior = FakePortalDesktop::StartBehavior::Cancel;
    pm.initRemoteDesktopSession();
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Cancelled, 2000);
    QVERIFY(!pm.hasActiveSession());
    QVERIFY(!pm.sendButton(272, true));
    QTRY_COMPARE_WITH_TIMEOUT(fake.sessionCloseCount, 1, 1000);

    // 2. Portal grants keyboard only (no pointer bit 2)
    fake.startBehavior = FakePortalDesktop::StartBehavior::RefuseNoPointer;
    pm.retryRemoteDesktopSession();
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Refused, 2000);
    QVERIFY(!pm.hasActiveSession());
    QTRY_COMPARE_WITH_TIMEOUT(fake.sessionCloseCount, 2, 1000);

    // 3. Portal succeeds, then compositor closes session
    fake.startBehavior = FakePortalDesktop::StartBehavior::ApprovePointer;
    pm.retryRemoteDesktopSession();
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Active, 2000);
    QVERIFY(pm.hasActiveSession());

    QSignalSpy closedSpy(&pm, &PortalManager::sessionClosed);
    fake.emitSessionClosed();
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Closed, 2000);
    QCOMPARE(closedSpy.count(), 1);
    QVERIFY(!pm.hasActiveSession());
    QVERIFY(!pm.sendButton(272, true));
    QVERIFY(!pm.sendMotion(1.0, 0.0));
}

void tst_PortalManager::testRestoreTokenPassedInSelectDevicesAndRotated() {
    auto bus = QDBusConnection::sessionBus();
    QVERIFY(bus.isConnected());

    FakePortalDesktop fake;
    QVERIFY(fake.registerOnSessionBus());

    PortalManager pm;
    pm.setPortalServiceForTesting(bus.baseService());
    pm.setRequestTimeoutsForTesting(500, 500);

    QSignalSpy tokenSpy(&pm, &PortalManager::restoreTokenUpdated);

    // 1. Saved token must be sent in SelectDevices (with persist_mode=2, types=2), NOT Start, and rotated
    fake.startBehavior = FakePortalDesktop::StartBehavior::ApprovePointer;
    fake.nextRestoreToken = QStringLiteral("tok_rotated_2");
    pm.initRemoteDesktopSession(QStringLiteral("tok_saved_1"));
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Active, 2000);

    QCOMPARE(fake.lastSelectDevicesOptions.value(QStringLiteral("types")).toUInt(), 2u);
    QCOMPARE(fake.lastSelectDevicesOptions.value(QStringLiteral("persist_mode")).toUInt(), 2u);
    QCOMPARE(fake.lastSelectDevicesOptions.value(QStringLiteral("restore_token")).toString(), QStringLiteral("tok_saved_1"));
    QVERIFY(!fake.lastStartOptions.contains(QStringLiteral("restore_token")));
    QCOMPARE(pm.lastRestoreToken(), QStringLiteral("tok_rotated_2"));
    QCOMPARE(tokenSpy.count(), 1);
    QCOMPARE(tokenSpy.at(0).at(0).toString(), QStringLiteral("tok_rotated_2"));

    // 2. If Start succeeds without reissuing a restore_token, single-use token must be cleared
    tokenSpy.clear();
    fake.nextRestoreToken.clear();
    pm.retryRemoteDesktopSession();
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Active, 2000);
    QCOMPARE(fake.lastSelectDevicesOptions.value(QStringLiteral("restore_token")).toString(), QStringLiteral("tok_rotated_2"));
    QVERIFY(pm.lastRestoreToken().isEmpty());
    QCOMPARE(tokenSpy.count(), 1);
    QCOMPARE(tokenSpy.at(0).at(0).toString(), QStringLiteral(""));

    // 3. If Start succeeds with no token when none was stored, do not emit spurious token updates
    tokenSpy.clear();
    pm.retryRemoteDesktopSession();
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Active, 2000);
    QVERIFY(!fake.lastSelectDevicesOptions.contains(QStringLiteral("restore_token")));
    QCOMPARE(tokenSpy.count(), 0);

    // 4. If Start fails with responseCode=2 while a token was provided, clear token and retry without it
    tokenSpy.clear();
    fake.startBehavior = FakePortalDesktop::StartBehavior::FailOnceThenApprove;
    fake.nextRestoreToken = QStringLiteral("tok_fresh_3");
    pm.initRemoteDesktopSession(QStringLiteral("tok_stale"));
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Active, 2000);
    QCOMPARE(fake.selectDevicesCount, 5);
    QVERIFY(!fake.lastSelectDevicesOptions.contains(QStringLiteral("restore_token")));
    QCOMPARE(pm.lastRestoreToken(), QStringLiteral("tok_fresh_3"));
    QCOMPARE(tokenSpy.count(), 2);
    QCOMPARE(tokenSpy.at(0).at(0).toString(), QStringLiteral(""));
    QCOMPARE(tokenSpy.at(1).at(0).toString(), QStringLiteral("tok_fresh_3"));
}

void tst_PortalManager::testRestoreTokenEdgeCasesAndNoInfiniteRetryLoop() {
    auto bus = QDBusConnection::sessionBus();
    QVERIFY(bus.isConnected());

    FakePortalDesktop fake;
    QVERIFY(fake.registerOnSessionBus());

    PortalManager pm;
    pm.setPortalServiceForTesting(bus.baseService());
    pm.setRequestTimeoutsForTesting(500, 500);

    QSignalSpy tokenSpy(&pm, &PortalManager::restoreTokenUpdated);

    // 1. SelectDevices fails with responseCode=2 when a stale token is sent -> clears token and retries once
    fake.selectDevicesBehavior = FakePortalDesktop::SelectDevicesBehavior::FailOnceThenSucceed;
    fake.startBehavior = FakePortalDesktop::StartBehavior::ApprovePointer;
    fake.nextRestoreToken = QStringLiteral("tok_recovered");
    pm.initRemoteDesktopSession(QStringLiteral("tok_bad_select"));
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Active, 2000);
    QCOMPARE(fake.selectDevicesCount, 2);
    QVERIFY(!fake.lastSelectDevicesOptions.contains(QStringLiteral("restore_token")));
    QCOMPARE(pm.lastRestoreToken(), QStringLiteral("tok_recovered"));
    QCOMPARE(tokenSpy.count(), 2);
    QCOMPARE(tokenSpy.at(0).at(0).toString(), QStringLiteral(""));
    QCOMPARE(tokenSpy.at(1).at(0).toString(), QStringLiteral("tok_recovered"));

    // 2. Start returns explicit empty restore_token="" -> clears stored token
    tokenSpy.clear();
    fake.emitEmptyRestoreToken = true;
    pm.retryRemoteDesktopSession();
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Active, 2000);
    QVERIFY(pm.lastRestoreToken().isEmpty());
    QCOMPARE(tokenSpy.count(), 1);
    QCOMPARE(tokenSpy.at(0).at(0).toString(), QStringLiteral(""));
    fake.emitEmptyRestoreToken = false;

    // 3. Start ALWAYS fails with responseCode=2 even on retry -> must stop after 1 retry (no infinite loop)
    tokenSpy.clear();
    const int startsBefore = fake.startCount;
    fake.startBehavior = FakePortalDesktop::StartBehavior::FailAlways;
    pm.initRemoteDesktopSession(QStringLiteral("tok_will_fail_twice"));
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Refused, 2000);
    QCOMPARE(fake.startCount - startsBefore, 2); // 1st attempt with token + 1 retry without token
    QVERIFY(pm.lastRestoreToken().isEmpty());
    QCOMPARE(tokenSpy.count(), 1);
    QCOMPARE(tokenSpy.at(0).at(0).toString(), QStringLiteral(""));

    // 4. User cancels (responseCode=1) when a token was present -> does not silently retry
    const int startsBeforeCancel = fake.startCount;
    fake.startBehavior = FakePortalDesktop::StartBehavior::Cancel;
    pm.initRemoteDesktopSession(QStringLiteral("tok_user_cancelled"));
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Cancelled, 2000);
    QCOMPARE(fake.startCount - startsBeforeCancel, 1);
}

void tst_PortalManager::testRapidRetryStaleResponseAndNonPredictedPath() {
    auto bus = QDBusConnection::sessionBus();
    QVERIFY(bus.isConnected());

    FakePortalDesktop fake;
    QVERIFY(fake.registerOnSessionBus());

    PortalManager pm;
    pm.setPortalServiceForTesting(bus.baseService());
    pm.setRequestTimeoutsForTesting(500, 1000);

    // 1. Start hangs, user clicks "Relancer" before timeout, then a stale cancel arrives on old request path
    fake.startBehavior = FakePortalDesktop::StartBehavior::Hang;
    pm.initRemoteDesktopSession();
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Starting, 2000);
    QTRY_COMPARE_WITH_TIMEOUT(fake.startCount, 1, 1000);
    const QString staleRequestPath = fake.lastRdRequestPath;

    fake.startBehavior = FakePortalDesktop::StartBehavior::ApprovePointer;
    pm.retryRemoteDesktopSession();

    // Emit stale Cancel on the superseded request path
    FakePortalDesktop::emitRequestResponse(staleRequestPath, 1u, {});

    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Active, 2000);
    QVERIFY(pm.hasActiveSession());
    // Stale request from attempt 1 must have been closed on retry
    QTRY_VERIFY_WITH_TIMEOUT(fake.closedRequestPaths.contains(staleRequestPath), 1000);

    // 2. Portal returns a non-predicted Request object path on CreateSession & Start
    fake.createSessionBehavior = FakePortalDesktop::CreateSessionBehavior::NonPredictedRequestPath;
    fake.startBehavior = FakePortalDesktop::StartBehavior::NonPredictedRequestPath;
    fake.nextRestoreToken = QStringLiteral("tok_non_predicted");
    pm.initRemoteDesktopSession();
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Active, 2000);
    QVERIFY(pm.hasActiveSession());
    QCOMPARE(pm.lastRestoreToken(), QStringLiteral("tok_non_predicted"));
}

void tst_PortalManager::testCloseSessionsCleansUpPendingAndActive() {
    auto bus = QDBusConnection::sessionBus();
    QVERIFY(bus.isConnected());

    FakePortalDesktop fake;
    QVERIFY(fake.registerOnSessionBus());

    PortalManager pm;
    pm.setPortalServiceForTesting(bus.baseService());
    pm.setRequestTimeoutsForTesting(500, 1000);

    // 1. Close while Start request is pending -> closes both request and session, ignores late response
    fake.startBehavior = FakePortalDesktop::StartBehavior::Hang;
    pm.initRemoteDesktopSession();
    QTRY_COMPARE_WITH_TIMEOUT(fake.startCount, 1, 1000);
    const QString pendingReq = fake.lastRdRequestPath;
    const QString pendingSess = fake.lastSessionPath;

    pm.closeSessions();
    QCOMPARE(pm.state(), PortalManager::PortalState::Closed);
    QVERIFY(!pm.hasActiveSession());
    QTRY_VERIFY_WITH_TIMEOUT(fake.closedRequestPaths.contains(pendingReq), 1000);
    QTRY_VERIFY_WITH_TIMEOUT(fake.closedSessionPaths.contains(pendingSess), 1000);

    // Late approval on the closed request must be ignored
    FakePortalDesktop::emitRequestResponse(pendingReq, 0u, {{QStringLiteral("devices"), 2u}});
    QTest::qWait(40);
    QCOMPARE(pm.state(), PortalManager::PortalState::Closed);
    QVERIFY(!pm.hasActiveSession());

    // 2. Close while Active -> closes active session and blocks further injection
    fake.startBehavior = FakePortalDesktop::StartBehavior::ApprovePointer;
    pm.initRemoteDesktopSession();
    QTRY_COMPARE_WITH_TIMEOUT(pm.state(), PortalManager::PortalState::Active, 2000);
    const QString activeSess = fake.lastSessionPath;

    pm.closeSessions();
    QCOMPARE(pm.state(), PortalManager::PortalState::Closed);
    QVERIFY(!pm.hasActiveSession());
    QVERIFY(!pm.sendButton(272, true));
    QVERIFY(!pm.sendMotion(1.0, 0.0));
    QTRY_VERIFY_WITH_TIMEOUT(fake.closedSessionPaths.contains(activeSess), 1000);
}

void tst_PortalManager::testGlobalShortcutsLifecycleAndEdgeCases() {
    auto bus = QDBusConnection::sessionBus();
    QVERIFY(bus.isConnected());

    FakePortalDesktop fake;
    QVERIFY(fake.registerOnSessionBus());

    PortalManager pm;
    pm.setPortalServiceForTesting(bus.baseService());
    pm.setRequestTimeoutsForTesting(80, 120);

    QSignalSpy scStateSpy(&pm, &PortalManager::shortcutsStateChanged);
    QSignalSpy effectiveSpy(&pm, &PortalManager::effectiveShortcutsUpdated);
    QSignalSpy toggleSpy(&pm, &PortalManager::toggleShortcutTriggered);
    QSignalSpy stopSpy(&pm, &PortalManager::stopShortcutTriggered);

    // 1. Happy path: preferred triggers formatted for XDG, effective triggers reported, Activated routed
    fake.shortcutsBehavior = FakePortalDesktop::ShortcutsBehavior::ApproveCustomTriggers;
    fake.customToggleTrigger = QStringLiteral("Ctrl+Alt+T");
    fake.customStopTrigger = QStringLiteral("Ctrl+Alt+S");
    pm.initGlobalShortcuts(QStringLiteral("Ctrl+F6"), QStringLiteral("Meta+F7"));

    QTRY_COMPARE_WITH_TIMEOUT(pm.areShortcutsActive(), true, 2000);
    QCOMPARE(fake.lastBoundShortcuts.size(), 2);
    QCOMPARE(fake.lastBoundShortcuts[0].id, QStringLiteral("toggle"));
    QCOMPARE(fake.lastBoundShortcuts[0].options.value(QStringLiteral("preferred_trigger")).toString(), QStringLiteral("CTRL+F6"));
    QCOMPARE(fake.lastBoundShortcuts[1].id, QStringLiteral("stop"));
    QCOMPARE(fake.lastBoundShortcuts[1].options.value(QStringLiteral("preferred_trigger")).toString(), QStringLiteral("LOGO+F7"));

    QCOMPARE(pm.toggleShortcutDescription(), QStringLiteral("Ctrl+Alt+T"));
    QCOMPARE(pm.stopShortcutDescription(), QStringLiteral("Ctrl+Alt+S"));
    QCOMPARE(effectiveSpy.count(), 1);

    // Trigger toggle, stop, unknown action, and foreign session handle
    fake.emitShortcutActivated(QStringLiteral("toggle"));
    fake.emitShortcutActivated(QStringLiteral("stop"));
    fake.emitShortcutActivated(QStringLiteral("unknown_action"));
    fake.emitShortcutActivated(QStringLiteral("toggle"), QStringLiteral("/org/freedesktop/portal/desktop/session/other/foreign"));
    QTRY_COMPARE_WITH_TIMEOUT(toggleSpy.count(), 1, 1000);
    QTRY_COMPARE_WITH_TIMEOUT(stopSpy.count(), 1, 1000);
    QTest::qWait(30);
    QCOMPARE(toggleSpy.count(), 1);
    QCOMPARE(stopSpy.count(), 1);

    // 2. Re-initializing shortcuts closes old session and does NOT duplicate Activated signal delivery
    const QString oldScSession = fake.lastShortcutsSessionPath;
    pm.initGlobalShortcuts(QStringLiteral("F8"), QStringLiteral("F9"));
    QTRY_VERIFY_WITH_TIMEOUT(fake.closedSessionPaths.contains(oldScSession), 1000);
    QTRY_COMPARE_WITH_TIMEOUT(fake.scBindShortcutsCount, 2, 2000);

    toggleSpy.clear();
    fake.emitShortcutActivated(QStringLiteral("toggle"));
    QTRY_COMPARE_WITH_TIMEOUT(toggleSpy.count(), 1, 1000);
    QTest::qWait(30);
    QCOMPARE(toggleSpy.count(), 1);

    // 3. Partial shortcuts (one 'none', one active) -> still active
    fake.shortcutsBehavior = FakePortalDesktop::ShortcutsBehavior::ApprovePartialNone;
    pm.initGlobalShortcuts(QStringLiteral("F6"), QStringLiteral("F7"));
    QTRY_COMPARE_WITH_TIMEOUT(fake.scBindShortcutsCount, 3, 2000);
    QTRY_COMPARE_WITH_TIMEOUT(pm.stopShortcutDescription(), QStringLiteral("none"), 2000);
    QVERIFY(pm.areShortcutsActive());

    // 4. Both shortcuts 'none' -> inactive
    fake.shortcutsBehavior = FakePortalDesktop::ShortcutsBehavior::ApproveAllNone;
    pm.initGlobalShortcuts(QStringLiteral("F6"), QStringLiteral("F7"));
    QTRY_COMPARE_WITH_TIMEOUT(fake.scBindShortcutsCount, 4, 2000);
    QTRY_COMPARE_WITH_TIMEOUT(pm.areShortcutsActive(), false, 2000);

    // 5. Compositor closes active shortcuts session -> inactive and subsequent Activated ignored
    fake.shortcutsBehavior = FakePortalDesktop::ShortcutsBehavior::ApproveConfigured;
    pm.initGlobalShortcuts(QStringLiteral("F6"), QStringLiteral("F7"));
    QTRY_COMPARE_WITH_TIMEOUT(pm.areShortcutsActive(), true, 2000);
    const QString closedScPath = fake.lastShortcutsSessionPath;

    fake.emitShortcutsSessionClosed();
    QTRY_COMPARE_WITH_TIMEOUT(pm.areShortcutsActive(), false, 2000);
    QVERIFY(pm.shortcutsSessionPath().isEmpty());

    toggleSpy.clear();
    fake.emitShortcutActivated(QStringLiteral("toggle"), closedScPath);
    QTest::qWait(40);
    QCOMPARE(toggleSpy.count(), 0);

    // 6. Empty session_handle on CreateSession -> rejected cleanly
    scStateSpy.clear();
    fake.shortcutsBehavior = FakePortalDesktop::ShortcutsBehavior::EmptySessionHandle;
    pm.initGlobalShortcuts(QStringLiteral("F6"), QStringLiteral("F7"));
    QTRY_VERIFY_WITH_TIMEOUT(scStateSpy.count() >= 1, 2000);
    QCOMPARE(scStateSpy.last().at(0).toBool(), false);
    QVERIFY(!pm.areShortcutsActive());

    // 7. RefuseBind (responseCode != 0) -> closes session and reports inactive
    scStateSpy.clear();
    fake.shortcutsBehavior = FakePortalDesktop::ShortcutsBehavior::RefuseBind;
    pm.initGlobalShortcuts(QStringLiteral("F6"), QStringLiteral("F7"));
    QTRY_VERIFY_WITH_TIMEOUT(scStateSpy.count() >= 1, 2000);
    QCOMPARE(scStateSpy.last().at(0).toBool(), false);
    QVERIFY(!pm.areShortcutsActive());

    // 8. Timeout on BindShortcuts -> closes pending request & session and reports timeout
    scStateSpy.clear();
    fake.shortcutsBehavior = FakePortalDesktop::ShortcutsBehavior::HangBind;
    pm.initGlobalShortcuts(QStringLiteral("F6"), QStringLiteral("F7"));
    QTRY_VERIFY_WITH_TIMEOUT(scStateSpy.count() >= 1, 2000);
    QCOMPARE(scStateSpy.last().at(0).toBool(), false);
    QVERIFY(scStateSpy.last().at(1).toString().contains(QStringLiteral("Timed out")));
}

QTEST_MAIN(tst_PortalManager)
#include "tst_PortalManager.moc"
