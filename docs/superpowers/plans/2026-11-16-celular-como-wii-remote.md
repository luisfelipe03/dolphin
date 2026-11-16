# Celular como Wii Remote — Plano de Implementação

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Até 4 celulares na rede local viram Wii Remotes do Dolphin: escaneiam um QR code, abrem uma página no navegador e enviam botões, acelerômetro e giroscópio com baixo atraso.

**Architecture:** Um novo backend de entrada `PhoneRemote` em `InputCommon` é dono de um servidor HTTPS+WebSocket local (mbedtls) e expõe um `ciface::Core::Device` por vaga. A página do celular vive em `Data/Sys/PhoneRemote/`. Uma janela Qt mostra QR code e vagas e aplica um perfil de mapeamento ao Wii Remote emulado de cada vaga. Nada em `WiimoteEmu/` é alterado.

**Tech Stack:** C++ (padrão do projeto), mbedtls 2.28 (já em `Externals/`, com `SSL_SRV_C`, `X509_CRT_WRITE_C`, `NET_C` habilitados), Qt 6 Widgets, gtest, HTML/CSS/JS sem framework, qrcodegen (Nayuki, MIT) vendorizado.

**Spec:** `docs/superpowers/specs/2026-11-16-celular-como-wii-remote-design.md`

## Global Constraints

- **Não editar nada em `Source/Core/Core/HW/`, `Source/Core/Core/IOS/` nem qualquer código de comportamento do console emulado.** Só host: `InputCommon`, `DolphinQt`, `Externals`, `Data`, `Source/UnitTests`, CMake. Se uma tarefa parecer exigir isso, pare e avise.
- Trabalho local neste fork. Sem push, sem PR.
- Criar a branch `phone-remote` a partir de `master` antes do primeiro commit.
- Toda mensagem de commit começa com 🤖 e termina com a linha `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`. Exemplo de assunto: `🤖 InputCommon: Add PhoneRemote wire protocol`.
- Arquivos novos de C++ começam com
  `// Copyright 2026 Dolphin Emulator Project` / `// SPDX-License-Identifier: GPL-2.0-or-later`.
- Formatar com clang-format 19.1 (`Tools/lint.sh`) antes de cada commit; seguir `Contributing.md`.
- Plataforma: o recurso compila só em `UNIX AND NOT ANDROID` (macOS e Linux), atrás de `-DCIFACE_USE_PHONE_REMOTE`. Decisão do plano: Windows fica de fora porque o usuário roda em macOS.
- Namespace: `ciface::PhoneRemote`. Diretório: `Source/Core/InputCommon/ControllerInterface/PhoneRemote/`.
- Constantes fixas: 4 vagas; porta padrão `8443`; fonte do device `PhoneRemote`; nome do device da vaga N (0–3) `Phone <N+1>`, de modo que o identificador completo seja `PhoneRemote/0/Phone <N+1>`.
- Latência: `TCP_NODELAY` em toda conexão aceita; nenhuma fila de entrada — só o último frame vale.
- Build e testes (a partir da raiz):
  - configurar uma vez: `cmake -S . -B build -G Ninja` (sem Ninja: omitir `-G Ninja`)
  - testes: `cmake --build build --target tests && build/Binaries/Tests/tests --gtest_filter='PhoneRemote*'`
  - app: `cmake --build build --target dolphin-emu`

## Review Focus

Entradas que o spec implica, mas não detalha, em ordem de probabilidade de morder:

1. Celular some sem fechar o TCP (Wi-Fi caiu, tela bloqueou): o servidor precisa notar sozinho e soltar o controle. → Tarefa 6, teste `SilentClientBecomesReconnecting`.
2. Frame de entrada com `NaN`, infinito ou valores absurdos: não pode chegar ao emulador. → Tarefa 1, teste `InputRejectsNonFinite` / `InputClampsRange`.
3. Frame WebSocket malformado (sem máscara, tamanho ≥ 126, truncado): fecha a conexão, sem travar nem ler fora do buffer. → Tarefa 2, testes `Rejects*`.
4. Pedido HTTP por caminho fora da lista (`/../../etc/passwd`, `/app.js/..`): 404, nunca lê arquivo arbitrário. → Tarefa 4, teste `UnknownPathsAre404`.
5. Cliente que conecta e fica mudo (não completa TLS ou não manda `Hello`): não pode prender uma vaga nem bloquear os outros. → Tarefa 6, teste `StalledHandshakeDoesNotBlockOthers`.

---

## Estrutura de arquivos

Em `Source/Core/InputCommon/ControllerInterface/PhoneRemote/`:

| Arquivo | Responsabilidade |
|---|---|
| `Protocol.h/.cpp` | Tipos e codificação das mensagens binárias celular↔Dolphin. Lógica pura. |
| `WebSocket.h/.cpp` | Chave de aceite do handshake e codec de frames RFC 6455. Lógica pura. |
| `SlotManager.h/.cpp` | Quem ocupa qual vaga; reconexão; sala cheia. Lógica pura, sem threads. |
| `Http.h/.cpp` | Parse do cabeçalho do pedido e roteamento por lista fixa. Lógica pura. |
| `Certificate.h/.cpp` | Gera/carrega certificado autoassinado e chave em disco. |
| `SlotIO.h` | Estado compartilhado, seguro entre threads, entre a rede e o device de uma vaga. |
| `Server.h/.cpp` | Listener TLS, threads de conexão, cola tudo acima. |
| `PhoneRemote.h/.cpp` | `Device`, `InputBackend`, e a API pública usada pelo Qt. |

Fora dali:

- `Data/Sys/PhoneRemote/index.html`, `app.js`, `style.css` — página do celular.
- `Data/Sys/Profiles/Wiimote/Phone Remote.ini` — perfil de mapeamento.
- `Externals/qrcodegen/` — `qrcodegen.cpp`, `qrcodegen.hpp`, `CMakeLists.txt`, licença.
- `Source/Core/DolphinQt/Config/PhoneRemoteWindow.h/.cpp` — janela.
- `Source/UnitTests/InputCommon/` — testes (`CMakeLists.txt` + um `*Test.cpp` por unidade).
- Modificados: `Source/Core/InputCommon/CMakeLists.txt`, `ControllerInterface/ControllerInterface.cpp`, `Source/UnitTests/CMakeLists.txt`, `Source/Core/DolphinQt/CMakeLists.txt`, `DolphinQt/Config/WiimoteControllersWidget.cpp/.h`, `Externals/licenses.md`, CMake raiz (para `qrcodegen`).

