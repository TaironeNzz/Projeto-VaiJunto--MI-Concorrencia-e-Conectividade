# VAIJUNTO com Blockchain — Problema 3 (TEC502)

Consórcio de caronas em que **o dinheiro (VJT), o pagamento dos itinerários, os cancelamentos e a reputação dos usuários
não pertencem a nenhuma empresa**: ficam num ledger **Hyperledger Besu (QBFT)** replicado entre os computadores do
consórcio. Os servidores das empresas (C) continuam cuidando dos **assentos** (2PC do Problema 2) e apenas **repassam
transações que o próprio usuário assina**. A reserva atômica entre as empresas (2PC, relógio de Lamport, wait-die) vem do Problema 2 e é
reaproveitada; aqui só se explica o que muda com o ledger (conceitos de base nas referências [5] e [6]).

Este README começa com dois tópicos de **Fundamentos** (o que é uma blockchain e o que é o Hyperledger Besu) e segue os 11
itens do barema. Seções 1–11 explicam; a seção 12 é o passo a passo de execução; a 13 lista os limites
conhecidos; ao final, as **Referências** (os números entre colchetes no texto apontam para elas). Detalhes dos contratos e fluxos: [`README_BLOCKCHAIN.md`](README_BLOCKCHAIN.md).

---

## Fundamentos I — O que é uma blockchain

Uma **blockchain** é um livro-razão (*ledger*) **replicado** entre vários computadores (os **nós**), em que os registros só
são **acrescentados**, nunca editados, e em que os nós **concordam entre si** sobre a ordem dos registros sem depender de
um operador central [1]. Foi essa combinação que permitiu a moeda digital sem banco, e é a que o enunciado pede aqui:
o dinheiro e a reputação não podem pertencer a nenhuma empresa. (Na camada dos servidores das empresas, a reserva
atômica continua usando o *2PC* [6] e o relógio lógico de Lamport [5], herdados do Problema 2.)

**Como os registros viram uma corrente.** As **transações** são agrupadas em **blocos**. Cada bloco guarda o **hash**
(a "impressão digital" criptográfica) do bloco anterior; por isso os blocos formam uma corrente:

```
   Bloco 41                  Bloco 42                  Bloco 43
┌────────────────────┐    ┌────────────────────┐    ┌────────────────────┐
│ hash do pai: 9c1…  │◄───│ hash do pai: 4e7…  │◄───│ hash do pai: a02…  │
│ transações         │    │ transações         │    │ transações         │
│ assinaturas 3 de 4 │    │ assinaturas 3 de 4 │    │ assinaturas 3 de 4 │
│ hash deste: 4e7…   │    │ hash deste: a02…   │    │ hash deste: f5d…   │
└────────────────────┘    └────────────────────┘    └────────────────────┘
```

**Por que é à prova de adulteração.** Alterar uma transação do bloco 41 muda o hash dele; o bloco 42 deixa de apontar
para um pai válido, e assim por diante até o último bloco. Para um histórico alterado ser aceito, o autor teria de refazer
todos os blocos seguintes **e** obter de novo as assinaturas da maioria dos validadores. Na prática, qualquer nó honesto
percebe a diferença comparando hashes (é o que `besu-rede/verificar-nos.js` faz; ver seção 3).

**Os conceitos que o projeto usa:**

| Conceito | O que é | Onde aparece neste projeto |
|---|---|---|
| **Consenso** | Regra pela qual os nós concordam sobre quais blocos entram e em que ordem, mesmo com nós defeituosos ou maliciosos (tolerância a falhas bizantinas, BFT [2]) | QBFT, seção 2 |
| **Finalidade** | Momento a partir do qual um bloco confirmado não pode mais ser desfeito | Imediata no QBFT: sem bifurcações (seção 3) |
| **Carteira e assinatura** | Par de chaves: a chave **privada** assina, o **endereço** (derivado da chave pública) identifica quem agiu. Só quem tem a chave privada autoriza uma operação | Seção 8 |
| **Contrato inteligente** | Programa guardado na própria blockchain e executado de forma idêntica por todos os nós; uma transação sobre ele é **atômica** (ou tudo acontece, ou nada) [7][16] | `VaiJuntoToken`, `Registro`, `Escrow`, `Reputation`, `ConsortiumMultisig` (seção 1) |
| **Token** | Saldo de uma moeda mantido por um contrato; a posse e as transferências são o estado desse contrato (interface ERC-20 [8]) | VJT, seção 4 |
| **Gás** | Taxa paga para executar uma transação, que em redes públicas evita abuso | Zero nesta rede privada (`min-gas-price=0`) |
| **Gasto duplo** | Gastar o mesmo crédito duas vezes. É impedido porque há **uma única ordem** de transações: a segunda tentativa encontra o saldo já debitado | Seção 4 |

