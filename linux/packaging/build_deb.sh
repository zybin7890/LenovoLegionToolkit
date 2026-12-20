#!/usr/bin/env bash
set -euo pipefail

SRC_DIR="${1:?usage: build_deb.sh <src_dir> <build_dir> <out_deb>}"
BUILD_DIR="${2:?usage: build_deb.sh <src_dir> <build_dir> <out_deb>}"
OUT_DEB="${3:?usage: build_deb.sh <src_dir> <build_dir> <out_deb>}"

STAGE_DIR="$(mktemp -d /tmp/llt-deb-stage.XXXXXX)"
chmod 0755 "${STAGE_DIR}"
trap 'rm -rf "${STAGE_DIR}"' EXIT

mkdir -p \
  "${STAGE_DIR}/DEBIAN" \
  "${STAGE_DIR}/usr/sbin" \
  "${STAGE_DIR}/usr/bin" \
  "${STAGE_DIR}/usr/lib/systemd/system" \
  "${STAGE_DIR}/usr/share/polkit-1/actions" \
  "${STAGE_DIR}/etc/udev/rules.d" \
  "${STAGE_DIR}/etc/lenovo-legion-toolkit" \
  "${STAGE_DIR}/usr/share/applications" \
  "${STAGE_DIR}/usr/share/pixmaps" \
  "${STAGE_DIR}/usr/share/doc/lenovo-legion-toolkit"

# Install and strip 64-bit ELF executables
install -m 0755 "${BUILD_DIR}/legion-toolkitd" "${STAGE_DIR}/usr/sbin/legion-toolkitd"
install -m 0755 "${BUILD_DIR}/legion-toolkit-cli" "${STAGE_DIR}/usr/bin/legion-toolkit-cli"
install -m 0755 "${BUILD_DIR}/legion-toolkit" "${STAGE_DIR}/usr/bin/legion-toolkit"
strip --strip-unneeded \
  "${STAGE_DIR}/usr/sbin/legion-toolkitd" \
  "${STAGE_DIR}/usr/bin/legion-toolkit-cli" \
  "${STAGE_DIR}/usr/bin/legion-toolkit"

install -D -m 0755 "${SRC_DIR}/src/gui/boot_logo.py" "${STAGE_DIR}/usr/lib/lenovo-legion-toolkit/boot-logo"
ln -s legion-toolkit-cli "${STAGE_DIR}/usr/bin/llt"

# Install packaging assets
install -m 0644 "${SRC_DIR}/packaging/systemd/lenovo-legion-toolkit.service" \
  "${STAGE_DIR}/usr/lib/systemd/system/lenovo-legion-toolkit.service"
install -m 0644 "${SRC_DIR}/packaging/polkit/com.lenovo.legion-toolkit.policy" \
  "${STAGE_DIR}/usr/share/polkit-1/actions/com.lenovo.legion-toolkit.policy"
install -D -m 0644 "${SRC_DIR}/packaging/udev/70-lenovo-legion-lamp.rules" "${STAGE_DIR}/usr/lib/udev/rules.d/70-lenovo-legion-lamp.rules"
install -m 0644 "${SRC_DIR}/packaging/udev/99-lenovo-legion-toolkit.rules" \
  "${STAGE_DIR}/etc/udev/rules.d/99-lenovo-legion-toolkit.rules"
install -m 0644 "${SRC_DIR}/packaging/config/config.ini" \
  "${STAGE_DIR}/etc/lenovo-legion-toolkit/config.ini"
install -m 0644 "${SRC_DIR}/packaging/desktop/lenovo-legion-toolkit.desktop" \
  "${STAGE_DIR}/usr/share/applications/lenovo-legion-toolkit.desktop"
install -m 0644 "${SRC_DIR}/packaging/pixmaps/lenovo-legion-toolkit.png" \
  "${STAGE_DIR}/usr/share/pixmaps/lenovo-legion-toolkit.png"
install -m 0644 "${SRC_DIR}/packaging/doc/LICENSE" \
  "${STAGE_DIR}/usr/share/doc/lenovo-legion-toolkit/LICENSE"
install -m 0644 "${SRC_DIR}/packaging/doc/copyright" \
  "${STAGE_DIR}/usr/share/doc/lenovo-legion-toolkit/copyright"
install -m 0644 "${SRC_DIR}/README.md" \
  "${STAGE_DIR}/usr/share/doc/lenovo-legion-toolkit/README.md"

# Detect shared library dependencies cleanly via dpkg-shlibdeps or fallback
DEPENDS_LINE="libc6 (>= 2.38), libstdc++6 (>= 14), libgcc-s1, libqt6dbus6 (>= 6.8), libqt6widgets6 (>= 6.8), libqt6concurrent6 (>= 6.8), libkf6globalaccel6"
if command -v dpkg-shlibdeps >/dev/null 2>&1; then
  TMP_CTRL="$(mktemp -d /tmp/llt-shlib.XXXXXX)"
  mkdir -p "${TMP_CTRL}/debian"
  cat > "${TMP_CTRL}/debian/control" <<'EOF'
Source: lenovo-legion-toolkit
Maintainer: Lenovo Legion Toolkit Linux Contributors <noreply@example.org>

