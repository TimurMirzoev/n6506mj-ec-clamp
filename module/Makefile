# SPDX-License-Identifier: GPL-2.0-only
# Outer wrapper only; the kbuild part is in ./Kbuild.
# KDIR = kernel build tree (DKMS passes it); LLVM=1 only for kernels built with clang, otherwise the default (gcc).
KDIR ?= /lib/modules/$(shell uname -r)/build
LLVM_FLAG := $(if $(shell grep -s '^CONFIG_CC_IS_CLANG=y' $(KDIR)/.config),LLVM=1)

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) $(LLVM_FLAG) modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) $(LLVM_FLAG) clean