---

### Task 1: Protocolo binário

**Files:**
- Create: `PhoneRemote/Protocol.h`, `PhoneRemote/Protocol.cpp`
- Create: `Source/UnitTests/InputCommon/CMakeLists.txt`, `Source/UnitTests/InputCommon/PhoneRemoteProtocolTest.cpp`
- Modify: `Source/UnitTests/CMakeLists.txt` (adicionar `add_subdirectory(InputCommon)`), `Source/Core/InputCommon/CMakeLists.txt`

**Interfaces — Produces:**

```cpp
namespace ciface::PhoneRemote
{
using ClientId = std::array<u8, 16>;

enum Button : u16 { A = 1 << 0, B = 1 << 1, One = 1 << 2, Two = 1 << 3, Minus = 1 << 4,
                    Plus = 1 << 5, Home = 1 << 6, Up = 1 << 7, Down = 1 << 8,
                    Left = 1 << 9, Right = 1 << 10, Recenter = 1 << 11 };

constexpr float NEUTRAL_ACCEL_UP = 9.80665f;  // celular parado, tela para cima
constexpr float MAX_ACCEL = 160.0f;           // ~16 g
constexpr float MAX_GYRO = 35.0f;             // ~2000 graus/s

struct InputFrame
{
  u16 buttons = 0;
  // m/s^2, já nos eixos do Wii Remote. Positivo = Up / Left / Forward.
  float accel_up = NEUTRAL_ACCEL_UP, accel_left = 0, accel_forward = 0;
  // rad/s. Positivo = Pitch Up / Roll Left / Yaw Left.
  float gyro_pitch_up = 0, gyro_roll_left = 0, gyro_yaw_left = 0;
};

struct Hello { ClientId id; };
struct Ping { u32 nonce; };
struct Rtt { u16 ms; };
using ClientMessage = std::variant<Hello, InputFrame, Ping, Rtt>;

// nullopt para tipo desconhecido, tamanho errado ou valor não finito.
std::optional<ClientMessage> ParseClientMessage(std::span<const u8> payload);

std::vector<u8> BuildSlot(u8 slot);       // {0x81, slot}
std::vector<u8> BuildFull();              // {0x82}
std::vector<u8> BuildRumble(bool on);     // {0x83, on}
std::vector<u8> BuildPong(u32 nonce);     // {0x84, nonce LE}
std::vector<u8> BuildReplaced();          // {0x85}
}
```

Formato cliente→servidor (little-endian, primeiro byte é o tipo):

| Tipo | Corpo | Tamanho total |
|---|---|---|
| `0x01` Hello | 16 bytes de id | 17 |
| `0x02` Input | `u8` reservado, `u16` buttons, 6 × `f32` na ordem dos campos de `InputFrame` | 28 |
| `0x03` Ping | `u32` nonce | 5 |
| `0x04` Rtt | `u16` ms | 3 |

- [ ] **Step 1: Scaffolding de CMake.** Em `InputCommon/CMakeLists.txt`, bloco `if(UNIX AND NOT ANDROID)` que adiciona os fontes de `PhoneRemote/` com `target_sources`, define `-DCIFACE_USE_PHONE_REMOTE` e liga `MbedTLS::mbedtls` como `PRIVATE`. Em `Source/UnitTests/InputCommon/CMakeLists.txt`, `add_dolphin_test(PhoneRemoteProtocolTest PhoneRemoteProtocolTest.cpp)` dentro do mesmo `if`.

- [ ] **Step 2: Escrever os testes que falham**

```cpp
TEST(PhoneRemoteProtocol, ParsesHello)        // 0x01 + bytes 0..15 → Hello com id == {0,1,...,15}
TEST(PhoneRemoteProtocol, ParsesInput)
// buttons = A|Recenter (0x0801), floats {1.5, -2.0, 3.0, 0.25, -0.5, 0.75}
// → InputFrame com exatamente esses valores nos campos, na ordem declarada
TEST(PhoneRemoteProtocol, ParsesPingAndRtt)   // nonce 0xAABBCCDD; ms 37
TEST(PhoneRemoteProtocol, RejectsWrongSize)   // Input com 27 e com 29 bytes → nullopt; payload vazio → nullopt
TEST(PhoneRemoteProtocol, RejectsUnknownType) // {0x7F} → nullopt
TEST(PhoneRemoteProtocol, InputRejectsNonFinite) // qualquer float NaN ou +inf → nullopt
TEST(PhoneRemoteProtocol, InputClampsRange)
// accel 1000 → MAX_ACCEL; accel -1000 → -MAX_ACCEL; gyro 100 → MAX_GYRO
TEST(PhoneRemoteProtocol, InputMasksUnknownButtonBits) // buttons 0xFFFF → 0x0FFF
TEST(PhoneRemoteProtocol, BuildsServerMessages)
// BuildSlot(2) == {0x81, 2}; BuildFull() == {0x82}; BuildRumble(true) == {0x83, 1};
// BuildPong(0xAABBCCDD) == {0x84, 0xDD, 0xCC, 0xBB, 0xAA}; BuildReplaced() == {0x85}
TEST(PhoneRemoteProtocol, DefaultFrameIsNeutral)
// InputFrame{} tem buttons 0, accel_up == NEUTRAL_ACCEL_UP, demais 0
```

- [ ] **Step 3: Rodar e ver falhar** — comando de testes das Global Constraints. Esperado: erro de compilação/link (símbolos inexistentes).
- [ ] **Step 4: Implementar `Protocol.cpp`** conforme a tabela e as assinaturas.
- [ ] **Step 5: Rodar e ver passar** — esperado: todos os `PhoneRemoteProtocol.*` PASS.
- [ ] **Step 6: Commit** — `🤖 InputCommon: Add PhoneRemote wire protocol`

---

### Task 2: Codec de WebSocket

**Files:**
- Create: `PhoneRemote/WebSocket.h`, `PhoneRemote/WebSocket.cpp`
- Test: `Source/UnitTests/InputCommon/PhoneRemoteWebSocketTest.cpp`

**Interfaces — Produces:**

