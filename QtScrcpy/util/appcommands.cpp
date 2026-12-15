#include "appcommands.h"

#include <QRegularExpression>

namespace AppCommands {

namespace {

// 统一把输出按行处理
QStringList outputLines(const QString &output)
{
    return output.split(QRegularExpression("\r\n|\n|\r"), Qt::SkipEmptyParts);
}

QString firstErrorLine(const QString &output)
{
    const QStringList lines = outputLines(output);
    for (const QString &line : lines) {
        if (line.contains("Failure", Qt::CaseInsensitive) || line.contains("Error", Qt::CaseInsensitive)
            || line.contains("INSTALL_FAILED", Qt::CaseInsensitive)
            || line.contains("DELETE_FAILED", Qt::CaseInsensitive)) {
            return line.trimmed();
        }
    }
    return lines.isEmpty() ? QString() : lines.last().trimmed();
}

} // namespace

// ---------------------------------------------------------------------------
// 安装
// ---------------------------------------------------------------------------

QStringList installArgs(InstallStage stage, const QString &apkFile)
{
    QStringList args;
    args << "install";
    // 强制覆盖：无论已安装的是 debug 版还是正式发布版，都直接替换
    args << "-r";
    switch (stage) {
    case InstallStageDowngrade:
        // 允许版本降级（已安装版本更高时）
        args << "-d";
        break;
    case InstallStageTest:
        // 允许安装 android:testOnly 的 APK（debug 包常见限制）
        args << "-t";
        break;
    case InstallStageTestAndDowngrade:
        args << "-t" << "-d";
        break;
    case InstallStageReplace:
    default:
        break;
    }
    args << apkFile;
    return args;
}

bool isSignatureConflictOutput(const QString &output)
{
    // 经典场景：debug 包与 release 包签名不同，-r 覆盖安装会报
    // INSTALL_FAILED_UPDATE_INCOMPATIBLE / INSTALL_PARSE_FAILED_INCONSISTENT_CERTIFICATES
    // / "signatures do not match previously installed version" 等
    return output.contains("INSTALL_FAILED_UPDATE_INCOMPATIBLE", Qt::CaseInsensitive)
            || output.contains("INSTALL_PARSE_FAILED_INCONSISTENT_CERTIFICATES", Qt::CaseInsensitive)
            || (output.contains("incompatible", Qt::CaseInsensitive) && output.contains("existing package", Qt::CaseInsensitive))
            || output.contains("signatures do not match", Qt::CaseInsensitive)
            || output.contains("Update incompatible", Qt::CaseInsensitive)
            || output.contains("INSTALL_FAILED_INCONSISTENT_CERTIFICATES", Qt::CaseInsensitive)
            || (output.contains("Existing package", Qt::CaseInsensitive) && output.contains("incompatible", Qt::CaseInsensitive));
}

bool isVersionDowngradeOutput(const QString &output)
{
    return output.contains("INSTALL_FAILED_VERSION_DOWNGRADE", Qt::CaseInsensitive);
}

bool isTestOnlyOutput(const QString &output)
{
    return output.contains("INSTALL_FAILED_TEST_ONLY", Qt::CaseInsensitive)
            || output.contains("android:testOnly", Qt::CaseInsensitive)
            || output.contains("test only", Qt::CaseInsensitive);
}

bool isFatalInstallFailure(const QString &output)
{
    // 这些情况继续重试只会得到同样的结果，直接反馈给用户
    return output.contains("INSTALL_FAILED_INSUFFICIENT_STORAGE", Qt::CaseInsensitive)
            || output.contains("INSTALL_FAILED_INVALID_APK", Qt::CaseInsensitive)
            || output.contains("INSTALL_FAILED_VERIFICATION_FAILURE", Qt::CaseInsensitive)
            || output.contains("INSTALL_FAILED_NO_MATCHING_ABIS", Qt::CaseInsensitive)
            || output.contains("INSTALL_FAILED_DEPRECATED_SDK_VERSION", Qt::CaseInsensitive)
            || output.contains("INSTALL_FAILED_OLDER_SDK", Qt::CaseInsensitive)
            || output.contains("INSTALL_PARSE_FAILED", Qt::CaseInsensitive)
            || output.contains("INSTALL_FAILED_USER_RESTRICTED", Qt::CaseInsensitive)
            || output.contains("INSTALL_FAILED_INTERNAL_ERROR", Qt::CaseInsensitive)
            || output.contains("INSTALL_FAILED_PACKAGE_CHANGED", Qt::CaseInsensitive)
            || output.contains("INSTALL_FAILED_CONFLICTING_PROVIDER", Qt::CaseInsensitive)
            || output.contains("INSTALL_FAILED_DUPLICATE_PERMISSION", Qt::CaseInsensitive)
            || output.contains("INSTALL_FAILED_MISSING_SHARED_LIBRARY", Qt::CaseInsensitive)
            || output.contains("could not open", Qt::CaseInsensitive)
            || output.contains("is not a valid zip", Qt::CaseInsensitive)
            || output.contains("failed to stat", Qt::CaseInsensitive);
}

QString installFailureReason(const QString &output)
{
    struct Reason
    {
        const char *needle;
        const char *reason;
    };
    static const Reason kReasons[] = {
        { "INSTALL_FAILED_UPDATE_INCOMPATIBLE", "签名不一致，无法覆盖安装" },
        { "INSTALL_PARSE_FAILED_INCONSISTENT_CERTIFICATES", "签名不一致，无法覆盖安装" },
        { "INSTALL_FAILED_VERSION_DOWNGRADE", "版本低于已安装版本，已阻止降级" },
        { "INSTALL_FAILED_TEST_ONLY", "APK 标记为 testOnly，系统拒绝安装" },
        { "INSTALL_FAILED_INSUFFICIENT_STORAGE", "设备存储空间不足" },
        { "INSTALL_FAILED_INVALID_APK", "APK 无效或损坏" },
        { "INSTALL_FAILED_VERIFICATION_FAILURE", "系统安装校验未通过" },
        { "INSTALL_FAILED_NO_MATCHING_ABIS", "设备不支持该 APK 的 CPU 架构" },
        { "INSTALL_FAILED_OLDER_SDK", "设备系统版本低于 APK 要求" },
        { "INSTALL_FAILED_DEPRECATED_SDK_VERSION", "设备系统版本不满足 APK 要求" },
        { "INSTALL_PARSE_FAILED_NOT_APK", "文件不是 APK" },
        { "INSTALL_PARSE_FAILED", "解析 APK 失败" },
        { "INSTALL_FAILED_USER_RESTRICTED", "系统限制了安装（如未允许未知来源安装）" },
        { "INSTALL_FAILED_ABORTED", "安装被中断（设备端取消了安装）" },
        { "INSTALL_FAILED_DUPLICATE_PERMISSION", "与已安装应用权限冲突" },
        { "INSTALL_FAILED_CONFLICTING_PROVIDER", "与已安装应用 Provider 冲突" },
        { "INSTALL_FAILED_MISSING_SHARED_LIBRARY", "缺少依赖的共享库" },
        { "INSTALL_FAILED_UID_CHANGED", "应用 UID 冲突，需要先卸载旧版" },
        { "INSTALL_FAILED_PACKAGE_CHANGED", "安装过程中包发生变化" },
        { "INSTALL_FAILED_INTERNAL_ERROR", "系统内部错误" },
    };
    for (const Reason &reason : kReasons) {
        if (output.contains(reason.needle, Qt::CaseInsensitive)) {
            return QString::fromUtf8(reason.reason);
        }
    }
    // 部分机型（如 vivo）用数字错误码拒绝 adb 安装，例如 Failure [-200]
    // 通常是因为系统里的“USB 调试(安全设置)”/“允许安装应用”开关没有打开
    if (output.contains(QRegularExpression("Failure \\[-\\d+\\]"))) {
        return QString("设备端拒绝安装（请检查开发者选项中的 USB 调试(安全设置) / 允许通过 USB 安装应用）");
    }
    // 没识别出具体错误码：返回输出里最关键的一行
    const QString line = firstErrorLine(output);
    return line.isEmpty() ? QString("adb 返回失败") : line;
}

QString packageNameFromInstallFailure(const QString &output)
{
    // INSTALL_FAILED_UPDATE_INCOMPATIBLE: Existing package com.xxx signatures do not match newer version
    QRegularExpression re("Existing package\\s+([A-Za-z0-9_.]+)", QRegularExpression::CaseInsensitiveOption);
    QRegularExpressionMatch m = re.match(output);
    if (m.hasMatch()) {
        return m.captured(1);
    }
    re = QRegularExpression("package\\s+([A-Za-z0-9_.]+)\\s+signatures", QRegularExpression::CaseInsensitiveOption);
    m = re.match(output);
    if (m.hasMatch()) {
        return m.captured(1);
    }
    return QString();
}

bool isInstallSuccess(const QString &output)
{
    return output.contains("Success", Qt::CaseInsensitive)
            && !output.contains("Failure", Qt::CaseInsensitive)
            && !output.contains("INSTALL_FAILED", Qt::CaseInsensitive);
}

// ---------------------------------------------------------------------------
// 卸载
// ---------------------------------------------------------------------------

QStringList uninstallArgs(const QString &packageName, int userId)
{
    QStringList args;
    args << "uninstall" << "--user" << QString::number(userId) << packageName;
    return args;
}

QStringList uninstallArgs(const QString &packageName)
{
    QStringList args;
    args << "uninstall" << packageName;
    return args;
}

UninstallResult parseUninstallOutput(const QString &packageName, const QString &output)
{
    UninstallResult result;
    result.packageName = packageName;
    result.rawOutput = output.trimmed();
    const QString text = result.rawOutput;

    if (text.contains("Success", Qt::CaseInsensitive) && !text.contains("Failure", Qt::CaseInsensitive)) {
        result.outcome = UninstallSuccess;
        return result;
    }
    // 多用户设备上 --user N 卸载一个该用户未安装的包：新版本返回
    // "Failure [not installed for N]"，老版本返回 "Failure [DELETE_FAILED_INTERNAL_ERROR]"。
    if (text.contains("not installed for", Qt::CaseInsensitive)) {
        result.outcome = UninstallUserNotFound;
        return result;
    }
    // 整包卸载一个不存在的包：有的机型返回 "Unknown package"，有的抛异常堆栈
    // "java.lang.IllegalArgumentException: Unknown package: xxx"
    if (text.contains("Unknown package", Qt::CaseInsensitive)
        || text.contains("Package not found", Qt::CaseInsensitive)) {
        result.outcome = UninstallNotFound;
        return result;
    }
    if (text.contains("DELETE_FAILED_INTERNAL_ERROR", Qt::CaseInsensitive)
        && text.contains("not installed", Qt::CaseInsensitive)) {
        result.outcome = UninstallUserNotFound;
        return result;
    }
    if (text.contains("DELETE_FAILED_DEVICE_POLICY_MANAGER", Qt::CaseInsensitive)) {
        result.outcome = UninstallFailed;
        return result;
    }
    if (text.contains("DELETE_FAILED", Qt::CaseInsensitive) || text.contains("Failure", Qt::CaseInsensitive)
        || text.contains("Error", Qt::CaseInsensitive)) {
        result.outcome = UninstallFailed;
        return result;
    }
    result.outcome = UninstallUnknownError;
    return result;
}

bool isRetryableUninstall(UninstallOutcome outcome)
{
    return outcome == UninstallUserNotFound || outcome == UninstallUnknownError;
}

QString uninstallFailureReason(UninstallOutcome outcome, const QString &rawOutput)
{
    switch (outcome) {
    case UninstallSuccess:
        return QString();
    case UninstallNotFound:
        return QString("设备上未安装该应用");
    case UninstallUserNotFound:
        return QString("该用户下没有此应用");
    case UninstallFailed:
        if (rawOutput.contains("DELETE_FAILED_DEVICE_POLICY_MANAGER", Qt::CaseInsensitive)) {
            return QString("应用由设备管理策略锁定，无法卸载");
        }
        if (rawOutput.contains("DELETE_FAILED_INTERNAL_ERROR", Qt::CaseInsensitive)) {
            return QString("卸载失败（包状态异常）");
        }
        return QString("卸载失败");
    case UninstallUnknownError:
    default:
        return rawOutput.isEmpty() ? QString("卸载失败（无返回信息）") : rawOutput;
    }
}

// ---------------------------------------------------------------------------
// 多用户 / 包列表
// ---------------------------------------------------------------------------

QList<AndroidUser> parseUsers(const QString &output)
{
    QList<AndroidUser> users;
    // UserInfo{0:机主:13} running        /  UserInfo{10:Guest:14}  /  UserInfo{999:multi:12}
    QRegularExpression re("UserInfo\\{\\s*(\\d+):([^:}]*):([^}]*)\\}");
    QRegularExpressionMatchIterator it = re.globalMatch(output);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        AndroidUser user;
        user.id = m.captured(1).toInt();
        user.name = m.captured(2).trimmed();
        // 是否 running：行里带 running
        const int lineEnd = output.indexOf('\n', m.capturedEnd());
        const int lineStart = output.lastIndexOf('\n', m.capturedStart()) + 1;
        const QString line = output.mid(lineStart, (lineEnd < 0 ? output.size() : lineEnd) - lineStart);
        user.running = line.contains("running");
        users.append(user);
    }
    return users;
}

QStringList parsePackageList(const QString &output)
{
    QStringList packages;
    const QStringList lines = outputLines(output);
    for (const QString &line : lines) {
        QString s = line.trimmed();
        if (!s.startsWith("package:")) {
            continue;
        }
        s = s.mid(8);
        // -f 输出: package:/data/app/xx/base.apk=com.xxx → 取 = 后面的包名
        const int eq = s.lastIndexOf('=');
        if (eq >= 0) {
            s = s.mid(eq + 1);
        }
        // 某些 ROM 在包名后面附加了版本信息（package:com.xxx versionCode:12）
        const int space = s.indexOf(' ');
        if (space > 0) {
            s = s.left(space);
        }
        s = s.trimmed();
        if (!s.isEmpty() && !packages.contains(s)) {
            packages.append(s);
        }
    }
    return packages;
}

} // namespace AppCommands
