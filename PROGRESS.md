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

## FASE 4: instalável, removível, login próprio
Meta do usuário (2026-12-12): operar 100% com tela de login própria estilo Win11, sem conflito com KDE, instalável/removível como pacote, e PESAR MENOS QUE IceWM (senão o projeto morre). Bench obrigatório a cada etapa.

## 4.1 Sessão + pacote (feito 2026-12-12)
- data/session/xplora-de.desktop em /usr/share/wayland-sessions (aparece no SDDM), DesktopNames=XploraDE.
- /usr/bin/xplora-de-session: exporta XDG_CURRENT_DESKTOP/SESSION_DESKTOP=XploraDE, SESSION_TYPE=wayland, sobe dbus-run-session se for TTY pura, roda `xde -s dbus-update-activation-environment --systemd ...` e ao sair faz `systemctl --user unset-environment` pra próxima sessão Plasma ficar limpa.
- Sem conflito com KDE: xde-settings.desktop OnlyShowIn=XploraDE; xde.portal UseIn=XploraDE; portals conf renomeado para xplorade-portals.conf (xdg-desktop-portal procura <desktop minúsculo>-portals.conf). Nada em /etc/xdg/autostart, nada global.
- packaging/PKGBUILD (fonte = o repo, !debug, backup pam). t41-package.sh (rodar como root no container): 14/14, inclui pacman -U, sessão sobe xde+bar com env certo, pacman -R deixa /usr e /etc idênticos.
- Próximo 4.2: greeter próprio estilo Win11. Plano: xde-greeter para greetd (roda dentro do próprio xde em modo kiosk), pacote separado opcional xplora-de-greeter; trocar SDDM→greetd é decisão do usuário (SDDM é do KDE). Sem isso o login fica pelo SDDM.

## 4.2 Tela de login própria (feito 2026-12-12)
- `xde -g`: modo greeter. Sem barra, nasce bloqueado (capa opaca + ext-session-lock), XDE_LOCKER = xde-greeter (XDE_GREETER sobrescreve), greeter que morre é relançado; quando o greeter destrava, o compositor sai e o greetd sobe a sessão escolhida.
- xde-greeter = src/lock/lock.c compilado com -DXDE_GREETER (73 KB, mesmo visual Win11 do bloqueio). Relógio grande, clique/tecla abre o cartão. Usuários uid 1000..59999 sem nologin listados embaixo à esquerda (clique ou ↑/↓), sessões de /usr/share/wayland-sessions (Hidden/NoDisplay fora, Xplora DE primeiro) num botão embaixo à direita (clique ou F2), botões Reiniciar/Desligar (systemctl; XDE_POWER_CMD nos testes).
- Autenticação via IPC do greetd (GREETD_SOCK, u32 nativo + JSON): create_session, resposta ao secret, start_session com Exec como argv (códigos % descartados), cancel_session no erro. Senha nunca logada, explicit_bzero nos buffers. Lembra último usuário+sessão em ~greeter/.cache/xde-greeter-state.
- data/greetd/config.toml instalado em /usr/share/xplora-de/greetd/ (não mexe em /etc/greetd). greetd é optdepend. SDDM fica instalado: trocar é systemctl disable sddm + enable greetd + copiar o config, e volta fácil.
- tests/fakegreetd.py + t42-greeter.sh (root no container): 10/10. t31 12/12, t41 14/14.
- ATENÇÃO testes: t31 deixa xde/foot vivos, então `| grep` em dev.sh trava. Sempre redirecionar pra arquivo e grep depois.
- Próximo 4.3: VM KVM Arch real (virtio-gpu, backend DRM, greetd de verdade): boot → greeter → login → sessão → logout → greeter. Depois bench do greeter e da sessão em DRM vs IceWM no mesmo VM.

