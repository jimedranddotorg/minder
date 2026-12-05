%define dkms_name minder
%define _dkms_src %{_usrsrc}/%{dkms_name}-%{version}

Name:           minder-dkms
Version:        2.0.0
Release:        1
Summary:        Minder C++17 Binder IPC kernel module (Generic DKMS)
License:        GPL-2.0-only
Group:          System Environment/Kernel
URL:            https://github.com/jimedranddotorg/minder
Source0:        minder-%{version}.tar.gz
BuildArch:      noarch

Requires:       dkms
Requires:       gcc-c++
Requires:       make
Provides:       anbox-modules-dkms = %{version}-%{release}
Provides:       binder-dkms = %{version}-%{release}
Conflicts:      anbox-modules-dkms
Conflicts:      binder-dkms

%description
Distribution-agnostic DKMS RPM package for Minder, a clean-room freestanding
C++17 Binder IPC engine derived from Linux 7.3.7 binder paired with a pure C11
Linux Kernel PAL (builds minder.ko with MODULE_ALIAS("binder_linux")).
Requires zero vendor-specific RPM macros.

%prep
%setup -q -n minder-%{version}

%build
# Built via DKMS against installed kernel headers.

%install
install -d -m 0755 "%{buildroot}%{_dkms_src}/pal"
cp -a VERSION Kbuild Makefile dkms.conf LICENSE README.md include core config "%{buildroot}%{_dkms_src}/"
cp -a pal/linux "%{buildroot}%{_dkms_src}/pal/"

install -D -m 0644 config/minder.conf "%{buildroot}/etc/modules-load.d/minder.conf"
install -D -m 0644 config/99-minder.rules "%{buildroot}/lib/udev/rules.d/99-minder.rules"

%post
if command -v dkms >/dev/null 2>&1; then
    dkms add -m %{dkms_name} -v %{version} --rpm_safe_upgrade >/dev/null 2>&1 || :
    for kdir in /lib/modules/*/build; do
        [ -d "$kdir" ] || continue
        kver="${kdir#/lib/modules/}"
        kver="${kver%/build}"
        dkms build -m %{dkms_name} -v %{version} -k "$kver" >/dev/null 2>&1 || :
        dkms install -m %{dkms_name} -v %{version} -k "$kver" >/dev/null 2>&1 || :
    done
fi

%preun
if [ "$1" -eq 0 ] && command -v dkms >/dev/null 2>&1; then
    dkms remove -m %{dkms_name} -v %{version} --all --rpm_safe_upgrade >/dev/null 2>&1 || :
fi

%files
%license LICENSE
%doc README.md
%{_dkms_src}
%config(noreplace) /etc/modules-load.d/minder.conf
%config(noreplace) /lib/udev/rules.d/99-minder.rules

%changelog
* Sat Dec 05 2026 James Ed Randson <jimedrand@disroot.org> - 2.0.0-1
- Initial generic vendor-macro-free DKMS RPM package
