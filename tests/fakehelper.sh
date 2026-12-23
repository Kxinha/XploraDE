#!/bin/bash
# polkit-agent-helper-1 stand in: argv[1] is the user, the cookie comes first on stdin.
read -r cookie
echo "$1 $cookie" >> /tmp/helper.log
[ -n "$FH_INFO" ] && echo "PAM_TEXT_INFO Swipe\\ your\\ finger"
echo "PAM_PROMPT_ECHO_OFF Password: "
read -r pw
sleep 0.2
if [ "$pw" = "certa ção" ]; then echo SUCCESS; exit 0; fi
echo FAILURE; exit 1
