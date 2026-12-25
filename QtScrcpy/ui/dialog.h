#ifndef DIALOG_H
#define DIALOG_H

#include <QWidget>
#include <QEvent>
#include <QPointer>
#include <QMessageBox>
#include <QMap>
#include <QMenu>
#include <QSet>
#include <QStringList>
#include <QSystemTrayIcon>
#include <QListWidget>
#include <QTimer>
#include <functional>


#include "adbprocess.h"
#include "../QtScrcpyCore/include/QtScrcpyCore.h"
#include "audio/audiooutput.h"
#include "presetconfigdialog.h"

namespace Ui
{
    class Widget;
}

class QYUVOpenGLWidget;
class QComboBox;
class QLineEdit;
class QCheckBox;
class QGroupBox;
class QPushButton;
class QSpinBox;
class QListWidget;
class QListWidgetItem;
class QProgressBar;
class QLabel;
class QPlainTextEdit;
class DeviceCloseButtonDelegate;
class Dialog : public QWidget
{
    Q_OBJECT

public:
    // adb server 健康状态：用于一键修复按钮的可用性判断
    enum AdbServerState
    {
        AdbStateUnknown = 0,  // 尚未检测
        AdbStateHealthy,      // 运行中，命令正常响应
        AdbStateHung,         // 假死：能执行但连不上局域网设备（No route to host）
        AdbStateNotRunning    // 未启动 / 找不到 adb
    };

    explicit Dialog(QWidget *parent = 0);
    ~Dialog();

    void outLog(const QString &log, bool newLine = true);
    bool filterLog(const QString &log);
    void getIPbyIp();
    // show the main window (e.g. when hidden in the tray) and give it focus
    void bringToFront();

private slots:
    void onDeviceConnected(bool success, const QString& serial, const QString& deviceName, const QSize& size);
    void onDeviceDisconnected(QString serial);

    void on_updateDevice_clicked();
    void on_startServerBtn_clicked();
    void on_stopServerBtn_clicked();
    void on_wirelessConnectBtn_clicked();
    void on_startAdbdBtn_clicked();
    void on_getIPBtn_clicked();
    void on_wirelessDisConnectBtn_clicked();
    void on_selectRecordPathBtn_clicked();
    void on_recordPathEdt_textChanged(const QString &arg1);
    void on_adbCommandBtn_clicked();
    void on_stopAdbBtn_clicked();
    void on_clearOut_clicked();
    void on_stopAllServerBtn_clicked();
    void on_refreshGameScriptBtn_clicked();
    void on_applyScriptBtn_clicked();
    void on_recordScreenCheck_clicked(bool checked);
    void on_usbConnectBtn_clicked();
    void on_wifiConnectBtn_clicked();
    void on_connectedPhoneList_itemDoubleClicked(QListWidgetItem *item);
    void on_updateNameBtn_clicked();
    void on_useSingleModeCheck_clicked();
    void on_serialBox_currentIndexChanged(const QString &arg1);

    void on_startAudioBtn_clicked();

    void on_stopAudioBtn_clicked();

    void on_installSndcpyBtn_clicked();

    void on_autoUpdatecheckBox_toggled(bool checked);
    void on_adbRepairBtn_clicked();

    void on_codecModeBox_currentIndexChanged(int index);
    void on_presetConfigBtn_clicked();

    void on_videoSourceBox_currentIndexChanged(int index);
    void on_refreshCameraBtn_clicked();

    void showIpEditMenu(const QPoint &pos);

private:
    bool checkAdbRun();
    // m_adb 的看门狗：adb 命令（尤其是 connect 到不可达地址）会挂起数十秒，
    // 期间 m_adb 一直被占用；超时后强制杀掉，避免整个 UI 被“wait for the end of
    // the current command to run”卡死。只对挂起的命令生效，正常命令会先结束。
    void executeAdb(const QString &serial, const QStringList &args, int timeoutMs = 15000);
    void onAdbWatchdogTimeout();
    void initUI();
    void updateBootConfig(bool toView = true);
    void execAdbCmd();
    void delayMs(int ms);
    QString getGameScript(const QString &fileName);
    void slotActivated(QSystemTrayIcon::ActivationReason reason);
    int findDeviceFromeSerialBox(bool wifi);
    quint32 getBitRate();
    const QString &getServerPath();
    void initAdvancedConfigUi(QWidget *parent);
    void loadAdvancedConfig();
    void saveAdvancedConfig();
    void openUserDirectory(const QString &path);
    void refreshApps();
    void updateVideoSourceUi();
    void initAdvancedDisplayUi();
    void updateAdvancedDisplayUi();

    // App management page: batch install APK files / batch uninstall device apps.
    void initAppManageUi(QWidget *parent);
    void refreshDeviceApps();
    void loadDeviceAppsForUser();
    void runShellCapture(const QString &serial, const QString &argument,
                         std::function<void(bool, const QString &)> done);
    void setAppManageBusy(bool busy);
    void loadApksIntoList(const QStringList &files);
    void startBatchInstall();
    void runNextInstall();
    void runInstallStage(const QString &apkFile, const QString &pkg, int stage);
    void finishInstallStep(bool success, const QString &apkFile, const QString &pkg, int stage,
                           const QString &output);
    void runUninstallForInstall();
    void runReinstallAfterUninstall();
    int currentUserId();
    void setApkItemStatus(const QString &file, const QString &text, const QString &color);
    void startBatchUninstall();
    void runNextUninstall();
    void uninstallPackageStep(const QString &pkg, int step);
    void setPkgItemStatus(const QString &pkg, const QString &text, const QString &color);
    QString apkPackageName(const QString &apkFile) const;
    QString findAaptPath() const;
    void logAppManage(const QString &text);
    void loadIpHistory();
    void saveIpHistory(const QString &ip);
    void loadPortHistory();
    void savePortHistory(const QString &port);

    // device list: per row "x" button to disconnect one adb device
    void initDeviceListUi();
    void appendDeviceItem(const QString &serial);
    void updateDeviceList(const QStringList &devices);
    QString deviceSerialFromItem(const QListWidgetItem *item) const;
    int deviceRowFromPos(const QPoint &pos, bool *overCloseButton) const;
    void setHoverCloseRow(int row);
    void removeDeviceFromList(const QString &serial);
    void disconnectDeviceBySerial(const QString &serial, int retry = 0);

    // history devices: reconnect persisted wireless serials on startup / auto refresh
    void autoConnectHistoryDevices(bool verbose = true);
    void startNextReconnect();
    void onReconnectResult(const QString &serial, bool success);

    // adb server health: probe, report state, and run the one-click repair
    void initAdbHealthUi();
    void checkAdbServerHealth();
    void updateAdbStatusUi(AdbServerState state, const QString &detail);
    void runAdbRepairStep();
    void finishAdbRepair(bool success);
    QStringList repairTargets() const;

