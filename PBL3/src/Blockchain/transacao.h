#ifndef VAIJUNTO_TRANSACAO_H
#define VAIJUNTO_TRANSACAO_H

#include <stddef.h>
#include <stdint.h>

#include "carteira.h"

/* Endereço Ethereum: 20 bytes representados por 0x + 40 caracteres hex. */
#define TAM_ENDERECO_BYTES CARTEIRA_ENDERECO_BYTES
#define TAM_ENDERECO_HEX CARTEIRA_ENDERECO_HEX
#define TAM_ENDERECO CARTEIRA_ENDERECO_TAMANHO

/* Identificador/hash: 32 bytes representados por 0x + 64 caracteres hex. */
#define TAM_HASH_BYTES 32
#define TAM_HASH_HEX 64
#define TAM_HASH (TAM_HASH_HEX + 3)

#define TRANSACAO_DOMINIO "VAIJUNTO:TX:"
#define TRANSACAO_DOMINIO_TAMANHO (sizeof(TRANSACAO_DOMINIO) - 1)
#define TRANSACAO_VERSAO_ATUAL UINT32_C(1)

/*
 * Formato da mensagem VAIJUNTO assinada fora da EVM.
 * Não é uma transação Ethereum RLP. Para publicar uma chamada de contrato,
 * a aplicação ainda envia uma transação EIP-1559 assinada ao JSON-RPC Besu.
 */
#define TRANSACAO_SERIALIZADA_BYTES ( \
    TRANSACAO_DOMINIO_TAMANHO + sizeof(uint32_t) + sizeof(uint64_t) + \
    sizeof(uint32_t) + TAM_ENDERECO_BYTES + TAM_ENDERECO_BYTES + \
    sizeof(uint64_t) + sizeof(uint64_t) + CARTEIRA_CHAVE_PUBLICA_BYTES \
)
#define TRANSACAO_SERIALIZADA_COM_ASSINATURA_BYTES ( \
    TRANSACAO_SERIALIZADA_BYTES + CARTEIRA_ASSINATURA_BYTES \
)

typedef enum {
    TOKEN_TRANSFERENCIA = 1,
    TOKEN_BLOQUEIO = 2,
    TOKEN_LIBERACAO = 3,
    TOKEN_ESTORNO = 4,
    AVALIACAO = 5,
    DENUNCIA = 6,
    AUSENCIA = 7,
    CANCELAMENTO = 8
} TipoTransacao;

typedef struct {
    char id[TAM_HASH];
    char remetente[TAM_ENDERECO];
    char destinatario[TAM_ENDERECO];
    uint32_t versao;
    uint64_t chain_id;
    uint64_t valor; /* quantidade inteira de VJT; o ERC-20 usa 18 casas decimais */
    uint64_t nonce;
    TipoTransacao tipo;
    unsigned char assinatura[CARTEIRA_ASSINATURA_BYTES]; /* r || s || v */
    unsigned char chave_publica[CARTEIRA_CHAVE_PUBLICA_BYTES];
} Transacao;

int gravar_u32_be(unsigned char *destino, size_t capacidade, uint32_t valor);
int gravar_u64_be(unsigned char *destino, size_t capacidade, uint64_t valor);
int transacao_validar_campos(const Transacao *transacao);
int transacao_serializar_assinatura(const Transacao *transacao,
                                   unsigned char *destino, size_t capacidade,
                                   size_t *bytes_serializados);
int transacao_assinar(Transacao *transacao,
                      const unsigned char *chave_publica, size_t tamanho_chave_publica,
                      const unsigned char *chave_privada, size_t tamanho_chave_privada);
int transacao_calcular_id(const Transacao *transacao,
                          char *id_saida, size_t capacidade);
int transacao_verificar(const Transacao *transacao, uint64_t chain_id_esperado);

/* Converte uma quantidade inteira de VJT para uint256 em big-endian (18 decimais). */
int transacao_valor_vjt_para_uint256(uint64_t valor_vjt, unsigned char saida[32]);

/*
 * Calcula exatamente o digest EIP-712 esperado por VaiJuntoEscrow.sol:
 * DriverAcceptance(bytes32 reservationId,address passenger,address driver,
 *                  uint256 amount,uint64 departureAt).
 * amount_uint256_be deve conter os 32 bytes do valor em menor unidade do VJT.
 */
int transacao_digest_aceite_motorista(
    uint64_t chain_id,
    const char *endereco_escrow,
    const unsigned char reservation_id[32],
    const char *endereco_passageiro,
    const char *endereco_motorista,
    const unsigned char amount_uint256_be[32],
    uint64_t departure_at,
    unsigned char digest_saida[32]);

/* Calcula e assina o aceite EIP-712 do motorista em uma única chamada. */
int transacao_assinar_aceite_motorista(
    const unsigned char chave_privada_motorista[CARTEIRA_CHAVE_PRIVADA_BYTES],
    uint64_t chain_id,
    const char *endereco_escrow,
    const unsigned char reservation_id[32],
    const char *endereco_passageiro,
    const char *endereco_motorista,
    const unsigned char amount_uint256_be[32],
    uint64_t departure_at,
    unsigned char assinatura_saida[CARTEIRA_ASSINATURA_BYTES]);

/*
 * Transação Ethereum tipo 2 (EIP-1559), enviada ao Besu como raw transaction.
 * Os campos de gás/nonce devem ser obtidos pelo chamador (JSON-RPC).
 * `dados` normalmente contém o calldata ABI de uma função Solidity.
 */
typedef struct {
    uint64_t chain_id;
    uint64_t nonce;
    uint64_t max_priority_fee_per_gas;
    uint64_t max_fee_per_gas;
    uint64_t gas_limit;
    char destinatario[TAM_ENDERECO];
    uint64_t valor_wei;
    const unsigned char *dados;
    size_t tamanho_dados;
} TransacaoEIP1559;

/* Calcula o digest de assinatura EIP-1559 (tipo 0x02) para conferência. */
int transacao_eip1559_calcular_digest(const TransacaoEIP1559 *tx,
                                     unsigned char digest_saida[32]);

/*
 * Assina a transação EIP-1559 e devolve o raw transaction hexadecimal com 0x.
 * Retorna 0 em sucesso e -1 em erro; tamanho_saida não inclui o NUL final.
 */
int transacao_eip1559_assinar_hex(
    const TransacaoEIP1559 *tx,
    const unsigned char chave_privada[CARTEIRA_CHAVE_PRIVADA_BYTES],
    char *raw_hex_saida, size_t capacidade_saida, size_t *tamanho_saida);

#endif /* VAIJUNTO_TRANSACAO_H */
