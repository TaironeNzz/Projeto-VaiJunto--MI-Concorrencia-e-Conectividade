# VAIJUNTO com Blockchain — Problema 3 (TEC502)

Consórcio de caronas em que **o dinheiro (VJT), o pagamento dos itinerários, os cancelamentos e a reputação dos usuários
não pertencem a nenhuma empresa**: ficam num ledger **Hyperledger Besu (QBFT)** replicado entre os computadores do
consórcio. Os servidores das empresas (C) continuam cuidando dos **assentos** (2PC do Problema 2) e apenas **repassam
transações que o próprio usuário assina**. A documentação do Problema 2 (2PC, Lamport, wait-die) está em
[`docs/README_PBL2.md`](docs/README_PBL2.md).

Este README segue os 11 itens do barema. Seções 1–11 explicam; a seção 12 é o roteiro de execução; a 13 é o roteiro da
apresentação; a 14 lista os limites conhecidos. Detalhes dos contratos e fluxos: [`README_BLOCKCHAIN.md`](README_BLOCKCHAIN.md).

---

## 1. Arquitetura e plataforma

```
 Computador 1            Computador 2            Computador 3            Computador 4
┌───────────────┐       ┌───────────────┐       ┌───────────────┐       ┌───────────────┐
│ Empresa 1     │       │ Empresa 2     │       │ Empresa 3     │       │ (sem empresa) │
│ servidor C    │       │ servidor C    │       │ servidor C    │       │               │
│ + clientes    │       │ + clientes    │       │ + clientes    │       │ auditor       │
│ Besu no1 ◄────┼───────┼► Besu no2 ◄───┼───────┼► Besu no3 ◄───┼───────┼► Besu no4     │
└───────────────┘  P2P  └───────────────┘  P2P  └───────────────┘  P2P  └───────────────┘
        QBFT: 4 validadores · rede PERMISSIONADA (allowlist de enodes) · chainId 1337
```

* **Nós da rede:** 4 validadores Besu, um por computador. Os nós 1, 2 e 3 são operados pelas empresas 1, 2 e 3. O nó 4 é
  operado por um **participante independente das empresas** (no laboratório, o computador do auditor do consórcio:
  sem servidor de empresa e sem carteira de governança). Ele existe por dois motivos: com 4 validadores a rede tolera
  **1** falha (seção 2; com só 3 não toleraria nenhuma) e há sempre uma cópia do ledger que nenhuma empresa controla.
  Limite honesto de confiança: forjar um bloco exige **3 de 4** assinaturas, então duas empresas conluiadas não
  conseguem sozinhas; três validadores conluiados conseguiriam produzir uma cadeia alternativa, e o que impede que ela
  passe despercebida é a finalidade imediata do QBFT (nenhum nó honesto desfaz blocos) somada à comparação de hashes
  (`verificar-nos.js`) com o nó independente.
* **Como as empresas se integram:** cada servidor C fala JSON-RPC **com o Besu do próprio computador**
  (`BESU_RPC_URL`). Ele (a) informa ao cliente o `chainId`, o nonce e os endereços dos contratos, (b) repassa a
  transação **já assinada** pelo usuário, (c) consulta o estado (`eth_call`) e (d) só aciona funções que **qualquer
  pessoa** pode chamar (`releasePayment`, `cancelarPorTrechoCancelado`, `registrarCancelamentoTardio`). A empresa não
  tem chave que mande no dinheiro de ninguém.
* **Plataforma:** **Hyperledger Besu** (framework de blockchain permissionada, EVM) + contratos Solidity, em vez de
  implementação própria. Motivos: consenso BFT com finalidade imediata já testado, EVM para escrever as regras
  (escrow, cancelamento, reputação) como código que a rede executa, e assinatura secp256k1/EIP-1559 padronizada.
* **Rede permissionada, não pública:** só entram enodes autorizados (`besu-rede/config/permissions_config.toml`); os
  participantes são empresas conhecidas, não há necessidade de mineração/anonimato, e o gás é zero (`min-gas-price=0`,
  `zeroBaseFee`).

Contratos (`contracts/`):

| Contrato | Papel |
|---|---|
| `VaiJuntoToken` | ERC-20 do VJT (18 casas). Só o multisig emite, com teto (`cap`). |
| `VaiJuntoRegistro` | Livro-razão de trechos e itinerários (cadastro, vagas, eventos append-only). |
| `VaiJuntoEscrow` | Bloqueia o total do itinerário, paga todos os motoristas, aplica o cancelamento. |
| `VaiJuntoReputation` | Avaliações, ausências, cancelamentos tardios e denúncias, por **carteira**. |
| `ConsortiumMultisig` | Governança 2-de-3 (emitir VJT, mudar a política de cancelamento). |

