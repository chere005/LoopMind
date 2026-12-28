#!/bin/sh
# shellcheck shell=sh
# Quiet time: a short, machine-wide pause for ONE test that measures time.
#
#   quiet-time.sh run [--hold N] <name> -- <command...>   run a timing test in quiet time
#   quiet-time.sh begin <pid> <name>   the same for a test inside a bigger process: <pid> holds it
#   quiet-time.sh end <pid>            and gives it back
#   quiet-time.sh yield [who]          a heavy job, before its next piece of work: wait while a test has quiet time
#   quiet-time.sh busy                 say how busy the machine is; exit 1 when that is over the limit
#
# Exit 77 from `run` and `begin` means SKIPPED: the machine stayed too busy to judge a time limit. The reason and the
# measured load are on stdout. Report it as a skip (CTest SKIP_RETURN_CODE 77, or the framework's own), never as a pass.
#
# WHY. A test that measures time fails at random when other projects load the machine, and a release stops for it. The
# heavy-build lock makes heavy builds take turns, but a build that holds it may run for half an hour, and workers that
# never take it run beside everything.
#
# HOW. The test takes a marker at a fixed per-user path. Heavy jobs look for it before their next piece of work and wait
# (`yield` here, heavy_lock and heavy_yield in heavy-lock.sh, yieldToQuiet in quiet-time.cjs). Nothing is stopped,
# signalled or killed: what is already running finishes its piece. So the test waits, for a bounded time, until the
# machine really is quiet, and is skipped if it never is.
#
# LOAD is the share of all cores busy over one second, now. The load average is printed too but not judged: it is a
# one-minute memory, still high long after the machine went quiet.
#
# IT CANNOT HANG ANYTHING. Every wait is bounded, and the marker carries the time it runs out: past that, or once its
# holder is gone, everyone ignores it and the next test clears it.
#
# NO DEADLOCK WITH THE HEAVY LOCK. Quiet time never waits for that lock, so a timing test inside a script that holds it
# just runs, and a script never waits for a marker held by itself or by a process that started it. Nested quiet time
# joins the outer one.
#
# A FAILED TEST is run again, once, only when the machine got busy while it ran and quiet time can be had again. No limit
# is loosened and a failure is never turned into a skip.
#
# The origin is AgentSuite tools/quiet-time.sh; projects carry exact copies (tools/check-quiet-copies.py compares them).
# tests/test_quiet_time.py has the proofs.
#
# Settings, for a machine or a proof; a test does not set them:
#   MIND_QUIET_LOCK    the marker's path
#   MIND_QUIET_LIMIT   percent of all cores that may be busy (50)
#   MIND_QUIET_TURN    seconds to wait for another timing test to finish (120)
#   MIND_QUIET_SETTLE  seconds to wait for the machine to go quiet (60; 5 for the next 5 minutes after it did not)
#   MIND_QUIET_HOLD    seconds one test may hold it (120, at most 600)
#   MIND_QUIET_YIELD   seconds one yield may wait (180)
#   MIND_QUIET_BUSY    a file holding the percent to believe instead of measuring: for proofs only

_q_uid=$(id -u 2>/dev/null) || _q_uid=0
case "$(uname -s 2>/dev/null)" in
  MINGW*|MSYS*|CYGWIN*) _q_win=1; _q_mark="/tmp/mind-quiet.lock" ;;  # the temporary folder is the user's own there
  *) _q_win=0; _q_mark="/tmp/mind-quiet-$_q_uid.lock" ;;
esac
QUIET_MARK="${MIND_QUIET_LOCK:-$_q_mark}"
_q_limit="${MIND_QUIET_LIMIT:-50}"
_q_hold="${MIND_QUIET_HOLD:-120}"
_q_tab=$(printf '\t')
_q_mine=""

_q_now() { date +%s; }