**Rede pública ou permissionada.** Em redes públicas, qualquer pessoa participa e o consenso se apoia em incentivos
econômicos. Em uma rede **permissionada**, só participantes conhecidos operam nós, o que combina com um consórcio de empresas:

| | Pública (ex.: Ethereum Mainnet) | Permissionada (esta solução) |
|---|---|---|
| Quem opera os nós | Qualquer pessoa | Apenas o consórcio (nós autorizados) |
| Consenso | Prova de participação (*proof of stake*) | BFT por validadores conhecidos (QBFT) |
| Finalidade | Só depois de várias confirmações (não é instantânea) | Imediata a cada bloco |
| Custo por transação | Gás pago em moeda da rede | Zero |
| Responsabilização | Pseudônima | Cada validador é uma entidade conhecida |

**O que a blockchain NÃO resolve.** Ela garante que um registro **existe, é de quem o assinou e não foi alterado**; não
garante que o fato do mundo real seja verdadeiro (por exemplo, que a viagem aconteceu ou que uma denúncia procede), nem
recupera chave privada perdida. Esses limites estão na seção 13.

---

## Fundamentos II — Hyperledger Besu

O **Hyperledger Besu** é um cliente Ethereum de código aberto, escrito em **Java**, com licença **Apache 2.0**, mantido
sob a Linux Foundation (LF Decentralized Trust, antiga Hyperledger Foundation) [9][14][15]. Ele roda tanto em redes
públicas (Ethereum Mainnet e testnets) quanto em **redes privadas permissionadas** para consórcios [9][14]. Neste projeto
ele é a plataforma da rede (item 1 do barema): usamos o Besu **sem modificá-lo**, apenas configurado.

**Por que o Besu atende ao problema:**

* **Compatível com a EVM:** executa contratos Solidity [16] e conversa por JSON-RPC, que os servidores em C e os scripts
  (`ethers` [17], Hardhat [18]) usam para ler o ledger e enviar transações assinadas.
* **Consenso BFT com finalidade imediata (QBFT):** recomendado pelo próprio Besu para redes privadas; os validadores se
  revezam propondo blocos e **um bloco só entra com assinaturas de pelo menos 2/3 dos validadores** [10][11]. O QBFT pertence à família de protocolos
BFT que parte do PBFT [2] e do IBFT [3][4]. Com 4
  validadores a rede tolera **1** inoperante; se mais de 1/3 parar, a rede **para** em vez de se bifurcar [10][11]. É
  exatamente o comportamento verificado em `npm run test:rede` (seção 10).
* **Permissionamento:** a rede aceita conexão apenas de nós listados (*allowlist* de enodes) [12][13]. Atenção ao limite
  descrito na documentação: o permissionamento local vale para o nó que o configura; ele exige que os participantes
  mantenham a mesma lista e não impede, por si, um participante mal-intencionado [12][13].
* **Gás zero configurável** (`min-gas-price=0`), o que dispensa moeda nativa para operar e deixa o VJT como única moeda.
* **Imagem oficial em Docker** (`hyperledger/besu:26.2.0`), o que permite emular cada nó em um contêiner [19] (seção 11).

**Como a nossa rede usa o Besu** (tudo em `besu-rede/`):

