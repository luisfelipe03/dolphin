# Celular como Wii Remote — design

Data: 2026-11-16
Escopo: modificação local neste fork. Não será enviada ao projeto upstream.

## Intenção

Jogar jogos de Wii de movimento (Wii Sports e parecidos) na sala, com amigos,
usando os celulares como Wii Remotes. O amigo chega, escaneia um QR code que
está na tela, a página abre no navegador e ele já está jogando. Nada é
instalado no celular e nada passa pela internet.

## Objetivos

- Até 4 celulares ao mesmo tempo, cada um como um Wii Remote (vagas 1 a 4).
- Entrada por QR code, direto no navegador do celular (iOS Safari e Android
  Chrome).
- Vaga atribuída pela ordem de quem escaneia primeiro.
- Quem perde a conexão (tela bloqueada, Wi-Fi caiu) volta na mesma vaga.
- O celular envia acelerômetro, giroscópio e botões.
- Sem configuração manual de mapeamento: conectou, funciona.
- Atraso baixo entre o movimento e o jogo. Este é o critério que decide
  empates entre qualquer outra escolha.

## Fora do escopo (primeira versão)

- Nunchuk e outras extensões. Consequência conhecida: o boxe do Wii Sports não
  fica jogável.
- Tela deitada (direcional + 1/2 grandes) para jogos com o controle de lado.
- Som do alto-falante do Wii Remote saindo no celular.
- Jogo pela internet ou fora da rede local.
- Android (build do Dolphin para Android) e DolphinNoGUI.
- Contribuição upstream.

## O que seria um fracasso

- Atraso perceptível entre o gesto e o jogo, mesmo com tudo "funcionando".
- Precisar instalar aplicativo ou configurar botão por botão.

## Restrições

- `AGENTS.md` / `Contributing.md`: nenhuma mudança no comportamento do console
  emulado. Na prática: **não editar nada em `Source/Core/Core/HW/WiimoteEmu/`**
  nem em `Core/IOS`, `Core/HW` em geral. Todo o trabalho fica no lado do host
  (`InputCommon`, `DolphinQt`, `Externals`, `Data`).
- Todo commit feito por agente leva 🤖 na mensagem.
- Navegadores só expõem sensores de movimento em contexto seguro, então a
  página precisa ser servida por HTTPS. No iOS é obrigatório chamar
  `DeviceMotionEvent.requestPermission()` a partir de um toque do usuário.
- Estilo de código do projeto (clang-format 19.1, guia em `Contributing.md`).

## Como funciona, visto pelo usuário

1. No Dolphin, menu de controles → "Controles por celular". Abre uma janela
   com um QR code, o endereço por extenso e quatro linhas (Jogador 1–4)
   mostrando: livre / conectado / reconectando, e o atraso medido de cada um.
2. O amigo escaneia. Na primeira vez o navegador avisa que o certificado não é
   confiável; ele toca em "continuar". A página pede um toque em "Entrar"
   (necessário para liberar os sensores) e então mostra o controle.
3. A tela do controle (modelo "botões gigantes", celular em pé):
   - topo: quatro luzes indicando o número do jogador, e o atraso em ms;
   - metade de cima: botão A;
   - faixa fina no meio: −, Home, +, 1, 2 e as quatro direções;
   - metade de baixo: botão B;
   - rodapé: "Recentrar mira".
   A tela não apaga enquanto a página está aberta (Wake Lock).
4. Se a conexão cai, a página tenta reconectar sozinha e mostra
   "reconectando". No Dolphin, a vaga fica reservada e o controle fica solto
   (nenhum botão apertado, sensores em repouso). Ao voltar, é a mesma vaga.
5. Com as 4 vagas ocupadas ou reservadas, um quinto celular vê "sala cheia".
   Na janela do Dolphin dá para liberar uma vaga manualmente.

## Arquitetura

Três peças, todas no host:

### 1. Backend de entrada `PhoneRemote` (InputCommon)

