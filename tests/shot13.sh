source /proj/tests/lib.sh
xde_start
foot -T "Xplora DE ativa" -w 560x300 sleep 60 & wait_win "Xplora DE ativa"
foot -T "Janela inativa" -w 420x240 sleep 60 & wait_win "Janela inativa"
ctl focus "Xplora DE ativa"
IFS=$'\t' read _ _ X Y W H _ <<<"$(win "Xplora DE ativa")"
ctl cursor $((X+W-23)) $((Y+16))
for th in win11-light win11-dark dark; do echo "theme = $th" > $XDG_CONFIG_HOME/xplora-de/xde.conf; sleep 0.4; grim $OUT/t13-$th.png; done
dump
ctl quit
