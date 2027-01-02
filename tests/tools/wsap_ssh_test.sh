#!/bin/sh
# Tests wsap-ssh and its optional shell wrappers with a stub ssh binary.
# Uses no network and no terminal. Requires tic, infocmp, and tput.
# usage: wsap_ssh_test.sh WSAP_SSH [SHELL [ARG]]
# Set TMPDIR to choose the parent of the work directory.

wrapper=$1
shift
[ $# -gt 0 ] || set -- sh
runner=$*
tmp_base=${TMPDIR:-$(pwd)}
dir=$(mktemp -d "$tmp_base/wsap-ssh-test.XXXXXX") || exit 1
trap 'chmod -R u+w "$dir" 2>/dev/null; rm -rf "$dir"' EXIT
umask 022
failed=0

case $(uname -s) in
    Darwin) ti_sub=78 ti_sub_w=77 ;;
    *) ti_sub=x ti_sub_w=w ;;
esac

mkdir -p "$dir/bin" "$dir/db" "$dir/home" "$dir/no-tic" "$dir/no-b64" "$dir/no-dec" \
    "$dir/root" "$dir/system" "$dir/runtime" "$dir/ctl"

# Populate minimal tool directories for stripped remote host tests.
link_tool() {
    _dest=$1 _tool=$2
    for _p in $(printf '%s\n' "$PATH" | tr : ' '); do
        if [ -x "$_p/$_tool" ]; then
            ln -s "$_p/$_tool" "$_dest/$_tool"
            return 0
        fi
    done
    return 1
}

for tool in sh mkdir rm mv cp cat printf echo tr uname id getent cut base64; do
    link_tool "$dir/no-tic" "$tool" || true
done
for tool in sh mkdir rm mv cp cat printf echo tr uname id getent cut tput openssl python3 perl; do
    link_tool "$dir/no-b64" "$tool" || true
done
for tool in sh mkdir rm mv cp cat printf echo tr uname id getent cut; do
    link_tool "$dir/no-dec" "$tool" || true
done

# Emulates an ncurses build that refuses user-owned terminfo entries for root.
printf '#!/bin/sh\nexit 3\n' >"$dir/root/tput"
chmod +x "$dir/root/tput"

# Mock remote user login shell executed by the bootstrap via $SHELL.
# Records resolved TERM, COLORTERM, TERM_PROGRAM, TERMINFO, and invocation args.
cat >"$dir/bin/mock-shell" <<'EOF'
#!/bin/sh
printf 'TERM=%s\nCOLORTERM=%s\nTERM_PROGRAM=%s\nTERMINFO=%s\n' \
    "${TERM:-}" "${COLORTERM:-}" "${TERM_PROGRAM:-}" "${TERMINFO:-}" >"$REMOTE_ENV"
if [ "$1" = -c ]; then
    printf 'MODE=cmd\n' >>"$REMOTE_ENV"
    printf '%s' "$2" >"$REMOTE_CMD"
else
    printf 'MODE=login\nARGS=%s\n' "$*" >>"$REMOTE_ENV"
fi
cat
exit "${STATUS:-0}"
EOF
chmod +x "$dir/bin/mock-shell"

# The stub logs each invocation on one line, answers -G from $CONFIG, and
# executes the remote bootstrap command under $LOGIN_SHELL when present.
cat >"$dir/bin/ssh" <<'EOF'
#!/bin/sh
_nl='
'
case "$TERM$*" in
    *"$_nl"*)
        { printf 'TERM=%s' "$TERM"; for arg do printf ' [%s]' "$arg"; done; } | tr '\n' '~' >>"$LOG"
        echo >>"$LOG"
        ;;
    *)
        _line="TERM=$TERM"
        for arg do _line="$_line [$arg]"; done
        printf '%s\n' "$_line" >>"$LOG"
        ;;
esac
if [ "$1" = -G ]; then
    [ -n "$CONFIG" ] || exit 255
    printf '%s\n' "$CONFIG"
    exit
