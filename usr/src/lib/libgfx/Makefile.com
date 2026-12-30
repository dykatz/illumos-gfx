LIBRARY = libgfx.a
VERS = .1
OBJECTS = gfx.o

include $(SRC)/lib/Makefile.lib

SRCDIR = ../common
MAPFILE = $(SRCDIR)/mapfile-vers
CPPFLAGS += -I$(SRCDIR)
LDLIBS += -lc

all: $(DYNLIB)

$(DYNLIB): $(MAPFILE)

include $(SRC)/lib/Makefile.targ
include $(SRC)/lib/Makefile.mach