    void showPortEditMenu(const QPoint &pos);
    void syncPresetLevelToUi();

protected:
    void closeEvent(QCloseEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    Ui::Widget *ui;
    qsc::AdbProcess m_adb;
    QSystemTrayIcon *m_hideIcon;
    QGroupBox *m_advancedDisplayGroup = nullptr;
    QComboBox *m_configLanguageBox = nullptr;
    QLineEdit *m_configTitleEdit = nullptr;
    QLineEdit *m_configPushPathEdit = nullptr;
    QSpinBox *m_configMaxFpsSpin = nullptr;
    QCheckBox *m_configRenderExpiredCheck = nullptr;
    QComboBox *m_configOpenGlBox = nullptr;
    QLineEdit *m_configServerPathEdit = nullptr;
    QLineEdit *m_configAdbPathEdit = nullptr;
    QLineEdit *m_configCodecOptionsEdit = nullptr;
    QLineEdit *m_configCodecNameEdit = nullptr;
    QComboBox *m_configLogLevelBox = nullptr;
    QComboBox *m_displayModeBox = nullptr;
    QLineEdit *m_displayIdEdit = nullptr;
    QLineEdit *m_newDisplayEdit = nullptr;
    QLineEdit *m_cropEdit = nullptr;
    QCheckBox *m_flexDisplayCheck = nullptr;
    QComboBox *m_displayImePolicyBox = nullptr;
    QCheckBox *m_vdSystemDecorationsCheck = nullptr;
    QCheckBox *m_vdDestroyContentCheck = nullptr;
    QCheckBox *m_keepActiveCheck = nullptr;
    QComboBox *m_startAppBox = nullptr;
    QPushButton *m_refreshAppsBtn = nullptr;

    // ---- App management page ----
    QComboBox *m_appTargetDeviceBox = nullptr; // install/uninstall target device (mirrors serialBox)
    void syncAppTargetDeviceBox();
    QListWidget *m_apkList = nullptr;          // pending APK files (checked = to install)
    QListWidget *m_deviceAppList = nullptr;    // device packages (checked = to uninstall)
    QPushButton *m_addApkBtn = nullptr;
    QPushButton *m_clearApkBtn = nullptr;
    QPushButton *m_installApkBtn = nullptr;
    QPushButton *m_refreshDeviceAppsBtn = nullptr;
    QPushButton *m_selectAllAppsBtn = nullptr;
    QPushButton *m_uninstallAppsBtn = nullptr;
    QComboBox *m_appTargetUserBox = nullptr;   // uninstall target user (multi-user devices)
    QLineEdit *m_appSearchEdit = nullptr;      // filter the package list by name
    void applyAppListFilter();
    void clearAppSearch();
    QProgressBar *m_appManageProgress = nullptr;
    QLabel *m_appManageStatus = nullptr;
    QPlainTextEdit *m_appManageLog = nullptr;
    bool m_appManageBusy = false;
    QString m_appManageSerial;                 // serial bound to the current batch operation
    QString m_lastSelectedSerial;              // last device chosen by the user, restored across device refreshes
    bool m_refreshingDeviceApps = false;
    bool m_userBoxUpdating = false;
    // batch install queue: one APK file at a time
    QList<QString> m_installQueue;
    int m_installDone = 0;
    int m_installOk = 0;
    int m_installFail = 0;
    // batch uninstall queue
    QList<QString> m_uninstallQueue;
    int m_uninstallDone = 0;
    int m_uninstallOk = 0;
    int m_uninstallFail = 0;
    QString m_uninstallCurrentPkg;
    QString m_uninstallInstallApk;             // for "uninstall then reinstall" flow
    int m_uninstallStep = 0;
    int m_uninstallUserId = 0;
    QMenu *m_menu;
    QAction *m_showWindow;
    QAction *m_quit;
    AudioOutput m_audioOutput;
    QTimer m_autoUpdatetimer;
    quint32 m_prevBitRate = 2000000;
    int m_prevMaxSizeIndex = 0;
    QPointer<PresetConfigDialog> m_presetDialog;

    // device list "x" close button
    DeviceCloseButtonDelegate *m_deviceDelegate = nullptr;
    int m_hoverCloseRow = -1;
    // serials whose itemList row must not react to double click (close button press)
    bool m_ignoreNextDoubleClick = false;

    // history device auto reconnect: try one address at a time through the shared adb
    QTimer m_reconnectTimer;
    QStringList m_reconnectQueue;
    QString m_reconnectSerial;
    QMap<QString, qint64> m_reconnectFailedAt;
    // 用户主动点“x”断开的地址，本次运行内不再自动重连（重启程序恢复）
    QSet<QString> m_reconnectSuppressed;

    QTimer m_adbWatchdog;

    AdbServerState m_adbState = AdbStateUnknown;
    int m_wirelessLostStreak = 0;   // 连续检测到"无线设备全丢"的次数，用于去抖
    QTimer m_adbHealthTimer;
    QProcess *m_repairProcess = nullptr;
    QStringList m_repairSteps;   // 待执行的修复命令（不含 adb 前缀）
    int m_repairIndex = 0;
    bool m_repairFailed = false;
};

#endif // DIALOG_H
