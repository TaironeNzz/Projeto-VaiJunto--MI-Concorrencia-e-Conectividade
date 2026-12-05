#ifndef VAIJUNTO_VJCLIENTE_H
#define VAIJUNTO_VJCLIENTE_H
/*
 * vjcliente - lado do USUÁRIO (cliente.c / motorista.c) para falar com o ledger.
 * A chave privada nunca sai do processo: o usuário assina localmente e o servidor da empresa apenas repassa.
 */
#include "cJSON.h"
#include "carteira.h"

typedef struct {
    int ativo;
    unsigned long long chain_id, nonce, max_fee, prio_fee, gas;
    char token[43], escrow[43], registro[43], reputacao[43];
} VjParams;

/* envia 'pedido' (consumido) e lê a resposta: *json (se JSON) e/ou *texto (sempre, malloc). 1 = JSON, 0 = texto, -1 = offline */
int vjc_pedir(int sock, cJSON *pedido, cJSON **json, char **texto);

/* obtém parâmetros de assinatura para a carteira; 1 = ok (ativo=0 se a blockchain está desabilitada no servidor) */
int vjc_parametros(int sock, const char *classe, const carteira *w, VjParams *p);

/* monta, assina e devolve o raw hex (malloc) de uma chamada de contrato. contrato = endereço de destino. */
char *vjc_assinar_chamada(const carteira *w, const VjParams *p, const char *contrato, const char *calldata);

/* assina e envia por bc_enviar; resp = resposta do servidor (cJSON). Retorna 1 se CONFIRMADA. */
int vjc_enviar(int sock, const char *classe, const carteira *w, const char *contrato_sel, const char *calldata,
               const char *reservation_id, const char *pos, cJSON **resp);

cJSON *vjc_consultar(int sock, const char *classe, const char *consulta, const char *endereco, const char *id);

/* calldatas (malloc) */
char *vjc_cd_id(const char *assinatura, const char *id_hex);

/* interface de terminal */
void vjc_mostrar_reputacao(const cJSON *rep);
void vjc_mostrar_itinerario(const cJSON *it);
void vjc_mostrar_trecho(const cJSON *t);
/* Menu de ledger comum: saldo, reputação de qualquer usuário, auditoria de itinerário/trecho/usuário e
 * registro de avaliação/denúncia/ausência. */
void vjc_menu_ledger(int sock, const char *classe, const carteira *w);
void vjc_ler_linha(const char *prompt, char *saida, size_t cap);

#endif
