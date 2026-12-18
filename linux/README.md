# Lenovo Legion Toolkit for Debian · 2.3.0

本目录提供 Debian 13 amd64、KDE Plasma 6 Wayland 版。Qt 6 桌面程序、命令行和系统服务使用 C++26，设备型号、BIOS 和内核信息由 C23 模块读取。Windows WPF 版保留在仓库其他目录。

## 安装与启动

在包含下载包的目录执行以下命令。

```sh
sudo apt install ./lenovo-legion-toolkit_2.3.0-1_amd64.deb
llt status --json
legion-toolkit
```

桌面菜单可搜索 Lenovo Legion Toolkit。使用普通用户启动界面。系统服务在首次安装时启用。默认允许 root、服务自身及 legion、plugdev、sudo、wheel 组成员提交控制请求。需要为其他用户授权时，管理员可执行 `sudo usermod -aG legion "$USER"`，重新登录后生效。用 `systemctl status lenovo-legion-toolkit` 检查服务。

## 功能和边界

- 主页按窗口宽度排列 CPU、GPU、主板与电池、内存与磁盘读数。按 F5 或在托盘菜单刷新。可在设置的外观分类中隐藏传感器。CPU 使用率从第二次采样开始显示。性能模式由驱动列出，齿轮按钮进入散热与功耗控制。
- 电池模式可选正常、养护和快充。电池页显示电量、容量、健康度、充电阈值和当前放电期间的功率范围。剩余时间按瞬时放电速率估算。
- 显卡区域显示电源状态与占用进程。仅在驱动提供可识别的双状态 hybrid_mode 时启用切换。命令行用 `llt gpu` 查询，`llt gpu hybrid` 和 `llt gpu discrete` 切换。请先保存工作，部分设备需重启。
- 键盘页提供亮度控制与六组本地四区配色。右键单击亮度滑块可选预设。未检测到四区接口且没有已存配色时，彩虹键盘仅作示意。点击键帽选取整个分区，选择纯色或静态渐变。保存配置仅写入本机，点击应用才写入设备。
- 逐键灯光页支持 101 个键和 210 个编号灯位。拖动选取或按 Ctrl 增减灯位，可配置颜色、亮度、速度和方向，预览十二种灯效。自定义图案按选区设置颜色。屏幕取色需要单独点击选择屏幕，载入配置不会自动读屏。Wayland 需桌面门户、PipeWire 和 GStreamer，X11 由用户选择显示器。点击停止取色结束共享。保存和 JSON 导入导出使用 Linux 版格式。点击应用后仅向通过描述符和属性校验的 048D:C193 接口 01 发送灯效。点击停止或正常退出时请求恢复固件控制。首次安装后如无权限，请重新连接设备或重启后再试。动态效果与 Windows 版存在差异，尚未验证真机写入。
- KDE 下检测到 kscreen-doctor 时可切换屏幕模式，超时未确认会尝试恢复。调节内屏亮度需 brightnessctl 和相应访问权限。
- 自动化页支持手动、工具箱启动、电源接入或断开、电量升降到阈值、每日定时、显示器数量增减、周期、时段、进程启动与退出、性能模式、显卡模式、锁屏与解锁、睡眠恢复。展开卡片可在同一组内上移或下移规则，在编辑窗口拖动动作调整执行顺序。规则需要工具箱驻留，按刷新间隔检查。独立的系统服务可在界面退出后执行插拔电源策略，保存于 `/etc/lenovo-legion-toolkit/automation.ini`。避免为两者配置冲突动作。
- 宏页数字键盘用于选择录制槽位，录制后需单独绑定快捷键。保留八个预设操作，支持录制自定义按键及鼠标按键、移动、滚轮、编辑延迟、重复播放和绑定 KDE 全局快捷键。键盘录制仅限录制控件，鼠标录制仅限指定区域，Esc 停止。按键序列保存在本地用户设置中，请勿录入密码。回放依赖桌面门户的 RemoteDesktop 对应输入设备授权，授权后有两秒时间切换窗口。
- 驱动与更新页接入 fwupd 和 KDE Discover。设置页提供应用行为、外观、电源、显示、智能按键、软件控制、更新和集成。支持主题、强调色、背景图片、窗口位置、紧凑布局、登录启动、托盘行为、锁定窗口大小、置顶和刷新间隔。窗口置顶取决于桌面环境。
- 设备控制取决于内核与固件。Windows 专用 WMI、联想驱动安装器、启动徽标写入、按修饰键临时切换 Fn 锁、HWiNFO 共享内存和部分自动化条件尚未移植。模拟 sysfs 无法证明实际 EC 或固件行为。

## 2.3 设备与桌面功能

- 主页的隔夜充电按设置里的时段切换电池养护模式。仅当工具箱自己开启养护时才请求恢复。工具箱退出期间不会切换，养护电量由固件决定。电源页还可选择启动时恢复性能模式或联动 power-profiles-daemon。
- 独显停用通过 Linux 运行时电源管理允许空闲休眠。需要混合模式、空闲独显和对应设备写权限。NVIDIA 频率偏移仅在打开面板后查询 NVML。调整偏移有稳定性风险，工具箱不会自动套用上次配置。真机写入未验证。
- 显示页可在供电方式切换时请求恢复亮度，启动徽标仅能预览。智能按键通过 KDE 全局快捷键绑定操作。排除刷新率只影响绑定的刷新率循环操作。软件控制页通过 systemd 查询和启停 Linux 服务，变更需确认及系统授权。
- 更新默认只手动检查。可选择本地 APT 候选版本或查询 GitHub 发布的 amd64 包。不会下载或安装。集成页可将传感器读数写入当前用户运行目录的 legion-toolkit-sensors.json。CLI 随包安装在 /usr/bin，命令行访问仍受服务授权约束。
- 应用行为页可导出本机配置，含宏和自动化规则。请保管好导出的文件。

## 从源码构建

在本目录使用 Debian 13 的 GCC 14 和 CMake 3.31。

```sh
sudo apt install build-essential cmake qt6-base-dev qt6-wayland libkf6globalaccel-dev fonts-noto-cjk
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build --output-on-failure
bash packaging/build_deb.sh "$PWD" "$PWD/build" "$PWD/lenovo-legion-toolkit_2.3.0-1_amd64.deb"
```

在 Plasma 会话执行 `QT_QPA_PLATFORM=wayland legion-toolkit --self-test`，检查九页导航、主题、灯光配置选择、自动化条件与按键录制。设置 LLT_SCREENSHOT 可输出主页以及同目录下带页面后缀的电池、键盘、自动化和宏截图。无桌面时自测使用 Qt offscreen。硬件测试通过 LLT_SYSFS_ROOT 和 LLT_PROC_ROOT 指向测试目录，IPC 测试通过 LLT_SOCKET_PATH 使用独立套接字。
