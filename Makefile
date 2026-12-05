# SPDX-License-Identifier: GPL-2.0-only
#
# Minder Binder IPC - Top-Level Build & Test Makefile

VERSION		?= $(shell cat VERSION 2>/dev/null || echo 2.0.0)
KERNELRELEASE	?= $(shell uname -r)
KDIR		?= $(if $(KERNEL_SRC),$(KERNEL_SRC),/lib/modules/$(KERNELRELEASE)/build)
DESTDIR		?=

HOST_CXX	?= g++
HOST_CLANGXX	?= clang++

CORE_SRCS := \
	core/debug.cpp \
	core/stats.cpp \
	core/work_item.cpp \
	core/node.cpp \
	core/context.cpp \
	core/freeze.cpp \
	core/allocation.cpp \
	core/transaction.cpp \
	core/process.cpp \
	core/thread.cpp \
	core/core_api.cpp

TEST_SRCS := \
	$(CORE_SRCS) \
	pal/userspace/pal_userspace.cpp \
	tests/test_minder.cpp

TEST_CPPFLAGS := -Iinclude -Icore -Ipal/userspace

.PHONY: all modules modules_install install install-config uninstall \
	test test-asan test-clang tarball kmod-tarball clean help

all: modules

modules:
	$(MAKE) -C $(KDIR) M=$(CURDIR) \
		$(if $(ARCH),ARCH=$(ARCH)) \
		$(if $(CROSS_COMPILE),CROSS_COMPILE=$(CROSS_COMPILE)) \
		$(if $(LLVM),LLVM=$(LLVM)) \
		$(if $(filter-out default,$(origin CC)),CC=$(CC)) \
		$(if $(MINDER_CXX),MINDER_CXX=$(MINDER_CXX)) \
		modules

modules_install:
	$(MAKE) -C $(KDIR) M=$(CURDIR) \
		$(if $(ARCH),ARCH=$(ARCH)) \
		$(if $(CROSS_COMPILE),CROSS_COMPILE=$(CROSS_COMPILE)) \
		$(if $(DESTDIR),INSTALL_MOD_PATH=$(DESTDIR)) \
		modules_install
	@if [ -z "$(DESTDIR)" ] && command -v depmod >/dev/null 2>&1; then \
		depmod -a $(KERNELRELEASE); \
	fi

install-config:
	@if [ -d "$(DESTDIR)/etc/modprobe.preload.d" ] && [ ! -d "$(DESTDIR)/etc/modules-load.d" ]; then \
		install -D -m 0644 config/minder.conf "$(DESTDIR)/etc/modprobe.preload.d/minder"; \
	else \
		install -D -m 0644 config/minder.conf "$(DESTDIR)/etc/modules-load.d/minder.conf"; \
	fi
	install -D -m 0644 config/99-minder.rules "$(DESTDIR)/etc/udev/rules.d/99-minder.rules"

install: modules_install install-config

uninstall:
	rm -f "$(DESTDIR)/lib/modules/$(KERNELRELEASE)/extra/minder.ko"*
	rm -f "$(DESTDIR)/lib/modules/$(KERNELRELEASE)/updates/dkms/minder.ko"*
	rm -f "$(DESTDIR)/etc/modules-load.d/minder.conf"
	rm -f "$(DESTDIR)/etc/modprobe.preload.d/minder"
	rm -f "$(DESTDIR)/etc/udev/rules.d/99-minder.rules"
	@if [ -z "$(DESTDIR)" ] && command -v depmod >/dev/null 2>&1; then \
		depmod -a $(KERNELRELEASE); \
	fi

test:
	$(HOST_CXX) -std=gnu++17 -O2 -Wall -Wextra -Werror -pthread \
		$(TEST_CPPFLAGS) $(TEST_SRCS) -o tests/test_minder
	./tests/test_minder

test-asan:
	$(HOST_CXX) -std=gnu++17 -O1 -g -Wall -Wextra -Werror -pthread \
		-fsanitize=address,undefined -fno-omit-frame-pointer \
		$(TEST_CPPFLAGS) $(TEST_SRCS) -o tests/test_minder_asan
	ASAN_OPTIONS=detect_leaks=1 \
	UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
	./tests/test_minder_asan

test-clang:
	$(HOST_CLANGXX) -std=gnu++17 -O2 -Wall -Wextra -Werror -pthread \
		$(TEST_CPPFLAGS) $(TEST_SRCS) -o tests/test_minder_clang
	./tests/test_minder_clang

tarball:
	./scripts/make-source-tarball.sh "$(VERSION)"

kmod-tarball: modules
	./scripts/package-kmod-tarball.sh --ko "$(CURDIR)/minder.ko" --version "$(VERSION)"

clean:
	@if [ -d "$(KDIR)" ]; then \
		$(MAKE) -C $(KDIR) M=$(CURDIR) \
			$(if $(ARCH),ARCH=$(ARCH)) \
			$(if $(CROSS_COMPILE),CROSS_COMPILE=$(CROSS_COMPILE)) \
			clean >/dev/null 2>&1 || true; \
	fi
	rm -f minder.ko minder.mod minder.mod.c minder.mod.o \
		modules.order Module.symvers
	rm -f core/*.o core/.*.cmd \
		pal/linux/*.o pal/linux/.*.cmd \
		pal/*/*.o pal/*/*.a \
		.*.cmd *.o
	rm -rf .tmp_versions dist
	rm -f tests/test_minder tests/test_minder_asan tests/test_minder_clang

help:
	@echo "Minder $(VERSION) build targets:"
	@echo "  make [KDIR=...] [ARCH=...] [CROSS_COMPILE=...] [LLVM=1]"
	@echo "                             - Build Linux minder.ko kernel module"
	@echo "  make install               - Install minder.ko + module load + udev rules"
	@echo "  make uninstall             - Remove installed module and config files"
	@echo "  make test                  - Run host C++17 verification suite (GCC)"
	@echo "  make test-asan             - Run verification suite under ASan + UBSan"
	@echo "  make test-clang            - Run verification suite compiled with Clang++"
	@echo "  make tarball               - Build clean raw-source tarballs in dist/"
	@echo "  make kmod-tarball          - Build hybrid binary+source deploy tarball in dist/"
	@echo "  make clean                 - Remove all build artifacts"
