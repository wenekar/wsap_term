# Optional wrapper that routes ssh through wsap-ssh. The "function" keyword
# keeps an ssh alias from breaking the definition.
function ssh {
    if [ -n "${WSAP_SSH_PATH:-}" ] && [ -x "$WSAP_SSH_PATH" ]; then
        "$WSAP_SSH_PATH" "$@"
    elif command -v wsap-ssh >/dev/null; then
        command wsap-ssh "$@"
    else
        command ssh "$@"
    fi
}
