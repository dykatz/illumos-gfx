UTSBASE = ../..
MODULE = gfxcore
OBJECTS = $(GFXCORE_OBJS:%=$(OBJS_DIR)/%)
LINTS = $(GFXCORE_OBJS:%.o=$(LINTS_DIR)/%.ln)
ROOTMODULE = $(ROOT_MISC_DIR)/$(MODULE)

include $(UTSBASE)/intel/Makefile.intel

LDFLAGS += -M $(UTSBASE)/common/io/gfxcore/gfxcore.map

ALL_TARGET = $(BINARY)
LINT_TARGET = $(MODULE).lint
INSTALL_TARGET = $(BINARY) $(ROOTMODULE)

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
