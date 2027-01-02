#!/usr/bin/ksh93

#
# This file and its contents are supplied under the terms of the
# Common Development and Distribution License ("CDDL"), version 1.0.
# You may only use this file in accordance with the terms of version
# 1.0 of the CDDL.
#

# Copyright 2026 Dylan Katz

#
# Build the in-tree gfx tree and the Gate A/C/D/E tests, then run them with
# libgfx loaded from the proto area instead of the host's system directories.
# gate_c_withdraw and gate_d_withdraw withdraw/reload the synthetic provider
# module.
#
# With --igfx, also run the full synthetic suite, then temporarily bind the
# Intel igfx driver (bringup_selftest=1, bringup_provider=1, bringup_display=1),
# run the Gate F igfx hardware tests (including scanout recovery and
# live-withdrawal), and clean up the igfx alias/module/config/path state.
# This loads kernel modules and executes hardware tests; get explicit approval
# before running it.
#
# With --igfx-hotplug-wait [seconds], attach igfx in display-only mode and run
# gate_f_igfx_hotplug --wait for an operator physical disconnect/reconnect
# check, then clean up.
#
# With --igfx-visual, attach igfx in display-only mode and run the
# operator-driven visual/console observation test, then clean up.
#
# With --igfx-console-fault, attach igfx display-only with fault injection,
# run the dedicated negative console-restore test, verify the FMA ereport and
# recovery, then clean up.  This test requires explicit approval, SSH/serial
# recovery access and visual console observation; it is never run by --igfx.
#
# With --igfx-firmware, install the vendored firmware temporarily, exercise
# negative-image attach failures (missing, truncated, wrong-version, oversized
# and malformed images) and two positive attach/detach cycles.
#
# With --igfx-power, run the full --igfx suite with bringup_power=1 enabled
# (power probe, DMC/DC5/power-well management, GT RC6, PM components).
#
# Usage:
#   ./run-tests.sh [/dev/gfx/displayN /dev/gfx/renderN]
#   ./run-tests.sh --igfx [--] [/dev/gfx/displayN /dev/gfx/renderN]
#   ./run-tests.sh --igfx-hotplug-wait [seconds]
#   ./run-tests.sh --igfx-visual
#   ./run-tests.sh --igfx-console-fault
#   ./run-tests.sh --igfx-firmware
#   ./run-tests.sh --igfx-zones-only
#

set -eu

REPO=$(cd "$(dirname "$0")" && pwd)
MACH=$(uname -p)
MACH64=$(isainfo -n)
ROOT="$REPO/proto/root_$MACH"
TESTDIR="$REPO/usr/src/test/os-tests/tests/gfx"
ENVFILE="$REPO/myenv.sh"
TMPENV=
SYSEVENTD_PID=
SYSEVENTD_PRIV=

IGFX_MODE=0
IGFX_HOTPLUG_WAIT=0
IGFX_HOTPLUG_TIMEOUT=120
IGFX_VISUAL=0
IGFX_CONSOLE_FAULT_ONLY=0
PERF_ONLY=0
IGFX_PERF_ONLY=0
IGFX_SUSPEND_ONLY=0
GFX_PERF_ITERS=${GFX_PERF_ITERS:-100}
export GFX_PERF_ITERS
IGFX_ZONE_ONLY=0
IGFX_FIRMWARE_ONLY=0
IGFX_FIRMWARE_INSTALLED=0
IGFX_BRINGUP_POWER=${IGFX_BRINGUP_POWER:-0}
IGFX_DEV_PATH=${IGFX_DEV_PATH:-/devices/pci@0,0/display@2}
IGFX_PCI_ALIAS=${IGFX_PCI_ALIAS:-pci8086,5912}
IGFX_RENDER_NODE=${IGFX_RENDER_NODE:-}
IGFX_DISPLAY_NODE=${IGFX_DISPLAY_NODE:-}
IGFX_SOAK_CYCLES=${IGFX_SOAK_CYCLES:-24}
CROSS_ZONE=0
ZONE_NAME=
ZONE_PATH=
ZONE_ROOTDIR=
ZONE_CMDFILE=
ZONE_PARENT=
ZONE_CREATED=0
IGFX_TMPDIR=
IGFX_CLEANUP_NEEDED=0
PRIV=
HAVE_PRIV=0

usage()
{
	print "Usage: $0 [--igfx] [--zones] [--help] [/dev/gfx/displayN /dev/gfx/renderN]"
	print "       $0 --igfx-hotplug-wait [seconds]"
	print "       $0 --igfx-visual"
	print "       $0 --igfx-console-fault"
	print "       $0 --igfx-firmware"
	print "       $0 --igfx-power"
	print "       $0 --igfx-suspend"
	print ""
	print "Without --igfx, build the tree, load synthetic modules and run the"
	print "synthetic conformance suite."
	print ""
	print "With --igfx, also build/load the updated synthetic modules, run the"
	print "full synthetic suite, temporarily bind igfx for the Gate F hardware"
	print "tests, and clean up the igfx host state on exit."
	print ""
	print "With --zones, create a temporary non-global zone, expose the gfx"
	print "device nodes to it, and run the cross-zone FD rejection test."
	print ""
	print "With --igfx-zones-only, attach igfx and run only the temporary"
	print "non-global-zone cross-zone test."
	print ""
	print "With --perf, run the synthetic performance measurement harness."
	print "With --igfx-perf, attach igfx and run the hardware performance harness."
	print "  GFX_PERF_ITERS    measurement iterations (default $GFX_PERF_ITERS)"
	print ""
	print "With --igfx-suspend, attach igfx (combined and display-only) and run"
	print "the dedicated independent role suspend/resume hardware test."
	print ""
	print "With --igfx-firmware, install the vendored firmware temporarily,"
	print "attach igfx with bringup_firmware=1 only, verify firmware load,"
	print "check negative-image attach failures, detach/re-attach twice,"
	print "and clean up."
	print ""
	print "With --igfx-power, run the full --igfx suite with bringup_power=1"
	print "(power probe, DMC/DC5/power wells, GT RC6, PM components)."
	print ""
	print "With --igfx-hotplug-wait, bind igfx display-only and run the"
	print "operator physical disconnect/reconnect hotplug test."
	print ""
	print "With --igfx-console-fault, bind igfx display-only with fault"
	print "injection and run the dedicated negative console-restore test."
	print "Requires explicit approval, recovery access and visual console"
	print "observation; it is not run by --igfx."
	print ""
	print "Environment overrides:"
	print "  IGFX_DEV_PATH     device path (default $IGFX_DEV_PATH)"
	print "  IGFX_PCI_ALIAS    PCI alias (default $IGFX_PCI_ALIAS)"
	print "  IGFX_RENDER_NODE  render node (default: detect newly attached node)"
	print "  IGFX_DISPLAY_NODE display node (default: detect newly attached node)"
	print "  IGFX_SOAK_CYCLES  accelerator soak cycles (default $IGFX_SOAK_CYCLES)"
	print "  IGFX_BRINGUP_FIRMWARE=1 enable firmware in full/display-only --igfx"
	print "  IGFX_BRINGUP_POWER=1 enable power management in --igfx cycles"
	print "  GFX_ZONE_TEMPLATE zonecfg template (default TRIBsparse)"
	print "  GFX_ZONE_PARENT   ZFS mountpoint parent for temporary zone root"
	print "  GFX_ZONE_STATE    zone state before test: running or ready (default running)"
}

igfx_cleanup()
{
	if [ "$IGFX_CLEANUP_NEEDED" -eq 0 ]; then
		return 0
	fi
	if [ -n "$IGFX_TMPDIR" ] && [ -x "$IGFX_TMPDIR/devctl" ]; then
		$PRIV "$IGFX_TMPDIR/devctl" offline "$IGFX_DEV_PATH" \
		    >/dev/null 2>&1 || true
	fi

	id=$(/usr/sbin/modinfo 2>/dev/null |
	    awk '$6 == "igfx" {print $1; exit}')
	if [ -n "$id" ]; then
		$PRIV /usr/sbin/modunload -i "$id" >/dev/null 2>&1 || true
	fi

	$PRIV /usr/sbin/update_drv -d -i "$IGFX_PCI_ALIAS" igfx \
	    >/dev/null 2>&1 || true
	$PRIV /usr/sbin/update_drv -d -i "pciex8086,5912" igfx \
	    >/dev/null 2>&1 || true
	if grep -q '^igfx[[:space:]]' /etc/name_to_major 2>/dev/null; then
		$PRIV /usr/sbin/rem_drv igfx >/dev/null 2>&1 || true
	fi
	$PRIV rm -f "/kernel/drv/$MACH64/igfx" /kernel/drv/igfx.conf \
	    >/dev/null 2>&1 || true
	if [ "$IGFX_FIRMWARE_INSTALLED" -eq 1 ]; then
		$PRIV rm -f /kernel/firmware/igfx/kbl_guc_70.1.1.bin \
		    /kernel/firmware/igfx/kbl_huc_4.0.0.bin \
		    /kernel/firmware/igfx/kbl_dmc_ver1_04.bin \
		    >/dev/null 2>&1 || true
		$PRIV rmdir /kernel/firmware/igfx >/dev/null 2>&1 || true
		IGFX_FIRMWARE_INSTALLED=0
	fi

	if [ -f /etc/path_to_inst ]; then
		$PRIV sh -c '
			f=/etc/path_to_inst
			tmp=$(mktemp /tmp/gfx-path.XXXXXX) || exit 0
			grep -F -v "\"$1\"" "$f" > "$tmp" 2>/dev/null ||
			    true
			grep -F -v "\"$2\"" "$tmp" > "$tmp.2" 2>/dev/null ||
			    true
			cat "$tmp.2" > "$f"
			rm -f "$tmp" "$tmp.2"
		' sh "$IGFX_DEV_PATH" "${IGFX_DEV_PATH#/devices}" \
		    >/dev/null 2>&1 || true
	fi

	if [ -n "$IGFX_TMPDIR" ] && [ -x "$IGFX_TMPDIR/devctl" ]; then
		$PRIV "$IGFX_TMPDIR/devctl" online "$IGFX_DEV_PATH" \
		    >/dev/null 2>&1 || true
	fi
	IGFX_CLEANUP_NEEDED=0
}