## 2. Consenso e disponibilidade

* **Consenso:** **QBFT** (Quorum Byzantine Fault Tolerance, ver `genesis.json`: `blockperiodseconds: 5`). A cada bloco
  um validador é o proponente (rodízio) e os demais votam em duas fases (PREPARE/COMMIT). O bloco só é aceito com
  assinaturas de **2f+1** validadores, então **a ordem das transações é a do bloco confirmado** e a **finalidade é
  imediata** (não existe bifurcação a desfazer).
* **Quantos nós podem falhar:** com n = 4 validadores, f = ⌊(n−1)/3⌋ = **1**. Com 3 de 4 ativos a rede continua
  produzindo blocos; com 2 de 4 ela **para** (prefere segurança a disponibilidade: nunca confirma sem quórum).
* **Nó que volta:** ao religar, o Besu sincroniza os blocos que perdeu a partir dos pares e volta a validar. Se o
  histórico dele foi adulterado, ele é descartado e ressincronizado do zero (`besu-rede/recuperar-no.sh`). Depois de
  perder o quórum (2 nós parados) o QBFT pode levar alguns segundos extras para retomar a produção de blocos
  (aumento do tempo de rodada); os testes esperam isso com novas tentativas.
* **Comprovação:** `testes/teste_rede_besu.sh` (seção 10) derruba 1 nó, depois 2, e religa.

## 3. Imutabilidade e adulteração

* Cada bloco tem um **hash do cabeçalho** que inclui o hash do bloco anterior, a raiz das transações e a raiz do
  estado. Alterar qualquer registro antigo muda o hash daquele bloco e de **todos os seguintes**.
* Um bloco só vale com as **assinaturas de 2/3+ dos validadores** (`committed seals` no `extraData`). Um nó sozinho
  não consegue fabricar um histórico alternativo aceito pelos demais.
* **Demonstração** (seção 13): `besu-rede/adulterar-no.sh N` faz o nó N **reescrever o próprio histórico**: apaga o
  banco e reinicia com um genesis em que um saldo foi inventado. Isso muda o hash do bloco 0 e, portanto, o de todos os
  blocos seguintes. Resultado verificado com o Besu 26.2.0 (4 validadores reais): os pares **recusam** o nó (genesis
  diferente ⇒ **0 pares**), ele não consegue as assinaturas de 2/3+ e fica parado no bloco 0, enquanto os outros 3
  continuam produzindo blocos; `node besu-rede/verificar-nos.js <urls>` aponta o nó e o bloco divergente (saída 2).
  `besu-rede/recuperar-no.sh N` restaura a configuração oficial e o nó ressincroniza. A rejeição é do protocolo, sem
  intervenção manual.
* O modo `adulterar-no.sh N disco` (corromper bytes do RocksDB) foi mantido só como contraste: nos testes o Besu
  tolerou a corrupção (reaplica o log de escrita) e o nó voltou a concordar com a rede. Ou seja, corrupção acidental de
  disco não vira histórico falso, mas **não é** a demonstração de adulteração: a demonstração é o modo `historico`.
* No nível dos contratos não há função para editar/apagar: eventos do Registro e registros de reputação são
  **append-only**.

## 4. Moeda digital e gasto duplo

* **Emissão:** só `ConsortiumMultisig` (2 de 3 empresas) chama `mint`, até o `cap` (1 bi VJT). Cada emissão é um
  evento `Minted` + `Transfer(0x0 → destino)` auditável.
* **Posse e transferência:** modelo de **contas com saldo** (`balanceOf`, como ERC-20) — não UTXO. `transfer` e
  `transferFrom` debitam antes de creditar e revertem se o saldo é insuficiente.
* **Gasto duplo:** (1) o saldo é **debitado no mesmo bloco** em que o escrow bloqueia o valor (`reserveItinerary` faz
  `transferFrom` do passageiro para o escrow); (2) a EVM executa as transações **em série**, então duas reservas
  concorrentes com o mesmo saldo: a segunda reverte; (3) o **nonce** de cada conta impede reaplicar uma assinatura.
  Teste: `contracts-test` ("saldo insuficiente impede a reserva").

## 5. Pagamento do itinerário

