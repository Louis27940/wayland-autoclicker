#include "PortalManager.hpp"
#include <QCoreApplication>
#include <QDBusPendingReply>
#include <QDBusReply>
#include <QDebug>
#include <QKeySequence>
#include <QKeyCombination>
#include <QProcess>
#include <QRandomGenerator>

namespace {
constexpr const char* kPortalPath = "/org/freedesktop/portal/desktop";
constexpr const char* kRemoteDesktopIface = "org.freedesktop.portal.RemoteDesktop";
constexpr const char* kGlobalShortcutsIface = "org.freedesktop.portal.GlobalShortcuts";
constexpr const char* kRequestIface = "org.freedesktop.portal.Request";
constexpr const char* kSessionIface = "org.freedesktop.portal.Session";

void sendCloseCall(
    const QString& portalService,
    const QString& objectPath,
    const char* interfaceName,
    bool synchronous
) {
    if (objectPath.isEmpty()) {
        return;
    }
    QDBusMessage closeMsg = QDBusMessage::createMethodCall(
        portalService,
        objectPath,
        QString::fromLatin1(interfaceName),
        QStringLiteral("Close")
    );
    if (synchronous) {
        QDBusConnection::sessionBus().call(closeMsg, QDBus::NoBlock);
    } else {
        QDBusConnection::sessionBus().send(closeMsg);
    }
}

bool setPortalSignalConnected(
    bool connectSignal,
    const QString& portalService,
    const QString& path,
    const char* interfaceName,
    const QString& signalName,
    QObject* receiver,
    const char* slot
) {
    if (path.isEmpty()) {
        return false;
    }
    auto bus = QDBusConnection::sessionBus();
    if (connectSignal) {
        return bus.connect(portalService, path, QString::fromLatin1(interfaceName), signalName, receiver, slot);
    }
    return bus.disconnect(portalService, path, QString::fromLatin1(interfaceName), signalName, receiver, slot);
}
} // namespace

QDBusArgument &operator<<(QDBusArgument &argument, const PortalShortcut &shortcut) {
    argument.beginStructure();
    argument << shortcut.id << shortcut.options;
    argument.endStructure();
    return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, PortalShortcut &shortcut) {
    argument.beginStructure();
    argument >> shortcut.id >> shortcut.options;
    argument.endStructure();
    return argument;
}

PortalManager::PortalManager(QObject* parent)
    : QObject(parent),
      m_rdTimeoutTimer(new QTimer(this)),
      m_scTimeoutTimer(new QTimer(this)) {
    qDBusRegisterMetaType<PortalShortcut>();
    qDBusRegisterMetaType<QList<PortalShortcut>>();

    m_rdTimeoutTimer->setSingleShot(true);
    connect(m_rdTimeoutTimer, &QTimer::timeout, this, &PortalManager::onRdRequestTimeout);

    m_scTimeoutTimer->setSingleShot(true);
    connect(m_scTimeoutTimer, &QTimer::timeout, this, &PortalManager::onScRequestTimeout);
}

PortalManager::~PortalManager() {
    closeSessions();
}

PortalManager::PortalState PortalManager::state() const {
    std::lock_guard<std::mutex> lock(m_sessionMutex);
    return m_state;
}

QString PortalManager::stateString() const {
    std::lock_guard<std::mutex> lock(m_sessionMutex);
    switch (m_state) {
        case PortalState::Uninitialized: return QStringLiteral("Not initialized");
        case PortalState::CreatingSession: return QStringLiteral("Creating session...");
        case PortalState::SelectingDevices: return QStringLiteral("Selecting devices...");
        case PortalState::Starting: return QStringLiteral("Starting session...");
        case PortalState::Active: return QStringLiteral("Session active");
        case PortalState::Refused: return QStringLiteral("Authorization refused");
        case PortalState::Cancelled: return QStringLiteral("Cancelled by user");
        case PortalState::Closed: return QStringLiteral("Session closed");
        case PortalState::Error: return QStringLiteral("Portal error");
    }
    return QStringLiteral("Unknown");
}

QString PortalManager::lastStatusMessage() const {
    std::lock_guard<std::mutex> lock(m_sessionMutex);
    return m_lastStatusMessage;
}

bool PortalManager::hasActiveSession() const {
    std::lock_guard<std::mutex> lock(m_sessionMutex);
    return m_state == PortalState::Active && !m_remoteDesktopSessionPath.path().isEmpty();
}

bool PortalManager::areShortcutsActive() const {
    std::lock_guard<std::mutex> lock(m_sessionMutex);
    return m_shortcutsActive;
}

QString PortalManager::toggleShortcutDescription() const {
    std::lock_guard<std::mutex> lock(m_sessionMutex);
    return m_toggleShortcutDesc;
}

QString PortalManager::stopShortcutDescription() const {
    std::lock_guard<std::mutex> lock(m_sessionMutex);
    return m_stopShortcutDesc;
}

QString PortalManager::remoteDesktopSessionPath() const {
    std::lock_guard<std::mutex> lock(m_sessionMutex);
    return m_remoteDesktopSessionPath.path();
}

