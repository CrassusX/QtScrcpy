#include <QDebug>
#include <QAbstractItemView>
#include <QApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QCheckBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFrame>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QComboBox>
#include <QCursor>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QProcess>
#include <QPushButton>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSizePolicy>
#include <QScreen>
#include <QScrollArea>
#include <QSet>
#include <QStandardPaths>
#include <QStyledItemDelegate>
#include <QSpinBox>
#include <QTabWidget>
#include <QTime>
#include <QToolTip>
#include <QTimer>
#include <QVBoxLayout>
#include <QUrl>
#include <QPlainTextEdit>
#include <QProgressBar>

#include "appcommands.h"
#include "config.h"
#include "dialog.h"
#include "ui_dialog.h"
#include "videoform.h"
#include "../groupcontroller/groupcontroller.h"

#ifdef Q_OS_WIN32
#include "../util/winutils.h"
#endif

QString s_keyMapPath = "";
QString s_defaultKeyMapPath = "";

namespace {
class ComboBoxItemDelegate final : public QStyledItemDelegate
{
public:
    explicit ComboBoxItemDelegate(QObject *parent = nullptr) : QStyledItemDelegate(parent) {}

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QSize hint = QStyledItemDelegate::sizeHint(option, index);
        hint.setHeight(qMax(hint.height(), 30));
        return hint;
    }
};

// 设备列表每行右侧“x”按钮的尺寸与边距，绘制和命中测试共用同一套几何
const int kCloseButtonSize = 18;
const int kCloseButtonMargin = 6;

// 自动重连历史设备的冷却时间，避免对不可达地址每 5 秒重试一次
const qint64 kReconnectCooldownMs = 30000;

// 每一行右侧“x”按钮在行矩形内的位置
QRect closeButtonRect(const QRect &itemRect)
{
    return QRect(itemRect.right() - kCloseButtonMargin - kCloseButtonSize + 1,
                 itemRect.center().y() - kCloseButtonSize / 2,
                 kCloseButtonSize,
                 kCloseButtonSize);
}

// 无线设备序列号形如 "192.168.0.2:5555"，USB 设备则只有序列号，没有冒号端口
// 解析出实际使用的 adb 可执行文件，与 AdbProcessImpl::getAdbPath() 保持同一优先级：
// 环境变量 → config.ini 的 AdbPath → 程序目录下的 adb
QString resolveAdbPath()
{
    QStringList potentialPaths;
    potentialPaths << QString::fromLocal8Bit(qgetenv("QTSCRCPY_ADB_PATH"))
                   << Config::getInstance().getAdbPath()
#ifdef Q_OS_WIN32
                   << QCoreApplication::applicationDirPath() + "/adb.exe";
#else
                   << QCoreApplication::applicationDirPath() + "/adb";
#endif

    for (const QString &path : potentialPaths) {
        QFileInfo fileInfo(path);
        if (!path.isEmpty() && fileInfo.isFile()) {
            return path;
        }
    }
    return QString();
}

bool isWirelessSerial(const QString &serial)
{
    const int sep = serial.indexOf(':');
    if (sep <= 0 || sep != serial.lastIndexOf(':')) {
        return false;
    }

    const QString port = serial.mid(sep + 1);
    if (port.isEmpty() || port.size() > 5) {
        return false;
    }
    for (const QChar c : port) {
        if (!c.isDigit()) {
            return false;
        }
    }

    const QStringList parts = serial.left(sep).split('.');
    if (parts.size() != 4) {
        return false;
    }
    for (const QString &part : parts) {
        bool ok = false;
        const int value = part.toInt(&ok);
        if (!ok || value < 0 || value > 255) {
            return false;
        }
    }

    return true;
}
} // namespace

// 设备列表委托：按原有样式绘制行内容，并在右侧额外画一个“x”按钮。
// 只负责绘制，点击与悬停状态由 Dialog 监听 viewport 事件处理，避免依赖
// 不同 Qt 版本下 editorEvent 的分发差异。
class DeviceCloseButtonDelegate : public QStyledItemDelegate
{
public:
    explicit DeviceCloseButtonDelegate(QObject *parent = nullptr) : QStyledItemDelegate(parent) {}

    void setHoverRow(int row)
    {
        m_hoverRow = row;
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QStyleOptionViewItem opt = option;
        initStyleOption(&opt, index);

        // 右侧留出按钮区域，设备名过长时省略显示，避免压在按钮上
        const int reserved = kCloseButtonSize + kCloseButtonMargin * 2;
        opt.text = opt.fontMetrics.elidedText(opt.text, Qt::ElideRight, qMax(0, option.rect.width() - reserved));

        QStyle *style = opt.widget ? opt.widget->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, opt.widget);

        const QRect btnRect = closeButtonRect(option.rect);
        const bool hovered = index.row() == m_hoverRow;

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setPen(QPen(QColor(hovered ? "#0078d4" : "#3f3f3f")));
        painter->setBrush(QBrush(QColor(hovered ? "#0078d4" : "#2d2d2d")));
        painter->drawRoundedRect(btnRect, 4, 4);
        painter->setFont(opt.font);
        painter->setPen(QColor(hovered ? "#ffffff" : "#b4b4b4"));
        painter->drawText(btnRect, Qt::AlignCenter, QString(QChar(0x00D7)));
        painter->restore();
    }

private:
    int m_hoverRow = -1;
};

const QString &getKeyMapPath()
{
    if (s_keyMapPath.isEmpty()) {
        s_keyMapPath = QString::fromLocal8Bit(qgetenv("QTSCRCPY_KEYMAP_PATH"));
        if (s_keyMapPath.isEmpty()) {
            s_keyMapPath = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/keymap";
        }
        if (!QDir().mkpath(s_keyMapPath)) {
            qWarning() << "Failed to create keymap directory:" << s_keyMapPath;
        }
    }
    return s_keyMapPath;
}

const QString &getDefaultKeyMapPath()
{
    if (s_defaultKeyMapPath.isEmpty()) {
        s_defaultKeyMapPath = QString::fromLocal8Bit(qgetenv("QTSCRCPY_DEFAULT_KEYMAP_PATH"));
        if (s_defaultKeyMapPath.isEmpty()) {
            s_defaultKeyMapPath = QCoreApplication::applicationDirPath() + "/keymap";
        }
    }
    return s_defaultKeyMapPath;
}

void initializeKeyMapDirectory()
{
    const QDir defaultDir(getDefaultKeyMapPath());
    const QDir userDir(getKeyMapPath());
    if (!defaultDir.exists() || !userDir.exists()) {
        return;
    }

    const QFileInfoList defaults = defaultDir.entryInfoList(QStringList() << "*.json", QDir::Files);
    for (const QFileInfo &fileInfo : defaults) {
        const QString userFile = userDir.filePath(fileInfo.fileName());
        if (!QFileInfo::exists(userFile) && !QFile::copy(fileInfo.filePath(), userFile)) {
            qWarning() << "Failed to copy default keymap to:" << userFile;
        }
    }
}

Dialog::Dialog(QWidget *parent) : QWidget(parent), ui(new Ui::Widget)
{
    ui->setupUi(this);
    initializeKeyMapDirectory();
    initUI();

    updateBootConfig(true);

    // Intel Mac 上如果配置文件遗留 decodeMode=1，强制重置为 0
    // （VideoToolbox 选项在 initUI() 中已被移除）
#if defined(Q_OS_MACOS) && !defined(__arm64__)
    if (ui->decodeModeBox->currentIndex() != 0) {
        ui->decodeModeBox->setCurrentIndex(0);
    }
#endif

    on_useSingleModeCheck_clicked();
    if (QScreen *screen = QGuiApplication::primaryScreen()) {
        const QRect availableGeometry = screen->availableGeometry();
        move(availableGeometry.x() + (availableGeometry.width() - width()) / 2,
             availableGeometry.y() + (availableGeometry.height() - height()) / 2);
    }
    on_updateDevice_clicked();

    connect(&m_autoUpdatetimer, &QTimer::timeout, this, [this]() {
        on_updateDevice_clicked();
        // 自动刷新时顺带补连历史设备（失败过的地址有冷却，不会每 5 秒骚扰一次）
        autoConnectHistoryDevices(false);
    });

    if (ui->autoUpdatecheckBox->isChecked()) {
        m_autoUpdatetimer.start(5000);
    }

    connect(&m_adb, &qsc::AdbProcess::adbProcessResult, this, [this](qsc::AdbProcess::ADB_EXEC_RESULT processResult) {
        QString log = "";
        bool newLine = true;
        QStringList args = m_adb.arguments();

        // 命令结束（正常或出错）后停掉看门狗，避免它在下一条命令期间误杀
        if (processResult != qsc::AdbProcess::AER_SUCCESS_START) {
            m_adbWatchdog.stop();
        }

        switch (processResult) {
        case qsc::AdbProcess::AER_ERROR_START:
            break;
        case qsc::AdbProcess::AER_SUCCESS_START:
            log = "adb run";
            newLine = false;
            break;
        case qsc::AdbProcess::AER_ERROR_EXEC:
            //log = m_adb.getErrorOut();
            if (args.contains("ifconfig") && args.contains("wlan0")) {
                getIPbyIp();
            } else if (args.contains("connect")) {
                // adb connect 到不可达地址时以非零码退出
                QString serial = args.isEmpty() ? QString() : args.last();
                onReconnectResult(serial, false);
            }
            break;
        case qsc::AdbProcess::AER_ERROR_MISSING_BINARY:
            log = "adb not found";
            break;
        case qsc::AdbProcess::AER_SUCCESS_EXEC:
            //log = m_adb.getStdOut();
            if (args.contains("devices")) {
                updateDeviceList(m_adb.getDevicesSerialFromStdOut());
            } else if (args.contains("disconnect")) {
                // "adb disconnect <serial>" 的序列号是最后一个参数
                QString serial = args.isEmpty() ? QString() : args.last();
                removeDeviceFromList(serial);
                // 用户主动断开：从历史里永久移除，避免自动刷新/下次启动又重连回来
                Config::getInstance().removeDeviceHistory(serial);
                m_reconnectSuppressed.insert(serial);
                m_reconnectQueue.removeAll(serial);
                outLog("disconnected: " + serial, false);
                // 断开后刷新一次，让列表与 adb 的真实状态对齐
                QTimer::singleShot(300, this, &Dialog::on_updateDevice_clicked);
            } else if (args.contains("connect")) {
                // adb connect 即使失败也常返回 0，真正结果要看输出里的 "connected to"
                QString serial = args.isEmpty() ? QString() : args.last();
                const QString stdOut = m_adb.getStdOut();
                const bool success = stdOut.contains("connected to", Qt::CaseInsensitive)
                        && !stdOut.contains("failed", Qt::CaseInsensitive);
                onReconnectResult(serial, success);
            } else if (args.contains("show") && args.contains("wlan0")) {
                QString ip = m_adb.getDeviceIPFromStdOut();
                if (ip.isEmpty()) {
                    log = "ip not find, connect to wifi?";
                    break;
                }
                ui->deviceIpEdt->setEditText(ip);
            } else if (args.contains("ifconfig") && args.contains("wlan0")) {
                QString ip = m_adb.getDeviceIPFromStdOut();
                if (ip.isEmpty()) {
                    log = "ip not find, connect to wifi?";
                    break;
                }
                ui->deviceIpEdt->setEditText(ip);
            } else if (args.contains("ip -o a")) {
                QString ip = m_adb.getDeviceIPByIpFromStdOut();
                if (ip.isEmpty()) {
                    log = "ip not find, connect to wifi?";
                    break;
                }
                ui->deviceIpEdt->setEditText(ip);
            }
            break;
        }
        if (!log.isEmpty()) {
            outLog(log, newLine);
        }
    });

    m_hideIcon = new QSystemTrayIcon(this);
    m_hideIcon->setIcon(QIcon(":/image/tray/logo.png"));
    m_menu = new QMenu(this);
    m_quit = new QAction(this);
    m_showWindow = new QAction(this);
    m_showWindow->setText(tr("show"));
    m_quit->setText(tr("quit"));
    m_menu->addAction(m_showWindow);
    m_menu->addAction(m_quit);
    m_hideIcon->setContextMenu(m_menu);
    m_hideIcon->show();
    connect(m_showWindow, &QAction::triggered, this, &Dialog::show);
    connect(m_quit, &QAction::triggered, this, [this]() {
        m_hideIcon->hide();
        qApp->quit();
    });
    connect(m_hideIcon, &QSystemTrayIcon::activated, this, &Dialog::slotActivated);

    connect(&qsc::IDeviceManage::getInstance(), &qsc::IDeviceManage::deviceConnected, this, &Dialog::onDeviceConnected);
    connect(&qsc::IDeviceManage::getInstance(), &qsc::IDeviceManage::deviceDisconnected, this, &Dialog::onDeviceDisconnected);

    // 启动时自动重连历史设备：延迟到窗口显示、首次 adb devices 返回之后再开始，
    // 避免与构造过程中的刷新抢同一个 adb 进程。
    connect(&m_reconnectTimer, &QTimer::timeout, this, &Dialog::startNextReconnect);
    m_adbWatchdog.setSingleShot(true);
    connect(&m_adbWatchdog, &QTimer::timeout, this, &Dialog::onAdbWatchdogTimeout);
    QTimer::singleShot(1000, this, [this]() { autoConnectHistoryDevices(); });

    // adb server 健康检测 + 一键修复
    initAdbHealthUi();
}

Dialog::~Dialog()
{
    qDebug() << "~Dialog()";
    updateBootConfig(false);
    qsc::IDeviceManage::getInstance().disconnectAllDevice();
    delete ui;
}

void Dialog::initUI()
{
    setAttribute(Qt::WA_DeleteOnClose);
    //setWindowFlags(windowFlags() | Qt::WindowMinimizeButtonHint | Qt::WindowCloseButtonHint | Qt::CustomizeWindowHint);

    setWindowTitle(Config::getInstance().getTitle());
#ifdef Q_OS_LINUX
    // Set window icon (inherits from application icon set in main.cpp)
    // If application icon was set, this will use it automatically
    if (!qApp->windowIcon().isNull()) {
        setWindowIcon(qApp->windowIcon());
    }
#endif

#ifdef Q_OS_WIN32
    WinUtils::setDarkBorderToWindow((HWND)this->winId(), true);
#endif

    ui->bitRateEdit->setValidator(new QIntValidator(1, 99999, this));

    ui->presetConfigBtn->setVisible(false);

    // Populate the codec-mode combo. Index 0 is the static "Default (Auto)"
    // item from the .ui; every registered encoder preset is appended below it.
    for (const EncoderPreset &preset : EncoderPresetRegistry::all()) {
        ui->codecModeBox->addItem(preset.displayName);
    }

    ui->maxSizeBox->addItem("640");
    ui->maxSizeBox->addItem("720");
    ui->maxSizeBox->addItem("1080");
    ui->maxSizeBox->addItem("1280");
    ui->maxSizeBox->addItem("1920");
    ui->maxSizeBox->addItem(tr("original"));

    ui->videoSourceBox->addItem(tr("display"));
    ui->videoSourceBox->addItem(tr("camera"));
    ui->cameraFacingBox->addItem(tr("back"));
    ui->cameraFacingBox->addItem(tr("front"));

    ui->formatBox->addItem("mp4");
    ui->formatBox->addItem("mkv");

    ui->lockOrientationBox->addItem(tr("no lock"));
    ui->lockOrientationBox->addItem("0");
    ui->lockOrientationBox->addItem("90");
    ui->lockOrientationBox->addItem("180");
    ui->lockOrientationBox->addItem("270");
    ui->lockOrientationBox->setCurrentIndex(0);

    ui->decodeModeBox->addItem(tr("FFmpeg + OpenGL (Universal Default)"));
    ui->decodeModeBox->addItem(tr("VideoToolbox + Metal (Apple Silicon Only)"));
    ui->decodeModeBox->setCurrentIndex(0);

#ifndef Q_OS_MACOS
    // 非 macOS：隐藏整个解码模式控件行
    ui->decodeModeLabel->hide();
    ui->decodeModeBox->hide();
#elif !defined(__arm64__)
    // Intel Mac：移除 VideoToolbox 选项，用户只看到 FFmpeg
    ui->decodeModeBox->removeItem(1);
#endif

    // 加载IP历史记录
    loadIpHistory();

    // 加载端口历史记录
    loadPortHistory();

    // 为deviceIpEdt添加右键菜单
    if (ui->deviceIpEdt->lineEdit()) {
        ui->deviceIpEdt->lineEdit()->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(ui->deviceIpEdt->lineEdit(), &QWidget::customContextMenuRequested,
                this, &Dialog::showIpEditMenu);
    }
    
    // 为devicePortEdt添加右键菜单
    if (ui->devicePortEdt->lineEdit()) {
        ui->devicePortEdt->lineEdit()->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(ui->devicePortEdt->lineEdit(), &QWidget::customContextMenuRequested,
                this, &Dialog::showPortEditMenu);
    }
    initAdvancedDisplayUi();

    auto *configTabs = new QTabWidget(ui->rightWidget);
    auto *startConfigPage = new QWidget(configTabs);
    auto *advancedDisplayPage = new QWidget(configTabs);
    auto *advancedConfigPage = new QWidget(configTabs);
    auto *appManagePage = new QWidget(configTabs);
    auto *startConfigLayout = new QVBoxLayout(startConfigPage);
    auto *advancedDisplayLayout = new QVBoxLayout(advancedDisplayPage);
    startConfigLayout->setContentsMargins(0, 0, 0, 0);
    advancedDisplayLayout->setContentsMargins(0, 0, 0, 0);

    ui->verticalLayout_5->removeWidget(ui->adbGroupBox);
    ui->verticalLayout_5->removeWidget(ui->outEdit);
    ui->verticalLayout_6->removeWidget(ui->configGroupBox);
    ui->verticalLayout_6->removeWidget(ui->usbGroupBox);
    ui->verticalLayout_6->removeWidget(ui->wirelessGroupBox);
    ui->verticalLayout_6->removeWidget(m_advancedDisplayGroup);
    delete ui->verticalLayout_6->takeAt(0);

    ui->verticalLayout_5->addWidget(ui->usbGroupBox);
    ui->verticalLayout_5->addWidget(ui->wirelessGroupBox);
    startConfigLayout->addWidget(ui->configGroupBox);
    startConfigLayout->addWidget(ui->adbGroupBox);
    startConfigLayout->addWidget(ui->outEdit, 1);
    advancedDisplayLayout->addWidget(m_advancedDisplayGroup);
    advancedDisplayLayout->addStretch();
    initAdvancedConfigUi(advancedConfigPage);
    initAppManageUi(appManagePage);
    configTabs->addTab(startConfigPage, tr("Start Config"));
    configTabs->addTab(advancedDisplayPage, tr("Advanced Display"));
    configTabs->addTab(advancedConfigPage, tr("Advanced Config"));
    configTabs->addTab(appManagePage, tr("App Management"));
    configTabs->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    ui->verticalLayout_6->addWidget(configTabs);

    ui->leftWidget->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);
    ui->leftWidget->setMinimumWidth(0);
    ui->horizontalLayout_11->setStretch(0, 1);
    ui->horizontalLayout_11->setStretch(1, 2);
    ui->horizontalLayout->setStretch(0, 1);
    ui->horizontalLayout->setStretch(2, 0);

    for (QComboBox *comboBox : findChildren<QComboBox *>()) {
        comboBox->view()->setItemDelegate(new ComboBoxItemDelegate(comboBox->view()));
    }

    QSizePolicy simpleModePolicy = ui->simpleGroupBox->sizePolicy();
    simpleModePolicy.setVerticalPolicy(QSizePolicy::Expanding);
    ui->simpleGroupBox->setSizePolicy(simpleModePolicy);

    QSizePolicy logPolicy = ui->outEdit->sizePolicy();
    logPolicy.setVerticalPolicy(QSizePolicy::Expanding);
    ui->outEdit->setSizePolicy(logPolicy);
    ui->verticalLayout_5->setStretch(0, 0);
    ui->verticalLayout_5->setStretch(1, 1);
    ui->verticalLayout_5->setStretch(2, 0);
    ui->verticalLayout_5->setStretch(3, 0);
    ui->verticalLayout_4->setStretch(2, 1);
    ui->verticalLayout_6->setStretch(0, 1);

    // 设备列表每行右侧的“x”按钮：绘制交给委托，点击与悬停由 Dialog 监听 viewport 事件。
    // 必须早于任何一次 updateDeviceList()，否则首次填充时列表用的是默认委托。
    initDeviceListUi();
}