1. **Comprometimento:** `reserveItinerary(reservationId, trechoIds[])` — o passageiro assina; o Registro valida
   trechos ativos/vagas e devolve **carteira e preço de cada motorista (cadastrados pelo próprio motorista)**; o escrow
   bloqueia a soma. O passageiro não escolhe quem recebe nem quanto.
2. **Conclusão:** cada motorista assina `markSegmentCompleted` **do seu trecho** (só após a partida dele); o passageiro
   assina `confirmPassengerCompletion`.
3. **Liberação:** `releasePayment` exige todos os trechos + passageiro. Os pagamentos a **todos** os motoristas,
   de empresas distintas, ocorrem **na mesma transação EVM**: ou todos recebem ou nenhum (reverte).
   **Pagamento à empresa (modo empresa).** O consórcio registra, por decisão do multisig 2-de-3, a carteira de cada
   empresa (`definirCarteiraEmpresa`) e passa a exigir que todo trecho pertença a uma empresa registrada
   (`setExigirEmpresa`). Nesse modo o valor de cada trecho vai, na mesma transação, para a **carteira da empresa do
   motorista** e o contrato grava o repasse devido a ele (`RepasseDevido`). O repasse (`repassar`) é uma função do
   contrato: qualquer pessoa pode acioná-la depois que a empresa autorizou o escrow (`approve`), ele só ocorre uma vez
   por trecho e o estado pendente/feito é público (`scripts/repasses.js pendentes <id>`, `scripts/auditar.js
   itinerario <id>`). Assim o motorista que diz "nunca recebi" e a empresa que diz "já repassei" são conferidos na
   cadeia, não em relatório. Se a empresa não repassar, a pendência fica visível para todo o consórcio; o contrato não
   consegue forçar a empresa a manter saldo (isso exigiria custódia). Sem `EMPRESAS_CARTEIRAS` no deploy o escrow
   paga direto ao motorista (modo original); o e2e roda nesse modo e o modo empresa é coberto pelos testes de contrato.
   A empresa do trecho é a declarada no cadastro; declarar outra só desvia o pagamento do próprio motorista, e
   `exigirEmpresa` impede que ele escape da intermediação usando uma empresa não registrada.

   **Saídas de emergência (nada fica preso).** (a) `encerrarPorPrazo`: 72 h (`janelaPosViagem`, ajustável pelo multisig)
   depois da partida do último trecho, qualquer pessoa encerra: trechos concluídos são pagos e o valor de trecho **não
   concluído** (motorista ausente) volta ao passageiro; se o passageiro ficou em silêncio e todos concluíram, todos são
   pagos. (b) `contestar`: o passageiro, depois da partida, trava a liberação e o cancelamento; só o multisig do
   consórcio decide com `resolverDisputa(id, refundBps)`, dividindo o valor entre passageiro e motoristas. Quem decide
   a disputa são as empresas (2 de 3), que são partes interessadas; é uma arbitragem do consórcio, não uma prova
   matemática de quem tem razão.
4. **Consistência com a reserva atômica (2PC):** o coordenador só envia a transação ao Besu **depois do COMMIT** dos
   participantes; confere pelo recibo o evento `ReservationFunded` (valor e passageiro) e que os trechos gravados no
   ledger são **exatamente** os do 2PC. Se o escrow é rejeitado (saldo insuficiente etc.), os assentos são
   **compensados** (cancelados) de forma durável; se o RPC só demorou, a mesma transação bruta é reconsultada (não se
   abortam assentos por timeout). Código: `besu_confirmar_escrow` em `src/Consorcio/consorcio.c`.

## 6. Regras de cancelamento

* `cancelReservation` (passageiro assina) aplica a política **dentro do contrato**, com base em `block.timestamp` do
  bloco que registra o pedido — o relógio é o da rede, não o do servidor de nenhuma empresa:

  | Falta para a partida | Devolução ao passageiro | Retenção |
  |---|---|---|
  | ≥ 24 h | 100 % | 0 |
  | 2 h a 24 h | 50 % | 50 %, dividida entre os motoristas proporcionalmente ao preço de cada trecho |
  | < 2 h | 0 % | 100 %, dividida entre os motoristas |

  Os valores são parâmetros do contrato (`.env.besu.example`), alteráveis só pelo multisig.
* Motorista cancela o trecho (`cancelarTrecho`, assinado por ele): **qualquer pessoa** chama
  `cancelarPorTrechoCancelado` e o passageiro recebe **100 %**.
* O servidor da empresa só libera os assentos locais **depois** de o ledger registrar o cancelamento.