| Arquivo / recurso | O que define |
|---|---|
| `config/genesis.json` | O **bloco 0**: `chainId` 1337, consenso QBFT (bloco a cada 5 s, tempo de rodada 10 s), os 4 validadores (campo `extraData`) e as contas de laboratório. Mudar qualquer byte muda o hash do bloco 0 e a rede passa a ser **outra** (é a base da demonstração de adulteração, seção 3) |
| `config/config.toml` | Gás zero, rede permissionada, portas e as APIs JSON-RPC habilitadas (`ETH`, `NET`, `WEB3`, `QBFT`, `ADMIN`, `TXPOOL`) |
| `nos/noN/nodekey` e `nodekey.pub` | Identidade e chave de assinatura do validador N |
| `config/permissions_config.toml` e `static-nodes.json` | Lista de enodes autorizados e pares fixos, gerados por `gerar-rede.sh` com os IPs dos 4 computadores |
| Volume `besu-data-noN` | O banco local do ledger daquele nó (cada nó guarda uma **cópia completa**) |

**O que o Besu fornece e o que é do projeto.** O Besu entrega a rede, o consenso, a ordem e a persistência dos blocos. As
regras de negócio (moeda, escrow, cancelamento, reputação, governança por multisig) **são os contratos deste projeto**
(`contracts/`), e as assinaturas dos usuários vêm das carteiras deles; o Besu apenas as executa e as replica com a mesma
ordem em todos os nós.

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
* **Demonstração** (seção 12, passos A7 e B8): `besu-rede/adulterar-no.sh N` faz o nó N **reescrever o próprio histórico**: apaga o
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

* **Emissão:** só `ConsortiumMultisig` (2 de 3 empresas) chama `mint`, até o `cap` (1 bi VJT). Depois do deploy, a emissão
  para uma carteira nova é feita por `node scripts/emitir.js 0x<carteira> <qtd>` (proposta, confirmação e execução 2-de-3). Cada emissão é um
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

Cada **nó Besu** e cada **servidor de empresa** roda em um contêiner Docker. O mesmo código roda em dois arranjos,
com arquivos Docker Compose diferentes:

| Componente | **Máquinas distintas** (apresentação, LARSID/LADICA) | **Mesma máquina** (ensaio e testes) |
|---|---|---|
| Nó Besu | `besu-rede/docker-compose.no.yml`: **um por computador** (`NO=N MEU_IP=<ip>`); RPC em `:8545` | `besu-rede/docker-compose.local.yml`: os 4 num só computador, IPs internos `172.30.0.11–14`; RPC no host em `:8541`–`:8544` |
| Servidor da empresa | `docker-compose.empresa.yml`: **um por computador** (`EMPRESA_ID`, `PEERS`); portas `65432` (clientes) e `8080` (entre empresas) | `docker-compose.yml`: as 3 empresas num computador; portas do host `65431–65433` e `8081–8083` |
| Clientes | `docker compose run --rm cliente` / `motorista`, informando o **IP do computador da sua empresa** | idem, informando o **nome** `empresa1`, `empresa2` ou `empresa3` |
| Endereço do nó Besu visto pelo servidor | `BESU_RPC_URL=http://host.docker.internal:8545` (o nó é do mesmo computador) | `BESU_RPC_URL=http://host.docker.internal:8541` (o nó 1 publicado no host) |
| Interromper um nó | `docker stop besu-noN` / `docker start besu-noN` (e `docker kill empresaN`) | igual (todos os contêineres estão na mesma máquina) |
| Adulterar um nó | `./adulterar-no.sh N` e `./recuperar-no.sh N` (seção 3) | `COMPOSE_ARQ=docker-compose.local.yml ./adulterar-no.sh N` (e o mesmo prefixo em `recuperar-no.sh`) |

> **Atenção:** `gerar-rede.sh` **sobrescreve** `besu-rede/config/static-nodes.json` e `permissions_config.toml`. Ao
> passar do ensaio (IPs `172.30.0.x`) para o laboratório (IPs reais), rode-o de novo com os IPs certos e apague os volumes
> antigos (`docker compose -f <arquivo> down -v`). Os dois arranjos usam os mesmos nomes de volume e de contêiner
> (`besu-noN`, `besu-data-noN`), então **não suba os dois ao mesmo tempo no mesmo computador**.

---

## 12. Como executar (passo a passo)

### 12.1 Pré-requisitos (em todos os computadores)