void Dialog::initAdvancedDisplayUi()
{
    m_advancedDisplayGroup = new QGroupBox(tr("Advanced display"), this);
    m_advancedDisplayGroup->setCheckable(true);
    m_advancedDisplayGroup->setChecked(false);
    auto *layout = new QFormLayout(m_advancedDisplayGroup);
    layout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    m_displayModeBox = new QComboBox(m_advancedDisplayGroup);
    m_displayModeBox->addItem(tr("Primary display"));
    m_displayModeBox->addItem(tr("Existing display ID"));
    m_displayModeBox->addItem(tr("New virtual display"));
    layout->addRow(tr("Display mode"), m_displayModeBox);

    m_displayIdEdit = new QLineEdit(m_advancedDisplayGroup);
    m_displayIdEdit->setPlaceholderText("1");
    layout->addRow(tr("Display ID"), m_displayIdEdit);

    m_newDisplayEdit = new QLineEdit(m_advancedDisplayGroup);
    m_newDisplayEdit->setPlaceholderText("1920x1080/240");
    layout->addRow(tr("Virtual size / DPI"), m_newDisplayEdit);

    m_cropEdit = new QLineEdit(m_advancedDisplayGroup);
    m_cropEdit->setPlaceholderText("width:height:x:y");
    layout->addRow(tr("Crop"), m_cropEdit);

    m_flexDisplayCheck = new QCheckBox(tr("Resize virtual display with window"), m_advancedDisplayGroup);
    layout->addRow(m_flexDisplayCheck);
    m_displayImePolicyBox = new QComboBox(m_advancedDisplayGroup);
    m_displayImePolicyBox->addItem(tr("Server default"), "");
    m_displayImePolicyBox->addItem("local", "local");
    m_displayImePolicyBox->addItem("fallback", "fallback");
    m_displayImePolicyBox->addItem("hide", "hide");
    layout->addRow(tr("IME policy"), m_displayImePolicyBox);
    m_vdSystemDecorationsCheck = new QCheckBox(tr("Show system decorations"), m_advancedDisplayGroup);
    m_vdSystemDecorationsCheck->setChecked(true);
    layout->addRow(m_vdSystemDecorationsCheck);
    m_vdDestroyContentCheck = new QCheckBox(tr("Destroy content on close"), m_advancedDisplayGroup);
    m_vdDestroyContentCheck->setChecked(true);
    layout->addRow(m_vdDestroyContentCheck);
    m_keepActiveCheck = new QCheckBox(tr("Keep device active"), m_advancedDisplayGroup);
    layout->addRow(m_keepActiveCheck);
    auto *startAppWidget = new QWidget(m_advancedDisplayGroup);
    auto *startAppLayout = new QHBoxLayout(startAppWidget);
    startAppLayout->setContentsMargins(0, 0, 0, 0);
    m_startAppBox = new QComboBox(startAppWidget);
    m_startAppBox->setEditable(true);
    m_startAppBox->setInsertPolicy(QComboBox::NoInsert);
    m_startAppBox->setPlaceholderText("com.android.settings");
    m_startAppBox->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_refreshAppsBtn = new QPushButton(tr("refresh"), startAppWidget);
    m_refreshAppsBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_refreshAppsBtn->setFixedWidth(m_refreshAppsBtn->sizeHint().width());
    startAppLayout->addWidget(m_startAppBox);
    startAppLayout->addWidget(m_refreshAppsBtn);
    layout->addRow(tr("Start app"), startAppWidget);

    connect(m_displayModeBox, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &Dialog::updateAdvancedDisplayUi);
    connect(m_flexDisplayCheck, &QCheckBox::toggled, this, &Dialog::updateAdvancedDisplayUi);
    connect(m_refreshAppsBtn, &QPushButton::clicked, this, &Dialog::refreshApps);
    updateAdvancedDisplayUi();
}

void Dialog::initAdvancedConfigUi(QWidget *parent)
{
    auto *pageLayout = new QVBoxLayout(parent);
    pageLayout->setContentsMargins(0, 0, 0, 0);
    auto *scrollArea = new QScrollArea(parent);
    scrollArea->setWidgetResizable(true);
    scrollArea->setFrameShape(QFrame::NoFrame);
    auto *content = new QWidget(scrollArea);
    auto *contentLayout = new QVBoxLayout(content);
    contentLayout->setContentsMargins(0, 0, 0, 0);

    auto *group = new QGroupBox(tr("Application configuration"), content);
    auto *layout = new QFormLayout(group);
    layout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    m_configLanguageBox = new QComboBox(group);
    m_configLanguageBox->addItem(tr("Automatic"), "Auto");
    m_configLanguageBox->addItem("简体中文", "zh_CN");
    m_configLanguageBox->addItem("English", "en_US");
    m_configLanguageBox->addItem("日本語", "ja_JP");
    m_configLanguageBox->addItem("한국어", "ko_KR");
    layout->addRow(tr("Language"), m_configLanguageBox);

    m_configTitleEdit = new QLineEdit(group);
    layout->addRow(tr("Window title"), m_configTitleEdit);

    m_configPushPathEdit = new QLineEdit(group);
    m_configPushPathEdit->setPlaceholderText("/sdcard/");
    layout->addRow(tr("Push file path"), m_configPushPathEdit);

    m_configMaxFpsSpin = new QSpinBox(group);
    m_configMaxFpsSpin->setRange(0, 1000);
    m_configMaxFpsSpin->setSpecialValueText(tr("Unlimited"));
    layout->addRow(tr("Maximum FPS"), m_configMaxFpsSpin);

    m_configRenderExpiredCheck = new QCheckBox(tr("Render expired video frames"), group);
    layout->addRow(m_configRenderExpiredCheck);

    m_configOpenGlBox = new QComboBox(group);
    m_configOpenGlBox->addItem(tr("Automatic"), -1);
    m_configOpenGlBox->addItem(tr("Software OpenGL"), 0);
    m_configOpenGlBox->addItem(tr("OpenGL ES"), 1);
    m_configOpenGlBox->addItem(tr("Desktop OpenGL"), 2);
    m_configOpenGlBox->setToolTip(tr("Takes effect after restarting QtScrcpy."));
    layout->addRow(tr("OpenGL backend"), m_configOpenGlBox);

    m_configServerPathEdit = new QLineEdit(group);
    m_configServerPathEdit->setPlaceholderText("/data/local/tmp/scrcpy-server.jar");
    layout->addRow(tr("Device server path"), m_configServerPathEdit);

    m_configAdbPathEdit = new QLineEdit(group);
    m_configAdbPathEdit->setPlaceholderText(tr("Use bundled ADB"));
    layout->addRow(tr("ADB executable"), m_configAdbPathEdit);

    m_configCodecOptionsEdit = new QLineEdit(group);
    m_configCodecOptionsEdit->setPlaceholderText("profile=1,level=2");
    layout->addRow(tr("Codec options"), m_configCodecOptionsEdit);

    m_configCodecNameEdit = new QLineEdit(group);
    m_configCodecNameEdit->setPlaceholderText("OMX.qcom.video.encoder.avc");
    layout->addRow(tr("Codec name"), m_configCodecNameEdit);

    m_configLogLevelBox = new QComboBox(group);
    m_configLogLevelBox->addItem("verbose", "verbose");
    m_configLogLevelBox->addItem("debug", "debug");
    m_configLogLevelBox->addItem("info", "info");
    m_configLogLevelBox->addItem("warn", "warn");
    m_configLogLevelBox->addItem("error", "error");
    layout->addRow(tr("Log level"), m_configLogLevelBox);

    auto *buttons = new QHBoxLayout();
    auto *openConfigButton = new QPushButton(tr("Open Config Directory"), group);
    auto *openKeymapButton = new QPushButton(tr("Open Keymap Directory"), group);
    auto *saveButton = new QPushButton(tr("Save"), group);
    buttons->addWidget(openConfigButton);
    buttons->addWidget(openKeymapButton);
    buttons->addStretch();
    buttons->addWidget(saveButton);
    layout->addRow(buttons);

    contentLayout->addWidget(group);
    contentLayout->addStretch();
    scrollArea->setWidget(content);
    pageLayout->addWidget(scrollArea);

    connect(openConfigButton, &QPushButton::clicked, this, [this] {
        openUserDirectory(Config::getInstance().getConfigDirectory());
    });
    connect(openKeymapButton, &QPushButton::clicked, this, [this] {
        openUserDirectory(getKeyMapPath());
    });
    connect(saveButton, &QPushButton::clicked, this, &Dialog::saveAdvancedConfig);
    loadAdvancedConfig();
}

void Dialog::loadAdvancedConfig()
{
    Config &config = Config::getInstance();
    m_configLanguageBox->setCurrentIndex(qMax(0, m_configLanguageBox->findData(config.getLanguage())));
    m_configTitleEdit->setText(config.getTitle());
    m_configPushPathEdit->setText(config.getPushFilePath());
    m_configMaxFpsSpin->setValue(qBound(0, config.getMaxFps(), m_configMaxFpsSpin->maximum()));
    m_configRenderExpiredCheck->setChecked(config.getRenderExpiredFrames() != 0);
    m_configOpenGlBox->setCurrentIndex(qMax(0, m_configOpenGlBox->findData(config.getDesktopOpenGL())));
    m_configServerPathEdit->setText(config.getServerPath());
    m_configAdbPathEdit->setText(config.getAdbPath());
    m_configCodecOptionsEdit->setText(config.getCodecOptions());
    m_configCodecNameEdit->setText(config.getCodecName());
    m_configLogLevelBox->setCurrentIndex(qMax(0, m_configLogLevelBox->findData(config.getLogLevel())));
}

void Dialog::saveAdvancedConfig()
{
    QString pushPath = m_configPushPathEdit->text().trimmed();
    if (!pushPath.isEmpty() && !pushPath.endsWith('/')) {
        pushPath += '/';
    }

    QMap<QString, QVariant> values;
    values.insert("Language", m_configLanguageBox->currentData());
    values.insert("WindowTitle", m_configTitleEdit->text().trimmed());
    values.insert("PushFilePath", pushPath);
    values.insert("MaxFps", m_configMaxFpsSpin->value());
    values.insert("RenderExpiredFrames", m_configRenderExpiredCheck->isChecked() ? 1 : 0);
    values.insert("UseDesktopOpenGL", m_configOpenGlBox->currentData());
    values.insert("ServerPath", m_configServerPathEdit->text().trimmed());
    values.insert("AdbPath", m_configAdbPathEdit->text().trimmed());
    values.insert("CodecOptions", m_configCodecOptionsEdit->text().trimmed());
    values.insert("CodecName", m_configCodecNameEdit->text().trimmed());
    values.insert("LogLevel", m_configLogLevelBox->currentData());

    if (!Config::getInstance().updateCommonConfig(values)) {
        QMessageBox::warning(this, tr("Save failed"), tr("Unable to save config.ini."));
        return;
    }
    m_configPushPathEdit->setText(pushPath);
    QMessageBox::information(this, tr("Configuration saved"),
                             tr("The settings were saved to config.ini. Restart QtScrcpy for all changes to take effect."));
}

void Dialog::openUserDirectory(const QString &path)
{
    if (!QDir().mkpath(path) || !QDesktopServices::openUrl(QUrl::fromLocalFile(path))) {
        QMessageBox::warning(this, tr("Open directory failed"), path);
    }
}

void Dialog::updateAdvancedDisplayUi()
{
    if (!m_displayModeBox) {
        return;
    }
    const bool existing = m_displayModeBox->currentIndex() == 1;
    const bool virtualDisplay = m_displayModeBox->currentIndex() == 2;
    m_displayIdEdit->setEnabled(existing);
    m_newDisplayEdit->setEnabled(virtualDisplay);
    m_flexDisplayCheck->setEnabled(virtualDisplay);
    if (!virtualDisplay) {
        m_flexDisplayCheck->setChecked(false);
    }
    m_displayImePolicyBox->setEnabled(virtualDisplay);
    m_vdSystemDecorationsCheck->setEnabled(virtualDisplay);
    m_vdDestroyContentCheck->setEnabled(virtualDisplay);
    m_cropEdit->setEnabled(!m_flexDisplayCheck->isChecked());
}

void Dialog::updateBootConfig(bool toView)
{
    if (toView) {
        UserBootConfig config = Config::getInstance().getUserBootConfig();

        if (config.bitRate == 0) {
            ui->bitRateBox->setCurrentText("Mbps");
        } else if (config.bitRate % 1000000 == 0) {
            ui->bitRateEdit->setText(QString::number(config.bitRate / 1000000));
            ui->bitRateBox->setCurrentText("Mbps");
        } else {
            ui->bitRateEdit->setText(QString::number(config.bitRate / 1000));
            ui->bitRateBox->setCurrentText("Kbps");
        }

        ui->maxSizeBox->setCurrentIndex(config.maxSizeIndex);
        ui->formatBox->setCurrentIndex(config.recordFormatIndex);
        ui->recordPathEdt->setText(config.recordPath);
        ui->lockOrientationBox->setCurrentIndex(config.lockOrientationIndex);
        ui->framelessCheck->setChecked(config.framelessWindow);
        ui->recordScreenCheck->setChecked(config.recordScreen);
        ui->notDisplayCheck->setChecked(config.recordBackground);
        ui->useReverseCheck->setChecked(config.reverseConnect);
        ui->fpsCheck->setChecked(config.showFPS);
        ui->alwaysTopCheck->setChecked(config.windowOnTop);
        ui->closeScreenCheck->setChecked(config.autoOffScreen);
        ui->stayAwakeCheck->setChecked(config.keepAlive);
        ui->useSingleModeCheck->setChecked(config.simpleMode);
        ui->autoUpdatecheckBox->setChecked(config.autoUpdateDevice);
        ui->showToolbar->setChecked(config.showToolbar);
        ui->quitOnCloseCheck->setChecked(config.quitOnClose);
        ui->decodeModeBox->setCurrentIndex(config.decodeMode);
        ui->codecModeBox->setCurrentIndex(config.codecModeIndex);

        // Restore encoder preset dialog state (if dialog was previously opened)
        if (m_presetDialog) {
            m_presetDialog->setLevel(config.presetLevel);
        }
        ui->videoSourceBox->setCurrentIndex(config.videoSource);
        ui->cameraFacingBox->setCurrentIndex(qBound(0, config.cameraFacing, 1));
        if (m_advancedDisplayGroup) {
            m_advancedDisplayGroup->setChecked(config.advancedDisplay);
            m_displayModeBox->setCurrentIndex(qBound(0, config.displayMode, 2));
            m_displayIdEdit->setText(config.displayId);
            m_newDisplayEdit->setText(config.newDisplay);
            m_cropEdit->setText(config.crop);
            m_flexDisplayCheck->setChecked(config.flexDisplay);
            m_displayImePolicyBox->setCurrentIndex(qMax(0, m_displayImePolicyBox->findData(config.displayImePolicy)));
            m_vdSystemDecorationsCheck->setChecked(config.vdSystemDecorations);
            m_vdDestroyContentCheck->setChecked(config.vdDestroyContent);
            m_keepActiveCheck->setChecked(config.keepActive);
            m_startAppBox->setEditText(config.startApp);
            updateAdvancedDisplayUi();
        }
        updateVideoSourceUi();
    } else {
        UserBootConfig config = Config::getInstance().getUserBootConfig();

        config.bitRate = getBitRate();
        config.maxSizeIndex = ui->maxSizeBox->currentIndex();
        config.recordFormatIndex = ui->formatBox->currentIndex();
        config.recordPath = ui->recordPathEdt->text();
        config.lockOrientationIndex = ui->lockOrientationBox->currentIndex();
        config.recordScreen = ui->recordScreenCheck->isChecked();
        config.recordBackground = ui->notDisplayCheck->isChecked();
        config.reverseConnect = ui->useReverseCheck->isChecked();
        config.showFPS = ui->fpsCheck->isChecked();
        config.windowOnTop = ui->alwaysTopCheck->isChecked();
        config.autoOffScreen = ui->closeScreenCheck->isChecked();
        config.framelessWindow = ui->framelessCheck->isChecked();
        config.keepAlive = ui->stayAwakeCheck->isChecked();
        config.simpleMode = ui->useSingleModeCheck->isChecked();
        config.autoUpdateDevice = ui->autoUpdatecheckBox->isChecked();
        config.showToolbar = ui->showToolbar->isChecked();
        config.quitOnClose = ui->quitOnCloseCheck->isChecked();
        config.decodeMode = ui->decodeModeBox->currentIndex();
        config.codecModeIndex = ui->codecModeBox->currentIndex();

        // Save encoder preset dialog state (if opened)
        if (m_presetDialog) {
            config.presetLevel = m_presetDialog->selectedLevel();
        }

        config.videoSource = ui->videoSourceBox->currentIndex();
        config.cameraFacing = qMin(ui->cameraFacingBox->currentIndex(), 1);
        if (m_advancedDisplayGroup) {
            config.advancedDisplay = m_advancedDisplayGroup->isChecked();
            config.displayMode = m_displayModeBox->currentIndex();
            config.displayId = m_displayIdEdit->text().trimmed();
            config.newDisplay = m_newDisplayEdit->text().trimmed();
            config.crop = m_cropEdit->text().trimmed();
            config.flexDisplay = m_flexDisplayCheck->isChecked();
            config.displayImePolicy = m_displayImePolicyBox->currentData().toString();
            config.vdSystemDecorations = m_vdSystemDecorationsCheck->isChecked();
            config.vdDestroyContent = m_vdDestroyContentCheck->isChecked();
            config.keepActive = m_keepActiveCheck->isChecked();
            config.startApp = m_startAppBox->currentData().toString();
            if (config.startApp.isEmpty()) {
                config.startApp = m_startAppBox->currentText().trimmed();
            }
        }

        // 保存当前IP到历史记录
        QString currentIp = ui->deviceIpEdt->currentText().trimmed();
        if (!currentIp.isEmpty()) {
            saveIpHistory(currentIp);
        }

        Config::getInstance().setUserBootConfig(config);
    }
}