Novo diretório `Source/Core/InputCommon/ControllerInterface/PhoneRemote/`,
no mesmo molde de `DualShockUDPClient/`: uma classe `InputBackend` registrada
em `ControllerInterface.cpp` atrás de um `#ifdef CIFACE_USE_PHONE_REMOTE`, e
uma classe `Device` por vaga.

- O backend é dono do servidor de rede e de uma thread própria.
- Cada vaga ocupada vira um `ciface::Core::Device` com fonte `PhoneRemote` e
  nome estável por vaga (ex.: `PhoneRemote/0/Phone 1`), para que o mapeamento
  salvo continue válido entre sessões.
- Entradas do device: botões `A`, `B`, `1`, `2`, `-`, `+`, `Home`, `Up`,
  `Down`, `Left`, `Right`, `Recenter`; e os mesmos nomes de entradas de
  movimento que o backend DSU usa (`Accel Up/Down/Left/Right/Forward/Backward`,
  `Gyro Pitch Up/Down`, `Gyro Roll Left/Right`, `Gyro Yaw Left/Right`), nas
  mesmas unidades e convenções de sinal, para o resto do Dolphin tratá-lo como
  qualquer controle com sensores.
- Saída do device: `Motor` (vibração), repassada ao celular. Funciona só onde
  o navegador suporta `navigator.vibrate` (Android); no iOS é ignorada.
- O device permanece registrado enquanto a vaga está reservada, inclusive
  durante uma reconexão; nesse intervalo devolve estado neutro. Ele só é
  removido quando a vaga é liberada.
- A thread de rede escreve o estado mais recente; `UpdateInput()` lê. Só o
  último valor importa, não há fila. A troca precisa ser segura entre threads
  sem bloquear a thread de emulação (atômicos ou um mutex curto).

### 2. Servidor local (dentro do backend)

- Um único listener TCP na rede local serve tudo por TLS: a página estática
  (HTML/CSS/JS embutidos ou lidos de `Data/Sys/PhoneRemote/`) e o WebSocket.
- TLS com `mbedtls` (já em `Externals/`). O certificado autoassinado é gerado
  na primeira execução e guardado na pasta de configuração do usuário, para o
  celular não ter de aceitar um certificado novo toda vez.
- WebSocket (RFC 6455) implementado à mão sobre o socket TLS: handshake,
  frames binários e de texto, ping/pong, close. Não há biblioteca de WebSocket
  no repositório, e o que é necessário aqui é pequeno.
- `TCP_NODELAY` ligado. Nenhum buffer entre receber e publicar o estado.
- O servidor só escuta enquanto o recurso está ligado na janela do Dolphin. Fechar a janela
  não desliga o servidor (é preciso fechá-la para jogar); só o botão Desligar ou sair do
  Dolphin desligam.
- Pareamento (decisão do usuário, 2026-11-16): a cada vez que o servidor liga, o
  Dolphin gera um código aleatório de 128 bits. O QR code aponta para
  `https://<ip>:<porta>/#t=<código>`; a página lê o código do fragmento e o envia
  ao abrir o WebSocket (`/ws?t=<código>`). Sem o código certo, ou vindo de outra
  origem, o servidor recusa com 403. Só quem escaneou o QR entra numa vaga.
- Vagas: o celular gera um identificador aleatório, guarda em `localStorage`
  e o envia ao conectar. Identificador conhecido → mesma vaga. Desconhecido →
  menor vaga livre. Sem vaga → "sala cheia".

Protocolo (cliente → servidor), a cada evento `devicemotion` e a cada mudança
de botão: um frame binário pequeno e de tamanho fixo com máscara de botões,
3 valores de aceleração e 3 de rotação. Servidor → cliente: vaga atribuída,
estado da sala, vibração liga/desliga, e resposta de ping para medir atraso.
O formato exato dos bytes fica a critério de quem implementa.

A página normaliza as diferenças entre navegadores antes de enviar (iOS e
Android reportam a aceleração com sinais opostos) e converte os eixos do
celular em pé para os eixos de um Wii Remote apontado para a TV.

### 3. Janela no Dolphin (DolphinQt)

- Nova janela acessível pela tela de controles, com QR code, endereço, estado
  das 4 vagas, atraso por vaga e botão "liberar vaga".