```cpp
namespace ciface::PhoneRemote::WebSocket
{
enum class Opcode : u8 { Text = 0x1, Binary = 0x2, Close = 0x8, Ping = 0x9, Pong = 0xA };
constexpr size_t MAX_PAYLOAD = 125;

// base64(SHA1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"))
std::string ComputeAcceptKey(std::string_view sec_websocket_key);

struct Frame { Opcode opcode; std::vector<u8> payload; };
enum class DecodeStatus { NeedMoreData, Ok, ProtocolError };
struct DecodeResult { DecodeStatus status; Frame frame; size_t consumed; };

// Decodifica um frame cliente→servidor do início de `buffer`.
DecodeResult DecodeClientFrame(std::span<const u8> buffer);

// Frame servidor→cliente: FIN=1, sem máscara. payload.size() <= MAX_PAYLOAD.
std::vector<u8> EncodeServerFrame(Opcode opcode, std::span<const u8> payload);
}
```

Regras de `DecodeClientFrame` → `ProtocolError`: bit MASK ausente; FIN = 0 (não aceitamos fragmentação); qualquer bit RSV ligado; opcode fora do enum; campo de tamanho ≥ 126. Todas as nossas mensagens cabem em 125 bytes, então tamanhos estendidos não são implementados. Usar `Common::SHA1` (`Common/Crypto/SHA1.h`) e `mbedtls_base64_encode`.

- [ ] **Step 1: Escrever os testes que falham**

```cpp
TEST(PhoneRemoteWebSocket, AcceptKeyMatchesRfcExample)
// ComputeAcceptKey("dGhlIHNhbXBsZSBub25jZQ==") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo="
TEST(PhoneRemoteWebSocket, DecodesMaskedBinaryFrame)
// bytes {0x82, 0x83, 0x01,0x02,0x03,0x04, 0x11^0x01, 0x22^0x02, 0x33^0x03}
// → Ok, opcode Binary, payload {0x11,0x22,0x33}, consumed 9
TEST(PhoneRemoteWebSocket, NeedsMoreDataOnTruncation)
// cada prefixo próprio (0..8 bytes) do frame acima → NeedMoreData, consumed 0
TEST(PhoneRemoteWebSocket, DecodesTwoFramesBackToBack)
// dois frames concatenados: 1ª chamada consome só o primeiro
TEST(PhoneRemoteWebSocket, RejectsUnmaskedFrame)      // {0x82, 0x01, 0xAA} → ProtocolError
TEST(PhoneRemoteWebSocket, RejectsExtendedLength)     // segundo byte 0xFE e 0xFF → ProtocolError
TEST(PhoneRemoteWebSocket, RejectsFragmentedFrame)    // primeiro byte 0x02 → ProtocolError
TEST(PhoneRemoteWebSocket, RejectsReservedBitsAndUnknownOpcode) // 0xC2, 0x83 → ProtocolError
TEST(PhoneRemoteWebSocket, EncodesServerFrame)
// EncodeServerFrame(Binary, {0x81, 0x02}) == {0x82, 0x02, 0x81, 0x02}
```

- [ ] **Step 2: Rodar e ver falhar.**
- [ ] **Step 3: Implementar `WebSocket.cpp`.**
- [ ] **Step 4: Rodar e ver passar.**
- [ ] **Step 5: Commit** — `🤖 InputCommon: Add PhoneRemote WebSocket codec`

---

### Task 3: Gerenciador de vagas

**Files:**
- Create: `PhoneRemote/SlotManager.h`, `PhoneRemote/SlotManager.cpp`
- Test: `Source/UnitTests/InputCommon/PhoneRemoteSlotManagerTest.cpp`

**Interfaces:**
- Consumes: `ClientId` (Task 1).
- Produces:

```cpp
namespace ciface::PhoneRemote
{
constexpr int NUM_SLOTS = 4;
enum class SlotState { Free, Connected, Reconnecting };

struct JoinResult
{
  std::optional<int> slot;  // nullopt = sala cheia
  bool was_connected;       // true: já havia conexão viva com esse id (outra aba)
};

class SlotManager  // sem sincronização própria; o Server protege com mutex
{
public:
  JoinResult Join(const ClientId& id);
  void MarkDisconnected(int slot);  // Connected -> Reconnecting; ignora outros estados
  void Release(int slot);           // -> Free e esquece o id
  void ReleaseAll();
  SlotState GetState(int slot) const;
};
}
```

Regra de `Join`: id já dono de uma vaga (Connected ou Reconnecting) → mesma vaga, estado Connected. Senão, menor vaga `Free`. Senão, cheio. Vagas `Reconnecting` continuam reservadas.

- [ ] **Step 1: Escrever os testes que falham**

```cpp
TEST(PhoneRemoteSlotManager, AssignsInArrivalOrder)      // ids a,b,c,d → vagas 0,1,2,3
TEST(PhoneRemoteSlotManager, FifthClientIsFull)          // 5º id → slot == nullopt
TEST(PhoneRemoteSlotManager, ReconnectKeepsSlot)
// a→0, b→1; MarkDisconnected(0); GetState(0)==Reconnecting; Join(a) → slot 0, was_connected false
TEST(PhoneRemoteSlotManager, ReservedSlotIsNotGivenAway)
// a→0; MarkDisconnected(0); Join(b) → slot 1
TEST(PhoneRemoteSlotManager, SecondTabTakesOver)         // Join(a) duas vezes → slot 0, was_connected true
TEST(PhoneRemoteSlotManager, ReleaseFreesLowestSlotFirst)
// a,b,c ocupam 0,1,2; Release(1); Release(0); Join(d) → 0; Join(a) → 1 (id foi esquecido)
TEST(PhoneRemoteSlotManager, ReleaseAllFreesEverything)
TEST(PhoneRemoteSlotManager, MarkDisconnectedOnFreeSlotIsNoOp)
```

- [ ] **Step 2: Rodar e ver falhar.**
- [ ] **Step 3: Implementar.**
- [ ] **Step 4: Rodar e ver passar.**
- [ ] **Step 5: Commit** — `🤖 InputCommon: Add PhoneRemote slot manager`

---

### Task 4: Pedido HTTP e roteamento

**Files:**
- Create: `PhoneRemote/Http.h`, `PhoneRemote/Http.cpp`
- Test: `Source/UnitTests/InputCommon/PhoneRemoteHttpTest.cpp`

**Interfaces — Produces:**

