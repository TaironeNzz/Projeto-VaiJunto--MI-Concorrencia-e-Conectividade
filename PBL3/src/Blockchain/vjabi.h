#ifndef VAIJUNTO_VJABI_H
#define VAIJUNTO_VJABI_H
/*
 * vjabi - codificação ABI (Solidity) mínima para chamar os contratos do VAIJUNTO a partir de C.
 * Compartilhado por servidor, cliente e motorista. Só depende de carteira.h (Keccak-256).
 *
 * Uso:   VjArg a[] = { vjarg_b32(id), vjarg_u64(2) };
 *        char *calldata = vjabi_codificar("markSegmentCompleted(bytes32,uint256)", a, 2);
 *        ... free(calldata);
 */
#include <stddef.h>
#include <stdint.h>

typedef enum { VJ_ARG_PALAVRA, VJ_ARG_STRING, VJ_ARG_B32_ARRAY } VjArgTipo;

typedef struct {
    VjArgTipo tipo;
    unsigned char palavra[32];       /* VJ_ARG_PALAVRA: valor já alinhado em 32 bytes */
    const char *texto;               /* VJ_ARG_STRING */
    const unsigned char (*itens)[32];/* VJ_ARG_B32_ARRAY */
    size_t n;
} VjArg;

VjArg vjarg_u64(uint64_t v);
VjArg vjarg_u256(const unsigned char be32[32]);
VjArg vjarg_addr(const char *endereco_0x);              /* endereço inválido -> palavra zerada + tipo inválido */
VjArg vjarg_b32(const unsigned char b32[32]);
VjArg vjarg_string(const char *s);
VjArg vjarg_b32_array(const unsigned char (*itens)[32], size_t n);

/* Retorna "0x" + selector + argumentos, alocado com malloc (free pelo chamador); NULL em erro. */
char *vjabi_codificar(const char *assinatura, const VjArg *args, size_t n);

/* hex <-> bytes ("0x" opcional na entrada). hex_para_bytes devolve o tamanho ou -1. */
long vjabi_hex_para_bytes(const char *hex, unsigned char *saida, size_t capacidade);
void vjabi_bytes_para_hex(const unsigned char *b, size_t n, char *saida, size_t capacidade); /* inclui 0x */

/* Conversões de valor. wei18 = 10^18 unidades por VJT. */
int vjabi_decimal_para_wei(const char *decimal, unsigned char saida[32]); /* "12.34" -> uint256 BE; 1 ok */
void vjabi_wei_para_decimal(const unsigned char be32[32], char *saida, size_t cap); /* 4 casas */
void vjabi_wei_para_inteiro_str(const unsigned char be32[32], char *saida, size_t cap); /* decimal inteiro exato */

/* Leitura de retornos ABI: i-ésima palavra de 32 bytes (cabeça). */
uint64_t vjabi_palavra_u64(const unsigned char *dados, size_t n, size_t i);
void vjabi_palavra_endereco(const unsigned char *dados, size_t n, size_t i, char saida[43]);

/* Calcula trechoId = keccak256(abi.encode(uint32 empresaId, uint32 idLocal, address motorista)). */
int vjabi_trecho_id(uint32_t empresa, uint32_t id_local, const char *carteira_motorista, unsigned char saida[32]);

#endif
