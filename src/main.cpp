#include <QApplication>
#include <QSocketNotifier>
#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <memory>
#include <sys/socket.h>
#include <unistd.h>
#include "ClickController.hpp"
#include "MainWindow.hpp"
#include "PortalManager.hpp"
#include "Settings.hpp"
#include "TrayController.hpp"

namespace {
constexpr std::array<int, 3> kHandledSignals{SIGINT, SIGTERM, SIGHUP};

static_assert(
    std::atomic<int>::is_always_lock_free,
    "std::atomic<int> must be lock-free for async-signal-safe handler access"
);

// Encapsulated accessor to avoid a mutable namespace-scope global variable while
// keeping lock-free async-signal-safe access from posixSignalHandler.
[[nodiscard]] std::atomic<int>& signalWriteFd() noexcept {
    static std::atomic<int> writeFd{-1};
    return writeFd;
}

void posixSignalHandler(int sig) noexcept {
    const int savedErrno = errno;
    const int fd = signalWriteFd().load(std::memory_order_relaxed);
    if (fd >= 0) {
        const auto sigByte = static_cast<char>(sig);
        [[maybe_unused]] const auto bytesWritten = ::write(fd, &sigByte, sizeof(sigByte));
    }
    errno = savedErrno;
}

class SignalChannel {
public:
    SignalChannel() {
        std::array<int, 2> fds{-1, -1};
        if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, fds.data()) != 0) {
            return;
        }

        const auto [writeFd, readFd] = fds;
        signalWriteFd().store(writeFd, std::memory_order_release);
        m_readFd = readFd;

        struct sigaction sa{};
        sa.sa_handler = posixSignalHandler;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_RESTART;

        for (const int sig : kHandledSignals) {
            ::sigaction(sig, &sa, nullptr);
        }
    }

    ~SignalChannel() {
        close();
    }

    SignalChannel(const SignalChannel&) = delete;
    SignalChannel& operator=(const SignalChannel&) = delete;
    SignalChannel(SignalChannel&&) = delete;
    SignalChannel& operator=(SignalChannel&&) = delete;

    [[nodiscard]] int readFd() const noexcept {
        return m_readFd;
    }

    void close() noexcept {
        // Restore default signal dispositions before closing the write FD so the
        // signal handler can never race with fd reuse during shutdown.
        struct sigaction defaultAction{};
        defaultAction.sa_handler = SIG_DFL;
        sigemptyset(&defaultAction.sa_mask);
        for (const int sig : kHandledSignals) {
            ::sigaction(sig, &defaultAction, nullptr);
        }

        const int writeFd = signalWriteFd().exchange(-1, std::memory_order_acq_rel);
        if (writeFd >= 0) {
            ::close(writeFd);
        }
        if (m_readFd >= 0) {
            ::close(m_readFd);
            m_readFd = -1;
        }
    }

private:
    int m_readFd{-1};
};

void configureApplicationIdentity() {
    // Application Identity for Wayland portals and KDE Plasma (DNS reverse format)
    QGuiApplication::setDesktopFileName(QStringLiteral("fr.perso.Autoclicker"));
    QCoreApplication::setApplicationName(QStringLiteral("WaylandAutoclicker"));
    QCoreApplication::setOrganizationName(QStringLiteral("Perso"));
    QCoreApplication::setOrganizationDomain(QStringLiteral("perso.fr"));
}
} // namespace

int main(int argc, char* argv[]) {
    configureApplicationIdentity();

    QApplication app(argc, argv);
    QApplication::setQuitOnLastWindowClosed(false);

    SignalChannel signalChannel;

    Settings settings;
    PortalManager portalManager;
    ClickController clickController(&portalManager);
    TrayController trayController;

    MainWindow mainWindow(&portalManager, &clickController, &settings, &trayController);
    mainWindow.show();
    trayController.show();

    std::unique_ptr<QSocketNotifier> signalNotifier;
    if (const int readFd = signalChannel.readFd(); readFd >= 0) {
        signalNotifier = std::make_unique<QSocketNotifier>(readFd, QSocketNotifier::Read);
        QObject::connect(signalNotifier.get(), &QSocketNotifier::activated, [&] {
            signalNotifier->setEnabled(false);
            char sigByte = 0;
            [[maybe_unused]] const auto bytesRead = ::read(readFd, &sigByte, sizeof(sigByte));

            clickController.stop(ClickController::StopReason::SignalTerminated);
            portalManager.closeSessions();
            settings.sync();
            QApplication::quit();
        });
    }

    QObject::connect(&app, &QCoreApplication::aboutToQuit, [&] {
        if (signalNotifier != nullptr) {
            signalNotifier->setEnabled(false);
        }
        clickController.stop(ClickController::StopReason::Manual);
        portalManager.closeSessions();
        settings.sync();
        signalChannel.close();
    });

    return QApplication::exec();
}
