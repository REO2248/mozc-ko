# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause

repo := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/../..)
BAZEL ?= bazelisk
BAZEL_BIN ?= $(repo)/src/bazel-bin
OUT_DIR ?= $(CURDIR)
CC := $(if $(filter default,$(origin CC)),clang,$(CC))
export CC

.PHONY: build install uninstall deb
build:
	cd "$(repo)/src" && "$(BAZEL)" $(BAZEL_STARTUP_FLAGS) --host_jvm_args=-Xmx3g build --jobs=4 -c opt \
		//unix/fcitx5:fcitx5-mozc-ko.so //unix/fcitx5:mozc-ko-server //unix/fcitx5:runtime_licenses

install:
	DESTDIR="$(DESTDIR)" bash "$(repo)/packaging/linux/install.sh" "$(BAZEL_BIN)"

uninstall:
	DESTDIR="$(DESTDIR)" bash "$(repo)/packaging/linux/install.sh" --uninstall

deb: build
	bash "$(repo)/packaging/linux/build-deb.sh" "$(BAZEL_BIN)" "$(VERSION)" "$(OUT_DIR)"