vgfx_cleanup()
{
	if [ "$HAVE_PRIV" -ne 1 ]; then
		return 0
	fi
	for m in vgfxa vgfxd vgfx; do
		id=$(/usr/sbin/modinfo 2>/dev/null |
		    awk -v n="$m" '$6 == n {print $1; exit}')
		if [ -n "$id" ]; then
			$PRIV /usr/sbin/modunload -i "$id" \
			    >/dev/null 2>&1 || true
		fi
	done
	for m in vgfxa vgfxd vgfx; do
		if grep -q "^${m}[[:space:]]" /etc/name_to_major \
		    2>/dev/null; then
			$PRIV /usr/sbin/rem_drv "$m" >/dev/null 2>&1 ||
			    true
		fi
		$PRIV rm -f "/kernel/drv/$MACH64/$m" \
		    "/kernel/drv/$m.conf" >/dev/null 2>&1 || true
	done
	for l in /dev/gfx/*; do
		if [ -L "$l" ] && [ ! -e "$l" ]; then
			$PRIV rm -f "$l" >/dev/null 2>&1 || true
		fi
	done
	$PRIV rmdir /dev/gfx >/dev/null 2>&1 || true
}

resume_syseventd()
{
	if [ -n "$SYSEVENTD_PID" ]; then
		$SYSEVENTD_PRIV /usr/bin/prun "$SYSEVENTD_PID" \
		    2>/dev/null || true
		SYSEVENTD_PID=
	fi
}

zone_cleanup()
{
	if [ -z "$ZONE_NAME" ] && [ "$ZONE_CREATED" -eq 0 ]; then
		return 0
	fi
	if [ -n "$ZONE_NAME" ]; then
		state=$(/usr/sbin/zoneadm -z "$ZONE_NAME" list -p \
		    2>/dev/null | awk -F: '{print $3}')
		if [ -n "$state" ]; then
			case "$state" in
			running|ready|shutting_down|down)
				$PRIV /usr/sbin/zoneadm -z "$ZONE_NAME" halt \
				    >/dev/null 2>&1 || true
				;;
			esac
			if [ "$state" != "configured" ]; then
				$PRIV /usr/sbin/zoneadm -z "$ZONE_NAME" \
				    uninstall -F >/dev/null 2>&1 || true
			fi
		fi
		$PRIV /usr/sbin/zonecfg -z "$ZONE_NAME" delete -F \
		    >/dev/null 2>&1 || true
	fi
	if [ -n "$ZONE_PATH" ]; then
		ds=$(/usr/sbin/zfs list -H -o name "$ZONE_PATH" \
		    2>/dev/null || true)
		if [ -n "$ds" ]; then
			$PRIV /usr/sbin/zfs destroy -r "$ds" \
			    >/dev/null 2>&1 || true
		fi
		$PRIV /usr/bin/rm -rf "$ZONE_PATH" >/dev/null 2>&1 || true
	fi
	if [ -n "$ZONE_CMDFILE" ]; then
		rm -f "$ZONE_CMDFILE"
	fi
	ZONE_NAME=
	ZONE_PATH=
	ZONE_ROOTDIR=
	ZONE_CMDFILE=
	ZONE_PARENT=
	ZONE_CREATED=0
}

cleanup()
{
	zone_cleanup || true
	igfx_cleanup || true
	vgfx_cleanup || true
	if [ "$IGFX_MODE" -eq 1 ]; then
		rm -f "$TESTDIR/gate_d_job_cancel" \
		    "$TESTDIR/gate_d_job_cancel.o" \
		    "$TESTDIR/gate_d_job_cancel.d" \
		    "$TESTDIR/gate_d_command" \
		    "$TESTDIR/gate_d_command.o" \
		    "$TESTDIR/gate_d_command.d" \
		    "$TESTDIR/gate_d_multi_engine" \
		    "$TESTDIR/gate_d_multi_engine.o" \
		    "$TESTDIR/gate_d_multi_engine.d" \
		    "$TESTDIR/gate_h_role_state" \
		    "$TESTDIR/gate_h_role_state.o" \
		    "$TESTDIR/gate_h_role_state.d" \
		    "$TESTDIR/gate_h_zone" \
		    "$TESTDIR/gate_h_zone.o" \
		    "$TESTDIR/gate_h_zone.d" \
		    "$TESTDIR/gate_h_console" \
		    "$TESTDIR/gate_h_console.o" \
		    "$TESTDIR/gate_h_console.d" \
		    "$TESTDIR/gate_h_console_fault" \
		    "$TESTDIR/gate_h_console_fault.o" \
		    "$TESTDIR/gate_h_console_fault.d" \
		    "$TESTDIR/gate_d_limits" \
		    "$TESTDIR/gate_d_limits.o" \
		    "$TESTDIR/gate_d_limits.d" \
		    "$TESTDIR/gate_d_lifecycle" \
		    "$TESTDIR/gate_d_lifecycle.o" \
		    "$TESTDIR/gate_d_lifecycle.d" \
		    "$TESTDIR/gate_d_hostile" \
		    "$TESTDIR/gate_d_hostile.o" \
		    "$TESTDIR/gate_d_hostile.d" \
		    "$TESTDIR/gate_d_soak" \
		    "$TESTDIR/gate_d_soak.o" \
		    "$TESTDIR/gate_d_soak.d" \
		    "$TESTDIR/gate_f_igfx_provider" \
		    "$TESTDIR/gate_f_igfx_provider.o" \
		    "$TESTDIR/gate_f_igfx_provider.d" \
		    "$TESTDIR/gate_f_igfx_job" \
		    "$TESTDIR/gate_f_igfx_job.o" \
		    "$TESTDIR/gate_f_igfx_job.d" \
		    "$TESTDIR/gate_f_igfx_isolation" \
		    "$TESTDIR/gate_f_igfx_isolation.o" \
		    "$TESTDIR/gate_f_igfx_isolation.d" \
		    "$TESTDIR/gate_f_igfx_cancel" \
		    "$TESTDIR/gate_f_igfx_cancel.o" \
		    "$TESTDIR/gate_f_igfx_cancel.d" \
		    "$TESTDIR/gate_f_igfx_gpuvm" \
		    "$TESTDIR/gate_f_igfx_gpuvm.o" \
		    "$TESTDIR/gate_f_igfx_gpuvm.d" \
		    "$TESTDIR/gate_f_igfx_gpuvm_matrix" \
		    "$TESTDIR/gate_f_igfx_gpuvm_matrix.o" \
		    "$TESTDIR/gate_f_igfx_gpuvm_matrix.d" \
		    "$TESTDIR/gate_f_igfx_fault_matrix" \
		    "$TESTDIR/gate_f_igfx_fault_matrix.o" \
		    "$TESTDIR/gate_f_igfx_fault_matrix.d" \
		    "$TESTDIR/gate_f_igfx_lifecycle" \
		    "$TESTDIR/gate_f_igfx_lifecycle.o" \
		    "$TESTDIR/gate_f_igfx_lifecycle.d" \
		    "$TESTDIR/gate_f_igfx_security" \
		    "$TESTDIR/gate_f_igfx_security.o" \
		    "$TESTDIR/gate_f_igfx_security.d" \
		    "$TESTDIR/gate_f_igfx_conformance" \
		    "$TESTDIR/gate_f_igfx_conformance.o" \
		    "$TESTDIR/gate_f_igfx_conformance.d" \
		    "$TESTDIR/gate_f_igfx_engines" \
		    "$TESTDIR/gate_f_igfx_engines.o" \
		    "$TESTDIR/gate_f_igfx_engines.d" \
		    "$TESTDIR/gate_f_igfx_concurrent" \
		    "$TESTDIR/gate_f_igfx_concurrent.o" \
		    "$TESTDIR/gate_f_igfx_concurrent.d" \
		    "$TESTDIR/gate_f_igfx_command" \
		    "$TESTDIR/gate_f_igfx_command.o" \
		    "$TESTDIR/gate_f_igfx_command.d" \
		    "$TESTDIR/gate_f_igfx_status" \
		    "$TESTDIR/gate_f_igfx_status.o" \
		    "$TESTDIR/gate_f_igfx_status.d" \
		    "$TESTDIR/gate_f_igfx_soak" \
		    "$TESTDIR/gate_f_igfx_soak.o" \
		    "$TESTDIR/gate_f_igfx_soak.d" \
		    "$TESTDIR/gate_f_igfx_fault_scanout" \
		    "$TESTDIR/gate_f_igfx_fault_scanout.o" \
		    "$TESTDIR/gate_f_igfx_fault_scanout.d" \
		    "$TESTDIR/gate_f_igfx_reset_stress" \
		    "$TESTDIR/gate_f_igfx_reset_stress.o" \
		    "$TESTDIR/gate_f_igfx_reset_stress.d" \
		    "$TESTDIR/gate_f_igfx_display" \
		    "$TESTDIR/gate_f_igfx_display.o" \
		    "$TESTDIR/gate_f_igfx_display.d" \
		    "$TESTDIR/gate_f_igfx_display_full" \
		    "$TESTDIR/gate_f_igfx_display_full.o" \
		    "$TESTDIR/gate_f_igfx_display_full.d" \
		    "$TESTDIR/gate_f_igfx_display_stress" \
		    "$TESTDIR/gate_f_igfx_display_stress.o" \
		    "$TESTDIR/gate_f_igfx_display_stress.d" \
		    "$TESTDIR/gate_f_igfx_display_features" \
		    "$TESTDIR/gate_f_igfx_display_features.o" \
		    "$TESTDIR/gate_f_igfx_display_features.d" \
		    "$TESTDIR/gate_f_igfx_scanout" \
		    "$TESTDIR/gate_f_igfx_scanout.o" \
		    "$TESTDIR/gate_f_igfx_scanout.d" \
		    "$TESTDIR/gate_f_igfx_recovery" \
		    "$TESTDIR/gate_f_igfx_recovery.o" \
		    "$TESTDIR/gate_f_igfx_recovery.d" \
		    "$TESTDIR/gate_f_igfx_modes" \
		    "$TESTDIR/gate_f_igfx_modes.o" \
		    "$TESTDIR/gate_f_igfx_modes.d" \
		    "$TESTDIR/gate_f_igfx_audio" \
		    "$TESTDIR/gate_f_igfx_audio.o" \
		    "$TESTDIR/gate_f_igfx_audio.d" \
		    "$TESTDIR/gate_f_igfx_modeset" \
		    "$TESTDIR/gate_f_igfx_modeset.o" \
		    "$TESTDIR/gate_f_igfx_modeset.d" \
		    "$TESTDIR/gate_f_igfx_hotplug" \
		    "$TESTDIR/gate_f_igfx_hotplug.o" \
		    "$TESTDIR/gate_f_igfx_hotplug.d" \
		    "$TESTDIR/gate_f_igfx_combined" \
		    "$TESTDIR/gate_f_igfx_combined.o" \
		    "$TESTDIR/gate_f_igfx_combined.d" \
		    "$TESTDIR/gate_f_igfx_visual" \
		    "$TESTDIR/gate_f_igfx_visual.o" \
		    "$TESTDIR/gate_f_igfx_visual.d" \
		    "$TESTDIR/gate_f_igfx_firmware" \
		    "$TESTDIR/gate_f_igfx_firmware.o" \
		    "$TESTDIR/gate_f_igfx_firmware.d" \
		    "$TESTDIR/igfx_firmware_test.o" \
		    "$TESTDIR/igfx_firmware_test.d"
	fi
	if [ -n "$IGFX_TMPDIR" ]; then
		rm -rf "$IGFX_TMPDIR"
		IGFX_TMPDIR=
	fi
	if [ "$CROSS_ZONE" -eq 1 ]; then
		rm -f "$TESTDIR/gate_e_zone" \
		    "$TESTDIR/gate_e_zone.o" \
		    "$TESTDIR/gate_e_zone.d"
	fi
	rm -f "$TESTDIR/gate_h_perf" \
	    "$TESTDIR/gate_h_perf.o" \
	    "$TESTDIR/gate_h_perf.d" \
	    "$TESTDIR/gate_h_suspend" \
	    "$TESTDIR/gate_h_suspend.o" \
	    "$TESTDIR/gate_h_suspend.d"
	if [ -n "$TMPENV" ]; then
		rm -f "$TMPENV"
	fi
	resume_syseventd
}
trap cleanup EXIT INT TERM

detect_priv()
{
	if [ "$HAVE_PRIV" -eq 1 ]; then
		return 0
	fi
	if [ "$(id -u)" -eq 0 ]; then
		PRIV=
		HAVE_PRIV=1
	elif [ -x /usr/bin/pfexec ] &&
	    /usr/bin/pfexec true >/dev/null 2>&1; then
		PRIV=/usr/bin/pfexec
		HAVE_PRIV=1
	else
		return 1
	fi
	return 0
}

#
# syseventd spawns devfsadm on driver-unload events, which auto-loads the
# driver back for the existing devinfo nodes and races module swapping and
# provider-withdrawal tests.  Pause it for the duration of the run.
#
pause_syseventd()
{
	if [ -n "$SYSEVENTD_PID" ]; then
		return 0
	fi
	SYSEVENTD_PID=$(ps -eo pid,comm | awk '$2 == "syseventd" {print $1; exit}')
	if [ -z "$SYSEVENTD_PID" ]; then
		return 0
	fi
	if $SYSEVENTD_PRIV /usr/bin/pstop "$SYSEVENTD_PID" 2>/dev/null; then
		return 0
	fi
	SYSEVENTD_PID=
	return 0
}

load_modules()
{
	if ! detect_priv; then
		if [ -e /dev/gfx/display0 ] || [ -e /dev/gfx/render0 ]; then
			#
			# Without privilege we cannot reload the modules. If
			# nodes already exist, assume the caller loaded a
			# matching module build.
			#
			return 0
		fi
		print -u2 "Root or pfexec authority is required to load the gfx modules."
		return 1
	fi

	MODDIR="$ROOT/kernel/drv/$MACH64"
	MISCDIR="$ROOT/kernel/misc/$MACH64"
	CONFDIR="$ROOT/kernel/drv"
	TESTMODBASE="$REPO/usr/src/uts/intel"
	TESTCONFBASE="$REPO/usr/src/uts/common/io"

	test_module_binary()
	{
		m=$1
		for d in debug64 obj64 debug32 obj32; do
			if [ -f "$TESTMODBASE/$m/$d/$m" ]; then
				print -r -- "$TESTMODBASE/$m/$d/$m"
				return 0
			fi
		done
		print -u2 "Missing test-only $m module build."
		return 1
	}

	SYSEVENTD_PRIV="$PRIV"
	pause_syseventd

	unload_module()
	{
		id=$(modinfo | awk -v n="$1" '$6 == n {print $1; exit}')
		if [ -n "$id" ]; then
			$PRIV /usr/sbin/modunload -i "$id" || {
				print -u2 "Could not unload old $1 module."
				return 1
			}
		fi
		return 0
	}

	unload_module vgfx || return 1
	unload_module vgfxd || return 1
	unload_module vgfxa || return 1
	unload_module gfx || return 1
	unload_module gdi || return 1

	$PRIV cp -f "$MODDIR/gfx" "/kernel/drv/$MACH64/gfx"
	$PRIV cp -f "$MISCDIR/gdi" "/kernel/misc/$MACH64/gdi"
	$PRIV cp -f "$CONFDIR/gfx.conf" /kernel/drv/gfx.conf
	for m in vgfx vgfxd vgfxa; do
		modbin=$(test_module_binary "$m") || return 1
		$PRIV cp -f "$modbin" "/kernel/drv/$MACH64/$m"
		$PRIV cp -f "$TESTCONFBASE/$m/$m.conf" \
		    "/kernel/drv/$m.conf"
	done

	$PRIV /usr/sbin/modload "/kernel/misc/$MACH64/gdi"

	if grep -q '^gfx[[:space:]]' /etc/name_to_major; then
		$PRIV /usr/sbin/modload "/kernel/drv/$MACH64/gfx"
	else
		$PRIV /usr/sbin/add_drv gfx
	fi

	#
	# Ensure the gfx shim is attached before providers register minor
	# nodes. modload alone does not attach an existing pseudo node.
	#
	$PRIV /usr/sbin/devfsadm -i gfx

	if grep -q '^vgfx[[:space:]]' /etc/name_to_major; then
		$PRIV /usr/sbin/modload "/kernel/drv/$MACH64/vgfx"
	else
		$PRIV /usr/sbin/add_drv vgfx
	fi

	if grep -q '^vgfxd[[:space:]]' /etc/name_to_major; then
		$PRIV /usr/sbin/modload "/kernel/drv/$MACH64/vgfxd"
	else
		$PRIV /usr/sbin/add_drv vgfxd
	fi

	if grep -q '^vgfxa[[:space:]]' /etc/name_to_major; then
		$PRIV /usr/sbin/modload "/kernel/drv/$MACH64/vgfxa"
	else
		$PRIV /usr/sbin/add_drv vgfxa
	fi

	#
	# devfsadm does not yet have a link rule for the experimental gfx
	# minor nodes. Create the links and make the prototype nodes
	# accessible to the invoking user.
	#
	if [ -e /devices/pseudo/gfx@0:display0 ] &&
	    [ ! -e /dev/gfx/display0 ]; then
		$PRIV mkdir -p /dev/gfx
		$PRIV ln -sf ../../devices/pseudo/gfx@0:display0 \
		    /dev/gfx/display0
	fi
	if [ -e /devices/pseudo/gfx@0:render0 ] &&
	    [ ! -e /dev/gfx/render0 ]; then
		$PRIV mkdir -p /dev/gfx
		$PRIV ln -sf ../../devices/pseudo/gfx@0:render0 \
		    /dev/gfx/render0
	fi
	if [ -e /devices/pseudo/gfx@0:display0 ]; then
		$PRIV chmod 0666 /devices/pseudo/gfx@0:display0
	fi
	if [ -e /devices/pseudo/gfx@0:render0 ]; then
		$PRIV chmod 0666 /devices/pseudo/gfx@0:render0
	fi
	if [ -e /devices/pseudo/gfx@0:display1 ] &&
	    [ ! -e /dev/gfx/display1 ]; then
		$PRIV mkdir -p /dev/gfx
		$PRIV ln -sf ../../devices/pseudo/gfx@0:display1 \
		    /dev/gfx/display1
	fi
	if [ -e /devices/pseudo/gfx@0:render1 ] &&
	    [ ! -e /dev/gfx/render1 ]; then
		$PRIV mkdir -p /dev/gfx
		$PRIV ln -sf ../../devices/pseudo/gfx@0:render1 \
		    /dev/gfx/render1
	fi
	if [ -e /devices/pseudo/gfx@0:display1 ]; then
		$PRIV chmod 0666 /devices/pseudo/gfx@0:display1
	fi
	if [ -e /devices/pseudo/gfx@0:render1 ]; then
		$PRIV chmod 0666 /devices/pseudo/gfx@0:render1
	fi
}

zone_setup()
{
	if [ "$HAVE_PRIV" -ne 1 ]; then
		print -u2 "Root or pfexec authority is required for --zones."
		return 1
	fi
	if [ ! -x /usr/sbin/zonecfg ] || [ ! -x /usr/sbin/zoneadm ]; then
		print -u2 "zonecfg/zoneadm are required for --zones."
		return 1
	fi
	template=${GFX_ZONE_TEMPLATE:-TRIBsparse}
	if [ ! -f "/etc/zones/$template.xml" ]; then
		print -u2 "Zone template /etc/zones/$template.xml not found; " \
		    "set GFX_ZONE_TEMPLATE."
		return 1
	fi
	parent=${GFX_ZONE_PARENT:-}
	if [ -z "$parent" ]; then
		if /usr/sbin/zfs list -H -t filesystem -o mountpoint \
		    2>/dev/null | grep -Fxq "/export"; then
			parent=/export
		else
			parent=$(/usr/sbin/zfs list -H -t filesystem \
			    -o mountpoint 2>/dev/null |
			    awk '$1 != "/" && $1 != "legacy" &&
			    $1 != "-" && $1 != "none" {print $1; exit}')
		fi
	fi
	if [ -z "$parent" ] || [ ! -d "$parent" ] ||
	    ! /usr/sbin/zfs list -H -t filesystem -o mountpoint \
	    2>/dev/null | grep -Fxq "$parent"; then
		print -u2 "GFX_ZONE_PARENT must be an existing ZFS " \
		    "filesystem mountpoint (default /export)."
		return 1
	fi
	ZONE_PARENT="$parent"
	name=${GFX_ZONE_NAME:-gfx-xzone-$$}
	if /usr/sbin/zoneadm -z "$name" list -p >/dev/null 2>&1; then
		print -u2 "Zone $name already exists; refusing to reuse it."
		return 1
	fi
	ZONE_NAME="$name"
	ZONE_PATH="$parent/$name"
	ZONE_ROOTDIR="$ZONE_PATH/root"
	ZONE_CMDFILE=$(mktemp /tmp/gfx-zonecfg.XXXXXX) || return 1
	cat > "$ZONE_CMDFILE" <<EOF
create -t $template
set zonepath=$ZONE_PATH
set autoboot=false
add device
set match="/dev/gfx/*"
end
add device
set match="/devices/pseudo/gfx@0:*"
end
commit
exit
EOF
	ZONE_CREATED=1
	if ! $PRIV /usr/sbin/zonecfg -z "$ZONE_NAME" -f "$ZONE_CMDFILE"; then
		print -u2 "Could not configure temporary zone $ZONE_NAME."
		zone_cleanup
		return 1
	fi
	if ! $PRIV /usr/sbin/zoneadm -z "$ZONE_NAME" verify; then
		print -u2 "Temporary zone $ZONE_NAME failed verification."
		zone_cleanup
		return 1
	fi
	if ! $PRIV /usr/sbin/zoneadm -z "$ZONE_NAME" install; then
		print -u2 "Could not install temporary zone $ZONE_NAME."
		zone_cleanup
		return 1
	fi
	if [ "${GFX_ZONE_STATE:-running}" = "ready" ]; then
		if ! $PRIV /usr/sbin/zoneadm -z "$ZONE_NAME" ready; then
			print -u2 "Could not ready temporary zone $ZONE_NAME."
			zone_cleanup
			return 1
		fi
	else
		if ! $PRIV /usr/sbin/zoneadm -z "$ZONE_NAME" boot; then
			print -u2 "Could not boot temporary zone $ZONE_NAME."
			zone_cleanup
			return 1
		fi
		i=0
		state=
		while [ "$i" -lt 30 ]; do
			state=$(/usr/sbin/zoneadm -z "$ZONE_NAME" list -p \
			    2>/dev/null | awk -F: '{print $3}')
			if [ "$state" = "running" ]; then
				break
			fi
			sleep 1
			i=$((i + 1))
		done
		if [ "$state" != "running" ]; then
			print -u2 "Temporary zone $ZONE_NAME did not reach " \
			    "running state (state=${state:-unknown})."
			zone_cleanup
			return 1
		fi
	fi
	return 0
}

zone_node_name()
{
	case "$1" in
	*:*)
		print -r -- "${1##*:}"
		;;
	*)
		print -r -- "${1##*/}"
		;;
	esac
}