void Dialog::execAdbCmd()
{
    if (checkAdbRun()) {
        return;
    }
    QString cmd = ui->adbCommandEdt->text().trimmed();
    outLog("adb " + cmd, false);
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
    executeAdb(ui->serialBox->currentText().trimmed(), cmd.split(" ", Qt::SkipEmptyParts));
#else
    executeAdb(ui->serialBox->currentText().trimmed(), cmd.split(" ", QString::SkipEmptyParts));
#endif
}

void Dialog::delayMs(int ms)
{
    QTime dieTime = QTime::currentTime().addMSecs(ms);

    while (QTime::currentTime() < dieTime) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
    }
}

QString Dialog::getGameScript(const QString &fileName)
{
    if (fileName.isEmpty()) {
        return "";
    }

    QFile loadFile(getKeyMapPath() + "/" + fileName);
    if (!loadFile.exists()) {
        loadFile.setFileName(getDefaultKeyMapPath() + "/" + fileName);
    }
    if (!loadFile.open(QIODevice::ReadOnly)) {
        outLog("open file failed:" + fileName, true);
        return "";
    }

    QString ret = loadFile.readAll();
    loadFile.close();
    return ret;
}

void Dialog::slotActivated(QSystemTrayIcon::ActivationReason reason)
{
    switch (reason) {
    case QSystemTrayIcon::Trigger:
#ifdef Q_OS_WIN32
        this->show();
#endif
        break;
    default:
        break;
    }
}

