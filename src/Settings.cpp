#include "Settings.hpp"
#include "TimingPolicy.hpp"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <algorithm>
#include <limits>
#include <linux/input-event-codes.h>

namespace {
constexpr int kModeClick = 0;
constexpr int kModeMicroMovement = 1;

[[nodiscard]] int clampToNonNegativeInt(int64_t value) noexcept {
    return static_cast<int>(std::clamp<int64_t>(value, 0, std::numeric_limits<int>::max()));
}
} // namespace

Settings::Settings(QObject* parent)
    : QObject(parent),
      m_settings(QStringLiteral("Perso"), QStringLiteral("WaylandAutoclicker")) {
    ensureSecureFilePermissions();
}

std::chrono::milliseconds Settings::interval() const {
    const int val = m_settings.value(
        QStringLiteral("preferences/interval_ms"),
        static_cast<int>(TimingPolicy::DefaultInterval.count())
    ).toInt();
    return std::chrono::milliseconds{val};
}

void Settings::setInterval(std::chrono::milliseconds interval) {
    m_settings.setValue(QStringLiteral("preferences/interval_ms"), clampToNonNegativeInt(interval.count()));
}

std::chrono::milliseconds Settings::jitter() const {
    const int val = m_settings.value(
        QStringLiteral("preferences/jitter_ms"),
        static_cast<int>(TimingPolicy::DefaultJitter.count())
    ).toInt();
    return std::chrono::milliseconds{val};
}

void Settings::setJitter(std::chrono::milliseconds jitter) {
    m_settings.setValue(QStringLiteral("preferences/jitter_ms"), clampToNonNegativeInt(jitter.count()));
}

uint32_t Settings::mouseButton() const {
    const auto val = m_settings.value(QStringLiteral("preferences/mouse_button"), static_cast<uint>(BTN_LEFT)).toUInt();
    return val;
}

void Settings::setMouseButton(uint32_t button) {
    m_settings.setValue(QStringLiteral("preferences/mouse_button"), button);
}

ClickController::Mode Settings::mode() const {
    const int val = m_settings.value(QStringLiteral("preferences/mode"), kModeClick).toInt();
    return (val == kModeMicroMovement) ? ClickController::Mode::MicroMovement : ClickController::Mode::Click;
}

void Settings::setMode(ClickController::Mode mode) {
    m_settings.setValue(
        QStringLiteral("preferences/mode"),
        (mode == ClickController::Mode::MicroMovement) ? kModeMicroMovement : kModeClick
    );
}

std::chrono::seconds Settings::autoStopLimit() const {
    const int val = m_settings.value(
        QStringLiteral("preferences/auto_stop_sec"),
        static_cast<int>(TimingPolicy::DefaultAutoStop.count())
    ).toInt();
    return std::chrono::seconds{val};
}

void Settings::setAutoStopLimit(std::chrono::seconds limit) {
    m_settings.setValue(QStringLiteral("preferences/auto_stop_sec"), clampToNonNegativeInt(limit.count()));
}

std::chrono::seconds Settings::startCountdown() const {
    const int val = m_settings.value(
        QStringLiteral("preferences/countdown_sec"),
        static_cast<int>(TimingPolicy::DefaultCountdown.count())
    ).toInt();
    return std::chrono::seconds{val};
}

void Settings::setStartCountdown(std::chrono::seconds countdown) {
    m_settings.setValue(QStringLiteral("preferences/countdown_sec"), clampToNonNegativeInt(countdown.count()));
}

bool Settings::minimizeToTrayOnStart() const {
    return m_settings.value(QStringLiteral("preferences/minimize_to_tray"), false).toBool();
}

void Settings::setMinimizeToTrayOnStart(bool enable) {
    m_settings.setValue(QStringLiteral("preferences/minimize_to_tray"), enable);
}

QString Settings::toggleShortcut() const {
    return m_settings.value(QStringLiteral("shortcuts/toggle"), QStringLiteral("F6")).toString();
}

void Settings::setToggleShortcut(const QString& shortcut) {
    m_settings.setValue(QStringLiteral("shortcuts/toggle"), shortcut);
}

QString Settings::stopShortcut() const {
    return m_settings.value(QStringLiteral("shortcuts/stop"), QStringLiteral("F7")).toString();
}

void Settings::setStopShortcut(const QString& shortcut) {
    m_settings.setValue(QStringLiteral("shortcuts/stop"), shortcut);
}

QString Settings::restoreToken() const {
    return m_settings.value(QStringLiteral("portal/restore_token"), QString{}).toString();
}

void Settings::setRestoreToken(const QString& token) {
    m_settings.setValue(QStringLiteral("portal/restore_token"), token);
    ensureSecureFilePermissions();
}

void Settings::sync() {
    ensureSecureFilePermissions();
}

void Settings::ensureSecureFilePermissions() {
    m_settings.sync();
    const QString fileName = m_settings.fileName();
    if (!fileName.isEmpty()) {
        QFile file(fileName);
        if (file.exists()) {
            file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        }
        const QFileInfo info(fileName);
        const QDir dir = info.dir();
        if (dir.exists()) {
            QFile dirFile(dir.absolutePath());
            dirFile.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        }
    }
}
