# Frequently Asked Questions
一些经常问的问题

如果在此文档没有解决你的问题，描述你的问题，截图软件控制台中打印的日志，一起发到QQ群里提问。

# adb问题
## ADB版本之间的冲突
```
adb server version (41) doesn't match this client (39); killing...
```
当你的电脑中运行不同版本的adb时，会发生此错误。你必须保证所有程序使用相同版本的adb。
现在你有两个办法解决这个问题：
1. 任务管理器找到adb进程并杀死
2. 配置QtScrcpy的config.ini中的AdbPath路径指向当前使用的adb

## adb 报 No route to host，但 ping / nc 都通
现象：无线设备连不上，adb 命令报 `No route to host`，但在设备 shell 里 `ping` / `nc` 局域网端口都正常，说明网络和设备端口没问题。
根因：通常是旧的 adb server 进程网络状态异常（长时间运行、或与其它程序自带的不同版本 adb 争抢 5037 端口）。

解决：重启 adb server，并重新连接无线设备。
```
adb kill-server && adb start-server
adb connect 10.0.0.155:5555
adb devices
```

注意：如果机器上同时存在多个版本的 adb（IDE/SDK 的 adb、QtScrcpy 内置的 adb），`kill-server && start-server` 可能重启的仍是那个有问题的旧版本。先确认 5037 端口只被一个 adb 占用、且版本一致，再操作：
```
# Windows: netstat -ano | findstr :5037
# macOS/Linux:
lsof -nP -iTCP:5037
adb version
```
必要时先彻底杀掉所有 adb 进程，再用同一个（建议较新的）adb 启动 server，并把 QtScrcpy 的 config.ini 中 `AdbPath` 指向这个 adb，避免再次冲突。

## 手机通过数据线连接电脑，刷新设备列表以后，没有任何设备出现
随便下载一个手机助手，尝试连接成功以后，再用QtScrcpy刷新设备列表连接

# 控制问题
## 可以看到画面，但无法控制
有些手机(小米等手机)需要额外打开控制权限，检查是否USB调试里打开了允许模拟点击

![image](image/USB调试(安全设置).jpg)

# 其它
## 支持声音（软件不做支持）
[关于转发安卓声音到PC的讨论](https://github.com/Genymobile/scrcpy/issues/14#issuecomment-543204526)

## 画面不清晰
在Windows上，您可能需要配置缩放行为。

QtScrcpy.exe>属性>兼容性>更改高DPI设置>覆盖高DPI缩放行为>由以下人员执行缩放：应用程序。

如果视频窗口大小远远小于设备屏幕的大小，则画面会不清晰。这在文字上尤其明显

## 玩和平精英上下车操作会失效
这是由于游戏中上车会创建新的界面，导致鼠标触摸点失效，目前技术上没有好的解决办法

可以通过`连续按两次~键（数字键1左边）`来恢复，这是目前最好的办法。

## 无法输入中文
手机端安装搜狗输入法/QQ输入法就可以支持输入中文了

## 可以控制，但无法看到画面
控制台错误信息可能会包含 QOpenGLShaderProgram::attributeLocation(vertexIn): shader program is not linked

一般是由于显卡不支持当前的视频渲染方式，config.ini里修改下解码方式，改成1或者2试试

## 错误信息：AdbProcess::error:adb server version (40) doesnt match this client (41)
任务管理找到adb进程并杀死，重新操作即可

## 错误信息：Could not open video stream
导致这个错误的原因有很多，最简单的解决方法是在分辨率设置中，选择一个较低的分辨率

