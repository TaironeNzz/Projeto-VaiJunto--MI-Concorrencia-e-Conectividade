#ifndef VAIJUNTO_BESU_CLIENT_H
#define VAIJUNTO_BESU_CLIENT_H

#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"

typedef struct {
    char *url;
    long timeout_ms;
} BesuCliente;

/* Inicializa um cliente JSON-RPC HTTP. Retorna 1 em sucesso, 0 em erro. */
int besu_cliente_inicializar(BesuCliente *cliente, const char *url, long timeout_ms);
void besu_cliente_destruir(BesuCliente *cliente);

/*
 * Chamada JSON-RPC genérica.
 * params deve ser um array cJSON; resultado recebe uma cópia do campo "result".
 * erro recebe mensagem legível quando a chamada falha.
 */
int besu_rpc(BesuCliente *cliente, const char *metodo, const cJSON *params,
             cJSON **resultado, char *erro, size_t tamanho_erro);

int besu_obter_chain_id(BesuCliente *cliente, uint64_t *chain_id,
                        char *erro, size_t tamanho_erro);
int besu_obter_numero_bloco(BesuCliente *cliente, uint64_t *numero_bloco,
                            char *erro, size_t tamanho_erro);

/* Executa eth_call. calldata deve ser hexadecimal com prefixo 0x. */
int besu_eth_call(BesuCliente *cliente, const char *contrato,
                  const char *remetente, const char *calldata,
                  char *retorno_hex, size_t tamanho_retorno,
                  char *erro, size_t tamanho_erro);

/* Envia somente uma transação já assinada (EIP-155/EIP-1559) em formato 0x... . */
int besu_enviar_transacao_assinada(BesuCliente *cliente, const char *transacao_raw,
                                   char *hash_tx, size_t tamanho_hash,
                                   char *erro, size_t tamanho_erro);

/* Consulta o recibo. resultado recebe NULL (sem recibo ainda) ou uma cópia do objeto. */
int besu_obter_recibo(BesuCliente *cliente, const char *hash_tx, cJSON **resultado,
                      char *erro, size_t tamanho_erro);

#endif
