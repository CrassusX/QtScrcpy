#ifndef APPCOMMANDS_H
#define APPCOMMANDS_H

#include <QList>
#include <QString>
#include <QStringList>

// adb 应用管理命令的公共策略：批量安装 / 卸载时每一步实际执行的命令
// 与结果判定都在这里统一给出，Dialog 只负责串行调度和界面反馈。
//
// adb 命令约定（args 传给 AdbProcess::execute，不含 -s <serial>）：
//   安装：install [-r] [-d] [-t] <apk>
//   卸载：uninstall --user <id> <pkg>
namespace AppCommands {

// ---------------------------------------------------------------------------
// 覆盖安装
// ---------------------------------------------------------------------------

// 安装策略：先 adb install -r 覆盖安装；如果被拒绝（签名不一致、降级、
// 测试包等），按下面的顺序逐级降级重试，尽量保证 debug / release 都能覆盖。
enum InstallStage
{
    InstallStageReplace = 0,      // adb install -r <apk>
    InstallStageDowngrade,        // adb install -r -d <apk>           版本低于已安装版本时
    InstallStageTest,             // adb install -r -t <apk>           测试包 / 不允许测试包
    InstallStageTestAndDowngrade, // adb install -r -t -d <apk>       上面两种同时出现
    InstallStageCount
};

// 某个阶段实际执行的 adb 参数（不含 -s <serial>）
QStringList installArgs(InstallStage stage, const QString &apkFile);

// 失败输出是否属于“签名不一致”（只能先卸载旧的再装）
bool isSignatureConflictOutput(const QString &output);

// 失败输出是否建议降级安装（INSTALL_FAILED_VERSION_DOWNGRADE）
bool isVersionDowngradeOutput(const QString &output);

// 失败输出是否建议按测试包安装（INSTALL_FAILED_TEST_ONLY / 未设置 android:testOnly）
bool isTestOnlyOutput(const QString &output);

// 失败输出是否应该停止重试（如设备内存不足、空间不足、APK 损坏、禁用安装）
bool isFatalInstallFailure(const QString &output);

// 把 adb install 的失败输出翻译成给用户看的简短原因（INSTALL_FAILED_XXX → 中文/说明）
QString installFailureReason(const QString &output);

// 从安装输出里提取包名（INSTALL_FAILED_UPDATE_INCOMPATIBLE: Existing package xxx ...）
QString packageNameFromInstallFailure(const QString &output);

// 解析 `adb install` 输出判断是否安装成功
bool isInstallSuccess(const QString &output);

// ---------------------------------------------------------------------------
// 卸载
// ---------------------------------------------------------------------------

enum UninstallOutcome
{
    UninstallSuccess = 0,   // Success
    UninstallNotFound,      // 设备上没有该包（可能已经卸载过）
    UninstallUserNotFound,  // 指定用户下没有该包（多用户时该用户未安装）
    UninstallFailed,        // DELETE_FAILED_* 等其它失败
    UninstallUnknownError,  // 无法识别的输出
};

struct UninstallResult
{
    UninstallOutcome outcome = UninstallUnknownError;
    QString rawOutput; // adb 原始输出（已 trim）
    QString packageName;
};

// 解析 `adb uninstall --user <id> <pkg>` 的输出
UninstallResult parseUninstallOutput(const QString &packageName, const QString &output);

// 第一轮（--user N）失败后是否值得回退到整包卸载再试。
// 只有“该用户下没有这个包”值得回退；UNKNOWN 可能只是输出格式不认识，也回退一次。
bool isRetryableUninstall(UninstallOutcome outcome);

QStringList uninstallArgs(const QString &packageName, int userId);
QStringList uninstallArgs(const QString &packageName);

// 把卸载失败结果翻译成给用户看的说明
QString uninstallFailureReason(UninstallOutcome outcome, const QString &rawOutput);

// ---------------------------------------------------------------------------
// 多用户设备 / 包列表
// ---------------------------------------------------------------------------

struct AndroidUser
{
    int id = 0;
    QString name;
    bool running = false;
};

// 解析 `pm list users` 输出
QList<AndroidUser> parseUsers(const QString &output);

// 解析 `pm list packages [-3]` 输出，返回去重后的包名
QStringList parsePackageList(const QString &output);

} // namespace AppCommands

#endif // APPCOMMANDS_H