```cpp
namespace ciface::PhoneRemote::Http
{
constexpr size_t MAX_HEAD_SIZE = 8192;

struct Request
{
  std::string method;
  std::string path;                               // sem query string
  std::map<std::string, std::string> headers;     // nomes em minúsculas
};

enum class ParseStatus { NeedMoreData, Ok, BadRequest };
struct ParseResult { ParseStatus status; Request request; size_t consumed; };
// Procura "\r\n\r\n". Acima de MAX_HEAD_SIZE sem terminador → BadRequest.
ParseResult ParseRequestHead(std::string_view buffer);

struct StaticFile { std::string_view file_name; std::string_view content_type; };
// Lista fixa. Qualquer outro caminho → nullopt.
std::optional<StaticFile> ResolveStaticFile(std::string_view path);

bool IsWebSocketUpgrade(const Request& request);  // GET /ws + Upgrade: websocket + Sec-WebSocket-Key presente

std::string BuildResponseHead(int status, std::string_view content_type, size_t content_length);
std::string BuildUpgradeResponse(std::string_view accept_key);  // 101 Switching Protocols
}
```

Lista fixa de `ResolveStaticFile`:

| Caminho | Arquivo | Content-Type |
|---|---|---|
| `/` | `index.html` | `text/html; charset=utf-8` |
| `/app.js` | `app.js` | `text/javascript; charset=utf-8` |
| `/style.css` | `style.css` | `text/css; charset=utf-8` |

`BuildResponseHead` sempre inclui `Cache-Control: no-store` e `Connection: close`.

- [ ] **Step 1: Escrever os testes que falham**

```cpp
TEST(PhoneRemoteHttp, ParsesGetWithHeaders)
// "GET /app.js?v=2 HTTP/1.1\r\nHost: x\r\nUpGrade: WebSocket\r\n\r\nrest"
// → Ok, method "GET", path "/app.js", headers["upgrade"]=="WebSocket", consumed == tamanho até o fim do "\r\n\r\n"
TEST(PhoneRemoteHttp, NeedsMoreDataWithoutTerminator)
TEST(PhoneRemoteHttp, OversizedHeadIsBadRequest)   // 9000 bytes sem "\r\n\r\n"
TEST(PhoneRemoteHttp, GarbageIsBadRequest)         // "\x16\x03\x01...\r\n\r\n" e "GET\r\n\r\n"
TEST(PhoneRemoteHttp, ResolvesKnownFiles)          // os três caminhos da tabela
TEST(PhoneRemoteHttp, UnknownPathsAre404)
// "/../../etc/passwd", "/app.js/..", "/index.html", "//", "/%2e%2e/x", "" → nullopt
TEST(PhoneRemoteHttp, DetectsWebSocketUpgrade)
// GET /ws com Upgrade: websocket e Sec-WebSocket-Key → true;
// sem a chave, com path "/", ou com método POST → false
TEST(PhoneRemoteHttp, UpgradeResponseContainsAcceptKey)
// contém "HTTP/1.1 101", "Upgrade: websocket", "Sec-WebSocket-Accept: abc"
```

- [ ] **Step 2: Rodar e ver falhar.**
- [ ] **Step 3: Implementar.**
- [ ] **Step 4: Rodar e ver passar.**
- [ ] **Step 5: Commit** — `🤖 InputCommon: Add PhoneRemote HTTP request handling`

---

### Task 5: Certificado autoassinado

**Files:**
- Create: `PhoneRemote/Certificate.h`, `PhoneRemote/Certificate.cpp`
- Test: `Source/UnitTests/InputCommon/PhoneRemoteCertificateTest.cpp`

**Interfaces — Produces:**

```cpp
namespace ciface::PhoneRemote
{
struct CertificatePair { std::string cert_pem; std::string key_pem; };

// Gera chave EC P-256 e certificado autoassinado: CN "Dolphin Phone Remote",
// válido de agora até 397 dias, assinado com SHA-256.
std::optional<CertificatePair> GenerateCertificate();

// Lê <dir>/cert.pem e <dir>/key.pem. Se faltarem, não parsearem ou o
// certificado expirar em menos de 7 dias, gera novos e grava em <dir>.
std::optional<CertificatePair> LoadOrCreateCertificate(const std::string& dir);
}
```

O chamador de produção (Task 6) passa `File::GetUserPath(D_CONFIG_IDX) + "PhoneRemote/"`. Gravar `key.pem` com permissão `0600`. Usar as APIs `mbedtls_x509write_crt_*`, `mbedtls_pk_*`, `mbedtls_ctr_drbg_*` da versão 2.28.

- [ ] **Step 1: Escrever os testes que falham**

```cpp
TEST(PhoneRemoteCertificate, GeneratedPairParsesAndMatches)
// mbedtls_x509_crt_parse(cert_pem) == 0; mbedtls_pk_parse_key(key_pem) == 0;
// mbedtls_pk_check_pair(&crt.pk, &key) == 0; subject contém "CN=Dolphin Phone Remote"
TEST(PhoneRemoteCertificate, ValidityIs397Days)
// valid_to - valid_from, em dias, está entre 396 e 398
TEST(PhoneRemoteCertificate, LoadOrCreatePersistsAndReuses)
// em diretório temporário vazio: 1ª chamada cria os dois arquivos;
// 2ª chamada devolve cert_pem idêntico ao da 1ª
TEST(PhoneRemoteCertificate, CorruptFilesAreRegenerated)
// escrever "lixo" em cert.pem → chamada devolve par válido e sobrescreve o arquivo
```

- [ ] **Step 2: Rodar e ver falhar.**
- [ ] **Step 3: Implementar.**
- [ ] **Step 4: Rodar e ver passar.**
- [ ] **Step 5: Commit** — `🤖 InputCommon: Add PhoneRemote self-signed certificate`

---

### Task 6: Servidor

**Files:**
- Create: `PhoneRemote/SlotIO.h`, `PhoneRemote/Server.h`, `PhoneRemote/Server.cpp`
- Test: `Source/UnitTests/InputCommon/PhoneRemoteServerTest.cpp`

**Interfaces:**
- Consumes: tudo das Tasks 1–5.
- Produces:

```cpp
namespace ciface::PhoneRemote
{
// Estado de uma vaga compartilhado entre a thread de rede e o Device.
class SlotIO
{
public:
  void SetFrame(const InputFrame& frame);  // thread de rede
  void SetNeutral();                       // = SetFrame(InputFrame{})
  InputFrame GetFrame() const;             // thread de emulação; nunca bloqueia por E/S
  void SetRumble(bool on);                 // thread de emulação; chama o sink só quando o valor muda
  void SetRumbleSink(std::function<void(bool)> sink);  // Server instala/remove
};

struct SlotStatus { SlotState state = SlotState::Free; u16 rtt_ms = 0; };

struct ServerConfig
{
  u16 port = 8443;                 // 0 = porta efêmera (testes)
  std::string bind_address = "0.0.0.0";
  std::string web_root;            // diretório com index.html, app.js, style.css
  CertificatePair certificate;
};

class Server
{
public:
  // on_slot_change(slot, novo_estado) é chamado de uma thread do servidor a cada transição.
  Server(ServerConfig config, std::array<std::shared_ptr<SlotIO>, NUM_SLOTS> slots,
         std::function<void(int, SlotState)> on_slot_change);
  ~Server();                       // equivale a Stop()

  bool Start(std::string* error);  // false + mensagem se não conseguir escutar na porta
  void Stop();                     // fecha tudo, junta as threads, ReleaseAll
  u16 GetPort() const;             // porta real após Start
  std::array<SlotStatus, NUM_SLOTS> GetStatus() const;
  void ReleaseSlot(int slot);      // fecha a conexão da vaga, se houver, e libera
};
}
```

Decisões fixas:

- Sockets com `mbedtls_net_*`; TLS 1.2 com `mbedtls_ssl_*`. Uma thread de aceite e uma thread por conexão. No máximo 16 conexões simultâneas; acima disso a nova conexão é fechada na hora.
- `TCP_NODELAY` em cada socket aceito.
- Tempo limite de 5000 ms para completar TLS + cabeçalho HTTP + `Hello`. Estourou → fecha, sem tocar em vaga.
- Depois do `Hello`, 2000 ms sem receber nenhum frame → trata como queda: `MarkDisconnected`, `SetNeutral`, fecha.
- Fluxo de `/ws`: 101 → espera `Hello` → `Join` → responde `Slot` ou `Full` (e fecha). Se `was_connected`, a conexão antiga recebe `Replaced` e é fechada antes.
- `InputFrame` → `SlotIO::SetFrame`. `Ping` → `Pong` com o mesmo nonce. `Rtt` → guarda em `SlotStatus::rtt_ms`. Opcode `Ping` de WebSocket → `Pong`. `Close` ou `ProtocolError` ou mensagem que `ParseClientMessage` rejeita → fecha e trata como queda.
- Toda saída de vaga de `Connected` (queda, liberação, `Stop`) chama `SetNeutral`.
- Escritas numa conexão são protegidas por mutex (o sink de vibração escreve a partir de outra thread).
- Arquivos estáticos são lidos de `web_root` a cada pedido (permite editar a página sem recompilar). Arquivo ausente → 404.

- [ ] **Step 1: Escrever os testes que falham.** O arquivo de teste define um cliente auxiliar `TestClient` (mbedtls em modo cliente, `MBEDTLS_SSL_VERIFY_NONE`) com `Get(path)`, `UpgradeToWebSocket()`, `SendBinary(bytes)`, `ReadBinary(timeout_ms)`. Cada teste cria um `Server` com `port = 0`, `bind_address = "127.0.0.1"`, `web_root` num diretório temporário contendo os três arquivos com conteúdo conhecido, e `GenerateCertificate()`.

```cpp
TEST(PhoneRemoteServer, ServesIndexOverTls)
// Get("/") → status 200, corpo igual ao index.html do diretório temporário,
// cabeçalho Content-Type "text/html; charset=utf-8"
TEST(PhoneRemoteServer, UnknownPathIs404)               // Get("/../x") e Get("/nada") → 404
TEST(PhoneRemoteServer, HelloAssignsSlotZero)
// upgrade + Hello(id A) → ReadBinary == BuildSlot(0); GetStatus()[0].state == Connected;
// on_slot_change foi chamado com (0, Connected)
TEST(PhoneRemoteServer, InputReachesSlotIO)
// após Hello, enviar Input com buttons = A e accel_left = 2.5 →
// em até 500 ms slots[0]->GetFrame() tem buttons == A e accel_left == 2.5f
TEST(PhoneRemoteServer, PingIsAnsweredWithSameNonce)    // Ping(0x01020304) → BuildPong(0x01020304)
TEST(PhoneRemoteServer, RttIsReportedInStatus)          // Rtt(37) → GetStatus()[0].rtt_ms == 37
TEST(PhoneRemoteServer, FifthClientGetsFull)            // 4 Hellos distintos, o 5º lê BuildFull() e é fechado
TEST(PhoneRemoteServer, DisconnectReservesSlotAndGoesNeutral)
// cliente A manda Input com buttons = B, fecha o socket → em até 500 ms
// estado Reconnecting e GetFrame().buttons == 0; novo cliente com id A → BuildSlot(0)
TEST(PhoneRemoteServer, SecondTabReplacesFirst)
// dois clientes com o mesmo id: o primeiro lê BuildReplaced(); o segundo lê BuildSlot(0)
TEST(PhoneRemoteServer, SilentClientBecomesReconnecting)
// após Hello, não enviar nada → entre 2000 e 3000 ms o estado vira Reconnecting
TEST(PhoneRemoteServer, StalledHandshakeDoesNotBlockOthers)
// abrir um TCP cru e não enviar nada; ao mesmo tempo outro cliente faz Hello e recebe
// BuildSlot(0) em menos de 1000 ms; a vaga 1 continua Free
TEST(PhoneRemoteServer, MalformedFrameDropsConnection)
// após Hello, enviar frame WebSocket sem máscara → conexão fechada, estado Reconnecting
TEST(PhoneRemoteServer, RumbleIsPushedToClient)         // slots[0]->SetRumble(true) → cliente lê BuildRumble(true)
TEST(PhoneRemoteServer, ReleaseSlotFreesIt)
// ReleaseSlot(0) → cliente desconectado, estado Free; novo id → BuildSlot(0)
TEST(PhoneRemoteServer, StartFailsOnBusyPort)
// segundo Server na mesma porta real do primeiro → Start devolve false e error não vazio
TEST(PhoneRemoteServer, StopIsCleanWithClientsConnected) // Stop() retorna em menos de 2000 ms
```

- [ ] **Step 2: Rodar e ver falhar.**
- [ ] **Step 3: Implementar `SlotIO.h`** (mutex curto ao redor de um `InputFrame`; nenhuma E/S sob o mutex do frame).
- [ ] **Step 4: Implementar `Server.cpp`.**
- [ ] **Step 5: Rodar e ver passar** — todos os `PhoneRemoteServer.*`. Rodar três vezes seguidas para pegar flakiness de timing.
- [ ] **Step 6: Commit** — `🤖 InputCommon: Add PhoneRemote TLS/WebSocket server`

