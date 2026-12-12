# Xplora DE progress

## Done
### 1.1 Dev container + compositor skeleton (2026-12-12)
- Container `localhost/xplora-de-dev` (container/Containerfile, Arch, wlroots0.20 0.20.2 = latest upstream release, checked on gitlab.freedesktop.org). Run anything with `tests/dev.sh '<cmd>'` (rootless, --network=none, repo at /proj).
- `src/compositor/xde.c` started from wlroots 0.20.2 tinywl. Added: own focus tracking (works without keyboard), centered + cascaded placement, focus next window on unmap, Alt+left drag move, Alt+right drag resize, screencopy + xdg-output (grim works), headless outputs via XDE_HEADLESS_SIZE / XDE_HEADLESS_OUTPUTS (sets WLR_HEADLESS_OUTPUTS=0 so wlroots adds none of its own), log level ERROR unless XDE_DEBUG.
- Test control fifo `$XDE_CTL`: `cursor X Y`, `press N`/`release N` (0 left 1 right), `alt 0|1`, `focus T`, `close T`, `dump PATH` (win<TAB>title x y w h focused), `quit`.
- tests/lib.sh helpers, tests/t11-windows.sh 12/12 PASS, screenshot tests/out/t11.png checked by eye.
- Quick numbers: xde alone 12.1 MB PSS idle, 14.0 MB with 3 foot windows, 0 CPU ticks idle, 1 thread.

### 1.2 Benchmark vs IceWM + Xorg (2026-12-12)
- `bench/run.sh` (RUNS, IDLE, STEP, NOTE env; flock /tmp/xde-bench.lock so two never run at once) starts a fresh container per run and runs `bench/in.sh xde|icewm`, median goes to bench/results.tsv.
- Session = every desktop process (xde | Xorg + icewm-session + icewm, + icewmbg/icewmtray if they ever start). Clients (foot vs xterm) are not counted. Xorg runs as /usr/lib/Xorg directly with bench/xorg-dummy.conf via -configdir (Xorg.wrap refuses non console users).
- Startup: xde = until wayland socket; IceWM = Xorg start until _NET_SUPPORTING_WM_CHECK.
- Medians (3 runs, 60 s idle): xde 12.0 MB / 13.3 MB with 3 windows, 0 ticks, 1 thread, 6 ms. IceWM+Xorg 62.3 MB / 59.5 MB, 1 tick, 4 threads, 39 ms.
- Caveat: pixman headless has no GPU driver mapped; on real DRM + NVIDIA/Mesa the compositor will grow (Xorg dummy also has no GPU, so both sides are equally unfair). PSS of shared libs shifts to clients when windows open (why IceWM 3 windows < 0 windows).

