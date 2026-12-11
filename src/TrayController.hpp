#pragma once

#include <QAction>
#include <QMenu>
#include <QObject>
#include <QSystemTrayIcon>
#include <memory>

class TrayController : public QObject {
    Q_OBJECT
    Q_DISABLE_COPY_MOVE(TrayController)

public:
    explicit TrayController(QObject* parent = nullptr);
    ~TrayController() override;

    void setRunning(bool running);
    void show();
    void hide();

signals:
    void toggleWindowRequested();
    void stopRequested();
    void quitRequested();

private:
    void updateIcon();

    QSystemTrayIcon* m_trayIcon{nullptr};
    std::unique_ptr<QMenu> m_menu;
    QAction* m_toggleAction{nullptr};
    QAction* m_stopAction{nullptr};
    QAction* m_quitAction{nullptr};
    bool m_running{false};
};