## 7. Reputação

* `recordReview` (1–5), `recordIncident` (ausência no embarque, denúncia) e `registrarCancelamentoTardio` gravam
  registros **na carteira do usuário**, não na empresa. Regras: avaliar exige participar de itinerário **já pago**
  (quem nunca pagou um itinerário com aquele motorista não avalia; o contrato **não** prova que a viagem física
  aconteceu), sem duplicidade por itinerário e sem auto-avaliação; ausência só após o horário de partida; o
  cancelamento tardio é **derivado do estado do escrow** (nem o servidor decide).
* **Avaliações repetidas:** o histórico bruto guarda todas as notas, mas `mediaDistintaCents` e `avaliadoresDistintos`
  contam cada carteira avaliadora **uma vez** por alvo (a primeira nota). Uma carteira que se avalia mil vezes vale um
  voto. Limite honesto: quem controla **várias carteiras** e tem VJT pode pagar a si mesmo e se avaliar sem custo (o
  gás é zero e o VJT volta para quem pagou); a rede não consegue distinguir isso de passageiros diferentes sem
  identidade verificada (KYC pelas empresas) ou custo por avaliação. O leitor deve olhar `avaliadoresDistintos` e
  `primeiroRegistroEm`, não só a média.
* Não existe função para editar/apagar/ocultar: nenhuma empresa consegue esconder uma nota. Comentários ficam fora da
  cadeia; só o **hash** da evidência é gravado.
* **Mudança de empresa:** a reputação é indexada pela **carteira**; o motorista que muda de empresa mantém a carteira e
  o histórico o acompanha. Limite honesto: quem cria **outra carteira** recomeça sem histórico; a consulta mostra
  `primeiroRegistroEm` para o passageiro desconfiar de contas novas (impedir isso exigiria KYC — fora do escopo).

## 8. Identidade e assinatura

* Cada usuário tem uma carteira **secp256k1** criada no próprio cliente C (`src/Blockchain/carteira.c`); a **chave
  privada fica num keystore criptografado local** (`carteiras/`, nunca versionado) e **nunca** é enviada ao servidor.
* Toda operação de valor ou reputação é uma **transação EIP-1559 assinada** com o `chainId` (sem replay entre redes) e
  nonce. O contrato usa `msg.sender`: ninguém gasta créditos alheios (`transferFrom` exige allowance do dono), reserva
  em nome de outro ou avalia sem ser participante pago.
* O `trechoId = keccak256(empresa, idLocal, motorista)` impede “tomar” o id de outro motorista, e o recebedor do
  pagamento é a carteira que **assinou** o cadastro do trecho.
* Testado no e2e: cancelar sem assinatura, usar assinatura de terceiro, avaliação falsa, reaproveitar a transação de
  outro motorista.

## 9. Auditoria

Qualquer participante audita **falando direto com o seu nó Besu**, sem passar por servidor de empresa nem pelo código C:

```bash
export BESU_RPC_URL=http://<ip-do-seu-no>:8545  VAIJUNTO_TOKEN_ADDRESS=0x… BESU_ESCROW_ADDRESS=0x… \
       VAIJUNTO_REGISTRO_ADDRESS=0x… VAIJUNTO_REPUTACAO_ADDRESS=0x…
node scripts/auditar.js itinerario 0x<id>      # histórico completo + escrow + pagamentos
node scripts/auditar.js saldo 0x<carteira>     # saldo VJT
node scripts/auditar.js usuario 0x<carteira>   # eventos + reputação, contadores recalculados dos registros brutos
node scripts/auditar.js verificar              # integridade do ledger inteiro
node besu-rede/verificar-nos.js http://ip1:8545 http://ip2:8545 …   # os nós concordam bloco a bloco?
```

## 10. Testes

| Comando | O que prova |
|---|---|
| `npm run test:contratos` (com `npx hardhat node`, `RPC_URL`) | 31 cenários: emissão 2-de-3, **gasto duplo** (saldo insuficiente, trecho lotado), **pagamento atômico** a vários motoristas, cancelamentos, reputação e abusos; **pagamento à empresa e repasse**, empresa não registrada, **motorista ausente**, passageiro silencioso, **disputa** com arbitragem do multisig, reputação por avaliador distinto, conservação de VJT |
| `npm run test:e2e` | 19 cenários ponta a ponta com 3 servidores C + contratos + usuários assinando (itinerário de 2 empresas, fraudes de assinatura, reputação) |
| `npm run test:abi` | o codificador ABI em C gera os mesmos bytes que o `ethers` |
| `npm run test:rede` (docker) | **falha de nós** (1 caído continua; 2 caídos para; religar sincroniza) e **reescrita de histórico** (nó apontado como divergente, 0 pares, demais em consenso, nó recuperado). O teste é estrito: nó apenas parado não conta como detecção — `testes/teste_rede_besu.sh` |
| `node scripts/auditar.js verificar` | auditoria independente do ledger |

