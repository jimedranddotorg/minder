%define module_name minder
%define module_dir  kernel-source-%module_name-%module_version
%define module_version 2.0.0
%define kmod_dir    /lib/modules/%kversion-%flavour-%krelease
%define kbuild_dir  /usr/src/linux-%kversion-%flavour-%krelease
%define kernel_srcdir %{?kernel_src:%kernel_src}%{!?kernel_src:%_usrsrc/kernel/sources}

Name:           kernel-modules-%module_name-%flavour
Version:        %module_version
Release:        alt1.%kcode
Summary:        Minder C++17 Binder IPC kernel module for %flavour
License:        GPL-2.0-only
Group:          System/Kernel and hardware
URL:            https://github.com/jimedranddotorg/minder
Packager:       James Ed Randson <jimedrand@disroot.org>

BuildRequires:  rpm-build-kernel
BuildRequires:  kernel-headers-modules-%flavour
BuildRequires:  kernel-source-%module_name = %version
BuildRequires:  gcc-c++

Requires:       kernel-image-%flavour = %kversion-%krelease
Provides:       kernel-modules-binder-%flavour = %version-%release
Provides:       kmod(binder_linux.ko)
Conflicts:      kernel-modules-anbox-%flavour

%description
Compiled Minder C++17 Binder IPC kernel module (minder.ko with alias
binder_linux) built against ALT Linux %flavour (%kversion-%krelease).

%prep
%setup -c -T
tar -xjf "%kernel_srcdir/kernel-source-%module_name-%module_version.tar.bz2"

%build
cd "%module_dir"
make -C "%kbuild_dir" M="$PWD" -j%{?_smp_build_ncpus:%_smp_build_ncpus}%{!?_smp_build_ncpus:1} modules

%install
cd "%module_dir"
install -D -m 0644 minder.ko "%{buildroot}%kmod_dir/extra/minder/minder.ko"
install -D -m 0644 config/minder.conf "%{buildroot}/etc/modules-load.d/minder.conf"
install -D -m 0644 config/99-minder.rules "%{buildroot}/lib/udev/rules.d/99-minder.rules"

%post
/sbin/depmod -a %kversion-%flavour-%krelease >/dev/null 2>&1 || :

%postun
/sbin/depmod -a %kversion-%flavour-%krelease >/dev/null 2>&1 || :

%files
%kmod_dir/extra/minder/minder.ko
%config(noreplace) /etc/modules-load.d/minder.conf
%config(noreplace) /lib/udev/rules.d/99-minder.rules

%changelog
* Sat Dec 05 2026 James Ed Randson <jimedrand@disroot.org> 2.0.0-alt1
- Initial ALT Linux kernel-modules-minder-%flavour package