## 4.3 Boot real em VM KVM (feito 2026-12-12)
- tests/vm-session.sh: imagem cloud oficial do Arch (sha256 conferido, cache ~/.cache/xde-vm), qemu KVM com virtio-vga (DRM real), greetd de verdade, PAM de verdade. Script na VM: tests/vm/root.sh (setup instala pacote + greetd + icewm, reboot; run faz o ciclo). Resultados em tests/out/vm/ (vm.log, PNGs). ~8 min.
- 15/15: greetd sobe `xde -g` como greeter no DRM, senha errada fica, senha certa abre sessão XploraDE (logind), greeter sai, logout volta pro greeter, lembra usuário/sessão, IceWM também entra pelo nosso greeter, pacman -R remove tudo (inclusive /var/cache/xde-greeter).
- ACHADO GRAVE corrigido: sem GPU de verdade o wlroots usa GL via llvmpipe e a sessão ia pra 120-127 MB (libLLVM 45 MB + heap 38 MB), PERDENDO do IceWM. Agora xde.c escolhe pixman sozinho quando o driver DRM não tem GL de hardware (lista i915/xe/amdgpu/radeon/nouveau/nvidia-drm/arm; virtio_gpu só com virgl via VIRTGPU_PARAM_3D_FEATURES). WLR_RENDERER do usuário sempre vence; não vaza pros clientes.
- Números na MESMA VM (PSS, sessão parada 25 s): Xplora DE 17.4 MB (greeter 20.5 MB, só antes do login) vs IceWM+Xorg 89.6 MB (Xorg com glamor/llvmpipe, padrão do Arch). GL forçado: 127 MB.
- Greeter guarda estado em /var/cache/xde-greeter (do pacote, chown greeter no post_install, state apagado no pre_remove). O greeter do Arch tem home "/", por isso o ~/.cache falhava.
- RISCO aberto: na NVIDIA real o caminho é GL (necessário pra jogos via dmabuf). Custo da NVIDIA (libnvidia-glcore etc.) ainda não medido; precisa teste em TTY no host (ok do usuário). Comparar com IceWM+Xorg NVIDIA na mesma máquina.
- Próximo 4.4: bench IceWM justo também sem glamor (AccelMethod none) na VM, idle CPU/wakeups dos dois, README com instalar/remover/ativar greetd e voltar pro SDDM.

## 4.4 Bench justo + README (feito 2026-12-12)
- VM, mesma máquina, 60 s parado: Xplora DE 17.6 MB / 0 ticks. IceWM+Xorg padrão (glamor recusa llvmpipe mas o Mesa fica mapeado) 89.4 MB / 6 ticks. IceWM+Xorg AccelMethod none (melhor caso dele) 45.3 MB / 5 ticks. Xplora DE ganha até do melhor caso: 2.6x menos memória, 0 CPU parado.
- Pegadinha no teste: o greeter lembra a última sessão, então o F2 do segundo login do IceWM voltava pro Xplora. Agora login 0.
- README.md: instalar/remover, ativar greetd e voltar pro SDDM (tabela Você quer / Comando), números.
- Próximo 4.5: XWayland sob demanda (Steam, Discord e muitos jogos precisam), sem custo enquanto nenhum app X11 roda.

## 4.5 XWayland sob demanda (feito 2026-12-12)
- src/compositor/xwl.c: wlr_xwayland lazy (Xwayland só nasce quando um app X conecta no DISPLAY, exportado pra sessão inteira). XDE_NO_XWAYLAND desliga.
- Janelas X gerenciadas viram xde_toplevel normais (moldura Win11 quando decorations=ALL, barra de tarefas, maximizar, snap, tela cheia, fechar via WM_DELETE). Override redirect (menus, dicas) em árvore própria acima das janelas e abaixo do bloqueio.
- Refator: chamadas xdg viraram tl_* (tl_surface/title/app_id/geo/ready/move/set_size/activated/maximized/fullscreen/tiled/send_close/schedule). tl_move manda configure pro X a cada movimento (menus X usam coordenada da raiz).
- 2 bugs reais achados: (1) SIGCHLD em SIG_IGN era herdado pelo Xwayland, que então não conseguia esperar o xkbcomp e morria com "Failed to activate virtual core keyboard". Agora um handler com waitpid (não herdado no exec). (2) Sem teclado físico o seat não tinha keymap: teclado padrão xkb criado no início.
- wtype não chega em apps X (keymap virtual). ctl ganhou `key CODE` (evdev, caminho de teclado físico).
- t45-xwayland 9/9; suíte inteira verde (t11..t34). xde PSS com app X aberto 15 MB (Xwayland é processo à parte e só existe com app X aberto).
- Próximo 4.6: VM de novo com app X real (xterm) na sessão DRM, medir Xwayland, e rever pendências (Mica, monitor desligado persistir).