zone_resolve_node()
{
	name=$1
	for path in "/dev/gfx/$name" "/dev/$name" \
	    "/devices/pseudo/gfx@0:$name"; do
		if $PRIV /usr/sbin/zlogin -S "$ZONE_NAME" \
		    /usr/bin/test -e "$path" >/dev/null 2>&1; then
			$PRIV /usr/sbin/zlogin -S "$ZONE_NAME" \
			    /usr/bin/chmod 0666 "$path" >/dev/null 2>&1 || true
			ZONE_RESOLVED_PATH="$path"
			return 0
		fi
	done
	return 1
}

run_zone_case()
{
	label=$1
	gdisp=$2
	grender=$3
	dname=$(zone_node_name "$gdisp")
	rname=$(zone_node_name "$grender")

	if ! zone_resolve_node "$dname"; then
		print -u2 "Zone $ZONE_NAME has no device node for $dname."
		return 1
	fi
	zdisp=$ZONE_RESOLVED_PATH
	if ! zone_resolve_node "$rname"; then
		print -u2 "Zone $ZONE_NAME has no device node for $rname."
		return 1
	fi
	zrender=$ZONE_RESOLVED_PATH
	run_test "$TESTDIR/gate_e_zone" "$ZONE_NAME" "$gdisp" "$grender" \
	    "$zdisp" "$zrender" "$label"
	run_test "$TESTDIR/gate_h_zone" "$ZONE_NAME" "$gdisp" "$grender" \
	    "$zdisp" "$zrender" "$label"
}

zone_link_igfx_nodes()
{
	for path in "$IGFX_DISPLAY_NODE" "$IGFX_RENDER_NODE"; do
		[ -n "$path" ] || continue
		name=$(zone_node_name "$path")
		$PRIV /usr/bin/mkdir -p /dev/gfx
		$PRIV /usr/bin/ln -sf \
		    "../../devices/pseudo/gfx@0:$name" "/dev/gfx/$name"
	done
}

zone_unlink_igfx_nodes()
{
	for path in "$IGFX_DISPLAY_NODE" "$IGFX_RENDER_NODE"; do
		[ -n "$path" ] || continue
		name=$(zone_node_name "$path")
		$PRIV /usr/bin/rm -f "/dev/gfx/$name" >/dev/null 2>&1 || true
	done
}

run_cross_zone_tests()
{
	mode=${1:-synthetic}

	if [ "$CROSS_ZONE" -ne 1 ]; then
		return 0
	fi
	if [ "$HAVE_PRIV" -ne 1 ]; then
		print -u2 "Root or pfexec authority is required for --zones."
		return 1
	fi
	resume_syseventd
	if [ "$mode" = "full" ]; then
		zone_link_igfx_nodes
	fi
	if ! zone_setup; then
		zone_cleanup
		if [ "$mode" = "full" ]; then
			zone_unlink_igfx_nodes
		fi
		if [ "$IGFX_MODE" -eq 1 ]; then
			pause_syseventd
		fi
		return 1
	fi
	rc=0
	if ! run_zone_case vgfx /dev/gfx/display0 /dev/gfx/render0; then
		rc=1
	fi
	if [ "$mode" = "full" ] && [ "$rc" -eq 0 ]; then
		if ! run_zone_case igfx "$IGFX_DISPLAY_NODE" \
		    "$IGFX_RENDER_NODE"; then
			rc=1
		fi
	fi
	zone_cleanup
	if [ "$mode" = "full" ]; then
		zone_unlink_igfx_nodes
	fi
	if [ "$IGFX_MODE" -eq 1 ]; then
		pause_syseventd
	fi
	return "$rc"
}

