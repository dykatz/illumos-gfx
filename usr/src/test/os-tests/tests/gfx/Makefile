PROG = gate_a_fd gate_c_bo gate_c_withdraw
OBJS = gate_a_fd.o gate_c_bo.o gate_c_withdraw.o
SRCS = $(OBJS:%.o=%.c)

include $(SRC)/cmd/Makefile.cmd

LDLIBS += -lgfx -lxnet

all: $(PROG)

gate_a_fd: gate_a_fd.o
	$(LINK.c) -o $@ gate_a_fd.o $(LDLIBS)

gate_c_bo: gate_c_bo.o
	$(LINK.c) -o $@ gate_c_bo.o $(LDLIBS)

gate_c_withdraw: gate_c_withdraw.o
	$(LINK.c) -o $@ gate_c_withdraw.o $(LDLIBS)

install: all $(ROOTPROG)

clean:
	$(RM) $(OBJS)

clobber: clean
	$(RM) $(PROG)
