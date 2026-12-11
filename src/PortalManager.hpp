#pragma once

#include <QObject>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QVariantMap>
#include <QString>
#include <QTimer>
#include <QDBusArgument>
#include <QDBusMetaType>
#include <atomic>
#include <memory>
#include <mutex>
#include "InputInjector.hpp"

struct PortalShortcut {
    QString id;
    QVariantMap options;
};
Q_DECLARE_METATYPE(PortalShortcut)

QDBusArgument &operator<<(QDBusArgument &argument, const PortalShortcut &shortcut);
const QDBusArgument &operator>>(const QDBusArgument &argument, PortalShortcut &shortcut);

class PortalManager : public QObject, public InputInjector {
    Q_OBJECT

public:
    enum class PortalState {
        Uninitialized,
        CreatingSession,
        SelectingDevices,
        Starting,
        Active,
        Refused,
        Cancelled,
        Closed,
        Error
    };
    Q_ENUM(PortalState)

    explicit PortalManager(QObject* parent = nullptr);
    ~PortalManager() override;

    // InputInjector interface implementation (thread-safe for worker thread)
    bool sendButton(uint32_t button, bool pressed) override;
    bool sendMotion(double dx, double dy) override;

    [[nodiscard]] PortalState state() const;
    [[nodiscard]] QString stateString() const;
    [[nodiscard]] QString lastStatusMessage() const;
    [[nodiscard]] bool hasActiveSession() const;
    [[nodiscard]] bool areShortcutsActive() const;
    [[nodiscard]] QString toggleShortcutDescription() const;
    [[nodiscard]] QString stopShortcutDescription() const;
    [[nodiscard]] QString remoteDesktopSessionPath() const;
    [[nodiscard]] QString shortcutsSessionPath() const;
    [[nodiscard]] QString lastRestoreToken() const;
    [[nodiscard]] QString requestedToggleTrigger() const;
    [[nodiscard]] QString requestedStopTrigger() const;

    void setRequestTimeoutsForTesting(int nonInteractiveMs, int interactiveMs);
    void setPortalServiceForTesting(const QString& serviceName);

    static QString formatTriggerForXdg(const QString& trigger);
    static QString generateToken(const QString& prefix);

public slots:
    void initRemoteDesktopSession(const QString& savedRestoreToken = QString{});
    void retryRemoteDesktopSession();
    void initGlobalShortcuts(
        const QString& toggleTrigger = QStringLiteral("F6"),
        const QString& stopTrigger = QStringLiteral("F7")
    );
    void rebindShortcuts(
        const QString& toggleTrigger,
        const QString& stopTrigger
    );
    void configureShortcuts();
    void closeSessions();

signals:
    void stateChanged(PortalManager::PortalState newState, const QString& message);
    void shortcutsStateChanged(bool active, const QString& details);
    void effectiveShortcutsUpdated(const QString& toggleKey, const QString& stopKey);
    void toggleShortcutTriggered();
    void stopShortcutTriggered();
    void restoreTokenUpdated(const QString& newToken);
    void sessionClosed();

private slots:
    void handleRemoteDesktopResponse(uint responseCode, const QVariantMap& results);
    void handleGlobalShortcutsResponse(uint responseCode, const QVariantMap& results);
    void handleShortcutActivated(
        const QDBusObjectPath& sessionHandle,
        const QString& actionId,
        qulonglong timestamp,
        const QVariantMap& options
    );
    void handleRemoteDesktopSessionClosed();
    void handleShortcutsSessionClosed();
    void onRdRequestTimeout();
    void onScRequestTimeout();

private:
    QString expectedRequestPath(const QString& token) const;
    void setRdStateAndEmit(PortalState newState, const QString& message);
    void startRemoteDesktopSessionInternal();

    void subscribeRdRequest(const QString& tokenPrefix);
    void cleanupPendingRdRequest(bool closeOnPortal);
    void cleanupRdSession(bool closeOnPortal, bool synchronous = false);
    void handleRdCallFinished(
        QDBusPendingCallWatcher* watcher,
        const QString& expectedPath,
        quint64 generation
    );

    void subscribeScRequest(const QString& tokenPrefix);
    void cleanupPendingScRequest(bool closeOnPortal);
    void cleanupScSession(bool closeOnPortal, bool synchronous = false);
    void handleScCallFinished(
        QDBusPendingCallWatcher* watcher,
        const QString& expectedPath,
        quint64 generation
    );

    void requestSelectDevices();
    void requestStartRemoteDesktop();
    void requestBindShortcuts();

    mutable std::mutex m_sessionMutex;
    QDBusObjectPath m_remoteDesktopSessionPath;
    QDBusObjectPath m_shortcutsSessionPath;
    QDBusObjectPath m_connectedRdSessionSignalPath;
    QDBusObjectPath m_connectedScSessionSignalPath;

    PortalState m_state{PortalState::Uninitialized};
    QString m_lastStatusMessage{QStringLiteral("Not initialized")};
    QString m_lastRestoreToken;
    bool m_retryWithoutToken{false};
    bool m_shortcutsActive{false};
    bool m_shortcutSignalConnected{false};
    QString m_requestedToggleTrigger{QStringLiteral("F6")};
    QString m_requestedStopTrigger{QStringLiteral("F7")};
    QString m_toggleShortcutDesc{QStringLiteral("Bascule (F6)")};
    QString m_stopShortcutDesc{QStringLiteral("Arrêt (F7)")};

    QString m_currentRdRequestToken;
    QString m_currentRdRequestPath;
    QString m_currentScRequestToken;
    QString m_currentScRequestPath;

    QTimer* m_rdTimeoutTimer{nullptr};
    QTimer* m_scTimeoutTimer{nullptr};
    QString m_portalService{QStringLiteral("org.freedesktop.portal.Desktop")};
    int m_nonInteractiveTimeoutMs{10000};
    int m_interactiveTimeoutMs{60000};
    quint64 m_rdGeneration{0};
    quint64 m_scGeneration{0};
};