# Percent of all cores busy over one second, rounded down; empty when the system will not say.
_q_measure() {
  if [ -n "${MIND_QUIET_BUSY:-}" ]; then cat "$MIND_QUIET_BUSY" 2>/dev/null; return; fi
  if [ -r /proc/stat ]; then  # Linux, and Git Bash on Windows
    _q_s1=$(head -1 /proc/stat); sleep 1; _q_s2=$(head -1 /proc/stat)
    printf '%s\n%s\n' "$_q_s1" "$_q_s2" | awk '
      { t = 0; for (i = 2; i <= NF && i <= 9; i++) t += $i; idle = $5 + $6; if (NR == 1) { t1 = t; i1 = idle } }
      END { if (t > t1) printf "%d\n", 100 * (1 - (idle - i1) / (t - t1)) }'
    return
  fi
  LC_ALL=C top -l 2 -n 0 -s 1 2>/dev/null | awk '/^CPU usage/ { for (i = 2; i <= NF; i++) if ($i == "idle" || $i == "idle,") v = $(i - 1) }
    END { if (v != "") { sub(/%/, "", v); printf "%d\n", 100 - v } }'
}
_q_cores() { getconf _NPROCESSORS_ONLN 2>/dev/null || echo "${NUMBER_OF_PROCESSORS:-1}"; }
_q_average() {
  if [ -r /proc/loadavg ]; then cut -d' ' -f1 /proc/loadavg
  else LC_ALL=C uptime 2>/dev/null | sed 's/.*averages*: *//; s/[, ].*//'; fi
}
# Measure, and say it: sets _q_pct and _q_said.
_q_look() {
  _q_pct=$(_q_measure)
  case "$_q_pct" in ''|*[!0-9]*) _q_pct=""; _q_said="the load could not be measured"; return ;; esac
  _q_said=$(awk -v p="$_q_pct" -v c="$(_q_cores)" -v l="$_q_limit" -v a="$(_q_average)" \
    'BEGIN { printf "%.1f of %d cores busy (limit %.1f), load average %s", p * c / 100, c, l * c / 100, a }')
}
_q_calm() { [ -z "$_q_pct" ] || [ "$_q_pct" -le "$_q_limit" ]; }

# When pid $1 started, "-" when unknown. One zone and locale, so two sessions read the same words.
_q_start() {
  _q_st=""
  if [ "$_q_win" = 0 ]; then _q_st=$(LC_ALL=C TZ=UTC0 ps -o lstart= -p "$1" 2>/dev/null | sed 's/  */ /g; s/^ //; s/ $//'); fi
  printf '%s\n' "${_q_st:--}"
}
# Is pid $1 still the process that started at $2? A Windows program's pid is not one Git Bash knows, so both are asked.
_q_alive() {
  if [ "$_q_win" = 1 ]; then
    kill -0 "$1" 2>/dev/null && return 0
    tasklist //NH //FI "PID eq $1" 2>/dev/null | grep -q "[[:space:]]$1[[:space:]]"
    return
  fi
  case "$(ps -o stat= -p "$1" 2>/dev/null)" in ''|*Z*) return 1 ;; esac
  [ "$2" = - ] || [ "$(_q_start "$1")" = "$2" ]
}
# Is pid $1 the process $2, or one that started it? A holder names itself to what it starts in MIND_QUIET_IN, since a
# Windows program's parents cannot be followed from here.
_q_above() {
  [ "${MIND_QUIET_IN:-}" = "$1" ] && return 0
  _q_p=$2
  while :; do
    [ "$_q_p" = "$1" ] && return 0
    if [ "$_q_win" = 1 ]; then _q_p=$(cat "/proc/$_q_p/ppid" 2>/dev/null)
    else _q_p=$(ps -o ppid= -p "$_q_p" 2>/dev/null | tr -d ' '); fi
    case "$_q_p" in ''|0|1) return 1 ;; esac
  done
}

