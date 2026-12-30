PROG = gate_a_fd
OBJS = gate_a_fd.o
SRCS = $(OBJS:%.o=%.c)

include $(SRC)/cmd/Makefile.cmd

LDLIBS += -lgfx

all: $(PROG)

install: all $(ROOTPROG)

clean:
	$(RM) $(OBJS)

clobber: clean
	$(RM) $(PROG)