QString PortalManager::shortcutsSessionPath() const {
    std::lock_guard<std::mutex> lock(m_sessionMutex);
    return m_shortcutsSessionPath.path();
}

QString PortalManager::lastRestoreToken() const {
    std::lock_guard<std::mutex> lock(m_sessionMutex);
    return m_lastRestoreToken;
}

QString PortalManager::requestedToggleTrigger() const {
    std::lock_guard<std::mutex> lock(m_sessionMutex);
    return m_requestedToggleTrigger;
}

QString PortalManager::requestedStopTrigger() const {
    std::lock_guard<std::mutex> lock(m_sessionMutex);
    return m_requestedStopTrigger;
}

void PortalManager::setRequestTimeoutsForTesting(int nonInteractiveMs, int interactiveMs) {
    m_nonInteractiveTimeoutMs = std::max(1, nonInteractiveMs);
    m_interactiveTimeoutMs = std::max(1, interactiveMs);
}

void PortalManager::setPortalServiceForTesting(const QString& serviceName) {
    std::lock_guard<std::mutex> lock(m_sessionMutex);
    m_portalService = serviceName.isEmpty()
        ? QStringLiteral("org.freedesktop.portal.Desktop")
        : serviceName;
}

QString PortalManager::generateToken(const QString& prefix) {
    const quint64 randVal = QRandomGenerator::securelySeeded().generate64();
    return QStringLiteral("%1_%2").arg(prefix, QString::number(randVal, 16));
}

QString PortalManager::expectedRequestPath(const QString& token) const {
    QString sender = QDBusConnection::sessionBus().baseService();
    if (sender.startsWith(QLatin1Char(':'))) {
        sender.remove(0, 1);
    }
    sender.replace(QLatin1Char('.'), QLatin1Char('_'));
    return QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2").arg(sender, token);
}

void PortalManager::setRdStateAndEmit(PortalState newState, const QString& message) {
    {
        std::lock_guard<std::mutex> lock(m_sessionMutex);
        m_state = newState;
        m_lastStatusMessage = message;
    }
    emit stateChanged(newState, message);
}

void PortalManager::subscribeRdRequest(const QString& tokenPrefix) {
    cleanupPendingRdRequest(false);

    m_currentRdRequestToken = generateToken(tokenPrefix);
    m_currentRdRequestPath = expectedRequestPath(m_currentRdRequestToken);

    // Subscribe to Request.Response BEFORE sending method call to avoid race condition
    setPortalSignalConnected(
        true,
        m_portalService,
        m_currentRdRequestPath,
        kRequestIface,
        QStringLiteral("Response"),
        this,
        SLOT(handleRemoteDesktopResponse(uint, QVariantMap))
    );
}

void PortalManager::cleanupPendingRdRequest(bool closeOnPortal) {
    if (m_rdTimeoutTimer) {
        m_rdTimeoutTimer->stop();
    }
    if (!m_currentRdRequestPath.isEmpty()) {
        setPortalSignalConnected(
            false,
            m_portalService,
            m_currentRdRequestPath,
            kRequestIface,
            QStringLiteral("Response"),
            this,
            SLOT(handleRemoteDesktopResponse(uint, QVariantMap))
        );
        if (closeOnPortal) {
            sendCloseCall(m_portalService, m_currentRdRequestPath, kRequestIface, false);
        }
        m_currentRdRequestPath.clear();
    }
    m_currentRdRequestToken.clear();
}

void PortalManager::cleanupRdSession(bool closeOnPortal, bool synchronous) {
    QString sessionPath;
    QString signalPath;
    QString service;
    {
        std::lock_guard<std::mutex> lock(m_sessionMutex);
        sessionPath = m_remoteDesktopSessionPath.path();
        signalPath = m_connectedRdSessionSignalPath.path();
        service = m_portalService;
        m_remoteDesktopSessionPath = QDBusObjectPath{};
        m_connectedRdSessionSignalPath = QDBusObjectPath{};
    }

    setPortalSignalConnected(
        false,
        service,
        signalPath,
        kSessionIface,
        QStringLiteral("Closed"),
        this,
        SLOT(handleRemoteDesktopSessionClosed())
    );

    if (closeOnPortal && !sessionPath.isEmpty()) {
        sendCloseCall(service, sessionPath, kSessionIface, synchronous);
    }
}

