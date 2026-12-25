function ssh --wraps ssh --description 'ssh with wsap_term terminfo setup'
    if command -q wsap-ssh
        command wsap-ssh $argv
    else
        command ssh $argv
    end
end