fi
last_arg=''
for arg do last_arg=$arg; done
case $last_arg in
    'exec sh -c '*)
        unset TERMINFO TERMINFO_DIRS COLORTERM TERM_PROGRAM XDG_RUNTIME_DIR
        export HOME="$REMOTE" SHELL="$DIR/bin/mock-shell" TMPDIR="$DIR/rtmp"
        case $HOST_KIND in
            normal) exec $LOGIN_SHELL -c "$last_arg" ;;
            no-tic) PATH=$DIR/no-tic exec sh -c "$last_arg" ;;
            no-b64) PATH=$DIR/no-b64 exec sh -c "$last_arg" ;;
            no-dec) PATH=$DIR/no-dec exec sh -c "$last_arg" ;;
            root) PATH=$DIR/root:$PATH exec sh -c "$last_arg" ;;
            ro-home)
                chmod 555 "$REMOTE"
                exec sh -c "$last_arg"
                ;;
            no-home)
                unset HOME
                exec sh -c "$last_arg"
                ;;
            forced)
                printf 'FORCED_TERM=%s\n' "$TERM" >"$REMOTE_ENV"
                cat
                exit "${STATUS:-0}"
                ;;
        esac
        ;;
    *)
        cat
        exit "${STATUS:-0}"
        ;;
esac
EOF
chmod +x "$dir/bin/ssh"