void PortalManager::handleRdCallFinished(
    QDBusPendingCallWatcher* watcher,
    const QString& expectedPath,
    quint64 generation
) {
    watcher->deleteLater();

    if (generation != m_rdGeneration || m_currentRdRequestPath != expectedPath) {
        return;
    }

    QDBusPendingReply<QDBusObjectPath> reply(*watcher);
    if (reply.isError()) {
        const QString errMsg = reply.error().message();
        cleanupPendingRdRequest(false);
        cleanupRdSession(true);
        setRdStateAndEmit(
            PortalState::Error,
            QStringLiteral("RemoteDesktop portal unavailable: %1").arg(errMsg)
        );
        return;
    }

    const QString actualPath = reply.value().path();
    if (!actualPath.isEmpty() && actualPath != m_currentRdRequestPath) {
        setPortalSignalConnected(
            false,
            m_portalService,
            m_currentRdRequestPath,
            kRequestIface,
            QStringLiteral("Response"),
            this,
            SLOT(handleRemoteDesktopResponse(uint, QVariantMap))
        );
        m_currentRdRequestPath = actualPath;
        setPortalSignalConnected(
            true,
            m_portalService,
            m_currentRdRequestPath,
            kRequestIface,
            QStringLiteral("Response"),
            this,
            SLOT(handleRemoteDesktopResponse(uint, QVariantMap))
        );
    }
}

void PortalManager::onRdRequestTimeout() {
    PortalState timedOutState;
    {
        std::lock_guard<std::mutex> lock(m_sessionMutex);
        timedOutState = m_state;
    }

    if (timedOutState != PortalState::CreatingSession &&
        timedOutState != PortalState::SelectingDevices &&
        timedOutState != PortalState::Starting) {
        return;
    }

    ++m_rdGeneration;
    cleanupPendingRdRequest(true);
    cleanupRdSession(true);

    if (timedOutState == PortalState::Starting) {
        setRdStateAndEmit(
            PortalState::Error,
            QStringLiteral("Timed out: the Wayland portal did not show the authorization dialog (check xdg-desktop-portal-kde).")
        );
    } else {
        setRdStateAndEmit(
            PortalState::Error,
            QStringLiteral("Timed out while communicating with the Wayland portal.")
        );
    }
}

void PortalManager::initRemoteDesktopSession(const QString& savedRestoreToken) {
    {
        std::lock_guard<std::mutex> lock(m_sessionMutex);
        m_lastRestoreToken = savedRestoreToken;
        m_retryWithoutToken = false;
    }
    startRemoteDesktopSessionInternal();
}

void PortalManager::retryRemoteDesktopSession() {
    QString token;
    {
        std::lock_guard<std::mutex> lock(m_sessionMutex);
        token = m_lastRestoreToken;
    }
    initRemoteDesktopSession(token);
}

void PortalManager::startRemoteDesktopSessionInternal() {
    ++m_rdGeneration;
    cleanupPendingRdRequest(true);
    cleanupRdSession(true);

    setRdStateAndEmit(PortalState::CreatingSession, QStringLiteral("Connecting to RemoteDesktop portal..."));

    subscribeRdRequest(QStringLiteral("u_rd_cs"));

    QVariantMap options;
    options.insert(QStringLiteral("handle_token"), m_currentRdRequestToken);
    options.insert(QStringLiteral("session_handle_token"), generateToken(QStringLiteral("s_rd")));

    QDBusMessage msg = QDBusMessage::createMethodCall(
        m_portalService,
        QString::fromLatin1(kPortalPath),
        QString::fromLatin1(kRemoteDesktopIface),
        QStringLiteral("CreateSession")
    );
    msg << options;

    const quint64 gen = m_rdGeneration;
    const QString expectedPath = m_currentRdRequestPath;
    m_rdTimeoutTimer->start(m_nonInteractiveTimeoutMs);

    QDBusPendingCall pending = QDBusConnection::sessionBus().asyncCall(msg);
    auto* watcher = new QDBusPendingCallWatcher(pending, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, expectedPath, gen] {
        handleRdCallFinished(watcher, expectedPath, gen);
    });
}

void PortalManager::requestSelectDevices() {
    setRdStateAndEmit(PortalState::SelectingDevices, QStringLiteral("Selecting pointer device..."));

    subscribeRdRequest(QStringLiteral("u_rd_sd"));

    QVariantMap options;
    options.insert(QStringLiteral("handle_token"), m_currentRdRequestToken);
    options.insert(QStringLiteral("types"), 2u);        // Pointer only
    options.insert(QStringLiteral("persist_mode"), 2u); // Persistent permissions
    {
        std::lock_guard<std::mutex> lock(m_sessionMutex);
        if (!m_retryWithoutToken && !m_lastRestoreToken.isEmpty()) {
            options.insert(QStringLiteral("restore_token"), m_lastRestoreToken);
        }
    }

    QDBusMessage msg = QDBusMessage::createMethodCall(
        m_portalService,
        QString::fromLatin1(kPortalPath),
        QString::fromLatin1(kRemoteDesktopIface),
        QStringLiteral("SelectDevices")
    );

    QDBusObjectPath sessionPath;
    {
        std::lock_guard<std::mutex> lock(m_sessionMutex);
        sessionPath = m_remoteDesktopSessionPath;
    }

    msg << QVariant::fromValue(sessionPath) << options;

    const quint64 gen = m_rdGeneration;
    const QString expectedPath = m_currentRdRequestPath;
    m_rdTimeoutTimer->start(m_nonInteractiveTimeoutMs);

    QDBusPendingCall pending = QDBusConnection::sessionBus().asyncCall(msg);
    auto* watcher = new QDBusPendingCallWatcher(pending, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, expectedPath, gen] {
        handleRdCallFinished(watcher, expectedPath, gen);
    });
}

