#
# spec file for package minder-dkms
#
# Copyright (c) 2026 James "Jim" Ed Randson <jimedrand@disroot.org>
#
# This file is licensed under GPL-2.0-only.
#

%define dkms_name minder
%define _dkms_src %{_usrsrc}/%{dkms_name}-%{version}
# rpm-config-SUSE's modulesload generator turns /usr/lib/modules-load.d/minder.conf
# into "Requires: (kmod(minder.ko) if kernel)". Only minder-kmp provides that,
# and this package conflicts with minder-kmp, so zypper resorts to removing every kernel.
%global __requires_exclude ^\\(kmod\\(minder\\.ko\\) if kernel\\)$

Name:           minder-dkms
Version:        0
Release:        0
Summary:        Minder portable C++17 IPC kernel module (openSUSE DKMS)
License:        GPL-2.0-only
Group:          System/Kernel
URL:            https://github.com/jimedranddotorg/minder
Source0:        minder-%{version}.tar.gz
Source1:        minder-dkms.rpmlintrc
BuildArch:      noarch
BuildRequires:  systemd-rpm-macros
Requires:       dkms
Requires:       gcc-c++
Requires:       kernel-devel
Requires:       make
Provides:       anbox-modules-dkms = %{version}
Provides:       binder-dkms = %{version}
Provides:       kmod(binder_linux.ko)
Conflicts:      anbox-kmp
Conflicts:      anbox-modules-dkms
Conflicts:      binder-dkms
Conflicts:      binder-kmp
Conflicts:      binder-kmp-default
Conflicts:      binder-kmp-longterm
Conflicts:      minder-kmp
Conflicts:      minder-kmp-default
Conflicts:      minder-kmp-longterm
Obsoletes:      anbox-modules-dkms < %{version}
Obsoletes:      binder-dkms < %{version}
%{?systemd_requires}

%description
DKMS source package for Minder, an independent C++17 IPC kernel driver for
Linux. Minder creates native /dev/minder* devices and the minder filesystem,
while providing /dev/binder* symlinks, a binder filesystem alias, and the
binder_linux module alias so Waydroid and Android tools work without changes.

DKMS rebuilds minder.ko automatically when new kernels are installed.

%prep
%autosetup -n minder-%{version}

%build
# Built at install time via DKMS against installed kernel headers.

%install
install -d -m 0755 "%{buildroot}%{_dkms_src}/pal"
cp -a VERSION Kbuild Makefile LICENSE README.md include core config "%{buildroot}%{_dkms_src}/"
cp -a pal/linux "%{buildroot}%{_dkms_src}/pal/"

cat > "%{buildroot}%{_dkms_src}/dkms.conf" << 'EOF'
PACKAGE_NAME="minder"
PACKAGE_VERSION="%{version}"
BUILT_MODULE_NAME[0]="minder"
DEST_MODULE_LOCATION[0]="/updates/dkms"
AUTOINSTALL="yes"
REMAKE_INITRD="yes"
MAKE[0]="if grep -q '^CONFIG_CC_IS_CLANG=y' ${kernel_source_dir}/.config ${kernel_source_dir}/include/config/auto.conf 2>/dev/null; then make KDIR=${kernel_source_dir} LLVM=1 modules; else make KDIR=${kernel_source_dir} modules; fi"
CLEAN="make KDIR=${kernel_source_dir} clean"
EOF

install -d -m 0755 "%{buildroot}%{_libexecdir}/dkms"
cat > "%{buildroot}%{_libexecdir}/dkms/minder-dkms-rebuild" << 'EOFSCRIPT'
#!/bin/bash

KERNEL_VERSION="$1"
MODULE_NAME="minder"
MODULE_VERSION="%{version}"

if [ -z "$KERNEL_VERSION" ]; then
    KERNEL_VERSION=$(uname -r)
fi

if ! command -v dkms >/dev/null 2>&1; then
    exit 0
fi

if ! dkms status -m "$MODULE_NAME" -v "$MODULE_VERSION" >/dev/null 2>&1; then
    exit 0
fi

dkms build -m "$MODULE_NAME" -v "$MODULE_VERSION" -k "$KERNEL_VERSION" 2>/dev/null
dkms install -m "$MODULE_NAME" -v "$MODULE_VERSION" -k "$KERNEL_VERSION" 2>/dev/null

exit 0
EOFSCRIPT
chmod 0755 "%{buildroot}%{_libexecdir}/dkms/minder-dkms-rebuild"

