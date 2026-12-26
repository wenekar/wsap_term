#!/bin/sh
# Tests wsap-ssh and its companion shell functions with a stub ssh binary.
# Uses no network and no terminal. Requires tic, infocmp, and tput.
# usage: wsap_ssh_test.sh WSAP_SSH [SHELL [ARG]]
# Set TMPDIR to choose the parent of the work directory.

wrapper=$1
shift
[ $# -gt 0 ] || set -- sh
runner=$*
tmp_base=${TMPDIR:-$(pwd)}
dir=$(mktemp -d "$tmp_base/wsap-ssh-test.XXXXXX") || exit 1
trap 'rm -rf "$dir"' EXIT
umask 022
failed=0

mkdir -p "$dir/bin" "$dir/db" "$dir/home" "$dir/no-tic" "$dir/root" "$dir/system" "$dir/runtime"
# BusyBox prints no path for "command -v", so search PATH explicitly.
for tool in sh mkdir rm cat tr; do
    for path in $(echo "$PATH" | tr : ' '); do
        [ -x "$path/$tool" ] && ln -s "$path/$tool" "$dir/no-tic/$tool" && break
    done
done
# An ncurses build that ignores ~/.terminfo for root compiles the entry and then
# fails to resolve it. This tic wrapper records the header line of its input file.
printf '#!/bin/sh\nfor file do :; done\n[ -r "$file" ] && { read -r line <"$file"; echo "$line" >"$DIR/header"; }\nexec %s "$@"\n' \
    "$(command -v tic)" >"$dir/root/tic"
printf '#!/bin/sh\nexit 3\n' >"$dir/root/tput"
chmod +x "$dir/root/tic" "$dir/root/tput"

# The stub logs each invocation on one line, answers -G from $CONFIG, and
# emulates the remote host behavior selected by $HOST_KIND.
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
case "$*" in *LocalCommand=*) ;; *) cat; exit "${STATUS:-0}" ;; esac
unset TERMINFO_DIRS
export TERMINFO="$DIR/system" HOME="$REMOTE"
for arg do command=$arg; done
[ "$(wc -c)" = 0 ] || exit 1
case $HOST_KIND in
    normal) echo wsap-ssh:connected; exec $LOGIN_SHELL -c "$command" ;;
    no-tic) echo wsap-ssh:connected; PATH=$DIR/no-tic; exec sh -c "$command" ;;
    root) echo wsap-ssh:connected; PATH=$DIR/root:$PATH; exec sh -c "$command" ;;
    forced) echo wsap-ssh:connected; echo MENU ;;
    echo) echo wsap-ssh:connected; printf 'Unknown command: %s\n' "$command"; exit 1 ;;
    refused) echo wsap-ssh:connected; echo "exec request failed on channel 0" >&2; exit 255 ;;
    shared) echo "Session open refused by peer" >&2; exit 255 ;;
    down) echo "ssh: connect to host box port 22: Connection refused" >&2; exit 255 ;;
    # Close stdout on sleep so the command substitution pipe closes immediately
    # when the INT trap kills the sleep process and exits 255.
    hang) echo wsap-ssh:connected; trap 'kill $pid 2>/dev/null; exit 255' INT; sleep 5 >/dev/null 2>&1 & pid=$!; : >"$DIR/hang-ready"; wait ;;
esac
EOF
chmod +x "$dir/bin/ssh"