void PortalManager::requestStartRemoteDesktop() {
    setRdStateAndEmit(PortalState::Starting, QStringLiteral("Waiting for Wayland authorization..."));

    subscribeRdRequest(QStringLiteral("u_rd_st"));

    QVariantMap options;
    options.insert(QStringLiteral("handle_token"), m_currentRdRequestToken);

    QDBusMessage msg = QDBusMessage::createMethodCall(
        m_portalService,
        QString::fromLatin1(kPortalPath),
        QString::fromLatin1(kRemoteDesktopIface),
        QStringLiteral("Start")
    );

    QDBusObjectPath sessionPath;
    {
        std::lock_guard<std::mutex> lock(m_sessionMutex);
        sessionPath = m_remoteDesktopSessionPath;
    }

    msg << QVariant::fromValue(sessionPath)
        << QStringLiteral("") // Parent window id
        << options;

    const quint64 gen = m_rdGeneration;
    const QString expectedPath = m_currentRdRequestPath;
    m_rdTimeoutTimer->start(m_interactiveTimeoutMs);

    QDBusPendingCall pending = QDBusConnection::sessionBus().asyncCall(msg);
    auto* watcher = new QDBusPendingCallWatcher(pending, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, expectedPath, gen] {
        handleRdCallFinished(watcher, expectedPath, gen);
    });
}

void PortalManager::handleRemoteDesktopResponse(uint responseCode, const QVariantMap& results) {
    cleanupPendingRdRequest(false);

    if (responseCode == 1) { // User Cancelled
        cleanupRdSession(true);
        setRdStateAndEmit(PortalState::Cancelled, QStringLiteral("Authorization cancelled by user"));
        return;
    }

    if (responseCode != 0) { // Failure or Token Expired
        bool shouldRetryWithoutToken = false;
        {
            std::lock_guard<std::mutex> lock(m_sessionMutex);
            if (!m_retryWithoutToken && !m_lastRestoreToken.isEmpty()) {
                m_retryWithoutToken = true;
                m_lastRestoreToken.clear();
                shouldRetryWithoutToken = true;
            }
        }
        if (shouldRetryWithoutToken) {
            emit restoreTokenUpdated(QString{});
            startRemoteDesktopSessionInternal();
            return;
        }

        cleanupRdSession(true);
        setRdStateAndEmit(PortalState::Refused, QStringLiteral("Authorization refused or failed"));
        return;
    }

    PortalState currentState;
    {
        std::lock_guard<std::mutex> lock(m_sessionMutex);
        currentState = m_state;
    }

    if (currentState == PortalState::CreatingSession) {
        const QString pathStr = results.value(QStringLiteral("session_handle")).toString();
        if (!pathStr.isEmpty() && pathStr.startsWith(QLatin1Char('/'))) {
            const QDBusObjectPath pathObj(pathStr);
            {
                std::lock_guard<std::mutex> lock(m_sessionMutex);
                m_remoteDesktopSessionPath = pathObj;
                m_connectedRdSessionSignalPath = pathObj;
            }

            // Listen for Session.Closed signal on this session
            setPortalSignalConnected(
                true,
                m_portalService,
                pathStr,
                kSessionIface,
                QStringLiteral("Closed"),
                this,
                SLOT(handleRemoteDesktopSessionClosed())
            );

            requestSelectDevices();
        } else {
            cleanupRdSession(true);
            setRdStateAndEmit(PortalState::Error, QStringLiteral("Missing session handle"));
        }
    } else if (currentState == PortalState::SelectingDevices) {
        requestStartRemoteDesktop();
    } else if (currentState == PortalState::Starting) {
        // Validate granted devices
        const uint devicesGranted = results.value(QStringLiteral("devices")).toUInt();
        if ((devicesGranted & 2u) == 0) {
            cleanupRdSession(true);
            setRdStateAndEmit(PortalState::Refused, QStringLiteral("Pointer permission not granted"));
            return;
        }

        // Single-use restore_token: rewrite immediately, or clear if portal did not reissue one
        if (results.contains(QStringLiteral("restore_token"))) {
            const QString newToken = results.value(QStringLiteral("restore_token")).toString();
            {
                std::lock_guard<std::mutex> lock(m_sessionMutex);
                m_lastRestoreToken = newToken;
            }
            emit restoreTokenUpdated(newToken);
        } else {
            bool hadToken = false;
            {
                std::lock_guard<std::mutex> lock(m_sessionMutex);
                if (!m_lastRestoreToken.isEmpty()) {
                    m_lastRestoreToken.clear();
                    hadToken = true;
                }
            }
            if (hadToken) {
                emit restoreTokenUpdated(QString{});
            }
        }

        setRdStateAndEmit(PortalState::Active, QStringLiteral("Session active and ready"));
    }
}

