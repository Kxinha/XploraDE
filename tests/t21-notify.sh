# 2.1 notifications: org.freedesktop.Notifications in xde-bar, toasts, expiry, actions, signals.
source /proj/tests/lib.sh
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
dbus-monitor "type='signal',interface='org.freedesktop.Notifications'" > /tmp/sig.log 2>&1 &
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
for i in $(seq 30); do gdbus call -e -d org.freedesktop.Notifications -o /org/freedesktop/Notifications -m org.freedesktop.Notifications.GetServerInformation >/tmp/info 2>/dev/null && break; sleep 0.1; done
check "GetServerInformation ($(cat /tmp/info))" "grep -q \"'Xplora DE', 'Xplora', '0.1', '1.3'\" /tmp/info"
CAPS=$(gdbus call -e -d org.freedesktop.Notifications -o /org/freedesktop/Notifications -m org.freedesktop.Notifications.GetCapabilities)
check "capabilities actions+body ($CAPS)" "echo \"$CAPS\" | grep -q actions"
lay(){ dump | grep $'^layer\txde-notifications'; }
ID=$(notify-send -p -a Xplora "Cópia concluída" "3 arquivos copiados para Documentos")
sleep 0.4
IFS=$'\t' read _ _ L X Y W H M <<<"$(lay)"
check "toast bottom right above bar ($X,$Y ${W}x$H layer $L)" "[ $L = 3 ] && [ $X = 904 ] && [ $W = 364 ] && [ $((Y+H)) = 660 ] && [ $M = 1 ]"
grim $OUT/t21-one.png
ID2=$(notify-send -p -r $ID -a Xplora "Cópia concluída" "Substituída")
sleep 0.3
IFS=$'\t' read _ _ _ _ _ _ H2 _ <<<"$(lay)"
check "replaces_id keeps id ($ID -> $ID2) and one toast" "[ '$ID' = '$ID2' ] && [ $H2 = $H ]"
notify-send -a Steam -u critical "Download concluído" "Counter-Strike 2 está pronto para jogar. Este texto é bem comprido de propósito para testar a quebra de linha em três linhas e as reticências no final quando não cabe mais nada aqui dentro."
( notify-send -a Discord -A ok=Responder -A no=Ignorar "Mensagem de Ana" "Bora jogar hoje?" > /tmp/action 2>&1 & )
sleep 0.5
grim $OUT/t21-three.png
IFS=$'\t' read _ _ _ X Y W H _ <<<"$(lay)"
check "3 toasts stacked (h=$H)" "[ $H -gt 300 ]"
# newest (Discord, with buttons) is at the bottom; click "Responder"
ctl cursor $((X+16+60)) $((Y+H-16-16)); sleep 0.2; grim $OUT/t21-hover.png
ctl press 0; ctl release 0; sleep 0.5
check "action button emits ActionInvoked (notify-send got: $(cat /tmp/action))" "grep -q '^ok$' /tmp/action"
ctl cursor 100 100
check "ID $ID expired reason 1 after default 5 s" "sleep 5.5; grep -A2 NotificationClosed /tmp/sig.log | grep -q 'uint32 1\$'"
check "critical stays after 6 s" "[ -n \"\$(lay)\" ]"
gdbus call -e -d org.freedesktop.Notifications -o /org/freedesktop/Notifications -m org.freedesktop.Notifications.CloseNotification 2 >/dev/null; sleep 0.3
check "CloseNotification -> reason 3, surface gone" "grep -A2 NotificationClosed /tmp/sig.log | grep -q 'uint32 3\$' && [ -z \"\$(lay)\" ]"
notify-send -t 0 -a Teste "Fechar no X" "clique no X"; sleep 0.3
IFS=$'\t' read _ _ _ X Y W H _ <<<"$(lay)"
ctl cursor $((X+W-24)) $((Y+24)); ctl press 0; ctl release 0; sleep 0.3
check "close button -> reason 2" "grep -A2 NotificationClosed /tmp/sig.log | grep -q 'uint32 2\$' && [ -z \"\$(lay)\" ]"
notify-send -t 800 Curta "some sozinha"; sleep 0.3
ctl cursor $((X+100)) $((660-40)); sleep 1.5
check "hover holds the toast" "[ -n \"\$(lay)\" ]"
ctl cursor 100 100; sleep 2.6
check "leaves after hover ends" "[ -z \"\$(lay)\" ]"
for th in win11-dark dark; do echo "theme = $th" > $XDG_CONFIG_HOME/xplora-de/xde.conf; sleep 0.3
  ( notify-send -t 1500 -a Xplora -A a=Abrir "Tema $th" "Notificação de teste" &); sleep 0.6; grim $OUT/t21-$th.png; done
BP=$(pgrep -x xde-bar); sleep 2
check "bar threads still 1" "[ $(ls /proc/$BP/task | wc -l) = 1 ]"
T0=$(awk '{print $14+$15}' /proc/$BP/stat); sleep 3; T1=$(awk '{print $14+$15}' /proc/$BP/stat)
check "bar idle 0 ticks with bus connected" "[ $T0 = $T1 ]"
ctl quit
summary
