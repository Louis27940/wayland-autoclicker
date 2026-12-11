#include <QtTest>
#include <QApplication>
#include <QDBusConnection>
#include <QFile>
#include <QFileInfo>
#include <QKeyEvent>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTimer>
#include <linux/input-event-codes.h>
#include "ClickController.hpp"
#include "FakeInputInjector.hpp"
#include "FakePortalDesktop.hpp"
#include "MainWindow.hpp"
#include "PortalManager.hpp"
#include "Settings.hpp"
#include "TrayController.hpp"

namespace {
QPushButton* findButtonByPrefix(QWidget* root, const QString& prefix) {
    for (auto* btn : root->findChildren<QPushButton*>()) {
        if (btn->text().startsWith(prefix)) {
            return btn;
        }
    }
    return nullptr;
}

QPushButton* findAuthorizeButton(QWidget* root) {
    for (auto* btn : root->findChildren<QPushButton*>()) {
        const QString t = btn->text();
        if (t == QStringLiteral("Authorize Wayland") ||
            t == QStringLiteral("Retry") ||
            t == QStringLiteral("Session OK")) {
            return btn;
        }
    }
    return nullptr;
}

QLabel* findLabelByPrefix(QWidget* root, const QString& prefix) {
    for (auto* lbl : root->findChildren<QLabel*>()) {
        if (lbl->text().startsWith(prefix)) {
            return lbl;
        }
    }
    return nullptr;
}

QSpinBox* findJitterSpinBox(QWidget* root) {
    for (auto* sb : root->findChildren<QSpinBox*>()) {
        if (sb->suffix() == QStringLiteral(" ms")) {
            return sb;
        }
    }
    return nullptr;
}
} // namespace

class tst_MainWindow : public QObject {
    Q_OBJECT

private:
    QTemporaryDir m_configDir;

private slots:
    void initTestCase();
    void init();

    void testSettingsPersistenceAndSecurePermissions();
    void testRestartPreservesWaylandAuthorizationToken();
    void testPortalStatusUiTransitionsAndAuthorizeButton();
    void testStartBlockedWithoutWaylandSessionDialog();
    void testSessionClosedMidRunStopsClickerAndUpdatesUi();
    void testGlobalShortcutsToggleAndStopUserFlow();
    void testShortcutValidationRevertAndEventFilter();
    void testIntervalAndJitterClampingInUi();
};

void tst_MainWindow::initTestCase() {
    QVERIFY(m_configDir.isValid());
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, m_configDir.path());
    qputenv("XDG_CONFIG_HOME", m_configDir.path().toUtf8());
}

void tst_MainWindow::init() {
    QSettings clearSettings(QStringLiteral("Perso"), QStringLiteral("WaylandAutoclicker"));
    clearSettings.clear();
    clearSettings.sync();
}