- O QR code é gerado por um codificador pequeno adicionado em `Externals/`
  (ex.: qrcodegen de Nayuki, licença MIT) e desenhado com Qt. O endereço
  codificado é `https://<ip-local>:<porta>/`. Se a máquina tiver mais de um
  IP local, a janela deixa escolher.
- Ao ocupar uma vaga N, o Dolphin configura sozinho o Wii Remote N: fonte
  "Emulado" e um perfil de mapeamento que liga os botões, o acelerômetro
  (`IMUAccelerometer`), o giroscópio (`IMUGyroscope`) e a mira por giroscópio
  (`IMUPoint`, com `Recenter`) às entradas do device `PhoneRemote` da vaga.
  Esses grupos já existem no Wii Remote emulado; nada em `WiimoteEmu/` muda.
  O mapeamento é aplicado pelo mecanismo de perfis de entrada que já existe
  (um perfil `.ini` enviado em `Data/Sys/Profiles/Wiimote/`), não por código
  novo dentro do controle emulado.
- A configuração anterior do Wii Remote N não é destruída sem aviso: a janela
  avisa que vai trocar o mapeamento das vagas usadas.

## Latência

- Meta: atraso de rede medido (ida e volta do ping pelo WebSocket) abaixo de
  ~20 ms num Wi-Fi doméstico saudável, e nenhum atraso adicionado pelo código
  além de um intervalo de leitura de entrada do emulador.
- O número aparece no celular e na janela do Dolphin; acima de ~50 ms fica
  destacado, para ficar claro quando o problema é a rede.
- Fora do nosso controle e documentado para o usuário: atraso da TV (usar
  "modo jogo") e Wi-Fi congestionado (preferir 5 GHz).
- Se, depois de pronto, o TCP se mostrar o gargalo em redes ruins, a
  alternativa a avaliar é WebRTC DataChannel sem retransmissão. Não faz parte
  desta versão.

## Erros e casos de borda

- Sensores negados ou inexistentes no celular: a página explica e continua
  funcionando só com botões.
- Porta ocupada: a janela mostra o erro e deixa escolher outra porta.
- Firewall do sistema bloqueando conexões de entrada: mensagem na janela
  orientando a permitir.
- Mesmo celular abrindo duas abas: a conexão mais nova assume a vaga.
- Desligar o recurso ou sair do Dolphin: o servidor para e os devices são
  removidos. Fechar a janela mantém tudo funcionando.

## Testes

- Testes unitários (`Source/UnitTests/`) para o que é lógica pura: handshake
  e framing do WebSocket, decodificação do frame de entrada, e o gerenciador
  de vagas (ordem de chegada, reconexão na mesma vaga, sala cheia, liberar).
- Verificação manual: iPhone e Android reais, 1 e depois 4 ao mesmo tempo,
  tênis e boliche do Wii Sports, bloqueio de tela no meio da partida, e
  leitura do atraso exibido.

## Decisões do usuário

- Uso local, só neste fork.
- QR code + navegador, sem aplicativo.
- Vaga pela ordem de quem escaneia.
- Reconexão devolve a mesma vaga.
- Foco em jogos de movimento; atraso é o critério de sucesso.

## Decisões do autor do design (podem ser vetadas)

- Tela "botões gigantes" (o usuário ficou entre ela e a fiel ao controle).
- Servidor dentro do Dolphin, como backend de entrada, em vez de um programa
  separado falando com os backends DSU/Pipes existentes.
- HTTPS autoassinado com `mbedtls`; WebSocket feito à mão; qrcodegen vendorizado.
- Mapeamento automático por perfil de entrada.
- Mira por giroscópio usando o `IMUPoint` que já existe.
- Vaga reservada indefinidamente até ser liberada manualmente ou o recurso
  ser desligado.
- Vibração incluída (só Android); Nunchuk, tela deitada e som de fora.
- Meta numérica de atraso (~20 ms de rede).

## Deixado para quem implementa