# Include characters that login shells can mangle inside quoted remote commands.
cat >"$dir/entry" <<'EOF'
wsap_term-test|entry with special characters,
	am, colors#256, cols#80, clear=\E[H\E[2J, acsc=``aaffgg, bel=^G, cup=\E[%i%p1%d;%p2%dH,
	flash=\E[?5h$<100/>\E[?5l, fsl=\E\\, is2=\E[!p\E[?3;4l, kmous=\E[<,
	setaf=\E[%?%p1%{8}%<%t3%p1%d%e%p1%'x'%+%d%;m, tsl=\E]2;"it's \\ & ~ $HOME",
EOF
tic -x -o "$dir/db" "$dir/entry" 2>/dev/null || { echo "tic cannot compile the test entry" >&2; exit 1; }

unset TERMINFO_DIRS WSAP_SSH WSAP_SSH_TERM
export DIR="$dir" LOG="$dir/log" REMOTE="$dir/remote" TERMINFO="$dir/db"
export HOME="$dir/home" XDG_CACHE_HOME="$dir/cache" XDG_RUNTIME_DIR="$dir/runtime"
export PATH="$dir/bin:$PATH" LOGIN_SHELL=sh TERM=wsap_term-test CONFIG HOST_KIND STATUS
default_term=xterm-wsap-256color
interactive='user me
hostname 10.0.0.1
port 22
requesttty force
sessiontype default
stdinnull no'
main='[-o] [SendEnv=COLORTERM TERM_PROGRAM]'

# Restores a reachable host without the entry and clears the local cache.
reset() {
    rm -rf "$REMOTE" "$XDG_CACHE_HOME" "$dir/header" "$dir/hang-ready"
    mkdir "$REMOTE"
    CONFIG=$interactive HOST_KIND=normal STATUS=0 LOGIN_SHELL=sh
}

# Runs the wrapper and captures out, err, status, calls, setup (line 2), and last.
run() {
    : >"$LOG"
    out=$(printf 'input' | $runner "$wrapper" "$@" 2>"$dir/err")
    status=$?
    if [ -s "$dir/err" ]; then
        err=$(cat "$dir/err")
    else
        err=''
    fi
    calls=0 setup='' last=''
    while IFS= read -r _line; do
        calls=$((calls + 1))
        [ "$calls" = 2 ] && setup=$_line
        last=$_line
    done <"$LOG"
}

check() {
    [ "$2" = "$3" ] && return
    printf 'FAIL: %s\n  expected: %s\n  actual:   %s\n' "$1" "$2" "$3"
    failed=1
}

# Verifies that the wrapper invokes ssh directly with unchanged arguments after
# CALLS - 1 invocations of ssh -G.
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

check_session() {
    _term=${last#TERM=}
    if [ "$_term" != "$last" ]; then
        _term=${_term%% *}
    else
        _term=''
    fi
    check "$1: TERM" "$2" "$_term"
    check "$1: calls" "$3" "$calls"
    check "$1: status" "$4" "$status"
}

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
check_plain "-O" 1 -S /x -O check box
check_plain "-Q" 1 -Q cipher
check_plain "grouped -N" 1 -4AN box
check_plain "unknown option" 1 -z box
check_plain "option without its value" 1 box -p

for line in "requesttty false" "sessiontype none" "sessiontype subsystem" "stdinnull yes" \
    "forkafterauthentication yes" "setenv TERM=vt100"; do
    CONFIG="$interactive
$line"
    check_plain "$line" 2 box
done
CONFIG=
check_plain "ssh -G fails" 2 box
CONFIG="$interactive
requesttty auto"
check_plain "command without -t" 2 box uptime
check_plain "command after options" 2 -tp 22 box -v uptime
check_plain "no local terminal" 2 box
CONFIG="$interactive
requesttty true"
check_plain "-t without a local terminal" 2 -t box uptime
CONFIG="$interactive
requesttty auto
remotecommand uptime"
check_plain "RemoteCommand without a terminal" 2 box

expected_entry=$(infocmp -x wsap_term-test | sed 1,2d)
for shell in sh bash dash ksh zsh 'fish --no-config' tcsh csh; do
    command -v ${shell%% *} >/dev/null 2>&1 || continue
    reset
    LOGIN_SHELL=$shell
    run box
    check_session "first session, $shell" "$default_term" 3 0
    check "session arguments, $shell" "TERM=$default_term $main [box]" "$last"
    check "session streams, $shell" "input" "$out"
    check "installed entry, $shell" "$expected_entry" \
        "$(env -u TERMINFO HOME="$REMOTE" infocmp -x "$default_term" 2>&1 | sed 1,2d)"
    check "files on the host, $shell" "$REMOTE/.terminfo/x/$default_term" \
        "$(find "$REMOTE/.terminfo" -type f 2>/dev/null)"
done
LOGIN_SHELL=sh
check "system database of the host" "" "$(ls -A "$dir/system")"
check "status line" "wsap-ssh: installed the terminfo entry $default_term on me@10.0.0.1" "$err"
run box
check_session "second session" "$default_term" 2 0
check "no message for a known host" "" "$err"
check "cache mode" "-rw-------" \
    "$(ls -l "$XDG_CACHE_HOME/wsap_term/ssh/me@10.0.0.1:22" 2>/dev/null | cut -c1-10)"
STATUS=7
run box 'exit 7'
check_session "status of the session" "$default_term" 2 7
STATUS=0

for change in "port 2222" "user you" "hostname 10.0.0.2" "proxyjump bastion" "hostkeyalias other"; do
    CONFIG="$interactive
$change"
    run box
    check_session "cache key: $change" "$default_term" 3 0
    run box
    check_session "cache key: $change, again" "$default_term" 2 0
done

reset
run box
if [ -d "$XDG_CACHE_HOME/wsap_term/ssh" ]; then
    touch -t 202001010000 "$XDG_CACHE_HOME/wsap_term/ssh/"*
    : >"$XDG_CACHE_HOME/wsap_term/ssh/me@old:22"
    touch -t 202001010000 "$XDG_CACHE_HOME/wsap_term/ssh/me@old:22"
    run box
    check_session "expired answer" "$default_term" 3 0
    check "expired files" "me@10.0.0.1:22" "$(ls "$XDG_CACHE_HOME/wsap_term/ssh")"
else
    check "expired answer: cache directory" "$XDG_CACHE_HOME/wsap_term/ssh" "missing"
fi
sed 's/colors#256/colors#88/' "$dir/entry" >"$dir/entry2"
tic -x -o "$dir/db" "$dir/entry2" 2>/dev/null
run box
check_session "changed entry" "$default_term" 3 0
check "updated entry" 88 "$(env -u TERMINFO HOME="$REMOTE" tput -T "$default_term" colors 2>/dev/null)"

for kind in no-tic root forced echo refused; do
    reset
    HOST_KIND=$kind
    run box
    check_session "$kind host" xterm-256color 3 0
    check "$kind host: message" "wsap-ssh: me@10.0.0.1 does not resolve $default_term. TERM is xterm-256color." \
        "$(printf '%s\n' "$err" | tail -n 1)"
    run box
    check_session "$kind host, again" xterm-256color 2 0
    check "$kind host, again: message" "" "$err"
    if [ $kind = root ]; then
        check "first line of the entry" "$default_term|wsap_term," "$(cat "$dir/header" 2>/dev/null)"
    else
        check "$kind host: files" "" "$(ls -A "$REMOTE")"
    fi
done

reset
HOST_KIND=down
run box
check "failed connection: status" 255 "$status"
check "failed connection: calls" 2 "$calls"
check "failed connection: output" "ssh: connect to host box port 22: Connection refused" "$out$err"
check "failed connection: cache" "" "$(ls "$XDG_CACHE_HOME" 2>/dev/null)"

reset
run -tt -p 22 -- box
case $setup in
    *' [-tt] [-p] [22] [box] [-T] [sh -c '*) ;;
    *) check "setup with -- before the host" "options, host, -T, script" "$setup" ;;
esac
check "session with -- before the host" "TERM=$default_term $main [-tt] [-p] [22] [--] [box]" "$last"
reset
run -4 box -p 22 -tt -- 'a  b' '' '*' "it's" 'x
y'
case $setup in
    *' [-4] [box] [-p] [22] [-tt] [-T] [sh -c '*) ;;
    *) check "setup with options after the host" "options, host, options, -T, script" "$setup" ;;
esac
check "session with a command" "TERM=$default_term $main [-4] [box] [-p] [22] [-tt] [--] [a  b] [] [*] [it's] [x~y]" "$last"

has_substr() {
    case $1 in *"$2"*) echo 1 ;; *) echo 0 ;; esac
}