### 1.3 Win11 decorations + 3 themes (2026-12-12)
- Code split: src/compositor/xde.h (structs), deco.c (title bar painter), theme.c (themes + inotify), xde.c.
- xdg-decoration: every client that supports it gets server side decorations (foot does; GTK 4 apps stay CSD, nothing drawn then).
- Title bar 32 px, caption buttons 46 px (min, max/restore, close with #c42b1c hover), 8 px rounded top corners with 1 px border, all AA, drawn on the CPU into a plain ARGB wlr_buffer only when width, focus, title, hover, press, maximize or theme change. Side and bottom borders are 1 px scene rects. Title text with fcft (Selawik shipped in data/fonts, OFL, added with FcConfigAppFontAddDir), ellipsis free clip before the buttons.
- Frame model: toplevel->scene_tree = frame root (title bar top left), xdg_tree child at (-geo.x, 32 - geo.y). dump now prints frame x y, content w h, focused ssd maximized minimized hover_btn.
- Behaviour: drag title moves, double click title maximizes/restores, maximized window restores only after a real 5 px drag (Win11), buttons act on release over the same button, 6 px invisible resize band outside SSD windows with resize cursors, minimize hides + focuses next (ctl restore T brings back until the bar exists), maximize fills the output (bar space reserved in 1.4).
- Themes data/themes/{win11-light,win11-dark,dark}.theme (palettes from Xplora main.c), chosen by `theme = NAME` in $XDG_CONFIG_HOME/xplora-de/xde.conf, live via inotify; names with / are sanitized, unknown falls back to win11-light. Desktop color comes from the theme.
- Tests: t13-deco.sh 15/15, t11 12/12. Screens tests/out/t13-{win11-light,win11-dark,dark,max}.png checked by eye.
- Bench: xde 15.9 MB idle / 14.9 MB with 3 windows (was 12.0 / 13.3), IceWM+Xorg 57.5 / 54.8. The +3.9 MB is harfbuzz (+glib/gobject it links), freetype, fontconfig: shared libs every GTK/Qt app maps too (PSS drops once windows open), IceWM uses Xft/freetype as well. Accepted for that reason. Biggest single item is the 3.6 MB headless swapchain in /dev/shm (same before).

### 1.4 Taskbar (2026-12-12)
- Compositor: wlr-layer-shell v4 (4 layer trees, exclusive zones, usable area per output,
  maximized windows refit), wlr-foreign-toplevel-management (title, app_id, activated,
  minimized, maximized; activate/minimize/maximize/close requests), spawns `xde-bar`
  (XDE_BAR env, `none` to skip) as a separate process so a bar crash never kills the session.
- Seat always advertises POINTER (headless had caps 0, clients never bound wl_pointer).
- `xde-bar` (src/bar/bar.c): plain wayland-client, pixman + fcft, 48 px, centered Start mark
  (own diamond X, not the Windows logo) + letter tiles per app_id, Win11 pills (accent when
  active, grey when open), click active = minimize, otherwise restore + activate; clock
  HH:MM over date via minute aligned timerfd; theme live via inotify. 1 thread, 0 idle ticks.
- common/paint + common/themefile shared by compositor and bar.
- Tests: t14-bar.sh 12/12, t11 12/12, t13 15/15 (maximize now 1280x(672-32)).
- Bench (median of 3): xde+bar PSS 19.9 MB idle / 18.7 MB with 3 windows, 0 ticks, 2 threads,
  28 ms to bar on screen. IceWM+Xorg 57.6 / 54.9 MB, 2 ticks, 4 threads, 37 ms.
  +4 MB vs 1.3 is the new bar process (its own fcft/fontconfig/libwayland-client copies of
  private dirty pages); accepted, still ~2.9x lighter than IceWM.

### 1.5 Start menu (2026-12-12)
- Lives inside the xde-bar process (no 3rd process). Opens as a 640x600 layer-shell surface
  (top layer, keyboard ON_DEMAND, 12 px above the bar). App list, surface and buffers are
  built on open and freed on close (malloc_trim), so it costs nothing while closed.
- .desktop scan per Desktop Entry spec: XDG_DATA_HOME then XDG_DATA_DIRS, subdir ids
  (sub/x.desktop -> sub-x.desktop), first id wins, Name[ll_CC]/Name[ll], NoDisplay/Hidden,
  OnlyShowIn/NotShowIn vs XDG_CURRENT_DESKTOP (default XploraDE), TryExec, Terminal.
- Pinned grid 6x4 from `pinned = a.desktop;b.desktop` in xde.conf, filled alphabetically.
  Search ranks name prefix > word prefix > substring > GenericName/Keywords/Exec, top 10.
- Keys: type to search, arrows, Enter launches, Esc clears then closes. Mouse hover/click.
  Closes on focus loss (click a window, the desktop, a taskbar app) or Start again.
- Launch: field codes stripped, double fork + setsid, /bin/sh -c, Terminal=true via $TERMINAL/foot.
- Compositor: keyboard focus for top/overlay layer surfaces, restored to the window on
  unmap or click; zwp_virtual_keyboard (wtype in tests); seat always advertises pointer +
  keyboard; children get SIGCHLD back to default (was SIG_IGN inherited by every app).
- Fixed paint_rrect AA bug with fractional radii (stray pixels at tile corners).
- Tests: t15-menu.sh 16/16, t11 12/12, t13 15/15, t14 12/12; screenshots of pinned, search,
  no results, keyboard selection, both dark themes checked by eye.
- Bench (median of 3): xde+bar 20.2 MB idle / 18.9 MB with 3 windows (+1.7% vs 1.4),
  0 ticks, 2 threads, 28 ms. IceWM+Xorg 60.8 / 58.3 MB, 1 tick, 4 threads, 38 ms.
- Debt: app icons are still letter tiles. Real icons need PNG + SVG decoding of the icon
  theme (plan: rasterize once into $XDG_RUNTIME_DIR cache); no key repeat in the search box.

### 2.1 Notifications (2026-12-12)
- org.freedesktop.Notifications (spec 1.3, verified at specifications.freedesktop.org/notification)
  served from the xde-bar process with sd-bus (libsystemd, no threads, fd in the bar poll loop).
  Methods Notify/GetCapabilities (actions, body)/CloseNotification/GetServerInformation,
  signals NotificationClosed (1 expired, 2 dismissed, 3 CloseNotification) and ActionInvoked.
- Toasts: one overlay layer surface bottom right (12 px margins, above the bar), 364 px wide,
  up to 3 stacked newest at the bottom, app tile + name, summary semibold, body wrapped to 3
  lines with ellipsis, up to 3 action buttons, close X, accent border for critical.
  -1 timeout = 5 s (critical never), 0 = never; replaces_id updates in place; hover pauses
  expiry (+2 s grace after leave); click on body sends "default" when offered.
  Surface exists only while toasts are visible; one timerfd for the nearest expiry.
- If no session bus or the name is taken, the bar just runs without notifications.
- Bug fixed during testing: surface size not reset on destroy, so the next toast never
  committed. Clears b.ptr_surf when menu/toast surfaces die.
- Tests: t21-notify.sh 14/14 (notify-send, gdbus, dbus-monitor); screenshots 3 themes OK.
- Bench now starts a session dbus-daemon for both sides, counted in neither.
  xde+bar 20.6 MB idle / 19.5 MB with 3 windows (+1.9% vs 1.5), 0 ticks, 2 threads, 29 ms.
  IceWM+Xorg 58.4 / 56.1 MB, 3 ticks, 4 threads, 41 ms (and IceWM has no notification
  daemon at all; a real IceWM session would add dunst or similar).

## Notes / problems
- Clicks land on a window's invisible CSD resize border, so test points must be well inside the visible area.

## Next
2.2 Volume + output switching via PipeWire/WirePlumber: speaker icon in the bar (right side,
before the clock), Win11 quick settings flyout with a volume slider and output picker,
OSD on volume keys. Prefer talking to PipeWire directly (libpipewire) only while the flyout
is open; idle path must stay 0 CPU and no extra threads (pw_thread_loop is a thread, so use
pw_loop fd inside the bar poll loop). Test with pipewire + wireplumber + null sinks in the
container.

## 2.2 Volume e saída de som (feito 2026-12-12)
- src/bar/audio.c: cliente libpipewire sem thread (fd do pw_loop no poll da barra). Volume vai no Route do device quando existe (como o WirePlumber faz), senão no Props do nó. Saída padrão via metadata "default" (default.configured.audio.sink). Escala cúbica na UI, igual wpctl.
- src/bar/qs.c: ícone de som na barra, flyout de configurações rápidas (mudo, slider, lista de saídas com rádio), OSD central que some em 1,5 s, roda do mouse no ícone ±2%.
- Compositor manda XF86AudioRaise/Lower/Mute pro fifo da barra. Novo comando ctl "scroll N".
- Teste t22-audio 16/16 com 2 null sinks. Todos os anteriores verdes. A barra sobrevive à morte do PipeWire.
- Bench (agora com pipewire+wireplumber nos dois lados, sem contar): Xplora DE 21082/20282 KB, 0 ticks, 2 threads, 29 ms. IceWM+Xorg 58150/55654, 2 ticks, 4 threads, 39 ms.
- Débito: sem reconexão ao PipeWire depois de restart; ícones de app ainda letras; sem repetição de tecla na busca.
- Próximo: 2.3 Bandeja (StatusNotifierItem + dbusmenu).

## 2.3 Bandeja (feito 2026-12-12)
- src/bar/tray.c: StatusNotifierWatcher (org.kde.StatusNotifierWatcher, nomes que KSNI, Qt, libappindicator e Electron usam) + host + cliente com.canonical.dbusmenu, tudo na mesma conexão sd-bus das notificações, sem thread. Spec conferida em freedesktop.org (StatusNotifierItem, Watcher, Icons em network byte order).
- Ícones: IconName procurado como PNG (IconThemePath, hicolor, Adwaita, breeze, pixmaps) via libpng (já carregada pelo freetype), IconPixmap como reserva, reduzido uma vez para 16 px. SVG puro cai na letra (débito).
- Itens Passive vão para o botão ^ (Mostrar ícones ocultos, igual Win11). Clique esquerdo = Activate (se falhar ou ItemIsMenu, abre o menu), direito = menu dbusmenu (AboutToShow + GetLayout), meio = SecondaryActivate, roda = Scroll. Submenus abrem no lugar. Separadores sobrando são limpos. Esc e perda de foco fecham.
- Testado com apps reais no container: CopyQ (Qt 6/KStatusNotifierItem) e nm-applet (GTK/libappindicator, Passive sem NetworkManager). t23-tray 16/16: Activate abre a janela do CopyQ, menu GTK do nm-applet, "Exit" via dbusmenu Event fecha o CopyQ de verdade e o item some. Todos os anteriores verdes.
- Bench: Xplora DE 21093/20345 KB, 0 ticks, 2 threads, 29 ms. IceWM+Xorg 58935/56984, 3 ticks, 4 threads, 40 ms.
- Débito: ícones SVG only; tooltip; ícone de overlay/atenção; nm-applet volta a testar ativo na 2.5 (NM falso).
- Próximo: 2.4 Multi monitor e hotplug.

## 2.4 Multi monitor e hotplug (feito 2026-12-12)
- Barra: uma barra por monitor (wl_output preso via registry, global_remove e layer "closed" desmontam), um processo só. Slots fixos (listeners guardam o endereço). A barra onde o ponteiro entra vira a ativa; menu Iniciar, configurações rápidas e menus da bandeja abrem nesse monitor (layer com output NULL = monitor do cursor).
- Compositor: listener de change do output layout recalcula todas as áreas úteis e traz para um monitor válido as janelas que ficaram fora (maximizada continua maximizada no destino). Monitor removido fecha as layer surfaces dele. Comandos de teste "output add WxH" e "output del NOME", dump com linhas output.
- Bug pego pelo teste: no fim da sessão o change do layout disparava depois do cursor destruído; listener removido antes.
- t24-multi 18/18 com 2 saídas headless: barra em cada uma, janela abre no monitor do cursor, maximizar no 2, Iniciar da barra 2 abre no 2, tirar o monitor 2 leva a janela maximizada pro 1, plugar 1920x1080 cria barra nova certa, tirar o 1 deixa tudo no 3. Todos os anteriores verdes.
- Bench (1 monitor): Xplora DE 21167/20339 KB, 0 ticks, 2 threads, 29 ms. IceWM+Xorg 59244/57338, 2 ticks, 4 threads, 40 ms.
- Débito: foreign-toplevel output_enter ainda manda todos os outputs; sem config de posição/escala dos monitores (vai pro app de Configurações na 3.3).
- Próximo: 2.5 Rede via NetworkManager (com NM falso).

## 2.5 Rede via NetworkManager (feito 2026-12-12)
- src/bar/net.c fala com o NM pelo barramento de sistema (sd-bus, mesma thread, só acorda com sinal). Lê dispositivos, WirelessEnabled, perfis salvos, conexões ativas, pontos de acesso (um por SSID, o mais forte).
- Configurações rápidas ganham a parte de rede em cima, igual Win11: chave do Wi-Fi, lista com força do sinal, cadeado e "Conectado", senha inline com botão Conectar (AddAndActivateConnection com wpa-psk), rede salva conecta direto (ActivateConnection), clique na conectada desconecta, VPN com chave liga/desliga. Ícone da barra mostra Wi-Fi, cabo ou sem rede.
- Teste t25-net.sh 17/17 com python-dbusmock (template networkmanager) num barramento de sistema privado; dbus-monitor confirma que a senha sai na chamada. Todos os testes antigos passam.
- Problemas achados: o mock não seta ActiveAccessPoint (agora cai no SpecificObject da conexão ativa), entrada de AP reaproveitada guardava "ativo" velho, cabeçalho VPN sobrepunha a lista, e o mock emite sinal a cada chamada, o que fazia a barra girar em loop (agora só conta interfaces do NM e de propriedades).
- Medição (mediana de 3): Xplora DE 21242 / 20435 KB, 0 ticks, 2 threads, barra em 28 ms. IceWM + Xorg 58520 / 56601 KB, 2 ticks, 4 threads, 39 ms. (bench sem barramento de sistema, rede desligada lá.)
- Próximo: 2.6 Backend do xdg-desktop-portal (screenshot e screencast via PipeWire).

## 2.6 Backend do xdg-desktop-portal (feito 2026-12-12)
- Novo binário xde-portal (src/portal/portal.c, libexec), nome org.freedesktop.impl.portal.desktop.xde, com xde.portal, xde-portals.conf e serviço D-Bus de ativação. Liga só quando um app pede e sai sozinho após 30 s sem uso, então a sessão parada não paga nada por ele. Uma thread só (wayland + sd-bus + loop do PipeWire no mesmo poll).
- Screenshot: wlr-screencopy de todas as telas, montadas na posição do layout, PNG em Imagens/Screenshots ("Captura de tela DATA.png"), devolve a uri.
- ScreenCast: CreateSession, SelectSources, Start, Session.Close. Stream de vídeo PipeWire (BGRx/BGRA, até 60 fps) que manda o primeiro quadro na hora e depois só quando a tela muda (copy_with_damage), então tela parada = 0 CPU. Cursor embutido ou escondido. Só monitores por enquanto (janela individual fica pra depois).
- Com 2 ou mais telas aparece um seletor estilo Win11 (cartão em cada tela, a de baixo do mouse fica com borda accent, clique escolhe, Esc cancela).
- Access: o frontend exige um impl de Access pro screenshot, então fiz um diálogo Win11 (Permitir / Negar, Enter/Esc).
- Testes contra o xdg-desktop-portal oficial no container, com um cliente que faz o papel do app (pega o fd via OpenPipeWireRemote e lê quadros com gst pipewiresrc): t26-portal.sh 10/10, t26b-pick.sh 5/5. Suíte inteira passa.
- Medição: sessão parada Xplora DE 21145 / 20326 KB, 0 ticks, 2 threads, 29 ms. IceWM + Xorg 59649 / 57797 KB, 2 ticks, 4 threads, 40 ms. xde-portal quando vivo: 4,7 MB PSS parado, 6,7 MB transmitindo.
- Pendente: escolher janela individual (source type WINDOW), restore_data/persist, teste com OBS/Chrome/Discord reais fica pra quando rodar na máquina.
- Próximo: 2.7 Atalhos estilo Windows.

## 2.7 Atalhos estilo Windows (feito 2026-12-12)
- Win sozinho (aperta e solta sem outra tecla) abre e fecha o Iniciar. Win+E abre o Xplora (XDE_FILES troca o comando). Win+D mostra a área de trabalho e devolve as janelas. Win+A abre as configurações rápidas. Alt+F4 fecha a janela focada. Removido o Alt+Esc antigo que matava o compositor.
- Win+Esquerda/Direita encaixam na metade da tela (área útil, sem a barra), cantos ficam retos e o cliente recebe tiled. Do outro lado volta pro tamanho flutuante. Win+Cima maximiza, Win+Baixo restaura (pro tamanho de antes do encaixe) e de novo minimiza.
- Alt+Tab estilo Win11: painel no meio da tela com um cartão por janela (tile do app com a mesma cor da barra + título com reticências), o escolhido com anel accent. Tab/Shift+Tab/setas andam, Esc cancela, soltar Alt escolhe, inclui minimizadas (restaura). Desenhado na CPU só enquanto está aberto, some sem deixar buffer.
- Teste t27-keys.sh 21/21 (wtype). Suíte inteira passa (t13 ajustado pra coluna nova do dump).
- Bug achado: o teclado virtual que segura o Alt pode sumir antes de soltar (agora conta como escolher). Win+D iterava a lista enquanto o foco reordenava (agora usa uma cópia).
- Medição: Xplora DE 20960 / 20235 KB, 0 ticks, 2 threads, 29 ms. IceWM + Xorg 59483 / 57562 KB, 2 ticks, 4 threads, 39 ms.
- Fase 2 completa. Próximo: 3.1 Tela de bloqueio (ext-session-lock-v1 + PAM, continua bloqueada se o shell crashar).

## 3.1 Tela de bloqueio (feito 2026-12-12)
- Compositor implementa ext-session-lock-v1 (src/compositor/lock.c). Ao bloquear, uma capa opaca cobre todas as telas acima de tudo, foco sai das janelas, teclado e clique só chegam nas superfícies do bloqueio. Segundo bloqueador é recusado.
- Se o bloqueador morrer sem desbloquear (crash, kill -9), a sessão CONTINUA bloqueada e o compositor relança XDE_LOCKER (padrão xde-lock) no máximo 1 vez por segundo. Crash da barra não afeta nada.
- Novo cliente xde-lock (src/lock/lock.c, sem toolkit): tela Win11 com relógio grande e data em português, qualquer tecla ou clique leva ao cartão de entrada (avatar, nome, campo Senha, botão seta), "A senha está incorreta", Esc volta. PAM pelo serviço xde-lock (data/pam/xde-lock, include system-auth), senha apagada com explicit_bzero. Win+L bloqueia. Telas plugadas durante o bloqueio ganham superfície.
- Container ganhou usuário tester (uid 1000, senha de teste) e /etc/pam.d/xde-lock.
- Teste t31-lock.sh 12/12 (tecla e clique não vazam, senha errada segue bloqueado, kill -9 do bloqueador segue bloqueado, relança, barra morta segue bloqueado, senha certa libera e janela recebe o teclado de volta). Suíte inteira passa.
- Bug achado: o shutdown abortava por listener do lock manager ainda ligado (removido no fim).
- Medição: Xplora DE 20687 / 19956 KB, 0 ticks, 2 threads, 29 ms. IceWM + Xorg 55138 / 53293 KB, 2 ticks, 4 threads, 39 ms. xde-lock só existe enquanto bloqueado.
- Próximo: 3.2 Bluetooth (BlueZ com agente de pareamento).

## 3.2 Bluetooth (feito 2026-12-12)
- src/bar/bt.c fala com o BlueZ na mesma conexão de sistema da rede (sem socket ou thread a mais). Lê adaptador e dispositivos via ObjectManager, Connected/Paired chegam pelo sinal e atualizam a linha direto (sem reler tudo, e o RSSI que muda o tempo todo durante a busca é ignorado).
- Configurações rápidas ganham a parte Bluetooth (entre rede e volume): chave liga/desliga (Adapter1.Powered), lista com pareados primeiro, "Conectado", "Pareado", "Conectando...", "Não foi possível conectar". Clique conecta, desconecta ou pareia; depois de parear marca Trusted e conecta, igual Win11. Busca (StartDiscovery) só enquanto o painel está aberto. Botão da barra mostra o símbolo do Bluetooth quando é o único item.
- Agente de pareamento próprio (org.bluez.Agent1 em /org/xde/btagent, KeyboardDisplay, RegisterAgent + RequestDefaultAgent, registra de novo se o bluetoothd reiniciar). Pedido do BlueZ abre o painel com um cartão embaixo do dispositivo: código pra confirmar, código pra digitar no aparelho, campo de PIN/passkey, ou Permitir/Negar. Resposta assíncrona, Esc rejeita (org.bluez.Error.Rejected), Cancel do BlueZ fecha. PIN apagado com explicit_bzero.
- Corrigido junto: a chave desligada com hover ficava escura (cor translúcida pintada sobre o anel).
- Teste t32-bt.sh 17/17 com python-dbusmock (template bluez5); o teste faz o papel do bluetoothd chamando o agente com busctl. Suíte inteira passa.
- Problema achado: o mock não atualiza Connected depois do Connect (só manda o sinal), o que mostrou que reler tudo a cada resposta era desperdício.
- Medição: Xplora DE 20906 / 20070 KB (+1%), 0 ticks, 2 threads, 28 ms. IceWM + Xorg 55179 / 53342 KB, 2 ticks, 4 threads, 40 ms.
- Pendente: teste com adaptador real fica pra quando rodar na máquina.
- Próximo: 3.3 App de Configurações próprio.

## 3.3 App de Configurações (feito 2026-12-12)
- xde-settings: janela xdg sem toolkit (pixman + fcft), páginas Tela, Bluetooth, Rede, Personalização, Som.
- Monitores via wlr-output-management (compositor src/compositor/outputs.c), salvo em ~/.config/xplora-de/outputs.conf e restaurado no hotplug/reinício.
- Papel de parede PNG/JPEG (src/common/image.c, wallpaper.c), escalado uma vez por saída, malloc_trim depois.
- Temas trocáveis pela app (grava xde.conf, inotify recarrega).
- t33-settings 17/17, suíte inteira verde. Settings ~10.6 MB PSS só enquanto aberta.
- Bench: xde 20909 / 20127 KB, 0 ticks, 2 threads, 29 ms. IceWM+Xorg 54895 / 53058 KB, 2 ticks, 4 threads, 40 ms.
- Dívidas: desligar monitor não persiste, Mica (blur do papel) ainda não, não testado em hardware real.
- Próximo: 3.4 tearing e VRR.

## 3.4 Tearing e VRR (feito 2026-12-12)
- Tela cheia de verdade (antes não existia): pedida antes ou depois do map, cobre a saída inteira acima da barra (fs_tree entre top e overlay), sem título, Win+setas ignoradas, volta ao tamanho salvo, segue mudanças de layout, sai se o monitor some.
- src/compositor/game.c: cada frame passa por game_output_frame. Tearing (wp_tearing_control_v1, hint async) só na janela em tela cheia, testado com wlr_output_test_state antes, cai pra vsync se o backend recusa. VRR liga só com jogo em tela cheia (vrr = fullscreen|always|off), se recusado lembra e não tenta de novo. Nada disso durante o bloqueio.
- xde.conf: tearing = on|off, vrr = fullscreen|always|off, recarrega ao vivo.
- tests/tools/gameclient.c (xde-gameclient, não instalado) imita um jogo SDL. t34-game 13/13, suíte inteira verde (t15 teve 1 falha intermitente em "bar idle", passou ao repetir).
- Bench: xde 20823 / 20183 KB, 0 ticks, 2 threads, 29 ms. IceWM+Xorg 54887 / 53140 KB, 1 tick, 4 threads, 39 ms.
- Limite: headless aceita tearing mas não VRR. Teste real na NVIDIA precisa do backend DRM numa TTY do host (fora do container), decisão do usuário.
- FASE 3 COMPLETA no container. Pendências gerais: Mica, persistir monitor desligado, XWayland sob demanda, teste em hardware real.
