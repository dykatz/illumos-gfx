include ../Makefile.lib

HDRS = libgfx.h
ROOTHDRDIR = $(ROOT)/usr/include
ROOTHDRS = $(HDRS:%=$(ROOTHDRDIR)/%)

SUBDIRS = $(MACH)
$(BUILD64)SUBDIRS += $(MACH64)

all := TARGET = all
install := TARGET = install
clean := TARGET = clean
clobber := TARGET = clobber
lint := TARGET = lint

all install clean clobber lint: $(SUBDIRS)

_msg: FRC
	@:

install_h: $(ROOTHDRDIR) $(ROOTHDRS)

$(ROOTHDRDIR):
	$(INS.dir)

$(ROOTHDRDIR)/%: common/%
	$(INS.file)

$(SUBDIRS): FRC
	@cd $@; pwd; $(MAKE) $(TARGET)

FRC:
