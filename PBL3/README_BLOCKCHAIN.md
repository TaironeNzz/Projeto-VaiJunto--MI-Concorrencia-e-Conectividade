# VAIJUNTO — camada Hyperledger Besu

Este diretório descreve a primeira camada de blockchain adicionada à versão C do consórcio. O sistema de empresas, a API REST entre servidores e o Two-Phase Commit (2PC) continuam sendo a base das reservas de assentos. A blockchain passa a ser a fonte compartilhada dos créditos, do escrow dos itinerários e do histórico de reputação.

## 1. Arquitetura

- **Hyperledger Besu + QBFT:** rede permissionada com validadores do consórcio. O Quickstart de desenvolvimento fornece quatro validadores e um nó RPC não validador. Em produção, cada empresa deve consultar seu próprio nó RPC; compartilhar um único `rpcnode` é aceitável para a demonstração local, mas cria um ponto único de acesso.
- **ConsortiumMultisig:** governança com múltiplas assinaturas. No exemplo, as três empresas são signatárias e duas aprovações são exigidas para emissão de tokens e alteração das regras do escrow.
- **VaiJuntoToken (VJT):** token fungível ERC-20 compatível, com 18 casas decimais e emissão limitada por um teto fixo.
- **VaiJuntoEscrow:** bloqueia o valor integral no momento da reserva, recebe confirmações de conclusão e paga os motoristas numa única transação EVM.
- **VaiJuntoReputation:** registra avaliações e ocorrências em histórico append-only, com autoria vinculada a `msg.sender` e evidências referenciadas por hash.
- **src/Blockchain/besu_client.c:** cliente JSON-RPC para o servidor C. Ele consulta chain ID/bloco/contratos e transmite transações já assinadas.

## 2. Governança e identidades

Os três endereços de `CONSORTIUM_SIGNERS` devem ser carteiras de governança das empresas, não endereços dos validadores Besu. O contrato multisig exige duas aprovações de três para as operações administrativas. O quarto validador do QBFT participa do consenso da rede, não da autorização financeira.

Os endereços Ethereum identificam as contas no ledger. E-mail, senha, nome completo e outros dados pessoais continuam fora da blockchain. Cada usuário precisa ter uma carteira Ethereum cuja chave privada seja controlada pelo próprio usuário. O Besu não gerencia contas ou chaves privadas e a API aceita transações assinadas via `eth_sendRawTransaction`.

**Importante:** as carteiras Ed25519/EdDSA criadas com `libsodium` no código C anterior não assinam transações Ethereum. Para operar VJT, será necessário acrescentar uma chave secp256k1/ECDSA por usuário (ou usar carteira externa) e vincular o endereço Ethereum ao cadastro local. Não reutilize chaves privadas dos validadores como carteiras de usuários.

## 3. Contratos

### VaiJuntoToken

- Símbolo `VJT`, 18 casas decimais.
- `transfer`, `approve` e `transferFrom` para movimentação e autorização do escrow.
- `mint` só pode ser chamado pelo endereço `ConsortiumMultisig`.
- O limite de emissão (`cap`) é definido no deploy.

### VaiJuntoEscrow

Para criar uma reserva, o passageiro primeiro aprova o contrato de escrow no token (`approve(escrow, total)`) e depois chama `reserveItinerary` com:

- ID único `bytes32` do itinerário/2PC;
- uma carteira de motorista para cada trecho;
- valor de cada trecho em unidades mínimas do VJT;
- horário previsto de partida em Unix timestamp;
- uma assinatura EIP-712 de cada motorista aceitando aquele trecho, passageiro, valor e partida.

As assinaturas dos motoristas impedem que o passageiro indique unilateralmente um endereço como recebedor sem que o dono da carteira tenha aceitado aquele pagamento. A assinatura é vinculada ao chain ID e ao endereço do contrato, evitando reutilização em outra rede/contrato. O tipo EIP-712 assinado é:

```javascript
const domain = {
  name: "VAIJUNTOEscrow",
  version: "1",
  chainId,
  verifyingContract: escrowAddress,
};
const types = {
  DriverAcceptance: [
    { name: "reservationId", type: "bytes32" },
    { name: "passenger", type: "address" },
    { name: "driver", type: "address" },
    { name: "amount", type: "uint256" },
    { name: "departureAt", type: "uint64" },
  ],
};
const value = { reservationId, passenger, driver, amount, departureAt };
const signature = await carteiraMotorista.signTypedData(domain, types, value);
```

O passageiro então chama `token.approve(escrowAddress, total)` e `escrow.reserveItinerary(reservationId, driverWallets, amounts, departureAt, driverApprovals)`.

O total é transferido para o contrato e fica bloqueado. Cada motorista chama `markSegmentCompleted` para cada trecho que dirigiu (o mesmo motorista pode aparecer em mais de um trecho); o passageiro chama `confirmPassengerCompletion` quando confirma a conclusão de todo o itinerário. Depois dessas confirmações, qualquer participante pode chamar `releasePayment`. Os pagamentos a todos os motoristas acontecem na mesma transação EVM: se uma transferência falhar, todas são revertidas.

O passageiro pode chamar `cancelReservation`. O contrato aplica os percentuais e prazos de cancelamento gravados no contrato. O reembolso volta ao passageiro e a retenção é distribuída proporcionalmente entre os motoristas dos trechos. Essa distribuição da retenção é a política demonstrativa escolhida para não criar uma conta financeira central; deve ser validada/ajustada pelo consórcio antes da apresentação.

### VaiJuntoReputation

- O passageiro e os motoristas podem avaliar uns aos outros depois de um itinerário pago.
- Um participante pode registrar ocorrência sobre outro participante do mesmo itinerário.
- Cada registro guarda autor, usuário relacionado, tipo, data, ID do itinerário e hash de evidência.
- Não existem funções de editar ou excluir registros.
- O hash da evidência comprova a correspondência com um arquivo externo, não a veracidade da denúncia. A blockchain prova quem publicou o registro e que ele não foi alterado; não decide se o relato é verdadeiro.

## 4. Implantação na rede Besu

A rede gerada pelo Besu Quickstart normalmente expõe JSON-RPC em `http://localhost:8545`. Verifique o chain ID real antes de configurar o Hardhat:

```bash
curl -s -X POST http://localhost:8545 \
  -H 'Content-Type: application/json' \
  -d '{"jsonrpc":"2.0","method":"eth_chainId","params":[],"id":1}'
```

Na raiz do projeto:

```bash
npm install
cp .env.besu.example .env
```

Edite `.env` e informe:

- `BESU_RPC_URL`: endpoint RPC do nó `rpcnode`;
- `BESU_CHAIN_ID`: valor hexadecimal convertido para decimal (opcional; não copie o texto hexadecimal sem converter);
- `DEPLOYER_PRIVATE_KEY`: chave de uma conta de desenvolvimento com saldo de gas;
- `CONSORTIUM_SIGNERS`: três endereços públicos de carteiras de governança, separados por vírgula;
- `CONSORTIUM_THRESHOLD=2`.

Implante os contratos:

```bash
npm run compile
npm run deploy:besu
```

O script grava os endereços dos contratos em `deployments/<chainId>.json`. Não versione `.env` nem chaves privadas. Use somente contas descartáveis da rede privada de desenvolvimento.

### Observação sobre as contas do Quickstart

O nó RPC Besu não oferece `eth_sendTransaction` como mecanismo de gestão de carteiras. A aplicação deve assinar a transação fora do Besu e enviar o hexadecimal assinado por `eth_sendRawTransaction`. Para desenvolvimento, pode-se usar uma carteira externa ou uma ferramenta de assinatura compatível com Ethereum. Não exponha a chave privada de implantação no servidor RPC. O endpoint `localhost:8545` funciona quando o cliente está no mesmo host; dentro de outro contêiner, use uma rede Docker compartilhada (`http://rpcnode:8545`) ou o endereço de host apropriado. Não publique o JSON-RPC aberto na internet: use firewall e autenticação para redes entre computadores.

## 5. Cliente C — JSON-RPC

O módulo `src/Blockchain/besu_client.h/.c` implementa:

