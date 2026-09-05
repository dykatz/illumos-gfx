LIBRARY = libgfx.a
VERS = .1
OBJECTS = gfx.o
SRCDIR = ../common
MAPFILE = $(SRCDIR)/mapfile-vers

include $(SRC)/lib/Makefile.lib

CPPFLAGS += -I$(SRCDIR)

$(DYNLIB): $(MAPFILE)