void Dialog::bringToFront()
{
    show();
    setWindowState((windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
    raise();
    activateWindow();
}

void Dialog::closeEvent(QCloseEvent *event)
{
    if (ui->quitOnCloseCheck->isChecked()) {
        // The user opted out of the system tray: closing the window quits the app.
        // Ignore the event (instead of accepting it) so WA_DeleteOnClose does not
        // delete this dialog here; main() deletes it after the event loop returns.
        m_hideIcon->hide();
        event->ignore();
        qApp->quit();
        return;
    }

    this->hide();
    if (!Config::getInstance().getTrayMessageShown()) {
        Config::getInstance().setTrayMessageShown(true);
        m_hideIcon->showMessage(tr("Notice"),
                                tr("Hidden here!"),
                                QSystemTrayIcon::Information,
                                3000);
    }
    event->ignore();
}

void Dialog::on_updateDevice_clicked()
{
    if (checkAdbRun()) {
        return;
    }
    outLog("update devices...", false);
    executeAdb("", QStringList() << "devices");
}

void Dialog::initDeviceListUi()
{
    m_deviceDelegate = new DeviceCloseButtonDelegate(ui->connectedPhoneList);
    ui->connectedPhoneList->setItemDelegate(m_deviceDelegate);
    ui->connectedPhoneList->viewport()->setMouseTracking(true);
    ui->connectedPhoneList->viewport()->installEventFilter(this);
}

void Dialog::appendDeviceItem(const QString &serial)
{
    QListWidgetItem *item = new QListWidgetItem(Config::getInstance().getNickName(serial) + "-" + serial,
                                               ui->connectedPhoneList);
    // 完整序列号放在 tooltip 与 UserRole 上，显示文本可能被省略
    item->setToolTip(serial);
    item->setData(Qt::UserRole, serial);
}

void Dialog::updateDeviceList(const QStringList &devices)
{
    const QString previousSerial = ui->serialBox->currentText().trimmed();
    const bool pinDevice = (m_appManageBusy || m_refreshingDeviceApps) && !m_appManageSerial.isEmpty();
    QString preferredSerial = pinDevice ? m_appManageSerial
                                        : (!m_lastSelectedSerial.isEmpty() ? m_lastSelectedSerial : previousSerial);
    if (!preferredSerial.isEmpty() && !devices.contains(preferredSerial)) {
        if (devices.contains(previousSerial)) {
            preferredSerial = previousSerial;
        } else if (devices.contains(m_appManageSerial)) {
            preferredSerial = m_appManageSerial;
        }
    }

    {
        const QSignalBlocker blocker(ui->serialBox);
        ui->serialBox->clear();
        ui->connectedPhoneList->clear();
        m_hoverCloseRow = -1;
        if (m_deviceDelegate) {
            m_deviceDelegate->setHoverRow(-1);
        }

        const QStringList history = Config::getInstance().getDeviceHistory();
        for (const QString &serial : devices) {
            ui->serialBox->addItem(serial);
            appendDeviceItem(serial);

            // 成功连上的设备都算历史记录，下次启动会自动重连。
            // 已在历史里的不重复写盘（自动刷新每 5 秒一次，避免无谓的 sync）
            // 被用户主动断开（抑制中）的不写回，否则它会在下一轮刷新里复活
            if (!history.contains(serial) && !m_reconnectSuppressed.contains(serial)) {
                Config::getInstance().saveDeviceHistory(serial);
            }
        }

        int restoreIndex = preferredSerial.isEmpty() ? -1 : ui->serialBox->findText(preferredSerial);
        if (restoreIndex < 0 && pinDevice) {
            ui->serialBox->addItem(preferredSerial);
            appendDeviceItem(preferredSerial);
            restoreIndex = ui->serialBox->count() - 1;
        }
        if (restoreIndex < 0 && ui->serialBox->count() > 0) {
            restoreIndex = 0;
        }
        ui->serialBox->setCurrentIndex(restoreIndex);
    }

    // 列表重建时保住原来选中的设备，只有它真的不在了才回退到第一台
    const QString currentSerial = ui->serialBox->currentText().trimmed();
    if (!currentSerial.isEmpty()) {
        m_lastSelectedSerial = currentSerial;
    }
    if (currentSerial != previousSerial) {
        on_serialBox_currentIndexChanged(currentSerial);
    }

    // 自动重连期间每轮刷新都会重算列表，重连成功的地址从队列里剔除
    for (int i = m_reconnectQueue.size() - 1; i >= 0; --i) {
        if (devices.contains(m_reconnectQueue.at(i))) {
            m_reconnectQueue.removeAt(i);
        }
    }

    // 应用管理页的目标设备下拉框镜像这份清单
    syncAppTargetDeviceBox();
}

void Dialog::syncAppTargetDeviceBox()
{
    if (!m_appTargetDeviceBox) {
        return;
    }
    m_userBoxUpdating = true;
    const bool pinDevice = (m_appManageBusy || m_refreshingDeviceApps) && !m_appManageSerial.isEmpty();
    QString current = pinDevice ? m_appManageSerial : ui->serialBox->currentText().trimmed();
    QStringList items;
    for (int i = 0; i < ui->serialBox->count(); ++i) {
        const QString s = ui->serialBox->itemText(i).trimmed();
        if (!s.isEmpty()) {
            items << s;
        }
    }
    if (!pinDevice && (current.isEmpty() || !items.contains(current))
        && !m_lastSelectedSerial.isEmpty() && items.contains(m_lastSelectedSerial)) {
        current = m_lastSelectedSerial;
    }
    QStringList targetItems;
    for (int i = 0; i < m_appTargetDeviceBox->count(); ++i) {
        targetItems << m_appTargetDeviceBox->itemText(i).trimmed();
    }
    if (targetItems != items || m_appTargetDeviceBox->currentText().trimmed() != current) {
        m_appTargetDeviceBox->clear();
        m_appTargetDeviceBox->addItems(items);
        const int idx = m_appTargetDeviceBox->findText(current);
        if (idx >= 0) {
            m_appTargetDeviceBox->setCurrentIndex(idx);
        } else if (!current.isEmpty()) {
            m_appTargetDeviceBox->addItem(current);
            m_appTargetDeviceBox->setCurrentIndex(m_appTargetDeviceBox->count() - 1);
        }
    }
    m_userBoxUpdating = false;
}

QString Dialog::deviceSerialFromItem(const QListWidgetItem *item) const
{
    if (!item) {
        return QString();
    }
    const QString serial = item->data(Qt::UserRole).toString();
    if (!serial.isEmpty()) {
        return serial;
    }
    // 兜底：老数据没有 UserRole，从 "显示名-序列号" 里截出来
    const QString text = item->text();
    const int sep = text.lastIndexOf('-');
    return sep >= 0 ? text.mid(sep + 1) : text;
}

int Dialog::deviceRowFromPos(const QPoint &pos, bool *overCloseButton) const
{
    if (overCloseButton) {
        *overCloseButton = false;
    }

    QListWidgetItem *item = ui->connectedPhoneList->itemAt(pos);
    if (!item) {
        return -1;
    }

    const QRect itemRect = ui->connectedPhoneList->visualItemRect(item);
    if (overCloseButton && closeButtonRect(itemRect).contains(pos)) {
        *overCloseButton = true;
    }
    return ui->connectedPhoneList->row(item);
}

void Dialog::setHoverCloseRow(int row)
{
    if (m_hoverCloseRow == row) {
        return;
    }
    m_hoverCloseRow = row;
    if (m_deviceDelegate) {
        m_deviceDelegate->setHoverRow(row);
    }
    ui->connectedPhoneList->viewport()->update();
    ui->connectedPhoneList->viewport()->setCursor(row >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
}

void Dialog::removeDeviceFromList(const QString &serial)
{
    if (serial.isEmpty()) {
        return;
    }

    for (int row = ui->connectedPhoneList->count() - 1; row >= 0; --row) {
        QListWidgetItem *item = ui->connectedPhoneList->item(row);
        if (deviceSerialFromItem(item) != serial) {
            continue;
        }
        delete ui->connectedPhoneList->takeItem(row);
        // serialBox 与列表逐行对应，必须一起删，否则双击连接会选错设备
        if (row < ui->serialBox->count()) {
            ui->serialBox->removeItem(row);
        }
    }
    m_hoverCloseRow = -1;
}

void Dialog::disconnectDeviceBySerial(const QString &serial, int retry)
{
    if (serial.isEmpty()) {
        return;
    }

    if (retry == 0) {
        // 先停掉这个序列号上正在镜像的会话
        qsc::IDeviceManage::getInstance().disconnectDevice(serial);
        // 立刻从列表里移除，避免随后的自动刷新又把它加回来
        removeDeviceFromList(serial);
        // 从持久化历史里删除：否则自动刷新/下次启动会从历史重新连回来
        Config::getInstance().removeDeviceHistory(serial);
        // 本次运行不再自动重连它（用户是主动断开的），重启程序后恢复
        m_reconnectSuppressed.insert(serial);
        m_reconnectQueue.removeAll(serial);
    }

    if (m_adb.isRuning()) {
        // adb 是单实例串行执行的，等当前命令结束后再断开。
        // 当前命令可能是一条自动重连的 connect（到不可达地址会挂到看门狗 10 秒），
        // 也可能是一次 devices 刷新；用户主动点“x”应该优先，所以直接把连接命令
        // 杀掉让 m_adb 空出来，而不是干等（原来只等 20×200ms，4 秒后直接 skipped）。
        const QStringList runningArgs = m_adb.arguments();
        if (runningArgs.contains("connect")) {
            qWarning() << "disconnect: kill running" << runningArgs.join(" ");
            m_adb.kill();
            m_adbWatchdog.stop();
        }
        if (retry < 100) {
            QTimer::singleShot(200, this, [this, serial, retry]() {
                disconnectDeviceBySerial(serial, retry + 1);
            });
        } else {
            outLog("disconnect " + serial + " skipped: adb is busy", false);
        }
        return;
    }

    outLog("disconnect " + serial + "...", false);
    executeAdb("", QStringList() << "disconnect" << serial);
}

void Dialog::autoConnectHistoryDevices(bool verbose)
{
    // 上一轮 connect 还没结束时不再叠加
    if (!m_reconnectSerial.isEmpty()) {
        return;
    }

    const QStringList history = Config::getInstance().getDeviceHistory();
    if (history.isEmpty()) {
        return;
    }

    // 已经连上的不用再连
    QStringList connected;
    for (int i = 0; i < ui->serialBox->count(); ++i) {
        connected << ui->serialBox->itemText(i);
    }

    m_reconnectQueue.clear();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (const QString &serial : history) {
        if (connected.contains(serial) || !isWirelessSerial(serial)) {
            // USB 设备序列号无法直接重连，只自动重连无线地址
            continue;
        }
        if (m_reconnectSuppressed.contains(serial)) {
            // 用户本次运行里主动断开过，尊重这个选择
            continue;
        }
        if (m_reconnectQueue.contains(serial)) {
            continue;
        }
        // 冷却期内（刚连失败过）跳过，避免自动刷新时反复重试同一地址
        const auto failed = m_reconnectFailedAt.constFind(serial);
        if (failed != m_reconnectFailedAt.constEnd() && now - failed.value() < kReconnectCooldownMs) {
            continue;
        }
        m_reconnectQueue << serial;
    }

    if (m_reconnectQueue.isEmpty()) {
        return;
    }

    if (verbose) {
        outLog(QString("reconnect %1 history device(s)...").arg(m_reconnectQueue.size()), false);
    }
    // 串行执行，复用同一个 adb 进程，避免多条 connect 互相打断
    m_reconnectTimer.start(0);
}

void Dialog::startNextReconnect()
{
    m_reconnectTimer.stop();

    if (m_reconnectQueue.isEmpty()) {
        return;
    }

    const QString serial = m_reconnectQueue.takeFirst();

    if (m_adb.isRuning()) {
        // adb 被别的命令占用，稍后再试
        m_reconnectQueue.prepend(serial);
        m_reconnectTimer.start(300);
        return;
    }

    m_reconnectSerial = serial;
    outLog("reconnect " + serial + "...", false);
    // 超时看门狗由 executeAdb 统一负责（10 秒后强杀并按失败回调），这里不再叠一个
    executeAdb("", QStringList() << "connect" << serial, 10000);
}

void Dialog::onReconnectResult(const QString &serial, bool success)
{
    // 自动重连用 m_reconnectSerial 占位；手动点「无线连接」时它为空。
    // 以前这里只要是“不是本次自动重连的 serial”就直接 return，手动连接的结果被吞掉：
    // 设备列表不刷新，日志也看不到成功/失败。现在手动连接同样能走到下面。
    if (!m_reconnectSerial.isEmpty()) {
        if (serial != m_reconnectSerial) {
            // 自动重连进行中收到别的地址的结果：不是本次的，忽略
            return;
        }
        m_reconnectSerial.clear();
    }

    if (success) {
        m_reconnectFailedAt.remove(serial);
        outLog("connected: " + serial, false);
    } else {
        m_reconnectFailedAt.insert(serial, QDateTime::currentMSecsSinceEpoch());
        outLog("connect failed: " + serial, false);
    }

    if (!m_reconnectQueue.isEmpty()) {
        m_reconnectTimer.start(success ? 300 : 100);
    } else {
        // 整轮结束，刷新一次列表把新连上的设备显示出来
        QTimer::singleShot(300, this, &Dialog::on_updateDevice_clicked);
    }
}

bool Dialog::eventFilter(QObject *watched, QEvent *event)
{
    if (watched != ui->connectedPhoneList->viewport()) {
        return QWidget::eventFilter(watched, event);
    }

    switch (event->type()) {
    case QEvent::MouseMove: {
        QMouseEvent *mouseEvent = static_cast<QMouseEvent *>(event);
        bool overClose = false;
        const int row = deviceRowFromPos(mouseEvent->pos(), &overClose);
        const int hoverRow = overClose ? row : -1;
        if (hoverRow != m_hoverCloseRow) {
            // 只在刚进入/离开按钮时更新提示，避免每次移动都重复弹窗
            if (hoverRow >= 0) {
                QToolTip::showText(QCursor::pos(), tr("Disconnect this device"),
                                   ui->connectedPhoneList);
            } else {
                QToolTip::hideText();
            }
        }
        setHoverCloseRow(hoverRow);
        break;
    }
    case QEvent::Leave:
        setHoverCloseRow(-1);
        QToolTip::hideText();
        m_ignoreNextDoubleClick = false;
        break;
    case QEvent::MouseButtonPress: {
        QMouseEvent *mouseEvent = static_cast<QMouseEvent *>(event);
        if (mouseEvent->button() != Qt::LeftButton) {
            break;
        }
        bool overClose = false;
        const int row = deviceRowFromPos(mouseEvent->pos(), &overClose);
        if (overClose) {
            // 点的是“x”：吞掉这次点击，避免同时触发选中/双击连接
            m_ignoreNextDoubleClick = true;
            QListWidgetItem *item = ui->connectedPhoneList->item(row);
            if (item) {
                disconnectDeviceBySerial(deviceSerialFromItem(item));
            }
            return true;
        }
        m_ignoreNextDoubleClick = false;
        break;
    }
    default:
        break;
    }

    return QWidget::eventFilter(watched, event);
}

void Dialog::updateVideoSourceUi()
{
    const bool camera = ui->videoSourceBox->currentIndex() == qsc::VIDEO_SOURCE_CAMERA;
    ui->cameraFacingLabel->setEnabled(camera);
    ui->cameraFacingBox->setEnabled(camera);
    ui->refreshCameraBtn->setEnabled(camera);
    ui->closeScreenCheck->setEnabled(!camera);
    ui->stayAwakeCheck->setEnabled(!camera);
    ui->gameBox->setEnabled(!camera);
    ui->refreshGameScriptBtn->setEnabled(!camera);
    ui->applyScriptBtn->setEnabled(!camera);
    ui->installSndcpyBtn->setEnabled(!camera);
    ui->startAudioBtn->setEnabled(!camera);
    if (m_advancedDisplayGroup) {
        m_advancedDisplayGroup->setEnabled(!camera);
    }
}

void Dialog::on_videoSourceBox_currentIndexChanged(int)
{
    updateVideoSourceUi();
}

void Dialog::on_startServerBtn_clicked()
{
    outLog("start server...", false);

    // this is ok that "original" toUshort is 0
    quint16 videoSize = ui->maxSizeBox->currentText().trimmed().toUShort();
    qsc::DeviceParams params;
    params.serial = ui->serialBox->currentText().trimmed();
    // 用户主动连接这台设备，解除之前的自动重连抑制
    m_reconnectSuppressed.remove(params.serial);
    params.maxSize = videoSize;
    params.bitRate = getBitRate();
    // on devices with Android >= 10, the capture frame rate can be limited
    params.maxFps = static_cast<quint32>(Config::getInstance().getMaxFps());
    params.videoSource = static_cast<qsc::VideoSource>(ui->videoSourceBox->currentIndex());
    params.cameraFacing = ui->cameraFacingBox->currentIndex() == 1
            ? qsc::CAMERA_FACING_FRONT
            : qsc::CAMERA_FACING_BACK;
    params.cameraId = ui->cameraFacingBox->currentData().toString();
    const bool camera = params.videoSource == qsc::VIDEO_SOURCE_CAMERA;
    params.closeScreen = !camera && ui->closeScreenCheck->isChecked();
    params.useReverse = ui->useReverseCheck->isChecked();
    params.display = !ui->notDisplayCheck->isChecked();
    params.renderExpiredFrames = Config::getInstance().getRenderExpiredFrames();
    if (ui->lockOrientationBox->currentIndex() > 0) {
        params.captureOrientationLock = 1;
        params.captureOrientation = (ui->lockOrientationBox->currentIndex() - 1) * 90;
    }
    // Camera sensors expose their video stream in landscape by default. Rotate
    // the default camera preview to portrait, while preserving an explicit
    // orientation selected by the user.
    if (camera && params.captureOrientationLock == 0) {
        params.captureOrientation = 90;
    }
    params.stayAwake = !camera && ui->stayAwakeCheck->isChecked();
    params.recordFile = ui->recordScreenCheck->isChecked();
    params.recordPath = ui->recordPathEdt->text().trimmed();
    params.recordFileFormat = ui->formatBox->currentText().trimmed();
    params.serverLocalPath = getServerPath();
    params.serverRemotePath = Config::getInstance().getServerPath();
    params.pushFilePath = Config::getInstance().getPushFilePath();
    params.gameScript = camera ? QString() : getGameScript(ui->gameBox->currentText());
    params.logLevel = Config::getInstance().getLogLevel();
    // Apply an encoder preset (when a preset mode is selected) or the ini default.
    const int codecModeIndex = ui->codecModeBox->currentIndex();
    if (codecModeIndex > 0) {
        const EncoderPreset &preset = EncoderPresetRegistry::all().at(codecModeIndex - 1);
        // Restore from the open dialog's selection, or fall back to the saved tier.
        int level = 1;
        if (m_presetDialog) {
            level = m_presetDialog->selectedLevel();
        } else {
            level = Config::getInstance().getUserBootConfig().presetLevel;
        }
        QString codecOptions;
        quint32 bitRate = 0;
        preset.buildParams(level, codecOptions, bitRate);
        params.codecOptions = codecOptions;
        if (!preset.codecName.isEmpty()) {
            params.codecName = preset.codecName;
        }
        if (bitRate > 0) {
            params.bitRate = bitRate;
        }
    } else {
        params.codecOptions = Config::getInstance().getCodecOptions();
        params.codecName = Config::getInstance().getCodecName();
    }
    params.scid = QRandomGenerator::global()->bounded(1, 10000) & 0x7FFFFFFF;
    params.decodeMode = ui->decodeModeBox->currentIndex();
    // Disabled widgets may remain checked from persisted settings. Advanced
    // display options are not valid for camera capture, so never copy them
    // into camera session parameters.
    if (!camera && m_advancedDisplayGroup && m_advancedDisplayGroup->isChecked()) {
        const int displayMode = m_displayModeBox->currentIndex();
        if (displayMode == 1) {
            bool ok = false;
            const int displayId = m_displayIdEdit->text().trimmed().toInt(&ok);
            if (!ok || displayId < 0) {
                outLog(tr("invalid display ID"));
                return;
            }
            params.displayId = displayId;
        } else if (displayMode == 2) {
            params.newDisplay = m_newDisplayEdit->text().trimmed();
            if (params.newDisplay.isEmpty()) {
                // Match scrcpy's flex default (1280x960 at 160 dpi) while
                // keeping the command-line parameter explicit.
                params.newDisplay = "1280x960/160";
            }
            params.flexDisplay = m_flexDisplayCheck->isChecked();
            params.vdSystemDecorations = m_vdSystemDecorationsCheck->isChecked();
            params.vdDestroyContent = m_vdDestroyContentCheck->isChecked();
            params.displayImePolicy = m_displayImePolicyBox->currentData().toString();
        }
        params.keepActive = m_keepActiveCheck->isChecked();
        params.startApp = m_startAppBox->currentData().toString();
        if (params.startApp.isEmpty()) {
            params.startApp = m_startAppBox->currentText().trimmed();
        }
        // scrcpy forbids crop with flex display. Preserve the entered value
        // for a later non-flex session, but never pass it to the server.
        params.crop = params.flexDisplay ? QString() : m_cropEdit->text().trimmed();
    }
    if (params.flexDisplay && (params.newDisplay.isEmpty() || !params.display || !params.crop.isEmpty())) {
        outLog(tr("flex display requires video, a new virtual display, and no crop"));
        return;
    }

    const bool needsVirtualDisplayCheck = !params.newDisplay.isEmpty();
    if (!camera && !needsVirtualDisplayCheck) {
        qsc::IDeviceManage::getInstance().connectDevice(params);
        return;
    }

    auto *versionAdb = new qsc::AdbProcess(this);
    connect(versionAdb, &qsc::AdbProcess::adbProcessResult, this,
            [this, versionAdb, camera, params](qsc::AdbProcess::ADB_EXEC_RESULT result) {
        if (result == qsc::AdbProcess::AER_SUCCESS_EXEC) {
            bool ok = false;
            const int sdk = versionAdb->getStdOut().trimmed().toInt(&ok);
            const int minimumSdk = camera ? 31 : 29;
            if (ok && sdk >= minimumSdk) {
                qsc::IDeviceManage::getInstance().connectDevice(params);
            } else {
                outLog(camera ? tr("camera preview requires Android 12 or later")
                              : tr("virtual display requires Android 10 or later"));
            }
            versionAdb->deleteLater();
        } else if (result == qsc::AdbProcess::AER_ERROR_EXEC
                   || result == qsc::AdbProcess::AER_ERROR_START
                   || result == qsc::AdbProcess::AER_ERROR_MISSING_BINARY) {
            outLog(tr("could not verify Android version for camera preview"));
            versionAdb->deleteLater();
        }
    });
    versionAdb->execute(params.serial, QStringList() << "shell" << "getprop" << "ro.build.version.sdk");
}

void Dialog::on_refreshCameraBtn_clicked()
{
    const QString serial = ui->serialBox->currentText().trimmed();
    if (serial.isEmpty()) {
        outLog(tr("no device"));
        return;
    }
    if (qsc::IDeviceManage::getInstance().getDevice(serial)) {
        outLog(tr("stop preview first"));
        return;
    }

    ui->refreshCameraBtn->setEnabled(false);
    ui->refreshCameraBtn->setText("...");

    auto *pushAdb = new qsc::AdbProcess(this);
    connect(pushAdb, &qsc::AdbProcess::adbProcessResult, this,
            [this, pushAdb, serial](qsc::AdbProcess::ADB_EXEC_RESULT result) {
        if (result == qsc::AdbProcess::AER_SUCCESS_EXEC) {
            pushAdb->deleteLater();

            auto *listAdb = new qsc::AdbProcess(this);
            connect(listAdb, &qsc::AdbProcess::adbProcessResult, this,
                    [this, listAdb](qsc::AdbProcess::ADB_EXEC_RESULT listResult) {
                if (listResult == qsc::AdbProcess::AER_SUCCESS_START) {
                    return;
                }
                ui->refreshCameraBtn->setText(tr("refresh"));
                ui->refreshCameraBtn->setEnabled(ui->videoSourceBox->currentIndex() == qsc::VIDEO_SOURCE_CAMERA);

                if (listResult != qsc::AdbProcess::AER_SUCCESS_EXEC) {
                    outLog(tr("camera refresh failed"));
                    listAdb->deleteLater();
                    return;
                }

                const QString output = listAdb->getStdOut() + '\n' + listAdb->getErrorOut();
                const QRegularExpression pattern(R"(--camera-id=(\S+)\s+\(([^,\)]+))");
                QRegularExpressionMatchIterator matches = pattern.globalMatch(output);

                const int facingIndex = ui->cameraFacingBox->currentIndex();
                ui->cameraFacingBox->clear();
                ui->cameraFacingBox->addItem(tr("back"));
                ui->cameraFacingBox->addItem(tr("front"));

                int cameraCount = 0;
                while (matches.hasNext()) {
                    const QRegularExpressionMatch match = matches.next();
                    const QString cameraId = match.captured(1);
                    const QString facing = match.captured(2).trimmed();
                    ui->cameraFacingBox->addItem(QString("%1 (%2)").arg(cameraId, facing), cameraId);
                    ++cameraCount;
                }

                ui->cameraFacingBox->setCurrentIndex(qMin(facingIndex, ui->cameraFacingBox->count() - 1));
                outLog(cameraCount ? tr("camera refreshed") : tr("no camera"));
                listAdb->deleteLater();
            });

            QStringList args;
            args << "shell";
            args << QString("CLASSPATH=%1").arg(Config::getInstance().getServerPath());
            args << "app_process" << "/" << "com.genymobile.scrcpy.Server" << "4.1";
            args << "list_cameras=true" << "log_level=info";
            listAdb->execute(serial, args);
        } else if (result == qsc::AdbProcess::AER_ERROR_EXEC
                   || result == qsc::AdbProcess::AER_ERROR_START
                   || result == qsc::AdbProcess::AER_ERROR_MISSING_BINARY) {
            ui->refreshCameraBtn->setText(tr("refresh"));
            ui->refreshCameraBtn->setEnabled(ui->videoSourceBox->currentIndex() == qsc::VIDEO_SOURCE_CAMERA);
            outLog(tr("camera refresh failed"));
            pushAdb->deleteLater();
        }
    });
    pushAdb->push(serial, getServerPath(), Config::getInstance().getServerPath());
}

void Dialog::refreshApps()
{
    const QString serial = ui->serialBox->currentText().trimmed();
    if (serial.isEmpty()) {
        outLog(tr("no device"));
        return;
    }
    if (qsc::IDeviceManage::getInstance().getDevice(serial)) {
        outLog(tr("stop server first"));
        return;
    }

    m_refreshAppsBtn->setEnabled(false);
    m_refreshAppsBtn->setText("...");

    auto restoreRefreshButton = [this]() {
        m_refreshAppsBtn->setText(tr("refresh"));
        m_refreshAppsBtn->setEnabled(ui->videoSourceBox->currentIndex() == qsc::VIDEO_SOURCE_DISPLAY);
    };

    auto *pushAdb = new qsc::AdbProcess(this);
    connect(pushAdb, &qsc::AdbProcess::adbProcessResult, this,
            [this, pushAdb, serial, restoreRefreshButton](qsc::AdbProcess::ADB_EXEC_RESULT result) {
        if (result == qsc::AdbProcess::AER_SUCCESS_EXEC) {
            pushAdb->deleteLater();

            auto *listAdb = new qsc::AdbProcess(this);
            connect(listAdb, &qsc::AdbProcess::adbProcessResult, this,
                    [this, listAdb, restoreRefreshButton](qsc::AdbProcess::ADB_EXEC_RESULT listResult) {
                if (listResult == qsc::AdbProcess::AER_SUCCESS_START) {
                    return;
                }
                restoreRefreshButton();

                if (listResult != qsc::AdbProcess::AER_SUCCESS_EXEC) {
                    outLog(tr("app refresh failed"));
                    listAdb->deleteLater();
                    return;
                }

                const QString selected = m_startAppBox->currentData().toString().isEmpty()
                        ? m_startAppBox->currentText().trimmed()
                        : m_startAppBox->currentData().toString();
                const QString output = listAdb->getStdOut() + '\n' + listAdb->getErrorOut();
                const QRegularExpression pattern(
                        R"(^\s*[\*\-]\s+(.+?)\s+([A-Za-z0-9_]+(?:\.[A-Za-z0-9_]+)+)\s*$)",
                        QRegularExpression::MultilineOption);
                QRegularExpressionMatchIterator matches = pattern.globalMatch(output);

                m_startAppBox->clear();
                m_startAppBox->addItem(QString(), QString());
                int appCount = 0;
                while (matches.hasNext()) {
                    const QRegularExpressionMatch match = matches.next();
                    const QString name = match.captured(1).trimmed();
                    const QString packageName = match.captured(2);
                    m_startAppBox->addItem(QString("%1 (%2)").arg(name, packageName), packageName);
                    ++appCount;
                }

                const int selectedIndex = m_startAppBox->findData(selected);
                if (selectedIndex >= 0) {
                    m_startAppBox->setCurrentIndex(selectedIndex);
                } else {
                    m_startAppBox->setEditText(selected);
                }
                outLog(appCount ? tr("apps refreshed") : tr("no launchable app"));
                listAdb->deleteLater();
            });

            QStringList args;
            args << "shell";
            args << QString("CLASSPATH=%1").arg(Config::getInstance().getServerPath());
            args << "app_process" << "/" << "com.genymobile.scrcpy.Server" << "4.1";
            args << "list_apps=true" << "log_level=info";
            listAdb->execute(serial, args);
        } else if (result == qsc::AdbProcess::AER_ERROR_EXEC
                   || result == qsc::AdbProcess::AER_ERROR_START
                   || result == qsc::AdbProcess::AER_ERROR_MISSING_BINARY) {
            restoreRefreshButton();
            outLog(tr("app refresh failed"));
            pushAdb->deleteLater();
        }
    });
    pushAdb->push(serial, getServerPath(), Config::getInstance().getServerPath());
}

// ---------------------------------------------------------------------------
// App management page: batch install APK files / batch uninstall device apps.
// adb commands run one at a time (the shared adb server serialises anyway);
// every step updates the progress bar, the per-item status and the log.
// ---------------------------------------------------------------------------

namespace {

const char *kStatusIdle = "#b4b4b4";
const char *kStatusRunning = "#e0a030";
const char *kStatusOk = "#4ec9b0";
const char *kStatusFail = "#e05252";

void makeCheckableItem(QListWidgetItem *item)
{
    item->setFlags(item->flags() | Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
    item->setCheckState(Qt::Checked);
}

// 把一段 adb 输出压成一行，放到日志/状态里用
QString compactOutput(const QString &output, int maxLength = 160)
{
    QString text = output.simplified();
    if (text.size() > maxLength) {
        text = text.left(maxLength) + "...";
    }
    return text;
}

} // namespace

void Dialog::initAppManageUi(QWidget *parent)
{
    auto *layout = new QVBoxLayout(parent);
    layout->setContentsMargins(0, 0, 0, 0);

    // --- 目标设备：安装/卸载都装到这台设备上，与“USB线”区域的序列号下拉框联动 ---
    auto *targetRow = new QHBoxLayout();
    targetRow->addWidget(new QLabel(tr("Target device:"), parent));
    m_appTargetDeviceBox = new QComboBox(parent);
    m_appTargetDeviceBox->setToolTip(tr("Install and uninstall operate on this device."));
    targetRow->addWidget(m_appTargetDeviceBox, 1);
    layout->addLayout(targetRow);

    // --- 待安装 APK 列表 ---
    auto *installGroup = new QGroupBox(tr("Batch install (APK)"), parent);
    auto *installLayout = new QVBoxLayout(installGroup);
    auto *installHint = new QLabel(tr("Checked APKs are force-installed (adb install -r). If the overwrite is rejected "
                                      "because of a signature conflict (debug vs. release), the old app is uninstalled "
                                      "and the APK reinstalled automatically."), installGroup);
    installHint->setWordWrap(true);
    installLayout->addWidget(installHint);

    m_apkList = new QListWidget(installGroup);
    m_apkList->setSelectionMode(QAbstractItemView::NoSelection);
    m_apkList->setAlternatingRowColors(true);
    installLayout->addWidget(m_apkList, 1);

    auto *installBtns = new QHBoxLayout();
    m_addApkBtn = new QPushButton(tr("Add APK..."), installGroup);
    m_clearApkBtn = new QPushButton(tr("Clear"), installGroup);
    m_installApkBtn = new QPushButton(tr("Install (0)"), installGroup);
    installBtns->addWidget(m_addApkBtn);
    installBtns->addWidget(m_clearApkBtn);
    installBtns->addStretch();
    installBtns->addWidget(m_installApkBtn);
    installLayout->addLayout(installBtns);
    layout->addWidget(installGroup, 1);

    // --- 设备已安装应用列表 ---
    auto *deviceGroup = new QGroupBox(tr("Uninstall apps"), parent);
    auto *deviceLayout = new QVBoxLayout(deviceGroup);
    auto *deviceTop = new QHBoxLayout();
    deviceTop->addWidget(new QLabel(tr("User:"), deviceGroup));
    m_appTargetUserBox = new QComboBox(deviceGroup);
    m_appTargetUserBox->setToolTip(tr("Android user the apps are uninstalled from."));
    deviceTop->addWidget(m_appTargetUserBox, 1);
    m_refreshDeviceAppsBtn = new QPushButton(tr("Refresh"), deviceGroup);
    deviceTop->addWidget(m_refreshDeviceAppsBtn);
    deviceLayout->addLayout(deviceTop);

    // 包名搜索：按关键词实时过滤下面的应用列表（大小写不敏感，清空恢复全部）
    m_appSearchEdit = new QLineEdit(deviceGroup);
    m_appSearchEdit->setPlaceholderText(tr("Search package..."));
    m_appSearchEdit->setClearButtonEnabled(true);
    deviceLayout->addWidget(m_appSearchEdit);
    connect(m_appSearchEdit, &QLineEdit::textChanged, this, [this]() { applyAppListFilter(); });

    m_deviceAppList = new QListWidget(deviceGroup);
    m_deviceAppList->setAlternatingRowColors(true);
    deviceLayout->addWidget(m_deviceAppList, 1);

    auto *deviceBtns = new QHBoxLayout();
    m_selectAllAppsBtn = new QPushButton(tr("Select all"), deviceGroup);
    m_uninstallAppsBtn = new QPushButton(tr("Uninstall (0)"), deviceGroup);
    deviceBtns->addWidget(m_selectAllAppsBtn);
    deviceBtns->addStretch();
    deviceBtns->addWidget(m_uninstallAppsBtn);
    deviceLayout->addLayout(deviceBtns);
    layout->addWidget(deviceGroup, 1);

    // --- 进度 / 状态 / 日志 ---
    m_appManageProgress = new QProgressBar(parent);
    m_appManageProgress->setRange(0, 100);
    m_appManageProgress->setValue(0);
    m_appManageProgress->setFormat("%v / %m");
    layout->addWidget(m_appManageProgress);

    m_appManageStatus = new QLabel(tr("Ready"), parent);
    m_appManageStatus->setWordWrap(true);
    layout->addWidget(m_appManageStatus);

    m_appManageLog = new QPlainTextEdit(parent);
    m_appManageLog->setReadOnly(true);
    m_appManageLog->setMaximumHeight(80);
    m_appManageLog->setPlaceholderText(tr("Operation log"));
    layout->addWidget(m_appManageLog);

    connect(m_addApkBtn, &QPushButton::clicked, this, [this]() {
        const QStringList files = QFileDialog::getOpenFileNames(this, tr("Select APK files"), QString(),
                                                                tr("Android packages (*.apk)"));
        if (!files.isEmpty()) {
            loadApksIntoList(files);
        }
    });
    connect(m_clearApkBtn, &QPushButton::clicked, this, [this]() {
        if (m_appManageBusy) {
            return;
        }
        m_apkList->clear();
        m_appManageProgress->setRange(0, 100);
        m_appManageProgress->setValue(0);
        m_appManageStatus->setText(tr("Ready"));
        setAppManageBusy(false);
    });
    connect(m_installApkBtn, &QPushButton::clicked, this, &Dialog::startBatchInstall);
    connect(m_refreshDeviceAppsBtn, &QPushButton::clicked, this, &Dialog::refreshDeviceApps);

    // 目标设备下拉框与主界面 serialBox 双向同步：本页直接换设备 =
    // 把 serialBox 切到同一项（serialBox 的 currentIndexChanged 会清掉旧设备的应用列表）
    connect(m_appTargetDeviceBox, &QComboBox::currentTextChanged, this, [this](const QString &text) {
        const QString serial = text.trimmed();
        if (serial.isEmpty() || m_userBoxUpdating) {
            return;
        }
        // 批量安装/卸载或刷新应用列表期间，目标设备锁定为正在操作的那台
        if ((m_appManageBusy || m_refreshingDeviceApps) && !m_appManageSerial.isEmpty()) {
            if (serial != m_appManageSerial) {
                syncAppTargetDeviceBox();
            }
            return;
        }
        m_lastSelectedSerial = serial;
        if (ui->serialBox->currentText().trimmed() != serial) {
            ui->serialBox->setCurrentText(serial);
        }
    });
    // serialBox 变化（刷新设备列表/换设备）时把本页下拉框镜像成同一份设备清单
    connect(ui->serialBox, &QComboBox::currentTextChanged, this, [this](const QString &text) {
        syncAppTargetDeviceBox();
        on_serialBox_currentIndexChanged(text);
        if (!(m_appManageBusy || m_refreshingDeviceApps) && !text.trimmed().isEmpty()) {
            m_lastSelectedSerial = text.trimmed();
        }
    });

    connect(m_selectAllAppsBtn, &QPushButton::clicked, this, [this]() {
        if (m_appManageBusy || m_deviceAppList->count() == 0) {
            return;
        }
        // 只统计可见行：搜索过滤后“全选”只作用于当前筛出的包，隐藏行的勾选不动
        bool allChecked = true;
        for (int i = 0; i < m_deviceAppList->count(); ++i) {
            if (m_deviceAppList->isRowHidden(i)) {
                continue;
            }
            if (m_deviceAppList->item(i)->checkState() != Qt::Checked) {
                allChecked = false;
                break;
            }
        }
        const Qt::CheckState state = allChecked ? Qt::Unchecked : Qt::Checked;
        m_deviceAppList->blockSignals(true);
        for (int i = 0; i < m_deviceAppList->count(); ++i) {
            if (m_deviceAppList->isRowHidden(i)) {
                continue;
            }
            m_deviceAppList->item(i)->setCheckState(state);
        }
        m_deviceAppList->blockSignals(false);
        setAppManageBusy(false);
    });
    connect(m_uninstallAppsBtn, &QPushButton::clicked, this, &Dialog::startBatchUninstall);
    connect(m_appTargetUserBox, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        // 切换用户后重新拉取该用户下的应用列表（构造/刷新填充时 blockSignals 过，不会误触发）
        if (m_appManageBusy || m_refreshingDeviceApps || m_appManageSerial.isEmpty()
            || m_appManageSerial != ui->serialBox->currentText().trimmed() || m_userBoxUpdating) {
            return;
        }
        loadDeviceAppsForUser();
    });
    connect(m_apkList, &QListWidget::itemChanged, this, [this]() {
        if (!m_appManageBusy) {
            setAppManageBusy(false);
        }
    });
    connect(m_deviceAppList, &QListWidget::itemChanged, this, [this]() {
        if (!m_appManageBusy) {
            setAppManageBusy(false);
        }
    });

    setAppManageBusy(false);
}

void Dialog::setAppManageBusy(bool busy)
{
    m_appManageBusy = busy;
    if (!m_apkList || !m_deviceAppList) {
        return;
    }

    int apkChecked = 0;
    for (int i = 0; i < m_apkList->count(); ++i) {
        if (m_apkList->item(i)->checkState() == Qt::Checked) {
            ++apkChecked;
        }
    }
    int appChecked = 0;
    for (int i = 0; i < m_deviceAppList->count(); ++i) {
        if (m_deviceAppList->item(i)->checkState() == Qt::Checked) {
            ++appChecked;
        }
    }

    if (m_addApkBtn) m_addApkBtn->setEnabled(!busy);
    if (m_clearApkBtn) m_clearApkBtn->setEnabled(!busy);
    if (m_refreshDeviceAppsBtn) m_refreshDeviceAppsBtn->setEnabled(!busy && !m_refreshingDeviceApps);
    if (m_selectAllAppsBtn) m_selectAllAppsBtn->setEnabled(!busy);
    if (m_appTargetUserBox) m_appTargetUserBox->setEnabled(!busy);
    if (m_appTargetDeviceBox) m_appTargetDeviceBox->setEnabled(!busy);
    if (m_appSearchEdit) m_appSearchEdit->setEnabled(!busy);
    m_apkList->setEnabled(!busy);
    m_deviceAppList->setEnabled(!busy);
    if (m_installApkBtn) {
        m_installApkBtn->setText(tr("Install (%1)").arg(apkChecked));
        m_installApkBtn->setEnabled(!busy && apkChecked > 0);
    }
    if (m_uninstallAppsBtn) {
        m_uninstallAppsBtn->setText(tr("Uninstall (%1)").arg(appChecked));
        m_uninstallAppsBtn->setEnabled(!busy && appChecked > 0);
    }
}

void Dialog::loadApksIntoList(const QStringList &files)
{
    for (const QString &file : files) {
        const QFileInfo info(file);
        if (!info.isFile() || info.suffix().compare("apk", Qt::CaseInsensitive) != 0) {
            continue;
        }
        const QString absolute = info.absoluteFilePath();
        bool exists = false;
        for (int i = 0; i < m_apkList->count(); ++i) {
            if (m_apkList->item(i)->data(Qt::UserRole).toString() == absolute) {
                exists = true;
                break;
            }
        }
        if (exists) {
            continue;
        }
        m_apkList->blockSignals(true);
        auto *item = new QListWidgetItem(info.fileName());
        item->setData(Qt::UserRole, absolute);
        makeCheckableItem(item);
        item->setToolTip(absolute);
        item->setForeground(QBrush(QColor(kStatusIdle)));
        m_apkList->addItem(item);
        m_apkList->blockSignals(false);
    }
    setAppManageBusy(false);
}

void Dialog::setApkItemStatus(const QString &file, const QString &text, const QString &color)
{
    for (int i = 0; i < m_apkList->count(); ++i) {
        QListWidgetItem *item = m_apkList->item(i);
        if (item->data(Qt::UserRole).toString() != file) {
            continue;
        }
        m_apkList->blockSignals(true);
        item->setText(QString("%1  [%2]").arg(QFileInfo(file).fileName(), text));
        item->setForeground(QBrush(QColor(color)));
        m_apkList->blockSignals(false);
        return;
    }
}

void Dialog::logAppManage(const QString &text)
{
    if (m_appManageLog) {
        m_appManageLog->appendPlainText(text);
    }
}

void Dialog::setPkgItemStatus(const QString &pkg, const QString &text, const QString &color)
{
    for (int i = 0; i < m_deviceAppList->count(); ++i) {
        QListWidgetItem *item = m_deviceAppList->item(i);
        if (item->data(Qt::UserRole).toString() != pkg) {
            continue;
        }
        m_deviceAppList->blockSignals(true);
        item->setText(QString("%1  [%2]").arg(pkg, text));
        item->setForeground(QBrush(QColor(color)));
        m_deviceAppList->blockSignals(false);
        return;
    }
}

// 读取一个 APK 的包名：优先用系统自带的 aapt（PATH 或 Android SDK），
// 找不到 aapt 时退回 `adb install` 失败输出里带出的包名。
// 返回空串表示暂时无法获知。
QString Dialog::apkPackageName(const QString &apkFile) const
{
    const QString aapt = findAaptPath();
    if (!aapt.isEmpty()) {
        QProcess process;
        process.setProcessChannelMode(QProcess::MergedChannels);
        process.start(aapt, QStringList() << "dump" << "badging" << apkFile);
        if (process.waitForFinished(15000)) {
            const QString out = QString::fromLocal8Bit(process.readAll());
            const QRegularExpression re("package:\\s*name='([^']+)'");
            const QRegularExpressionMatch m = re.match(out);
            if (m.hasMatch()) {
                return m.captured(1);
            }
        }
    }
    return QString();
}

QString Dialog::findAaptPath() const
{
    // 候选：环境变量、PATH 上的 aapt / aapt2、Android SDK 各 build-tools 版本
    const QString env = QString::fromLocal8Bit(qgetenv("QTSCRCPY_AAPT_PATH"));
    if (!env.isEmpty() && QFileInfo(env).isFile()) {
        return env;
    }
    const QStringList names = QStringList() << "aapt" << "aapt2";
    const QString pathEnv = QString::fromLocal8Bit(qgetenv("PATH"));
    for (const QString &dir : pathEnv.split(QDir::listSeparator(), Qt::SkipEmptyParts)) {
        for (const QString &name : names) {
            const QString candidate = dir + "/" + name;
            if (QFileInfo(candidate).isFile()) {
                return candidate;
            }
        }
    }

    QStringList sdkRoots;
    const QString sdkRoot = QString::fromLocal8Bit(qgetenv("ANDROID_HOME"));
    const QString sdkRoot2 = QString::fromLocal8Bit(qgetenv("ANDROID_SDK_ROOT"));
    if (!sdkRoot.isEmpty()) sdkRoots << sdkRoot;
    if (!sdkRoot2.isEmpty()) sdkRoots << sdkRoot2;
    const QString home = QDir::homePath();
    sdkRoots << home + "/Library/Android/sdk" << home + "/Android/Sdk" << home + "/AppData/Local/Android/Sdk"
             << home + "/android-sdk";
    for (const QString &root : sdkRoots) {
        const QDir buildTools(root + "/build-tools");
        if (!buildTools.exists()) {
            continue;
        }
        const QStringList versions = buildTools.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed);
        for (const QString &version : versions) {
            const QString candidate = buildTools.filePath(version + "/aapt");
#ifdef Q_OS_WIN32
            const QString candidateExe = candidate + ".exe";
            if (QFileInfo(candidateExe).isFile()) return candidateExe;
#endif
            if (QFileInfo(candidate).isFile()) return candidate;
        }
    }
    return QString();
}

void Dialog::startBatchInstall()
{
    if (m_appManageBusy || m_refreshingDeviceApps) {
        return;
    }
    const QString serial = (m_appTargetDeviceBox ? m_appTargetDeviceBox->currentText().trimmed()
                                                 : ui->serialBox->currentText().trimmed());
    if (serial.isEmpty()) {
        m_appManageStatus->setText(tr("No device selected"));
        return;
    }

    m_installQueue.clear();
    for (int i = 0; i < m_apkList->count(); ++i) {
        QListWidgetItem *item = m_apkList->item(i);
        if (item->checkState() == Qt::Checked) {
            m_installQueue.append(item->data(Qt::UserRole).toString());
        }
    }
    if (m_installQueue.isEmpty()) {
        return;
    }

    m_appManageSerial = serial;
    m_lastSelectedSerial = serial;
    m_installDone = 0;
    m_installOk = 0;
    m_installFail = 0;
    m_appManageProgress->setRange(0, m_installQueue.size());
    m_appManageProgress->setValue(0);
    m_appManageLog->clear();
    setAppManageBusy(true);
    m_appManageStatus->setText(tr("Installing %1 APK(s)...").arg(m_installQueue.size()));
    runNextInstall();
}

void Dialog::runNextInstall()
{
    if (m_installQueue.isEmpty()) {
        m_appManageStatus->setText(tr("Install finished: %1 succeeded, %2 failed").arg(m_installOk).arg(m_installFail));
        m_appManageProgress->setValue(m_appManageProgress->maximum());
        setAppManageBusy(false);
        return;
    }

    const QString apk = m_installQueue.takeFirst();
    // 包名用于签名冲突时“卸载再装”：能提前拿到就拿到
    const QString pkg = apkPackageName(apk);
    setApkItemStatus(apk, tr("installing..."), kStatusRunning);
    logAppManage(QString("adb -s %1 install -r %2").arg(m_appManageSerial, QFileInfo(apk).fileName()));
    runInstallStage(apk, pkg, AppCommands::InstallStageReplace);
}

void Dialog::runInstallStage(const QString &apkFile, const QString &pkg, int stage)
{
    const QString adb = resolveAdbPath();
    if (adb.isEmpty()) {
        ++m_installDone;
        ++m_installFail;
        setApkItemStatus(apkFile, tr("failed: adb not found"), kStatusFail);
        m_appManageProgress->setValue(m_installDone);
        runNextInstall();
        return;
    }

    auto *process = new QProcess(this);
    process->setProcessChannelMode(QProcess::MergedChannels);
    QStringList fullArgs;
    fullArgs << "-s" << m_appManageSerial << AppCommands::installArgs(static_cast<AppCommands::InstallStage>(stage), apkFile);

    // 超大 APK 安装时间很长，但不能无限挂起
    QTimer *watchdog = new QTimer(process);
    watchdog->setSingleShot(true);
    connect(watchdog, &QTimer::timeout, process, [process]() {
        if (process->state() != QProcess::NotRunning) {
            process->kill();
        }
    });
    watchdog->start(15 * 60 * 1000);

    connect(process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, process, apkFile, pkg, stage](int exitCode, QProcess::ExitStatus status) {
        const QString output = QString::fromLocal8Bit(process->readAll()).trimmed();
        process->deleteLater();
        const bool success = status == QProcess::NormalExit && exitCode == 0
                && AppCommands::isInstallSuccess(output);
        logAppManage("  " + compactOutput(output));
        finishInstallStep(success, apkFile, pkg, stage, output);
    });
    connect(process, &QProcess::errorOccurred, this, [this, process, apkFile, pkg, stage](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            process->deleteLater();
            finishInstallStep(false, apkFile, pkg, stage, QString("failed to start adb"));
        }
    });

    process->start(adb, fullArgs);
}