* **Docker** com Compose. O código em C é compilado **dentro** das imagens: não é preciso `gcc` para rodar em Docker.
* **Node.js ≥ 18** (scripts `verificar-nos.js`, `auditar.js`, `emitir.js`, `repasses.js` e o deploy dos contratos).
* O repositório clonado. No computador que fizer o **deploy dos contratos** (e a emissão de VJT), rode antes
  `npm install && npm run compile`.
* Só para o modo sem Docker (12.5): `make`, `gcc`, `libmicrohttpd-dev libcurl4-openssl-dev libssl-dev` (`make deps` no Ubuntu).

As chaves abaixo são as **contas públicas do `genesis.json`** (rede de laboratório; **nunca** use fora dele). Para não
repetir, os dois modos usam estas variáveis:

```bash
export DEPLOYER_PRIVATE_KEY=0x8f2a55949038a9610f50fb23b5883af3b4ecb3c3bb792cbcefbd1542c692be63
export SIGNER_KEYS=0x8f2a55949038a9610f50fb23b5883af3b4ecb3c3bb792cbcefbd1542c692be63,0xc87509a1c067bbde78beb793e6fa76530b6382a4c0241e5e4a9ec0a0f44dc0d3,0xae6ae8e5ccbfb04590405997ee2d52d2b330726137b875053c36d94e974d162f
```

### 12.2 Qual modo usar?

| Quero… | Use |
|---|---|
| Testar tudo no meu computador, ensaiar a apresentação | **Modo A: mesma máquina** (12.3) |
| Apresentar no laboratório, com 4 computadores | **Modo B: máquinas distintas** (12.4) |
| Só rodar os testes automatizados / desenvolver | **Modo C: sem Docker** (12.5) |

### 12.3 Modo A: tudo na mesma máquina (ensaio)

**A1. Rede Besu com 4 validadores** (um computador, 4 contêineres):
```bash
cd besu-rede
./gerar-rede.sh 172.30.0.11 172.30.0.12 172.30.0.13 172.30.0.14
docker compose -f docker-compose.local.yml up -d
node verificar-nos.js --progresso 2 http://127.0.0.1:8541 http://127.0.0.1:8542 http://127.0.0.1:8543 http://127.0.0.1:8544
cd ..
```
Esperado: 4 nós com `validadores=4`, `OK: 4 nós ativos concordam em todos os blocos` e `OK: altura X -> Y`. Se aparecer `FALHA`
nos primeiros 30 s, os nós ainda estão subindo: repita o último comando.

**A2. Contratos** (uma vez; `deploy.env` guarda os endereços):
```bash
npm install && npm run compile
export RPC_URL=http://127.0.0.1:8541
node contracts-test/deploy_dev.js | tee deploy.env
```
Opcional, **pagamento à empresa** (seção 5): acrescente
`EMPRESAS_CARTEIRAS="1=0x<carteira empresa 1>,2=0x<...>,3=0x<...>"` antes de `node contracts-test/deploy_dev.js`.

**A3. As 3 empresas** (3 contêineres na mesma máquina; a primeira vez compila o C, leva alguns minutos):
```bash
set -a; . ./deploy.env; set +a
export VAIJUNTO_BESU_ENABLED=1 BESU_RPC_URL=http://host.docker.internal:8541 TZ_OFFSET_HORAS=-3
docker compose up -d --build
docker logs empresa1 2>&1 | grep -i "Integracao Besu ativa"     # confirma a ligação com o ledger
```

**A4. Clientes** (um terminal para cada):
```bash
docker compose run --rm cliente      # passageiro; quando pedir o servidor, informe: empresa1
docker compose run --rm motorista    # motorista;  quando pedir o servidor, informe: empresa2 (ou a sua empresa)
```
No primeiro login a carteira é criada e protegida por senha (fica no volume `cliente-carteiras`/`motorista-carteiras`).
Para ver o endereço dela: menu **Ledger → 1 (Meu saldo VJT)**; a linha mostra `(carteira 0x…)`.

**A5. Dar saldo ao passageiro** (emissão 2-de-3 pelo multisig, **depois** de ele criar a carteira; use o terminal
onde carregou o `deploy.env`):
```bash
node scripts/emitir.js 0x<carteira do passageiro> 500
```

**A6. Conferir e auditar** (qualquer terminal com o `deploy.env` carregado):
```bash
export BESU_RPC_URL=$RPC_URL
node scripts/auditar.js saldo 0x<carteira>
node scripts/auditar.js verificar
```

