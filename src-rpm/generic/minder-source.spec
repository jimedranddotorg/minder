Name:           minder-source
Version:        2.0.0
Release:        1
Summary:        Minder C++17 Binder IPC raw kernel module & cross-OS sources
License:        GPL-2.0-only
Group:          Development/System
URL:            https://github.com/jimedranddotorg/minder
Source0:        minder-%{version}.tar.gz
BuildArch:      noarch

%description
Self-contained raw source tree for Minder, a clean-room freestanding C++17
Binder IPC core derived from Linux 7.3.7 binder together with C11 Platform
Abstraction Layers for Linux and BSD kernels, host verification tests, and
packaging definitions. Installs cleanly into %{_usrsrc}/minder-%{version} for
manual Kbuild compilation, cross-compilation, or custom DKMS/kernel integration
with no DKMS runtime dependency.

%prep
%setup -q -n minder-%{version}

%build
# Raw source package; no build performed at package creation time.

%install
install -d -m 0755 "%{buildroot}%{_usrsrc}/minder-%{version}"
cp -a VERSION Kbuild Makefile dkms.conf LICENSE README.md INSTALL.sh UNINSTALL.sh \
    include core pal config packaging scripts tests "%{buildroot}%{_usrsrc}/minder-%{version}/"

%files
%license LICENSE
%doc README.md
%{_usrsrc}/minder-%{version}

%changelog
* Sat Dec 05 2026 James Ed Randson <jimedrand@disroot.org> - 2.0.0-1
- Initial generic vendor-macro-free raw source RPM package
