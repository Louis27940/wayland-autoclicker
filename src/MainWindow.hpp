#pragma once

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QGroupBox>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QMainWindow>
#include <QPushButton>
#include <QSpinBox>
#include "ClickController.hpp"
#include "PortalManager.hpp"
#include "Settings.hpp"
#include "TrayController.hpp"

class DebugDialog;
class QHBoxLayout;

class MainWindow : public QMainWindow {
    Q_OBJECT
    Q_DISABLE_COPY_MOVE(MainWindow)

public:
    MainWindow(
        PortalManager* portalManager,
        ClickController* clickController,
        Settings* settings,
        TrayController* trayController,
        QWidget* parent = nullptr
    );
    ~MainWindow() override;

    bool eventFilter(QObject* watched, QEvent* event) override;

protected:
    void closeEvent(QCloseEvent* event) override;

private slots:
    void onIntervalSpinBoxChanged();
    void onOptionChanged();
    void onStartClicked();
    void onStopClicked();
    void onAuthorizeWaylandClicked();
    void onApplyShortcutsClicked();
    void onToggleShortcutChanged(const QKeySequence& seq);
    void onStopShortcutChanged(const QKeySequence& seq);
    void onToggleEditingFinished();
    void onStopEditingFinished();

    void onPortalStateChanged(PortalManager::PortalState state, const QString& message);
    void onShortcutsStateChanged(bool active, const QString& details);
    void onEffectiveShortcutsUpdated(const QString& toggleKey, const QString& stopKey);
    void onRunStarted();
    void onRunFinished(ClickController::StopReason reason);
    void onCountdownTick(int remaining);
    void onAutoStopTick(int remaining);
    void onInjectionError(const QString& error);
    void onShowDebugInfoClicked();

private:
    void setupUi();
    QGroupBox* createIntervalGroup();
    QHBoxLayout* createOptionsRow();
    QGroupBox* createShortcutsGroup();
    QHBoxLayout* createActionButtonsLayout();
    QGroupBox* createStatusGroup();
    void connectUiSignals();
    void connectBackendSignals();

    void loadSettings();
    void saveSettings();
    void updateJitterMax();
    void updatePortalStatusUi(PortalManager::PortalState state, const QString& message);
    [[nodiscard]] std::chrono::milliseconds calculateTotalInterval() const;
    void setSpinBoxesFromInterval(std::chrono::milliseconds interval);

    void validateShortcutInputs();
    QString m_lastValidToggle{QStringLiteral("F6")};
    QString m_lastValidStop{QStringLiteral("F7")};

    PortalManager* m_portalManager{nullptr};
    ClickController* m_clickController{nullptr};
    Settings* m_settings{nullptr};
    TrayController* m_trayController{nullptr};

    // UI Widgets - Interval
    QSpinBox* m_hoursSpinBox{nullptr};
    QSpinBox* m_minutesSpinBox{nullptr};
    QSpinBox* m_secondsSpinBox{nullptr};
    QSpinBox* m_msecsSpinBox{nullptr};

    // UI Widgets - Options
    QComboBox* m_mouseButtonCombo{nullptr};
    QComboBox* m_modeCombo{nullptr};
    QSpinBox* m_jitterSpinBox{nullptr};

    // UI Widgets - More Options / Safety
    QSpinBox* m_autoStopSpinBox{nullptr};
    QSpinBox* m_countdownSpinBox{nullptr};
    QCheckBox* m_minimizeTrayCheck{nullptr};

    // UI Widgets - Shortcuts
    QKeySequenceEdit* m_toggleShortcutEdit{nullptr};
    QKeySequenceEdit* m_stopShortcutEdit{nullptr};
    QPushButton* m_applyShortcutsButton{nullptr};
    QPushButton* m_configureShortcutsButton{nullptr};

    struct ShortcutValidation {
        bool valid{false};
        QString reason;
    };

    [[nodiscard]] static ShortcutValidation validateGlobalSequence(const QKeySequence& seq);

    // UI Widgets - Actions
    QPushButton* m_startButton{nullptr};
    QPushButton* m_stopButton{nullptr};

    // UI Widgets - Status Footer
    QLabel* m_runStatusLabel{nullptr};
    QLabel* m_portalStatusLabel{nullptr};
    QPushButton* m_authorizeButton{nullptr};
    QPushButton* m_debugInfoButton{nullptr};
    DebugDialog* m_debugDialog{nullptr};
};