void PortalManager::handleRemoteDesktopSessionClosed() {
    ++m_rdGeneration;
    cleanupPendingRdRequest(false);
    cleanupRdSession(false);

    {
        std::lock_guard<std::mutex> lock(m_sessionMutex);
        m_state = PortalState::Closed;
        m_lastStatusMessage = QStringLiteral("Session closed by Wayland compositor");
    }
    emit sessionClosed();
    emit stateChanged(PortalState::Closed, QStringLiteral("Session closed by Wayland compositor"));
}

void PortalManager::subscribeScRequest(const QString& tokenPrefix) {
    cleanupPendingScRequest(false);

    m_currentScRequestToken = generateToken(tokenPrefix);
    m_currentScRequestPath = expectedRequestPath(m_currentScRequestToken);

    setPortalSignalConnected(
        true,
        m_portalService,
        m_currentScRequestPath,
        kRequestIface,
        QStringLiteral("Response"),
        this,
        SLOT(handleGlobalShortcutsResponse(uint, QVariantMap))
    );
}

void PortalManager::cleanupPendingScRequest(bool closeOnPortal) {
    if (m_scTimeoutTimer) {
        m_scTimeoutTimer->stop();
    }
    if (!m_currentScRequestPath.isEmpty()) {
        setPortalSignalConnected(
            false,
            m_portalService,
            m_currentScRequestPath,
            kRequestIface,
            QStringLiteral("Response"),
            this,
            SLOT(handleGlobalShortcutsResponse(uint, QVariantMap))
        );
        if (closeOnPortal) {
            sendCloseCall(m_portalService, m_currentScRequestPath, kRequestIface, false);
        }
        m_currentScRequestPath.clear();
    }
    m_currentScRequestToken.clear();
}

void PortalManager::cleanupScSession(bool closeOnPortal, bool synchronous) {
    QString sessionPath;
    QString signalPath;
    QString service;
    {
        std::lock_guard<std::mutex> lock(m_sessionMutex);
        sessionPath = m_shortcutsSessionPath.path();
        signalPath = m_connectedScSessionSignalPath.path();
        service = m_portalService;
        m_shortcutsSessionPath = QDBusObjectPath{};
        m_connectedScSessionSignalPath = QDBusObjectPath{};
        m_shortcutsActive = false;
    }

    setPortalSignalConnected(
        false,
        service,
        signalPath,
        kSessionIface,
        QStringLiteral("Closed"),
        this,
        SLOT(handleShortcutsSessionClosed())
    );

    if (closeOnPortal && !sessionPath.isEmpty()) {
        sendCloseCall(service, sessionPath, kSessionIface, synchronous);
    }
}

void PortalManager::handleScCallFinished(
    QDBusPendingCallWatcher* watcher,
    const QString& expectedPath,
    quint64 generation
) {
    watcher->deleteLater();

    if (generation != m_scGeneration || m_currentScRequestPath != expectedPath) {
        return;
    }

    QDBusPendingReply<QDBusObjectPath> reply(*watcher);
    if (reply.isError()) {
        const QString errMsg = reply.error().message();
        cleanupPendingScRequest(false);
        cleanupScSession(true);
        emit shortcutsStateChanged(false, QStringLiteral("GlobalShortcuts portal error: %1").arg(errMsg));
        return;
    }

    const QString actualPath = reply.value().path();
    if (!actualPath.isEmpty() && actualPath != m_currentScRequestPath) {
        setPortalSignalConnected(
            false,
            m_portalService,
            m_currentScRequestPath,
            kRequestIface,
            QStringLiteral("Response"),
            this,
            SLOT(handleGlobalShortcutsResponse(uint, QVariantMap))
        );
        m_currentScRequestPath = actualPath;
        setPortalSignalConnected(
            true,
            m_portalService,
            m_currentScRequestPath,
            kRequestIface,
            QStringLiteral("Response"),
            this,
            SLOT(handleGlobalShortcutsResponse(uint, QVariantMap))
        );
    }
}

void PortalManager::onScRequestTimeout() {
    ++m_scGeneration;
    cleanupPendingScRequest(true);
    cleanupScSession(true);
    emit shortcutsStateChanged(false, QStringLiteral("Timed out waiting for Wayland shortcuts portal"));
}

void PortalManager::initGlobalShortcuts(const QString& toggleTrigger, const QString& stopTrigger) {
    {
        std::lock_guard<std::mutex> lock(m_sessionMutex);
        if (!toggleTrigger.isEmpty()) m_requestedToggleTrigger = toggleTrigger;
        if (!stopTrigger.isEmpty()) m_requestedStopTrigger = stopTrigger;
    }

    ++m_scGeneration;
    cleanupPendingScRequest(true);
    cleanupScSession(true);

    subscribeScRequest(QStringLiteral("u_sc_cs"));

    QVariantMap options;
    options.insert(QStringLiteral("handle_token"), m_currentScRequestToken);
    options.insert(QStringLiteral("session_handle_token"), generateToken(QStringLiteral("s_sc")));

    QDBusMessage msg = QDBusMessage::createMethodCall(
        m_portalService,
        QString::fromLatin1(kPortalPath),
        QString::fromLatin1(kGlobalShortcutsIface),
        QStringLiteral("CreateSession")
    );
    msg << options;

    const quint64 gen = m_scGeneration;
    const QString expectedPath = m_currentScRequestPath;
    m_scTimeoutTimer->start(m_nonInteractiveTimeoutMs);

    QDBusPendingCall pending = QDBusConnection::sessionBus().asyncCall(msg);
    auto* watcher = new QDBusPendingCallWatcher(pending, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, expectedPath, gen] {
        handleScCallFinished(watcher, expectedPath, gen);
    });
}