# The marker is one file with one line: pid, its start, when it runs out, the test's name.
_q_read() {
  _q_line=$(cat "$QUIET_MARK" 2>/dev/null) || _q_line=""
  [ -n "$_q_line" ] || return 1
  IFS="$_q_tab" read -r _q_opid _q_ostart _q_oend _q_oname <<EOT
$_q_line
EOT
  case "$_q_opid$_q_oend" in ''|*[!0-9]*) _q_opid=0; _q_oend=0 ;; esac
}
# Does somebody hold quiet time now? Out of time or gone means nobody does.
_q_held() { _q_read && [ "$(_q_now)" -lt "$_q_oend" ] && _q_alive "$_q_opid" "$_q_ostart"; }

# Take the marker: written whole beside it, then linked in, which fails if one is there. So there is never half a marker.
_q_take() {
  _q_new="$1$_q_tab$(_q_start "$1")$_q_tab$(($(_q_now) + $3))$_q_tab$2"
  printf '%s\n' "$_q_new" >"$QUIET_MARK.$$" 2>/dev/null || return 2
  if ln "$QUIET_MARK.$$" "$QUIET_MARK" 2>/dev/null; then _q_rc=0; else _q_rc=1; fi
  rm -f "$QUIET_MARK.$$"
  [ "$_q_rc" = 0 ] && _q_mine=$_q_new
  return "$_q_rc"
}
# Clear a marker nobody holds. Check-then-remove, so it is done under a momentary second lock, and only the very line
# that was judged goes. A clearer that died there is tidied after ten seconds.
_q_clear() {
  if mkdir "$QUIET_MARK.clear" 2>/dev/null; then
    [ "$(cat "$QUIET_MARK" 2>/dev/null)" = "$1" ] && rm -f "$QUIET_MARK"
    rmdir "$QUIET_MARK.clear" 2>/dev/null
    _q_stuck=0
  else
    _q_stuck=$((${_q_stuck:-0} + 1))
    if [ "$_q_stuck" -ge 10 ]; then rmdir "$QUIET_MARK.clear" 2>/dev/null; _q_stuck=0; fi
    sleep 1
  fi
  return 0
}
_q_drop() { [ -z "$1" ] || [ "$(cat "$QUIET_MARK" 2>/dev/null)" != "$1" ] || rm -f "$QUIET_MARK"; }

# quiet_begin <pid> <name>: 0 with quiet time (or inside somebody's own), 77 to skip.
quiet_begin() {
  _q_name=$(printf '%s' "$2" | tr '\t\n' '  ')
  _q_settle="${MIND_QUIET_SETTLE:-60}"
  _q_t0=$(_q_now)
  while :; do
    if _q_read; then
      if _q_held; then
        if _q_above "$_q_opid" "$1"; then _q_mine=""; return 0; fi
        if [ $(($(_q_now) - _q_t0)) -ge "${MIND_QUIET_TURN:-120}" ]; then
          echo "SKIPPED $_q_name: another timing test ($_q_oname) kept quiet time for $(($(_q_now) - _q_t0)) s"
          return 77
        fi
        sleep 1; continue
      fi
      _q_clear "$_q_line"; continue
    fi
    # The marker must outlast the settling; it is set again for the test itself.
    _q_take "$1" "$_q_name" $((_q_settle + 30)); case $? in
      0) break ;;
      2) echo "quiet time: cannot write $QUIET_MARK, so $_q_name runs without a pause" >&2; _q_mine=""; break ;;
    esac
  done
  # Refused a moment ago, by a load that does not wait for anyone: do not hold everybody up for a minute per test.
  _q_last=$(cat "$QUIET_MARK.busy" 2>/dev/null)
  case "$_q_last" in ''|*[!0-9]*) ;; *) if [ $(($(_q_now) - _q_last)) -lt 300 ] && [ "$_q_settle" -gt 5 ]; then _q_settle=5; fi ;; esac
  _q_t0=$(_q_now)
  while :; do
    _q_look
    _q_calm && break
    if [ $(($(_q_now) - _q_t0)) -ge "$_q_settle" ]; then
      _q_drop "$_q_mine"; _q_mine=""
      _q_now >"$QUIET_MARK.busy" 2>/dev/null
      echo "SKIPPED $_q_name: the machine is under heavy load, $_q_said; waited $(($(_q_now) - _q_t0)) s"
      return 77
    fi
    [ -n "${MIND_QUIET_BUSY:-}" ] && sleep 1
  done
  rm -f "$QUIET_MARK.busy"
  if [ -n "$_q_mine" ]; then  # start the test's own time now; replaced in one step, by its holder only
    [ "$_q_hold" -le 600 ] || _q_hold=600
    _q_new="$1$_q_tab$(_q_start "$1")$_q_tab$(($(_q_now) + _q_hold))$_q_tab$_q_name"
    if [ "$(cat "$QUIET_MARK" 2>/dev/null)" = "$_q_mine" ] && printf '%s\n' "$_q_new" >"$QUIET_MARK.$$"; then
      mv -f "$QUIET_MARK.$$" "$QUIET_MARK" && _q_mine=$_q_new
    fi
  fi
  echo "quiet time for $_q_name: $_q_said" >&2
  return 0
}