## 4.6 XWayland na VM (feito 2026-12-12)
- VM 18/18: sem Xwayland antes de app X; xterm abre na sessão DRM via Xwayland lazy; Xwayland some ~10 s depois do último app X fechar (-terminate 10 do wlroots).
- Xwayland em VM sem GPU custava 35 MB (glamor/llvmpipe). Agora, quando o compositor está em pixman, WLR_XWAYLAND aponta pro wrapper /usr/lib/xde-xwayland-nogl (`Xwayland -glamor off`, flag conferida no -help): 28 MB. Com GPU de verdade o glamor fica (jogos).
- Com app X aberto: xde+bar 17.7 + Xwayland 28.4 = 46 MB; IceWM padrão 89 MB, IceWM sem aceleração 45 MB. Sem app X: 17.7 vs 45-89.
- Próximo: ver o que sobra nos 28 MB do Xwayland (top maps já no root.sh), Mica/monitor desligado.
- Xwayland 28 MB: 18.5 MB é libLLVM puxado pela extensão GLX (provedor DRISWRAST). GALLIUM_DRIVER=softpipe não tira (libgallium linka LLVM). Só some com `-extension GLX`, mas aí Steam e jogos X sem GPU quebram. Decisão: manter GLX (compatibilidade). O Xorg do IceWM carrega o mesmo LLVM.

## 4.7 Monitor desligado persiste
outputs.conf ganhou o campo ON (linhas antigas de 7 campos continuam valendo). Monitor salvo como desligado volta desligado, menos quando seria a unica tela. t33 21/21.

## 4.8 Host (2026-12-12)
Instalado no host com OK do usuario: xplora-de, wlroots0.20, fcft, greetd, foot, icewm (para o bench). plasmalogin desativado, greetd ativo (config original em /etc/greetd/config.toml.orig). Reverter: ~/.local/bin/xde-voltar-login. Bench: ~/.local/bin/xde-bench.
NVIDIA: libglvnd carregava Mesa (LLVM+gallium, 28 MB) junto; xde fixa __EGL_VENDOR_LIBRARY_FILENAMES no json da NVIDIA so durante a criacao do renderer. Nested no KWin: 78 MB para 47,9 MB, 0 ticks. Falta a medida real em TTY contra IceWM+Xorg nvidia.

### 5.1 Polish round from user feedback (2026-12-12)
- Whole UI in English (bar, menu, lock, greeter, portal, settings, .desktop files). Settings CLI pages: display, bluetooth, network, personalization, sound, identify.
- Lock + greeter: password field with AA dots, blinking caret (530 ms, timerfd), shake on wrong password, hold-eye reveal, arrow submit, Caps Lock warning; only the field area repaints while typing.
- Real icons: src/common/icons.c (freedesktop theme lookup, icon_theme in xde.conf > KDE kdeglobals > Papirus/breeze/Adwaita, hicolor, PNG + SVG via nanosvg, LRU cache). Used by taskbar, start menu, notifications, tray, desktop.
- Desktop (src/bar/desktop.c, inside xde-bar): icons of ~/Desktop (XDG_DESKTOP_DIR), select/rubber band/double click open, rename in place, Delete to freedesktop trash, right click menu (New folder, New text document, New shortcut via start menu pick, Refresh, Sort, Display settings, Personalize, Open in Terminal; Open/Rename/Copy as path/Delete on items). XDE_NO_DESKTOP=1 disables. Compositor gives keyboard to the desktop layer, window edges beat it for resize.
- Display settings: make/model header, connector + mode subtitle, connector in diagram tiles, Identify button (big numbers on every monitor for 3 s, overlay layer surfaces).
- HDMI errors on TTY: journal only had amdgpu "Failed to setup vendor infoframe on HDMI-A-1: -22" and an optc31 REG_WAIT timeout at greeter→session handoff; session stderr was lost. xde now logs to ~/.local/state/xplora-de/xde.log (greeter /var/cache/xde-greeter/greeter.log), repeats folded, 4 MB cap, TTY stays clean.
- New dep: nanosvg (extra). Tests: t46-desktop 16/16, t47-identify 2/2, t31 caret check; t13/t14/t33 adjusted.
- Installed on host as xplora-de 0.2.0 (+ nanosvg), 2026-12-12.

### 5.2 Monitores e barra na versão 0.3.0 (2026-12-12)

