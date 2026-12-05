%define module_name minder
%define kernel_srcdir %{?kernel_src:%kernel_src}%{!?kernel_src:%_usrsrc/kernel/sources}

Name:           kernel-source-%module_name
Version:        2.0.0
Release:        alt1
Summary:        Minder C++17 Binder IPC kernel module sources
License:        GPL-2.0-only
Group:          Development/Kernel
URL:            https://github.com/jimedranddotorg/minder
BuildArch:      noarch
Source0:        minder-%{version}.tar.gz

BuildRequires:  tar
BuildRequires:  bzip2
Provides:       kernel-source-binder = %version-%release

%description
Clean-room freestanding C++17 Binder IPC engine derived from Linux 7.3.7 binder
together with the pure C11 Linux Kernel Platform Abstraction Layer (PAL).
This package provides the raw source tarball formatted for ALT Linux
rpm-build-kernel module builds.

%prep
%setup -n minder-%{version}

%install
stage="kernel-source-%module_name-%version"
rm -rf "$stage"
mkdir -p "$stage/pal"
cp -a VERSION Kbuild Makefile dkms.conf LICENSE README.md include core config "$stage/"
cp -a pal/linux "$stage/pal/"

mkdir -p "%{buildroot}%kernel_srcdir"
tar -cjf "%{buildroot}%kernel_srcdir/kernel-source-%module_name-%version.tar.bz2" "$stage"

%files
%doc README.md
%license LICENSE
%kernel_srcdir/kernel-source-%module_name-%version.tar.bz2

%changelog
* Sat Dec 05 2026 James Ed Randson <jimedrand@disroot.org> 2.0.0-alt1
- Initial ALT Linux kernel-source-minder package
