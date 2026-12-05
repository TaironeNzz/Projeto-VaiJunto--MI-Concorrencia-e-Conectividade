# VAIJUNTO — ledger distribuído (Hyperledger Besu)

> Detalhamento técnico dos contratos e fluxos. O README principal (`README.md`) segue o barema e traz o roteiro de execução com a rede Besu em vários computadores (`besu-rede/`).

Nesta versão **o dinheiro, os trechos e a conduta dos usuários não pertencem a nenhuma empresa**: ficam num ledger
Besu (QBFT) replicado entre as empresas. Os servidores C continuam coordenando o 2PC dos assentos, mas **não guardam
saldos, pagamentos nem reputação, e não têm poder para alterá-los**.

## 1. Visão geral

```
 passageiro / motorista (cliente C)            empresa N (servidor C)                    rede Besu (todas as empresas)
 ┌─────────────────────────────┐   JSON/TCP   ┌──────────────────────────┐  JSON-RPC   ┌──────────────────────────────┐
 │ carteira secp256k1 local    │ ───────────► │ 2PC de assentos (REST)   │ ──────────► │ VaiJuntoToken      (VJT)     │
 │ ASSINA cada operação        │  tx assinada │ repassa a tx assinada    │             │ VaiJuntoRegistro   (trechos) │
 │ (a chave nunca sai do cliente)│ ◄───────── │ consulta o ledger        │ ◄────────── │ VaiJuntoEscrow     (dinheiro)│
 └─────────────────────────────┘   resultado  └──────────────────────────┘   eth_call  │ VaiJuntoReputation (conduta) │
                                                                                         │ ConsortiumMultisig (governo) │
                                                                                         └──────────────────────────────┘
 auditor (scripts/auditar.js) ───────────────────────────────────────────────────────────► direto no nó, sem empresa
```

Cada cliente continua usando **a interface da sua própria empresa**; a empresa só repassa (`bc_enviar`) a transação já
assinada. Se uma empresa tentar fraudar, não consegue assinar por ninguém e qualquer outra empresa vê o ledger igual.

## 2. Contratos (`contracts/`)

| Contrato | Papel |
|---|---|
| `VaiJuntoToken` | ERC-20 do VJT (18 casas). Só o multisig emite. `transfer`/`transferFrom` registram posse; saldo subtraído antes de somar ⇒ **sem gasto duplo**. |
| `VaiJuntoRegistro` | **Livro-razão dos trechos e itinerários.** Cadastro/cancelamento do trecho (assinados pelo motorista) e reserva/conclusão/cancelamento do itinerário (só o escrow escreve). Histórico de eventos append-only, consultável por trecho, itinerário e usuário. |
| `VaiJuntoEscrow` | Bloqueia o total do itinerário, paga **todos** os motoristas na mesma transação, aplica a política de cancelamento. |
| `VaiJuntoReputation` | Avaliações, ausências no embarque, cancelamentos tardios e denúncias, **por carteira** (não por empresa). Sem função de editar/apagar. |
| `ConsortiumMultisig` | Governança 2-de-3 (emissão de VJT, política de cancelamento). |

### 2.1 Registro de trechos (`VaiJuntoRegistro`)

| Operação | Quem pode | Evento gravado |
|---|---|---|
| `registrarTrecho(empresa, idLocal, origem, destino, partida, vagas, preço)` | qualquer carteira; `msg.sender` vira o **motorista e o destino dos pagamentos** | `TRECHO_CADASTRADO` |
| `cancelarTrecho(id)` | só o motorista dono | `TRECHO_CANCELADO` |
| (via escrow) reserva do itinerário | só o escrow | `ITINERARIO_RESERVADO` |
| (via escrow) motorista conclui o trecho | só o escrow, a pedido do motorista | `TRECHO_CONCLUIDO` |
| (via escrow) pagamento liberado | só o escrow | `ITINERARIO_CONCLUIDO` |
| (via escrow) cancelamento | só o escrow | `ITINERARIO_CANCELADO` |

* `trechoId = keccak256(abi.encode(empresaId, idLocal, motorista))`: ninguém "toma" o id de outro motorista, e qualquer
  servidor calcula o id sem consultar a cadeia.
* O **preço e a carteira recebedora vêm do registro**, não do passageiro ⇒ ninguém desvia pagamento nem altera preço.
* O registro também conta as vagas (`reservados < capacidade`) e impede a mesma pessoa de reservar o mesmo trecho duas
  vezes: **dupla proteção** além do 2PC local.
* Consultas: `getTrecho`, `getItinerario`, `eventosDoTrecho`, `eventosDoItinerario`, `eventosDoUsuario`,
  `trechosDoMotorista`, `itinerariosDoPassageiro`, `itinerariosDoTrecho`, `totalEventos/getEvento`.

### 2.2 Escrow (`VaiJuntoEscrow`)

1. `reserveItinerary(reservationId, trechoIds[])` — o passageiro (com `approve` prévio) trava o total; o registro valida
   trechos ativos/vagas e devolve motoristas e preços.
