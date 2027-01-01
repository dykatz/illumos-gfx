UTSBASE = ../..
MODULE = igfx
OBJECTS = $(IGFX_OBJS:%=$(OBJS_DIR)/%)
LINTS = $(IGFX_OBJS:%.o=$(LINTS_DIR)/%.ln)
ROOTMODULE = $(ROOT_DRV_DIR)/$(MODULE)
CONF_SRCDIR = $(UTSBASE)/common/io/igfx

FWDIR = $(UTSBASE)/common/io/igfx/firmware
FWFILES = kbl_guc_70.1.1.bin kbl_huc_4.0.0.bin kbl_dmc_ver1_04.bin
ROOTFIRMWARE = $(FWFILES:%=$(ROOT_FIRMWARE_DIR)/$(MODULE)/%)

include $(UTSBASE)/intel/Makefile.intel

LDFLAGS += -N misc/gdi

ALL_TARGET = $(BINARY) $(SRC_CONFFILE)
LINT_TARGET = $(MODULE).lint
INSTALL_TARGET = $(BINARY) $(ROOTMODULE) $(ROOT_CONFFILE) $(ROOTFIRMWARE)

.KEEP_STATE:
def: $(DEF_DEPS)
all: $(ALL_DEPS)
clean: $(CLEAN_DEPS)
clobber: $(CLOBBER_DEPS)
lint: $(LINT_DEPS)
modlintlib: $(MODLINTLIB_DEPS)
clean.lint: $(CLEAN_LINT_DEPS)
install: $(INSTALL_DEPS)

include $(UTSBASE)/intel/Makefile.targ
