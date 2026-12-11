#pragma once

#include <QDBusAbstractAdaptor>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>
#include <functional>
#include <memory>
#include <vector>
#include "PortalManager.hpp"

class FakePortalCloseTarget : public QObject {
    Q_OBJECT
public:
    FakePortalCloseTarget(QString path, std::function<void(const QString&)> onClose, QObject* parent = nullptr)
        : QObject(parent), m_path(std::move(path)), m_onClose(std::move(onClose)) {}

    void triggerClose() {
        if (m_onClose) {
            m_onClose(m_path);
        }
    }

private:
    QString m_path;
    std::function<void(const QString&)> m_onClose;
};

class FakePortalRequestAdaptor : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.portal.Request")
public:
    explicit FakePortalRequestAdaptor(FakePortalCloseTarget* parent)
        : QDBusAbstractAdaptor(parent), m_target(parent) {}

public slots:
    void Close() {
        m_target->triggerClose();
    }

private:
    FakePortalCloseTarget* m_target;
};

class FakePortalSessionAdaptor : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.portal.Session")
public:
    explicit FakePortalSessionAdaptor(FakePortalCloseTarget* parent)
        : QDBusAbstractAdaptor(parent), m_target(parent) {}

public slots:
    void Close() {
        m_target->triggerClose();
    }

private:
    FakePortalCloseTarget* m_target;
};

class FakePortalDesktop;

class FakeRemoteDesktopAdaptor : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.portal.RemoteDesktop")
public:
    explicit FakeRemoteDesktopAdaptor(FakePortalDesktop* parent);

public slots:
    QDBusObjectPath CreateSession(const QVariantMap& options);
    QDBusObjectPath SelectDevices(const QDBusObjectPath& sessionHandle, const QVariantMap& options);
    QDBusObjectPath Start(const QDBusObjectPath& sessionHandle, const QString& parentWindow, const QVariantMap& options);
    void NotifyPointerButton(const QDBusObjectPath& sessionHandle, const QVariantMap& options, int32_t button, uint32_t state);
    void NotifyPointerMotionRelative(const QDBusObjectPath& sessionHandle, const QVariantMap& options, double dx, double dy);

private:
    FakePortalDesktop* m_owner;
};

class FakeGlobalShortcutsAdaptor : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.portal.GlobalShortcuts")
public:
    explicit FakeGlobalShortcutsAdaptor(FakePortalDesktop* parent);

public slots:
    QDBusObjectPath CreateSession(const QVariantMap& options);
    QDBusObjectPath BindShortcuts(
        const QDBusObjectPath& sessionHandle,
        const QList<PortalShortcut>& shortcuts,
        const QString& parentWindow,
        const QVariantMap& options
    );

private:
    FakePortalDesktop* m_owner;
};

class FakePortalDesktop : public QObject {
    Q_OBJECT
public:
    enum class CreateSessionBehavior {
        Succeed,
        Hang,
        MissingSessionHandle,
        EmptySessionHandle,
        InvalidSessionHandle,
        NonPredictedRequestPath
    };

    enum class SelectDevicesBehavior {
        Succeed,
        Hang,
        FailOnceThenSucceed,
        FailAlways
    };

    enum class StartBehavior {
        Hang,
        ApprovePointer,
        Cancel,
        RefuseNoPointer,
        RefuseMissingDevices,
        FailOnceThenApprove,
        FailAlways,
        NonPredictedRequestPath
    };

    enum class ShortcutsBehavior {
        ApproveConfigured,
        ApproveCustomTriggers,
        ApprovePartialNone,
        ApproveAllNone,
        RefuseBind,
        HangCreate,
        HangBind,
        EmptySessionHandle
    };

    explicit FakePortalDesktop(QObject* parent = nullptr)
        : QObject(parent) {
        qDBusRegisterMetaType<PortalShortcut>();
        qDBusRegisterMetaType<QList<PortalShortcut>>();
        new FakeRemoteDesktopAdaptor(this);
        new FakeGlobalShortcutsAdaptor(this);
    }

    ~FakePortalDesktop() override {
        unregisterAll();
    }

    bool registerOnSessionBus() {
        auto bus = QDBusConnection::sessionBus();
        if (!bus.isConnected()) {
            return false;
        }
        m_registeredDesktop = bus.registerObject(
            QStringLiteral("/org/freedesktop/portal/desktop"),
            this,
            QDBusConnection::ExportAdaptors
        );
        return m_registeredDesktop;
    }

    void unregisterAll() {
        auto bus = QDBusConnection::sessionBus();
        for (const QString& path : m_registeredPaths) {
            bus.unregisterObject(path);
        }
        m_registeredPaths.clear();
        m_closeTargets.clear();
        if (m_registeredDesktop) {
            bus.unregisterObject(QStringLiteral("/org/freedesktop/portal/desktop"));
            m_registeredDesktop = false;
        }
    }

    CreateSessionBehavior createSessionBehavior{CreateSessionBehavior::Succeed};
    SelectDevicesBehavior selectDevicesBehavior{SelectDevicesBehavior::Succeed};
    StartBehavior startBehavior{StartBehavior::ApprovePointer};
    ShortcutsBehavior shortcutsBehavior{ShortcutsBehavior::ApproveConfigured};

    int createSessionCount{0};
    int selectDevicesCount{0};
    int startCount{0};
    int scCreateSessionCount{0};
    int scBindShortcutsCount{0};

    int buttonCalls{0};
    int32_t lastButton{0};
    uint32_t lastButtonState{0};
    int motionCalls{0};
    double lastDx{0.0};
    double lastDy{0.0};

    int requestCloseCount{0};
    int sessionCloseCount{0};
    QStringList closedRequestPaths;
    QStringList closedSessionPaths;

    QString lastSessionPath;
    QString lastShortcutsSessionPath;
    QString lastRdRequestPath;
    QString lastScRequestPath;
    QVariantMap lastSelectDevicesOptions;
    QVariantMap lastStartOptions;
    QList<PortalShortcut> lastBoundShortcuts;

    QString nextRestoreToken;
    bool emitEmptyRestoreToken{false};
    QString customToggleTrigger{QStringLiteral("Ctrl+Alt+T")};
    QString customStopTrigger{QStringLiteral("Ctrl+Alt+S")};

    QDBusObjectPath handleRdCreateSession(const QVariantMap& options) {
        ++createSessionCount;
        const QString token = options.value(QStringLiteral("handle_token")).toString();
        const QString sessToken = options.value(QStringLiteral("session_handle_token")).toString();
        const QString reqPath = (createSessionBehavior == CreateSessionBehavior::NonPredictedRequestPath)
            ? QStringLiteral("/org/freedesktop/portal/desktop/request/custom_override/%1").arg(token)
            : buildRequestPath(token);
        lastRdRequestPath = reqPath;
        registerRequestObject(reqPath);

        if (createSessionBehavior == CreateSessionBehavior::Hang) {
            return QDBusObjectPath(reqPath);
        }

        lastSessionPath = QStringLiteral("/org/freedesktop/portal/desktop/session/test/%1").arg(sessToken);
        const auto behavior = createSessionBehavior;
        if (behavior == CreateSessionBehavior::Succeed ||
            behavior == CreateSessionBehavior::NonPredictedRequestPath) {
            registerSessionObject(lastSessionPath);
        }

        const QString sessionPathCopy = lastSessionPath;
        const int delayMs = (behavior == CreateSessionBehavior::NonPredictedRequestPath) ? 25 : 10;
        QTimer::singleShot(delayMs, this, [reqPath, behavior, sessionPathCopy] {
            if (behavior == CreateSessionBehavior::MissingSessionHandle) {
                emitRequestResponse(reqPath, 0u, {});
            } else if (behavior == CreateSessionBehavior::EmptySessionHandle) {
                emitRequestResponse(reqPath, 0u, {{QStringLiteral("session_handle"), QStringLiteral("")}});
            } else if (behavior == CreateSessionBehavior::InvalidSessionHandle) {
                emitRequestResponse(reqPath, 0u, {{QStringLiteral("session_handle"), QStringLiteral("not_a_valid_path")}});
            } else {
                emitRequestResponse(reqPath, 0u, {{QStringLiteral("session_handle"), sessionPathCopy}});
            }
        });
        return QDBusObjectPath(reqPath);
    }

    QDBusObjectPath handleRdSelectDevices(const QDBusObjectPath& sessionHandle, const QVariantMap& options) {
        Q_UNUSED(sessionHandle);
        ++selectDevicesCount;
        lastSelectDevicesOptions = options;
        const QString token = options.value(QStringLiteral("handle_token")).toString();
        const QString reqPath = buildRequestPath(token);
        lastRdRequestPath = reqPath;
        registerRequestObject(reqPath);

        if (selectDevicesBehavior == SelectDevicesBehavior::Hang) {
            return QDBusObjectPath(reqPath);
        }

        QTimer::singleShot(10, this, [this, reqPath] {
            if (selectDevicesBehavior == SelectDevicesBehavior::FailOnceThenSucceed) {
                selectDevicesBehavior = SelectDevicesBehavior::Succeed;
                emitRequestResponse(reqPath, 2u, {});
            } else if (selectDevicesBehavior == SelectDevicesBehavior::FailAlways) {
                emitRequestResponse(reqPath, 2u, {});
            } else {
                emitRequestResponse(reqPath, 0u, {});
            }
        });
        return QDBusObjectPath(reqPath);
    }