# Include special characters so compiled terminfo transfer is verified byte-for-byte.
cat >"$dir/entry" <<'EOF'
wsap_term-test|entry with special characters,
	am, colors#256, cols#80, clear=\E[H\E[2J, acsc=``aaffgg, bel=^G, cup=\E[%i%p1%d;%p2%dH,
	flash=\E[?5h$<100/>\E[?5l, fsl=\E\\, is2=\E[!p\E[?3;4l, kmous=\E[<,
	setaf=\E[%?%p1%{8}%<%t3%p1%d%e%p1%'x'%+%d%;m, tsl=\E]2;"it's \\ & ~ $HOME",
EOF
tic -x -o "$dir/db" "$dir/entry" 2>/dev/null || { echo "tic cannot compile the test entry" >&2; exit 1; }

unset TERMINFO_DIRS WSAP_SSH WSAP_SSH_TERM WSAP_SSH_SHARE WSAP_SSH_CONTROL_PERSIST WSAP_SSH_CTL_DIR WSAP_SSH_PATH
export DIR="$dir" LOG="$dir/log" REMOTE="$dir/remote" REMOTE_ENV="$dir/remote.env" REMOTE_CMD="$dir/remote.cmd"
export TERMINFO="$dir/db" HOME="$dir/home" XDG_RUNTIME_DIR="$dir/runtime"
export WSAP_SSH_CTL_DIR="$dir/ctl"
export COLORTERM=truecolor TERM_PROGRAM=wsap_term
export PATH="$dir/bin:$PATH" LOGIN_SHELL=sh TERM=wsap_term-test CONFIG HOST_KIND STATUS
default_term=xterm-wsap-256color
interactive='user me
hostname 10.0.0.1
port 22
requesttty force
sessiontype default
stdinnull no
controlmaster false'
ctl_opts="[-o] [ControlMaster=auto] [-o] [ControlPath=$dir/ctl/%C] [-o] [ControlPersist=60]"
send_opts='[-o] [SendEnv=COLORTERM TERM_PROGRAM]'

reset() {
    chmod -R u+w "$REMOTE" "$dir/rtmp" 2>/dev/null || true
    rm -rf "$REMOTE" "$dir/rtmp" "$REMOTE_ENV" "$REMOTE_CMD"
    mkdir -p "$REMOTE" "$dir/rtmp"
    CONFIG=$interactive HOST_KIND=normal STATUS=0 LOGIN_SHELL=sh
}

run() {
    : >"$LOG"
    rm -f "$REMOTE_ENV" "$REMOTE_CMD"
    out=$(printf 'input' | $runner "$wrapper" "$@" 2>"$dir/err")
    status=$?
    if [ -s "$dir/err" ]; then
        err=$(cat "$dir/err")
    else
        err=''
    fi
    calls=0 last=''
    while IFS= read -r _line; do
        calls=$((calls + 1))
        last=$_line
    done <"$LOG"
}

check() {
    [ "$2" = "$3" ] && return
    printf 'FAIL: %s\n  expected: %s\n  actual:   %s\n' "$1" "$2" "$3"
    failed=1
}

remote_val() {
    sed -n "s/^$1=//p" "$REMOTE_ENV" 2>/dev/null | head -n 1
}

has_substr() {
    case $1 in *"$2"*) echo 1 ;; *) echo 0 ;; esac
}

check_plain() {
    name=$1 expected=$2
    shift 2
    run "$@"
    line="TERM=$TERM"
    for arg do line="$line [$arg]"; done
    check "$name: calls" "$expected" "$calls"
    check "$name: command" "$line" "$last"
    [ "$1" = -G ] || check "$name: output" "input|" "$out|$err"
}

# --- Bypass cases ---
reset
WSAP_SSH=0; export WSAP_SSH
check_plain "WSAP_SSH=0" 1 box
unset WSAP_SSH
for name in dumb xterm-256color tmux-256color; do TERM=$name; check_plain "TERM=$name" 1 box; done
TERM=wsap_term-test
check_plain "no arguments" 1
for option in -N -G -V -s -n -f -Z; do
    check_plain "$option" 1 $option box
    check_plain "$option after the host" 1 box $option
done
check_plain "-W" 1 -W h:1 box
check_plain "-Q" 1 -Q cipher
check_plain "grouped -N" 1 -4AN box
check_plain "unknown option" 1 -z box
check_plain "option without its value" 1 box -p

for line in "sessiontype none" "sessiontype subsystem" "stdinnull yes" \
    "forkafterauthentication yes" "setenv TERM=vt100"; do
    CONFIG="$interactive
$line"
    check_plain "$line" 2 box
done
CONFIG=
check_plain "ssh -G fails" 2 box

# Non-TTY commands skip bootstrap; with WSAP_SSH_SHARE=0 they pass straight through,
# and with sharing enabled they reuse the ControlMaster socket.
WSAP_SSH_SHARE=0; export WSAP_SSH_SHARE
CONFIG="$interactive
requesttty false"
check_plain "requesttty false (no share)" 2 box
CONFIG="$interactive
requesttty auto"
check_plain "command without -t (no share)" 2 box uptime
check_plain "command after options (no share)" 2 -tp 22 box -v uptime
check_plain "no local terminal (no share)" 2 box
CONFIG="$interactive
requesttty true"
check_plain "-t without a local terminal (no share)" 2 -t box uptime
CONFIG="$interactive
requesttty auto
remotecommand uptime"
check_plain "RemoteCommand without a terminal (no share)" 2 box
unset WSAP_SSH_SHARE

reset
CONFIG="$interactive
requesttty auto"
run box uptime
check "non-TTY command with sharing: calls" 2 "$calls"
check "non-TTY command with sharing: args" "TERM=$TERM $ctl_opts [box] [uptime]" "$last"

# --- -O control commands ---
reset
run -O check box
check "-O without user ControlPath: calls" 2 "$calls"
check "-O without user ControlPath: args" "TERM=$TERM [-o] [ControlPath=$dir/ctl/%C] [-O] [check] [box]" "$last"

reset
CONFIG="$interactive
controlpath /tmp/custom"
run -S /tmp/custom -O check box
check "-O with user ControlPath: calls" 2 "$calls"
check "-O with user ControlPath: args" "TERM=$TERM [-S] [/tmp/custom] [-O] [check] [box]" "$last"

# --- Single-connection bootstrap across remote login shells ---
expected_entry=$(infocmp -x wsap_term-test | sed 1,2d)
for shell in sh bash dash ksh zsh 'fish --no-config' 'tcsh -f' 'csh -f'; do
    command -v ${shell%% *} >/dev/null 2>&1 || continue
    reset
    LOGIN_SHELL=$shell
    run box
    check "bootstrap ($shell): calls" 2 "$calls"
    check "bootstrap ($shell): status" 0 "$status"
    check "bootstrap ($shell): stderr" "" "$err"
    check "bootstrap ($shell): stdin/stdout" "input" "$out"
    check "bootstrap ($shell): outer TERM fallback" 1 "$(has_substr "$last" "TERM=xterm-256color ")"
    check "bootstrap ($shell): ControlMaster" 1 "$(has_substr "$last" "$ctl_opts")"
    check "bootstrap ($shell): remote TERM" "$default_term" "$(remote_val TERM)"
    check "bootstrap ($shell): remote COLORTERM" "truecolor" "$(remote_val COLORTERM)"
    check "bootstrap ($shell): remote TERM_PROGRAM" "wsap_term" "$(remote_val TERM_PROGRAM)"
    check "bootstrap ($shell): login mode" "login" "$(remote_val MODE)"
    check "bootstrap ($shell): installed entry" "$expected_entry" \
        "$(env -u TERMINFO HOME="$REMOTE" infocmp -x "$default_term" 2>&1 | sed 1,2d)"
    check "bootstrap ($shell): terminfo file" "$REMOTE/.terminfo/$ti_sub/$default_term" \
        "$(find "$REMOTE/.terminfo/$ti_sub" -type f 2>/dev/null)"
done
LOGIN_SHELL=sh

# Second login reuses the stamped entry; removing ~/.terminfo heals immediately.
reset
run box
stamp_before=$(cat "$REMOTE/.terminfo/.wsap-$default_term.sum" 2>/dev/null)
check "stamp written" 1 "$([ -n "$stamp_before" ] && echo 1 || echo 0)"
touch -t 202001010000 "$REMOTE/.terminfo/$ti_sub/$default_term"
run box
check "re-login keeps untouched entry" "$default_term" "$(remote_val TERM)"
rm -rf "$REMOTE/.terminfo"
run box
check "re-login heals wiped ~/.terminfo" "$default_term" "$(remote_val TERM)"
check "healed entry resolves" "$expected_entry" \
    "$(env -u TERMINFO HOME="$REMOTE" infocmp -x "$default_term" 2>&1 | sed 1,2d)"

# Updating local terminfo automatically replaces the remote copy on next login.
sed 's/colors#256/colors#88/' "$dir/entry" >"$dir/entry2"
tic -x -o "$dir/db" "$dir/entry2" 2>/dev/null
run box
check "updated entry colors" 88 "$(env -u TERMINFO HOME="$REMOTE" tput -T "$default_term" colors 2>/dev/null)"
tic -x -o "$dir/db" "$dir/entry" 2>/dev/null

# --- Exit status propagation ---
reset
STATUS=7
run box
check "exit status propagated" 7 "$status"
STATUS=0

# --- Remote commands with TTY and RemoteCommand in ssh config ---
reset
run -tt -p 22 -- box
check "options with -- before host: calls" 2 "$calls"
check "options with -- before host: remote TERM" "$default_term" "$(remote_val TERM)"
check "options with -- before host: args" 1 "$(has_substr "$last" "[-tt] [-p] [22] [--] [box] [exec sh -c ")"

reset
run -4 box -p 22 -tt -- 'a  b' '' '*' "it's" 'x
y'
check "remote cmd with specials: calls" 2 "$calls"
check "remote cmd with specials: mode" "cmd" "$(remote_val MODE)"
check "remote cmd with specials: TERM" "$default_term" "$(remote_val TERM)"
check "remote cmd with specials: COLORTERM" "truecolor" "$(remote_val COLORTERM)"
check "remote cmd with specials: exact text" "a  b  * it's x
y" "$(cat "$REMOTE_CMD")"

reset
CONFIG="$interactive
remotecommand tmux new -A"
run box
check "RemoteCommand with TTY: -o RemoteCommand=none" 1 "$(has_substr "$last" "[-o] [RemoteCommand=none]")"
check "RemoteCommand with TTY: mode" "cmd" "$(remote_val MODE)"
check "RemoteCommand with TTY: exact command" "tmux new -A" "$(cat "$REMOTE_CMD")"
check "RemoteCommand with TTY: TERM" "$default_term" "$(remote_val TERM)"

# --- Stripped / restricted remote hosts ---
reset
HOST_KIND=no-tic
run box
check "no-tic and no-tput host: TERM" "$default_term" "$(remote_val TERM)"
check "no-tic host: entry installed" "$expected_entry" \
    "$(env -u TERMINFO HOME="$REMOTE" infocmp -x "$default_term" 2>&1 | sed 1,2d)"

if command -v openssl >/dev/null 2>&1 || command -v python3 >/dev/null 2>&1 || command -v perl >/dev/null 2>&1; then
    reset
    HOST_KIND=no-b64
    run box
    check "no-base64 fallback decoder: TERM" "$default_term" "$(remote_val TERM)"
    check "no-base64 fallback decoder: entry installed" "$expected_entry" \
        "$(env -u TERMINFO HOME="$REMOTE" infocmp -x "$default_term" 2>&1 | sed 1,2d)"
fi

reset
HOST_KIND=no-dec
run box
check "no decoder at all: falls back to xterm-256color" xterm-256color "$(remote_val TERM)"
check "no decoder at all: COLORTERM still set" truecolor "$(remote_val COLORTERM)"

reset
HOST_KIND=root
run box
check "root host refusing ~/.terminfo: falls back to xterm-256color" xterm-256color "$(remote_val TERM)"
check "root host: TERMINFO unset on fallback" "" "$(remote_val TERMINFO)"

reset
HOST_KIND=ro-home
run box
check "read-only HOME: resolves TERM via temp TERMINFO" "$default_term" "$(remote_val TERM)"
check "read-only HOME: exports TERMINFO" 1 "$([ -n "$(remote_val TERMINFO)" ] && echo 1 || echo 0)"

reset
HOST_KIND=no-home
run box
check "unset HOME: resolves TERM via temp TERMINFO" "$default_term" "$(remote_val TERM)"
check "unset HOME: exports TERMINFO" 1 "$([ -n "$(remote_val TERMINFO)" ] && echo 1 || echo 0)"

reset
HOST_KIND=forced
run box
check "forced-command host receives universal TERM" xterm-256color "$(remote_val FORCED_TERM)"

# --- ControlMaster knobs and user config respect ---
reset
WSAP_SSH_SHARE=0; export WSAP_SSH_SHARE
run box
check "WSAP_SSH_SHARE=0 omits ControlMaster" 0 "$(has_substr "$last" "ControlMaster")"
unset WSAP_SSH_SHARE

reset
WSAP_SSH_CONTROL_PERSIST=5m; export WSAP_SSH_CONTROL_PERSIST
run box
check "WSAP_SSH_CONTROL_PERSIST=5m" 1 "$(has_substr "$last" "[ControlPersist=5m]")"
unset WSAP_SSH_CONTROL_PERSIST

for line in "controlmaster auto" "controlmaster true" "controlpath /tmp/user-ctl"; do
    reset
    CONFIG="$interactive
$line"
    run box
    check "user config ($line) prevents ControlMaster injection" 0 "$(has_substr "$last" "[ControlPath=$dir/ctl/%C]")"
done

# --- WSAP_SSH_TERM overrides and missing local entry ---
reset
WSAP_SSH_TERM=xterm-256color; export WSAP_SSH_TERM
run box
check "WSAP_SSH_TERM=xterm-256color: skips bootstrap" 0 "$(has_substr "$last" "exec sh -c ")"
check "WSAP_SSH_TERM=xterm-256color: sets TERM" "TERM=xterm-256color $ctl_opts $send_opts [box]" "$last"

WSAP_SSH_TERM=xterm-ghostty
reset
run box
check "WSAP_SSH_TERM=xterm-ghostty: remote TERM" xterm-ghostty "$(remote_val TERM)"

WSAP_SSH_TERM=wsap_term-256color
reset
run box
check "WSAP_SSH_TERM=wsap_term-256color: remote TERM" wsap_term-256color "$(remote_val TERM)"
check "WSAP_SSH_TERM=wsap_term-256color: subdir" "$REMOTE/.terminfo/$ti_sub_w/wsap_term-256color" \
    "$(find "$REMOTE/.terminfo/$ti_sub_w" -type f 2>/dev/null)"
unset WSAP_SSH_TERM

reset
TERM=xterm-wsap-missing
run box
check "missing local xterm-wsap entry: fallback TERM" "TERM=xterm-256color $ctl_opts $send_opts [box]" "$last"
TERM=wsap_term-test

# --- Concurrent first logins ---
reset
for n in 1 2 3 4; do $runner "$wrapper" box </dev/null >/dev/null 2>&1 & done
wait
run box
check "after concurrent first logins: TERM" "$default_term" "$(remote_val TERM)"
check "after concurrent first logins: entry" "$expected_entry" \
    "$(env -u TERMINFO HOME="$REMOTE" infocmp -x "$default_term" 2>&1 | sed 1,2d)"

# --- Optional shell wrappers prefer WSAP_SSH_PATH over stale PATH entries ---
mkdir -p "$dir/wrapper" "$dir/stale"
functions=$(cd "$(dirname "$wrapper")" && pwd)
ln -s "$functions/$(basename "$wrapper")" "$dir/wrapper/wsap-ssh"
printf '#!/bin/sh\necho STALE_CALLED >&2\nexit 99\n' >"$dir/stale/wsap-ssh"
chmod +x "$dir/stale/wsap-ssh"
printf '[ -z "$BASH_VERSION" ] || shopt -s expand_aliases\nalias ssh="ssh -4"\n. "$1"\nssh box\n' >"$dir/rc.sh"
printf 'source $argv[1]\nssh -4 box\n' >"$dir/rc.fish"
for shell in bash zsh fish; do
    file=$functions/wsap-ssh.sh rc=$dir/rc.sh option=
    [ "$shell" != fish ] || file=$functions/wsap-ssh.fish rc=$dir/rc.fish option=--no-config
    program=$(command -v "$shell" 2>/dev/null) && [ -f "$file" ] || continue

    # WSAP_SSH_PATH beats a stale wsap-ssh earlier in PATH.
    reset
    : >"$LOG"
    WSAP_SSH_PATH="$dir/wrapper/wsap-ssh" PATH="$dir/stale:$PATH" \
        "$program" $option "$rc" "$file" >/dev/null 2>&1 </dev/null
    check "wrapper ($shell) prefers WSAP_SSH_PATH" 2 "$(wc -l <"$LOG" | tr -d ' ')"
    check "wrapper ($shell) remote TERM" "$default_term" "$(remote_val TERM)"

    # Falls back to wsap-ssh on PATH when WSAP_SSH_PATH is unset.
    reset
    : >"$LOG"
    env -u WSAP_SSH_PATH PATH="$dir/wrapper:$PATH" \
        "$program" $option "$rc" "$file" >/dev/null 2>&1 </dev/null
    check "wrapper ($shell) PATH fallback: calls" 2 "$(wc -l <"$LOG" | tr -d ' ')"

    # Falls back to plain ssh when wsap-ssh is absent.
    reset
    : >"$LOG"
    env -u WSAP_SSH_PATH PATH="$dir/bin:$dir/no-tic" \
        "$program" $option "$rc" "$file" >/dev/null 2>&1 </dev/null
    check "wrapper ($shell) plain ssh fallback: calls" 1 "$(wc -l <"$LOG" | tr -d ' ')"
    check "wrapper ($shell) plain ssh fallback: cmd" "TERM=$TERM [-4] [box]" "$(tail -n 1 "$LOG")"
done

if command -v bash >/dev/null 2>&1; then
    reset
    : >"$LOG"
    out=$(bash -c 'ssh() { echo recursion; }; export -f ssh; bash "$0" box' "$wrapper" 2>/dev/null </dev/null)
    check "exported ssh function does not recurse" "2|" "$(wc -l <"$LOG" | tr -d ' ')|$out"
fi

[ $failed = 0 ] && echo "wsap-ssh under $runner: all checks passed"
exit $failed
