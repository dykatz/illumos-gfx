#!/usr/bin/ksh93

#
# This file and its contents are supplied under the terms of the
# Common Development and Distribution License ("CDDL"), version 1.0.
# You may only use this file in accordance with the terms of version
# 1.0 of the CDDL.
#

# Copyright 2026 Dylan Katz

#
# Build the in-tree gfx tree and the Gate A/C/D tests, then run them with
# libgfx loaded from the proto area instead of the host's system directories.
# gate_c_withdraw and gate_d_withdraw withdraw/reload the synthetic provider
# module.
#
# Usage:
#   ./run-tests.sh [/dev/gfx/displayN /dev/gfx/renderN]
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

cleanup()
{
	if [ -n "$TMPENV" ]; then
		rm -f "$TMPENV"
	fi
	if [ -n "$SYSEVENTD_PID" ]; then
		$SYSEVENTD_PRIV /usr/bin/prun "$SYSEVENTD_PID" 2>/dev/null || true
		SYSEVENTD_PID=
	fi
}
trap cleanup EXIT INT TERM

#
# syseventd spawns devfsadm on driver-unload events, which auto-loads the
# driver back for the existing devinfo nodes and races module swapping and
# provider-withdrawal tests.  Pause it for the duration of the run.
#
pause_syseventd()
{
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
	if [ "$(id -u)" -eq 0 ]; then
		PRIV=
	elif [ -x /usr/bin/pfexec ] && /usr/bin/pfexec true >/dev/null 2>&1; then
		PRIV=/usr/bin/pfexec
	elif [ -e /dev/gfx/display0 ] || [ -e /dev/gfx/render0 ]; then
		#
		# Without privilege we cannot reload the modules. If nodes already
		# exist, assume the caller loaded a matching module build.
		#
		return 0
	else
		print -u2 "Root or pfexec authority is required to load the gfx modules."
		return 1
	fi

	MODDIR="$ROOT/kernel/drv/$MACH64"
	MISCDIR="$ROOT/kernel/misc/$MACH64"
	CONFDIR="$ROOT/kernel/drv"

	SYSEVENTD_PRIV="$PRIV"
	pause_syseventd

	unload_module()
	{
		id=$(modinfo | awk -v n="$1" '$0 ~ (" " n " ") {print $1; exit}')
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
	unload_module gfxcore || return 1

	$PRIV cp -f "$MODDIR/gfx" "/kernel/drv/$MACH64/gfx"
	$PRIV cp -f "$MODDIR/vgfx" "/kernel/drv/$MACH64/vgfx"
	$PRIV cp -f "$MODDIR/vgfxd" "/kernel/drv/$MACH64/vgfxd"
	$PRIV cp -f "$MODDIR/vgfxa" "/kernel/drv/$MACH64/vgfxa"
	$PRIV cp -f "$MISCDIR/gfxcore" "/kernel/misc/$MACH64/gfxcore"
	$PRIV cp -f "$CONFDIR/gfx.conf" /kernel/drv/gfx.conf
	$PRIV cp -f "$CONFDIR/vgfx.conf" /kernel/drv/vgfx.conf
	$PRIV cp -f "$CONFDIR/vgfxd.conf" /kernel/drv/vgfxd.conf
	$PRIV cp -f "$CONFDIR/vgfxa.conf" /kernel/drv/vgfxa.conf

	$PRIV /usr/sbin/modload "/kernel/misc/$MACH64/gfxcore"

	if grep -q '^gfx[[:space:]]' /etc/name_to_major; then
		$PRIV /usr/sbin/modload "/kernel/drv/$MACH64/gfx"
	else
		$PRIV /usr/sbin/add_drv gfx
	fi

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

	$PRIV /usr/sbin/devfsadm -i gfx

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
# Build the core, providers, libgfx, gfxinfo, headers and package staging.
#
/usr/bin/ksh93 "$REPO/tools/bldenv" "$ENVFILE" \
    "cd usr/src ; make setup"
/usr/bin/ksh93 "$REPO/tools/bldenv" -d "$ENVFILE" \
    "cd usr/src/uts ; make install"
/usr/bin/ksh93 "$REPO/tools/bldenv" "$ENVFILE" \
    "cd usr/src ; make install"

#
# Build the Gate A, Gate C and Gate D tests against the proto headers and
# libgfx.
#
/usr/bin/ksh93 "$REPO/tools/bldenv" "$ENVFILE" \
    "cd usr/src/test/os-tests/tests/gfx ; make"

#
# Make the runtime linker find the in-tree libgfx before host libraries.
#
LIB32="$ROOT/usr/lib:$ROOT/lib"
LIB64="$ROOT/usr/lib/$MACH64:$ROOT/lib/$MACH64"

export LD_LIBRARY_PATH="$LIB32:$LIB64${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export LD_LIBRARY_PATH_32="$LIB32${LD_LIBRARY_PATH_32:+:$LD_LIBRARY_PATH_32}"
export LD_LIBRARY_PATH_64="$LIB64${LD_LIBRARY_PATH_64:+:$LD_LIBRARY_PATH_64}"

load_modules

if [ "$#" -eq 0 ]; then
	if [ ! -e /dev/gfx/display0 ] && [ ! -e /dev/gfx/render0 ]; then
		print -u2 "gfx device nodes are not present after module load."
		print -u2 "Load gfx and vgfx before running this script."
		exit 1
	fi
fi

"$TESTDIR/gate_a_fd" "$@"
"$TESTDIR/gate_c_bo" "$@"
"$TESTDIR/gate_c_withdraw" "$@"
"$TESTDIR/gate_c_fault" "$@"
"$TESTDIR/gate_c_baseline" "$@"
"$TESTDIR/gate_d_sync" "$@"
"$TESTDIR/gate_d_withdraw" "$@"
"$TESTDIR/gate_d_vm" "$@"
"$TESTDIR/gate_d_job" "$@"
"$TESTDIR/gate_d_sched" "$@"
"$TESTDIR/gate_d_race" "$@"
"$TESTDIR/gate_e_display" "$@"
"$TESTDIR/gate_e_split" "$@"
"$TESTDIR/gate_e_leases" "$@"
"$TESTDIR/gate_e_authority" "$@"