build_tree()
{
	if [ ! -x /usr/gcc/7/bin/gcc ]; then
		TMPENV=$(mktemp /tmp/gfx-env.XXXXXX)
		sed \
		    -e 's#^export GNUC_ROOT=.*#export GNUC_ROOT=/usr#' \
		    -e 's#^export PRIMARY_CC=.*#export PRIMARY_CC=gcc,/usr/bin/gcc,gnu#' \
		    -e 's#^export PRIMARY_CCC=.*#export PRIMARY_CCC=gcc,/usr/bin/g++,gnu#' \
		    -e 's#^export SHADOW_CCS=.*#export SHADOW_CCS=#' \
		    -e 's#^export SHADOW_CCCS=.*#export SHADOW_CCCS=#' \
		    "$REPO/myenv.sh" > "$TMPENV"
		ENVFILE="$TMPENV"
	fi

	cd "$REPO"

	#
	# Build the core, providers, libgfx, gfxinfo, headers and package
	# staging.
	#
	/usr/bin/ksh93 "$REPO/tools/bldenv" "$ENVFILE" \
	    "cd usr/src ; make setup"
	/usr/bin/ksh93 "$REPO/tools/bldenv" -d "$ENVFILE" \
	    "cd usr/src/uts ; make install"
	#
	# The synthetic vgfx/vgfxd/vgfxa providers are test-only and are not
	# installed into the proto area. Build them explicitly in the build
	# tree for the test harness.
	#
	for m in vgfx vgfxd vgfxa; do
		/usr/bin/ksh93 "$REPO/tools/bldenv" "$ENVFILE" \
		    "cd usr/src/uts/intel/$m ; make all" || return 1
	done
	/usr/bin/ksh93 "$REPO/tools/bldenv" "$ENVFILE" \
	    "cd usr/src ; make install"

	#
	# Build the Gate A, Gate C, Gate D, Gate E and Gate F tests against the
	# proto headers and libgfx.
	#
	/usr/bin/ksh93 "$REPO/tools/bldenv" "$ENVFILE" \
	    "cd usr/src/test/os-tests/tests/gfx ; make"
}

setup_runtime_env()
{
	#
	# Make the runtime linker find the in-tree libgfx before host libraries.
	#
	LIB32="$ROOT/usr/lib:$ROOT/lib"
	LIB64="$ROOT/usr/lib/$MACH64:$ROOT/lib/$MACH64"

	export LD_LIBRARY_PATH="$LIB32:$LIB64${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
	export LD_LIBRARY_PATH_32="$LIB32${LD_LIBRARY_PATH_32:+:$LD_LIBRARY_PATH_32}"
	export LD_LIBRARY_PATH_64="$LIB64${LD_LIBRARY_PATH_64:+:$LD_LIBRARY_PATH_64}"
}

run_test()
{
	if [ -n "$PRIV" ]; then
		$PRIV /usr/bin/env \
		    LD_LIBRARY_PATH="${LD_LIBRARY_PATH:-}" \
		    LD_LIBRARY_PATH_32="${LD_LIBRARY_PATH_32:-}" \
		    LD_LIBRARY_PATH_64="${LD_LIBRARY_PATH_64:-}" "$@"
	else
		"$@"
	fi
}

run_synthetic_tests()
{
	if [ "$#" -eq 0 ]; then
		if [ ! -e /dev/gfx/display0 ] &&
		    [ ! -e /dev/gfx/render0 ]; then
			print -u2 "gfx device nodes are not present after module load."
			print -u2 "Load gfx and vgfx before running this script."
			exit 1
		fi
	fi

	run_test "$TESTDIR/gate_h_dtrace.sh" check gdi
	run_test "$TESTDIR/gate_h_dtrace.sh" trace gdi \
	    "$TESTDIR/gate_a_fd" "$@"
	run_test "$TESTDIR/gate_a_fd" "$@"
	run_test "$TESTDIR/gate_c_bo" "$@"
	run_test "$TESTDIR/gate_c_withdraw" "$@"
	run_test "$TESTDIR/gate_c_fault" "$@"
	run_test "$TESTDIR/gate_c_baseline" "$@"
	run_test "$TESTDIR/gate_d_sync" "$@"
	run_test "$TESTDIR/gate_d_withdraw" "$@"
	run_test "$TESTDIR/gate_d_vm" "$@"
	run_test "$TESTDIR/gate_d_job" "$@"
	run_test "$TESTDIR/gate_d_job_cancel" "$@"
	run_test "$TESTDIR/gate_d_command" "$@"
	run_test "$TESTDIR/gate_d_multi_engine" "$@"
	run_test "$TESTDIR/gate_d_limits" "$@"
	run_test "$TESTDIR/gate_d_lifecycle" "$@"
	run_test "$TESTDIR/gate_d_hostile" "$@"
	run_test "$TESTDIR/gate_d_soak" "$@"
	run_test "$TESTDIR/gate_d_sched" "$@"
	run_test "$TESTDIR/gate_d_race" "$@"
	run_test "$TESTDIR/gate_e_display" "$@"
	run_test "$TESTDIR/gate_e_display_full" "$@"
	run_test "$TESTDIR/gate_e_split" "$@"
	run_test "$TESTDIR/gate_e_leases" "$@"
	run_test "$TESTDIR/gate_e_authority" "$@"
	run_test "$TESTDIR/gate_h_role_state" "$@"
	run_test "$TESTDIR/gate_h_suspend" vgfx \
	    "${1:-/dev/gfx/display0}" "${2:-/dev/gfx/render0}" \
	    "${3:-/dev/gfx/display1}" "${4:-/dev/gfx/render1}"
	run_test "$TESTDIR/gate_h_mdb.sh" check gdi
	run_test "$TESTDIR/gate_f_igfx_edid"
	run_test "$TESTDIR/gate_f_igfx_firmware"
}

build_devctl_helper()
{
	IGFX_TMPDIR=$(mktemp -d /tmp/gfx-igfx.XXXXXX) || return 1
	cat > "$IGFX_TMPDIR/devctl.c" << 'EOF'
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <libdevice.h>
#include <libdevinfo.h>

int
main(int argc, char **argv)
{
	devctl_hdl_t h;
	di_node_t node;
	const char *drv;
	int rc;

	if (argc != 3)
		return (2);
	if (strcmp(argv[1], "attached") == 0) {
		node = di_init(argv[2], DINFOCPYALL);
		if (node == DI_NODE_NIL)
			return (1);
		drv = di_driver_name(node);
		if (drv != NULL)
			(void) printf("%s\n", drv);
		di_fini(node);
		return (drv != NULL ? 0 : 1);
	}
	h = devctl_device_acquire(argv[2], 0);
	if (h == NULL) {
		(void) fprintf(stderr, "acquire %s: %s\n", argv[2],
		    strerror(errno));
		return (1);
	}
	if (strcmp(argv[1], "offline") == 0)
		rc = devctl_device_offline(h);
	else if (strcmp(argv[1], "online") == 0)
		rc = devctl_device_online(h);
	else
		rc = -1;
	if (rc != 0) {
		(void) fprintf(stderr, "devctl %s %s: %s\n", argv[1],
		    argv[2], strerror(errno));
	}
	devctl_release(h);
	return (rc == 0 ? 0 : 1);
}
EOF
	/usr/bin/gcc -m64 -o "$IGFX_TMPDIR/devctl" \
	    "$IGFX_TMPDIR/devctl.c" -ldevice -ldevinfo || return 1
	chmod 0755 "$IGFX_TMPDIR/devctl"
}

igfx_dev_attached()
{
	if [ -z "$IGFX_TMPDIR" ] ||
	    [ ! -x "$IGFX_TMPDIR/devctl" ]; then
		return 1
	fi
	"$IGFX_TMPDIR/devctl" attached "${IGFX_DEV_PATH#/devices}" \
	    >/dev/null 2>&1
}

wait_for_igfx_render()
{
	i=1
	candidate=

	while [ "$i" -le 5 ]; do
		if [ -n "$IGFX_RENDER_NODE" ]; then
			if [ -e "$IGFX_RENDER_NODE" ]; then
				return 0
			fi
		else
			for candidate in /devices/pseudo/gfx@0:render*; do
				[ -e "$candidate" ] || continue
				if printf '%s\n' "$before_render" |
				    grep -Fxq "$candidate"; then
					continue
				fi
				IGFX_RENDER_NODE="$candidate"
				return 0
			done
		fi
		sleep 1
		i=$((i + 1))
	done
	return 1
}

wait_for_igfx_display()
{
	i=1
	candidate=

	while [ "$i" -le 5 ]; do
		if [ -n "$IGFX_DISPLAY_NODE" ]; then
			if [ -e "$IGFX_DISPLAY_NODE" ]; then
				return 0
			fi
		else
			for candidate in /devices/pseudo/gfx@0:display*; do
				[ -e "$candidate" ] || continue
				if printf '%s\n' "$before_display" |
				    grep -Fxq "$candidate"; then
					continue
				fi
				IGFX_DISPLAY_NODE="$candidate"
				return 0
			done
		fi
		sleep 1
		i=$((i + 1))
	done
	return 1
}

