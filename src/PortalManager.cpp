#include "PortalManager.hpp"
#include <QDBusPendingReply>
#include <QKeyCombination>
#include <QKeySequence>
#include <QProcess>
#include <QRandomGenerator>
#include <algorithm>

namespace {
constexpr const char* kPortalPath = "/org/freedesktop/portal/desktop";
constexpr const char* kRemoteDesktopIface = "org.freedesktop.portal.RemoteDesktop";
constexpr const char* kGlobalShortcutsIface = "org.freedesktop.portal.GlobalShortcuts";
constexpr const char* kRequestIface = "org.freedesktop.portal.Request";
constexpr const char* kSessionIface = "org.freedesktop.portal.Session";

constexpr uint32_t kDeviceTypePointer = 2U;
constexpr uint32_t kPersistModePersistent = 2U;
constexpr uint kPortalResponseSuccess = 0U;
constexpr uint kPortalResponseCancelled = 1U;

void sendCloseCall(
    const QString& portalService,
    const QString& objectPath,
    const char* interfaceName
) {
    if (objectPath.isEmpty()) {
        return;
    }
    const QDBusMessage closeMsg = QDBusMessage::createMethodCall(
        portalService,
        objectPath,
        QString::fromLatin1(interfaceName),
        QStringLiteral("Close")
    );
    QDBusConnection::sessionBus().send(closeMsg);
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

void launchKdeShortcutsFallback() {
    QProcess::startDetached(QStringLiteral("kcmshell6"), {QStringLiteral("kcm_keys")});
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
    return argument; // NOLINT(bugprone-return-const-ref-from-parameter) -- QtDBus operator>> signature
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

QString PortalManager::portalService() const {
    const std::scoped_lock lock(m_sessionMutex);
    return m_portalService;
}

PortalManager::PortalState PortalManager::state() const {
    const std::scoped_lock lock(m_sessionMutex);
    return m_state;
}

QString PortalManager::stateString() const {
    const std::scoped_lock lock(m_sessionMutex);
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
    const std::scoped_lock lock(m_sessionMutex);
    return m_lastStatusMessage;
}

bool PortalManager::hasActiveSession() const {
    const std::scoped_lock lock(m_sessionMutex);
    return m_state == PortalState::Active && !m_remoteDesktopSessionPath.path().isEmpty();
}

bool PortalManager::areShortcutsActive() const {
    const std::scoped_lock lock(m_sessionMutex);
    return m_shortcutsActive;
}

QString PortalManager::toggleShortcutDescription() const {
    const std::scoped_lock lock(m_sessionMutex);
    return m_toggleShortcutDesc;
}

QString PortalManager::stopShortcutDescription() const {
    const std::scoped_lock lock(m_sessionMutex);
    return m_stopShortcutDesc;
}

QString PortalManager::remoteDesktopSessionPath() const {
    const std::scoped_lock lock(m_sessionMutex);
    return m_remoteDesktopSessionPath.path();
}

QString PortalManager::shortcutsSessionPath() const {
    const std::scoped_lock lock(m_sessionMutex);
    return m_shortcutsSessionPath.path();
}

QString PortalManager::lastRestoreToken() const {
    const std::scoped_lock lock(m_sessionMutex);
    return m_lastRestoreToken;
}

QString PortalManager::requestedToggleTrigger() const {
    const std::scoped_lock lock(m_sessionMutex);
    return m_requestedToggleTrigger;
}

QString PortalManager::requestedStopTrigger() const {
    const std::scoped_lock lock(m_sessionMutex);
    return m_requestedStopTrigger;
}

void PortalManager::setRequestTimeoutsForTesting(int nonInteractiveMs, int interactiveMs) {
    m_nonInteractiveTimeoutMs.store(std::max(1, nonInteractiveMs), std::memory_order_relaxed);
    m_interactiveTimeoutMs.store(std::max(1, interactiveMs), std::memory_order_relaxed);
}

void PortalManager::setPortalServiceForTesting(const QString& serviceName) {
    const std::scoped_lock lock(m_sessionMutex);
    m_portalService = serviceName.isEmpty()
        ? QStringLiteral("org.freedesktop.portal.Desktop")
        : serviceName;
}

QString PortalManager::generateToken(const QString& prefix) {
    const quint64 randVal = QRandomGenerator::securelySeeded().generate64();
    return QStringLiteral("%1_%2").arg(prefix, QString::number(randVal, 16));
}

QString PortalManager::expectedRequestPath(const QString& token) {
    QString sender = QDBusConnection::sessionBus().baseService();
    if (sender.startsWith(QLatin1Char(':'))) {
        sender.remove(0, 1);
    }
    sender.replace(QLatin1Char('.'), QLatin1Char('_'));
    return QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2").arg(sender, token);
}

void PortalManager::setRdStateAndEmit(PortalState newState, const QString& message) {
    {
        const std::scoped_lock lock(m_sessionMutex);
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
        portalService(),
        m_currentRdRequestPath,
        kRequestIface,
        QStringLiteral("Response"),
        this,
        SLOT(handleRemoteDesktopResponse(uint, QVariantMap))
    );
}

void PortalManager::cleanupPendingRdRequest(bool closeOnPortal) {
    if (m_rdTimeoutTimer != nullptr) {
        m_rdTimeoutTimer->stop();
    }
    if (!m_currentRdRequestPath.isEmpty()) {
        const QString service = portalService();
        setPortalSignalConnected(
            false,
            service,
            m_currentRdRequestPath,
            kRequestIface,
            QStringLiteral("Response"),
            this,
            SLOT(handleRemoteDesktopResponse(uint, QVariantMap))
        );
        if (closeOnPortal) {
            sendCloseCall(service, m_currentRdRequestPath, kRequestIface);
        }
        m_currentRdRequestPath.clear();
    }
    m_currentRdRequestToken.clear();
}

void PortalManager::cleanupRdSession(bool closeOnPortal) {
    QString sessionPath;
    QString signalPath;
    QString service;
    {
        const std::scoped_lock lock(m_sessionMutex);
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
        sendCloseCall(service, sessionPath, kSessionIface);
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

    const QDBusPendingReply<QDBusObjectPath> reply(*watcher);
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
        const QString service = portalService();
        setPortalSignalConnected(
            false,
            service,
            m_currentRdRequestPath,
            kRequestIface,
            QStringLiteral("Response"),
            this,
            SLOT(handleRemoteDesktopResponse(uint, QVariantMap))
        );
        m_currentRdRequestPath = actualPath;
        setPortalSignalConnected(
            true,
            service,
            m_currentRdRequestPath,
            kRequestIface,
            QStringLiteral("Response"),
            this,
            SLOT(handleRemoteDesktopResponse(uint, QVariantMap))
        );
    }
}

void PortalManager::onRdRequestTimeout() {
    PortalState timedOutState{PortalState::Uninitialized};
    {
        const std::scoped_lock lock(m_sessionMutex);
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
        const std::scoped_lock lock(m_sessionMutex);
        m_lastRestoreToken = savedRestoreToken;
        m_retryWithoutToken = false;
    }
    startRemoteDesktopSessionInternal();
}

void PortalManager::retryRemoteDesktopSession() {
    QString token;
    {
        const std::scoped_lock lock(m_sessionMutex);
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
        portalService(),
        QString::fromLatin1(kPortalPath),
        QString::fromLatin1(kRemoteDesktopIface),
        QStringLiteral("CreateSession")
    );
    msg << options;

    const quint64 gen = m_rdGeneration;
    const QString expectedPath = m_currentRdRequestPath;
    m_rdTimeoutTimer->start(m_nonInteractiveTimeoutMs.load(std::memory_order_relaxed));

    const QDBusPendingCall pending = QDBusConnection::sessionBus().asyncCall(msg);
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
    options.insert(QStringLiteral("types"), kDeviceTypePointer);
    options.insert(QStringLiteral("persist_mode"), kPersistModePersistent);

    QDBusObjectPath sessionPath;
    QString service;
    {
        const std::scoped_lock lock(m_sessionMutex);
        if (!m_retryWithoutToken && !m_lastRestoreToken.isEmpty()) {
            options.insert(QStringLiteral("restore_token"), m_lastRestoreToken);
        }
        sessionPath = m_remoteDesktopSessionPath;
        service = m_portalService;
    }

    QDBusMessage msg = QDBusMessage::createMethodCall(
        service,
        QString::fromLatin1(kPortalPath),
        QString::fromLatin1(kRemoteDesktopIface),
        QStringLiteral("SelectDevices")
    );
    msg << QVariant::fromValue(sessionPath) << options;

    const quint64 gen = m_rdGeneration;
    const QString expectedPath = m_currentRdRequestPath;
    m_rdTimeoutTimer->start(m_nonInteractiveTimeoutMs.load(std::memory_order_relaxed));

    const QDBusPendingCall pending = QDBusConnection::sessionBus().asyncCall(msg);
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

    QDBusObjectPath sessionPath;
    QString service;
    {
        const std::scoped_lock lock(m_sessionMutex);
        sessionPath = m_remoteDesktopSessionPath;
        service = m_portalService;
    }

    QDBusMessage msg = QDBusMessage::createMethodCall(
        service,
        QString::fromLatin1(kPortalPath),
        QString::fromLatin1(kRemoteDesktopIface),
        QStringLiteral("Start")
    );
    msg << QVariant::fromValue(sessionPath)
        << QStringLiteral("")
        << options;

    const quint64 gen = m_rdGeneration;
    const QString expectedPath = m_currentRdRequestPath;
    m_rdTimeoutTimer->start(m_interactiveTimeoutMs.load(std::memory_order_relaxed));

    const QDBusPendingCall pending = QDBusConnection::sessionBus().asyncCall(msg);
    auto* watcher = new QDBusPendingCallWatcher(pending, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, expectedPath, gen] {
        handleRdCallFinished(watcher, expectedPath, gen);
    });
}

void PortalManager::handleRdFailureResponse() {
    bool shouldRetryWithoutToken = false;
    {
        const std::scoped_lock lock(m_sessionMutex);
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
}

void PortalManager::handleRdSessionCreated(const QVariantMap& results) {
    const QString pathStr = results.value(QStringLiteral("session_handle")).toString();
    if (pathStr.isEmpty() || !pathStr.startsWith(QLatin1Char('/'))) {
        cleanupRdSession(true);
        setRdStateAndEmit(PortalState::Error, QStringLiteral("Missing session handle"));
        return;
    }

    const QDBusObjectPath pathObj(pathStr);
    QString service;
    {
        const std::scoped_lock lock(m_sessionMutex);
        m_remoteDesktopSessionPath = pathObj;
        m_connectedRdSessionSignalPath = pathObj;
        service = m_portalService;
    }

    setPortalSignalConnected(
        true,
        service,
        pathStr,
        kSessionIface,
        QStringLiteral("Closed"),
        this,
        SLOT(handleRemoteDesktopSessionClosed())
    );

    requestSelectDevices();
}

void PortalManager::handleRdSessionStarted(const QVariantMap& results) {
    const uint devicesGranted = results.value(QStringLiteral("devices")).toUInt();
    if ((devicesGranted & kDeviceTypePointer) == 0U) {
        cleanupRdSession(true);
        setRdStateAndEmit(PortalState::Refused, QStringLiteral("Pointer permission not granted"));
        return;
    }

    // Single-use restore_token: rewrite immediately, or clear if portal did not reissue one
    if (results.contains(QStringLiteral("restore_token"))) {
        const QString newToken = results.value(QStringLiteral("restore_token")).toString();
        {
            const std::scoped_lock lock(m_sessionMutex);
            m_lastRestoreToken = newToken;
        }
        emit restoreTokenUpdated(newToken);
    } else {
        bool hadToken = false;
        {
            const std::scoped_lock lock(m_sessionMutex);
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

void PortalManager::handleRemoteDesktopResponse(uint responseCode, const QVariantMap& results) {
    cleanupPendingRdRequest(false);

    if (responseCode == kPortalResponseCancelled) {
        cleanupRdSession(true);
        setRdStateAndEmit(PortalState::Cancelled, QStringLiteral("Authorization cancelled by user"));
        return;
    }
    if (responseCode != kPortalResponseSuccess) {
        handleRdFailureResponse();
        return;
    }

    const PortalState currentState = state();
    if (currentState == PortalState::CreatingSession) {
        handleRdSessionCreated(results);
    } else if (currentState == PortalState::SelectingDevices) {
        requestStartRemoteDesktop();
    } else if (currentState == PortalState::Starting) {
        handleRdSessionStarted(results);
    }
}

void PortalManager::handleRemoteDesktopSessionClosed() {
    ++m_rdGeneration;
    cleanupPendingRdRequest(false);
    cleanupRdSession(false);

    {
        const std::scoped_lock lock(m_sessionMutex);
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
        portalService(),
        m_currentScRequestPath,
        kRequestIface,
        QStringLiteral("Response"),
        this,
        SLOT(handleGlobalShortcutsResponse(uint, QVariantMap))
    );
}

void PortalManager::cleanupPendingScRequest(bool closeOnPortal) {
    if (m_scTimeoutTimer != nullptr) {
        m_scTimeoutTimer->stop();
    }
    if (!m_currentScRequestPath.isEmpty()) {
        const QString service = portalService();
        setPortalSignalConnected(
            false,
            service,
            m_currentScRequestPath,
            kRequestIface,
            QStringLiteral("Response"),
            this,
            SLOT(handleGlobalShortcutsResponse(uint, QVariantMap))
        );
        if (closeOnPortal) {
            sendCloseCall(service, m_currentScRequestPath, kRequestIface);
        }
        m_currentScRequestPath.clear();
    }
    m_currentScRequestToken.clear();
}

void PortalManager::cleanupScSession(bool closeOnPortal) {
    QString sessionPath;
    QString signalPath;
    QString service;
    {
        const std::scoped_lock lock(m_sessionMutex);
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
        sendCloseCall(service, sessionPath, kSessionIface);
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

    const QDBusPendingReply<QDBusObjectPath> reply(*watcher);
    if (reply.isError()) {
        const QString errMsg = reply.error().message();
        cleanupPendingScRequest(false);
        cleanupScSession(true);
        emit shortcutsStateChanged(false, QStringLiteral("GlobalShortcuts portal error: %1").arg(errMsg));
        return;
    }

    const QString actualPath = reply.value().path();
    if (!actualPath.isEmpty() && actualPath != m_currentScRequestPath) {
        const QString service = portalService();
        setPortalSignalConnected(
            false,
            service,
            m_currentScRequestPath,
            kRequestIface,
            QStringLiteral("Response"),
            this,
            SLOT(handleGlobalShortcutsResponse(uint, QVariantMap))
        );
        m_currentScRequestPath = actualPath;
        setPortalSignalConnected(
            true,
            service,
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
        const std::scoped_lock lock(m_sessionMutex);
        if (!toggleTrigger.isEmpty()) {
            m_requestedToggleTrigger = toggleTrigger;
        }
        if (!stopTrigger.isEmpty()) {
            m_requestedStopTrigger = stopTrigger;
        }
    }

    ++m_scGeneration;
    cleanupPendingScRequest(true);
    cleanupScSession(true);

    subscribeScRequest(QStringLiteral("u_sc_cs"));

    QVariantMap options;
    options.insert(QStringLiteral("handle_token"), m_currentScRequestToken);
    options.insert(QStringLiteral("session_handle_token"), generateToken(QStringLiteral("s_sc")));

    QDBusMessage msg = QDBusMessage::createMethodCall(
        portalService(),
        QString::fromLatin1(kPortalPath),
        QString::fromLatin1(kGlobalShortcutsIface),
        QStringLiteral("CreateSession")
    );
    msg << options;

    const quint64 gen = m_scGeneration;
    const QString expectedPath = m_currentScRequestPath;
    m_scTimeoutTimer->start(m_nonInteractiveTimeoutMs.load(std::memory_order_relaxed));

    const QDBusPendingCall pending = QDBusConnection::sessionBus().asyncCall(msg);
    auto* watcher = new QDBusPendingCallWatcher(pending, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, expectedPath, gen] {
        handleScCallFinished(watcher, expectedPath, gen);
    });
}

QString PortalManager::formatTriggerForXdg(const QString& trigger) {
    if (trigger.isEmpty()) {
        return QStringLiteral("F6");
    }
    const QKeySequence seq(trigger);
    if (seq.isEmpty()) {
        return trigger;
    }

    const QKeyCombination comb = seq[0]; // NOLINT(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access) -- guarded by seq.isEmpty()
    const auto mods = comb.keyboardModifiers();
    const auto key = comb.key();

    QStringList parts;
    parts.reserve(5);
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
        const std::scoped_lock lock(m_sessionMutex);
        if (!toggleTrigger.isEmpty()) {
            m_requestedToggleTrigger = toggleTrigger;
        }
        if (!stopTrigger.isEmpty()) {
            m_requestedStopTrigger = stopTrigger;
        }
        reqToggle = m_requestedToggleTrigger;
        reqStop = m_requestedStopTrigger;
    }

    // 1. Unregister previously bound actions in KGlobalAccel to clear any stale Plasma state
    for (const auto& actionId : {QStringLiteral("toggle"), QStringLiteral("stop")}) {
        QDBusMessage unregMsg = QDBusMessage::createMethodCall(
            QStringLiteral("org.kde.kglobalaccel"),
            QStringLiteral("/kglobalaccel"),
            QStringLiteral("org.kde.KGlobalAccel"),
            QStringLiteral("unregister")
        );
        unregMsg << QStringLiteral("fr.perso.Autoclicker") << actionId;
        QDBusConnection::sessionBus().send(unregMsg);
    }

    // 2. Create fresh portal session and bind with updated triggers (cleans up old session)
    initGlobalShortcuts(reqToggle, reqStop);
}

void PortalManager::configureShortcuts() {
    QDBusObjectPath scSession;
    QString service;
    {
        const std::scoped_lock lock(m_sessionMutex);
        scSession = m_shortcutsSessionPath;
        service = m_portalService;
    }

    if (scSession.path().isEmpty()) {
        launchKdeShortcutsFallback();
        return;
    }

    QDBusMessage msg = QDBusMessage::createMethodCall(
        service,
        QString::fromLatin1(kPortalPath),
        QString::fromLatin1(kGlobalShortcutsIface),
        QStringLiteral("ConfigureShortcuts")
    );
    msg << QVariant::fromValue(scSession)
        << QStringLiteral("")
        << QVariantMap{};

    const QDBusPendingCall pending = QDBusConnection::sessionBus().asyncCall(msg);
    auto* watcher = new QDBusPendingCallWatcher(pending, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [watcher] {
        watcher->deleteLater();
        const QDBusPendingReply<> reply(*watcher);
        if (reply.isError()) {
            launchKdeShortcutsFallback();
        }
    });
}

void PortalManager::requestBindShortcuts() {
    subscribeScRequest(QStringLiteral("u_sc_bs"));

    QString reqToggle;
    QString reqStop;
    QDBusObjectPath scSession;
    QString service;
    {
        const std::scoped_lock lock(m_sessionMutex);
        reqToggle = m_requestedToggleTrigger;
        reqStop = m_requestedStopTrigger;
        scSession = m_shortcutsSessionPath;
        service = m_portalService;
    }

    const QList<PortalShortcut> shortcutsList{
        PortalShortcut{
            .id = QStringLiteral("toggle"),
            .options = QVariantMap{
                {QStringLiteral("description"), QStringLiteral("Start / Stop autoclicker")},
                {QStringLiteral("preferred_trigger"), formatTriggerForXdg(reqToggle)},
            },
        },
        PortalShortcut{
            .id = QStringLiteral("stop"),
            .options = QVariantMap{
                {QStringLiteral("description"), QStringLiteral("Emergency stop autoclicker")},
                {QStringLiteral("preferred_trigger"), formatTriggerForXdg(reqStop)},
            },
        },
    };

    QVariantMap options;
    options.insert(QStringLiteral("handle_token"), m_currentScRequestToken);

    QDBusMessage msg = QDBusMessage::createMethodCall(
        service,
        QString::fromLatin1(kPortalPath),
        QString::fromLatin1(kGlobalShortcutsIface),
        QStringLiteral("BindShortcuts")
    );
    msg << QVariant::fromValue(scSession)
        << QVariant::fromValue(shortcutsList)
        << QStringLiteral("")
        << options;

    const quint64 gen = m_scGeneration;
    const QString expectedPath = m_currentScRequestPath;
    m_scTimeoutTimer->start(m_interactiveTimeoutMs.load(std::memory_order_relaxed));

    const QDBusPendingCall pending = QDBusConnection::sessionBus().asyncCall(msg);
    auto* watcher = new QDBusPendingCallWatcher(pending, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, expectedPath, gen] {
        handleScCallFinished(watcher, expectedPath, gen);
    });
}

void PortalManager::handleScSessionCreated(const QVariantMap& results) {
    const QString pathStr = results.value(QStringLiteral("session_handle")).toString();
    if (pathStr.isEmpty() || !pathStr.startsWith(QLatin1Char('/'))) {
        cleanupScSession(true);
        emit shortcutsStateChanged(false, QStringLiteral("Invalid shortcuts session handle"));
        return;
    }

    const QDBusObjectPath pathObj(pathStr);
    QString service;
    {
        const std::scoped_lock lock(m_sessionMutex);
        m_shortcutsSessionPath = pathObj;
        m_connectedScSessionSignalPath = pathObj;
        service = m_portalService;
    }

    setPortalSignalConnected(
        true,
        service,
        pathStr,
        kSessionIface,
        QStringLiteral("Closed"),
        this,
        SLOT(handleShortcutsSessionClosed())
    );

    requestBindShortcuts();
}

void PortalManager::handleScShortcutsBound(const QVariantMap& results) {
    QString toggleEffective;
    QString stopEffective;
    QString service;
    {
        const std::scoped_lock lock(m_sessionMutex);
        toggleEffective = m_requestedToggleTrigger;
        stopEffective = m_requestedStopTrigger;
        service = m_portalService;
    }

    const QVariant scVal = results.value(QStringLiteral("shortcuts"));
    if (scVal.canConvert<QDBusArgument>()) {
        const auto arg = scVal.value<QDBusArgument>();
        QList<PortalShortcut> boundShortcuts;
        arg >> boundShortcuts;
        for (const auto& shortcut : boundShortcuts) {
            const QString trigger = shortcut.options.value(QStringLiteral("trigger_description")).toString();
            if (trigger.isEmpty()) {
                continue;
            }
            if (shortcut.id == QStringLiteral("toggle")) {
                toggleEffective = trigger;
            } else if (shortcut.id == QStringLiteral("stop")) {
                stopEffective = trigger;
            }
        }
    }

    const bool toggleValid = (toggleEffective != QStringLiteral("none") && !toggleEffective.isEmpty());
    const bool stopValid = (stopEffective != QStringLiteral("none") && !stopEffective.isEmpty());

    {
        const std::scoped_lock lock(m_sessionMutex);
        m_shortcutsActive = (toggleValid || stopValid);
        m_toggleShortcutDesc = toggleEffective;
        m_stopShortcutDesc = stopEffective;
    }

    // Connect to Activated signal once to prevent duplicate triggers across rebinds
    if (!m_shortcutSignalConnected) {
        const bool ok = setPortalSignalConnected(
            true,
            service,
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
        emit shortcutsStateChanged(false, QStringLiteral("No active shortcuts (set to 'none')"));
    }
}

void PortalManager::handleGlobalShortcutsResponse(uint responseCode, const QVariantMap& results) {
    cleanupPendingScRequest(false);

    if (responseCode != kPortalResponseSuccess) {
        cleanupScSession(true);
        emit shortcutsStateChanged(false, QStringLiteral("Shortcuts not granted or refused"));
        return;
    }

    if (results.contains(QStringLiteral("session_handle"))) {
        handleScSessionCreated(results);
    } else if (results.contains(QStringLiteral("shortcuts"))) {
        handleScShortcutsBound(results);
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
        const std::scoped_lock lock(m_sessionMutex);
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
        const std::scoped_lock lock(m_sessionMutex);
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
        << static_cast<uint32_t>(pressed ? 1U : 0U);

    return QDBusConnection::sessionBus().send(msg);
}

bool PortalManager::sendMotion(double dx, double dy) {
    QDBusObjectPath sessionPath;
    QString service;
    {
        const std::scoped_lock lock(m_sessionMutex);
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
        const std::scoped_lock lock(m_sessionMutex);
        m_state = PortalState::Closed;
        m_lastStatusMessage = QStringLiteral("Session closed");
    }

    cleanupRdSession(true);
    cleanupScSession(true);
}