reset
run box
case $setup in *RemoteCommand=* | *-Snone*) _has=1 ;; *) _has=0 ;; esac
check "setup without RemoteCommand and master" 0 "$_has"
check "setup without port forwards" 1 "$(has_substr "$setup" "[ClearAllForwardings=yes]")"
check "limit for a silent host" 1 "$(has_substr "$setup" "[-oServerAliveCountMax=0]")"
reset
CONFIG="$interactive
controlpath $dir/runtime/none"
run box
check "no limit for a shared connection" 0 "$(has_substr "$setup" "ServerAlive")"
for line in "remotecommand uptime:-oRemoteCommand=none" "controlmaster true:-Snone" "controlmaster ask:-Snone" \
    "permitlocalcommand yes:-Snone"; do
    reset
    CONFIG="$interactive
${line%%:*}"
    run box
    check "setup for ${line%%:*}" 1 "$(has_substr "$setup" "[${line#*:}]")"
    check_session "${line%%:*}" "$default_term" 3 0
done

reset
WSAP_SSH_TERM=xterm-256color; export WSAP_SSH_TERM
run box
check_session "WSAP_SSH_TERM=xterm-256color" xterm-256color 2 0
WSAP_SSH_TERM=xterm-ghostty
run box
check_session "WSAP_SSH_TERM=xterm-ghostty" xterm-ghostty 3 0
WSAP_SSH_TERM=wsap_term-256color
run box
check_session "WSAP_SSH_TERM=wsap_term-256color" wsap_term-256color 3 0
check "entry name" "$REMOTE/.terminfo/w/wsap_term-256color" \
    "$(find "$REMOTE/.terminfo/w" -type f 2>/dev/null)"
printf 'xterm-wsap-test|entry with an xterm name,\n\tuse=wsap_term-test,\n' >"$dir/entry3"
tic -x -o "$dir/db" "$dir/entry3" 2>/dev/null
unset WSAP_SSH_TERM
reset
TERM=xterm-wsap-test
run box
check_session "names that start with xterm-wsap" "$default_term" 3 0
check "xterm-wsap installed entry" "$REMOTE/.terminfo/x/$default_term" \
    "$(find "$REMOTE/.terminfo" -type f 2>/dev/null)"
reset
TERM=xterm-wsap-missing
run box
check_session "no local xterm-wsap entry" xterm-256color 2 0
reset
TERM=wsap_term-missing
run box
check_session "no local wsap_term entry" xterm-256color 2 0
TERM=wsap_term-test
reset
out=$(env -u HOME -u XDG_CACHE_HOME $runner "$wrapper" box 2>&1 </dev/null)
check "without HOME" "0 wsap-ssh: installed the terminfo entry $default_term on me@10.0.0.1" "$? $out"
reset
out=$(env -u HOME -u XDG_CACHE_HOME $runner "$wrapper" box 2>&1 </dev/null)
check "without HOME, second run does not cache at /" "0 wsap-ssh: installed the terminfo entry $default_term on me@10.0.0.1" "$? $out"

reset
for n in 1 2 3 4; do $runner "$wrapper" box </dev/null >/dev/null 2>&1 & done
wait
run box
check_session "after concurrent first sessions" "$default_term" 2 0

# Shell functions must invoke wsap-ssh from PATH (even with an ssh alias) and
# fall back to plain ssh when wsap-ssh is absent from PATH.
mkdir "$dir/wrapper"
functions=$(cd "$(dirname "$wrapper")" && pwd)
ln -s "$functions/$(basename "$wrapper")" "$dir/wrapper/wsap-ssh"
printf '[ -z "$BASH_VERSION" ] || shopt -s expand_aliases\nalias ssh="ssh -4"\n. "$1"\nssh box "a  b"\n' >"$dir/rc.sh"
printf 'source $argv[1]\nssh -4 box "a  b"\n' >"$dir/rc.fish"
for shell in bash zsh fish; do
    file=$functions/wsap-ssh.sh rc=$dir/rc.sh option=
    [ $shell != fish ] || file=$functions/wsap-ssh.fish rc=$dir/rc.fish option=--no-config
    program=$(command -v $shell) && [ -f "$file" ] || continue
    # The second PATH omits any system-installed wsap-ssh binary.
    for path in "$dir/wrapper:$PATH" "$dir/bin:$dir/no-tic"; do
        reset
        : >"$LOG"
        PATH=$path "$program" $option "$rc" "$file" >/dev/null 2>&1 </dev/null
        calls=3 line="TERM=$default_term $main [-4] [box] [a  b]"
        [ "$path" = "$dir/wrapper:$PATH" ] || calls=1 line="TERM=$TERM [-4] [box] [a  b]"
        check "function, $shell: calls" $calls "$(wc -l <"$LOG" | tr -d ' ')"
        check "function, $shell: command" "$line" "$(tail -n 1 "$LOG")"
    done
done

if command -v bash >/dev/null; then
    reset
    : >"$LOG"
    out=$(bash -c 'ssh() { echo recursion; }; export -f ssh; bash "$0" box' "$wrapper" 2>/dev/null </dev/null)
    check "exported ssh function" "3|" "$(wc -l <"$LOG" | tr -d ' ')|$out"
fi

if command -v python3 >/dev/null; then
    reset
    HOST_KIND=shared
    CONFIG="$interactive
controlpath $dir/runtime/s"
    # Bind via a relative name so sun_path stays within the 108-byte UNIX limit.
    (cd "$dir/runtime" && python3 -c 'import socket; socket.socket(socket.AF_UNIX).bind("s")')
    run box
    check_session "refused command on a shared connection" xterm-256color 3 0
    reset
    HOST_KIND=hang
    : >"$LOG"
    status=$(python3 -c 'import os, signal, subprocess, sys, time
p = subprocess.Popen(
    sys.argv[1:],
    start_new_session=True,
    stdin=subprocess.DEVNULL,
    stdout=subprocess.DEVNULL,
    stderr=subprocess.DEVNULL,
)
ready = os.path.join(os.environ["DIR"], "hang-ready")
deadline = time.monotonic() + 5.0
while p.poll() is None and not os.path.exists(ready):
    if time.monotonic() >= deadline:
        break
    time.sleep(0.01)
if p.poll() is None:
    try:
        os.killpg(p.pid, signal.SIGINT)
    except ProcessLookupError:
        pass
print(p.wait())' $runner "$wrapper" box)
    check "Ctrl-C during the setup: status" -2 "$status"
    check "Ctrl-C during the setup: calls" 2 "$(wc -l <"$LOG" | tr -d ' ')"
fi

[ $failed = 0 ] && echo "wsap-ssh under $runner: all checks passed"
exit $failed