igfx_setup()
{
	setup_mode=${1:-full}
	before_render=
	before_display=

	if [ "$HAVE_PRIV" -ne 1 ]; then
		print -u2 "Root or pfexec authority is required for --igfx."
		return 1
	fi

	IGFX_CLEANUP_NEEDED=1
	if [ -z "$IGFX_TMPDIR" ] || [ ! -x "$IGFX_TMPDIR/devctl" ]; then
		build_devctl_helper || return 1
	fi

	#
	# Remove stale igfx host state before installing the new module.
	#
	igfx_cleanup
	IGFX_CLEANUP_NEEDED=1

	before_render=$(ls /devices/pseudo/gfx@0:render* 2>/dev/null || true)
	before_display=$(ls /devices/pseudo/gfx@0:display* 2>/dev/null || true)

	$PRIV cp -f "$ROOT/kernel/drv/$MACH64/igfx" \
	    "/kernel/drv/$MACH64/igfx"
	if [ "$setup_mode" = firmware-only ]; then
		igfx_install_firmware || return 1
		$PRIV sh -c 'printf "bringup_firmware=1;\n" \
		    > /kernel/drv/igfx.conf'
	elif [ "$setup_mode" = display-only ]; then
		if [ "${IGFX_BRINGUP_FIRMWARE:-0}" -eq 1 ] ||
		    [ "$IGFX_BRINGUP_POWER" -eq 1 ]; then
			igfx_install_firmware || return 1
		fi
		if [ "$IGFX_CONSOLE_FAULT_ONLY" -eq 1 ]; then
			$PRIV sh -c 'printf "bringup_display=1;\nbringup_hotplug=1;\nbringup_audio=1;\nbringup_audio_selftest=1;\nbringup_fault_inject=1;\n" > /kernel/drv/igfx.conf'
		elif [ "${IGFX_BRINGUP_FIRMWARE:-0}" -eq 1 ]; then
			if [ "$IGFX_BRINGUP_POWER" -eq 1 ]; then
				$PRIV sh -c 'printf "bringup_display=1;\nbringup_hotplug=1;\nbringup_audio=1;\nbringup_audio_selftest=1;\nbringup_firmware=1;\nbringup_power=1;\n" > /kernel/drv/igfx.conf'
			else
				$PRIV sh -c 'printf "bringup_display=1;\nbringup_hotplug=1;\nbringup_audio=1;\nbringup_audio_selftest=1;\nbringup_firmware=1;\n" > /kernel/drv/igfx.conf'
			fi
		elif [ "$IGFX_BRINGUP_POWER" -eq 1 ]; then
			$PRIV sh -c 'printf "bringup_display=1;\nbringup_hotplug=1;\nbringup_audio=1;\nbringup_audio_selftest=1;\nbringup_power=1;\n" > /kernel/drv/igfx.conf'
		else
			$PRIV sh -c 'printf "bringup_display=1;\nbringup_hotplug=1;\nbringup_audio=1;\nbringup_audio_selftest=1;\n" > /kernel/drv/igfx.conf'
		fi
	else
		if [ "${IGFX_BRINGUP_FIRMWARE:-0}" -eq 1 ] ||
		    [ "$IGFX_BRINGUP_POWER" -eq 1 ]; then
			igfx_install_firmware || return 1
		fi
		if [ "${IGFX_BRINGUP_FIRMWARE:-0}" -eq 1 ]; then
			if [ "$IGFX_BRINGUP_POWER" -eq 1 ]; then
				$PRIV sh -c 'printf "bringup_selftest=1;\nbringup_provider=1;\nbringup_display=1;\nbringup_hotplug=1;\nbringup_audio=1;\nbringup_audio_selftest=1;\nbringup_fault_inject=1;\nbringup_firmware=1;\nbringup_power=1;\n" > /kernel/drv/igfx.conf'
			else
				$PRIV sh -c 'printf "bringup_selftest=1;\nbringup_provider=1;\nbringup_display=1;\nbringup_hotplug=1;\nbringup_audio=1;\nbringup_audio_selftest=1;\nbringup_fault_inject=1;\nbringup_firmware=1;\n" > /kernel/drv/igfx.conf'
			fi
		elif [ "$IGFX_BRINGUP_POWER" -eq 1 ]; then
			$PRIV sh -c 'printf "bringup_selftest=1;\nbringup_provider=1;\nbringup_display=1;\nbringup_hotplug=1;\nbringup_audio=1;\nbringup_audio_selftest=1;\nbringup_fault_inject=1;\nbringup_power=1;\n" > /kernel/drv/igfx.conf'
		else
			$PRIV sh -c 'printf "bringup_selftest=1;\nbringup_provider=1;\nbringup_display=1;\nbringup_hotplug=1;\nbringup_audio=1;\nbringup_audio_selftest=1;\nbringup_fault_inject=1;\n" > /kernel/drv/igfx.conf'
		fi
	fi
	if [ "$setup_mode" = firmware-only ] ||
	    [ "${IGFX_BRINGUP_FIRMWARE:-0}" -eq 1 ]; then
		setup_fw_ok_before=$(igfx_firmware_ok_count)
		setup_fw_fail_before=$(igfx_firmware_fail_count)
	fi
	if [ "$IGFX_BRINGUP_POWER" -eq 1 ] &&
	    [ "$setup_mode" != firmware-only ]; then
		setup_pw_probe_before=$(igfx_power_probe_count)
		setup_pw_dmc_before=$(igfx_dmc_ok_count)
		setup_pw_rc6_before=$(igfx_rc6_enabled_count)
		setup_pw_fail_before=$(igfx_power_fail_log_count)
	fi
	$PRIV /usr/sbin/add_drv -i "$IGFX_PCI_ALIAS" \
	    -m '* 0666 root sys' igfx
	$PRIV "$IGFX_TMPDIR/devctl" online "$IGFX_DEV_PATH" \
	    >/dev/null 2>&1 || true

	if [ "$setup_mode" = firmware-only ]; then
		if ! igfx_firmware_wait "$setup_fw_ok_before" \
		    "$setup_fw_fail_before"; then
			return 1
		fi
		if ! igfx_dev_attached; then
			print -u2 "igfx firmware attach did not bind device."
			return 1
		fi
	else
		if [ "$setup_mode" != display-only ]; then
			if ! wait_for_igfx_render; then
				$PRIV /usr/sbin/devfsadm -i igfx >/dev/null 2>&1 || true
				$PRIV "$IGFX_TMPDIR/devctl" online "$IGFX_DEV_PATH" \
				    >/dev/null 2>&1 || true
				wait_for_igfx_render || {
					print -u2 "igfx render node did not appear after attach."
					return 1
				}
			fi
		fi
		if ! wait_for_igfx_display; then
			print -u2 "igfx display node did not appear after attach."
			return 1
		fi
		if [ "$setup_mode" = display-only ]; then
			$PRIV chmod 0666 "$IGFX_DISPLAY_NODE"
			for candidate in /devices/pseudo/gfx@0:render*; do
				[ -e "$candidate" ] || continue
				if printf '%s\n' "$before_render" |
				    grep -Fxq "$candidate"; then
					continue
				fi
				print -u2 "display-only igfx attach published unexpected render node $candidate"
				return 1
			done
		else
			$PRIV chmod 0666 "$IGFX_RENDER_NODE" "$IGFX_DISPLAY_NODE"
		fi
		if [ "${IGFX_BRINGUP_FIRMWARE:-0}" -eq 1 ]; then
			if ! igfx_firmware_wait "$setup_fw_ok_before" \
			    "$setup_fw_fail_before"; then
				return 1
			fi
			if ! igfx_dev_attached; then
				print -u2 "igfx attach did not bind device."
				return 1
			fi
		fi
		if [ "$IGFX_BRINGUP_POWER" -eq 1 ]; then
			if ! igfx_power_attach_check "$setup_pw_probe_before" \
			    "$setup_pw_dmc_before" "$setup_pw_rc6_before" \
			    "$setup_pw_fail_before"; then
				return 1
			fi
		fi
	fi

	#
	# Remove the temporary PCI alias as soon as the device is attached.
	# The device stays attached, but a later panic during the test run will
	# not leave an auto-binding alias behind for the next boot.
	#
	$PRIV sh -c '
		f=/etc/driver_aliases
		tmp=$(mktemp /tmp/gfx-alias.XXXXXX) || exit 0
		grep -F -v "igfx \"$1\"" "$f" > "$tmp" 2>/dev/null || true
		grep -F -v "igfx \"$2\"" "$tmp" > "$tmp.2" 2>/dev/null ||
		    true
		cat "$tmp.2" > "$f"
		rm -f "$tmp" "$tmp.2"
	' sh "$IGFX_PCI_ALIAS" "pciex8086,5912" >/dev/null 2>&1 || true
	if [ "$setup_mode" = firmware-only ]; then
		print "igfx firmware attach ok"
		return 0
	fi
	if [ -n "$IGFX_RENDER_NODE" ]; then
		print "igfx render node: $IGFX_RENDER_NODE"
	fi
	print "igfx display node: $IGFX_DISPLAY_NODE"
}

