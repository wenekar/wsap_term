#!/bin/sh
set -eu

self_dir=$(cd "$(dirname "$0")" && pwd -P)
src=${WSAP_TERMINFO_SRC:-$self_dir/../share/wsap_term/terminfo/wsap_term.terminfo}
dest=${WSAP_TERMINFO_DEST:-/usr/share/terminfo}
stale=${WSAP_TERMINFO_STALE-/etc/terminfo /usr/local/share/terminfo}

if [ ! -r "$src" ]; then
    echo "install-terminfo.sh: terminfo source not found: $src" >&2
    exit 1
fi
if ! command -v tic >/dev/null 2>&1; then
    echo "install-terminfo.sh: tic not found; install ncurses first" >&2
    exit 1
fi
if ! mkdir -p "$dest" 2>/dev/null || [ ! -w "$dest" ]; then
    echo "install-terminfo.sh: cannot write to $dest; run this script with sudo" >&2
    exit 1
fi

names=$(awk -F'[|,]' '/^[^# \t]/ { for (i = 1; i < NF; i++) if ($i !~ / /) print $i }' "$src")

# tic stores compiled entries under either a one-letter or hex-coded subdirectory.
remove_entries() {
    _re_dir=$1
    _re_removed=0
    for _re_name in $names; do
        for _re_entry in "$_re_dir"/*/"$_re_name"; do
            if [ -e "$_re_entry" ] || [ -L "$_re_entry" ]; then
                rm -f "$_re_entry"
                _re_removed=1
            fi
        done
    done
    return $((1 - _re_removed))
}

# Remove existing copies of our own entries before compiling: ncurses 5.7 tic
# (macOS) refuses to overwrite older aliases and warns "multiply defined", and
# ncurses 6.x warns on same-second recompiles.
remove_entries "$dest" || true
tic -x -o "$dest" "$src"
echo "Installed wsap_term terminfo to $dest"

# Copies in directories searched before dest shadow the installed entry.
if [ -n "$stale" ]; then
    src_base=$(basename "$src")
    for dir in $stale; do
        [ "$dir" != "$dest" ] && [ -d "$dir" ] || continue
        removed=0
        if remove_entries "$dir"; then
            removed=1
        fi
        if [ -e "$dir/$src_base" ] || [ -L "$dir/$src_base" ]; then
            rm -f "$dir/$src_base"
            removed=1
        fi
        if [ "$removed" -eq 1 ]; then
            echo "Removed old wsap_term terminfo from $dir"
        fi
    done
fi