void Dialog::finishInstallStep(bool success, const QString &apkFile, const QString &pkg, int stage,
                               const QString &output)
{
    if (success) {
        ++m_installDone;
        ++m_installOk;
        setApkItemStatus(apkFile, tr("installed"), kStatusOk);
        m_appManageProgress->setValue(m_installDone);
        runNextInstall();
        return;
    }

    // 签名冲突（debug 与 release 互相覆盖的典型情况）：卸载旧版后重装。
    // 先按输出里的包名（若有）或 aapt 解析到的包名做整包卸载；多用户下整包卸载
    // 不可用时退到当前用户卸载 —— 见 runUninstallForInstall()。
    if (AppCommands::isSignatureConflictOutput(output)) {
        const QString targetPkg = pkg.isEmpty() ? AppCommands::packageNameFromInstallFailure(output) : pkg;
        if (!targetPkg.isEmpty()) {
            logAppManage(tr("Signature conflict: uninstalling %1 and installing again").arg(targetPkg));
            setApkItemStatus(apkFile, tr("signature conflict, reinstalling..."), kStatusRunning);
            m_uninstallCurrentPkg = targetPkg;
            m_uninstallInstallApk = apkFile;
            m_uninstallStep = 0;
            runUninstallForInstall();
            return;
        }
    }

    // 降级重试：版本降级 → -d；测试包限制 → -t；两者同时出现 → -t -d。
    // 致命错误（空间不足、APK 损坏等）重试没有意义，直接失败。
    if (!AppCommands::isFatalInstallFailure(output)) {
        const bool downgrade = AppCommands::isVersionDowngradeOutput(output);
        const bool testOnly = AppCommands::isTestOnlyOutput(output);
        if (downgrade && testOnly && stage < AppCommands::InstallStageTestAndDowngrade) {
            setApkItemStatus(apkFile, tr("retrying with -t -d..."), kStatusRunning);
            runInstallStage(apkFile, pkg, AppCommands::InstallStageTestAndDowngrade);
            return;
        }
        if (downgrade && stage < AppCommands::InstallStageDowngrade) {
            setApkItemStatus(apkFile, tr("retrying with -d..."), kStatusRunning);
            runInstallStage(apkFile, pkg, AppCommands::InstallStageDowngrade);
            return;
        }
        if (testOnly && stage < AppCommands::InstallStageTest) {
            setApkItemStatus(apkFile, tr("retrying with -t..."), kStatusRunning);
            runInstallStage(apkFile, pkg, AppCommands::InstallStageTest);
            return;
        }
    }

    ++m_installDone;
    ++m_installFail;
    const QString reason = AppCommands::installFailureReason(output);
    setApkItemStatus(apkFile, tr("failed: %1").arg(reason), kStatusFail);
    logAppManage(tr("Install failed: %1 - %2").arg(QFileInfo(apkFile).fileName(), reason));
    m_appManageProgress->setValue(m_installDone);
    runNextInstall();
}

