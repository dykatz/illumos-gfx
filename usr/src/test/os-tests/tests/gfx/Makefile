PROG = gate_a_fd gate_c_bo gate_c_withdraw gate_c_fault gate_c_baseline \
	gate_d_sync gate_d_withdraw gate_d_vm gate_d_job gate_d_job_cancel gate_d_command gate_d_limits \
	gate_d_lifecycle gate_d_hostile gate_d_soak gate_d_sched gate_d_multi_engine \
	gate_d_race \
	gate_e_display \
	gate_e_display_full \
	gate_e_split \
	gate_e_leases \
	gate_e_authority \
	gate_e_zone \
	gate_h_role_state \
	gate_h_suspend \
	gate_h_zone \
	gate_h_perf \
	gate_h_console \
	gate_h_console_fault \
	gate_f_igfx_provider \
	gate_f_igfx_job \
	gate_f_igfx_cancel \
	gate_f_igfx_gpuvm \
	gate_f_igfx_gpuvm_matrix \
	gate_f_igfx_fault_matrix \
	gate_f_igfx_lifecycle \
	gate_f_igfx_security \
	gate_f_igfx_conformance \
	gate_f_igfx_engines \
	gate_f_igfx_concurrent \
	gate_f_igfx_command \
	gate_f_igfx_status \
	gate_f_igfx_soak \
	gate_f_igfx_fault_scanout \
	gate_f_igfx_reset_stress \
	gate_f_igfx_isolation \
	gate_f_igfx_display \
	gate_f_igfx_display_full \
	gate_f_igfx_display_stress \
	gate_f_igfx_display_features \
	gate_f_igfx_scanout \
	gate_f_igfx_recovery \
	gate_f_igfx_modes \
	gate_f_igfx_edid \
	gate_f_igfx_firmware \
	gate_f_igfx_audio \
	gate_f_igfx_modeset \
	gate_f_igfx_hotplug \
	gate_f_igfx_combined \
	gate_f_igfx_visual
OBJS = gate_a_fd.o gate_c_bo.o gate_c_withdraw.o gate_c_fault.o \
	gate_c_baseline.o gate_d_sync.o gate_d_withdraw.o gate_d_vm.o \
	gate_d_job.o gate_d_job_cancel.o gate_d_command.o gate_d_limits.o \
	gate_d_lifecycle.o gate_d_hostile.o gate_d_soak.o gate_d_sched.o \
	gate_d_multi_engine.o \
	gate_d_race.o \
	gate_e_display.o gate_e_display_full.o gate_e_split.o \
	gate_e_leases.o \
	gate_e_authority.o gate_e_zone.o gate_h_role_state.o \
	gate_h_suspend.o \
	gate_h_zone.o gate_h_perf.o gate_h_console.o gate_h_console_fault.o \
	gate_f_igfx_provider.o \
	gate_f_igfx_job.o gate_f_igfx_cancel.o gate_f_igfx_gpuvm.o \
	gate_f_igfx_gpuvm_matrix.o gate_f_igfx_fault_matrix.o \
	gate_f_igfx_lifecycle.o gate_f_igfx_security.o \
	gate_f_igfx_conformance.o gate_f_igfx_engines.o \
	gate_f_igfx_concurrent.o \
	gate_f_igfx_command.o gate_f_igfx_status.o gate_f_igfx_soak.o \
	gate_f_igfx_fault_scanout.o \
	gate_f_igfx_reset_stress.o \
	gate_f_igfx_isolation.o \
	gate_f_igfx_display.o gate_f_igfx_display_full.o \
	gate_f_igfx_display_stress.o \
	gate_f_igfx_display_features.o \
	gate_f_igfx_scanout.o \
	gate_f_igfx_recovery.o gate_f_igfx_modes.o gate_f_igfx_edid.o \
	gate_f_igfx_firmware.o \
	gate_f_igfx_audio.o gate_f_igfx_modeset.o \
	gate_f_igfx_hotplug.o gate_f_igfx_combined.o \
	gate_f_igfx_visual.o
SRCS = $(OBJS:%.o=%.c)
DEPFILES = $(OBJS:%.o=%.d)

include $(SRC)/cmd/Makefile.cmd

LDLIBS += -lgfx -lxnet

# Generate header dependencies automatically so header changes rebuild tests.
# Compiler-emitted .d files are combined into one file because this make
# accepts only a single file per include directive.
CFLAGS += -_gcc=-MMD -_gcc=-MP
DEPINCL :sh = f=$(ls *.d 2>/dev/null | tr '\n' ' '); if [ -n "$f" ]; then cat $f > .deps.mk; echo .deps.mk; else echo /dev/null; fi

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

