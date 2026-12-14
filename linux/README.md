# Lenovo Legion Toolkit for Debian · 2.0.0

本目录提供 Debian 13 amd64、KDE Plasma 6 Wayland 版。Qt 6 桌面程序、命令行和系统服务使用 C++26，设备型号、BIOS 和内核信息由 C23 模块读取。Windows WPF 版保留在仓库其他目录。

## 安装与启动

在包含下载包的目录执行以下命令。

```sh
sudo apt install ./lenovo-legion-toolkit_2.0.0-1_amd64.deb
llt status --json
legion-toolkit
```

桌面菜单可搜索 Lenovo Legion Toolkit。使用普通用户启动界面。系统服务在首次安装时启用。默认允许 root、服务自身及 legion、plugdev、sudo、wheel 组成员提交控制请求。需要为其他用户授权时，管理员可执行 `sudo usermod -aG legion "$USER"`，重新登录后生效。用 `systemctl status lenovo-legion-toolkit` 检查服务。

## 功能和边界

- 主页和托盘可切换驱动列出的性能模式。主页显示显卡状态与占用进程，提供硬件开关和 KDE 显示设置入口。
- 电池页显示电量、健康度和充电方式。支持养护、快充和阈值的机型可直接调整。
- 键盘页控制背光和四区颜色。散热页展示温度、转速、风扇曲线和固件功耗限制。具体选项取决于内核、固件与机型暴露的 sysfs 节点。
- 自动化页分别设置插电和电池模式。保存后由系统服务应用，规则写入 /etc/lenovo-legion-toolkit/automation.ini，优先于 config.ini。
- 宏页使用 KDE 全局快捷键触发八个预设操作，工具箱需要驻留。驱动与更新页使用可选的 fwupd 和 KDE Discover。设置页可选深浅色、登录启动、托盘行为和刷新间隔。关于页显示硬件和系统信息。
- Windows 专用的 WMI、联想驱动安装器、LampArray 逐键灯效、任意按键录放及全部 Windows 自动化触发条件尚未移植。KDE 快捷键不模拟键盘输入。虚拟机测试无法确认特定笔记本的 EC 或固件行为。

## 从源码构建

在本目录使用 Debian 13 的 GCC 14 和 CMake 3.31。

```sh
sudo apt install build-essential cmake qt6-base-dev qt6-wayland libkf6globalaccel-dev fonts-noto-cjk
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build --output-on-failure
bash packaging/build_deb.sh "$PWD" "$PWD/build" "$PWD/lenovo-legion-toolkit_2.0.0-1_amd64.deb"
```

在 Plasma 会话执行 `QT_QPA_PLATFORM=wayland legion-toolkit --self-test`，检查九页导航、主题和自动化开关。设置 LLT_SCREENSHOT 可输出主页截图。无桌面时自测使用 Qt offscreen。硬件测试通过 LLT_SYSFS_ROOT 和 LLT_PROC_ROOT 指向测试目录，IPC 测试通过 LLT_SOCKET_PATH 使用独立套接字。