// ---------------------------------------------------------------------------
// “卸载旧版后重装” 子流程（签名冲突）
// ---------------------------------------------------------------------------

void Dialog::runUninstallForInstall()
{
    const QString adb = resolveAdbPath();
    const QString pkg = m_uninstallCurrentPkg;
    const QString apk = m_uninstallInstallApk;
    if (adb.isEmpty()) {
        ++m_installDone;
        ++m_installFail;
        setApkItemStatus(apk, tr("failed: adb not found"), kStatusFail);
        m_appManageProgress->setValue(m_installDone);
        runNextInstall();
        return;
    }

    auto *process = new QProcess(this);
    process->setProcessChannelMode(QProcess::MergedChannels);
    QStringList fullArgs;
    fullArgs << "-s" << m_appManageSerial;
    // 第 0 步：整包卸载；第 1 步：换 --user 卸载（多用户设备上该包装在其它的用户下时）
    if (m_uninstallStep == 0) {
        fullArgs << AppCommands::uninstallArgs(pkg);
    } else {
        fullArgs << AppCommands::uninstallArgs(pkg, m_uninstallUserId);
    }

    connect(process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, process, pkg, apk](int, QProcess::ExitStatus) {
        const QString output = QString::fromLocal8Bit(process->readAll()).trimmed();
        process->deleteLater();
        const AppCommands::UninstallResult result = AppCommands::parseUninstallOutput(pkg, output);
        logAppManage(QString("  uninstall %1 -> %2").arg(pkg, compactOutput(output)));

        if (result.outcome == AppCommands::UninstallSuccess
            || result.outcome == AppCommands::UninstallNotFound) {
            // 旧版已卸载（或本就不存在），重新安装（不带 -r，因为已经没有了）
            setApkItemStatus(apk, tr("reinstalling..."), kStatusRunning);
            logAppManage(tr("Reinstalling %1").arg(QFileInfo(apk).fileName()));
            runReinstallAfterUninstall();
            return;
        }

        if (m_uninstallStep == 0) {
            m_uninstallStep = 1;
            m_uninstallUserId = currentUserId();
            runUninstallForInstall();
            return;
        }

        ++m_installDone;
        ++m_installFail;
        const QString reason = AppCommands::uninstallFailureReason(result.outcome, output);
        setApkItemStatus(apk, tr("failed: %1").arg(reason), kStatusFail);
        logAppManage(tr("Install failed: could not uninstall %1: %2").arg(pkg, reason));
        m_appManageProgress->setValue(m_installDone);
        runNextInstall();
    });
    connect(process, &QProcess::errorOccurred, this, [this, process, apk](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            process->deleteLater();
            ++m_installDone;
            ++m_installFail;
            setApkItemStatus(apk, tr("failed: cannot run adb"), kStatusFail);
            m_appManageProgress->setValue(m_installDone);
            runNextInstall();
        }
    });
    process->start(adb, fullArgs);
}

void Dialog::runReinstallAfterUninstall()
{
    const QString adb = resolveAdbPath();
    const QString apk = m_uninstallInstallApk;
    if (adb.isEmpty()) {
        ++m_installDone;
        ++m_installFail;
        setApkItemStatus(apk, tr("failed: adb not found"), kStatusFail);
        m_appManageProgress->setValue(m_installDone);
        runNextInstall();
        return;
    }

    auto *process = new QProcess(this);
    process->setProcessChannelMode(QProcess::MergedChannels);
    QStringList fullArgs;
    fullArgs << "-s" << m_appManageSerial << "install" << "-r" << apk;

    connect(process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, process, apk](int exitCode, QProcess::ExitStatus status) {
        const QString output = QString::fromLocal8Bit(process->readAll()).trimmed();
        process->deleteLater();
        logAppManage("  install -> " + compactOutput(output));
        const bool success = status == QProcess::NormalExit && exitCode == 0
                && AppCommands::isInstallSuccess(output);
        ++m_installDone;
        if (success) {
            ++m_installOk;
            setApkItemStatus(apk, tr("installed"), kStatusOk);
        } else {
            ++m_installFail;
            setApkItemStatus(apk, tr("failed: %1").arg(AppCommands::installFailureReason(output)), kStatusFail);
        }
        m_appManageProgress->setValue(m_installDone);
        runNextInstall();
    });
    connect(process, &QProcess::errorOccurred, this, [this, process, apk](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            process->deleteLater();
            ++m_installDone;
            ++m_installFail;
            setApkItemStatus(apk, tr("failed: cannot run adb"), kStatusFail);
            m_appManageProgress->setValue(m_installDone);
            runNextInstall();
        }
    });
    process->start(adb, fullArgs);
}

int Dialog::currentUserId()
{
    // 当前前台用户：am get-current-user（Android 7+）; 拿不到就用 0
    const QString adb = resolveAdbPath();
    if (!adb.isEmpty()) {
        QProcess process;
        process.start(adb, QStringList() << "-s" << m_appManageSerial << "shell" << "am" << "get-current-user");
        if (process.waitForFinished(5000)) {
            const QString out = QString::fromLocal8Bit(process.readAll()).trimmed();
            bool ok = false;
            const int id = out.toInt(&ok);
            if (ok) {
                return id;
            }
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------
// 设备应用列表 / 用户列表
// ---------------------------------------------------------------------------

void Dialog::refreshDeviceApps()
{
    if (m_appManageBusy || m_refreshingDeviceApps) {
        return;
    }
    const QString serial = (m_appTargetDeviceBox ? m_appTargetDeviceBox->currentText().trimmed()
                                                 : ui->serialBox->currentText().trimmed());
    if (serial.isEmpty()) {
        m_appManageStatus->setText(tr("No device selected"));
        return;
    }
    const QString adb = resolveAdbPath();
    if (adb.isEmpty()) {
        m_appManageStatus->setText(tr("adb not found"));
        return;
    }

    m_appManageSerial = serial;
    m_lastSelectedSerial = serial;
    m_refreshingDeviceApps = true;
    m_appManageStatus->setText(tr("Refreshing app list..."));

    // 1) pm list users → 填充用户下拉框
    // 2) pm list packages --user <current> → 填充应用列表
    runShellCapture(serial, "pm list users", [this, serial](bool ok, const QString &out) {
        if (m_appManageSerial != serial) {
            return;
        }
        if (ok) {
            const QList<AppCommands::AndroidUser> users = AppCommands::parseUsers(out);
            const int previous = m_appTargetUserBox->currentData().toInt();
            m_userBoxUpdating = true;
            m_appTargetUserBox->blockSignals(true);
            m_appTargetUserBox->clear();
            for (const AppCommands::AndroidUser &user : users) {
                m_appTargetUserBox->addItem(QString("%1: %2%3").arg(user.id).arg(user.name,
                        user.running ? tr(" (current)") : QString()), user.id);
            }
            if (m_appTargetUserBox->count() == 0) {
                m_appTargetUserBox->addItem("0", 0);
            }
            const int idx = m_appTargetUserBox->findData(previous);
            m_appTargetUserBox->setCurrentIndex(idx >= 0 ? idx : 0);
            m_appTargetUserBox->blockSignals(false);
            m_userBoxUpdating = false;
        }
        loadDeviceAppsForUser();
    });
}

void Dialog::loadDeviceAppsForUser()
{
    const int userId = m_appTargetUserBox->currentData().toInt();
    const QString serial = m_appManageSerial;
    if (serial.isEmpty()) {
        m_refreshingDeviceApps = false;
        return;
    }
    m_refreshingDeviceApps = true;
    if (m_refreshDeviceAppsBtn) {
        m_refreshDeviceAppsBtn->setEnabled(false);
    }
    runShellCapture(serial,
                    QString("pm list packages --user %1").arg(userId),
                    [this, userId, serial](bool ok, const QString &out) {
        if (m_appManageSerial != serial) {
            return;
        }
        m_refreshingDeviceApps = false;
        if (m_refreshDeviceAppsBtn) {
            m_refreshDeviceAppsBtn->setEnabled(true);
        }
        if (!ok) {
            m_appManageStatus->setText(tr("Failed to list device apps"));
            setAppManageBusy(false);
            return;
        }
        QStringList packages = AppCommands::parsePackageList(out);
        m_deviceAppList->clear();
        for (const QString &pkg : packages) {
            auto *item = new QListWidgetItem(pkg);
            item->setData(Qt::UserRole, pkg);
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
            item->setCheckState(Qt::Unchecked);
            item->setForeground(QBrush(QColor(kStatusIdle)));
            m_deviceAppList->addItem(item);
        }
        m_appManageStatus->setText(tr("Loaded %1 app(s) for user %2").arg(m_deviceAppList->count()).arg(userId));
        // 新列表灌进来后按当前搜索词过滤一次（加载前先清空搜索，避免旧关键词掩盖新列表）
        if (m_appSearchEdit && !m_appSearchEdit->text().isEmpty()) {
            m_appSearchEdit->clear();
        }
        applyAppListFilter();
        setAppManageBusy(false);
    });
}

// 按搜索框关键词过滤设备应用列表：只隐藏行，不动条目，勾选状态原样保留
void Dialog::applyAppListFilter()
{
    if (!m_deviceAppList) {
        return;
    }
    const QString keyword = m_appSearchEdit ? m_appSearchEdit->text().trimmed() : QString();
    for (int i = 0; i < m_deviceAppList->count(); ++i) {
        QListWidgetItem *item = m_deviceAppList->item(i);
        if (keyword.isEmpty()) {
            m_deviceAppList->setRowHidden(i, false);
            continue;
        }
        // 包名存于 UserRole（与显示文本一致），显示文本也参与匹配以便日后带应用名
        const QString pkg = item->data(Qt::UserRole).toString();
        const bool hit = pkg.contains(keyword, Qt::CaseInsensitive)
                || item->text().contains(keyword, Qt::CaseInsensitive);
        m_deviceAppList->setRowHidden(i, !hit);
    }
}

// 设备切换/列表重建时清空搜索词，恢复完整列表
void Dialog::clearAppSearch()
{
    if (m_appSearchEdit && !m_appSearchEdit->text().isEmpty()) {
        m_appSearchEdit->clear(); // textChanged 会触发 applyAppListFilter
    } else {
        applyAppListFilter();
    }
}

// 直接执行一条 adb 命令并带回完整输出（阻塞短命令：pm list 之类）
void Dialog::runShellCapture(const QString &serial, const QString &argument, std::function<void(bool, const QString &)> done)
{
    const QString adb = resolveAdbPath();
    if (adb.isEmpty()) {
        done(false, QString());
        return;
    }
    auto *process = new QProcess(this);
    process->setProcessChannelMode(QProcess::MergedChannels);
    connect(process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [process, done](int exitCode, QProcess::ExitStatus status) {
        const QString out = QString::fromLocal8Bit(process->readAll()).trimmed();
        process->deleteLater();
        done(status == QProcess::NormalExit && exitCode == 0, out);
    });
    connect(process, &QProcess::errorOccurred, this, [process, done](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            process->deleteLater();
            done(false, QString());
        }
    });
    process->start(adb, QStringList() << "-s" << serial << "shell" << argument);
}

// ---------------------------------------------------------------------------
// 批量卸载
// ---------------------------------------------------------------------------

void Dialog::startBatchUninstall()
{
    if (m_appManageBusy || m_refreshingDeviceApps) {
        return;
    }
    const QString serial = (m_appTargetDeviceBox ? m_appTargetDeviceBox->currentText().trimmed()
                                                 : ui->serialBox->currentText().trimmed());
    if (serial.isEmpty()) {
        m_appManageStatus->setText(tr("No device selected"));
        return;
    }

    m_uninstallQueue.clear();
    for (int i = 0; i < m_deviceAppList->count(); ++i) {
        QListWidgetItem *item = m_deviceAppList->item(i);
        if (item->checkState() == Qt::Checked) {
            m_uninstallQueue.append(item->data(Qt::UserRole).toString());
        }
    }
    if (m_uninstallQueue.isEmpty()) {
        return;
    }

    m_appManageSerial = serial;
    m_lastSelectedSerial = serial;
    m_uninstallDone = 0;
    m_uninstallOk = 0;
    m_uninstallFail = 0;
    m_appManageProgress->setRange(0, m_uninstallQueue.size());
    m_appManageProgress->setValue(0);
    m_appManageLog->clear();
    setAppManageBusy(true);
    m_appManageStatus->setText(tr("Uninstalling %1 app(s)...").arg(m_uninstallQueue.size()));
    runNextUninstall();
}

void Dialog::runNextUninstall()
{
    if (m_uninstallQueue.isEmpty()) {
        m_appManageStatus->setText(tr("Uninstall finished: %1 succeeded, %2 failed").arg(m_uninstallOk).arg(m_uninstallFail));
        m_appManageProgress->setValue(m_appManageProgress->maximum());
        setAppManageBusy(false);
        return;
    }

    m_uninstallCurrentPkg = m_uninstallQueue.takeFirst();
    m_uninstallStep = 0;
    setPkgItemStatus(m_uninstallCurrentPkg, tr("uninstalling..."), kStatusRunning);
    logAppManage(QString("adb -s %1 uninstall %2").arg(m_appManageSerial, m_uninstallCurrentPkg));
    uninstallPackageStep(m_uninstallCurrentPkg, 0);
}

void Dialog::uninstallPackageStep(const QString &pkg, int step)
{
    const QString adb = resolveAdbPath();
    const int userId = m_appTargetUserBox ? m_appTargetUserBox->currentData().toInt() : 0;
    if (adb.isEmpty()) {
        ++m_uninstallDone;
        ++m_uninstallFail;
        setPkgItemStatus(pkg, tr("failed: adb not found"), kStatusFail);
        m_appManageProgress->setValue(m_uninstallDone);
        runNextUninstall();
        return;
    }

    // step 0: adb uninstall --user <selected user> <pkg>
    //   → 失败且是“该用户下没有”时，step 1 尝试不带 --user 的整包卸载
    //   （多用户设备上包可能装在别的用户下；整包卸载也被拒绝时如实反馈）
    auto *process = new QProcess(this);
    process->setProcessChannelMode(QProcess::MergedChannels);
    QStringList fullArgs;
    fullArgs << "-s" << m_appManageSerial;
    if (step == 0) {
        fullArgs << AppCommands::uninstallArgs(pkg, userId);
    } else {
        fullArgs << AppCommands::uninstallArgs(pkg);
    }

    connect(process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, process, pkg, step](int, QProcess::ExitStatus) {
        const QString output = QString::fromLocal8Bit(process->readAll()).trimmed();
        process->deleteLater();
        const AppCommands::UninstallResult result = AppCommands::parseUninstallOutput(pkg, output);
        logAppManage("  " + compactOutput(output));

        if (result.outcome == AppCommands::UninstallSuccess
            || result.outcome == AppCommands::UninstallNotFound) {
            ++m_uninstallDone;
            ++m_uninstallOk;
            setPkgItemStatus(pkg, tr("uninstalled"), kStatusOk);
            m_appManageProgress->setValue(m_uninstallDone);
            runNextUninstall();
            return;
        }

        // 该用户下没有这个包 / 其它可重试失败：换一种卸载方式再试一次
        if (step == 0 && AppCommands::isRetryableUninstall(result.outcome)) {
            logAppManage(tr("  retry uninstall without --user: %1").arg(pkg));
            uninstallPackageStep(pkg, 1);
            return;
        }

        ++m_uninstallDone;
        ++m_uninstallFail;
        const QString reason = AppCommands::uninstallFailureReason(result.outcome, output);
        setPkgItemStatus(pkg, tr("failed: %1").arg(reason), kStatusFail);
        logAppManage(tr("Uninstall failed: %1 - %2").arg(pkg, reason));
        m_appManageProgress->setValue(m_uninstallDone);
        runNextUninstall();
    });
    connect(process, &QProcess::errorOccurred, this, [this, process, pkg, step](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            if (step == 0) {
                process->deleteLater();
                uninstallPackageStep(pkg, 1);
            } else {
                process->deleteLater();
                ++m_uninstallDone;
                ++m_uninstallFail;
                setPkgItemStatus(pkg, tr("failed: cannot run adb"), kStatusFail);
                m_appManageProgress->setValue(m_uninstallDone);
                runNextUninstall();
            }
        }
    });
    process->start(adb, fullArgs);
}