gate_d_job_cancel: gate_d_job_cancel.o
	$(LINK.c) -o $@ gate_d_job_cancel.o $(LDLIBS)

gate_d_command: gate_d_command.o
	$(LINK.c) -o $@ gate_d_command.o $(LDLIBS)

gate_d_limits: gate_d_limits.o
	$(LINK.c) -o $@ gate_d_limits.o $(LDLIBS)

gate_d_lifecycle: gate_d_lifecycle.o
	$(LINK.c) -o $@ gate_d_lifecycle.o $(LDLIBS)

gate_d_hostile: gate_d_hostile.o
	$(LINK.c) -o $@ gate_d_hostile.o $(LDLIBS)

gate_d_soak: gate_d_soak.o
	$(LINK.c) -o $@ gate_d_soak.o $(LDLIBS)

gate_d_sched: gate_d_sched.o
	$(LINK.c) -o $@ gate_d_sched.o $(LDLIBS)

gate_d_multi_engine: gate_d_multi_engine.o
	$(LINK.c) -o $@ gate_d_multi_engine.o $(LDLIBS)

gate_d_race: gate_d_race.o
	$(LINK.c) -o $@ gate_d_race.o $(LDLIBS)

gate_e_display: gate_e_display.o
	$(LINK.c) -o $@ gate_e_display.o $(LDLIBS)

gate_e_display_full: gate_e_display_full.o
	$(LINK.c) -o $@ gate_e_display_full.o $(LDLIBS)

gate_e_split: gate_e_split.o
	$(LINK.c) -o $@ gate_e_split.o $(LDLIBS)

gate_e_leases: gate_e_leases.o
	$(LINK.c) -o $@ gate_e_leases.o $(LDLIBS)

gate_e_authority: gate_e_authority.o
	$(LINK.c) -o $@ gate_e_authority.o $(LDLIBS)

gate_e_zone: gate_e_zone.o
	$(LINK.c) -o $@ gate_e_zone.o $(LDLIBS) -lcontract

gate_h_role_state: gate_h_role_state.o
	$(LINK.c) -o $@ gate_h_role_state.o $(LDLIBS)

gate_h_suspend: gate_h_suspend.o
	$(LINK.c) -o $@ gate_h_suspend.o $(LDLIBS)

gate_h_zone: gate_h_zone.o
	$(LINK.c) -o $@ gate_h_zone.o $(LDLIBS) -lcontract

gate_h_perf: gate_h_perf.o
	$(LINK.c) -o $@ gate_h_perf.o $(LDLIBS) -lkstat

gate_h_console: gate_h_console.o
	$(LINK.c) -o $@ gate_h_console.o $(LDLIBS)

gate_h_console_fault: gate_h_console_fault.o
	$(LINK.c) -o $@ gate_h_console_fault.o $(LDLIBS)

gate_f_igfx_provider: gate_f_igfx_provider.o
	$(LINK.c) -o $@ gate_f_igfx_provider.o $(LDLIBS)

gate_f_igfx_job: gate_f_igfx_job.o
	$(LINK.c) -o $@ gate_f_igfx_job.o $(LDLIBS)

gate_f_igfx_cancel: gate_f_igfx_cancel.o
	$(LINK.c) -o $@ gate_f_igfx_cancel.o $(LDLIBS)

gate_f_igfx_gpuvm: gate_f_igfx_gpuvm.o
	$(LINK.c) -o $@ gate_f_igfx_gpuvm.o $(LDLIBS)

gate_f_igfx_gpuvm_matrix: gate_f_igfx_gpuvm_matrix.o
	$(LINK.c) -o $@ gate_f_igfx_gpuvm_matrix.o $(LDLIBS)

gate_f_igfx_fault_matrix: gate_f_igfx_fault_matrix.o
	$(LINK.c) -o $@ gate_f_igfx_fault_matrix.o $(LDLIBS)

gate_f_igfx_lifecycle: gate_f_igfx_lifecycle.o
	$(LINK.c) -o $@ gate_f_igfx_lifecycle.o $(LDLIBS)

gate_f_igfx_security: gate_f_igfx_security.o
	$(LINK.c) -o $@ gate_f_igfx_security.o $(LDLIBS)

gate_f_igfx_conformance: gate_f_igfx_conformance.o
	$(LINK.c) -o $@ gate_f_igfx_conformance.o $(LDLIBS)

