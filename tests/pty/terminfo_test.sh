#!/usr/bin/env bash
set -eu

tput=$1
indexed=wsap_term-256color
direct=wsap_term-direct

expect_capability() {
    local term=$1 expected=$2 actual
    shift 2
    actual=$("$tput" -T "$term" "$@")
    if [[ $actual != "$expected" ]]; then
        printf '%s %s produced %q, expected %q\n' "$term" "$*" "$actual" "$expected" >&2
        exit 1
    fi
}

expect_capability "$indexed" 256 colors
expect_capability "$indexed" $'\e[38;5;196m' setaf 196
expect_capability "$indexed" $'\e[48;5;21m' setab 21
"$tput" -T "$indexed" Tc
expect_capability "$indexed" $'\e[38;2;255;0;0m' setrgbf 255 0 0
expect_capability "$indexed" $'\e[48;2;0;255;0m' setrgbb 0 255 0

# The ncurses RGB flag changes the argument of setaf and setab to packed RGB.
if "$tput" -T "$indexed" RGB 2>/dev/null; then
    echo "$indexed advertises RGB for indexed setaf and setab" >&2
    exit 1
fi
"$tput" -T "$direct" RGB
expect_capability "$direct" 16777216 colors
expect_capability "$direct" $'\e[38:2::255:0:0m' setaf 16711680
expect_capability "$direct" $'\e[48:2::0:255:0m' setab 65280