void tst_MainWindow::testSettingsPersistenceAndSecurePermissions() {
    {
        Settings s;
        // Defaults
        QCOMPARE(s.interval(), std::chrono::milliseconds(1000));
        QCOMPARE(s.jitter(), std::chrono::milliseconds(80));
        QCOMPARE(s.mouseButton(), static_cast<uint32_t>(BTN_LEFT));
        QCOMPARE(s.mode(), ClickController::Mode::Click);
        QCOMPARE(s.autoStopLimit(), std::chrono::seconds(0));
        QCOMPARE(s.startCountdown(), std::chrono::seconds(3));
        QCOMPARE(s.minimizeToTrayOnStart(), false);
        QCOMPARE(s.toggleShortcut(), QStringLiteral("F6"));
        QCOMPARE(s.stopShortcut(), QStringLiteral("F7"));
        QVERIFY(s.restoreToken().isEmpty());

        // Write custom values
        s.setInterval(std::chrono::milliseconds(450));
        s.setJitter(std::chrono::milliseconds(50));
        s.setMouseButton(BTN_RIGHT);
        s.setMode(ClickController::Mode::MicroMovement);
        s.setAutoStopLimit(std::chrono::seconds(120));
        s.setStartCountdown(std::chrono::seconds(5));
        s.setMinimizeToTrayOnStart(true);
        s.setToggleShortcut(QStringLiteral("Ctrl+F8"));
        s.setStopShortcut(QStringLiteral("Alt+F9"));
        s.setRestoreToken(QStringLiteral("secret_wayland_token_123"));
        s.sync();
    }

    // Re-open in a fresh Settings instance (simulating restart)
    {
        Settings reloaded;
        QCOMPARE(reloaded.interval(), std::chrono::milliseconds(450));
        QCOMPARE(reloaded.jitter(), std::chrono::milliseconds(50));
        QCOMPARE(reloaded.mouseButton(), static_cast<uint32_t>(BTN_RIGHT));
        QCOMPARE(reloaded.mode(), ClickController::Mode::MicroMovement);
        QCOMPARE(reloaded.autoStopLimit(), std::chrono::seconds(120));
        QCOMPARE(reloaded.startCountdown(), std::chrono::seconds(5));
        QCOMPARE(reloaded.minimizeToTrayOnStart(), true);
        QCOMPARE(reloaded.toggleShortcut(), QStringLiteral("Ctrl+F8"));
        QCOMPARE(reloaded.stopShortcut(), QStringLiteral("Alt+F9"));
        QCOMPARE(reloaded.restoreToken(), QStringLiteral("secret_wayland_token_123"));

        // Verify strict 0600 permissions on config file
        QSettings raw(QStringLiteral("Perso"), QStringLiteral("WaylandAutoclicker"));
        const QString filePath = raw.fileName();
        QVERIFY2(QFile::exists(filePath), qPrintable(filePath));
        const QFileDevice::Permissions perms = QFileInfo(filePath).permissions();
        QVERIFY(perms.testFlag(QFileDevice::ReadOwner));
        QVERIFY(perms.testFlag(QFileDevice::WriteOwner));
        QVERIFY(!perms.testFlag(QFileDevice::ReadGroup));
        QVERIFY(!perms.testFlag(QFileDevice::WriteGroup));
        QVERIFY(!perms.testFlag(QFileDevice::ReadOther));
        QVERIFY(!perms.testFlag(QFileDevice::WriteOther));

        // Clearing token persists empty string
        reloaded.setRestoreToken(QString{});
    }

    Settings afterClear;
    QVERIFY(afterClear.restoreToken().isEmpty());
}

