# Lenovo Legion Toolkit for Linux (C++26)

Native 64-bit C++26 Linux port of Lenovo Legion Toolkit providing:

- **Privileged Daemon** (`/usr/sbin/legion-toolkitd`): Listens on `/run/lenovo-legion-toolkit.sock` (`LLT_SOCKET_PATH` override) with strict allowlist parameter validation and optional AC plug/unplug automation.
- **CLI Tool** (`/usr/bin/legion-toolkit-cli` and `/usr/bin/llt`):
  - `llt status [--json]`
  - `llt mode [quiet|balanced|performance|custom]`
  - `llt battery [conservation on|off | rapid-charge on|off]`
  - `llt set <fn-lock|touchpad|camera|usb-charging|overdrive> <on|off>`
  - `llt kbd [off|low|high|0..255 | rgb <z0> <z1> <z2> <z3>]`
  - `llt fans [--json]`
- **Desktop GUI** (`/usr/bin/legion-toolkit`): Dark Legion-themed GTK3 dashboard for thermal modes, battery telemetry & charging limits, hardware switches, 4-zone RGB keyboard backlight, hwmon fan/temperature monitors, custom fan curves, and AC automation rules.

## Configuration

- System config: `/etc/lenovo-legion-toolkit/config.ini`
- User config: `~/.config/lenovo-legion-toolkit/config.ini`
- Testing overrides: `LLT_SYSFS_ROOT`, `LLT_PROC_ROOT`, `LLT_SOCKET_PATH`, `LLT_CONFIG_PATH`
