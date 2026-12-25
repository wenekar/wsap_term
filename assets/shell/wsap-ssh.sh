# Runs ssh through wsap-ssh. The "function" keyword keeps an ssh alias from breaking the definition.
function ssh {
    if command -v wsap-ssh >/dev/null; then command wsap-ssh "$@"; else command ssh "$@"; fi
}