- Formato exato dos frames e nomes internos de classes.
- Página embutida no binário ou lida de `Data/Sys/`.
- Porta padrão.
- Visual final da página, respeitando o layout descrito.
- Opção de CMake e detalhes de integração do `Externals/`.
- Geração do certificado: não foi verificado se o `mbedtls` embutido está
  compilado com escrita de X.509 e modo servidor TLS. Confirmar primeiro; se
  não estiver, habilitar na configuração do `Externals/mbedtls` (mudança de
  build do host, permitida).

## Referências no código

- Modelo de backend com thread de rede: `ControllerInterface/DualShockUDPClient/`.
- Registro de backends: `ControllerInterface/ControllerInterface.cpp`.
- Perfil existente que usa os grupos de movimento:
  `Data/Sys/Profiles/Wiimote/Wii Remote with MotionPlus Pointing.ini`.
- Carga de perfis: `InputCommon/InputConfig.h`, `ControllerEmu::LoadConfig`.
- Fonte de cada Wii Remote: `Core/Config/WiimoteSettings.h` (`WIIMOTE_n_SOURCE`).

## Adendos (2026-11-16, depois de jogar)

- **Dois modos, trocados só por botão:** vertical (mira e movimento) e horizontal
  (Wii Remote deitado, para Mario Kart e jogos de arcade). A inclinação do celular
  nunca troca o modo; o horizontal é desenhado girado numa página em retrato, com a
  trava de rotação do iPhone ligada.
- **A + B:** no modo vertical, A e B ficam encostados com uma faixa "A + B" entre
  eles, e o dedo pode deslizar de um para o outro sem levantar.
- **Rotação sem perdas:** cada amostra de movimento leva a sua duração; o Dolphin
  soma toda a rotação recebida, por canal de leitura, em vez de usar só o último
  quadro. Entre duas leituras vale a amostra de maior aceleração.
- **Rede:** o servidor escuta em IPv4 e IPv6 (roteamento do iPhone é só IPv6) e só
  aceita conexões das sub-redes locais do computador.
- **Liberar:** o servidor avisa o celular, que não reconecta sozinho.
- **Limites conhecidos:** o Safari entrega ~60 amostras por segundo (um Wii Remote
  real, 100–200) e o celular não sabe a própria posição no espaço — o Wii Remote
  original também não sabia.

## Adendo: som e vibração no celular

- **Som do alto-falante do Wii Remote.** O áudio que o jogo manda para o alto-falante do
  controle N toca no celular da vaga N. O desvio fica no mixer de áudio do Dolphin
  (`Mixer::SetWiimoteSpeakerSink`), fora do código do console emulado: o mixer oferece as
  amostras ao celular e, se houver um celular na vaga, não as toca no computador (como no
  Wii, o som sai só do controle). Sem celular na vaga, nada muda. Mensagem `0x87`: volume
  (0–255), taxa em Hz (u16) e até 56 amostras s16 mono. A página reamostra para a taxa do
  aparelho, agenda com 60 ms de folga e descarta áudio se acumular mais de 0,3 s.
- **Vibração.** Android usa a API de vibração. O iPhone não oferece vibração a páginas web:
  lá a vibração vira um zumbido no alto-falante, uma moldura na tela e, onde o sistema
  permitir, os toques do motor háptico disparados por um controle do tipo interruptor.
- O som só começa depois do toque em "Entrar" (exigência dos navegadores) e volta com
  qualquer toque depois de uma interrupção.

## Adendo: puxar e empurrar o controle

Alguns jogos (sinuca do Wii Play: "pull the Wii Remote straight back") leem a distância do
controle até a TV pela câmera de infravermelho. O celular não mede posição, mas num gesto
curto a aceleração sem gravidade (`event.acceleration`), integrada duas vezes, diz quanto a
mão andou. A página mantém essa estimativa com esquecimento (desconta um desvio lento; a
velocidade e a distância voltam a zero em cerca de um segundo com a mão parada) e a envia
como sétimo valor do quadro de entrada (32 bytes), em metros, positivo para a frente.
O dispositivo expõe `Push` e `Pull` (0 a 1, cheio em 15 cm) e o perfil os liga a
`Swing/Forward` e `Swing/Backward`, que deslocam o Wii Remote emulado em profundidade (até
50 cm). A aceleração e a rotação continuam vindo dos sensores reais.