igfx_recovery_withdrawal()
{
	ready="$IGFX_TMPDIR/recovery.ready"
	pid=
	ok_before=0
	ok_after=0
	fail_before=0
	fail_after=0
	i=0

	rm -f "$ready"
	ok_before=$(dmesg 2>/dev/null | awk '
	    /igfx: display restore ok/ {
	        c = $0
	        sub(/.*display restore ok count=/, "", c)
	        split(c, a, " ")
	        last = a[1]
	    }
	    END { print last + 0 }')
	fail_before=$(dmesg 2>/dev/null | awk '
	    /igfx: display restore failed/ ||
	    /igfx: display restore mismatch/ { n++ }
	    END { print n + 0 }')
	run_test "$TESTDIR/gate_f_igfx_recovery" "$IGFX_DISPLAY_NODE" "$ready" &
	pid=$!
	i=1
	while [ ! -e "$ready" ] && [ "$i" -le 10 ]; do
		sleep 1
		i=$((i + 1))
	done
	if [ ! -e "$ready" ]; then
		print -u2 "igfx recovery withdrawal did not become ready."
		kill "$pid" 2>/dev/null || true
		wait "$pid" 2>/dev/null || true
		return 1
	fi
	$PRIV "$IGFX_TMPDIR/devctl" offline "$IGFX_DEV_PATH" \
	    >/dev/null 2>&1 || true
	id=$(/usr/sbin/modinfo 2>/dev/null |
	    awk '$6 == "igfx" {print $1; exit}')
	if [ -n "$id" ]; then
		$PRIV /usr/sbin/modunload -i "$id" >/dev/null 2>&1 || {
			print -u2 "Could not unload igfx during recovery test."
			kill "$pid" 2>/dev/null || true
			wait "$pid" 2>/dev/null || true
			return 1
		}
	fi
	if ! wait "$pid"; then
		print -u2 "igfx recovery withdrawal test failed."
		return 1
	fi
	ok_after=$(dmesg 2>/dev/null | awk '
	    /igfx: display restore ok/ {
	        c = $0
	        sub(/.*display restore ok count=/, "", c)
	        split(c, a, " ")
	        last = a[1]
	    }
	    END { print last + 0 }')
	fail_after=$(dmesg 2>/dev/null | awk '
	    /igfx: display restore failed/ ||
	    /igfx: display restore mismatch/ { n++ }
	    END { print n + 0 }')
	if [ "$fail_after" -gt "$fail_before" ]; then
		print -u2 "igfx display restore failure logged during withdrawal."
		return 1
	fi
	if [ "$ok_after" -eq 0 ] || \
	    ([ "$ok_before" -ne 0 ] && [ "$ok_after" -le "$ok_before" ]); then
		print -u2 "igfx display restore success not logged during withdrawal."
		return 1
	fi
	return 0
}

igfx_combined_withdrawal()
{
	ready="$IGFX_TMPDIR/combined.ready"
	pid=
	ok_before=0
	ok_after=0
	fail_before=0
	fail_after=0
	i=0

	rm -f "$ready"
	ok_before=$(dmesg 2>/dev/null | awk '
	    /igfx: display restore ok/ {
	        c = $0
	        sub(/.*display restore ok count=/, "", c)
	        split(c, a, " ")
	        last = a[1]
	    }
	    END { print last + 0 }')
	fail_before=$(dmesg 2>/dev/null | awk '
	    /igfx: display restore failed/ ||
	    /igfx: display restore mismatch/ { n++ }
	    END { print n + 0 }')
	run_test "$TESTDIR/gate_f_igfx_combined" "$IGFX_DISPLAY_NODE" \
	    "$IGFX_RENDER_NODE" --withdraw "$ready" &
	pid=$!
	i=1
	while [ ! -e "$ready" ] && [ "$i" -le 10 ]; do
		sleep 1
		i=$((i + 1))
	done
	if [ ! -e "$ready" ]; then
		print -u2 "igfx combined withdrawal did not become ready."
		kill "$pid" 2>/dev/null || true
		wait "$pid" 2>/dev/null || true
		return 1
	fi
	$PRIV "$IGFX_TMPDIR/devctl" offline "$IGFX_DEV_PATH" \
	    >/dev/null 2>&1 || true
	id=$(/usr/sbin/modinfo 2>/dev/null |
	    awk '$6 == "igfx" {print $1; exit}')
	if [ -n "$id" ]; then
		$PRIV /usr/sbin/modunload -i "$id" >/dev/null 2>&1 || {
			print -u2 "Could not unload igfx during combined test."
			kill "$pid" 2>/dev/null || true
			wait "$pid" 2>/dev/null || true
			return 1
		}
	fi
	if ! wait "$pid"; then
		print -u2 "igfx combined withdrawal test failed."
		return 1
	fi
	ok_after=$(dmesg 2>/dev/null | awk '
	    /igfx: display restore ok/ {
	        c = $0
	        sub(/.*display restore ok count=/, "", c)
	        split(c, a, " ")
	        last = a[1]
	    }
	    END { print last + 0 }')
	fail_after=$(dmesg 2>/dev/null | awk '
	    /igfx: display restore failed/ ||
	    /igfx: display restore mismatch/ { n++ }
	    END { print n + 0 }')
	if [ "$fail_after" -gt "$fail_before" ]; then
		print -u2 "igfx display restore failure logged during combined withdrawal."
		return 1
	fi
	if [ "$ok_after" -eq 0 ] || \
	    ([ "$ok_before" -ne 0 ] && [ "$ok_after" -le "$ok_before" ]); then
		print -u2 "igfx display restore success not logged during combined withdrawal."
		return 1
	fi
	return 0
}

igfx_visual_run()
{
	ready=
	advance=
	pid=
	ok_before=0
	ok_after=0
	fail_before=0
	fail_after=0

	igfx_setup display-only
	ready="$IGFX_TMPDIR/visual.ready"
	advance="$IGFX_TMPDIR/visual.advance"
	rm -f "$ready" "$advance"
	print "igfx visual ready: $ready"
	print "igfx visual advance: $advance"
	ok_before=$(dmesg 2>/dev/null | awk '
	    /igfx: display restore ok/ {
	        c = $0
	        sub(/.*display restore ok count=/, "", c)
	        split(c, a, " ")
	        last = a[1]
	    }
	    END { print last + 0 }')
	fail_before=$(dmesg 2>/dev/null | awk '
	    /igfx: display restore failed/ ||
	    /igfx: display restore mismatch/ { n++ }
	    END { print n + 0 }')
	run_test "$TESTDIR/gate_f_igfx_visual" "$IGFX_DISPLAY_NODE" "$ready" \
	    "$advance" &
	pid=$!
	while kill -0 "$pid" 2>/dev/null; do
		if [ -f "$ready" ] && grep -qx "unload" "$ready"; then
			break
		fi
		sleep 1
	done
	if ! kill -0 "$pid" 2>/dev/null; then
		if ! wait "$pid"; then
			print -u2 "igfx visual observation test failed early."
			return 1
		fi
		print -u2 "igfx visual test exited before unload phase."
		return 1
	fi
	$PRIV "$IGFX_TMPDIR/devctl" offline "$IGFX_DEV_PATH" \
	    >/dev/null 2>&1 || true
	id=$(/usr/sbin/modinfo 2>/dev/null |
	    awk '$6 == "igfx" {print $1; exit}')
	if [ -n "$id" ]; then
		$PRIV /usr/sbin/modunload -i "$id" >/dev/null 2>&1 || {
			print -u2 "Could not unload igfx during visual test."
			kill "$pid" 2>/dev/null || true
			wait "$pid" 2>/dev/null || true
			return 1
		}
	fi
	if ! wait "$pid"; then
		print -u2 "igfx visual observation test failed."
		return 1
	fi
	ok_after=$(dmesg 2>/dev/null | awk '
	    /igfx: display restore ok/ {
	        c = $0
	        sub(/.*display restore ok count=/, "", c)
	        split(c, a, " ")
	        last = a[1]
	    }
	    END { print last + 0 }')
	fail_after=$(dmesg 2>/dev/null | awk '
	    /igfx: display restore failed/ ||
	    /igfx: display restore mismatch/ { n++ }
	    END { print n + 0 }')
	if [ "$fail_after" -gt "$fail_before" ]; then
		print -u2 "igfx display restore failure logged during visual test."
		return 1
	fi
	if [ "$ok_after" -eq 0 ]; then
		print -u2 "igfx display restore success not logged during visual test."
		return 1
	fi
	igfx_cleanup
	return 0
}

igfx_firmware_ok_count()
{
	dmesg 2>/dev/null | grep -Ec 'igfx: firmware load ok ' || true
}

igfx_firmware_fail_count()
{
	dmesg 2>/dev/null | grep -Ec \
	    'igfx: (firmware (hardware load failed|.* load failed|.* staging failed|WOPCM layout failed|DMA timeout)|GUC_WOPCM_SIZE verify failed|DMA_GUC_WOPCM_OFFSET verify failed|WOPCM already locked|GuC reset timeout|GuC load error|GuC load failed|GuC load attempt|GuC self_cfg .* (failed|rejected|bad reply)|GuC CTB (setup|enable) failed|GuC CT (response timeout|fence mismatch|bad response)|HuC authentication (request failed|timeout))' \
	    || true
}

igfx_firmware_wait()
{
	ok_before=${1:-0}
	fail_before=${2:-0}
	ok_after=0
	fail_after=0
	i=0

	while [ "$i" -lt 100 ]; do
		ok_after=$(igfx_firmware_ok_count)
		fail_after=$(igfx_firmware_fail_count)
		if [ "$fail_after" -gt "$fail_before" ]; then
			print -u2 "igfx firmware load logged failure."
			return 1
		fi
		if [ "$ok_after" -gt "$ok_before" ]; then
			return 0
		fi
		sleep 0.1
		i=$((i + 1))
	done
	print -u2 "igfx firmware load did not log success."
	return 1
}

igfx_install_firmware()
{
	if [ "$IGFX_FIRMWARE_INSTALLED" -eq 1 ]; then
		return 0
	fi
	if [ ! -f "$ROOT/kernel/firmware/igfx/kbl_guc_70.1.1.bin" ] ||
	    [ ! -f "$ROOT/kernel/firmware/igfx/kbl_huc_4.0.0.bin" ] ||
	    [ ! -f "$ROOT/kernel/firmware/igfx/kbl_dmc_ver1_04.bin" ]; then
		print -u2 "igfx firmware images missing from proto area."
		return 1
	fi
	$PRIV mkdir -p /kernel/firmware/igfx >/dev/null 2>&1 || true
	$PRIV cp -f "$ROOT/kernel/firmware/igfx/kbl_guc_70.1.1.bin" \
	    "$ROOT/kernel/firmware/igfx/kbl_huc_4.0.0.bin" \
	    "$ROOT/kernel/firmware/igfx/kbl_dmc_ver1_04.bin" \
	    /kernel/firmware/igfx/
	IGFX_FIRMWARE_INSTALLED=1
	return 0
}

igfx_remove_alias()
{
	$PRIV sh -c '
		f=/etc/driver_aliases
		tmp=$(mktemp /tmp/gfx-alias.XXXXXX) || exit 0
		grep -F -v "igfx \"$1\"" "$f" > "$tmp" 2>/dev/null ||
		    true
		grep -F -v "igfx \"$2\"" "$tmp" > "$tmp.2" 2>/dev/null ||
		    true
		cat "$tmp.2" > "$f"
		rm -f "$tmp" "$tmp.2"
	' sh "$IGFX_PCI_ALIAS" "pciex8086,5912" >/dev/null 2>&1 || true
}

igfx_firmware_pattern_count()
{
	dmesg 2>/dev/null | grep -Ec "$1" || true
}

igfx_firmware_negative_begin()
{
	igfx_cleanup
	IGFX_CLEANUP_NEEDED=1
	$PRIV cp -f "$ROOT/kernel/drv/$MACH64/igfx" \
	    "/kernel/drv/$MACH64/igfx"
	igfx_install_firmware || return 1
	$PRIV sh -c 'printf "bringup_firmware=1;\n" \
	    > /kernel/drv/igfx.conf'
}

igfx_firmware_negative_case()
{
	label=$1
	pattern=$2
	ok_before=$(igfx_firmware_ok_count)
	fail_before=$(igfx_firmware_fail_count)
	pat_before=$(igfx_firmware_pattern_count "$pattern")
	pat_after=$pat_before
	i=0

	$PRIV /usr/sbin/add_drv -i "$IGFX_PCI_ALIAS" \
	    -m '* 0666 root sys' igfx
	$PRIV "$IGFX_TMPDIR/devctl" online "$IGFX_DEV_PATH" \
	    >/dev/null 2>&1 || true
	igfx_remove_alias
	while [ "$i" -lt 50 ]; do
		pat_after=$(igfx_firmware_pattern_count "$pattern")
		if [ "$pat_after" -gt "$pat_before" ]; then
			break
		fi
		sleep 0.1
		i=$((i + 1))
	done
	ok_after=$(igfx_firmware_ok_count)
	fail_after=$(igfx_firmware_fail_count)
	if [ "$ok_after" -gt "$ok_before" ]; then
		print -u2 "igfx firmware negative $label unexpectedly loaded."
		return 1
	fi
	if [ "$fail_after" -le "$fail_before" ] ||
	    [ "$pat_after" -le "$pat_before" ]; then
		print -u2 "igfx firmware negative $label did not fail closed " \
		    "with the expected log."
		return 1
	fi
	if igfx_dev_attached; then
		print -u2 "igfx firmware negative $label left the device attached."
		return 1
	fi
	igfx_cleanup
	IGFX_CLEANUP_NEEDED=0
	print "igfx firmware negative $label ok"
}

igfx_firmware_health_ok_count()
{
	igfx_audio_log_count 'igfx: firmware health ok guc_status='
}

igfx_firmware_health_degraded_count()
{
	igfx_audio_log_count 'igfx: firmware health degraded guc_status='
}

igfx_firmware_fail_log_count()
{
	igfx_audio_log_count \
	    'igfx: (firmware (hardware load failed|.* load failed|.* staging failed|WOPCM layout failed|DMA timeout)|GUC_WOPCM_SIZE verify failed|DMA_GUC_WOPCM_OFFSET verify failed|WOPCM already locked|GuC reset timeout|GuC load error|GuC load failed|GuC load attempt|GuC self_cfg .* (failed|rejected|bad reply)|GuC CTB (setup|enable) failed|GuC CT (response timeout|fence mismatch|bad response)|HuC authentication (request failed|timeout))'
}

igfx_power_probe_count()
{
	igfx_audio_log_count 'igfx: power probe display '
}

igfx_dmc_ok_count()
{
	igfx_audio_log_count 'igfx: DMC load ok '
}

igfx_rc6_enabled_count()
{
	igfx_audio_log_count 'igfx: RC6 control set '
}

igfx_power_fail_log_count()
{
	igfx_audio_log_count \
	    'igfx: (power probe unavailable|DMC firmware .*failed|DMC firmware unavailable|display power wells unavailable|RC6 enable failed|RC6 arm readback mismatch|display power wake failed|display DC5 enable readback mismatch|power well [0-9]+ .*timeout|power management components property failed|suspend engine stop failed|suspend display restore failed|resume forcewake failed|firmware hardware reload failed|interrupt setup failed after resume)'
}

igfx_power_attach_check()
{
	probe_before=${1:-0}
	dmc_before=${2:-0}
	rc6_before=${3:-0}
	fail_before=${4:-0}
	i=0
	probe_after=0
	dmc_after=0
	rc6_after=0
	fail_after=0

	while [ "$i" -lt 20 ]; do
		probe_after=$(igfx_power_probe_count)
		dmc_after=$(igfx_dmc_ok_count)
		rc6_after=$(igfx_rc6_enabled_count)
		fail_after=$(igfx_power_fail_log_count)
		if [ "$probe_after" -gt "$probe_before" ] &&
		    [ "$dmc_after" -gt "$dmc_before" ] &&
		    [ "$rc6_after" -gt "$rc6_before" ]; then
			break
		fi
		sleep 0.1
		i=$((i + 1))
	done
	if [ "$probe_after" -le "$probe_before" ]; then
		print -u2 "igfx power probe did not log."
		return 1
	fi
	if [ "$dmc_after" -le "$dmc_before" ]; then
		print -u2 "igfx DMC load did not log."
		return 1
	fi
	if [ "$rc6_after" -le "$rc6_before" ]; then
		print -u2 "igfx RC6 control set did not log."
		return 1
	fi
	if [ "$fail_after" -gt "$fail_before" ]; then
		print -u2 "igfx power failure logged during attach."
		return 1
	fi
	return 0
}

igfx_power_cycle_check()
{
	fail_before=${1:-0}
	fail_after=0
	i=0

	while [ "$i" -lt 20 ]; do
		fail_after=$(igfx_power_fail_log_count)
		if [ "$fail_after" -le "$fail_before" ]; then
			return 0
		fi
		sleep 0.1
		i=$((i + 1))
	done
	print -u2 "igfx power failure logged during run."
	return 1
}

igfx_firmware_health_check()
{
	ok_before=${1:-0}
	bad_before=${2:-0}
	fail_before=${3:-0}
	require_ok=${4:-1}
	ok_after=0
	bad_after=0
	fail_after=0
	i=0

	while [ "$i" -lt 20 ]; do
		ok_after=$(igfx_firmware_health_ok_count)
		bad_after=$(igfx_firmware_health_degraded_count)
		fail_after=$(igfx_firmware_fail_log_count)
		if [ "$require_ok" -eq 0 ] ||
		    [ "$ok_after" -gt "$ok_before" ]; then
			break
		fi
		sleep 0.1
		i=$((i + 1))
	done
	if [ "$require_ok" -eq 1 ] &&
	    [ "$ok_after" -le "$ok_before" ]; then
		print -u2 "igfx firmware health was not verified after " \
		    "accelerator resets."
		return 1
	fi
	if [ "$bad_after" -gt "$bad_before" ]; then
		print -u2 "igfx firmware health degraded during accelerator " \
		    "resets."
		return 1
	fi
	if [ "$fail_after" -gt "$fail_before" ]; then
		print -u2 "igfx firmware failure logged during run."
		return 1
	fi
	return 0
}

igfx_audio_log_count()
{
	if [ -r /var/adm/messages ]; then
		grep -Ec "$1" /var/adm/messages 2>/dev/null || true
	else
		dmesg 2>/dev/null | grep -Ec "$1" || true
	fi
}

igfx_audio_fail_count()
{
	igfx_audio_log_count \
	    'igfx: audio (selftest (enable|disable) failed|enable readback failed|disable readback failed)'
}

igfx_audio_ok_count()
{
	igfx_audio_log_count 'igfx: audio selftest ok count='
}

igfx_audio_selftest_check()
{
	ok_before=${1:-0}
	fail_before=${2:-0}
	ok_after=0
	fail_after=0

	ok_after=$(igfx_audio_ok_count)
	fail_after=$(igfx_audio_fail_count)
	if [ "$ok_after" -le "$ok_before" ]; then
		print -u2 "igfx audio selftest did not log success."
		return 1
	fi
	if [ "$fail_after" -gt "$fail_before" ]; then
		print -u2 "igfx audio selftest logged failure."
		return 1
	fi
	return 0
}

run_igfx_firmware_only()
{
	IGFX_RENDER_NODE=
	IGFX_DISPLAY_NODE=
	if [ -z "$IGFX_TMPDIR" ] ||
	    [ ! -x "$IGFX_TMPDIR/devctl" ]; then
		build_devctl_helper || return 1
	fi

	#
	# Negative-image cases: missing, truncated, wrong-version, oversized and
	# malformed firmware must fail attach closed without binding the device.
	#
	igfx_firmware_negative_begin || return 1
	$PRIV rm -f /kernel/firmware/igfx/kbl_guc_70.1.1.bin
	igfx_firmware_negative_case missing-guc \
	    'igfx: firmware kbl_guc_70\.1\.1\.bin load failed rc=2' || return 1

	igfx_firmware_negative_begin || return 1
	$PRIV rm -f /kernel/firmware/igfx/kbl_huc_4.0.0.bin
	igfx_firmware_negative_case missing-huc \
	    'igfx: firmware kbl_huc_4\.0\.0\.bin load failed rc=2' || return 1

	igfx_firmware_negative_begin || return 1
	dd if="$ROOT/kernel/firmware/igfx/kbl_guc_70.1.1.bin" \
	    of="$IGFX_TMPDIR/guc-trunc-header.bin" bs=1 count=64 \
	    2>/dev/null
	$PRIV cp -f "$IGFX_TMPDIR/guc-trunc-header.bin" \
	    /kernel/firmware/igfx/kbl_guc_70.1.1.bin
	igfx_firmware_negative_case truncated-header \
	    'igfx: firmware kbl_guc_70\.1\.1\.bin load failed rc=61' || \
	    return 1

	igfx_firmware_negative_begin || return 1
	dd if="$ROOT/kernel/firmware/igfx/kbl_guc_70.1.1.bin" \
	    of="$IGFX_TMPDIR/guc-trunc-payload.bin" bs=1 count=65536 \
	    2>/dev/null
	$PRIV cp -f "$IGFX_TMPDIR/guc-trunc-payload.bin" \
	    /kernel/firmware/igfx/kbl_guc_70.1.1.bin
	igfx_firmware_negative_case truncated-payload \
	    'igfx: firmware kbl_guc_70\.1\.1\.bin load failed rc=8' || \
	    return 1

	igfx_firmware_negative_begin || return 1
	cp "$ROOT/kernel/firmware/igfx/kbl_guc_70.1.1.bin" \
	    "$IGFX_TMPDIR/guc-bad-version.bin"
	printf '\001\001\105\000' | \
	    dd of="$IGFX_TMPDIR/guc-bad-version.bin" bs=1 seek=64 \
	    conv=notrunc 2>/dev/null
	$PRIV cp -f "$IGFX_TMPDIR/guc-bad-version.bin" \
	    /kernel/firmware/igfx/kbl_guc_70.1.1.bin
	igfx_firmware_negative_case wrong-version \
	    'igfx: firmware kbl_guc_70\.1\.1\.bin load failed rc=8' || \
	    return 1

	igfx_firmware_negative_begin || return 1
	cp "$ROOT/kernel/firmware/igfx/kbl_guc_70.1.1.bin" \
	    "$IGFX_TMPDIR/guc-oversized.bin"
	dd if=/dev/zero bs=1024 count=4200 \
	    >> "$IGFX_TMPDIR/guc-oversized.bin" 2>/dev/null
	$PRIV cp -f "$IGFX_TMPDIR/guc-oversized.bin" \
	    /kernel/firmware/igfx/kbl_guc_70.1.1.bin
	igfx_firmware_negative_case oversized \
	    'igfx: firmware kbl_guc_70\.1\.1\.bin load failed rc=7' || \
	    return 1

	igfx_firmware_negative_begin || return 1
	cp "$ROOT/kernel/firmware/igfx/kbl_guc_70.1.1.bin" \
	    "$IGFX_TMPDIR/guc-bad-header.bin"
	printf '\000\000\000\000' | \
	    dd of="$IGFX_TMPDIR/guc-bad-header.bin" bs=1 seek=28 \
	    conv=notrunc 2>/dev/null
	$PRIV cp -f "$IGFX_TMPDIR/guc-bad-header.bin" \
	    /kernel/firmware/igfx/kbl_guc_70.1.1.bin
	igfx_firmware_negative_case malformed-header \
	    'igfx: firmware kbl_guc_70\.1\.1\.bin load failed rc=8' || \
	    return 1

	igfx_setup firmware-only
	print "igfx firmware cycle 1 ok"
	igfx_cleanup
	igfx_setup firmware-only
	print "igfx firmware cycle 2 ok"
	igfx_cleanup
}

run_igfx_tests()
{
	audio_ok_before=$(igfx_audio_ok_count)
	audio_fail_before=$(igfx_audio_fail_count)
	if [ "${IGFX_BRINGUP_FIRMWARE:-0}" -eq 1 ]; then
		fw_health_ok_before=$(igfx_firmware_health_ok_count)
		fw_health_bad_before=$(igfx_firmware_health_degraded_count)
		fw_fail_before=$(igfx_firmware_fail_log_count)
	fi
	if [ "$IGFX_BRINGUP_POWER" -eq 1 ]; then
		pw_fail_before=$(igfx_power_fail_log_count)
	fi
	igfx_setup
	run_test "$TESTDIR/gate_f_igfx_provider" "$IGFX_RENDER_NODE"
	run_test "$TESTDIR/gate_f_igfx_job" "$IGFX_RENDER_NODE"
	run_test "$TESTDIR/gate_f_igfx_cancel" "$IGFX_RENDER_NODE"
	run_test "$TESTDIR/gate_f_igfx_gpuvm" "$IGFX_RENDER_NODE"
	run_test "$TESTDIR/gate_f_igfx_gpuvm_matrix" "$IGFX_RENDER_NODE"
	run_test "$TESTDIR/gate_f_igfx_conformance" "$IGFX_RENDER_NODE"
	run_test "$TESTDIR/gate_f_igfx_engines" "$IGFX_RENDER_NODE"
	run_test "$TESTDIR/gate_f_igfx_concurrent" "$IGFX_RENDER_NODE"
	run_test "$TESTDIR/gate_f_igfx_command" "$IGFX_RENDER_NODE"
	fma_before=$(/usr/sbin/fmdump -e -V -n gfx-provider-name=igfx \
	    2>/dev/null | grep -c 'gfx-event-sequence' || true)
	run_test "$TESTDIR/gate_f_igfx_status" "$IGFX_RENDER_NODE" \
	    "$IGFX_DISPLAY_NODE"
	fma_after=0
	tries=0
	while [ "$tries" -lt 20 ]; do
		fma_after=$(/usr/sbin/fmdump -e -V \
		    -n gfx-provider-name=igfx 2>/dev/null | \
		    grep -c 'gfx-event-sequence' || true)
		if [ "$fma_after" -gt "$fma_before" ]; then
			break
		fi
		sleep 0.1
		tries=$((tries + 1))
	done
	if [ "$fma_after" -le "$fma_before" ]; then
		print -u2 "igfx status test did not post FMA ereport."
		return 1
	fi
	run_test "$TESTDIR/gate_h_mdb.sh" check gdi
	run_test "$TESTDIR/gate_h_mdb.sh" check igfx
	run_test "$TESTDIR/gate_f_igfx_security" "$IGFX_DISPLAY_NODE" \
	    "$IGFX_RENDER_NODE"
	stop_fail_before=$(igfx_audio_log_count \
	    'igfx: accelerator wedged: injected engine stop failure')
	reset_fail_before=$(igfx_audio_log_count \
	    'igfx: injected blitter reset failure')
	run_test "$TESTDIR/gate_f_igfx_fault_matrix" "$IGFX_RENDER_NODE"
	tries=0
	while [ "$tries" -lt 20 ]; do
		stop_fail_after=$(igfx_audio_log_count \
		    'igfx: accelerator wedged: injected engine stop failure')
		reset_fail_after=$(igfx_audio_log_count \
		    'igfx: injected blitter reset failure')
		if [ "$stop_fail_after" -gt "$stop_fail_before" ] &&
		    [ "$reset_fail_after" -gt "$reset_fail_before" ]; then
			break
		fi
		sleep 0.1
		tries=$((tries + 1))
	done
	if [ "$stop_fail_after" -le "$stop_fail_before" ] ||
	    [ "$reset_fail_after" -le "$reset_fail_before" ]; then
		print -u2 "igfx fault matrix did not log injected faults."
		return 1
	fi
	iso_fault_before=$(igfx_audio_log_count 'igfx: job engine fault')
	run_test "$TESTDIR/gate_f_igfx_isolation" "$IGFX_RENDER_NODE"
	tries=0
	while [ "$tries" -lt 20 ]; do
		iso_fault_after=$(igfx_audio_log_count 'igfx: job engine fault')
		if [ "$iso_fault_after" -gt "$iso_fault_before" ]; then
			break
		fi
		sleep 0.1
		tries=$((tries + 1))
	done
	if [ "$iso_fault_after" -le "$iso_fault_before" ]; then
		print -u2 "igfx isolation fault injection did not log an engine fault."
		return 1
	fi
	run_test "$TESTDIR/gate_f_igfx_display" "$IGFX_DISPLAY_NODE"
	run_test "$TESTDIR/gate_f_igfx_display_full" "$IGFX_DISPLAY_NODE"
	run_test "$TESTDIR/gate_f_igfx_display_features" "$IGFX_DISPLAY_NODE"
	run_test "$TESTDIR/gate_f_igfx_display_stress" "$IGFX_DISPLAY_NODE"
	run_test "$TESTDIR/gate_h_dtrace.sh" check gdi
	run_test "$TESTDIR/gate_h_dtrace.sh" check igfx
	run_test "$TESTDIR/gate_h_dtrace.sh" trace igfx \
	    "$TESTDIR/gate_h_console" "$IGFX_DISPLAY_NODE"
	restore_ok_before=$(igfx_audio_log_count \
	    'igfx: display restore ok count=')
	restore_fail_before=$(igfx_audio_log_count \
	    'igfx: (display restore failed|display restore mismatch|console restore failed)')
	run_test "$TESTDIR/gate_h_console" "$IGFX_DISPLAY_NODE"
	tries=0
	restore_ok_after=0
	while [ "$tries" -lt 20 ]; do
		restore_ok_after=$(igfx_audio_log_count \
		    'igfx: display restore ok count=')
		restore_fail_after=$(igfx_audio_log_count \
		    'igfx: (display restore failed|display restore mismatch|console restore failed)')
		if [ "$restore_ok_after" -gt "$restore_ok_before" ] &&
		    [ "$restore_fail_after" -le "$restore_fail_before" ]; then
			break
		fi
		sleep 0.1
		tries=$((tries + 1))
	done
	if [ "$restore_ok_after" -le "$restore_ok_before" ]; then
		print -u2 "igfx console test did not log display restore success."
		return 1
	fi
	if [ "$restore_fail_after" -gt "$restore_fail_before" ]; then
		print -u2 "igfx console test logged a display restore failure."
		return 1
	fi
	print "igfx console-fault negative test not run; use --igfx-console-fault with approval."
	run_test "$TESTDIR/gate_f_igfx_modes" "$IGFX_DISPLAY_NODE"
	run_test "$TESTDIR/gate_f_igfx_audio" "$IGFX_DISPLAY_NODE"
	run_test "$TESTDIR/gate_f_igfx_modeset" "$IGFX_DISPLAY_NODE"
	run_test "$TESTDIR/gate_f_igfx_hotplug" "$IGFX_DISPLAY_NODE"
	run_test "$TESTDIR/gate_f_igfx_scanout" "$IGFX_DISPLAY_NODE"
	run_test "$TESTDIR/gate_f_igfx_recovery" "$IGFX_DISPLAY_NODE"
	run_test "$TESTDIR/gate_f_igfx_fault_scanout" "$IGFX_DISPLAY_NODE" \
	    "$IGFX_RENDER_NODE"
	run_test "$TESTDIR/gate_f_igfx_reset_stress" "$IGFX_RENDER_NODE"
	run_test "$TESTDIR/gate_f_igfx_lifecycle" "$IGFX_RENDER_NODE"
	run_test "$TESTDIR/gate_f_igfx_soak" "$IGFX_RENDER_NODE" \
	    "$IGFX_SOAK_CYCLES"
	run_test "$TESTDIR/gate_f_igfx_combined" "$IGFX_DISPLAY_NODE" \
	    "$IGFX_RENDER_NODE"
	if [ "$CROSS_ZONE" -eq 1 ]; then
		if ! run_cross_zone_tests full; then
			igfx_cleanup
			return 1
		fi
	fi
	if [ "${IGFX_BRINGUP_FIRMWARE:-0}" -eq 1 ]; then
		if ! igfx_firmware_health_check "$fw_health_ok_before" \
		    "$fw_health_bad_before" "$fw_fail_before" 1; then
			igfx_cleanup
			return 1
		fi
	fi
	if [ "$IGFX_BRINGUP_POWER" -eq 1 ]; then
		if ! igfx_power_cycle_check "$pw_fail_before"; then
			igfx_cleanup
			return 1
		fi
	fi
	igfx_recovery_withdrawal
	igfx_audio_selftest_check "$audio_ok_before" "$audio_fail_before"
	igfx_cleanup

	#
	# Repeat the combined attach/lifecycle in a second full cycle and unload
	# igfx while active scanout and a pending accelerator job are held.
	#
	IGFX_RENDER_NODE=
	IGFX_DISPLAY_NODE=
	if [ "${IGFX_BRINGUP_FIRMWARE:-0}" -eq 1 ]; then
		fw_health_ok_before=$(igfx_firmware_health_ok_count)
		fw_health_bad_before=$(igfx_firmware_health_degraded_count)
		fw_fail_before=$(igfx_firmware_fail_log_count)
	fi
	if [ "$IGFX_BRINGUP_POWER" -eq 1 ]; then
		pw_fail_before=$(igfx_power_fail_log_count)
	fi
	igfx_setup
	run_test "$TESTDIR/gate_f_igfx_combined" "$IGFX_DISPLAY_NODE" \
	    "$IGFX_RENDER_NODE"
	if [ "${IGFX_BRINGUP_FIRMWARE:-0}" -eq 1 ]; then
		if ! igfx_firmware_health_check "$fw_health_ok_before" \
		    "$fw_health_bad_before" "$fw_fail_before" 1; then
			igfx_cleanup
			return 1
		fi
	fi
	if [ "$IGFX_BRINGUP_POWER" -eq 1 ]; then
		if ! igfx_power_cycle_check "$pw_fail_before"; then
			igfx_cleanup
			return 1
		fi
	fi
	igfx_combined_withdrawal
	igfx_cleanup

	#
	# Display-only attach: no accelerator/self-test properties and no render
	# node may be published.  Exercise the same display lifecycle without any
	# accelerator setup.
	#
	IGFX_RENDER_NODE=
	IGFX_DISPLAY_NODE=
	audio_ok_before=$(igfx_audio_ok_count)
	audio_fail_before=$(igfx_audio_fail_count)
	if [ "${IGFX_BRINGUP_FIRMWARE:-0}" -eq 1 ]; then
		fw_health_ok_before=$(igfx_firmware_health_ok_count)
		fw_health_bad_before=$(igfx_firmware_health_degraded_count)
		fw_fail_before=$(igfx_firmware_fail_log_count)
	fi
	if [ "$IGFX_BRINGUP_POWER" -eq 1 ]; then
		pw_fail_before=$(igfx_power_fail_log_count)
	fi
	igfx_setup display-only
	run_test "$TESTDIR/gate_f_igfx_display" "$IGFX_DISPLAY_NODE"
	run_test "$TESTDIR/gate_f_igfx_display_features" "$IGFX_DISPLAY_NODE"
	run_test "$TESTDIR/gate_f_igfx_modes" "$IGFX_DISPLAY_NODE"
	run_test "$TESTDIR/gate_f_igfx_audio" "$IGFX_DISPLAY_NODE"
	run_test "$TESTDIR/gate_f_igfx_modeset" "$IGFX_DISPLAY_NODE"
	run_test "$TESTDIR/gate_f_igfx_hotplug" "$IGFX_DISPLAY_NODE"
	run_test "$TESTDIR/gate_f_igfx_scanout" "$IGFX_DISPLAY_NODE"
	run_test "$TESTDIR/gate_f_igfx_recovery" "$IGFX_DISPLAY_NODE"
	if [ "${IGFX_BRINGUP_FIRMWARE:-0}" -eq 1 ]; then
		if ! igfx_firmware_health_check "$fw_health_ok_before" \
		    "$fw_health_bad_before" "$fw_fail_before" 0; then
			igfx_cleanup
			return 1
		fi
	fi
	if [ "$IGFX_BRINGUP_POWER" -eq 1 ]; then
		if ! igfx_power_cycle_check "$pw_fail_before"; then
			igfx_cleanup
			return 1
		fi
	fi
	igfx_recovery_withdrawal
	igfx_audio_selftest_check "$audio_ok_before" "$audio_fail_before"
}

while [ "$#" -gt 0 ]; do
	case "$1" in
	--igfx)
		IGFX_MODE=1
		shift
		;;
	--zones)
		CROSS_ZONE=1
		shift
		;;
	--igfx-visual)
		IGFX_MODE=1
		IGFX_VISUAL=1
		shift
		;;
	--igfx-console-fault)
		IGFX_MODE=1
		IGFX_CONSOLE_FAULT_ONLY=1
		shift
		;;
	--igfx-zones-only)
		IGFX_MODE=1
		CROSS_ZONE=1
		IGFX_ZONE_ONLY=1
		shift
		;;
	--perf)
		PERF_ONLY=1
		shift
		;;
	--igfx-perf)
		IGFX_MODE=1
		IGFX_PERF_ONLY=1
		shift
		;;
	--igfx-suspend)
		IGFX_MODE=1
		IGFX_SUSPEND_ONLY=1
		shift
		;;
	--igfx-firmware)
		IGFX_MODE=1
		IGFX_FIRMWARE_ONLY=1
		shift
		;;
	--igfx-power)
		IGFX_MODE=1
		IGFX_BRINGUP_POWER=1
		shift
		;;
	--igfx-hotplug-wait)
		IGFX_MODE=1
		IGFX_HOTPLUG_WAIT=1
		shift
		if [ "$#" -gt 0 ]; then
			case "$1" in
			[0-9]*)
				IGFX_HOTPLUG_TIMEOUT=$1
				shift
				;;
			esac
		fi
		;;
	--help|-h)
		usage
		exit 0
		;;
	--)
		shift
		break
		;;
	-*)
		print -u2 "Unknown option: $1"
		usage >&2
		exit 2
		;;
	*)
		break
		;;
	esac