- O Chrome exibia duas molduras. O compositor respeita o pedido de decoração do cliente e usa a origem da geometria da janela uma única vez. O teste usa um cliente Wayland com sombra e geometria deslocada.
- O log da sessão indicava falha ao escolher o formato de vídeo para HDMI-A-1 na segunda GPU. O compositor testa os formatos antes de recorrer à cópia linear das áreas alteradas, restrita à saída afetada. Saídas que falham ficam fora da área de trabalho. A reprodução em modo headless usa `XDE_HEADLESS_COPY=HEADLESS-3`. Falta conferir Chrome e as saídas físicas NVIDIA e AMD na próxima sessão com o pacote novo.
- Display permite arrastar e girar telas individualmente. A barra e as janelas maximizadas acompanham o monitor. Taskbar permite reordenar e ocultar módulos e ícones. Rede e som têm controles próprios. O relógio abre o calendário e o sino mostra até 24 notificações em memória. O README descreve os controles.
- Testes isolados em contêineres sem rede com limite de CPU e memória. Foram 252 verificações aprovadas em 17 roteiros ao longo da implementação (t13–15, t21–25, t27, t32–34, t41, t45, t47–49). O pacote passou na instalação, abertura e remoção. Apesar de uma mensagem de erro interno do libfakeroot durante a geração, `pacman -Qkk` confirmou os 41 arquivos íntegros e o t48 passou novamente com os binários instalados.
- Com três telas virtuais Full HD e Pixman, a memória proporcional do compositor e da barra em repouso passou de 43,7 para 44,4 MiB. Com a cópia forçada na terceira tela, chegou a 52,1 MiB. Ambas as medições da versão nova registraram uma thread por processo e zero ticks de CPU em 60 s. O custo sob movimento depende das GPUs.
- Comparativo separado com `bench/in.sh`, uma tela virtual de 1280 × 720 e 10 s de repouso na última rodada isolada. Xplora DE usou 20.748 KiB de PSS e IceWM com Xorg usou 53.422 KiB. Ambos registraram zero ticks. A sessão do host permaneceu na versão 0.2.0.

### 5.3 Pedido do usuário, versão 0.4.0 (2026-12-13)
- Cursor invisível até mexer o mouse: o compositor agora define a imagem padrão e centraliza o ponteiro na tela principal (ou na primeira) quando a saída aparece.
- Menu Iniciar: botão direito em app abre Open / Pin to Start (Unpin) / Add to Desktop. A primeira mudança salva a grade que estava visível, então nada some. **All apps** lista todos com rolagem (roda, PageUp/PageDown). `menu_style = kde` em xde.conf: categorias à esquerda (Favorites primeiro, All Applications, Development...), lista à direita, troca de categoria ao passar o mouse como o Kickoff.
- Rede: ícone de cabo virou um conector RJ45 em contorno; painel mostra a conexão com nome e velocidade (NM Id + Device.Wired.Speed) e o link **Network settings** (também no Wi-Fi). Antes o clique não fazia nada.
- Barra: `position = bottom|top|left|right`, `screens = all|main` e alinhamento `center|left|startleft` em bar.conf; `primary = CONECTOR` em xde.conf. Barra vertical com 48 px, relógio HH:MM sobre dd/mm, bandeja empilhada. Popups ancoram pela borda da barra (popup_anchor). wl_output v4 para saber o nome do conector. Bug achado: shm buffers destruídos ficavam busy e a barra recriada nunca desenhava.
- Settings: página Taskbar (borda, alinhamento, telas, estilo do menu), botão Make this my main display, seletor de resolução por tamanho + seletor de Hz.
- Testes novos: t50-menu2 7/7, t51-bar-edges 9/9 (fakenm.py ethernet), t52-settings-taskbar 8/8. t25 ajustado ao link novo.

## 5.4 0.5.0 (2026-12-13)
- Tray, Bluetooth, network, sound, clock and bell always sit at the far end of the bar; only Start and Windows lead (old bar.conf files with icons before start are fixed on load).
- KDE-like tray chevron is always shown; the flyout says "No hidden icons" when empty and has a "Manage icons" row.
- Papirus ships as a dependency (papirus-icon-theme, official extra); default icon theme falls back to Papirus-Dark, then Papirus. icon_theme in xde.conf and kdeglobals still win.