    QDBusObjectPath handleRdStart(const QDBusObjectPath& sessionHandle, const QString& parentWindow, const QVariantMap& options) {
        Q_UNUSED(sessionHandle);
        Q_UNUSED(parentWindow);
        ++startCount;
        lastStartOptions = options;
        const QString token = options.value(QStringLiteral("handle_token")).toString();
        const QString reqPath = (startBehavior == StartBehavior::NonPredictedRequestPath)
            ? QStringLiteral("/org/freedesktop/portal/desktop/request/custom_start/%1").arg(token)
            : buildRequestPath(token);
        lastRdRequestPath = reqPath;
        registerRequestObject(reqPath);

        if (startBehavior == StartBehavior::Hang) {
            return QDBusObjectPath(reqPath);
        }

        const int delayMs = (startBehavior == StartBehavior::NonPredictedRequestPath) ? 25 : 10;
        QTimer::singleShot(delayMs, this, [this, reqPath] {
            if (startBehavior == StartBehavior::ApprovePointer ||
                startBehavior == StartBehavior::NonPredictedRequestPath) {
                QVariantMap res{{QStringLiteral("devices"), 2u}};
                if (emitEmptyRestoreToken) {
                    res.insert(QStringLiteral("restore_token"), QStringLiteral(""));
                } else if (!nextRestoreToken.isEmpty()) {
                    res.insert(QStringLiteral("restore_token"), nextRestoreToken);
                }
                emitRequestResponse(reqPath, 0u, res);
            } else if (startBehavior == StartBehavior::Cancel) {
                emitRequestResponse(reqPath, 1u, {});
            } else if (startBehavior == StartBehavior::RefuseNoPointer) {
                emitRequestResponse(reqPath, 0u, {{QStringLiteral("devices"), 1u}});
            } else if (startBehavior == StartBehavior::RefuseMissingDevices) {
                emitRequestResponse(reqPath, 0u, {});
            } else if (startBehavior == StartBehavior::FailOnceThenApprove) {
                startBehavior = StartBehavior::ApprovePointer;
                emitRequestResponse(reqPath, 2u, {});
            } else if (startBehavior == StartBehavior::FailAlways) {
                emitRequestResponse(reqPath, 2u, {});
            }
        });
        return QDBusObjectPath(reqPath);
    }

    void handleNotifyPointerButton(const QDBusObjectPath& sessionHandle, const QVariantMap& options, int32_t button, uint32_t state) {
        Q_UNUSED(sessionHandle);
        Q_UNUSED(options);
        ++buttonCalls;
        lastButton = button;
        lastButtonState = state;
    }

    void handleNotifyPointerMotionRelative(const QDBusObjectPath& sessionHandle, const QVariantMap& options, double dx, double dy) {
        Q_UNUSED(sessionHandle);
        Q_UNUSED(options);
        ++motionCalls;
        lastDx = dx;
        lastDy = dy;
    }

    QDBusObjectPath handleScCreateSession(const QVariantMap& options) {
        ++scCreateSessionCount;
        const QString token = options.value(QStringLiteral("handle_token")).toString();
        const QString sessToken = options.value(QStringLiteral("session_handle_token")).toString();
        const QString reqPath = buildRequestPath(token);
        lastScRequestPath = reqPath;
        registerRequestObject(reqPath);

        if (shortcutsBehavior == ShortcutsBehavior::HangCreate) {
            return QDBusObjectPath(reqPath);
        }

        lastShortcutsSessionPath = QStringLiteral("/org/freedesktop/portal/desktop/session/sc_test/%1").arg(sessToken);
        const auto behavior = shortcutsBehavior;
        if (behavior != ShortcutsBehavior::EmptySessionHandle) {
            registerSessionObject(lastShortcutsSessionPath);
        }

        const QString scPathCopy = lastShortcutsSessionPath;
        QTimer::singleShot(10, this, [reqPath, behavior, scPathCopy] {
            if (behavior == ShortcutsBehavior::EmptySessionHandle) {
                emitRequestResponse(reqPath, 0u, {{QStringLiteral("session_handle"), QStringLiteral("")}});
            } else {
                emitRequestResponse(reqPath, 0u, {{QStringLiteral("session_handle"), scPathCopy}});
            }
        });
        return QDBusObjectPath(reqPath);
    }

