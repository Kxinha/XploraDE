# Xplora DE

Desktop Wayland leve no estilo Windows 11 (wlroots + C, sem toolkit), feito para pesar menos que o IceWM.

## Instalar e remover (Arch)

| Você quer | Comando |
|---|---|
| Compilar e instalar o pacote | `cd packaging && makepkg -si` |
| Remover tudo | `sudo pacman -R xplora-de` |

Depois de instalar, "Xplora DE" aparece na lista de sessões do SDDM (ou de qualquer gerenciador de login). Nada do KDE é alterado: o app de Configurações e o portal só valem dentro da sessão Xplora DE.

## Tela de login própria (opcional, greetd)

A tela de login no estilo Windows 11 (`xde-greeter`) roda pelo greetd. O SDDM continua instalado, então voltar é só trocar o serviço.

| Você quer | Comando |
|---|---|
| Usar a tela de login do Xplora DE | `sudo pacman -S greetd && sudo cp /usr/share/xplora-de/greetd/config.toml /etc/greetd/config.toml && sudo chown greeter: /var/cache/xde-greeter && sudo systemctl disable sddm && sudo systemctl enable greetd` |
| Voltar para o SDDM | `sudo systemctl disable greetd && sudo systemctl enable sddm` |

A troca vale no próximo boot. Na tela de login: clique ou tecla abre o cartão, ↑/↓ ou clique troca o usuário, F2 ou clique troca a sessão (Plasma, Xplora DE, ...), botões de Reiniciar e Desligar no canto.

## Monitores, barra e bandeja

Em **Settings → Display**, use **Identify** para ver o número de cada monitor. Arraste as telas para reproduzir a posição física delas, inclusive uma acima da outra. Selecione uma tela e clique em **Orientation** para alternar entre 0°, 90°, 180° e 270°. **Apply** aplica e salva a disposição em `~/.config/xplora-de/outputs.conf`.

- Clique com o botão direito em um espaço livre da barra para abrir **Taskbar**. Use as setas para mover cada item e **Shown** ou **Hidden** para mudar a visibilidade. **Alignment** alterna entre esquerda e centro.
- Em **Manage tray icons**, escolha **Auto** para seguir o estado informado pelo aplicativo, **Hidden** para guardar o ícone no menu da seta ou **Pinned** para mantê-lo visível. **Shift + clique direito** no ícone também abre essa tela. A ordem e as preferências ficam em `~/.config/xplora-de/bar.conf`.
- Rede, Bluetooth e som têm botões separados. Sobre o alto-falante, role a roda do mouse para ajustar o volume ou clique com o botão do meio para silenciar. **Win + A** abre os controles juntos.
- Clique na data e hora para abrir o calendário. Use as setas ou a roda do mouse para trocar de mês e **Today** para voltar.
- O sino indica notificações novas. Clique nele para consultar ou limpar o histórico. A barra guarda até 24 notificações em memória durante a sessão.

## Desempenho

Medido na mesma VM KVM (Arch, virtio-gpu, sessão parada), `tests/vm-session.sh`:

| Sessão | Memória (PSS) |
|---|---|
| Xplora DE (compositor + barra) | 17,6 MB, 0 ticks/min parado |
| IceWM + Xorg (padrão, glamor) | 89 MB, 6 ticks de CPU/min parado |
| IceWM + Xorg sem aceleração (melhor caso) | 45 MB, 5 ticks/min |

Sem GPU de verdade o Xplora DE desenha com pixman em vez de GL por software (llvmpipe custaria ~120 MB). `WLR_RENDERER=gles2` ou `vulkan` força outro renderizador.

## Testes

- `tests/dev.sh 'meson setup build && ninja -C build'` compila no container isolado.
- `tests/tNN-*.sh` testes da interface no container (headless).
- `tests/vm-session.sh` boot real numa VM descartável: greetd, login, sessão, logout, IceWM para comparar, remoção do pacote.