QString PortalManager::formatTriggerForXdg(const QString& trigger) {
    if (trigger.isEmpty()) return QStringLiteral("F6");
    QKeySequence seq(trigger);
    if (seq.isEmpty()) return trigger;

    QKeyCombination comb = seq[0];
    auto mods = comb.keyboardModifiers();
    auto key = comb.key();

    QStringList parts;
    if (mods.testFlag(Qt::ControlModifier)) parts << QStringLiteral("CTRL");
    if (mods.testFlag(Qt::AltModifier)) parts << QStringLiteral("ALT");
    if (mods.testFlag(Qt::ShiftModifier)) parts << QStringLiteral("SHIFT");
    if (mods.testFlag(Qt::MetaModifier)) parts << QStringLiteral("LOGO");

    QString keyName;
    if (key >= Qt::Key_F1 && key <= Qt::Key_F35) {
        keyName = QStringLiteral("F%1").arg(key - Qt::Key_F1 + 1);
    } else if (key >= Qt::Key_A && key <= Qt::Key_Z) {
        keyName = QChar('a' + (key - Qt::Key_A));
    } else if (key >= Qt::Key_0 && key <= Qt::Key_9) {
        keyName = QChar('0' + (key - Qt::Key_0));
    } else {
        switch (key) {
            case Qt::Key_Space: keyName = QStringLiteral("space"); break;
            case Qt::Key_Tab: keyName = QStringLiteral("Tab"); break;
            case Qt::Key_Return:
            case Qt::Key_Enter: keyName = QStringLiteral("Return"); break;
            case Qt::Key_Escape: keyName = QStringLiteral("Escape"); break;
            case Qt::Key_Backspace: keyName = QStringLiteral("BackSpace"); break;
            case Qt::Key_Delete: keyName = QStringLiteral("Delete"); break;
            case Qt::Key_Insert: keyName = QStringLiteral("Insert"); break;
            case Qt::Key_Home: keyName = QStringLiteral("Home"); break;
            case Qt::Key_End: keyName = QStringLiteral("End"); break;
            case Qt::Key_PageUp: keyName = QStringLiteral("Page_Up"); break;
            case Qt::Key_PageDown: keyName = QStringLiteral("Page_Down"); break;
            case Qt::Key_Pause: keyName = QStringLiteral("Pause"); break;
            case Qt::Key_Print: keyName = QStringLiteral("Print"); break;
            default:
                return trigger;
        }
    }

    parts << keyName;
    return parts.join(QLatin1Char('+'));
}

void PortalManager::rebindShortcuts(const QString& toggleTrigger, const QString& stopTrigger) {
    QString reqToggle;
    QString reqStop;
    {
        std::lock_guard<std::mutex> lock(m_sessionMutex);
        if (!toggleTrigger.isEmpty()) m_requestedToggleTrigger = toggleTrigger;
        if (!stopTrigger.isEmpty()) m_requestedStopTrigger = stopTrigger;
        reqToggle = m_requestedToggleTrigger;
        reqStop = m_requestedStopTrigger;
    }

    // 1. Unregister previously bound actions in KGlobalAccel to clear any stale Plasma state
    QDBusMessage unregToggle = QDBusMessage::createMethodCall(
        QStringLiteral("org.kde.kglobalaccel"),
        QStringLiteral("/kglobalaccel"),
        QStringLiteral("org.kde.KGlobalAccel"),
        QStringLiteral("unregister")
    );
    unregToggle << QStringLiteral("fr.perso.Autoclicker") << QStringLiteral("toggle");
    QDBusConnection::sessionBus().send(unregToggle);

    QDBusMessage unregStop = QDBusMessage::createMethodCall(
        QStringLiteral("org.kde.kglobalaccel"),
        QStringLiteral("/kglobalaccel"),
        QStringLiteral("org.kde.KGlobalAccel"),
        QStringLiteral("unregister")
    );
    unregStop << QStringLiteral("fr.perso.Autoclicker") << QStringLiteral("stop");
    QDBusConnection::sessionBus().send(unregStop);

    // 2. Create fresh portal session and bind with updated triggers (cleans up old session)
    initGlobalShortcuts(reqToggle, reqStop);
}