# quiet_end <pid>: give it back, if that process holds it.
quiet_end() {
  if _q_read && [ "$_q_opid" = "$1" ]; then _q_drop "$_q_line"; fi
  _q_mine=""
  return 0
}

# quiet_yield [who]: wait while somebody else's timing test has quiet time.
quiet_yield() {
  [ -e "$QUIET_MARK" ] || return 0
  _q_t0=$(_q_now); _q_told=0
  while _q_held; do
    _q_above "$_q_opid" $$ && return 0
    [ $(($(_q_now) - _q_t0)) -lt "${MIND_QUIET_YIELD:-180}" ] || return 0
    if [ "$_q_told" = 0 ]; then echo "${1:-this job}: waiting for a timing test to finish ($_q_oname)" >&2; _q_told=1; fi
    sleep 1
  done
  return 0
}

quiet_run() {
  if [ "$1" = --hold ]; then _q_hold=$2; shift 2; fi
  _q_title=$1; shift
  [ "$1" = -- ] && shift
  [ $# -gt 0 ] || { echo "quiet-time.sh run: no command" >&2; return 2; }
  trap '_q_drop "$_q_mine"' EXIT
  trap 'exit 130' INT
  trap 'exit 143' TERM
  _q_again=0
  while :; do
    quiet_begin $$ "$_q_title"; _q_got=$?
    if [ "$_q_got" = 77 ]; then
      [ "$_q_again" = 0 ] && return 77
      echo "$_q_title failed and could not be run again: the failure stands" >&2
      return "$_q_code"
    fi
    if [ -n "$_q_mine" ]; then MIND_QUIET_IN=$$ "$@"; else "$@"; fi
    _q_code=$?
    [ "$_q_code" = 0 ] || [ "$_q_code" = 77 ] || _q_look
    _q_drop "$_q_mine"; _q_mine=""
    if [ "$_q_code" = 0 ] || [ "$_q_code" = 77 ] || [ "$_q_again" = 1 ] || _q_calm; then return "$_q_code"; fi
    echo "$_q_title failed (exit $_q_code), but the machine got busy while it ran: $_q_said. Running it once more" >&2
    _q_again=1
  done
}

case "${1:-}" in
  run) shift; quiet_run "$@"; exit $? ;;
  begin) [ $# = 3 ] || { echo "usage: quiet-time.sh begin <pid> <name>" >&2; exit 2; }; quiet_begin "$2" "$3"; exit $? ;;
  end) [ $# = 2 ] || { echo "usage: quiet-time.sh end <pid>" >&2; exit 2; }; quiet_end "$2"; exit 0 ;;
  yield) shift; quiet_yield "$@"; exit 0 ;;
  busy) _q_look; echo "$_q_said"; _q_calm; exit $? ;;
  *) sed -n '3,14p' "$0" | sed 's/^# \{0,1\}//'; exit 2 ;;
esac
