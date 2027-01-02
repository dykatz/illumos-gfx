#!/usr/bin/ksh93

#
# This file and its contents are supplied under the terms of the
# Common Development and Distribution License ("CDDL"), version 1.0.
# You may only use this file in accordance with the terms of version
# 1.0 of the CDDL.
#

# Copyright 2026 Dylan Katz

#
# Gate H mdb/kmdb smoke test: load the in-tree gdi or igfx mdb module from the
# proto area and run every read-only dcmd and walker against the live kernel.
# This only reads kernel memory through mdb; it does not modify host state.
#
# Usage:
#   gate_h_mdb.sh check gdi|igfx
#

set -eu

MDB=${MDB:-/usr/bin/mdb}
REPO=$(cd "$(dirname "$0")/../../../../../.." && pwd)
ROOT="$REPO/proto/root_$(uname -p)"
MACH64=$(isainfo -n)
MODDIR=${GFX_MDB_MODDIR:-$ROOT/usr/lib/mdb/kvm/$MACH64}
SYSMODDIR=/usr/lib/mdb/kvm/$MACH64

if [ "$(id -u)" -eq 0 ]; then
	PRIV=
elif [ -x /usr/bin/pfexec ] && /usr/bin/pfexec true >/dev/null 2>&1; then
	PRIV=/usr/bin/pfexec
else
	print -u2 "gate-h-mdb: root or pfexec authority is required"
	exit 1
fi

usage()
{
	print -u2 "usage: $0 check gdi|igfx"
	exit 2
}

if [ "$#" -ne 2 ] || [ "$1" != check ]; then
	usage
fi

module=$2
case "$module" in
gdi|igfx)
	;;
*)
	usage
	;;
esac

if [ ! -f "$MODDIR/$module.so" ]; then
	print -u2 "gate-h-mdb: missing $MODDIR/$module.so"
	exit 1
fi

mdb_run()
{
	$PRIV "$MDB" -k -S -L "$MODDIR:$SYSMODDIR" -e "$1" 2>&1
}

if [ "$module" = gdi ]; then
	out=$(mdb_run '::gdi_summary') || {
		print -u2 "gate-h-mdb: gdi_summary failed"
		printf '%s\n' "$out" >&2
		exit 1
	}
	printf '%s\n' "$out" | grep -q '^gdi summary ' || {
		print -u2 "gate-h-mdb: gdi_summary failed"
		printf '%s\n' "$out" >&2
		exit 1
	}
	dcmds='gdi_providers gdi_opens gdi_domains gdi_bos gdi_vms gdi_jobs
	    gdi_dependencies gdi_queues gdi_syncs gdi_displays gdi_leases
	    gdi_delegations gdi_exports gdi_zones'
	walkers='gdi_role gdi_provider gdi_accel_provider gdi_open gdi_domain
	    gdi_bo gdi_vm gdi_job gdi_queue gdi_sync gdi_display gdi_lease
	    gdi_delegation gdi_zone gdi_dependency'
else
	out=$(mdb_run '::igfx_summary') || {
		print -u2 "gate-h-mdb: igfx_summary failed"
		printf '%s\n' "$out" >&2
		exit 1
	}
	printf '%s\n' "$out" | grep -q '^igfx instance=' || {
		print -u2 "gate-h-mdb: igfx_summary failed"
		printf '%s\n' "$out" >&2
		exit 1
	}
	dcmds='igfx_engines igfx_jobs igfx_vms igfx_ggtt igfx_display
	    igfx_firmware igfx_wedged igfx_watchdog'
	walkers='igfx_engine igfx_job igfx_watchdog igfx_vm igfx_ggtt
	    igfx_display igfx_firmware igfx_wedged'
fi

for dcmd in $dcmds; do
	out=$(mdb_run "::$dcmd") || {
		print -u2 "gate-h-mdb: dcmd $dcmd failed"
		printf '%s\n' "$out" >&2
		exit 1
	}
	if printf '%s\n' "$out" | grep -q '^mdb: invalid command'; then
		print -u2 "gate-h-mdb: dcmd $dcmd not registered"
		exit 1
	fi
done

for walker in $walkers; do
	out=$(mdb_run "::walk $walker") || {
		print -u2 "gate-h-mdb: walker $walker failed"
		printf '%s\n' "$out" >&2
		exit 1
	}
	if printf '%s\n' "$out" | grep -q '^mdb: unknown walker'; then
		print -u2 "gate-h-mdb: walker $walker not registered"
		exit 1
	fi
done

print "gate-h-mdb: ok $module dcmds walkers"