void tst_MainWindow::testRestartPreservesWaylandAuthorizationToken() {
    auto bus = QDBusConnection::sessionBus();
    QVERIFY(bus.isConnected());

    FakePortalDesktop fake;
    QVERIFY(fake.registerOnSessionBus());

    // Launch 1: First start with no saved token -> portal grants access + issues tok_v1
    fake.startBehavior = FakePortalDesktop::StartBehavior::ApprovePointer;
    fake.nextRestoreToken = QStringLiteral("tok_v1");
    {
        Settings settings;
        PortalManager portal;
        portal.setPortalServiceForTesting(bus.baseService());
        portal.setRequestTimeoutsForTesting(500, 500);
        FakeInputInjector injector;
        ClickController clicker(&injector);
        TrayController tray;
        MainWindow win(&portal, &clicker, &settings, &tray);

        QTRY_COMPARE_WITH_TIMEOUT(portal.state(), PortalManager::PortalState::Active, 2000);
        QVERIFY(!fake.lastSelectDevicesOptions.contains(QStringLiteral("restore_token")));
        QCOMPARE(fake.lastSelectDevicesOptions.value(QStringLiteral("persist_mode")).toUInt(), 2u);
        QCOMPARE(settings.restoreToken(), QStringLiteral("tok_v1"));

        auto* portalLabel = findLabelByPrefix(&win, QStringLiteral("Wayland:"));
        auto* authBtn = findAuthorizeButton(&win);
        QVERIFY(portalLabel);
        QVERIFY(authBtn);
        QCOMPARE(portalLabel->text(), QStringLiteral("Wayland: Session active"));
        QCOMPARE(authBtn->text(), QStringLiteral("Session OK"));
        QVERIFY(!authBtn->isEnabled());
    }

    // Launch 2: Simulated restart -> loads tok_v1, sends in SelectDevices (not Start), rotates to tok_v2
    fake.nextRestoreToken = QStringLiteral("tok_v2");
    {
        Settings settings;
        QCOMPARE(settings.restoreToken(), QStringLiteral("tok_v1"));

        PortalManager portal;
        portal.setPortalServiceForTesting(bus.baseService());
        portal.setRequestTimeoutsForTesting(500, 500);
        FakeInputInjector injector;
        ClickController clicker(&injector);
        TrayController tray;
        MainWindow win(&portal, &clicker, &settings, &tray);

        QTRY_COMPARE_WITH_TIMEOUT(portal.state(), PortalManager::PortalState::Active, 2000);
        QCOMPARE(fake.lastSelectDevicesOptions.value(QStringLiteral("restore_token")).toString(), QStringLiteral("tok_v1"));
        QCOMPARE(fake.lastSelectDevicesOptions.value(QStringLiteral("persist_mode")).toUInt(), 2u);
        QVERIFY(!fake.lastStartOptions.contains(QStringLiteral("restore_token")));
        QCOMPARE(settings.restoreToken(), QStringLiteral("tok_v2"));
    }

    // Launch 3: Simulated restart where compositor revoked tok_v2 -> clears token, retries without token, saves tok_v3
    fake.startBehavior = FakePortalDesktop::StartBehavior::FailOnceThenApprove;
    fake.nextRestoreToken = QStringLiteral("tok_v3");
    {
        Settings settings;
        QCOMPARE(settings.restoreToken(), QStringLiteral("tok_v2"));

        PortalManager portal;
        portal.setPortalServiceForTesting(bus.baseService());
        portal.setRequestTimeoutsForTesting(500, 500);
        FakeInputInjector injector;
        ClickController clicker(&injector);
        TrayController tray;
        MainWindow win(&portal, &clicker, &settings, &tray);

        QTRY_COMPARE_WITH_TIMEOUT(portal.state(), PortalManager::PortalState::Active, 2000);
        QVERIFY(!fake.lastSelectDevicesOptions.contains(QStringLiteral("restore_token")));
        QCOMPARE(settings.restoreToken(), QStringLiteral("tok_v3"));
    }
}