---

### Task 7: Device, backend e API pública

**Files:**
- Create: `PhoneRemote/PhoneRemote.h`, `PhoneRemote/PhoneRemote.cpp`
- Modify: `ControllerInterface/ControllerInterface.cpp` (include e `emplace_back` atrás de `#ifdef CIFACE_USE_PHONE_REMOTE`, junto aos de `DualShockUDPClient`, linhas ~33 e ~83)
- Test: `Source/UnitTests/InputCommon/PhoneRemoteDeviceTest.cpp`

**Interfaces:**
- Consumes: `SlotIO`, `Server`, `ServerConfig`, `SlotStatus`, `LoadOrCreateCertificate`.
- Produces:

```cpp
namespace ciface::PhoneRemote
{
constexpr char SOURCE_NAME[] = "PhoneRemote";

class Device final : public Core::Device
{
public:
  Device(int slot, std::shared_ptr<SlotIO> io);
  std::string GetName() const override;     // "Phone <slot+1>"
  std::string GetSource() const override;   // SOURCE_NAME
  std::optional<int> GetPreferredId() const override;  // 0
  int GetSortPriority() const override;     // -5, igual ao DSU
  Core::DeviceRemoval UpdateInput() override;  // copia io->GetFrame() para o snapshot local
};

std::unique_ptr<ciface::InputBackend> CreateInputBackend(ControllerInterface* controller_interface);

// API usada pelo Qt. Segura de qualquer thread. Sem backend vivo, Start devolve false.
struct Status
{
  bool running = false;
  u16 port = 0;
  std::array<SlotStatus, NUM_SLOTS> slots;
};
bool Start(u16 port, std::string* error);
void Stop();
Status GetStatus();
void ReleaseSlot(int slot);
std::vector<std::string> GetLocalIPv4Addresses();  // getifaddrs; exclui loopback
}
```

Entradas do `Device`, com estes nomes exatos: `A`, `B`, `1`, `2`, `-`, `+`, `Home`, `Up`, `Down`, `Left`, `Right`, `Recenter`, `Accel Up`, `Accel Down`, `Accel Left`, `Accel Right`, `Accel Forward`, `Accel Backward`, `Gyro Pitch Up`, `Gyro Pitch Down`, `Gyro Roll Left`, `Gyro Roll Right`, `Gyro Yaw Left`, `Gyro Yaw Right`. Saída: `Motor`.

- Botão: estado 1.0 se o bit está ligado, senão 0.0.
- Par de eixos: seguir o padrão do DSU (`DualShockUDPClient.cpp`, classes `AccelerometerInput`/`GyroInput`): `Accel Up` devolve `+accel_up`, `Accel Down` devolve `-accel_up`; idem para os demais pares. Entradas de movimento não são detectáveis (`IsDetectable() == false`), como no DSU.
- `Motor`: `SetState(s)` chama `io->SetRumble(s > 0.5)`.

Backend:

- É dono dos 4 `SlotIO` e, enquanto ligado, do `Server`. `Start` usa `web_root = File::GetSysDirectory() + "PhoneRemote/"` e `LoadOrCreateCertificate(File::GetUserPath(D_CONFIG_IDX) + "PhoneRemote/")`.
- `on_slot_change`: transição `Free → Connected` → `AddDevice(std::make_shared<Device>(slot, io))`. Transição `→ Free` → `RemoveDevice` do device daquela vaga. `Reconnecting` não mexe no device.
- `PopulateDevices()`: remove todos os devices de fonte `PhoneRemote` e readiciona um por vaga não-`Free`.
- `Stop` e o destrutor removem todos os devices da fonte.
- As funções livres alcançam o backend vivo por um ponteiro estático protegido por mutex.

- [ ] **Step 1: Escrever os testes que falham**

```cpp
TEST(PhoneRemoteDevice, NameAndSource)
// Device(2, io): GetName()=="Phone 3", GetSource()=="PhoneRemote", GetPreferredId()==0
TEST(PhoneRemoteDevice, ExposesAllControls)
// para cada nome da lista acima: FindInput(nome) != nullptr; FindOutput("Motor") != nullptr
TEST(PhoneRemoteDevice, ButtonsFollowFrameAfterUpdateInput)
// io->SetFrame({buttons = A | Right}); antes de UpdateInput, "A" == 0;
// depois: "A"==1, "Right"==1, "B"==0
TEST(PhoneRemoteDevice, MotionPairsAreSigned)
// frame accel_up=3, gyro_yaw_left=-2 → "Accel Up"==3, "Accel Down"==-3,
// "Gyro Yaw Left"==-2, "Gyro Yaw Right"==2
TEST(PhoneRemoteDevice, NeutralFrameReportsGravityOnly)
// io->SetNeutral() → "Accel Up"==NEUTRAL_ACCEL_UP, todos os botões 0, giroscópio 0
TEST(PhoneRemoteDevice, MotorDrivesRumbleSink)
// sink grava chamadas; SetState(1.0) → [true]; SetState(1.0) de novo → sem nova chamada; SetState(0) → [true,false]
TEST(PhoneRemoteApi, StartWithoutBackendFails)   // Start(8443, &err) == false; GetStatus().running == false
```

- [ ] **Step 2: Rodar e ver falhar.**
- [ ] **Step 3: Implementar `PhoneRemote.cpp` e registrar o backend.**
- [ ] **Step 4: Rodar e ver passar**, e compilar o app: `cmake --build build --target dolphin-emu`. Esperado: build sem erros.
- [ ] **Step 5: Commit** — `🤖 InputCommon: Add PhoneRemote input backend`

---

### Task 8: Página do celular

**Files:**
- Create: `Data/Sys/PhoneRemote/index.html`, `Data/Sys/PhoneRemote/app.js`, `Data/Sys/PhoneRemote/style.css`

**Interfaces — Consumes:** o protocolo da Task 1 (tabela de bytes e bits de botão) e as rotas da Task 4 (`/`, `/app.js`, `/style.css`, `wss://<host>/ws`).

Comportamento fixo:

- **Tela de entrada:** um botão "Entrar". No toque: chama `DeviceMotionEvent.requestPermission()` quando existir (iOS); pede Wake Lock (`navigator.wakeLock.request('screen')`, repetindo em `visibilitychange`); abre o WebSocket. Sensor negado ou ausente → aviso "Sem sensor de movimento: só os botões vão funcionar" e segue.
- **Pareamento:** o código vem no fragmento da URL do QR (`#t=<código>`). A página lê `location.hash`, guarda o código e conecta em `wss://<host>/ws?t=<código>`. Sem código no endereço → tela "Escaneie o QR code na TV". Resposta 403 do servidor (código antigo, servidor religado) → mesma tela, sem reconectar em loop.
- **Identidade:** 16 bytes de `crypto.getRandomValues`, guardados em `localStorage` na chave `phoneRemoteId`; enviados no `Hello` em toda conexão.
- **Layout (retrato, tela cheia, `touch-action: none`, sem seleção nem zoom):** de cima para baixo — barra com 4 luzes (acende a da vaga recebida) e o atraso em ms; botão **A** ocupando a metade superior; faixa fina com `−`, `Home`, `+`, `1`, `2`, `◀ ▲ ▼ ▶`; botão **B** ocupando a parte inferior; rodapé com "Recentrar mira".
- **Botões:** `pointerdown`/`pointerup`/`pointercancel`/`pointerleave`, com suporte a vários dedos ao mesmo tempo. Cada mudança envia um `Input` na hora, com os últimos valores de sensor.
- **Sensores:** a cada `devicemotion` envia um `Input`. Conversão inicial (a confirmar no Step 3):
  - `s = (iOS ? -1 : 1)`, onde iOS = existe `DeviceMotionEvent.requestPermission`
  - `accel_up = s * accelerationIncludingGravity.z`
  - `accel_left = -s * accelerationIncludingGravity.x`
  - `accel_forward = s * accelerationIncludingGravity.y`
  - `gyro_pitch_up = rad(rotationRate.beta)`, `gyro_roll_left = -rad(rotationRate.gamma)`, `gyro_yaw_left = rad(rotationRate.alpha)`
- **Atraso:** `Ping` a cada 1000 ms com nonce crescente; ao receber `Pong`, calcula o tempo de ida e volta, mostra em ms e envia `Rtt`. Acima de 50 ms o número fica vermelho.
- **Mensagens do servidor:** `Slot` → acende a luz; `Full` → tela "Sala cheia"; `Replaced` → tela "Aberto em outra aba" e não reconecta; `Rumble` → `navigator.vibrate(on ? 10000 : 0)` quando existir.
- **Queda:** em `close`/`error`, mostra "Reconectando…" e tenta de novo em 250 ms, dobrando até 2000 ms. Sem `Pong` por 2000 ms → fecha o socket e reconecta.
- Textos da página em português.

- [ ] **Step 1: Escrever os três arquivos.**
- [ ] **Step 2: Verificação automática mínima.** Rodar `build/Binaries/Tests/tests --gtest_filter='PhoneRemote*'` (o alvo `tests` copia `Data/Sys`; nada deve quebrar) e conferir `node --check Data/Sys/PhoneRemote/app.js` se houver Node instalado. Esperado: sem erros.
- [ ] **Step 3: Verificação manual em aparelho real — este é o ponto de maior risco do projeto.** Como a janela Qt ainda não existe, ligar o servidor temporariamente por uma variável de ambiente lida na criação do backend (`DOLPHIN_PHONE_REMOTE_AUTOSTART=1` → `Start(8443)`); esse gancho é removido na Task 10. Abrir `https://<ip-do-computador>:8443/` num iPhone (Safari) e num Android (Chrome) e confirmar, um por um:
  1. Depois de aceitar o aviso do certificado, a página carrega **e o WebSocket `wss://` conecta** (a luz da vaga acende). Se o Safari recusar o `wss://` com certificado autoassinado, **pare e reporte ao usuário** — isso muda o design.
  2. Em Dolphin → Controles → Wii Remote 1 → Configurar, escolher o device `PhoneRemote/0/Phone 1`; os botões acendem ao tocar.
  3. Mapear acelerômetro e giroscópio na aba de movimento. Com o celular deitado na mesa, tela para cima e topo apontando para a TV, o indicador mostra o controle parado e na horizontal. Inclinar o topo para cima, girar para a esquerda e rolar para a esquerda movem o indicador no mesmo sentido, **nos dois sistemas**. Se algum eixo estiver invertido, corrigir os sinais em `app.js` (e `NEUTRAL_ACCEL_UP` em `Protocol.h`, se o sinal de repouso for o oposto, ajustando o teste `DefaultFrameIsNeutral`).
  4. Bloquear a tela por 5 s e voltar: reconecta sozinho na mesma luz.
  5. O atraso mostrado fica abaixo de ~20 ms num Wi-Fi bom.
- [ ] **Step 4: Commit** — `🤖 Data: Add PhoneRemote web page`

---

### Task 9: Perfil de mapeamento

**Files:**
- Create: `Data/Sys/Profiles/Wiimote/Phone Remote.ini`

**Interfaces — Produces:** um perfil com seção `[Profile]` que a Task 10 carrega, trocando só a chave `Device`.

- [ ] **Step 1: Gerar o perfil pela própria interface do Dolphin**, para que os nomes das chaves sejam os que o Dolphin grava (não escrever as chaves de memória). Com um celular conectado na vaga 1: Wii Remote 1 → Configurar → device `PhoneRemote/0/Phone 1`; mapear:
  - Botões `A B 1 2 - + Home` e direcional `Up Down Left Right` para as entradas de mesmo nome;
  - Acelerômetro (`IMUAccelerometer`) e giroscópio (`IMUGyroscope`) para as entradas `Accel *` / `Gyro *` correspondentes;
  - Mira por movimento (`IMUIR`) habilitada, com `Recenter` ligado à entrada `Recenter`;
  - Vibração (`Rumble/Motor`) ligada a `Motor`;
  - Extensão: nenhuma. MotionPlus: ligado.
  Salvar o perfil como "Phone Remote" e copiar o `.ini` gerado (pasta de perfis do usuário, `Profiles/Wiimote/`) para `Data/Sys/Profiles/Wiimote/Phone Remote.ini`. Usar como referência de formato `Data/Sys/Profiles/Wiimote/Wii Remote with MotionPlus Pointing.ini`.
- [ ] **Step 2: Conferir o arquivo.** `grep -c "Phone 1" "Data/Sys/Profiles/Wiimote/Phone Remote.ini"` → 1 (só a linha `Device = PhoneRemote/0/Phone 1`); `grep -n "IMUIR/Enabled" ...` → `True`.
- [ ] **Step 3: Verificação manual.** Apagar o mapeamento do Wii Remote 1, carregar o perfil "Phone Remote" pela lista de perfis da janela de mapeamento: botões, movimento e mira funcionam sem mais nenhum ajuste; "Recentrar mira" centraliza o ponteiro.
- [ ] **Step 4: Commit** — `🤖 Data: Add Phone Remote Wii Remote profile`

