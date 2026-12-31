PROG = gate_a_fd gate_c_bo gate_c_withdraw gate_c_fault gate_c_baseline \
	gate_d_sync gate_d_withdraw gate_d_vm gate_d_job gate_d_sched
OBJS = gate_a_fd.o gate_c_bo.o gate_c_withdraw.o gate_c_fault.o \
	gate_c_baseline.o gate_d_sync.o gate_d_withdraw.o gate_d_vm.o \
	gate_d_job.o gate_d_sched.o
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

gate_c_fault: gate_c_fault.o
	$(LINK.c) -o $@ gate_c_fault.o $(LDLIBS)

gate_c_baseline: gate_c_baseline.o
	$(LINK.c) -o $@ gate_c_baseline.o $(LDLIBS)

gate_d_sync: gate_d_sync.o
	$(LINK.c) -o $@ gate_d_sync.o $(LDLIBS)

gate_d_withdraw: gate_d_withdraw.o
	$(LINK.c) -o $@ gate_d_withdraw.o $(LDLIBS)

gate_d_vm: gate_d_vm.o
	$(LINK.c) -o $@ gate_d_vm.o $(LDLIBS)

gate_d_job: gate_d_job.o
	$(LINK.c) -o $@ gate_d_job.o $(LDLIBS)

gate_d_sched: gate_d_sched.o
	$(LINK.c) -o $@ gate_d_sched.o $(LDLIBS)

install: all $(ROOTPROG)

clean:
	$(RM) $(OBJS)

clobber: clean
	$(RM) $(PROG)
