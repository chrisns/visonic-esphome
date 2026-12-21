#!/bin/bash
# The SHELL of make check's phases (mk/checkperf.mk): runs each recipe line as make would,
# with /bin/bash -c, and two additions.
#
# 1. A command that does not run make does not get make's job server. GNU make 3.81 hands its
#    job pipe to every child, and a child that makes it non-blocking (a child of an ESPHome
#    build did, while the host build compiled) stops the parallel make with "read jobs
#    pipe: Resource temporarily unavailable". So, unless the line runs make, the pipe's two
#    descriptors are closed and MAKEFLAGS loses its job server words before the command starts.
# 2. With CHECKPERF_LOG set, each line is logged: target, start, end, exit status, the first
#    120 characters. tools/checkperf/times.py sums the log per target.
#
#   SHELL = tools/checkperf/jobshell.sh $@        (make passes: <target> -c <command>)
target=$1
if [ "$target" = "-c" ]; then target="(shell)"; else shift; fi
[ "${1:-}" = "-c" ] || exec /bin/bash "$@"
command=$2
read_fd=""
if [[ "${MAKEFLAGS:-}" =~ --jobserver-fds=([0-9]+),([0-9]+) ]]; then
  read_fd=${BASH_REMATCH[1]}
  write_fd=${BASH_REMATCH[2]}
fi
# make by name or by path ($(MAKE) is the full path of the make that runs).
runs_make='(^|[[:space:];&|({/])make([[:space:];&|)]|$)'
if [ -n "$read_fd" ] && ! [[ "$command" =~ $runs_make ]]; then
  eval "exec ${read_fd}<&- ${write_fd}>&-"
  MAKEFLAGS=$(printf '%s' "$MAKEFLAGS" | sed -E 's/ ?--jobserver-fds=[0-9]+,[0-9]+//; s/(^| )-j( |$)/\1/')
  export MAKEFLAGS
fi
if [ -z "${CHECKPERF_LOG:-}" ]; then
  exec /bin/bash "$@"
fi
start=$(perl -MTime::HiRes=time -e 'printf "%.3f", time')
status=0
/bin/bash "$@" || status=$?
end=$(perl -MTime::HiRes=time -e 'printf "%.3f", time')
line=$(printf '%s' "$command" | tr '\n\t' '  ' | cut -c1-120)
printf '%s\t%s\t%s\t%s\t%s\n' "$target" "$start" "$end" "$status" "$line" >> "$CHECKPERF_LOG"
exit $status