## 5.5 0.5.1 (2026-12-13)
- Start menu power button (footer right): Lock, Sign out, Restart, Shut down. Commands overridable via XDE_LOCK_CMD / XDE_LOGOUT_CMD / XDE_REBOOT_CMD / XDE_POWEROFF_CMD; compositor exports XDE_PID and quits cleanly on SIGTERM. Test t53-power.

## 5.6 0.6.0 (2026-12-13)
- Icons: hicolor's index.theme Directories line is 11 KB, the 8 KB line buffer cut it and hid every hicolor/scalable app icon (Agents, MaxEco, Brim...). icons.c now reads whole lines with getline. Checked against the host's real apps + Papirus-Dark.
- Tray chevron after the tray icons, like KDE.
- Start menu defaults to the KDE style; Win11 grid is the option (tests pin menu_style = win11 in lib.sh).
- Settings > Keyboard: repeat delay/rate (fallback KDE kcminputrc), layout, custom shortcuts (xde.conf shortcut1..16 = "Keys command"), list of built in shortcuts. Compositor reloads on xde.conf change.
- xde-shot (Flameshot style): Print = frozen screen + area drag (click = monitor, Enter = monitor, A/Print = all, Esc cancel), Shift/Ctrl+Print = every screen, Super+Shift+S = area. PNG to Pictures/Screenshots, image/png on the clipboard (process lives only while it owns it), notification.
- Settings > Network: Ethernet details (IPv4/gateway/DNS/IPv6/interface/MAC/speed), IP assignment editor (DHCP or manual + DNS) via Settings.Connection.Update + re-activate, wired profiles connect/disconnect. Settings pages scroll.
- Tests: t54-keyboard-net (13). Clipboard not verified in the container (no wl-paste).

## 5.7 0.7.0 (2026-12-13)
- Print works everywhere: xde-shot converts every shm format (BGR888 etc.), 3 s timeout, falls back to the compositor socket (shotsrv.c, output_copy_snapshot), notifies on failure, single instance. Test t55.
- Window resize from an inner band on every edge, Alt/Super + right drag; Snap: edge zones with preview, Win+arrows, quarters. Test t56.
- Settings > Mouse & touchpad: speed, flat/adaptive, left handed, natural scroll, scroll speed, cursor theme/size (KDE kcminputrc fallback), applied live through libinput. Test t57.
- Taskbar: pinned apps (bar.conf taskpins, .desktop launch, right click menu Pin/Unpin/New window/Close, middle click new instance, drag to reorder, drop a window on the bar to pin), auto hide (2 px edge, 700 ms), transparent bar (plain alpha, opacity 10..100, no blur), lock the taskbar. Settings > Taskbar card + pinned list with up/down/unpin. Test t58.
- Tray: drag icons to reorder, drag onto the chevron or off the bar to hide, drag out of the flyout to show again. Compositor got an implicit pointer grab. Test t59.
- Sound: output + microphone sliders, output and input device lists, per app volume mixer (PipeWire streams) in the flyout and in Settings > Sound. Test t60.
- Clipboard history (Win+V, native ext-data-control): text + PNG images, pin, delete, Clear all, keyboard navigation, paste into the focused app (Ctrl+V, Ctrl+Shift+V in terminals), password manager hint skipped, optional persistence. Settings > Clipboard page (history, pictures, keep after restart, items 5..200, clear). Tests t61, t62.
- Accounts page: profile photo from Pictures or the portal file chooser (KDE/GTK backend), saved as ~/.face (256 px PNG) + public copy in /var/lib/xplora-de/users (sticky 1777, trusted by owner uid). Shown in Settings, the lock screen and the greeter (fallback AccountsService icon).
- Lock screen picture: Personalization > Lock screen (same as desktop, accent color, any picture, browse). xde-lock reads lock_wallpaper; the greeter shows each user's published NAME.lock. Clock view dims 12.5 %, sign in 37.5 %. Tests t62, t42 (planted file by another user ignored).
- Network: Wi-Fi properties (SSID, security, band, signal, link speed, addresses, MAC), hidden network, mobile hotspot (AP + shared IPv4), Known networks for every profile with connect, auto connect, IP settings (IPv4 manual/DHCP, DNS, IPv6 on/off, Wi-Fi secrets kept via GetSecrets) and Forget. Test t63.
- New windows bigger than the free area shrink to fit (Settings used to hide under the taskbar).
- Super+L locks (existing), Settings test hook XDE_SETTINGS_HITS dumps clickable areas.