Ajustes no celular: botão ⚙ abre um painel com liga/desliga da vibração e volume do som do
controle; a vibração simulada (iPhone) começa desligada.

## Adendo: sensibilidade nos ajustes do celular

O painel ⚙ ganhou dois ajustes, salvos no aparelho, em passos de 10 %:

- **Sensibilidade da mira (30 %–200 %).** A página envia o valor ao Dolphin (mensagem `0x05`)
  ao entrar e a cada mudança. A janela aplica ao ponteiro por giroscópio do Wii Remote daquela
  vaga, alargando o campo de visão da câmera emulada (em tangente) e o alcance de giro, sem
  alterar os dados do giroscópio que os jogos de MotionPlus leem. Vale só enquanto o Wii
  Remote está mapeado para o celular e fora do netplay; não é gravado na configuração.
- **Sensibilidade do puxão (50 %–200 %).** Escala, na própria página, o deslocamento
  frente/trás enviado.

## Adendo: Nunchuk

Terceiro layout da página (o botão de modo passa por Vertical → Horizontal → Nunchuk). O
celular é segurado deitado com as duas mãos, topo para a esquerda:

- **Esquerda:** a área inteira é a alavanca (o centro é onde o polegar encosta; deflexão
  total a ~1/3 da área), com C e Z acima.
- **Meio:** −, Home, +, direcional, 1, 2, "Sacudir" (sacode o Nunchuk) e "Mira" (recentrar).
- **Direita:** B e A empilhados.

Enquanto esse layout está na tela, cada quadro de entrada (agora 34 bytes: + alavanca X/Y em
s8) leva o bit `NunchukAttached`; o dispositivo expõe `Attached Extension` (0/1) e o perfil
usa `Extension = \`Attached Extension\``, então o Nunchuk só fica plugado nesse layout — jogos
como Mario Kart mudam de esquema quando há Nunchuk. Nesse modo os eixos de movimento são
outros (cima = borda direita do celular, esquerda = topo, frente = costas do aparelho), para
o ponteiro e os gestos continuarem valendo com o celular nas duas mãos. O Nunchuk emulado não
tem sensor de movimento próprio: jogos que pedem balançar as duas mãos separadas não
funcionam; "Sacudir" cobre os que só pedem sacudida.

## Adendo: servidor ligado sozinho e controle na tela de início

- **Servidor ligado sozinho.** A janela "Controles por celular" passa a existir desde a
  abertura do Dolphin (criada pela janela principal) e ganhou um item no menu Ferramentas.
  Ligar o servidor grava `phoneremote/autostart`; na abertura seguinte ele sobe sozinho, sem
  repetir a pergunta sobre o mapeamento. Desligar na janela desfaz.
- **Controle na tela de início do celular.** A página declara-se como aplicativo de tela
  cheia (ícone, título, barra de status translúcida). Para o atalho continuar valendo:
  o código de pareamento fica gravado (`pairing_token`, só o dono lê) e é o mesmo entre
  reinícios; a página copia o código de `#t=` para `?t=`; e a lista de endereços inclui o nome
  Bonjour do computador (`nome.local`), que não muda com o IP.
- Risco conhecido: o certificado é autoassinado e o iPhone pode recusar abrir a página
  em tela cheia sem a confirmação que o Safari oferece. Só o teste no aparelho diz.
- Imagem em 16:9 no monitor ultrawide: descartado a pedido do usuário.

## Fora do escopo, por decisão do usuário

- Nunchuk feito com um segundo celular: não será implementado. Jogos que dependem do
  movimento do próprio Nunchuk (boxe do Wii Sports; arco e flecha, ciclismo e jet ski do
  Wii Sports Resort) ficam sem suporte.
- Aplicativo nativo para iPhone (vibração real): descartado pelo trabalho de instalação.
- Ajuste de imagem para monitor ultrawide: descartado.