**A7. Provocar falhas** (o que o tutor pede na arguição):
```bash
docker stop besu-no4 && docker start besu-no4          # um validador cai e volta
docker kill empresa2 && docker start empresa2           # uma empresa cai e volta
(cd besu-rede && COMPOSE_ARQ=docker-compose.local.yml ./adulterar-no.sh 2)     # nó 2 reescreve o histórico
node besu-rede/verificar-nos.js http://127.0.0.1:8541 http://127.0.0.1:8542 http://127.0.0.1:8543 http://127.0.0.1:8544
(cd besu-rede && COMPOSE_ARQ=docker-compose.local.yml ./recuperar-no.sh 2)     # reintegra o nó 2
```

**A8. Encerrar e limpar:**
```bash
docker compose down -v
docker compose -f besu-rede/docker-compose.local.yml down -v
```

### 12.4 Modo B: máquinas distintas (laboratório)

**B0. Planejamento.** Exemplo com 4 computadores (use os IPs reais, `hostname -I`, no lugar de `192.168.0.11–14`):

| Computador | IP | O que roda |
|---|---|---|
| PC1 | 192.168.0.11 | Besu **nó 1** + servidor da **Empresa 1** + clientes |
| PC2 | 192.168.0.12 | Besu **nó 2** + servidor da **Empresa 2** |
| PC3 | 192.168.0.13 | Besu **nó 3** + servidor da **Empresa 3** |
| PC4 | 192.168.0.14 | Besu **nó 4** (validador independente, auditor; sem empresa) |

Portas que precisam estar liberadas entre os computadores: **30303 (tcp e udp)** entre os 4 (P2P dos validadores),
**8545/tcp** (JSON-RPC; usada pela empresa do mesmo computador e por quem audita) e, nos PCs 1–3, **8080/tcp** (API REST
entre empresas) e **65432/tcp** (clientes). Confirme antes que os computadores se enxergam (`ping 192.168.0.12`).

**B1. Gerar a configuração da rede: em CADA computador**, com **os mesmos IPs na mesma ordem** (nó 1, 2, 3, 4):
```bash
cd besu-rede
./gerar-rede.sh 192.168.0.11 192.168.0.12 192.168.0.13 192.168.0.14
```
Os arquivos gerados (`static-nodes.json`, `permissions_config.toml`) não são versionados; por isso o comando precisa
rodar em todos. IP trocado ou fora de ordem faz o nó ser recusado pelos demais (fica com 0 pares).

**B2. Subir o nó Besu: no computador N**, com o IP **dele**:
```bash
NO=1 MEU_IP=192.168.0.11 docker compose -f docker-compose.no.yml up -d       # PC1 (NO=2 e .12 no PC2; NO=3 e .13 no PC3; NO=4 e .14 no PC4)
```

**B3. Verificar a rede** (de qualquer computador; depois de os 4 estarem no ar):
```bash
node verificar-nos.js --progresso 2 http://192.168.0.11:8545 http://192.168.0.12:8545 http://192.168.0.13:8545 http://192.168.0.14:8545
```
Esperado: 4 nós, `pares=3` em cada um, `OK … concordam em todos os blocos` e `OK: altura X -> Y`.
**Não avance enquanto isto não passar**: o resto depende da rede.

**B4. Contratos: uma vez, em um computador** (por exemplo, o PC1), com `npm install && npm run compile` já feitos:
```bash
export RPC_URL=http://192.168.0.11:8545
node contracts-test/deploy_dev.js | tee deploy.env
```
Depois **copie o `deploy.env` para os PCs 2 e 3** (`scp deploy.env usuario@192.168.0.12:<pasta do projeto>/`, ou pen drive).
Ele traz os endereços dos contratos; um `deploy.env` de um deploy anterior **não serve** (contratos antigos). Para o
**pagamento à empresa**, veja a observação em A2.