---

### Task 10: QR code e janela no Dolphin

**Files:**
- Create: `Externals/qrcodegen/qrcodegen.cpp`, `Externals/qrcodegen/qrcodegen.hpp`, `Externals/qrcodegen/CMakeLists.txt`, `Externals/qrcodegen/LICENSE`
- Create: `Source/Core/DolphinQt/Config/PhoneRemoteWindow.h`, `Source/Core/DolphinQt/Config/PhoneRemoteWindow.cpp`
- Modify: `CMakeLists.txt` raiz (adicionar o subdiretório, no bloco onde os outros `Externals` são adicionados), `Externals/licenses.md`, `Source/Core/DolphinQt/CMakeLists.txt`, `Source/Core/DolphinQt/Config/WiimoteControllersWidget.cpp/.h`, `PhoneRemote/PhoneRemote.cpp` (remover o gancho `DOLPHIN_PHONE_REMOTE_AUTOSTART`)

**Interfaces — Consumes:** `ciface::PhoneRemote::Start/Stop/GetStatus/ReleaseSlot/GetLocalIPv4Addresses`, `Status`, `SlotState` (Task 7); perfil da Task 9.

- [ ] **Step 1: Vendorizar o qrcodegen.** Copiar `qrcodegen.cpp`/`.hpp` da biblioteca C++ "QR Code generator" de Nayuki (MIT), versão 1.8.0, sem alterações. `CMakeLists.txt` cria a biblioteca estática `qrcodegen` com include público no próprio diretório. Registrar em `Externals/licenses.md`. Baixar o código exige acesso à internet: confirmar com o usuário antes.
- [ ] **Step 2: Criar `PhoneRemoteWindow`** (`QDialog`), com:
  - seletor de endereço (itens de `GetLocalIPv4Addresses()`), campo de porta (padrão 8443, lembrado em `Settings::GetQSettings()` na chave `phoneremote/port`) e botão **Ligar / Desligar**;
  - imagem do QR code de `https://<ip>:<porta>/#t=<Status::pairing_token>` (correção de erro média, desenhado com `QPainter` em preto sobre branco com margem de 4 módulos, no mínimo 280 px) e o mesmo endereço em texto selecionável;
  - quatro linhas "Jogador 1–4": estado (`Livre` / `Conectado` / `Reconectando…`), atraso em ms (vermelho acima de 50) e botão **Liberar** (habilitado quando a vaga não está livre);
  - um `QTimer` de 250 ms que chama `GetStatus()` e atualiza as linhas;
  - se `Start` falhar, mostra o texto de erro na janela, com a dica: porta em uso → escolher outra; firewall → permitir conexões de entrada para o Dolphin.
- [ ] **Step 3: Mapeamento automático.** Ao clicar em **Ligar**, um diálogo de confirmação: "Os Wii Remotes das vagas usadas terão o mapeamento substituído pelo perfil Phone Remote." Cancelar não liga. No timer, quando a vaga N passa de `Livre` para `Conectado`:
  1. carregar `File::GetSysDirectory() + "Profiles/Wiimote/Phone Remote.ini"`, trocar `Device` da seção `Profile` para `PhoneRemote/0/Phone <N+1>`;
  2. aplicar ao controle N seguindo exatamente a sequência de `MappingWindow::OnLoadProfilePressed` (`MappingWindow.cpp:334-339`): `LoadConfig(section)`, `UpdateReferences(g_controller_interface)`, e então `Wiimote::GetConfig()->SaveConfig()`;
  3. definir a fonte do Wii Remote N como `WiimoteSource::Emulated`, do mesmo modo que `WiimoteControllersWidget::SaveSettings` faz.
  Reconexão (`Reconectando → Conectado`) não reaplica.
- [ ] **Step 4: Ponto de entrada.** Em `WiimoteControllersWidget`, adicionar o botão "Controles por celular…" que abre a janela. Fechar a janela não desliga o servidor; **Desligar** e sair do Dolphin desligam.
- [ ] **Step 5: Remover o gancho de ambiente** da Task 8 e rodar a suíte: `build/Binaries/Tests/tests --gtest_filter='PhoneRemote*'` → tudo PASS; `cmake --build build --target dolphin-emu` → sem erros.
- [ ] **Step 6: Verificação manual.** Abrir a janela, Ligar, escanear o QR com a câmera do celular: abre a página; a linha "Jogador 1" vira `Conectado` com atraso; sem tocar em nenhuma tela de mapeamento, os botões e o movimento já agem no Wii Remote 1. **Liberar** derruba o celular e a linha volta a `Livre`. Trocar a porta para uma ocupada mostra o erro.
- [ ] **Step 7: Commit** — dois commits: `🤖 Externals: Add qrcodegen` e `🤖 DolphinQt: Add phone remote window`

---

### Task 11: Verificação de ponta a ponta

**Files:** nenhum novo; correções vão para os arquivos das tarefas anteriores.

- [ ] **Step 1: Suíte completa.** `cmake --build build --target tests && build/Binaries/Tests/tests` → nenhuma falha nova em relação à `master`.
- [ ] **Step 2: Lint.** `Tools/lint.sh` → sem apontamentos nos arquivos da branch.
- [ ] **Step 3: Conferir a restrição.** `git diff --stat master -- Source/Core/Core/HW Source/Core/Core/IOS` → saída vazia.
- [ ] **Step 4: Roteiro manual com jogo** (o usuário executa; exige um jogo de movimento dele):
  1. um celular, tênis e boliche: gesto reconhecido, mira dos menus utilizável, "Recentrar mira" funciona;
  2. bloquear a tela no meio da partida: volta como o mesmo jogador;
  3. quatro celulares (misturando iPhone e Android): vagas 1–4 na ordem de quem escaneou; um quinto vê "Sala cheia";
  4. atraso mostrado abaixo de ~20 ms com Wi-Fi bom, e o jogo sem atraso perceptível no gesto. Se o número for baixo mas o jogo parecer atrasado, anotar — o problema está fora da rede (TV sem modo jogo, ou a conversão dos sensores).
- [ ] **Step 5: Reportar ao usuário** o que passou, o que falhou e o atraso medido, sem arredondar para melhor.