void tst_MainWindow::testPortalStatusUiTransitionsAndAuthorizeButton() {
    auto bus = QDBusConnection::sessionBus();
    QVERIFY(bus.isConnected());

    FakePortalDesktop fake;
    fake.startBehavior = FakePortalDesktop::StartBehavior::Hang;
    QVERIFY(fake.registerOnSessionBus());

    Settings settings;
    PortalManager portal;
    portal.setPortalServiceForTesting(bus.baseService());
    portal.setRequestTimeoutsForTesting(500, 120);
    FakeInputInjector injector;
    ClickController clicker(&injector);
    TrayController tray;
    MainWindow win(&portal, &clicker, &settings, &tray);

    auto* portalLabel = findLabelByPrefix(&win, QStringLiteral("Wayland:"));
    auto* authBtn = findAuthorizeButton(&win);
    QVERIFY(portalLabel);
    QVERIFY(authBtn);

    // Waiting in Starting state -> button says "Retry" and is enabled
    QTRY_COMPARE_WITH_TIMEOUT(portal.state(), PortalManager::PortalState::Starting, 2000);
    QCOMPARE(authBtn->text(), QStringLiteral("Retry"));
    QVERIFY(authBtn->isEnabled());

    // After timeout -> Error state -> button says "Authorize Wayland" and is enabled, tooltip has details
    QTRY_COMPARE_WITH_TIMEOUT(portal.state(), PortalManager::PortalState::Error, 2000);
    QCOMPARE(portalLabel->text(), QStringLiteral("Wayland: Portal error"));
    QCOMPARE(authBtn->text(), QStringLiteral("Authorize Wayland"));
    QVERIFY(authBtn->isEnabled());
    QVERIFY(portalLabel->toolTip().contains(QStringLiteral("Timed out")));

    // User clicks "Authorize Wayland" -> retries and reaches Active
    fake.startBehavior = FakePortalDesktop::StartBehavior::ApprovePointer;
    QTest::mouseClick(authBtn, Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(portal.state(), PortalManager::PortalState::Active, 2000);
    QCOMPARE(portalLabel->text(), QStringLiteral("Wayland: Session active"));
    QCOMPARE(authBtn->text(), QStringLiteral("Session OK"));
    QVERIFY(!authBtn->isEnabled());
}

void tst_MainWindow::testStartBlockedWithoutWaylandSessionDialog() {
    auto bus = QDBusConnection::sessionBus();
    QVERIFY(bus.isConnected());

    FakePortalDesktop fake;
    fake.startBehavior = FakePortalDesktop::StartBehavior::Cancel;
    QVERIFY(fake.registerOnSessionBus());

    Settings settings;
    settings.setStartCountdown(std::chrono::seconds(0));
    PortalManager portal;
    portal.setPortalServiceForTesting(bus.baseService());
    portal.setRequestTimeoutsForTesting(500, 500);
    FakeInputInjector injector;
    ClickController clicker(&injector);
    TrayController tray;
    MainWindow win(&portal, &clicker, &settings, &tray);

    QTRY_COMPARE_WITH_TIMEOUT(portal.state(), PortalManager::PortalState::Cancelled, 2000);

    auto* startBtn = findButtonByPrefix(&win, QStringLiteral("Start"));
    QVERIFY(startBtn);

    // 1. Click Start while Cancelled, then dismiss dialog with "Close"
    bool sawDialog = false;
    QString dialogText;
    const int startsBeforeDismiss = fake.startCount;
    QTimer::singleShot(30, this, [&] {
        auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (box) {
            sawDialog = true;
            dialogText = box->text();
            for (auto* b : box->buttons()) {
                if (b->text() == QStringLiteral("Close")) {
                    b->click();
                    return;
                }
            }
            box->reject();
        }
    });
    QTest::mouseClick(startBtn, Qt::LeftButton);
    QVERIFY(sawDialog);
    QVERIFY(dialogText.contains(QStringLiteral("is not active")));
    QVERIFY(dialogText.contains(QStringLiteral("Authorization cancelled")));
    QVERIFY(!clicker.isRunning());
    QCOMPARE(fake.startCount, startsBeforeDismiss);

    // 2. Click Start while Cancelled, then click "Authorize Wayland" inside the dialog -> recovers session
    fake.startBehavior = FakePortalDesktop::StartBehavior::ApprovePointer;
    bool clickedAuthInDialog = false;
    QTimer::singleShot(30, this, [&] {
        auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (box) {
            for (auto* b : box->buttons()) {
                if (b->text() == QStringLiteral("Authorize Wayland")) {
                    clickedAuthInDialog = true;
                    b->click();
                    return;
                }
            }
            box->reject();
        }
    });
    QTest::mouseClick(startBtn, Qt::LeftButton);
    QVERIFY(clickedAuthInDialog);
    QVERIFY(!clicker.isRunning());
    QTRY_COMPARE_WITH_TIMEOUT(portal.state(), PortalManager::PortalState::Active, 2000);
}

void tst_MainWindow::testSessionClosedMidRunStopsClickerAndUpdatesUi() {
    auto bus = QDBusConnection::sessionBus();
    QVERIFY(bus.isConnected());

    FakePortalDesktop fake;
    fake.startBehavior = FakePortalDesktop::StartBehavior::ApprovePointer;
    QVERIFY(fake.registerOnSessionBus());

    Settings settings;
    settings.setStartCountdown(std::chrono::seconds(0));
    settings.setInterval(std::chrono::milliseconds(200));
    PortalManager portal;
    portal.setPortalServiceForTesting(bus.baseService());
    portal.setRequestTimeoutsForTesting(500, 500);
    FakeInputInjector injector;
    ClickController clicker(&injector);
    TrayController tray;
    MainWindow win(&portal, &clicker, &settings, &tray);

    QTRY_COMPARE_WITH_TIMEOUT(portal.state(), PortalManager::PortalState::Active, 2000);

    auto* startBtn = findButtonByPrefix(&win, QStringLiteral("Start"));
    auto* stopBtn = findButtonByPrefix(&win, QStringLiteral("Stop"));
    auto* runLabel = findLabelByPrefix(&win, QStringLiteral("Run:"));
    auto* portalLabel = findLabelByPrefix(&win, QStringLiteral("Wayland:"));
    auto* authBtn = findAuthorizeButton(&win);
    QVERIFY(startBtn && stopBtn && runLabel && portalLabel && authBtn);

    // Start clicking
    QTest::mouseClick(startBtn, Qt::LeftButton);
    QVERIFY(clicker.isRunning());
    QVERIFY(!startBtn->isEnabled());
    QVERIFY(stopBtn->isEnabled());

    // Compositor unexpectedly closes the Wayland session mid-run
    fake.emitSessionClosed();
    QTRY_COMPARE_WITH_TIMEOUT(clicker.isRunning(), false, 2000);
    QTRY_COMPARE_WITH_TIMEOUT(portal.state(), PortalManager::PortalState::Closed, 2000);

    QVERIFY(startBtn->isEnabled());
    QVERIFY(!stopBtn->isEnabled());
    QVERIFY(runLabel->text().contains(QStringLiteral("Session Wayland fermée")));
    QCOMPARE(portalLabel->text(), QStringLiteral("Wayland: Session closed"));
    QCOMPARE(authBtn->text(), QStringLiteral("Authorize Wayland"));
    QVERIFY(authBtn->isEnabled());
}

void tst_MainWindow::testGlobalShortcutsToggleAndStopUserFlow() {
    auto bus = QDBusConnection::sessionBus();
    QVERIFY(bus.isConnected());

    FakePortalDesktop fake;
    fake.startBehavior = FakePortalDesktop::StartBehavior::ApprovePointer;
    fake.shortcutsBehavior = FakePortalDesktop::ShortcutsBehavior::ApproveConfigured;
    QVERIFY(fake.registerOnSessionBus());

    Settings settings;
    settings.setStartCountdown(std::chrono::seconds(0));
    PortalManager portal;
    portal.setPortalServiceForTesting(bus.baseService());
    portal.setRequestTimeoutsForTesting(500, 500);
    FakeInputInjector injector;
    ClickController clicker(&injector);
    TrayController tray;
    MainWindow win(&portal, &clicker, &settings, &tray);

    QTRY_COMPARE_WITH_TIMEOUT(portal.state(), PortalManager::PortalState::Active, 2000);
    QTRY_COMPARE_WITH_TIMEOUT(portal.areShortcutsActive(), true, 2000);

    // Toggle starts clicking
    fake.emitShortcutActivated(QStringLiteral("toggle"));
    QTRY_COMPARE_WITH_TIMEOUT(clicker.isRunning(), true, 2000);

    // Second toggle stops clicking
    fake.emitShortcutActivated(QStringLiteral("toggle"));
    QTRY_COMPARE_WITH_TIMEOUT(clicker.isRunning(), false, 2000);

    // Start again, then dedicated stop shortcut stops clicking
    fake.emitShortcutActivated(QStringLiteral("toggle"));
    QTRY_COMPARE_WITH_TIMEOUT(clicker.isRunning(), true, 2000);
    fake.emitShortcutActivated(QStringLiteral("stop"));
    QTRY_COMPARE_WITH_TIMEOUT(clicker.isRunning(), false, 2000);
}

void tst_MainWindow::testShortcutValidationRevertAndEventFilter() {
    // 1. Corrupted/invalid shortcuts persisted in Settings must fall back to F6 / F7 on load
    {
        Settings corrupted;
        corrupted.setToggleShortcut(QStringLiteral("A"));
        corrupted.setStopShortcut(QStringLiteral(""));
        corrupted.sync();
    }

    auto bus = QDBusConnection::sessionBus();
    QVERIFY(bus.isConnected());
    FakePortalDesktop fake;
    fake.shortcutsBehavior = FakePortalDesktop::ShortcutsBehavior::ApproveCustomTriggers;
    fake.customToggleTrigger = QStringLiteral("Ctrl+Alt+F8");
    fake.customStopTrigger = QStringLiteral("Ctrl+Alt+F9");
    QVERIFY(fake.registerOnSessionBus());

    Settings settings;
    PortalManager portal;
    portal.setPortalServiceForTesting(bus.baseService());
    portal.setRequestTimeoutsForTesting(500, 500);
    FakeInputInjector injector;
    ClickController clicker(&injector);
    TrayController tray;
    MainWindow win(&portal, &clicker, &settings, &tray);

    auto edits = win.findChildren<QKeySequenceEdit*>();
    QCOMPARE(edits.size(), 2);
    auto* toggleEdit = edits[0];
    auto* stopEdit = edits[1];
    auto* applyBtn = findButtonByPrefix(&win, QStringLiteral("Apply"));
    QVERIFY(applyBtn);

    // Corrupted settings were sanitized to F6 / F7 before portal rewrites them
    QCOMPARE(toggleEdit->keySequence().toString(), QStringLiteral("F6"));
    QCOMPARE(stopEdit->keySequence().toString(), QStringLiteral("F7"));
    QVERIFY(applyBtn->isEnabled());

    // Wait for portal effectiveShortcutsUpdated -> syncs UI fields, buttons, and Settings
    QTRY_COMPARE_WITH_TIMEOUT(toggleEdit->keySequence().toString(), QStringLiteral("Ctrl+Alt+F8"), 2000);
    QCOMPARE(stopEdit->keySequence().toString(), QStringLiteral("Ctrl+Alt+F9"));
    QCOMPARE(settings.toggleShortcut(), QStringLiteral("Ctrl+Alt+F8"));
    QCOMPARE(settings.stopShortcut(), QStringLiteral("Ctrl+Alt+F9"));
    QVERIFY(findButtonByPrefix(&win, QStringLiteral("Start (Ctrl+Alt+F8)")));
    QVERIFY(findButtonByPrefix(&win, QStringLiteral("Stop (Ctrl+Alt+F9)")));

    // 2. Invalid shortcuts disable Apply button with diagnostic tooltip
    const QList<QKeySequence> invalidSeqs{
        QKeySequence(),
        QKeySequence(Qt::Key_NumLock),
        QKeySequence(Qt::Key_CapsLock),
        QKeySequence(Qt::Key_ScrollLock),
        QKeySequence(Qt::Key_Control),
        QKeySequence(Qt::Key_Shift),
        QKeySequence(Qt::Key_A),
        QKeySequence(QStringLiteral("Space"))
    };
    for (const auto& seq : invalidSeqs) {
        toggleEdit->setKeySequence(seq);
        QVERIFY2(!applyBtn->isEnabled(), qPrintable(QStringLiteral("Expected invalid: %1").arg(seq.toString())));
        QVERIFY(!toggleEdit->toolTip().isEmpty());
    }

    // editingFinished reverts invalid input back to the last valid shortcut
    emit toggleEdit->editingFinished();
    QCOMPARE(toggleEdit->keySequence().toString(), QStringLiteral("Ctrl+Alt+F8"));
    QVERIFY(applyBtn->isEnabled());

    // 3. Valid shortcuts re-enable Apply button and clear error tooltip
    const QList<QKeySequence> validSeqs{
        QKeySequence(QStringLiteral("F6")),
        QKeySequence(Qt::Key_Pause),
        QKeySequence(Qt::Key_Print),
        QKeySequence(QStringLiteral("Ctrl+O")),
        QKeySequence(QStringLiteral("Alt+S")),
        QKeySequence(QStringLiteral("Meta+F7"))
    };
    for (const auto& seq : validSeqs) {
        toggleEdit->setKeySequence(seq);
        QVERIFY2(applyBtn->isEnabled(), qPrintable(QStringLiteral("Expected valid: %1").arg(seq.toString())));
        QVERIFY(toggleEdit->toolTip().isEmpty());
    }

    // 4. Installed eventFilter drops NumLock / CapsLock / ScrollLock key presses on shortcut edits
    const QString beforeLockKeys = toggleEdit->keySequence().toString();
    QKeyEvent numLockEvent(QEvent::KeyPress, Qt::Key_NumLock, Qt::NoModifier);
    QCoreApplication::sendEvent(toggleEdit, &numLockEvent);
    QKeyEvent capsLockEvent(QEvent::KeyPress, Qt::Key_CapsLock, Qt::NoModifier);
    QCoreApplication::sendEvent(stopEdit, &capsLockEvent);
    QKeyEvent scrollLockEvent(QEvent::KeyPress, Qt::Key_ScrollLock, Qt::NoModifier);
    QCoreApplication::sendEvent(toggleEdit, &scrollLockEvent);
    QCOMPARE(toggleEdit->keySequence().toString(), beforeLockKeys);
    QCOMPARE(stopEdit->keySequence().toString(), QStringLiteral("Ctrl+Alt+F9"));
}

void tst_MainWindow::testIntervalAndJitterClampingInUi() {
    auto bus = QDBusConnection::sessionBus();
    QVERIFY(bus.isConnected());
    FakePortalDesktop fake;
    QVERIFY(fake.registerOnSessionBus());

    Settings settings;
    settings.setInterval(std::chrono::milliseconds(1000));
    settings.setJitter(std::chrono::milliseconds(400));
    PortalManager portal;
    portal.setPortalServiceForTesting(bus.baseService());
    portal.setRequestTimeoutsForTesting(500, 500);
    FakeInputInjector injector;
    ClickController clicker(&injector);
    TrayController tray;
    MainWindow win(&portal, &clicker, &settings, &tray);

    auto* jitterSpin = findJitterSpinBox(&win);
    QVERIFY(jitterSpin);
    QCOMPARE(jitterSpin->maximum(), 500);
    QCOMPARE(jitterSpin->value(), 400);
    QCOMPARE(clicker.jitter(), std::chrono::milliseconds(400));

    // Zero out all interval spinboxes (hours/min/sec/ms have empty suffix) -> clamped to 200ms, max jitter 100ms
    for (auto* sb : win.findChildren<QSpinBox*>()) {
        if (sb->suffix().isEmpty()) {
            sb->setValue(0);
        }
    }
    QCOMPARE(clicker.interval(), std::chrono::milliseconds(200));
    QCOMPARE(jitterSpin->maximum(), 100);
    QCOMPARE(jitterSpin->value(), 100);
    QCOMPARE(clicker.jitter(), std::chrono::milliseconds(100));
}

QTEST_MAIN(tst_MainWindow)
#include "tst_MainWindow.moc"