**B5. Servidor da empresa: no computador N (1 a 3)**, com o `deploy.env` na pasta do projeto:
```bash
set -a; . ./deploy.env; set +a
export VAIJUNTO_BESU_ENABLED=1 BESU_RPC_URL=http://host.docker.internal:8545 TZ_OFFSET_HORAS=-3
EMPRESA_ID=1 PEERS="2=http://192.168.0.12:8080,3=http://192.168.0.13:8080" docker compose -f docker-compose.empresa.yml up -d --build   # PC1
EMPRESA_ID=2 PEERS="1=http://192.168.0.11:8080,3=http://192.168.0.13:8080" docker compose -f docker-compose.empresa.yml up -d --build   # PC2
EMPRESA_ID=3 PEERS="1=http://192.168.0.11:8080,2=http://192.168.0.12:8080" docker compose -f docker-compose.empresa.yml up -d --build   # PC3
docker logs empresa1 2>&1 | grep -i "Integracao Besu ativa"                                                                                 # troque pelo número da empresa
```
O servidor fala com o nó Besu **do mesmo computador** (`host.docker.internal:8545`); a ligação entre as empresas é o `PEERS`.

**B6. Clientes: no computador da empresa** (ou em qualquer outro, apontando para o IP dessa empresa):
```bash
docker compose run --rm cliente      # passageiro; servidor: 192.168.0.11 (IP do computador da SUA empresa; porta 65432)
docker compose run --rm motorista    # motorista;  servidor: o IP da empresa dele
```
No primeiro login a carteira é criada (menu **Ledger → 1** mostra `(carteira 0x…)`).

**B7. Dar saldo ao passageiro** (de qualquer computador com Node, o `deploy.env` carregado e `SIGNER_KEYS` exportada):
```bash
export RPC_URL=http://192.168.0.11:8545
node scripts/emitir.js 0x<carteira do passageiro> 500
```

**B8. Provocar falhas na apresentação** (cada comando no computador indicado):
```bash
# PC4: um validador cai e volta (a rede segue com 3 de 4)
docker stop besu-no4;  docker start besu-no4
# PC2: a empresa 2 cai e volta (recupera-se sozinha)
docker kill empresa2;  docker start empresa2
# PC2: o nó 2 reescreve o próprio histórico e depois é reintegrado
(cd besu-rede && ./adulterar-no.sh 2)      # ... e depois:  (cd besu-rede && ./recuperar-no.sh 2)
# de qualquer PC: provar o que a rede fez
node besu-rede/verificar-nos.js http://192.168.0.11:8545 http://192.168.0.12:8545 http://192.168.0.13:8545 http://192.168.0.14:8545
```

**B9. Checklist, 30 minutos antes de apresentar:** (1) `verificar-nos.js` com os 4 nós `OK`; (2) `deploy.env` **do deploy
atual** nos PCs 1–3; (3) `docker logs empresaN` mostra `Integracao Besu ativa`; (4) passageiro com saldo
(`auditar.js saldo`); (5) ensaie uma reserva completa e uma queda de nó; (6) firewall liberado nas portas acima.

### 12.5 Modo C: sem Docker (desenvolvimento e testes automatizados)

```bash
make deps                     # uma vez (Ubuntu)
make && npm install && npm run compile
npx hardhat node              # terminal 1 (porta 8545; use outro terminal para o resto)
npm run test:contratos        # 31 cenários de contrato
npm run test:e2e              # 19 cenários ponta a ponta (é mais seguro reiniciar o hardhat node antes de cada execução)
npm run test:rede             # Besu real em Docker (independente do hardhat node: usa as portas 8541–8544)
```

### 12.6 Problemas comuns

