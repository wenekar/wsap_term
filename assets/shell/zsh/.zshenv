# Zsh reads this file first. Restoring ZDOTDIR here ensures zsh loads the
# user's startup files normally while interactive shells receive the ssh wrapper.
if [[ -n ${WSAP_ZDOTDIR+x} ]]; then
    export ZDOTDIR=$WSAP_ZDOTDIR
    unset WSAP_ZDOTDIR
else
    unset ZDOTDIR
fi
if [[ -o interactive && -r "${${(%):-%x}:A:h:h}/wsap-ssh.sh" ]]; then
    source "${${(%):-%x}:A:h:h}/wsap-ssh.sh"
fi
if [[ -r "${ZDOTDIR-$HOME}/.zshenv" && ! "${ZDOTDIR-$HOME}/.zshenv" -ef "${(%):-%x}" ]]; then
    source "${ZDOTDIR-$HOME}/.zshenv"
fi