## 5.8 Round 1 after the gap audit (2026-12-23, branch rodada-1, not released)
- Rule from the user: pure Wayland, no X11 support. Xwayland is only the on demand bridge for apps that are not on Wayland yet.
- Mouse over the wallpaper no longer wakes xde-bar on every motion: at most once per 16 ms (`desk_hold`, clicks flush first). Test t64. Against 0.7.1, 1000 motions/s: bar 10.9 M -> 0.9 M instructions in 2 s, session cycles -24 to -32 %. Over windows a tie.
- Fixes from wip-0.7.1 merged and tested: new windows and games open on the main display (xde.conf primary, else the screen at 0,0, same rule as the bar), a window the user dragged goes fullscreen where it is, dialogs over their parent, minimize asked by the app (Steam), portrait snap top/bottom, icons of windows coming through Xwayland, one tray icon for Electron apps. Tests t68, t69. Bug found by the test: without `primary` the wip code took the last connected screen.
- src/compositor/pointer.c: drag and drop between apps with the icon, Esc and the lock screen cancel it (test t65). Cancel must destroy the data source; ending only the seat grab leaves the source app waiting. Pointer lock, confine and relative motion (t66): in force only while the window is active and under the mouse, so Alt+Tab, Start and the lock screen always free it. Xwayland uses the same Wayland protocols for its games (mouse look tested).
- Explicit sync (linux-drm-syncobj-v1) when renderer and backend support timelines. Checked headless on an RTX 3060 Ti: vkcube and weston-simple-egl at 60 fps, an acquire and a release point on every frame, no protocol error. WLR_RENDER_NO_EXPLICIT_SYNC=1 turns it off. Not checked on real screens.
- src/compositor/shell.c: xde-bar is started again when it dies (pidfd, 200 ms, growing to 30 s if it dies at start). Programs we start no longer inherit a blocked SIGTERM. Test t67.
- New ctl command `move DX DY` (relative motion + frame, like a real mouse). New test clients: xde-inputclient, xde-sni, xde-xwin.
- PSS against 0.7.1 (1080p, idle): pixman 29.6 -> 29.9 MB (compositor + bar), RTX 3060 Ti 136.5 -> 136.0 MB (noise).
- New dependency: xcb-util-wm (xcb-ewmh), which wlroots with Xwayland already pulls in.

## 5.9 Rounds 2 and 3 and default apps (2026-12-23, branch rodada-1, not released)
- src/bar/session.c: one file for what a session owes its apps, all inside the bar's poll loop and only sd-bus. logind delay inhibitor (lock first, sleep after `xde-lock` says it is up through XDE_LOCK_READY_FD), `loginctl lock-session`, org.freedesktop.ScreenSaver and PowerManagement inhibit mapped to idle-inhibit, polkit agent, MPRIS media keys, backlight through logind SetBrightness. Test t73.
- src/auth/auth.c (`xde-auth`, in libexec): administrator password window. Lives only while a question is open. Password goes to polkit's own helper (its socket service when there is one, else the setuid program), is wiped after use and the process is not dumpable. Only polkitd's own bus name may ask. Test t74 with a fake helper, and real pkexec in the VM (right, wrong, Esc).
- Autostart: XDG autostart of /etc/xdg and ~/.config, once per login (`XDE_LOGIN=1` from xplora-de-session, never on a bar restart). Turning one off writes ~/.config/xplora-de/autostart.off, so KDE and others keep theirs.
- src/common/apps.c: desktop file parsing and defaults shared by bar and Settings. Defaults go to ~/.config/xplorade-mimeapps.list (spec, per desktop). `data/xplorade-mimeapps.list` makes Xplora the default for folders when it is installed.
- Settings pages: Default apps, Startup apps, Power & lock; Night light card under Display; Virtual desktops on Taskbar. CLI keys `defaults`, `startup`, `power`. Test t75.
- src/compositor/idle.c: ext-idle-notify, idle-inhibit (only visible windows count), output power management. Defaults: screen off 10 min, lock 15 min, sleep never. Test t72.
- src/compositor/workspaces.c + src/bar/desks.c: ext-workspace-v1, 4 desktops by default, `desktops = 1` turns it off. The bar knows which windows are on the desktop by foreign-toplevel output enter/leave. Test t71.
- src/compositor/color.c: night light by the gamma table of the output (night_light off/on/auto, night_temp, night_from, night_to). No table, no change (virtio-gpu). Checked in a VM with vkms.
- Fractional scale: src/common/hidpi.c + scale aware canvas in paint.c. Everything we draw uses the real pixels; the compositor tells the scale before the first frame. Middle click paste (primary selection). Test t76.
- Bug found and fixed: Alt+F4 on a window that came through Xwayland killed the whole session (also in 0.7.1). Test t70.
- An EXCLUSIVE layer surface now keeps the keyboard; before, a window opening could take it.
- VM with greetd, logind and polkitd 128: autostart, pkexec, DPMS on idle, lock before S3 suspend and unlock after waking, all good. s2idle never woke up in QEMU, not looked into.
- PSS against 0.7.1 (1080p, pixman, idle, two runs each): compositor + bar 28.4 -> 28.7 MB, 0 wakeups in 6 s for all.
- Not checked on real hardware: night light and screen off on NVIDIA, laptop backlight, real media players.
- Packaging: xde-auth and the mimeapps list in the rpm file list, XDE_AUTH in AppRun, polkit recommended.