`test:contratos` e `test:e2e` usam o node do Hardhat (rápido, avança o relógio com `evm_increaseTime`); `test:rede` usa
o **Besu real** em contêineres. Use um node novo a cada execução do e2e. O node do Hardhat precisa de **taxa-base
zero** (o projeto assume gás zero): `networks.hardhat.initialBaseFeePerGas: 0` no `hardhat.config.js`, senão as
transações assinadas com `maxFeePerGas=0` são recusadas.

## 11. Emulação (Docker, computadores distintos)

* **Nós Besu:** `besu-rede/docker-compose.no.yml` — um contêiner por computador (`NO=N MEU_IP=<ip> docker compose …`).
  `besu-rede/docker-compose.local.yml` sobe os 4 numa só máquina (ensaio/teste).
* **Empresas:** `docker-compose.empresa.yml` — um servidor C por computador (`EMPRESA_ID`, `PEERS`, `BESU_RPC_URL`,
  endereços dos contratos). `docker-compose.yml` sobe as 3 empresas numa máquina (ensaio).
* **Clientes:** `docker compose run --rm cliente|motorista` (carteira no volume `*-carteiras`).
* **Interromper um nó na apresentação:** `docker stop besu-noN` / `docker start besu-noN` (e `docker kill empresaN`).
* **Adulterar um nó:** `besu-rede/adulterar-no.sh N` (seção 3) e `besu-rede/recuperar-no.sh N`.

---

## 12. Como executar (passo a passo)

Pré-requisitos: Docker + Compose, Node ≥ 18, `make`, `gcc`, `libmicrohttpd-dev libcurl4-openssl-dev libssl-dev`
(`make deps` no Debian/Ubuntu). Clone o repositório em **todos** os computadores.

**1) Rede Besu** (IPs do laboratório, ex.: .11 a .14):
```bash
cd besu-rede
./gerar-rede.sh 192.168.0.11 192.168.0.12 192.168.0.13 192.168.0.14   # gera static-nodes.json + allowlist
# computador N (1..4):
NO=N MEU_IP=192.168.0.1N docker compose -f docker-compose.no.yml up -d
node verificar-nos.js --progresso 2 http://192.168.0.11:8545 http://192.168.0.12:8545 http://192.168.0.13:8545 http://192.168.0.14:8545
```
**2) Contratos** (uma vez, em qualquer máquina; `npm install && npm run compile` antes). Contas do `genesis.json`
(rede de desenvolvimento; **nunca** use estas chaves fora do laboratório):
```bash
export RPC_URL=http://192.168.0.11:8545
export DEPLOYER_PRIVATE_KEY=0x8f2a55949038a9610f50fb23b5883af3b4ecb3c3bb792cbcefbd1542c692be63
export SIGNER_KEYS=0x8f2a55949038a9610f50fb23b5883af3b4ecb3c3bb792cbcefbd1542c692be63,0xc87509a1c067bbde78beb793e6fa76530b6382a4c0241e5e4a9ec0a0f44dc0d3,0xae6ae8e5ccbfb04590405997ee2d52d2b330726137b875053c36d94e974d162f
MINT_TO=0x<carteira do passageiro> node contracts-test/deploy_dev.js | tee deploy.env
```
Para o **pagamento à empresa**, acrescente `EMPRESAS_CARTEIRAS="1=0x<carteira empresa 1>,2=0x<...>,3=0x<...>"`: o multisig
registra as carteiras e passa a exigir empresa registrada. Depois de uma viagem, cada empresa autoriza o escrow uma vez
(`EMPRESA_PRIVATE_KEY=0x.. node scripts/repasses.js aprovar max`) e o repasse é executado por qualquer um
(`PRIVATE_KEY=0x.. node scripts/repasses.js executar 0x<reservationId>`).
`deploy.env` imprime `BESU_CHAIN_ID`, `VAIJUNTO_TOKEN_ADDRESS`, `BESU_ESCROW_ADDRESS`, `VAIJUNTO_REGISTRO_ADDRESS`,
`VAIJUNTO_REPUTACAO_ADDRESS`. Copie-o para os computadores das empresas. (Alternativa: `npm run deploy:besu`.)