void PortalManager::configureShortcuts() {
    QDBusObjectPath scSession;
    QString service;
    {
        std::lock_guard<std::mutex> lock(m_sessionMutex);
        scSession = m_shortcutsSessionPath;
        service = m_portalService;
    }

    if (!scSession.path().isEmpty()) {
        QVariantMap options;
        QDBusMessage msg = QDBusMessage::createMethodCall(
            service,
            QString::fromLatin1(kPortalPath),
            QString::fromLatin1(kGlobalShortcutsIface),
            QStringLiteral("ConfigureShortcuts")
        );
        msg << QVariant::fromValue(scSession)
            << QStringLiteral("") // Parent window
            << options;
        QDBusMessage reply = QDBusConnection::sessionBus().call(msg);
        if (reply.type() != QDBusMessage::ErrorMessage) {
            return;
        }
    }

    // Fallback: directly launch KDE Shortcuts settings
    QProcess::startDetached(QStringLiteral("kcmshell6"), {QStringLiteral("kcm_keys")});
}

void PortalManager::requestBindShortcuts() {
    subscribeScRequest(QStringLiteral("u_sc_bs"));

    QString reqToggle;
    QString reqStop;
    QDBusObjectPath scSession;
    {
        std::lock_guard<std::mutex> lock(m_sessionMutex);
        reqToggle = m_requestedToggleTrigger;
        reqStop = m_requestedStopTrigger;
        scSession = m_shortcutsSessionPath;
    }

    QList<PortalShortcut> shortcutsList;
    shortcutsList.append(PortalShortcut{
        QStringLiteral("toggle"),
        QVariantMap{
            {QStringLiteral("description"), QStringLiteral("Démarrer / Arrêter l'autoclicker")},
            {QStringLiteral("preferred_trigger"), formatTriggerForXdg(reqToggle)}
        }
    });
    shortcutsList.append(PortalShortcut{
        QStringLiteral("stop"),
        QVariantMap{
            {QStringLiteral("description"), QStringLiteral("Arrêt immédiat de l'autoclicker")},
            {QStringLiteral("preferred_trigger"), formatTriggerForXdg(reqStop)}
        }
    });

    QVariantMap options;
    options.insert(QStringLiteral("handle_token"), m_currentScRequestToken);

    QDBusMessage msg = QDBusMessage::createMethodCall(
        m_portalService,
        QString::fromLatin1(kPortalPath),
        QString::fromLatin1(kGlobalShortcutsIface),
        QStringLiteral("BindShortcuts")
    );

    msg << QVariant::fromValue(scSession)
        << QVariant::fromValue(shortcutsList)
        << QStringLiteral("") // Parent window
        << options;

    const quint64 gen = m_scGeneration;
    const QString expectedPath = m_currentScRequestPath;
    m_scTimeoutTimer->start(m_interactiveTimeoutMs);

    QDBusPendingCall pending = QDBusConnection::sessionBus().asyncCall(msg);
    auto* watcher = new QDBusPendingCallWatcher(pending, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, expectedPath, gen] {
        handleScCallFinished(watcher, expectedPath, gen);
    });
}

void PortalManager::handleGlobalShortcutsResponse(uint responseCode, const QVariantMap& results) {
    cleanupPendingScRequest(false);

    if (responseCode != 0) {
        cleanupScSession(true);
        emit shortcutsStateChanged(false, QStringLiteral("Shortcuts not granted or refused"));
        return;
    }

    if (results.contains(QStringLiteral("session_handle"))) {
        const QString pathStr = results.value(QStringLiteral("session_handle")).toString();
        if (pathStr.isEmpty() || !pathStr.startsWith(QLatin1Char('/'))) {
            cleanupScSession(true);
            emit shortcutsStateChanged(false, QStringLiteral("Invalid shortcuts session handle"));
            return;
        }
        const QDBusObjectPath pathObj(pathStr);
        {
            std::lock_guard<std::mutex> lock(m_sessionMutex);
            m_shortcutsSessionPath = pathObj;
            m_connectedScSessionSignalPath = pathObj;
        }

        setPortalSignalConnected(
            true,
            m_portalService,
            pathStr,
            kSessionIface,
            QStringLiteral("Closed"),
            this,
            SLOT(handleShortcutsSessionClosed())
        );

        requestBindShortcuts();
    } else if (results.contains(QStringLiteral("shortcuts"))) {
        QString toggleEffective;
        QString stopEffective;
        {
            std::lock_guard<std::mutex> lock(m_sessionMutex);
            toggleEffective = m_requestedToggleTrigger;
            stopEffective = m_requestedStopTrigger;
        }

        // Try to read actual assigned triggers from results
        QVariant scVal = results.value(QStringLiteral("shortcuts"));
        if (scVal.canConvert<QDBusArgument>()) {
            QDBusArgument arg = scVal.value<QDBusArgument>();
            QList<PortalShortcut> boundShortcuts;
            arg >> boundShortcuts;
            for (const auto& s : boundShortcuts) {
                QString trigger = s.options.value(QStringLiteral("trigger_description")).toString();
                if (!trigger.isEmpty()) {
                    if (s.id == QStringLiteral("toggle")) toggleEffective = trigger;
                    else if (s.id == QStringLiteral("stop")) stopEffective = trigger;
                }
            }
        }

        bool toggleValid = (toggleEffective != QStringLiteral("none") && !toggleEffective.isEmpty());
        bool stopValid = (stopEffective != QStringLiteral("none") && !stopEffective.isEmpty());

        {
            std::lock_guard<std::mutex> lock(m_sessionMutex);
            m_shortcutsActive = (toggleValid || stopValid);
            m_toggleShortcutDesc = toggleEffective;
            m_stopShortcutDesc = stopEffective;
        }

        // Connect to Activated signal once to prevent duplicate triggers across rebinds
        if (!m_shortcutSignalConnected) {
            bool ok = setPortalSignalConnected(
                true,
                m_portalService,
                QString::fromLatin1(kPortalPath),
                kGlobalShortcutsIface,
                QStringLiteral("Activated"),
                this,
                SLOT(handleShortcutActivated(QDBusObjectPath, QString, qulonglong, QVariantMap))
            );
            if (ok) {
                m_shortcutSignalConnected = true;
            }
        }

        emit effectiveShortcutsUpdated(toggleEffective, stopEffective);
        if (toggleValid && stopValid) {
            emit shortcutsStateChanged(
                true,
                QStringLiteral("Global shortcuts active (%1 / %2)").arg(toggleEffective, stopEffective)
            );
        } else if (toggleValid || stopValid) {
            emit shortcutsStateChanged(
                true,
                QStringLiteral("Partial global shortcuts (%1 / %2)").arg(toggleEffective, stopEffective)
            );
        } else {
            emit shortcutsStateChanged(
                false,
                QStringLiteral("No active shortcuts (set to 'none')")
            );
        }
    }
}

