#
# This file and its contents are supplied under the terms of the
# Common Development and Distribution License ("CDDL"), version 1.0.
# You may only use this file in accordance with the terms of version
# 1.0 of the CDDL.
#

MODULE = igfx.so
MDBTGT = kvm

MODSRCS = igfx.c

include ../../../Makefile.cmd
include ../../../Makefile.cmd.64
include ../../Makefile.amd64
include ../../Makefile.module

CPPFLAGS += -I$(SRC)/uts/common/io/igfx