done

build_tree
setup_runtime_env
load_modules

if [ "$IGFX_VISUAL" -eq 1 ]; then
	if [ "$HAVE_PRIV" -ne 1 ]; then
		print -u2 "Root or pfexec authority is required for --igfx-visual."
		exit 1
	fi
	igfx_visual_run
elif [ "$IGFX_HOTPLUG_WAIT" -eq 1 ]; then
	if [ "$HAVE_PRIV" -ne 1 ]; then
		print -u2 "Root or pfexec authority is required for --igfx-hotplug-wait."
		exit 1
	fi
	igfx_setup display-only
	run_test "$TESTDIR/gate_f_igfx_hotplug" "$IGFX_DISPLAY_NODE" --wait \
	    "$IGFX_HOTPLUG_TIMEOUT"
	igfx_cleanup
elif [ "$PERF_ONLY" -eq 1 ]; then
	run_test "$TESTDIR/gate_h_perf" /dev/gfx/display0 \
	    /dev/gfx/render0 vgfx
elif [ "$IGFX_PERF_ONLY" -eq 1 ]; then
	if [ "$HAVE_PRIV" -ne 1 ]; then
		print -u2 "Root or pfexec authority is required for --igfx-perf."
		exit 1
	fi
	igfx_setup
	run_test "$TESTDIR/gate_h_perf" "$IGFX_DISPLAY_NODE" \
	    "$IGFX_RENDER_NODE" igfx
	igfx_cleanup
