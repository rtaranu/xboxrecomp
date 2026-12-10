# The one-guest-CPU kernel_threads title, built with nxdk (README.md).
#   make NXDK_DIR=<nxdk checkout>
# gives bin/default.xbe and kernel-threads.iso.

XBE_TITLE = kernel-threads
GEN_XISO = $(XBE_TITLE).iso
SRCS = $(CURDIR)/main.c $(CURDIR)/report.c $(CURDIR)/cases_atomic.c \
       $(CURDIR)/cases_who.c $(CURDIR)/cases_wake.c \
       $(CURDIR)/cases_suspend.c $(CURDIR)/cases_lock.c $(CURDIR)/cases_irq.c \
       $(CURDIR)/cases_io.c $(CURDIR)/cases_boost.c $(CURDIR)/cases_prio.c \
       $(CURDIR)/util.c \
       $(CURDIR)/atomic_ops.s
NXDK_DIR ?= $(HOME)/nxdk

# No jump tables, in this title or in the nxdk libraries this make builds:
# clang dispatches a switch with "mov reg, [table + idx*4]; jmp reg", which
# the translator lifts as an indirect call and cannot resolve (README.md).
# Run "build.sh clean" once when this changes, so the libraries rebuild.
CFLAGS += -fno-jump-tables
CXXFLAGS += -fno-jump-tables

include $(NXDK_DIR)/Makefile