    QDBusObjectPath handleScBindShortcuts(
        const QDBusObjectPath& sessionHandle,
        const QList<PortalShortcut>& shortcuts,
        const QString& parentWindow,
        const QVariantMap& options
    ) {
        Q_UNUSED(sessionHandle);
        Q_UNUSED(parentWindow);
        ++scBindShortcutsCount;
        lastBoundShortcuts = shortcuts;
        const QString token = options.value(QStringLiteral("handle_token")).toString();
        const QString reqPath = buildRequestPath(token);
        lastScRequestPath = reqPath;
        registerRequestObject(reqPath);

        if (shortcutsBehavior == ShortcutsBehavior::HangBind) {
            return QDBusObjectPath(reqPath);
        }

        QTimer::singleShot(10, this, [this, reqPath, shortcuts] {
            if (shortcutsBehavior == ShortcutsBehavior::RefuseBind) {
                emitRequestResponse(reqPath, 1u, {});
                return;
            }

            QList<PortalShortcut> bound;
            if (shortcutsBehavior == ShortcutsBehavior::ApproveConfigured) {
                for (const auto& sc : shortcuts) {
                    bound.append(PortalShortcut{
                        sc.id,
                        QVariantMap{{QStringLiteral("trigger_description"), sc.options.value(QStringLiteral("preferred_trigger")).toString()}}
                    });
                }
            } else if (shortcutsBehavior == ShortcutsBehavior::ApproveCustomTriggers) {
                bound.append(PortalShortcut{
                    QStringLiteral("toggle"),
                    QVariantMap{{QStringLiteral("trigger_description"), customToggleTrigger}}
                });
                bound.append(PortalShortcut{
                    QStringLiteral("stop"),
                    QVariantMap{{QStringLiteral("trigger_description"), customStopTrigger}}
                });
            } else if (shortcutsBehavior == ShortcutsBehavior::ApprovePartialNone) {
                bound.append(PortalShortcut{
                    QStringLiteral("toggle"),
                    QVariantMap{{QStringLiteral("trigger_description"), QStringLiteral("F6")}}
                });
                bound.append(PortalShortcut{
                    QStringLiteral("stop"),
                    QVariantMap{{QStringLiteral("trigger_description"), QStringLiteral("none")}}
                });
            } else if (shortcutsBehavior == ShortcutsBehavior::ApproveAllNone) {
                bound.append(PortalShortcut{
                    QStringLiteral("toggle"),
                    QVariantMap{{QStringLiteral("trigger_description"), QStringLiteral("none")}}
                });
                bound.append(PortalShortcut{
                    QStringLiteral("stop"),
                    QVariantMap{{QStringLiteral("trigger_description"), QStringLiteral("none")}}
                });
            }

            emitRequestResponse(reqPath, 0u, {{QStringLiteral("shortcuts"), QVariant::fromValue(bound)}});
        });
        return QDBusObjectPath(reqPath);
    }

    void emitSessionClosed(const QString& sessionPathOverride = QString{}) const {
        const QString path = sessionPathOverride.isEmpty() ? lastSessionPath : sessionPathOverride;
        if (path.isEmpty()) return;
        QDBusMessage sig = QDBusMessage::createSignal(
            path,
            QStringLiteral("org.freedesktop.portal.Session"),
            QStringLiteral("Closed")
        );
        sig << QVariantMap{};
        QDBusConnection::sessionBus().send(sig);
    }

    void emitShortcutsSessionClosed(const QString& sessionPathOverride = QString{}) const {
        const QString path = sessionPathOverride.isEmpty() ? lastShortcutsSessionPath : sessionPathOverride;
        if (path.isEmpty()) return;
        QDBusMessage sig = QDBusMessage::createSignal(
            path,
            QStringLiteral("org.freedesktop.portal.Session"),
            QStringLiteral("Closed")
        );
        sig << QVariantMap{};
        QDBusConnection::sessionBus().send(sig);
    }

    void emitShortcutActivated(const QString& actionId, const QString& sessionPathOverride = QString{}) const {
        const QString path = sessionPathOverride.isEmpty() ? lastShortcutsSessionPath : sessionPathOverride;
        QDBusMessage sig = QDBusMessage::createSignal(
            QStringLiteral("/org/freedesktop/portal/desktop"),
            QStringLiteral("org.freedesktop.portal.GlobalShortcuts"),
            QStringLiteral("Activated")
        );
        sig << QVariant::fromValue(QDBusObjectPath(path))
            << actionId
            << static_cast<qulonglong>(12345)
            << QVariantMap{};
        QDBusConnection::sessionBus().send(sig);
    }

