# Lenovo Legion Toolkit for Linux (C++26) — v1.1.0

Native 64-bit C++26 Linux port of Lenovo Legion Toolkit with mainline Linux 7.0 (`lenovo-wmi-other`, `BAT0/charge_types`, ACPI `max-power`) support:

- **Privileged Daemon** (`/usr/sbin/legion-toolkitd`): Listens on `/run/lenovo-legion-toolkit.sock` (`LLT_SOCKET_PATH` override) with strict allowlist parameter validation, bounds-checked power limit IPC (`SET_POWER_LIMIT`), optional AC plug/unplug automation, and post-success automation logging.
- **CLI Tool** (`/usr/bin/legion-toolkit-cli` and `/usr/bin/llt`):
  - `llt status [--json]`
  - `llt mode [quiet|balanced|performance|extreme|custom]` (`extreme` maps to ACPI `max-power` when supported)
  - `llt power [--json]` & `llt power set <attr> <value>` (mainline `lenovo-wmi-other` `firmware-attributes` custom power targets)
  - `llt battery [conservation on|off | rapid-charge on|off | threshold <start> <end>]` (supports `BAT*/charge_types` `Fast`/`Standard`/`Long_Life` and `charge_control_*_threshold`)
  - `llt set <fn-lock|touchpad|camera|usb-charging|overdrive> <on|off>`
  - `llt kbd [off|low|high|0..255 | rgb <z0> <z1> <z2> <z3>]`
  - `llt fans [--json]` (recognizes `legion_hwmon` and mainline `lenovo_wmi_other` fans with min/max/target RPMs)
- **Desktop GUI** (`/usr/bin/legion-toolkit`): Dark Legion-themed GTK3 dashboard for thermal modes (including Extreme), `lenovo-wmi-other` custom power limit sliders, battery `charge_types`/thresholds, sleep-safe dGPU state & blocker reporting, hardware switches, 4-zone RGB keyboard backlight, hwmon fan/temperature monitors, custom fan curves, and AC automation rules.

## Configuration

- System config: `/etc/lenovo-legion-toolkit/config.ini`
- User config: `~/.config/lenovo-legion-toolkit/config.ini`
- Testing overrides: `LLT_SYSFS_ROOT`, `LLT_PROC_ROOT`, `LLT_SOCKET_PATH`, `LLT_CONFIG_PATH`