void Dialog::on_stopServerBtn_clicked()
{
    if (qsc::IDeviceManage::getInstance().disconnectDevice(ui->serialBox->currentText().trimmed())) {
        outLog("stop server");
    }
}

void Dialog::on_wirelessConnectBtn_clicked()
{
    if (checkAdbRun()) {
        return;
    }
    QString addr = ui->deviceIpEdt->currentText().trimmed();
    if (addr.isEmpty()) {
        outLog("error: device ip is null", false);
        return;
    }

    if (!ui->devicePortEdt->currentText().isEmpty()) {
        addr += ":";
        addr += ui->devicePortEdt->currentText().trimmed();
    } else if (!ui->devicePortEdt->lineEdit()->placeholderText().isEmpty()) {
        addr += ":";
        addr += ui->devicePortEdt->lineEdit()->placeholderText().trimmed();
    } else {
        outLog("error: device port is null", false);
        return;
    }

    // 保存IP历史记录 - 只保存IP部分,不包含端口
    QString ip = addr.split(":").first();
    if (!ip.isEmpty()) {
        saveIpHistory(ip);
    }
    
    // 保存端口历史记录
    QString port = addr.split(":").last();
    if (!port.isEmpty() && port != ip) {
        savePortHistory(port);
    }

    // 记录完整地址，供下次启动自动重连
    Config::getInstance().saveDeviceHistory(addr);
    // 用户手动连回来，解除之前的断开抑制，允许它留在历史/自动重连
    m_reconnectSuppressed.remove(addr);

    outLog("wireless connect...", false);
    QStringList adbArgs;
    adbArgs << "connect";
    adbArgs << addr;
    executeAdb("", adbArgs, 10000);
}

void Dialog::on_startAdbdBtn_clicked()
{
    if (checkAdbRun()) {
        return;
    }
    outLog("start devices adbd...", false);
    // adb tcpip 5555
    QStringList adbArgs;
    adbArgs << "tcpip";
    adbArgs << "5555";
    executeAdb(ui->serialBox->currentText().trimmed(), adbArgs, 10000);
}

void Dialog::outLog(const QString &log, bool newLine)
{
    // avoid sub thread update ui
    QString backLog = log;
    QTimer::singleShot(0, this, [this, backLog, newLine]() {
        ui->outEdit->append(backLog);
        if (newLine) {
            ui->outEdit->append("<br/>");
        }
    });
}

bool Dialog::filterLog(const QString &log)
{
    if (log.contains("app_proces")) {
        return true;
    }
    if (log.contains("Unable to set geometry")) {
        return true;
    }
    return false;
}

bool Dialog::checkAdbRun()
{
    if (m_adb.isRuning()) {
        outLog("wait for the end of the current command to run");
    }
    return m_adb.isRuning();
}

void Dialog::executeAdb(const QString &serial, const QStringList &args, int timeoutMs)
{
    // 每次执行前重置看门狗：正常命令结束时会 stop，超时未结束说明这条 adb 挂住了
    m_adbWatchdog.stop();
    if (timeoutMs > 0) {
        m_adbWatchdog.start(timeoutMs);
    }
    m_adb.execute(serial, args);
}

void Dialog::onAdbWatchdogTimeout()
{
    m_adbWatchdog.stop();
    if (!m_adb.isRuning()) {
        return;
    }

    // adb connect 到不可达地址会挂 75 秒左右，期间所有按钮都会被 checkAdbRun() 挡下
    // （日志里只看到 “wait for the end of the current command to run”）。超时后强杀，
    // 让 m_adb 回到空闲状态；被 kill 后 QProcess 仍会发 finished，结果回调按失败处理。
    const QStringList args = m_adb.arguments();
    qWarning() << "adb command timed out:" << args.join(" ");
    m_adb.kill();
    outLog("adb command timed out, killed", false);
}

void Dialog::on_getIPBtn_clicked()
{
    if (checkAdbRun()) {
        return;
    }

    outLog("get ip...", false);
    // adb -s P7C0218510000537 shell ifconfig wlan0
    // or
    // adb -s P7C0218510000537 shell ip -f inet addr show wlan0
    QStringList adbArgs;
#if 0
    adbArgs << "shell";
    adbArgs << "ip";
    adbArgs << "-f";
    adbArgs << "inet";
    adbArgs << "addr";
    adbArgs << "show";
    adbArgs << "wlan0";
#else
    adbArgs << "shell";
    adbArgs << "ifconfig";
    adbArgs << "wlan0";
#endif
    executeAdb(ui->serialBox->currentText().trimmed(), adbArgs);
}

void Dialog::getIPbyIp()
{
    if (checkAdbRun()) {
        return;
    }

    QStringList adbArgs;
    adbArgs << "shell";
    adbArgs << "ip -o a";

    executeAdb(ui->serialBox->currentText().trimmed(), adbArgs);
}

void Dialog::onDeviceConnected(bool success, const QString &serial, const QString &deviceName, const QSize &size)
{
    Q_UNUSED(deviceName);
    if (!success) {
        return;
    }
    auto videoForm = new VideoForm(ui->framelessCheck->isChecked(), Config::getInstance().getSkin(), ui->showToolbar->isChecked(), ui->decodeModeBox->currentIndex());
    videoForm->setSerial(serial);

    qsc::IDeviceManage::getInstance().getDevice(serial)->setUserData(static_cast<void*>(videoForm));
    qsc::IDeviceManage::getInstance().getDevice(serial)->registerDeviceObserver(videoForm);


    videoForm->showFPS(ui->fpsCheck->isChecked());

    if (ui->alwaysTopCheck->isChecked()) {
        videoForm->staysOnTop();
    }

#ifndef Q_OS_WIN32
    // must be show before updateShowSize
    videoForm->show();
#endif
    QString name = Config::getInstance().getNickName(serial);
    if (name.isEmpty()) {
        name = Config::getInstance().getTitle();
    }
    videoForm->setWindowTitle(name + "-" + serial);
    videoForm->updateShowSize(size);

    bool deviceVer = size.height() > size.width();
    QRect rc = Config::getInstance().getRect(serial);
    bool rcVer = rc.height() > rc.width();
    // same width/height rate
    if (rc.isValid() && (deviceVer == rcVer)) {
        // mark: resize is for fix setGeometry magneticwidget bug
        videoForm->resize(rc.size());
        videoForm->setGeometry(rc);
    }

#ifdef Q_OS_WIN32
    // windows是show太早可以看到resize的过程
    QTimer::singleShot(200, videoForm, [videoForm](){videoForm->show();});
#endif

    GroupController::instance().addDevice(serial);
}

void Dialog::onDeviceDisconnected(QString serial)
{
    GroupController::instance().removeDevice(serial);
    auto device = qsc::IDeviceManage::getInstance().getDevice(serial);
    if (!device) {
        return;
    }
    auto data = device->getUserData();
    if (data) {
        VideoForm* vf = static_cast<VideoForm*>(data);
        qsc::IDeviceManage::getInstance().getDevice(serial)->deRegisterDeviceObserver(vf);
        vf->close();
        vf->deleteLater();
    }
}

void Dialog::on_wirelessDisConnectBtn_clicked()
{
    if (checkAdbRun()) {
        return;
    }
    QString addr = ui->deviceIpEdt->currentText().trimmed();
    outLog("wireless disconnect...", false);
    QStringList adbArgs;
    adbArgs << "disconnect";
    adbArgs << addr;
    executeAdb("", adbArgs);
}

void Dialog::on_selectRecordPathBtn_clicked()
{
    QFileDialog::Options options = QFileDialog::DontResolveSymlinks | QFileDialog::ShowDirsOnly;
    QString directory = QFileDialog::getExistingDirectory(this, tr("select path"), "", options);
    ui->recordPathEdt->setText(directory);
}

void Dialog::on_recordPathEdt_textChanged(const QString &arg1)
{
    ui->recordPathEdt->setToolTip(arg1.trimmed());
    ui->notDisplayCheck->setCheckable(!arg1.trimmed().isEmpty());
}

void Dialog::on_adbCommandBtn_clicked()
{
    execAdbCmd();
}

void Dialog::on_stopAdbBtn_clicked()
{
    m_adb.kill();
}

void Dialog::on_clearOut_clicked()
{
    ui->outEdit->clear();
}

void Dialog::on_stopAllServerBtn_clicked()
{
    qsc::IDeviceManage::getInstance().disconnectAllDevice();
}

void Dialog::on_refreshGameScriptBtn_clicked()
{
    ui->gameBox->clear();
    initializeKeyMapDirectory();
    const QDir userDir(getKeyMapPath());
    const QDir defaultDir(getDefaultKeyMapPath());
    if (!userDir.exists() && !defaultDir.exists()) {
        outLog("keymap directory not find", true);
        return;
    }
    QSet<QString> fileNames;
    const QList<QDir> directories {userDir, defaultDir};
    for (const QDir &dir : directories) {
        const QFileInfoList list = dir.entryInfoList(QStringList() << "*.json", QDir::Files | QDir::NoSymLinks);
        for (const QFileInfo &fileInfo : list) {
            if (!fileNames.contains(fileInfo.fileName())) {
                fileNames.insert(fileInfo.fileName());
                ui->gameBox->addItem(fileInfo.fileName());
            }
        }
    }
}

void Dialog::on_applyScriptBtn_clicked()
{
    auto curSerial = ui->serialBox->currentText().trimmed();
    auto device = qsc::IDeviceManage::getInstance().getDevice(curSerial);
    if (!device) {
        return;
    }

    device->updateScript(getGameScript(ui->gameBox->currentText()));
}

void Dialog::on_recordScreenCheck_clicked(bool checked)
{
    if (!checked) {
        return;
    }

    QString fileDir(ui->recordPathEdt->text().trimmed());
    if (fileDir.isEmpty()) {
        qWarning() << "please select record save path!!!";
        ui->recordScreenCheck->setChecked(false);
    }
}

void Dialog::on_usbConnectBtn_clicked()
{
    on_stopAllServerBtn_clicked();
    delayMs(200);
    on_updateDevice_clicked();
    delayMs(200);

    int firstUsbDevice = findDeviceFromeSerialBox(false);
    if (-1 == firstUsbDevice) {
        qWarning() << "No use device is found!";
        return;
    }
    ui->serialBox->setCurrentIndex(firstUsbDevice);

    on_startServerBtn_clicked();
}

int Dialog::findDeviceFromeSerialBox(bool wifi)
{
    QString regStr = "\\b(?:(?:25[0-5]|2[0-4][0-9]|[01]?[0-9][0-9]?)\\.){3}(?:25[0-5]|2[0-4][0-9]|[01]?[0-9][0-9]?)\\:([0-9]|[1-9]\\d|[1-9]\\d{2}|[1-9]\\d{3}|[1-5]\\d{4}|6[0-4]\\d{3}|65[0-4]\\d{2}|655[0-2]\\d|6553[0-5])\\b";
#if (QT_VERSION < QT_VERSION_CHECK(6, 0, 0))
    QRegExp regIP(regStr);
#else
    QRegularExpression regIP(regStr);
#endif
    for (int i = 0; i < ui->serialBox->count(); ++i) {
#if (QT_VERSION < QT_VERSION_CHECK(6, 0, 0))
        bool isWifi = regIP.exactMatch(ui->serialBox->itemText(i));
#else
        bool isWifi = regIP.match(ui->serialBox->itemText(i)).hasMatch();
#endif
        bool found = wifi ? isWifi : !isWifi;
        if (found) {
            return i;
        }
    }

    return -1;
}

void Dialog::on_wifiConnectBtn_clicked()
{
    on_stopAllServerBtn_clicked();
    delayMs(200);

    on_updateDevice_clicked();
    delayMs(200);

    int firstUsbDevice = findDeviceFromeSerialBox(false);
    if (-1 == firstUsbDevice) {
        qWarning() << "No use device is found!";
        return;
    }
    ui->serialBox->setCurrentIndex(firstUsbDevice);

    on_getIPBtn_clicked();
    delayMs(200);

    on_startAdbdBtn_clicked();
    delayMs(1000);

    on_wirelessConnectBtn_clicked();
    delayMs(2000);

    on_updateDevice_clicked();
    delayMs(200);

    int firstWifiDevice = findDeviceFromeSerialBox(true);
    if (-1 == firstWifiDevice) {
        qWarning() << "No wifi device is found!";
        return;
    }
    ui->serialBox->setCurrentIndex(firstWifiDevice);

    on_startServerBtn_clicked();
}

void Dialog::on_connectedPhoneList_itemDoubleClicked(QListWidgetItem *item)
{
    Q_UNUSED(item);
    // 刚点过这一行的“x”按钮，不再把这次双击当成连接
    if (m_ignoreNextDoubleClick) {
        m_ignoreNextDoubleClick = false;
        return;
    }
    if (ui->connectedPhoneList->currentRow() < 0
        || ui->connectedPhoneList->currentRow() >= ui->serialBox->count()) {
        return;
    }
    ui->serialBox->setCurrentIndex(ui->connectedPhoneList->currentRow());
    on_startServerBtn_clicked();
}

void Dialog::on_updateNameBtn_clicked()
{
    if (ui->serialBox->count() != 0) {
        if (ui->userNameEdt->text().isEmpty()) {
            Config::getInstance().setNickName(ui->serialBox->currentText(), "Phone");
        } else {
            Config::getInstance().setNickName(ui->serialBox->currentText(), ui->userNameEdt->text());
        }

        on_updateDevice_clicked();

        qDebug() << "Update OK!";
    } else {
        qWarning() << "No device is connected!";
    }
}

void Dialog::on_useSingleModeCheck_clicked()
{
    if (ui->useSingleModeCheck->isChecked()) {
        ui->rightWidget->hide();
    } else {
        ui->rightWidget->show();
    }

    adjustSize();
}

void Dialog::on_serialBox_currentIndexChanged(const QString &arg1)
{
    const QString serial = arg1.trimmed();
    // 批量安装/卸载或刷新应用列表期间，设备选择锁定为正在操作的那台，
    // 防止操作中途换设备导致命令发错设备或应用列表被清空
    if ((m_appManageBusy || m_refreshingDeviceApps) && !m_appManageSerial.isEmpty()
        && serial != m_appManageSerial) {
        const QSignalBlocker blocker(ui->serialBox);
        const int idx = ui->serialBox->findText(m_appManageSerial);
        if (idx >= 0) {
            ui->serialBox->setCurrentIndex(idx);
        }
        ui->userNameEdt->setText(Config::getInstance().getNickName(m_appManageSerial));
        return;
    }

    ui->userNameEdt->setText(Config::getInstance().getNickName(arg1));

    // 设备应用列表/用户下拉框属于之前选中的设备，切设备后作废，避免误卸载到别的设备
    if (m_deviceAppList && m_appManageSerial != arg1.trimmed()) {
        m_deviceAppList->clear();
        if (m_appTargetUserBox) {
            m_appTargetUserBox->clear();
        }
        clearAppSearch(); // 搜索词属于旧设备的列表，一并清掉
        m_appManageSerial.clear();
        if (!m_appManageBusy) {
            setAppManageBusy(false);
            if (m_appManageStatus) {
                m_appManageStatus->setText(tr("Hit Refresh to list device apps"));
            }
        }
    }
}

quint32 Dialog::getBitRate()
{
    return ui->bitRateEdit->text().trimmed().toUInt() *
            (ui->bitRateBox->currentText() == QString("Mbps") ? 1000000 : 1000);
}

const QString &Dialog::getServerPath()
{
    static QString serverPath;
    if (serverPath.isEmpty()) {
        serverPath = QString::fromLocal8Bit(qgetenv("QTSCRCPY_SERVER_PATH"));
        QFileInfo fileInfo(serverPath);
        if (serverPath.isEmpty() || !fileInfo.isFile()) {
            serverPath = QCoreApplication::applicationDirPath() + "/scrcpy-server";
        }
    }
    return serverPath;
}

void Dialog::on_startAudioBtn_clicked()
{
    if (ui->serialBox->count() == 0) {
        qWarning() << "No device is connected!";
        return;
    }

    m_audioOutput.start(ui->serialBox->currentText(), 28200);
}

void Dialog::on_stopAudioBtn_clicked()
{
    m_audioOutput.stop();
}