## 5.10 The look: Breeze and Dolphin instead of Windows 11 (2026-12-23, branch rodada-1, not released)
- Asked by the user: performance and functions are fine, the Windows look is not. Removed for good (no option to bring it back): Win11 grid menu, `menu_style`, caption buttons, cards, accent gradient on the lock screen, Selawik font.
- Themes: `dark` (Breeze Dark), `white` (Breeze Light), `void` (black, white and grey, from the user's own KDE color scheme). `win11-light` and `win11-dark` in an old xde.conf are read as `white` and `dark`. New theme keys: link, sel_bg, btn_bg, btn_border.
- src/common/look.c/.h: every frame, button, field, switch, radio, slider, selection and chevron is drawn here, by all programs. Pass plain ARGB colors to paint_*: they premultiply themselves (premul() on a see through color blends twice).
- Windows: 30 px title bar, centered title, app icon at the left, 28 px arrow buttons, red round close. The shell writes the icons to $XDG_RUNTIME_DIR/xde-icons/APP_ID.argb (16 px then 48 px) and the compositor reads them, so the icon theme code stays in one process.
- Taskbar: 44 px, left aligned by default, full height tiles with a 2 px line on the side of the desktop. Every popup sits 6 px from it.
- Menu 680x580: user and search on top, categories at the left, Favorites as a 5x5 grid, lists for the rest, Settings and Leave at the bottom. Left, Right and Tab walk the categories.
- Settings: grouped sidebar, header with a search field (page names plus `page_words`), lines instead of cards.
- Lock and login: clock, then a card in the colors of the theme over the picture. Without a picture the background runs from the desktop color to the panel color. The login screen uses each user's theme: Settings publishes NAME.theme next to NAME.face and NAME.lock, trusted by owner uid. Users in a row under the card, session at the bottom left, power at the bottom right.
- Fonts: "Noto Sans", then the sans-serif of the system. Nothing bundled, so the packages need some font (ttf-font on Arch).
- Bug found by AddressSanitizer and fixed (also in 0.7.1): opening the menu from the keyboard while the bar was auto hidden painted the menu icon outside the 2 px strip. Test t58.
- Packages: 21 checks on each of the 7 distros, 147 of 147. Looking at the picture showed what the checks missed: Tumbleweed had no font at all and drew no text, so the rpm now requires one and tests/packages.sh checks it.
- PSS idle, 1080p, pixman, three runs each: 28.7 MB before and after, 0 ticks. Suite 660 of 660.
- Same VM, 1280x800, four runs each: 0.7.1 20.9 MB, this branch 21.7 MB (+0.8 MB for everything in 5.8 to 5.10, almost all of it heap of xde-bar). KDE Plasma 6.8.4 there: 690 MB, idle 60 s 213 M cycles against 4 M, mouse 8 s 1665 M against 269 M, scrolling text 10 s 9055 M against 457 M. No GPU, so Plasma runs on llvmpipe.
- Tests: lib.sh got `tile N`, `spot ID` and `press ID` (clicks a control of Settings by its id, scrolling to it), so a new layout no longer breaks them. New t77-look, theme checks in t13, t42 and t62, search in t52.

## 5.11 First day on the real screens (2026-12-23, version 0.8.0, only installed on the author's PC)
From the user's own session (RTX 3060 Ti + Radeon, DP-4 between two portrait screens):
- Mouse pointer in screenshots: with a software pointer wlroots paints it into the frame and screencopy copies the frame, whatever the client asked. `pointer_hide` leaves it out of the one frame a capture without pointer takes (also in the snapshot of second GPU screens). Not for recordings: a capture less than 500 ms after the last one keeps it, else it would vanish from the screen.
- Pointer stuck as resize arrows inside a window: our own programs never set a cursor. The compositor now goes back to the arrow whenever the pointer enters another program.
- No pointer in some games (Minecraft): GLFW through Xwayland sets no cursor of its own, so it shows the one of the X root window, and the X server keeps that hidden until the window manager defines it. We never did. `xwl_cursor` gives Xwayland our arrow at startup and after a theme or size change. Checked with the libglfw.so Minecraft ships: arrow in menus, none while the game holds the mouse, arrow again after.
- Snap: borders shared by two screens did nothing, so a screen in the middle could not snap left or right. Now like KWin 6.8 (read in its source): 20 px at the sides, 5 px on top, quarters in the first and last 25 % of the height, 250 ms of rest on a shared border. Top edge maximizes on the screen of the mouse (it took the one with the window's middle). Super+Left/Right on a window already on that side goes on to the next screen.
- Magnet: 10 px, moving and resizing, against the free area of the screens and other windows; lines up with a window it touches.
- Settings > About (src/settings/about.c): project, session, kernel, hardware. PSS and running time come from /proc.
- Updates without releases (same idea as MicroRPG): `packaging/publish-update.sh VERSION "note"...` puts the packages and update.txt in update/ on main of both sites. `xde-update` (data/update) finds, checks SHA-256, installs with the package manager; About shows its log file (~/.local/state/xplora-de/update.log), so closing the window stops nothing. Lines with "@" in the log are for the window. The root half (`xde-update-root`, own polkit action) reads the list again itself: the password can only install the published package.
- 0.7.1 has no updater: 0.8.0 is the last one installed by hand.
- About asked only "does process N exist" to know if an update was still running: N can belong to another program after a restart, and the page would stay on installing. Now it must be xde-update (`at_work`).
- Suite: every test file needs a container of its own (leftover processes break the next one); 8 at a time take a little over 2 minutes.
- The AppImage icon was still four blue squares; now it is the diamond of the menu.
- Tests: t78 (snap and magnet, 3 screens), t79 (pointer, also through Xwayland), t80 (updater against fake sites), t81 (About). The version installed before fails 17 of t78 and 4 screenshot checks of t79.

## 5.12 Flameshot (2026-12-23, version 0.8.1, first one published as an update)
- Print and Super+Shift+S run `xde-shot`, which starts `flameshot screen -n N --edit` (14 or later). N is the monitor of the mouse: the compositor passes its name (XDE_SHOT_OUTPUT), xde-shot counts the outputs in the order they are announced, the same Qt does. Plain `flameshot gui` asks for a monitor first when there are several.
- Flameshot on Wayland takes the picture through the portal. It does not start the portal, so xde-shot does. It runs in a scope called app-org.flameshot.Flameshot-PID, where the portal finds its name, and xde-shot allows that name in the permission store: no question, and other programs still get one.
- The portal had its own capture code and it was wrong for turned monitors, 24 bit screens and a second graphics card. Now `Screenshot` runs `xde-shot -o FILE`, one capture for everything. xde-shot itself laid turned monitors on their side too; checked against grim in the 8 ways a monitor can be turned.
- After a copy Flameshot stays as a 65 MB program that holds the picture, forever on Wayland (it waits for a signal that never comes there). xde-shot takes the picture over (7 MB) and ends it, unless it was already running before or has a window open, like a pinned picture.
- Flameshot missing, older than 14, failing, or no portal: the built in tool opens (`xde-shot -b` opens it directly, XDE_FLAMESHOT= turns Flameshot off).
- Defaults for Flameshot (no tray icon, no idle program) are in data/xdg, only seen inside our session through XDG_CONFIG_DIRS.
- Still open: ScreenCast keeps the old capture code (turned monitors on their side, second graphics card).
- Tests: t82, with the real Flameshot on three screens like the author's. The copied picture is compared pixel by pixel with the screen.