2. `markSegmentCompleted(reservationId, i)` — cada motorista conclui **só o seu trecho**, e só depois da partida dele.
3. `confirmPassengerCompletion(reservationId)` — o passageiro confirma, só depois da partida.
4. `releasePayment(reservationId)` — qualquer um pode acionar; exige todos os trechos + passageiro. As transferências
   a todos os motoristas ocorrem **na mesma transação EVM: ou todos recebem ou ninguém** (sem pagamento parcial).
5. `cancelReservation(reservationId)` — só o passageiro. A rede aplica a política (≥24 h: 100 %; 2–24 h: 50 %; <2 h: 0 %,
   configurável pelo multisig) e distribui a retenção entre os motoristas proporcionalmente.
6. `cancelarPorTrechoCancelado(reservationId)` — **qualquer pessoa** aciona; se o motorista cancelou um trecho no
   registro, o passageiro recebe 100 % de volta. Quem decide é a rede, não o servidor de uma empresa.

### 2.3 Reputação (`VaiJuntoReputation`)

| Registro | Como entra | Quem pode |
|---|---|---|
| `AVALIACAO` (1–5) | `recordReview` | participante do itinerário **já pago**; passageiro↔motorista, sem duplicidade, não avalia a si mesmo |
| `AUSENCIA_EMBARQUE` | `recordIncident` | participante; só **depois do horário de partida** |
| `DENUNCIA` | `recordIncident` | participante do itinerário |
| `CANCELAMENTO_TARDIO` | `registrarCancelamentoTardio` | **derivado do escrow** (cancelou dentro da janela de reembolso integral). Qualquer um aciona; o autor gravado é o próprio escrow ("regra aplicada pela rede"); vale também para o **motorista** que cancela tarde |

* O registro fica na carteira do usuário. `getSummary` mantém contadores recalculáveis a partir dos registros brutos
  (`scripts/auditar.js verificar` confere). Comentários/evidências ficam fora da cadeia: só o **hash** é gravado.
* Nenhuma empresa apaga/edita/oculta: não há função para isso. Se um servidor omitir uma nota na tela, qualquer outro
  servidor ou o auditor mostra a verdadeira.
* **Limite conhecido:** o histórico segue a *carteira*. Um motorista que cria outra carteira começa sem histórico (o
  "tempo de existência" `primeiroRegistroEm` aparece na consulta para o passageiro desconfiar de contas novas). Impedir
  isso por completo exigiria identidade verificada (KYC), que está fora do escopo.

## 3. Fluxos e quem assina

| Passo | Cliente | Servidor da empresa | Ledger |
|---|---|---|---|
| Cadastrar trecho | `cadastrar_trecho` → recebe os dados → **assina** `registrarTrecho` → `confirmar_trecho_chain` | cria o trecho *pendente* (invisível), repassa a tx, confere o que foi gravado e só então ativa | `TRECHO_CADASTRADO` |
| Reservar | **assina** `approve` e `reserveItinerary` → `confirmar_itinerario` | 2PC dos assentos; só envia a tx depois do COMMIT; confere se os trechos on-chain = trechos do 2PC | `ITINERARIO_RESERVADO` |
| Cancelar reserva | **assina** `cancelReservation` | repassa; só então libera os assentos locais | `ITINERARIO_CANCELADO` (+ tardio) |
| Cancelar trecho | **assina** `cancelarTrecho` | repassa; dispara `cancelarPorTrechoCancelado` | `TRECHO_CANCELADO` + reembolso |
| Concluir | motorista **assina** `markSegmentCompleted`; passageiro **assina** `confirmPassengerCompletion` | repassa e tenta `releasePayment` | `TRECHO_CONCLUIDO`, `ITINERARIO_CONCLUIDO` |
| Avaliar/denunciar | **assina** `recordReview/recordIncident` | repassa | `ReputationRecorded` |

Ações TCP novas no servidor: `bc_parametros` (chainId, contratos, nonce), `bc_enviar` (repasse de tx assinada),
`bc_consultar` (`saldo`, `trecho`, `itinerario`, `trechos_motorista`, `itinerarios_passageiro`, `reputacao`, `usuario`),
`confirmar_trecho_chain`. Com a blockchain ligada, `cadastrar_rota` (várias pernas de uma vez) é recusado: cada trecho
precisa da assinatura do motorista; cadastre um por vez.

## 4. Por que é seguro (pontos para a arguição)

1. **Imutabilidade / adulteração.** QBFT é de finalidade imediata: um bloco precisa de ⅔+1 validadores. Um nó que
   alterar seu próprio histórico gera hashes diferentes e é ignorado pelos demais; a rede continua com o subconjunto
   honesto (tolera f falhas com 3f+1 validadores).
2. **Gasto duplo.** O saldo é debitado no mesmo bloco da reserva; a EVM serializa as transações e o nonce de cada
   conta impede repetição de uma assinatura.
3. **Atribuição.** Toda operação é assinada com secp256k1 (EIP-1559, `chainId` na assinatura ⇒ sem replay entre
   redes). O contrato usa `msg.sender`: ninguém gasta crédito alheio, reserva por outro nem avalia sem ter viajado.
