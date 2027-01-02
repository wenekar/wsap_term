# Optional wrapper that routes ssh through wsap-ssh.
function ssh --wraps ssh --description 'ssh with wsap_term terminfo setup'
    if set -q WSAP_SSH_PATH; and test -x "$WSAP_SSH_PATH"
        "$WSAP_SSH_PATH" $argv
    else if command -q wsap-ssh
        command wsap-ssh $argv
    else
        command ssh $argv
    end
end
