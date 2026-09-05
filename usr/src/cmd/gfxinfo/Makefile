PROG = gfxinfo
OBJS = gfxinfo.o
SRCS = $(OBJS:%.o=%.c)

include ../Makefile.cmd

LDLIBS += -lgfx

all: $(PROG)

install: all $(ROOTPROG)

clean:
	$(RM) $(OBJS)

clobber: clean
	$(RM) $(PROG)