gate_f_igfx_engines: gate_f_igfx_engines.o
	$(LINK.c) -o $@ gate_f_igfx_engines.o $(LDLIBS)

gate_f_igfx_concurrent: gate_f_igfx_concurrent.o
	$(LINK.c) -o $@ gate_f_igfx_concurrent.o $(LDLIBS)

gate_f_igfx_command: gate_f_igfx_command.o
	$(LINK.c) -o $@ gate_f_igfx_command.o $(LDLIBS)

gate_f_igfx_status: gate_f_igfx_status.o
	$(LINK.c) -o $@ gate_f_igfx_status.o $(LDLIBS)

gate_f_igfx_soak: gate_f_igfx_soak.o
	$(LINK.c) -o $@ gate_f_igfx_soak.o $(LDLIBS)

gate_f_igfx_fault_scanout: gate_f_igfx_fault_scanout.o
	$(LINK.c) -o $@ gate_f_igfx_fault_scanout.o $(LDLIBS)

gate_f_igfx_reset_stress: gate_f_igfx_reset_stress.o
	$(LINK.c) -o $@ gate_f_igfx_reset_stress.o $(LDLIBS)

gate_f_igfx_isolation: gate_f_igfx_isolation.o
	$(LINK.c) -o $@ gate_f_igfx_isolation.o $(LDLIBS)

gate_f_igfx_display: gate_f_igfx_display.o
	$(LINK.c) -o $@ gate_f_igfx_display.o $(LDLIBS)

gate_f_igfx_display_full: gate_f_igfx_display_full.o
	$(LINK.c) -o $@ gate_f_igfx_display_full.o $(LDLIBS)

gate_f_igfx_display_stress: gate_f_igfx_display_stress.o
	$(LINK.c) -o $@ gate_f_igfx_display_stress.o $(LDLIBS)

gate_f_igfx_display_features: gate_f_igfx_display_features.o
	$(LINK.c) -o $@ gate_f_igfx_display_features.o $(LDLIBS)

gate_f_igfx_scanout: gate_f_igfx_scanout.o
	$(LINK.c) -o $@ gate_f_igfx_scanout.o $(LDLIBS)

gate_f_igfx_recovery: gate_f_igfx_recovery.o
	$(LINK.c) -o $@ gate_f_igfx_recovery.o $(LDLIBS)

gate_f_igfx_modes: gate_f_igfx_modes.o
	$(LINK.c) -o $@ gate_f_igfx_modes.o $(LDLIBS)

gate_f_igfx_edid: gate_f_igfx_edid.o igfx_edid_test.o
	$(LINK.c) -o $@ gate_f_igfx_edid.o igfx_edid_test.o $(LDLIBS)

igfx_edid_test.o: ../../../../uts/common/io/igfx/igfx_edid.c
	$(COMPILE.c) -o $@ ../../../../uts/common/io/igfx/igfx_edid.c

gate_f_igfx_firmware: gate_f_igfx_firmware.o igfx_firmware_test.o
	$(LINK.c) -o $@ gate_f_igfx_firmware.o igfx_firmware_test.o $(LDLIBS)

igfx_firmware_test.o: ../../../../uts/common/io/igfx/igfx_firmware.c
	$(COMPILE.c) -o $@ ../../../../uts/common/io/igfx/igfx_firmware.c

gate_f_igfx_audio: gate_f_igfx_audio.o
	$(LINK.c) -o $@ gate_f_igfx_audio.o $(LDLIBS)

gate_f_igfx_modeset: gate_f_igfx_modeset.o
	$(LINK.c) -o $@ gate_f_igfx_modeset.o $(LDLIBS)

gate_f_igfx_hotplug: gate_f_igfx_hotplug.o
	$(LINK.c) -o $@ gate_f_igfx_hotplug.o $(LDLIBS)

gate_f_igfx_combined: gate_f_igfx_combined.o
	$(LINK.c) -o $@ gate_f_igfx_combined.o $(LDLIBS)

gate_f_igfx_visual: gate_f_igfx_visual.o
	$(LINK.c) -o $@ gate_f_igfx_visual.o $(LDLIBS)

install: all $(ROOTPROG)

clean:
	$(RM) $(OBJS) $(DEPFILES) igfx_edid_test.o igfx_edid_test.d igfx_firmware_test.o igfx_firmware_test.d .deps.mk

clobber: clean
	$(RM) $(PROG)

include $(DEPINCL)