4. **Atomicidade do pagamento.** Um único `releasePayment` paga todos os motoristas ou reverte tudo.
5. **Regras fora do alcance das empresas.** Política de cancelamento, reembolso por trecho cancelado e cancelamento
   tardio são código do contrato; as empresas só repassam transações.
6. **Sem ponto central.** Nenhum banco compartilhado: o estado está no ledger replicado; empresas apenas coordenam
   assentos. Qualquer participante audita com `scripts/auditar.js` falando direto com **seu** nó.
7. **Limites honestos:** o contrato prova *quem* registrou uma denúncia/ausência e *quando*, não que ela é verdadeira;
   a identidade é a carteira (ver limite na seção 2.3); chaves perdidas não são recuperáveis.

## 5. Implantação (Besu)

Gás é gratuito na rede do consórcio (`zeroBaseFee`, `min-gas-price=0`); os clientes assinam com taxa 0.

```bash
npm install
cp .env.besu.example .env           # BESU_RPC_URL, DEPLOYER_PRIVATE_KEY, CONSORTIUM_SIGNERS (3 carteiras), ...
npm run compile
npm run deploy:besu                 # implanta Multisig, Token, Registro, Escrow, Reputação e vincula Escrow→Registro
```

O script imprime (e grava em `deployments/<chainId>.json`) os endereços. Exporte para **cada empresa**:

```bash
export VAIJUNTO_BESU_ENABLED=1
export BESU_RPC_URL=http://<no-besu-local>:8545
export BESU_CHAIN_ID=<decimal>
export VAIJUNTO_TOKEN_ADDRESS=0x...     BESU_ESCROW_ADDRESS=0x...
export VAIJUNTO_REGISTRO_ADDRESS=0x...  VAIJUNTO_REPUTACAO_ADDRESS=0x...
export TZ_OFFSET_HORAS=-3               # fuso usado para converter data/hora do trecho em timestamp
export VJ_DEBUG=1                       # (opcional) explica por que uma chamada sem permissão foi adiada
make cluster-up                         # ou make run-empresaN em cada computador
```

Cada empresa usa a **conta própria** apenas para chamadas sem permissão (`releasePayment`,
`cancelarPorTrechoCancelado`, `registrarCancelamentoTardio`), que podem ser feitas por qualquer um. Opcional:
`EMPRESA_PRIVATE_KEY=0x...` (senão uma chave efêmera é gerada).

**Emitir VJT para um passageiro** (governança 2-de-3):
`node scripts/mint_dev_tokens.js` (veja o cabeçalho do script) ou `contracts-test/deploy_dev.js` com `MINT_TO`.

**Cenário da arguição (o tutor derruba nós / adultera histórico):** pare 1 dos 4 validadores do Quickstart
(`docker stop <no>`): a rede continua produzindo blocos (3 de 4 ≥ ⅔+1). Reinicie-o: ele sincroniza e descarta
qualquer cadeia divergente. Mostre `node scripts/auditar.js verificar` em dois nós diferentes com o mesmo resultado.

## 6. Cliente C (menus)

* **Motorista:** `1` cadastrar trecho (assina), `2` cancelar trecho (assina), `6` concluir viagem do trecho (assina),
  `7` Ledger (saldo, reputação, auditoria, avaliar).
* **Passageiro:** `1` buscar (mostra nota do motorista lida do ledger e id on-chain), `2` cancelar reserva (assina),
  `5` concluir viagem/confirmar (assina), `6` Ledger.
* A carteira é desbloqueada no login (keystore criptografado); sem ela o cliente não consegue assinar.

## 7. Testes

| Comando | O que prova |
|---|---|
| `npm run compile && npm run test:contratos` (com `RPC_URL` de um `npx hardhat node`) | 20 cenários dos contratos: emissão 2-de-3, cadastro/cancelamento de trecho, sem assento vendido 2x, sem gasto duplo, pagamento atômico, políticas de cancelamento, reembolso por trecho cancelado, reputação e abusos |
| `npm run test:abi` | o codificador ABI em C gera exatamente os mesmos bytes que o `ethers` |
| `npm run test:e2e` (node novo, `RPC_URL`, `VJ_ARTIFACTS_DIR` se não usar Hardhat compile) | 19 cenários ponta a ponta: 3 empresas C + contratos + usuários assinando; inclui fraudes (cancelar sem assinatura, assinatura de terceiro, avaliação falsa, trecho sem registro) |
| `node scripts/auditar.js verificar` | auditoria independente: ordem dos eventos e contadores recalculados dos registros |

O `test:e2e` avança o relógio da rede (`evm_increaseTime`) para simular a viagem: use um node **novo** a cada execução.
No Besu real, aguarde as datas reais (ou cadastre trechos com partida próxima e política curta).

## 8. Referências

* Besu: <https://besu.hyperledger.org/> — QBFT: <https://besu.hyperledger.org/private-networks/how-to/configure/consensus/qbft>
* EIP-1559 (transações tipo 2), EIP-20 (token), Solidity 0.8.24.
