#!/usr/bin/ksh93

#
# This file and its contents are supplied under the terms of the
# Common Development and Distribution License ("CDDL"), version 1.0.
# You may only use this file in accordance with the terms of version
# 1.0 of the CDDL.
#

# Copyright 2026 Dylan Katz

#
# Gate H observability smoke test: verify that the core gdi and provider igfx
# SDT probes are registered under the illumos sdt provider, that the bounded
# core/provider kstats are present, and optionally trace a command to prove
# that scalar SDT probes fire.
#
# Usage:
#   gate_h_dtrace.sh check gdi|igfx
#   gate_h_dtrace.sh trace gdi|igfx <command> [args...]
#

set -eu

DTRACE=${DTRACE:-/usr/sbin/dtrace}
KSTAT=${KSTAT:-/usr/bin/kstat}

usage()
{
	print -u2 "usage: $0 check gdi|igfx"
	print -u2 "       $0 trace gdi|igfx command [args...]"
	exit 2
}

check_probes()
{
	module=$1
	shift
	names=$("$DTRACE" -l -P sdt -m "$module" 2>/dev/null |
	    awk -v m="$module" '$3 == m { print $NF }') || {
		print -u2 "gate-h-dtrace: cannot list sdt probes for $module"
		return 1
	}
	for probe in "$@"; do
		if ! printf '%s\n' "$names" | grep -Fxq "$probe"; then
			print -u2 "gate-h-dtrace: missing sdt:$module probe $probe"
			return 1
		fi
	done
}

check_kstat()
{
	module=$1
	case "$module" in
	gdi)
		"$KSTAT" -p gdi:0:core >/dev/null 2>&1 || {
			print -u2 "gate-h-dtrace: missing gdi:0:core kstat"
			return 1
		}
		"$KSTAT" -p 'gdi:*:display_role' >/dev/null 2>&1 || {
			print -u2 "gate-h-dtrace: missing gdi display_role kstat"
			return 1
		}
		"$KSTAT" -p 'gdi:*:accel_role' >/dev/null 2>&1 || {
			print -u2 "gate-h-dtrace: missing gdi accel_role kstat"
			return 1
		}
		"$KSTAT" -p 'gdi:*:domain' >/dev/null 2>&1 || {
			print -u2 "gate-h-dtrace: missing gdi domain kstat"
			return 1
		}
		;;
	igfx)
		"$KSTAT" -p 'igfx:*:igfx' >/dev/null 2>&1 || {
			print -u2 "gate-h-dtrace: missing igfx provider kstat"
			return 1
		}
		;;
	esac
}

if [ "$#" -lt 2 ]; then
	usage
fi

mode=$1
module=$2
shift 2

case "$module" in
gdi|igfx)
	;;
*)
	usage
	;;
esac

case "$mode" in
check)
	check_kstat "$module"
	if [ "$module" = gdi ]; then
		check_probes gdi \
		    gdi-provider-register gdi-provider-state \
		    gdi-provider-withdraw gdi-role-reset gdi-role-wedged \
		    gdi-role-recovered gdi-role-suspend gdi-role-resume \
		    gdi-domain-register \
		    gdi-domain-withdraw gdi-bo-create gdi-bo-destroy \
		    gdi-bo-export gdi-bo-import gdi-bo-map gdi-bo-unmap \
		    gdi-vm-create gdi-vm-destroy gdi-vm-bind gdi-vm-unbind \
		    gdi-fence-create gdi-fence-signal gdi-fence-wait \
		    gdi-job-submit gdi-job-dispatch gdi-job-dependency \
		    gdi-job-complete gdi-job-cancel gdi-job-timeout \
		    gdi-queue-create gdi-queue-destroy gdi-display-commit \
		    gdi-display-present gdi-display-release \
		    gdi-display-event gdi-delegation-create \
		    gdi-delegation-revoke gdi-lease-create gdi-lease-revoke \
		    gdi-zone-denied gdi-object-quarantine \
		    gdi-object-release
	else
		check_probes igfx \
		    igfx-engine-fault igfx-engine-reset igfx-engine-wedge \
		    igfx-firmware-health igfx-display-restore
	fi
	print "gate-h-dtrace: ok $module probes kstats"
	;;
trace)
	if [ "$#" -eq 0 ]; then
		usage
	fi
	cmd="$*"
	"$DTRACE" -q -n \
	    "sdt:$module::${module}-* { n++; } END { exit(n > 0 ? 0 : 1); }" \
	    -c "$cmd"
	print "gate-h-dtrace: ok $module trace fired"
	;;
*)
	usage
	;;
esac