**3) Servidores das empresas** (computador N = 1..3):
```bash
set -a; . ./deploy.env; set +a
export VAIJUNTO_BESU_ENABLED=1 BESU_RPC_URL=http://host.docker.internal:8545 TZ_OFFSET_HORAS=-3
EMPRESA_ID=1 PEERS="2=http://192.168.0.12:8080,3=http://192.168.0.13:8080" \
  docker compose -f docker-compose.empresa.yml up -d --build
```
**4) Clientes:** `docker compose run --rm cliente` (passageiro) e `docker compose run --rm motorista`; informe o IP da
**sua** empresa. No primeiro login a carteira é criada e protegida por senha. O passageiro precisa de VJT: use `MINT_TO`
com o endereço da carteira dele (a emissão é 2-de-3 pelo multisig).

**Local, sem Docker (desenvolvimento):** `make && npm install && npm run compile && npx hardhat node` (outro terminal)
e `npm run test:e2e`.

## 13. Roteiro da apresentação (25 min)

1. Mostrar os 4 nós: `verificar-nos.js` (altura, pares, validadores = 4, hashes iguais) — itens 1, 2, 11.
2. Fluxo: motorista (empresa 2) cadastra trecho assinando; motorista (empresa 3) cadastra outro; passageiro
   (empresa 1) reserva itinerário de 2 empresas → saldo bloqueado; cada motorista conclui, passageiro confirma →
   ambos recebem — itens 4, 5, 8.
3. Cancelamento fora/dentro do prazo e cancelamento de trecho pelo motorista — item 6. Avaliação, ausência, denúncia
   e consulta da reputação por outra empresa — item 7.
4. **Falha:** `docker stop besu-no4` → `verificar-nos.js --progresso 2` (rede segue) → fazer outra reserva → `docker
   start besu-no4` → conferir que sincroniza — item 2.
5. **Adulteração:** `./adulterar-no.sh 2` no computador 2 (o nó reescreve o próprio histórico) → mostrar `0 pares` no
   nó 2, os demais produzindo blocos e `verificar-nos.js` apontando o nó 2 e o bloco 0 divergentes → `./recuperar-no.sh 2`
   e `verificar-nos.js` de novo (volta a concordar) — item 3. Se o tutor pedir outra forma de adulterar, explique que
   sem 3 das 4 assinaturas nenhum nó sozinho consegue um bloco aceito.
6. (Modo empresa) mostrar `scripts/repasses.js pendentes <id>`: a empresa recebeu, o repasse está PENDENTE → a empresa
   aprova → `executar` → FEITO — item 5. Motorista ausente / passageiro silencioso: `encerrarPorPrazo` (teste de contrato).
7. Auditoria de um itinerário/saldo/usuário com `scripts/auditar.js` contra o nó de outra empresa — item 9.

## 14. Limites conhecidos

* **Prazo e disputa:** nenhum valor fica preso para sempre (`encerrarPorPrazo`, `contestar`/`resolverDisputa`), mas o
  prazo padrão é 72 h após a última partida e a disputa é decidida pelo multisig das empresas (partes interessadas).
  Um passageiro que perde a janela sem contestar tem os trechos concluídos pagos.
* **Pagamento à empresa:** o contrato registra e permite executar o repasse, mas não custodia o dinheiro da empresa: se
  ela gastar o saldo e revogar a autorização, o repasse falha, e a pendência permanece pública. O e2e com servidores em
  C roda no modo direto; o modo empresa é validado pelos testes de contrato e por um teste de fumaça do fluxo em C
  (os cenários só divergem nas asserções de saldo do motorista).
* **Reputação e várias carteiras:** a média por avaliador distinto não impede quem controla várias carteiras (ver seção 7).
* **Nó 4:** é independente das empresas, mas continua sendo um validador; três validadores conluiados poderiam produzir
  uma cadeia alternativa (seção 1).
* A identidade é a **carteira** (sem KYC); chave privada perdida não é recuperável.
* O contrato prova **quem** registrou uma denúncia/ausência e **quando**, não que ela seja verdadeira.
* Chaves de nó e contas do `genesis.json` são **de laboratório** e públicas; numa implantação real, cada empresa gera a
  própria chave de validador e as contas de teste saem do genesis.
* `besu-test-network/` é o quickstart original (uma máquina, vários serviços extras); a rede da apresentação é a de
  `besu-rede/`.