install -d -m 0755 "%{buildroot}%{_unitdir}"
cat > "%{buildroot}%{_unitdir}/minder-dkms-rebuild.service" << 'EOFSERVICE'
[Unit]
Description=Rebuild minder-dkms DKMS module for running kernel
ConditionPathExists=%{_libexecdir}/dkms/minder-dkms-rebuild
After=local-fs.target

[Service]
Type=oneshot
ExecStart=%{_libexecdir}/dkms/minder-dkms-rebuild
RemainAfterExit=no
StandardOutput=journal
StandardError=journal

[Install]
WantedBy=multi-user.target
EOFSERVICE

install -D -m 0644 config/minder.conf "%{buildroot}%{_modulesloaddir}/minder.conf"
install -D -m 0644 config/99-minder.rules "%{buildroot}%{_udevrulesdir}/99-minder.rules"

%pre
if [ -x /usr/sbin/dkms ] || [ -x /usr/bin/dkms ]; then
    INSTALLED_VERSIONS=$(dkms status -m %{dkms_name} 2>/dev/null | grep -v "%{version}" | awk -F'[,/ ]+' '{print $2}' | sort -u)
    for old_ver in $INSTALLED_VERSIONS; do
        if [ -n "$old_ver" ]; then
            dkms remove -m %{dkms_name} -v "$old_ver" --all 2>/dev/null || true
        fi
    done
fi
%service_add_pre minder-dkms-rebuild.service

%post
if [ -x /usr/sbin/dkms ] || [ -x /usr/bin/dkms ]; then
    dkms add -m %{dkms_name} -v %{version} --rpm_safe_upgrade 2>/dev/null || true

    for kernel in /lib/modules/*; do
        kernel_version=$(basename "$kernel")
        if [ -d "$kernel/build" ] || [ -L "$kernel/build" ]; then
            dkms build -m %{dkms_name} -v %{version} -k "$kernel_version" 2>/dev/null || true
            dkms install -m %{dkms_name} -v %{version} -k "$kernel_version" 2>/dev/null || true
        fi
    done
fi

if [ ! -f %{_modulesloaddir}/minder.conf ]; then
    install -D -m 0644 %{_dkms_src}/config/minder.conf %{_modulesloaddir}/minder.conf
fi
if [ ! -f %{_udevrulesdir}/99-minder.rules ]; then
    install -D -m 0644 %{_dkms_src}/config/99-minder.rules %{_udevrulesdir}/99-minder.rules
fi
if [ -x /usr/bin/udevadm ]; then
    udevadm control --reload-rules 2>/dev/null || true
    udevadm trigger --subsystem-match=misc 2>/dev/null || true
fi

%service_add_post minder-dkms-rebuild.service

if lsmod | grep -q '^minder\b'; then
    modprobe -r minder 2>/dev/null || true
fi
modprobe minder 2>/dev/null || true

%preun
if [ "$1" = "0" ]; then
    if lsmod | grep -q '^minder\b'; then
        modprobe -r minder 2>/dev/null || true
    fi

    if [ -x /usr/sbin/dkms ] || [ -x /usr/bin/dkms ]; then
        dkms remove -m %{dkms_name} -v %{version} --all --rpm_safe_upgrade 2>/dev/null || true
    fi
fi
%service_del_preun minder-dkms-rebuild.service

%postun
if [ "$1" = "0" ]; then
    rm -f %{_modulesloaddir}/minder.conf
    rm -f %{_udevrulesdir}/99-minder.rules

    if [ -x /usr/bin/udevadm ]; then
        udevadm control --reload-rules 2>/dev/null || true
    fi

    rm -rf %{_dkms_src}

    if [ -x /usr/sbin/dkms ] || [ -x /usr/bin/dkms ]; then
        for kernel in /lib/modules/*; do
            kernel_version=$(basename "$kernel")
            dkms remove -m %{dkms_name} -v %{version} -k "$kernel_version" 2>/dev/null || true
        done
    fi
fi
%service_del_postun minder-dkms-rebuild.service

%posttrans
if [ -x /usr/sbin/dkms ] || [ -x /usr/bin/dkms ]; then
    CURRENT_KERNEL=$(uname -r)
    dkms build -m %{dkms_name} -v %{version} -k "$CURRENT_KERNEL" 2>/dev/null || true
    dkms install -m %{dkms_name} -v %{version} -k "$CURRENT_KERNEL" 2>/dev/null || true
fi

%files
%license LICENSE
%doc README.md docs/AIDL.md
%{_dkms_src}/
%dir %{_libexecdir}/dkms
%{_libexecdir}/dkms/minder-dkms-rebuild
%{_unitdir}/minder-dkms-rebuild.service
%dir %{_modulesloaddir}
%{_modulesloaddir}/minder.conf
%{_udevrulesdir}/99-minder.rules

%changelog