elif [ "$IGFX_SUSPEND_ONLY" -eq 1 ]; then
	if [ "$HAVE_PRIV" -ne 1 ]; then
		print -u2 "Root or pfexec authority is required for --igfx-suspend."
		exit 1
	fi
	igfx_setup
	run_test "$TESTDIR/gate_h_suspend" igfx "$IGFX_DISPLAY_NODE" \
	    "$IGFX_RENDER_NODE"
	igfx_cleanup
	IGFX_RENDER_NODE=
	IGFX_DISPLAY_NODE=
	igfx_setup display-only
	run_test "$TESTDIR/gate_h_suspend" igfx-display "$IGFX_DISPLAY_NODE"
	igfx_cleanup
elif [ "$IGFX_ZONE_ONLY" -eq 1 ]; then
	if [ "$HAVE_PRIV" -ne 1 ]; then
		print -u2 "Root or pfexec authority is required for --igfx-zones-only."
		exit 1
	fi
	igfx_setup
	if ! run_cross_zone_tests full; then
		igfx_cleanup
		exit 1
	fi
	igfx_cleanup
elif [ "$IGFX_CONSOLE_FAULT_ONLY" -eq 1 ]; then
	if [ "$HAVE_PRIV" -ne 1 ]; then
		print -u2 "Root or pfexec authority is required for --igfx-console-fault."
		exit 1
	fi
	igfx_setup display-only
	fail_before=$(igfx_audio_log_count 'igfx: display restore failed')
	ok_before=$(igfx_audio_log_count 'igfx: display restore ok count=')
	fma_before=$(/usr/sbin/fmdump -e -V -n gfx-provider-name=igfx \
	    2>/dev/null | grep -c 'gfx-reason = 0x6' || true)
	run_test "$TESTDIR/gate_h_console_fault" "$IGFX_DISPLAY_NODE"
	tries=0
	fma_after=0
	while [ "$tries" -lt 20 ]; do
		fail_after=$(igfx_audio_log_count 'igfx: display restore failed')
		ok_after=$(igfx_audio_log_count 'igfx: display restore ok count=')
		fma_after=$(/usr/sbin/fmdump -e -V \
		    -n gfx-provider-name=igfx 2>/dev/null | \
		    grep -c 'gfx-reason = 0x6' || true)
		if [ "$fail_after" -gt "$fail_before" ] &&
		    [ "$ok_after" -gt "$ok_before" ] &&
		    [ "$fma_after" -gt "$fma_before" ]; then
			break
		fi
		sleep 0.1
		tries=$((tries + 1))
	done
	if [ "$fail_after" -le "$fail_before" ]; then
		print -u2 "igfx console-fault test did not log restore failure."
		igfx_cleanup
		exit 1
	fi
	if [ "$ok_after" -le "$ok_before" ]; then
		print -u2 "igfx console-fault test did not log recovery restore."
		igfx_cleanup
		exit 1
	fi
	if [ "$fma_after" -le "$fma_before" ]; then
		print -u2 "igfx console-fault test did not post console FMA ereport."
		igfx_cleanup
		exit 1
	fi
	igfx_cleanup
elif [ "$IGFX_FIRMWARE_ONLY" -eq 1 ]; then
	if [ "$HAVE_PRIV" -ne 1 ]; then
		print -u2 "Root or pfexec authority is required for --igfx-firmware."
		exit 1
	fi
	run_igfx_firmware_only
elif [ "$IGFX_MODE" -eq 1 ]; then
	if [ "$HAVE_PRIV" -ne 1 ]; then
		print -u2 "Root or pfexec authority is required for --igfx."
		exit 1
	fi
	run_synthetic_tests "$@"
	run_igfx_tests
else
	run_synthetic_tests "$@"
	if [ "$CROSS_ZONE" -eq 1 ]; then
		run_cross_zone_tests synthetic
	fi
fi
