#ifndef VAIJUNTO_VJCHAIN_H
#define VAIJUNTO_VJCHAIN_H
/*
 * vjchain - acesso do SERVIDOR DA EMPRESA ao ledger (Besu).
 *
 * Princípio: o servidor NUNCA tem a chave de usuário. Ele apenas
 *   (1) informa os parâmetros para o usuário assinar (chainId, contratos, nonce),
 *   (2) repassa ("relay") a transação JÁ ASSINADA e confere o recibo,
 *   (3) consulta o estado público (eth_call) para responder a qualquer pessoa,
 *   (4) envia chamadas SEM PERMISSÃO (releasePayment, cancelarPorTrechoCancelado,
 *       registrarCancelamentoTardio) com uma conta própria da empresa, só para dar andamento
 *       a regras que a própria rede já decidiu (não concede nenhum poder à empresa).
 * Qualquer pessoa pode fazer os mesmos passos direto num nó Besu (ver scripts/auditar.js).
 */
#include "cJSON.h"

typedef struct {
    int habilitado;
    unsigned long long chain_id;
    char token[43], escrow[43], registro[43], reputacao[43];
} VjContratos;

/* Lê BESU_RPC_URL, BESU_CHAIN_ID, VAIJUNTO_TOKEN_ADDRESS, BESU_ESCROW_ADDRESS, VAIJUNTO_REGISTRO_ADDRESS,
 * VAIJUNTO_REPUTACAO_ADDRESS, VAIJUNTO_BESU_ENABLED. Retorna 1 se habilitado e configurado. */
int vjchain_iniciar(void);
int vjchain_habilitado(void);
const VjContratos *vjchain_contratos(void);

/* {"chainId","contratos":{...},"nonce","maxFeePerGas","maxPriorityFeePerGas","gasLimit"} para `endereco`. */
cJSON *vjchain_parametros(const char *endereco);

/* Envia a transação assinada e espera o recibo (até timeout). Resposta:
 * {"status":"CONFIRMADA"|"REVERTIDA"|"PENDENTE"|"REJEITADA","txHash","blockNumber","eventos":[nomes],"erro"} */
cJSON *vjchain_repassar(const char *raw_hex, int timeout_ms);

/* Consultas somente leitura. req: {"consulta":"saldo|trecho|itinerario|trechos_motorista|reputacao|registro",
 * "endereco":"0x..","id":"0x<32 bytes>"}. Retorna objeto JSON (ou {"erro":...}). */
cJSON *vjchain_consultar(const cJSON *req);

/* Chamada sem permissão feita pela conta da empresa. 1 = confirmada; 0 = falhou/pendente. */
int vjchain_chamada_empresa(const char *contrato, const char *calldata, char *erro, size_t tam_erro);

/* Atalhos usados pelos fluxos do servidor. */
int vjchain_liberar_pagamento_se_pronto(const char *reservation_id_hex);
int vjchain_processar_cancelamento(const char *reservation_id_hex); /* tardio + reembolso por trecho cancelado */
/* Status do itinerário no Registro: 0 inexistente, 1 reservado, 2 concluído, 3 cancelado; -1 erro. */
int vjchain_status_itinerario(const char *reservation_id_hex);
/* Verifica se o itinerário on-chain contém exatamente estes trechoIds (mesma ordem). 1 = confere. */
int vjchain_itinerario_confere(const char *reservation_id_hex, const unsigned char (*ids)[32], size_t n);
/* Dados de um trecho: motorista, preço (wei BE32), partida; retorna 1 se existe e está ativo. */
int vjchain_trecho_ativo(const unsigned char id[32], char motorista[43], unsigned char preco[32], unsigned long long *partida,
                         unsigned long long *capacidade);

#endif