void PortalManager::handleShortcutActivated(
    const QDBusObjectPath& sessionHandle,
    const QString& actionId,
    qulonglong timestamp,
    const QVariantMap& options
) {
    Q_UNUSED(timestamp);
    Q_UNUSED(options);

    QDBusObjectPath activeSession;
    {
        std::lock_guard<std::mutex> lock(m_sessionMutex);
        if (!m_shortcutsActive || m_shortcutsSessionPath.path().isEmpty()) {
            return;
        }
        activeSession = m_shortcutsSessionPath;
    }

    if (!sessionHandle.path().isEmpty() && sessionHandle != activeSession) {
        return;
    }

    if (actionId == QStringLiteral("toggle")) {
        emit toggleShortcutTriggered();
    } else if (actionId == QStringLiteral("stop")) {
        emit stopShortcutTriggered();
    }
}

void PortalManager::handleShortcutsSessionClosed() {
    ++m_scGeneration;
    cleanupPendingScRequest(false);
    cleanupScSession(false);
    emit shortcutsStateChanged(false, QStringLiteral("Shortcuts session closed"));
}

bool PortalManager::sendButton(uint32_t button, bool pressed) {
    QDBusObjectPath sessionPath;
    QString service;
    {
        std::lock_guard<std::mutex> lock(m_sessionMutex);
        if (m_state != PortalState::Active || m_remoteDesktopSessionPath.path().isEmpty()) {
            return false;
        }
        sessionPath = m_remoteDesktopSessionPath;
        service = m_portalService;
    }

    QDBusMessage msg = QDBusMessage::createMethodCall(
        service,
        QString::fromLatin1(kPortalPath),
        QString::fromLatin1(kRemoteDesktopIface),
        QStringLiteral("NotifyPointerButton")
    );

    msg << QVariant::fromValue(sessionPath)
        << QVariant::fromValue(QVariantMap{})
        << static_cast<int32_t>(button)
        << static_cast<uint32_t>(pressed ? 1u : 0u);

    return QDBusConnection::sessionBus().send(msg);
}

bool PortalManager::sendMotion(double dx, double dy) {
    QDBusObjectPath sessionPath;
    QString service;
    {
        std::lock_guard<std::mutex> lock(m_sessionMutex);
        if (m_state != PortalState::Active || m_remoteDesktopSessionPath.path().isEmpty()) {
            return false;
        }
        sessionPath = m_remoteDesktopSessionPath;
        service = m_portalService;
    }

    QDBusMessage msg = QDBusMessage::createMethodCall(
        service,
        QString::fromLatin1(kPortalPath),
        QString::fromLatin1(kRemoteDesktopIface),
        QStringLiteral("NotifyPointerMotionRelative")
    );

    msg << QVariant::fromValue(sessionPath)
        << QVariant::fromValue(QVariantMap{})
        << dx
        << dy;

    return QDBusConnection::sessionBus().send(msg);
}

void PortalManager::closeSessions() {
    ++m_rdGeneration;
    ++m_scGeneration;
    cleanupPendingRdRequest(true);
    cleanupPendingScRequest(true);

    {
        std::lock_guard<std::mutex> lock(m_sessionMutex);
        m_state = PortalState::Closed;
        m_lastStatusMessage = QStringLiteral("Session closed");
    }

    cleanupRdSession(true, true);
    cleanupScSession(true, true);
}