void Dialog::on_installSndcpyBtn_clicked()
{
    if (ui->serialBox->count() == 0) {
        qWarning() << "No device is connected!";
        return;
    }
    m_audioOutput.installonly(ui->serialBox->currentText(), 28200);
}

void Dialog::on_autoUpdatecheckBox_toggled(bool checked)
{
    if (checked) {
        m_autoUpdatetimer.start(5000);
        // 打开自动刷新时立刻尝试补连历史设备
        QTimer::singleShot(0, this, [this]() { autoConnectHistoryDevices(); });
    } else {
        m_autoUpdatetimer.stop();
    }
}

void Dialog::initAdbHealthUi()
{
    // 一键修复按钮默认置灰，只有检测到 adb 异常时才可点
    ui->adbRepairBtn->setEnabled(false);
    ui->adbStatusLabel->setText(tr("adb server: checking"));

    // 周期性探测 adb 健康状态（与自动刷新解耦，2 秒一次足够）
    connect(&m_adbHealthTimer, &QTimer::timeout, this, &Dialog::checkAdbServerHealth);
    m_adbHealthTimer.start(5000);
    QTimer::singleShot(1500, this, &Dialog::checkAdbServerHealth);
}

void Dialog::updateAdbStatusUi(AdbServerState state, const QString &detail)
{
    const bool changed = (m_adbState != state);
    m_adbState = state;

    QString text;
    QString color;
    switch (state) {
    case AdbStateHealthy:
        text = tr("adb server: running");
        color = "#4ec9b0";
        break;
    case AdbStateHung:
        text = tr("adb server: hung");
        color = "#e0a030";
        break;
    case AdbStateNotRunning:
        text = tr("adb server: not running");
        color = "#e05252";
        break;
    case AdbStateUnknown:
    default:
        text = tr("adb server: checking");
        color = "#b4b4b4";
        break;
    }

    if (!detail.isEmpty()) {
        text += " (" + detail + ")";
    }

    if (changed) {
        // 状态变化时记一条日志，便于排查"为什么按钮可点/不可点"
        qInfo() << "adb server state ->" << static_cast<int>(state) << text;
    }

    ui->adbStatusLabel->setText(text);
    ui->adbStatusLabel->setStyleSheet(QString("color: %1;").arg(color));
    ui->adbStatusLabel->setToolTip(detail);

    // 只有异常时才允许一键修复
    const bool abnormal = (state == AdbStateHung || state == AdbStateNotRunning);
    ui->adbRepairBtn->setEnabled(abnormal && m_repairProcess == nullptr);
}

void Dialog::checkAdbServerHealth()
{
    // 修复过程中不要叠加探测，避免干扰
    if (m_repairProcess) {
        return;
    }

    const QString adbPath = resolveAdbPath();
    if (adbPath.isEmpty()) {
        updateAdbStatusUi(AdbStateNotRunning, tr("adb not found"));
        return;
    }

    // 异步执行 adb devices，绝不阻塞 UI。
    // 只跑 devices，不主动 connect —— connect 到不可达地址会阻塞数十秒。
    QProcess *probe = new QProcess(this);
    probe->setProcessChannelMode(QProcess::MergedChannels);

    // 看门狗：3 秒没结束就杀掉，避免探测堆积
    QTimer::singleShot(3000, probe, [probe]() {
        if (probe->state() != QProcess::NotRunning) {
            probe->kill();
        }
    });

    connect(probe, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this, probe](int exitCode, QProcess::ExitStatus status) {
        const QString out = QString::fromLocal8Bit(probe->readAll());
        probe->deleteLater();

        if (status != QProcess::NormalExit) {
            // 被看门狗杀掉：server 无响应
            m_wirelessLostStreak = 0;
            updateAdbStatusUi(AdbStateHung, tr("server not responding"));
            return;
        }

        if (out.contains("cannot connect to daemon", Qt::CaseInsensitive)) {
            updateAdbStatusUi(AdbStateNotRunning, tr("cannot connect to daemon"));
            return;
        }
        if (out.contains("No route to host", Qt::CaseInsensitive)) {
            updateAdbStatusUi(AdbStateHung, tr("No route to host"));
            return;
        }
        if (exitCode != 0) {
            updateAdbStatusUi(AdbStateHung, out.trimmed().left(60));
            return;
        }

        // devices 正常返回。假死的关键信号：
        // 历史里有无线设备，但当前一台都没连上 —— server 连不上局域网。
        const QStringList wirelessHistory = repairTargets();
        int wirelessConnected = 0;
        for (int i = 0; i < ui->serialBox->count(); ++i) {
            if (isWirelessSerial(ui->serialBox->itemText(i))) {
                ++wirelessConnected;
            }
        }

        // 去抖：只有连续 3 次（约 15 秒）都检测到无线设备全丢，才判定假死。
        // 否则自动重连刚把设备连回来的瞬间会被误判，导致按钮忽亮忽灭。
        if (!wirelessHistory.isEmpty() && wirelessConnected == 0) {
            ++m_wirelessLostStreak;
            if (m_wirelessLostStreak >= 3) {
                updateAdbStatusUi(AdbStateHung, tr("wireless devices lost"));
            }
            return;
        }

        m_wirelessLostStreak = 0;
        updateAdbStatusUi(AdbStateHealthy, QString());
    });

    connect(probe, &QProcess::errorOccurred, this, [this, probe](QProcess::ProcessError) {
        probe->deleteLater();
        updateAdbStatusUi(AdbStateNotRunning, tr("adb not found"));
    });

    probe->start(adbPath, QStringList() << "devices");
}

QStringList Dialog::repairTargets() const
{
    // 需要重新连接的无线地址：历史记录 + 当前列表里的无线设备
    QStringList targets;
    const QStringList history = Config::getInstance().getDeviceHistory();
    for (const QString &serial : history) {
        if (isWirelessSerial(serial) && !targets.contains(serial)) {
            targets << serial;
        }
    }
    for (int i = 0; i < ui->serialBox->count(); ++i) {
        const QString serial = ui->serialBox->itemText(i);
        if (isWirelessSerial(serial) && !targets.contains(serial)) {
            targets << serial;
        }
    }
    return targets;
}

void Dialog::on_adbRepairBtn_clicked()
{
    if (m_repairProcess) {
        return;
    }

    ui->adbRepairBtn->setEnabled(false);
    outLog("=== repair adb server ===", false);

    // 组装修复步骤：kill-server → start-server → 逐个 connect
    m_repairSteps.clear();
    m_repairSteps << "kill-server";
    m_repairSteps << "start-server";
    for (const QString &addr : repairTargets()) {
        m_repairSteps << (QStringList() << "connect" << addr).join(" ");
    }
    m_repairIndex = 0;
    m_repairFailed = false;

    m_repairProcess = new QProcess(this);
    m_repairProcess->setProcessChannelMode(QProcess::MergedChannels);
    connect(m_repairProcess, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this](int, QProcess::ExitStatus status) {
        const QString out = QString::fromLocal8Bit(m_repairProcess->readAll()).trimmed();
        if (!out.isEmpty()) {
            outLog(out, false);
        }

        const QString step = m_repairIndex < m_repairSteps.size()
                ? m_repairSteps.at(m_repairIndex)
                : QString();
        const bool isConnectStep = step.startsWith("connect ");
        const bool isStartServer = (step == "start-server");

        // connect 失败常返回 0，需要看输出；kill/start-server 看退出码
        bool stepOk = (status == QProcess::NormalExit);
        if (isConnectStep) {
            stepOk = out.contains("connected to", Qt::CaseInsensitive)
                    || out.contains("already connected", Qt::CaseInsensitive);
        } else if (isStartServer) {
            stepOk = out.contains("daemon started successfully", Qt::CaseInsensitive)
                    || out.contains("daemon not running", Qt::CaseInsensitive)
                    || out.contains("daemon started", Qt::CaseInsensitive);
            // 若报 Address already in use，说明端口被别的 adb 占着
            if (out.contains("Address already in use", Qt::CaseInsensitive)) {
                stepOk = false;
            }
        } else if (step == "kill-server") {
            // kill-server 没 server 时也可能非 0，不算失败
            stepOk = true;
        }

        if (!stepOk) {
            m_repairFailed = true;
            outLog("  step failed: " + step, false);
        }

        ++m_repairIndex;
        QTimer::singleShot(0, this, &Dialog::runAdbRepairStep);
    });

    connect(m_repairProcess, &QProcess::errorOccurred, this, [this](QProcess::ProcessError) {
        if (m_repairProcess) {
            m_repairFailed = true;
            outLog("  adb process error", false);
            m_repairIndex = m_repairSteps.size();
            QTimer::singleShot(0, this, &Dialog::runAdbRepairStep);
        }
    });

    runAdbRepairStep();
}

void Dialog::runAdbRepairStep()
{
    if (!m_repairProcess) {
        return;
    }

    if (m_repairIndex >= m_repairSteps.size()) {
        finishAdbRepair(!m_repairFailed);
        return;
    }

    const QString step = m_repairSteps.at(m_repairIndex);
    outLog("adb " + step, false);

    QStringList args = step.split(' ', Qt::SkipEmptyParts);
    const QString adbPath = resolveAdbPath();
    if (adbPath.isEmpty()) {
        m_repairFailed = true;
        outLog("  adb not found", false);
        ++m_repairIndex;
        QTimer::singleShot(0, this, &Dialog::runAdbRepairStep);
        return;
    }

    // 每步超时保护：connect 到不可达地址可能阻塞数十秒，超时即杀进程进入下一步。
    // 用 generation 标记避免上一轮的超时误杀下一轮的命令。
    const int generation = m_repairIndex;
    QTimer::singleShot(8000, this, [this, generation]() {
        if (!m_repairProcess || m_repairIndex != generation) {
            return;
        }
        if (m_repairProcess->state() != QProcess::NotRunning) {
            outLog("  step timeout", false);
            m_repairFailed = true;
            m_repairProcess->kill();
        }
    });

    m_repairProcess->start(adbPath, args);
}

void Dialog::finishAdbRepair(bool success)
{
    if (m_repairProcess) {
        m_repairProcess->deleteLater();
        m_repairProcess = nullptr;
    }

    outLog(success ? "=== repair finished ===" : "=== repair failed ===", false);

    // 修复后立刻重新探测状态并刷新设备列表
    QTimer::singleShot(300, this, &Dialog::checkAdbServerHealth);
    QTimer::singleShot(500, this, &Dialog::on_updateDevice_clicked);
}

void Dialog::loadIpHistory()
{
    QStringList ipList = Config::getInstance().getIpHistory();
    ui->deviceIpEdt->clear();
    ui->deviceIpEdt->addItems(ipList);

    if (ui->deviceIpEdt->lineEdit()) {
        ui->deviceIpEdt->lineEdit()->setFrame(false);
        ui->deviceIpEdt->lineEdit()->setTextMargins(0, 0, 0, 0);
        ui->deviceIpEdt->lineEdit()->setMaxLength(128);
        ui->deviceIpEdt->lineEdit()->setPlaceholderText("192.168.0.1");
    }
}

void Dialog::saveIpHistory(const QString &ip)
{
    if (ip.isEmpty()) {
        return;
    }
    
    Config::getInstance().saveIpHistory(ip);
    
    // 更新ComboBox
    loadIpHistory();
    ui->deviceIpEdt->setCurrentText(ip);
}

void Dialog::showIpEditMenu(const QPoint &pos)
{
    QMenu *menu = ui->deviceIpEdt->lineEdit()->createStandardContextMenu();
    menu->addSeparator();
    
    QAction *clearHistoryAction = new QAction(tr("Clear History"), menu);
    connect(clearHistoryAction, &QAction::triggered, this, [this]() {
        Config::getInstance().clearIpHistory();
        loadIpHistory();
    });
    
    menu->addAction(clearHistoryAction);
    menu->exec(ui->deviceIpEdt->lineEdit()->mapToGlobal(pos));
    delete menu;
}

void Dialog::loadPortHistory()
{
    QStringList portList = Config::getInstance().getPortHistory();
    ui->devicePortEdt->clear();
    ui->devicePortEdt->addItems(portList);

    if (ui->devicePortEdt->lineEdit()) {
        ui->devicePortEdt->lineEdit()->setFrame(false);
        ui->devicePortEdt->lineEdit()->setTextMargins(0, 0, 0, 0);
        ui->devicePortEdt->lineEdit()->setMaxLength(6);
        ui->devicePortEdt->lineEdit()->setPlaceholderText("5555");
    }
}

void Dialog::savePortHistory(const QString &port)
{
    if (port.isEmpty()) {
        return;
    }
    
    Config::getInstance().savePortHistory(port);
    
    // 更新ComboBox
    loadPortHistory();
    ui->devicePortEdt->setCurrentText(port);
}

void Dialog::showPortEditMenu(const QPoint &pos)
{
    QMenu *menu = ui->devicePortEdt->lineEdit()->createStandardContextMenu();
    menu->addSeparator();
    
    QAction *clearHistoryAction = new QAction(tr("Clear History"), menu);
    connect(clearHistoryAction, &QAction::triggered, this, [this]() {
        Config::getInstance().clearPortHistory();
        loadPortHistory();
    });
    
    menu->addAction(clearHistoryAction);
    menu->exec(ui->devicePortEdt->lineEdit()->mapToGlobal(pos));
    delete menu;
}


void Dialog::on_codecModeBox_currentIndexChanged(int index)
{
    // Block signals while updating bitrate to avoid recursive calls
    ui->bitRateEdit->blockSignals(true);
    ui->bitRateBox->blockSignals(true);

    const EncoderPreset *preset = nullptr;
    if (index > 0) {
        preset = &EncoderPresetRegistry::all().at(index - 1);
    }

    if (index == 0) {
        // Default: restore previous settings
        if (m_prevBitRate == 0) {
            ui->bitRateEdit->setText("2");
            ui->bitRateBox->setCurrentText("Mbps");
        } else if (m_prevBitRate % 1000000 == 0) {
            ui->bitRateEdit->setText(QString::number(m_prevBitRate / 1000000));
            ui->bitRateBox->setCurrentText("Mbps");
        } else {
            ui->bitRateEdit->setText(QString::number(m_prevBitRate / 1000));
            ui->bitRateBox->setCurrentText("Kbps");
        }
        // Restore previous max size
        ui->maxSizeBox->setCurrentIndex(m_prevMaxSizeIndex);
    } else {
        // Preset mode: save current settings for Default-mode restoration
        m_prevBitRate = getBitRate();
        m_prevMaxSizeIndex = ui->maxSizeBox->currentIndex();

        // Sync bitrate & maxSize to match the saved encoder tier
        UserBootConfig config = Config::getInstance().getUserBootConfig();
        int level = config.presetLevel;
        quint32 bitrate = preset->levelBitRate(level);
        if (bitrate > 0) {
            if (bitrate % 1000000 == 0) {
                ui->bitRateEdit->setText(QString::number(bitrate / 1000000));
                ui->bitRateBox->setCurrentText("Mbps");
            } else {
                ui->bitRateEdit->setText(QString::number(bitrate / 1000));
                ui->bitRateBox->setCurrentText("Kbps");
            }
        }
        int maxSizeIdx = preset->levelMaxSizeIndex(level);
        if (maxSizeIdx >= 0) {
            ui->maxSizeBox->setCurrentIndex(maxSizeIdx);
        }
    }

    // Show the encoder settings button only for presets with adjustable tiers
    ui->presetConfigBtn->setVisible(preset && preset->levelCount() >= 2);

    ui->bitRateEdit->blockSignals(false);
    ui->bitRateBox->blockSignals(false);
}

void Dialog::on_presetConfigBtn_clicked()
{
    const int codecModeIndex = ui->codecModeBox->currentIndex();
    if (codecModeIndex <= 0) {
        return;
    }
    const EncoderPreset &preset = EncoderPresetRegistry::all().at(codecModeIndex - 1);

    // (Re)create the dialog when the selected preset changes.
    if (!m_presetDialog || m_presetDialog->presetId() != preset.id) {
        m_presetDialog = new PresetConfigDialog(preset, this);
        // Only restore the saved tier on first creation — subsequent opens
        // preserve the user's last selection in the dialog.
        UserBootConfig bootConfig = Config::getInstance().getUserBootConfig();
        m_presetDialog->setLevel(bootConfig.presetLevel);

        // Sync bitrate & maxSize UI in real-time as the user switches tiers.
        connect(m_presetDialog.data(), &PresetConfigDialog::levelChanged,
                this, &Dialog::syncPresetLevelToUi);
    }

    m_presetDialog->exec();

    // Sync after dialog closes — covers the case where the initial tier was
    // restored via setLevel() above and no levelChanged signal fired.
    syncPresetLevelToUi();
}

void Dialog::syncPresetLevelToUi()
{
    const int codecModeIndex = ui->codecModeBox->currentIndex();
    if (codecModeIndex <= 0 || !m_presetDialog) {
        return;
    }
    const EncoderPreset &preset = EncoderPresetRegistry::all().at(codecModeIndex - 1);
    int level = m_presetDialog->selectedLevel();

    // Update bitrate
    quint32 bitrate = preset.levelBitRate(level);
    if (bitrate > 0) {
        ui->bitRateEdit->blockSignals(true);
        ui->bitRateBox->blockSignals(true);
        if (bitrate % 1000000 == 0) {
            ui->bitRateEdit->setText(QString::number(bitrate / 1000000));
            ui->bitRateBox->setCurrentText("Mbps");
        } else {
            ui->bitRateEdit->setText(QString::number(bitrate / 1000));
            ui->bitRateBox->setCurrentText("Kbps");
        }
        ui->bitRateEdit->blockSignals(false);
        ui->bitRateBox->blockSignals(false);
    }

    // Update max size (only when the tier prescribes one)
    int maxSizeIdx = preset.levelMaxSizeIndex(level);
    if (maxSizeIdx >= 0) {
        ui->maxSizeBox->setCurrentIndex(maxSizeIdx);
    }
}
