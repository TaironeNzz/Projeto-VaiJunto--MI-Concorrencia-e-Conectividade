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

* **Nós da rede:** 4 validadores Besu, um por computador. Os nós 1, 2 e 3 são operados pelas empresas 1, 2 e 3; o
  nó 4 é um validador neutro do consórcio (auditoria). Com 4 validadores a rede tolera **1** falha (seção 2); com 3 não
  toleraria nenhuma.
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
* **Nó que volta:** ao religar, o Besu sincroniza os blocos que perdeu a partir dos pares e volta a validar. Se o banco
  dele foi corrompido/adulterado, ele é descartado e ressincronizado (`besu-rede/recuperar-no.sh`).
* **Comprovação:** `testes/teste_rede_besu.sh` (seção 10) derruba 1 nó, depois 2, e religa.

## 3. Imutabilidade e adulteração

* Cada bloco tem um **hash do cabeçalho** que inclui o hash do bloco anterior, a raiz das transações e a raiz do
  estado. Alterar qualquer registro antigo muda o hash daquele bloco e de **todos os seguintes**.
* Um bloco só vale com as **assinaturas de 2/3+ dos validadores** (`committed seals` no `extraData`). Um nó sozinho
  não consegue fabricar um histórico alternativo aceito pelos demais.
* **Demonstração** (seção 13): `besu-rede/adulterar-no.sh N` corrompe o banco do nó N; os outros validadores seguem
  em consenso e `node besu-rede/verificar-nos.js <urls>` compara o hash de **todos os blocos** nos nós e aponta o que
  diverge da maioria (e o primeiro bloco divergente). `besu-rede/recuperar-no.sh N` o reintegra. Nada disso exige
  intervenção manual na rede: a rejeição é do próprio protocolo.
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
  (quem não viajou não avalia), sem duplicidade e sem auto-avaliação; ausência só após o horário de partida; o
  cancelamento tardio é **derivado do estado do escrow** (nem o servidor decide).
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
| `npm run test:contratos` (com `npx hardhat node`, `RPC_URL`) | 20 cenários: emissão 2-de-3, **gasto duplo** (saldo insuficiente, trecho lotado), **pagamento atômico** a vários motoristas, cancelamentos, reputação e abusos |
| `npm run test:e2e` | 19 cenários ponta a ponta com 3 servidores C + contratos + usuários assinando (itinerário de 2 empresas, fraudes de assinatura, reputação) |
| `npm run test:abi` | o codificador ABI em C gera os mesmos bytes que o `ethers` |
| `npm run test:rede` (docker) | **falha de nós** (1 caído continua; 2 caídos para; religar sincroniza) e **adulteração de histórico** (detectada/rejeitada, nó recuperado) — `testes/teste_rede_besu.sh` |
| `node scripts/auditar.js verificar` | auditoria independente do ledger |

`test:contratos` e `test:e2e` usam o node do Hardhat (rápido, avança o relógio com `evm_increaseTime`); `test:rede` usa
o **Besu real** em contêineres. Use um node novo a cada execução do e2e.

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
5. **Adulteração:** `./adulterar-no.sh 2` no computador 2 → mostrar que os demais continuam e
   `verificar-nos.js` aponta o nó divergente (ou que ele nem sobe) → `./recuperar-no.sh 2` — item 3.
6. Auditoria de um itinerário/saldo/usuário com `scripts/auditar.js` contra o nó de outra empresa — item 9.

## 14. Limites conhecidos

* **Liberação do pagamento depende de duas confirmações** (todos os motoristas + passageiro). Não há prazo automático:
  se o passageiro nunca confirmar, o valor fica no escrow até um cancelamento. É uma decisão de projeto (evita pagar por
  viagem não feita); um timeout/disputa seria a evolução natural.
* A identidade é a **carteira** (sem KYC); chave privada perdida não é recuperável.
* O contrato prova **quem** registrou uma denúncia/ausência e **quando**, não que ela seja verdadeira.
* Chaves de nó e contas do `genesis.json` são **de laboratório** e públicas; numa implantação real, cada empresa gera a
  própria chave de validador e as contas de teste saem do genesis.
* `besu-test-network/` é o quickstart original (uma máquina, vários serviços extras); a rede da apresentação é a de
  `besu-rede/`.