| Sintoma | Causa provável | O que fazer |
|---|---|---|
| `verificar-nos.js` mostra `pares=0` em todos os nós | Firewall na porta 30303, ou IPs diferentes/fora de ordem no `gerar-rede.sh` | Liberar a porta; rodar `gerar-rede.sh` com os mesmos IPs em todos; `docker compose -f docker-compose.no.yml down -v` e subir de novo |
| Só **um** nó com `pares=0` | O `gerar-rede.sh` daquele computador usou IPs diferentes (ou o nó foi adulterado) | Repetir o B1 nele; se foi a adulteração, `./recuperar-no.sh N` |
| `port is already allocated` / `EADDRINUSE` na 8545 | Outro serviço na porta (outro Besu, `hardhat node`) | `ss -ltnp \| grep 8545`; pare o outro serviço |
| Empresa sem a linha `Integracao Besu ativa` | `deploy.env` não carregado, ou `BESU_RPC_URL` errada | Refazer `set -a; . ./deploy.env; set +a` e o `export`; subir a empresa de novo |
| Cliente: `O SERVIDOR ESTA OFFLINE` | IP/nome errado, porta 65432 bloqueada, empresa fora do ar | Conferir o IP (modo B) ou `empresaN` (modo A); `docker ps`; firewall |
| Reserva recusada | Passageiro sem VJT | `node scripts/emitir.js 0x<carteira> 500` |
| Tudo falha depois de mexer nos contratos | `deploy.env` antigo | `npm run compile`, novo deploy e novo `deploy.env` em todos os PCs |
| Nada funciona depois de trocar de modo (A ↔ B) | Volumes e `static-nodes.json` do arranjo anterior | `docker compose … down -v` nos dois arquivos e refazer o B1 (ou A1) |

---

## 13. Limites conhecidos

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

---

## Referências

Links acessados em 07/12/2026.

**Blockchain, consenso e sistemas distribuídos**

1. NAKAMOTO, S. *Bitcoin: A Peer-to-Peer Electronic Cash System*. 2008. <https://bitcoin.org/bitcoin.pdf>
2. CASTRO, M.; LISKOV, B. *Practical Byzantine Fault Tolerance*. In: Proc. 3rd Symposium on Operating Systems Design and
   Implementation (OSDI), 1999. <https://pmg.csail.mit.edu/papers/osdi99.pdf>
3. SALTINI, R.; HYLAND-WOOD, D. *IBFT 2.0: A Safe and Live Variation of the IBFT Blockchain Consensus Protocol for
   Eventually Synchronous Networks*. arXiv:1909.10194, 2019. <https://arxiv.org/abs/1909.10194>
4. MONIZ, H. *The Istanbul BFT Consensus Algorithm*. arXiv:2002.03613, 2020. <https://arxiv.org/abs/2002.03613>
5. LAMPORT, L. *Time, Clocks, and the Ordering of Events in a Distributed System*. Communications of the ACM, v. 21, n. 7,
   p. 558–565, 1978. <https://doi.org/10.1145/359545.359563> (relógio lógico usado desde o Problema 2)
6. GRAY, J.; LAMPORT, L. *Consensus on Transaction Commit*. ACM Transactions on Database Systems, v. 31, n. 1,
   p. 133–160, 2006. <https://doi.org/10.1145/1132863.1132867> (base conceitual do 2PC usado na reserva atômica)

**Ethereum, contratos e token**

7. WOOD, G. *Ethereum: A Secure Decentralised Generalised Transaction Ledger* (Yellow Paper).
   <https://ethereum.github.io/yellowpaper/paper.pdf>
8. VOGELSTELLER, F.; BUTERIN, V. *EIP-20: Token Standard*. <https://eips.ethereum.org/EIPS/eip-20>

**Hyperledger Besu**

9. Hyperledger Besu: documentação oficial. <https://besu.hyperledger.org/>
10. Besu: *Configure QBFT consensus*. <https://besu.hyperledger.org/private-networks/how-to/configure/consensus/qbft>
11. Besu: *Proof of authority consensus protocols*. <https://besu.hyperledger.org/private-networks/concepts/poa>
12. Besu: *Permissioning*. <https://besu.hyperledger.org/private-networks/concepts/permissioning>
13. Besu: *Use local permissioning*. <https://besu.hyperledger.org/private-networks/how-to/use-local-permissioning>
14. LF Decentralized Trust: *Besu*. <https://www.lfdecentralizedtrust.org/projects/besu>
15. Hyperledger Besu: repositório. <https://github.com/hyperledger/besu>

**Ferramentas**

16. *Solidity Documentation*. <https://docs.soliditylang.org/>
17. *ethers.js v6 Documentation*. <https://docs.ethers.org/v6/>
18. *Hardhat Documentation*. <https://hardhat.org/docs>
19. *Docker Documentation*. <https://docs.docker.com/>

**Documentação do próprio projeto:** [`README_BLOCKCHAIN.md`](README_BLOCKCHAIN.md) (contratos e fluxos em detalhe).