- `besu_rpc`: método JSON-RPC genérico;
- `besu_obter_chain_id` e `besu_obter_numero_bloco`;
- `besu_eth_call`: consulta leitura de contrato;
- `besu_enviar_transacao_assinada`: envio de transação já assinada;
- `besu_obter_recibo`: consulta o receipt da transação.

Dependências: `libcurl` e `cJSON` já presente no repositório. Compile o módulo isoladamente:

```bash
gcc -Wall -Wextra -std=c11 -I cJSON -I src/Blockchain \
  $(pkg-config --cflags libcurl) \
  -c src/Blockchain/besu_client.c -o bin/besu_client.o
```

O módulo não guarda chaves, não assina transações e não usa `eth_sendTransaction`. A serialização ABI e a assinatura secp256k1/EIP-1559 precisam ocorrer antes de chamar `besu_enviar_transacao_assinada`. O cliente atual não envia cabeçalho JWT; portanto, ele deve ficar restrito à rede local de desenvolvimento até acrescentarmos autenticação no transporte.

## 6. Integração com o 2PC existente

O ZIP recebido contém a versão anterior (Problema 2): ela ainda não tem campos `walletAddress` para passageiros/motoristas, nem valores monetários em unidades inteiras, nem uma confirmação de conclusão do passageiro/motorista associada à transação de reserva. Portanto, a camada on-chain está implementada separadamente nesta etapa, sem inserir uma chamada prematura dentro de `consorcioConfirmarItinerario`.

O ponto correto da integração é depois que todos os participantes votarem SIM no PREPARE e antes de o coordenador persistir COMMIT:

1. obter a carteira do passageiro, as carteiras dos motoristas e o valor de cada trecho;
2. verificar se o passageiro aprovou o gasto do token para o escrow;
3. criar o escrow on-chain e aguardar o receipt de sucesso;
4. só então persistir COMMIT no coordenador e propagar para as empresas;
5. se o escrow falhar, persistir ABORT e liberar os assentos PREPARED;
6. concluir o itinerário com confirmações, liberando todo o pagamento numa única chamada ao contrato.

A comunicação entre o ledger e o 2PC não é uma transação distribuída atômica única. A integração final deve usar o ID da transação como chave idempotente, armazenar a hash da transação Besu no log durável do coordenador e recuperar operações pendentes após reinicialização. Não tratar timeout HTTP como prova de falha on-chain: consultar o receipt/estado antes de repetir ou compensar.

### Ajustes necessários no modelo C antes da integração completa

- Adicionar um `walletAddress` Ethereum ao cadastro de passageiros e motoristas.
- Vincular endereço a identidade autenticada sem guardar chave privada do usuário no servidor da empresa.
- Substituir `float preco` por um inteiro de unidade mínima do token ou representação decimal exata; nunca converter valores monetários de `float` diretamente para uint256.
- Definir a política formal de cancelamento com as empresas.
- Criar ações para cada motorista confirmar seu trecho concluído e para o passageiro confirmar a conclusão total.
- Persistir `reservationId`, chain ID, endereço do contrato, hash da transação, receipt/status e estado de reconciliação junto ao registro 2PC.

## 7. Política de cancelamento demonstrativa

Os valores do `.env.besu.example` são apenas um ponto de partida didático:

- pelo menos 24 horas antes: reembolso de 100%;
- entre 2 e 24 horas: reembolso de 50%;
- menos de 2 horas: reembolso de 0%;
- o valor retido é distribuído proporcionalmente entre os motoristas.

A política pode ser alterada somente por uma transação aprovada pelo multisig. Não apresente esses percentuais como regras finais do VAIJUNTO sem aprovação do grupo.


## 8. Documentação de referência

- [Besu Developer Quickstart](https://docs.besu-eth.org/private-networks/tutorials/quickstart): rede de desenvolvimento QBFT com quatro validadores e nó RPC.
- [Besu JSON-RPC](https://docs.besu-eth.org/public-networks/how-to/use-besu-api): métodos JSON-RPC e observações sobre assinatura de transações.
- [Besu QBFT](https://docs.besu-eth.org/private-networks/how-to/configure/consensus/qbft): quorum e tolerância a falhas do consenso.
- [Solidity 0.8.24](https://docs.soliditylang.org/en/v0.8.24/): versão fixada na configuração deste projeto.