Package: lenovo-legion-toolkit
Architecture: amd64
EOF
  pushd "${TMP_CTRL}" >/dev/null
  if SHLIBS_OUT="$(dpkg-shlibdeps -O \
    "${STAGE_DIR}/usr/sbin/legion-toolkitd" \
    "${STAGE_DIR}/usr/bin/legion-toolkit-cli" \
    "${STAGE_DIR}/usr/bin/legion-toolkit" 2>/dev/null)"; then
    PARSED_DEPS="$(printf '%s\n' "${SHLIBS_OUT}" | sed -n 's/^shlibs:Depends=//p')"
    if [ -n "${PARSED_DEPS}" ]; then
      DEPENDS_LINE="${PARSED_DEPS}"
    fi
  fi
  popd >/dev/null
  rm -rf "${TMP_CTRL}"
fi

INSTALLED_SIZE="$(cd "${STAGE_DIR}" && du -sk --exclude=DEBIAN . | awk '{print $1}')"

cat > "${STAGE_DIR}/DEBIAN/control" <<EOF
Package: lenovo-legion-toolkit
Version: 2.5.0-1
Section: utils
Priority: optional
Architecture: amd64
Installed-Size: ${INSTALLED_SIZE}
Depends: init-system-helpers, python3, ${DEPENDS_LINE}, qt6-wayland, qt6-qpa-plugins
Recommends: fonts-noto-cjk, kscreen, libkf6kcmutils-bin
Suggests: pkexec, wine, fwupd, plasma-discover, brightnessctl, power-profiles-daemon, gstreamer1.0-tools, gstreamer1.0-pipewire, gstreamer1.0-plugins-base, xdg-desktop-portal-kde, curl
Maintainer: Lenovo Legion Toolkit Linux Contributors <noreply@example.org>
Homepage: https://github.com/zybin7890/LenovoLegionToolkit
Description: Native C++26 Linux control toolkit for Lenovo Legion laptops
 Provides a privileged sysfs/ACPI hardware daemon (legion-toolkitd),
 full-featured CLI (legion-toolkit-cli / llt), and Qt 6 KDE Wayland
 desktop dashboard (legion-toolkit) for thermal modes (including Extreme),
 mainline lenovo-wmi-other hwmon & custom power limits, battery
 charge_types/thresholds, hardware switches, 4-zone RGB keyboard
 lighting, sleep-safe dGPU state/blockers, and AC power automation.
EOF
chmod 0644 "${STAGE_DIR}/DEBIAN/control"

cat > "${STAGE_DIR}/DEBIAN/conffiles" <<'EOF'
/etc/lenovo-legion-toolkit/config.ini
/etc/udev/rules.d/99-lenovo-legion-toolkit.rules
EOF
chmod 0644 "${STAGE_DIR}/DEBIAN/conffiles"

cat > "${STAGE_DIR}/DEBIAN/preinst" <<'EOF'
#!/bin/sh
set -e
# dpkg may supply a previous version even on install after remove.
if [ "$1" = install ]; then
  touch /run/lenovo-legion-toolkit.install
else
  rm -f /run/lenovo-legion-toolkit.install
fi
EOF
chmod 0755 "${STAGE_DIR}/DEBIAN/preinst"

cat > "${STAGE_DIR}/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = "configure" ]; then
  if ! getent group legion >/dev/null 2>&1; then
    groupadd -r legion || true
  fi
  if [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
    systemctl daemon-reload || true
    if [ -f /run/lenovo-legion-toolkit.install ]; then
      systemctl enable lenovo-legion-toolkit.service
      deb-systemd-invoke start lenovo-legion-toolkit.service
    elif systemctl is-active --quiet lenovo-legion-toolkit.service || systemctl is-enabled --quiet lenovo-legion-toolkit.service; then
      deb-systemd-invoke restart lenovo-legion-toolkit.service
    fi
  fi
  rm -f /run/lenovo-legion-toolkit.install
  if command -v udevadm >/dev/null 2>&1; then
    udevadm control --reload-rules >/dev/null 2>&1 || true
  fi
  if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database -q /usr/share/applications || true
  fi
fi
exit 0
EOF
chmod 0755 "${STAGE_DIR}/DEBIAN/postinst"

cat > "${STAGE_DIR}/DEBIAN/prerm" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = "remove" ] || [ "$1" = "deconfigure" ]; then
  if [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
    systemctl stop lenovo-legion-toolkit.service >/dev/null 2>&1 || true
    systemctl disable lenovo-legion-toolkit.service >/dev/null 2>&1 || true
  fi
fi
exit 0
EOF
chmod 0755 "${STAGE_DIR}/DEBIAN/prerm"

cat > "${STAGE_DIR}/DEBIAN/postrm" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = "purge" ]; then
  rm -f /etc/lenovo-legion-toolkit/automation.ini
  rmdir /etc/lenovo-legion-toolkit 2>/dev/null || true
  rm -f /run/lenovo-legion-toolkit.sock
fi
if [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
  systemctl daemon-reload || true
fi
exit 0
EOF
chmod 0755 "${STAGE_DIR}/DEBIAN/postrm"

find "${STAGE_DIR}" -type d -exec chmod 0755 {} +

(
  cd "${STAGE_DIR}"
  find . -path './DEBIAN' -prune -o -type f -printf '%P\n' | LC_ALL=C sort | xargs md5sum > DEBIAN/md5sums
)
chmod 0644 "${STAGE_DIR}/DEBIAN/md5sums"

mkdir -p "$(dirname "${OUT_DEB}")"
dpkg-deb --root-owner-group --build "${STAGE_DIR}" "${OUT_DEB}"
ls -lh "${OUT_DEB}"