    static void emitRequestResponse(const QString& reqPath, uint code, const QVariantMap& results) {
        QDBusMessage sig = QDBusMessage::createSignal(
            reqPath,
            QStringLiteral("org.freedesktop.portal.Request"),
            QStringLiteral("Response")
        );
        sig << code << results;
        QDBusConnection::sessionBus().send(sig);
    }

private:
    void registerRequestObject(const QString& reqPath) {
        if (m_registeredPaths.contains(reqPath)) {
            return;
        }
        auto target = std::make_unique<FakePortalCloseTarget>(reqPath, [this](const QString& p) {
            ++requestCloseCount;
            closedRequestPaths.append(p);
        });
        new FakePortalRequestAdaptor(target.get());
        if (QDBusConnection::sessionBus().registerObject(reqPath, target.get(), QDBusConnection::ExportAdaptors)) {
            m_registeredPaths.append(reqPath);
            m_closeTargets.push_back(std::move(target));
        }
    }

    void registerSessionObject(const QString& sessionPath) {
        if (m_registeredPaths.contains(sessionPath)) {
            return;
        }
        auto target = std::make_unique<FakePortalCloseTarget>(sessionPath, [this](const QString& p) {
            ++sessionCloseCount;
            closedSessionPaths.append(p);
        });
        new FakePortalSessionAdaptor(target.get());
        if (QDBusConnection::sessionBus().registerObject(sessionPath, target.get(), QDBusConnection::ExportAdaptors)) {
            m_registeredPaths.append(sessionPath);
            m_closeTargets.push_back(std::move(target));
        }
    }

    static QString buildRequestPath(const QString& token) {
        QString sender = QDBusConnection::sessionBus().baseService();
        if (sender.startsWith(QLatin1Char(':'))) sender.remove(0, 1);
        sender.replace(QLatin1Char('.'), QLatin1Char('_'));
        return QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2").arg(sender, token);
    }

    bool m_registeredDesktop{false};
    QStringList m_registeredPaths;
    std::vector<std::unique_ptr<FakePortalCloseTarget>> m_closeTargets;
};

inline FakeRemoteDesktopAdaptor::FakeRemoteDesktopAdaptor(FakePortalDesktop* parent)
    : QDBusAbstractAdaptor(parent), m_owner(parent) {}

inline QDBusObjectPath FakeRemoteDesktopAdaptor::CreateSession(const QVariantMap& options) {
    return m_owner->handleRdCreateSession(options);
}

inline QDBusObjectPath FakeRemoteDesktopAdaptor::SelectDevices(const QDBusObjectPath& sessionHandle, const QVariantMap& options) {
    return m_owner->handleRdSelectDevices(sessionHandle, options);
}

inline QDBusObjectPath FakeRemoteDesktopAdaptor::Start(const QDBusObjectPath& sessionHandle, const QString& parentWindow, const QVariantMap& options) {
    return m_owner->handleRdStart(sessionHandle, parentWindow, options);
}

inline void FakeRemoteDesktopAdaptor::NotifyPointerButton(const QDBusObjectPath& sessionHandle, const QVariantMap& options, int32_t button, uint32_t state) {
    m_owner->handleNotifyPointerButton(sessionHandle, options, button, state);
}

inline void FakeRemoteDesktopAdaptor::NotifyPointerMotionRelative(const QDBusObjectPath& sessionHandle, const QVariantMap& options, double dx, double dy) {
    m_owner->handleNotifyPointerMotionRelative(sessionHandle, options, dx, dy);
}

inline FakeGlobalShortcutsAdaptor::FakeGlobalShortcutsAdaptor(FakePortalDesktop* parent)
    : QDBusAbstractAdaptor(parent), m_owner(parent) {}

inline QDBusObjectPath FakeGlobalShortcutsAdaptor::CreateSession(const QVariantMap& options) {
    return m_owner->handleScCreateSession(options);
}

inline QDBusObjectPath FakeGlobalShortcutsAdaptor::BindShortcuts(
    const QDBusObjectPath& sessionHandle,
    const QList<PortalShortcut>& shortcuts,
    const QString& parentWindow,
    const QVariantMap& options
) {
    return m_owner->handleScBindShortcuts(sessionHandle, shortcuts, parentWindow, options);
}
