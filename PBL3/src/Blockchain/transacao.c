#include "transacao.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/crypto.h>

int gravar_u32_be(unsigned char *destino, size_t capacidade, uint32_t valor) {
    if (!destino || capacidade < sizeof(uint32_t)) return -1;
    destino[0] = (unsigned char)((valor >> 24) & 0xffU);
    destino[1] = (unsigned char)((valor >> 16) & 0xffU);
    destino[2] = (unsigned char)((valor >> 8) & 0xffU);
    destino[3] = (unsigned char)(valor & 0xffU);
    return 0;
}

int gravar_u64_be(unsigned char *destino, size_t capacidade, uint64_t valor) {
    if (!destino || capacidade < sizeof(uint64_t)) return -1;
    for (size_t i = 0; i < sizeof(uint64_t); ++i) {
        destino[sizeof(uint64_t) - 1 - i] = (unsigned char)(valor & 0xffU);
        valor >>= 8;
    }
    return 0;
}

static int endereco_igual(const char *a, const char *b) {
    if (!a || !b || !carteira_endereco_validar(a) || !carteira_endereco_validar(b)) return 0;
    unsigned char ab[20], bb[20];
    if (!carteira_endereco_para_bytes(a, ab) || !carteira_endereco_para_bytes(b, bb)) return 0;
    return CRYPTO_memcmp(ab, bb, sizeof(ab)) == 0;
}

int transacao_validar_campos(const Transacao *transacao) {
    if (!transacao || transacao->versao != TRANSACAO_VERSAO_ATUAL ||
        transacao->chain_id == 0 || transacao->tipo != TOKEN_TRANSFERENCIA ||
        transacao->valor == 0 || transacao->remetente[TAM_ENDERECO - 1] != '\0' ||
        transacao->destinatario[TAM_ENDERECO - 1] != '\0' ||
        !carteira_endereco_validar(transacao->remetente) ||
        !carteira_endereco_validar(transacao->destinatario)) return -1;

    char endereco_calculado[CARTEIRA_ENDERECO_TAMANHO];
    if (!carteira_endereco_da_chave_publica(transacao->chave_publica,
                                            endereco_calculado,
                                            sizeof(endereco_calculado))) return -1;
    if (!endereco_igual(endereco_calculado, transacao->remetente)) return -1;
    return 0;
}

int transacao_serializar_assinatura(const Transacao *transacao,
                                   unsigned char *destino, size_t capacidade,
                                   size_t *bytes_serializados) {
    if (bytes_serializados) *bytes_serializados = 0;
    if (!transacao || !destino || !bytes_serializados ||
        capacidade < TRANSACAO_SERIALIZADA_BYTES ||
        transacao_validar_campos(transacao) != 0) return -1;

    unsigned char remetente[20], destinatario[20];
    if (!carteira_endereco_para_bytes(transacao->remetente, remetente) ||
        !carteira_endereco_para_bytes(transacao->destinatario, destinatario)) return -1;

    size_t offset = 0;
    memcpy(destino + offset, TRANSACAO_DOMINIO, TRANSACAO_DOMINIO_TAMANHO);
    offset += TRANSACAO_DOMINIO_TAMANHO;

    if (gravar_u32_be(destino + offset, capacidade - offset, transacao->versao) != 0) return -1;
    offset += sizeof(uint32_t);
    if (gravar_u64_be(destino + offset, capacidade - offset, transacao->chain_id) != 0) return -1;
    offset += sizeof(uint64_t);
    if (gravar_u32_be(destino + offset, capacidade - offset, (uint32_t)transacao->tipo) != 0) return -1;
    offset += sizeof(uint32_t);

    memcpy(destino + offset, remetente, sizeof(remetente));
    offset += sizeof(remetente);
    memcpy(destino + offset, destinatario, sizeof(destinatario));
    offset += sizeof(destinatario);

    if (gravar_u64_be(destino + offset, capacidade - offset, transacao->valor) != 0) return -1;
    offset += sizeof(uint64_t);
    if (gravar_u64_be(destino + offset, capacidade - offset, transacao->nonce) != 0) return -1;
    offset += sizeof(uint64_t);

    memcpy(destino + offset, transacao->chave_publica, CARTEIRA_CHAVE_PUBLICA_BYTES);
    offset += CARTEIRA_CHAVE_PUBLICA_BYTES;

    if (offset != TRANSACAO_SERIALIZADA_BYTES) return -1;
    *bytes_serializados = offset;
    return 0;
}

static int bytes_para_hex_com_0x(const unsigned char *bytes, size_t tamanho,
                                 char *saida, size_t capacidade) {
    static const char hex[] = "0123456789abcdef";
    if (!bytes || !saida || capacidade < 2 + tamanho * 2 + 1) return 0;
    saida[0] = '0';
    saida[1] = 'x';
    for (size_t i = 0; i < tamanho; ++i) {
        saida[2 + i * 2] = hex[bytes[i] >> 4];
        saida[3 + i * 2] = hex[bytes[i] & 0x0fU];
    }
    saida[2 + tamanho * 2] = '\0';
    return 1;
}

int transacao_calcular_id(const Transacao *transacao,
                          char *id_saida, size_t capacidade) {
    if (!transacao || !id_saida || capacidade < TAM_HASH) return -1;

    unsigned char buffer[TRANSACAO_SERIALIZADA_COM_ASSINATURA_BYTES];
    unsigned char hash[32];
    size_t tamanho = 0;
    if (transacao_serializar_assinatura(transacao, buffer, sizeof(buffer), &tamanho) != 0) return -1;

    memcpy(buffer + tamanho, transacao->assinatura, CARTEIRA_ASSINATURA_BYTES);
    tamanho += CARTEIRA_ASSINATURA_BYTES;
    int ok = carteira_keccak256(buffer, tamanho, hash) &&
             bytes_para_hex_com_0x(hash, sizeof(hash), id_saida, capacidade);
    OPENSSL_cleanse(buffer, sizeof(buffer));
    OPENSSL_cleanse(hash, sizeof(hash));
    return ok ? 0 : -1;
}

int transacao_assinar(Transacao *transacao,
                      const unsigned char *chave_publica, size_t tamanho_chave_publica,
                      const unsigned char *chave_privada, size_t tamanho_chave_privada) {
    if (!transacao || !chave_publica || !chave_privada ||
        tamanho_chave_publica != CARTEIRA_CHAVE_PUBLICA_BYTES ||
        tamanho_chave_privada != CARTEIRA_CHAVE_PRIVADA_BYTES) return -1;

    memcpy(transacao->chave_publica, chave_publica, CARTEIRA_CHAVE_PUBLICA_BYTES);

    unsigned char buffer[TRANSACAO_SERIALIZADA_BYTES];
    unsigned char digest[32];
    size_t tamanho = 0;

    if (transacao_serializar_assinatura(transacao, buffer, sizeof(buffer), &tamanho) != 0 ||
        !carteira_keccak256(buffer, tamanho, digest) ||
        !carteira_assinar_digest(chave_privada, digest, transacao->assinatura) ||
        !carteira_verificar_digest(chave_publica, digest, transacao->assinatura)) {
        OPENSSL_cleanse(buffer, sizeof(buffer));
        OPENSSL_cleanse(digest, sizeof(digest));
        return -1;
    }

    OPENSSL_cleanse(buffer, sizeof(buffer));
    OPENSSL_cleanse(digest, sizeof(digest));
    return transacao_calcular_id(transacao, transacao->id, sizeof(transacao->id));
}

int transacao_verificar(const Transacao *transacao, uint64_t chain_id_esperado) {
    if (!transacao || chain_id_esperado == 0 || transacao->chain_id != chain_id_esperado ||
        transacao_validar_campos(transacao) != 0) return -1;

    unsigned char buffer[TRANSACAO_SERIALIZADA_BYTES];
    unsigned char digest[32];
    size_t tamanho = 0;
    char id_calculado[TAM_HASH];

    if (transacao_serializar_assinatura(transacao, buffer, sizeof(buffer), &tamanho) != 0 ||
        !carteira_keccak256(buffer, tamanho, digest) ||
        !carteira_verificar_digest(transacao->chave_publica, digest, transacao->assinatura) ||
        transacao_calcular_id(transacao, id_calculado, sizeof(id_calculado)) != 0) {
        OPENSSL_cleanse(buffer, sizeof(buffer));
        OPENSSL_cleanse(digest, sizeof(digest));
        return -1;
    }

    int id_ok = CRYPTO_memcmp(id_calculado, transacao->id, sizeof(id_calculado)) == 0;
    OPENSSL_cleanse(buffer, sizeof(buffer));
    OPENSSL_cleanse(digest, sizeof(digest));
    OPENSSL_cleanse(id_calculado, sizeof(id_calculado));
    return id_ok ? 0 : -1;
}

int transacao_valor_vjt_para_uint256(uint64_t valor_vjt, unsigned char saida[32]) {
    if (!saida || valor_vjt == 0) return 0;

    /* uint64 * 10^18 cabe em 128 bits; o ERC-20 armazena 18 casas decimais. */
    __uint128_t valor = (__uint128_t)valor_vjt * (__uint128_t)UINT64_C(1000000000000000000);
    memset(saida, 0, 32);
    for (size_t i = 0; i < 16; ++i) {
        saida[31 - i] = (unsigned char)(valor & 0xffU);
        valor >>= 8;
    }
    return valor == 0;
}

static void abi_word_u64(uint64_t valor, unsigned char palavra[32]) {
    memset(palavra, 0, 32);
    (void)gravar_u64_be(palavra + 24, 8, valor);
}

static int abi_word_address(const char *endereco, unsigned char palavra[32]) {
    unsigned char bytes[20];
    if (!carteira_endereco_para_bytes(endereco, bytes)) return 0;
    memset(palavra, 0, 32);
    memcpy(palavra + 12, bytes, 20);
    return 1;
}

int transacao_digest_aceite_motorista(
    uint64_t chain_id,
    const char *endereco_escrow,
    const unsigned char reservation_id[32],
    const char *endereco_passageiro,
    const char *endereco_motorista,
    const unsigned char amount_uint256_be[32],
    uint64_t departure_at,
    unsigned char digest_saida[32]) {
    if (chain_id == 0 || !reservation_id || !amount_uint256_be || !digest_saida ||
        !carteira_endereco_validar(endereco_escrow) ||
        !carteira_endereco_validar(endereco_passageiro) ||
        !carteira_endereco_validar(endereco_motorista) ||
        endereco_igual(endereco_passageiro, endereco_motorista)) return 0;

    unsigned char reservation_acc = 0;
    unsigned char amount_acc = 0;
    for (size_t i = 0; i < 32; ++i) {
        reservation_acc |= reservation_id[i];
        amount_acc |= amount_uint256_be[i];
    }
    if (reservation_acc == 0 || amount_acc == 0) return 0;

    static const char domain_type[] =
        "EIP712Domain(string name,string version,uint256 chainId,address verifyingContract)";
    static const char acceptance_type[] =
        "DriverAcceptance(bytes32 reservationId,address passenger,address driver,uint256 amount,uint64 departureAt)";
    static const char name[] = "VAIJUNTOEscrow";
    static const char version[] = "1";

    unsigned char domain_type_hash[32], name_hash[32], version_hash[32];
    unsigned char acceptance_type_hash[32], domain[160], struct_data[192];
    unsigned char domain_separator[32], struct_hash[32], final_data[66];

    if (!carteira_keccak256((const unsigned char *)domain_type, strlen(domain_type), domain_type_hash) ||
        !carteira_keccak256((const unsigned char *)name, strlen(name), name_hash) ||
        !carteira_keccak256((const unsigned char *)version, strlen(version), version_hash) ||
        !carteira_keccak256((const unsigned char *)acceptance_type, strlen(acceptance_type), acceptance_type_hash)) {
        return 0;
    }

    memcpy(domain, domain_type_hash, 32);
    memcpy(domain + 32, name_hash, 32);
    memcpy(domain + 64, version_hash, 32);
    abi_word_u64(chain_id, domain + 96);
    if (!abi_word_address(endereco_escrow, domain + 128)) return 0;

    memcpy(struct_data, acceptance_type_hash, 32);
    memcpy(struct_data + 32, reservation_id, 32);
    if (!abi_word_address(endereco_passageiro, struct_data + 64) ||
        !abi_word_address(endereco_motorista, struct_data + 96)) return 0;
    memcpy(struct_data + 128, amount_uint256_be, 32);
    abi_word_u64(departure_at, struct_data + 160);

    if (!carteira_keccak256(domain, sizeof(domain), domain_separator) ||
        !carteira_keccak256(struct_data, sizeof(struct_data), struct_hash)) return 0;

    final_data[0] = 0x19;
    final_data[1] = 0x01;
    memcpy(final_data + 2, domain_separator, 32);
    memcpy(final_data + 34, struct_hash, 32);
    int ok = carteira_keccak256(final_data, sizeof(final_data), digest_saida);

    OPENSSL_cleanse(domain_type_hash, sizeof(domain_type_hash));
    OPENSSL_cleanse(name_hash, sizeof(name_hash));
    OPENSSL_cleanse(version_hash, sizeof(version_hash));
    OPENSSL_cleanse(acceptance_type_hash, sizeof(acceptance_type_hash));
    OPENSSL_cleanse(domain, sizeof(domain));
    OPENSSL_cleanse(struct_data, sizeof(struct_data));
    OPENSSL_cleanse(domain_separator, sizeof(domain_separator));
    OPENSSL_cleanse(struct_hash, sizeof(struct_hash));
    OPENSSL_cleanse(final_data, sizeof(final_data));
    return ok;
}

int transacao_assinar_aceite_motorista(
    const unsigned char chave_privada_motorista[CARTEIRA_CHAVE_PRIVADA_BYTES],
    uint64_t chain_id,
    const char *endereco_escrow,
    const unsigned char reservation_id[32],
    const char *endereco_passageiro,
    const char *endereco_motorista,
    const unsigned char amount_uint256_be[32],
    uint64_t departure_at,
    unsigned char assinatura_saida[CARTEIRA_ASSINATURA_BYTES]) {
    unsigned char digest[32];
    if (!chave_privada_motorista || !assinatura_saida ||
        !transacao_digest_aceite_motorista(chain_id, endereco_escrow, reservation_id,
                                           endereco_passageiro, endereco_motorista,
                                           amount_uint256_be, departure_at, digest)) return 0;
    int ok = carteira_assinar_digest(chave_privada_motorista, digest, assinatura_saida);
    if (ok) {
        char endereco_recuperado[CARTEIRA_ENDERECO_TAMANHO];
        if (!carteira_recuperar_endereco(digest, assinatura_saida,
                                         endereco_recuperado, sizeof(endereco_recuperado)) ||
            !endereco_igual(endereco_recuperado, endereco_motorista)) {
            OPENSSL_cleanse(assinatura_saida, CARTEIRA_ASSINATURA_BYTES);
            ok = 0;
        }
        OPENSSL_cleanse(endereco_recuperado, sizeof(endereco_recuperado));
    }
    OPENSSL_cleanse(digest, sizeof(digest));
    return ok;
}

/* ------------------------------------------------------------------------- */
/* Codificação RLP e assinatura de transações Ethereum EIP-1559 (tipo 0x02).  */
/* ------------------------------------------------------------------------- */

typedef struct {
    unsigned char *dados;
    size_t tamanho;
    size_t capacidade;
} BufferRLP;

static void buffer_rlp_limpar(BufferRLP *buffer) {
    if (!buffer) return;
    if (buffer->dados) {
        OPENSSL_cleanse(buffer->dados, buffer->capacidade);
        free(buffer->dados);
    }
    memset(buffer, 0, sizeof(*buffer));
}

static int buffer_rlp_anexar(BufferRLP *buffer, const unsigned char *dados, size_t tamanho) {
    if (!buffer || (!dados && tamanho != 0) || tamanho > SIZE_MAX - buffer->tamanho) return 0;
    size_t necessario = buffer->tamanho + tamanho;
    if (necessario > buffer->capacidade) {
        size_t nova = buffer->capacidade ? buffer->capacidade : 128;
        while (nova < necessario) {
            if (nova > SIZE_MAX / 2) { nova = necessario; break; }
            nova *= 2;
        }
        unsigned char *tmp = realloc(buffer->dados, nova);
        if (!tmp) return 0;
        buffer->dados = tmp;
        buffer->capacidade = nova;
    }
    if (tamanho) memcpy(buffer->dados + buffer->tamanho, dados, tamanho);
    buffer->tamanho += tamanho;
    return 1;
}

static size_t tamanho_be_size_t(size_t valor) {
    size_t n = 0;
    while (valor) { ++n; valor >>= 8; }
    return n;
}

static void size_t_para_be(size_t valor, unsigned char *saida, size_t tamanho) {
    for (size_t i = 0; i < tamanho; ++i) {
        saida[tamanho - 1 - i] = (unsigned char)(valor & 0xffU);
        valor >>= 8;
    }
}

static int rlp_anexar_bytes(BufferRLP *saida, const unsigned char *bytes, size_t tamanho) {
    if (!saida || (!bytes && tamanho != 0)) return 0;
    if (tamanho == 1 && bytes[0] < 0x80) return buffer_rlp_anexar(saida, bytes, 1);

    unsigned char prefixo;
    if (tamanho <= 55) {
        prefixo = (unsigned char)(0x80U + tamanho);
        return buffer_rlp_anexar(saida, &prefixo, 1) &&
               buffer_rlp_anexar(saida, bytes, tamanho);
    }

    size_t n = tamanho_be_size_t(tamanho);
    unsigned char tamanho_bytes[sizeof(size_t)];
    size_t_para_be(tamanho, tamanho_bytes, n);
    prefixo = (unsigned char)(0xb7U + n);
    return buffer_rlp_anexar(saida, &prefixo, 1) &&
           buffer_rlp_anexar(saida, tamanho_bytes, n) &&
           buffer_rlp_anexar(saida, bytes, tamanho);
}

static int rlp_anexar_lista(BufferRLP *saida, const unsigned char *payload,
                            size_t tamanho_payload) {
    if (!saida || (!payload && tamanho_payload != 0)) return 0;
    unsigned char prefixo;
    if (tamanho_payload <= 55) {
        prefixo = (unsigned char)(0xc0U + tamanho_payload);
        return buffer_rlp_anexar(saida, &prefixo, 1) &&
               buffer_rlp_anexar(saida, payload, tamanho_payload);
    }

    size_t n = tamanho_be_size_t(tamanho_payload);
    unsigned char tamanho_bytes[sizeof(size_t)];
    size_t_para_be(tamanho_payload, tamanho_bytes, n);
    prefixo = (unsigned char)(0xf7U + n);
    return buffer_rlp_anexar(saida, &prefixo, 1) &&
           buffer_rlp_anexar(saida, tamanho_bytes, n) &&
           buffer_rlp_anexar(saida, payload, tamanho_payload);
}

static int rlp_anexar_u64(BufferRLP *saida, uint64_t valor) {
    unsigned char bytes[8];
    size_t n = 0;
    while (valor) {
        bytes[7 - n] = (unsigned char)(valor & 0xffU);
        valor >>= 8;
        ++n;
    }
    if (n == 0) return rlp_anexar_bytes(saida, NULL, 0);
    return rlp_anexar_bytes(saida, bytes + 8 - n, n);
}

static int rlp_montar_campos_eip1559(const TransacaoEIP1559 *tx,
                                    const unsigned char *assinatura,
                                    BufferRLP *lista_saida) {
    BufferRLP campos = {0};
    unsigned char destino[20];
    int ok = 0;

    if (!tx || !lista_saida || !carteira_endereco_para_bytes(tx->destinatario, destino)) goto fim;
    if (!rlp_anexar_u64(&campos, tx->chain_id) ||
        !rlp_anexar_u64(&campos, tx->nonce) ||
        !rlp_anexar_u64(&campos, tx->max_priority_fee_per_gas) ||
        !rlp_anexar_u64(&campos, tx->max_fee_per_gas) ||
        !rlp_anexar_u64(&campos, tx->gas_limit) ||
        !rlp_anexar_bytes(&campos, destino, sizeof(destino)) ||
        !rlp_anexar_u64(&campos, tx->valor_wei) ||
        !rlp_anexar_bytes(&campos, tx->dados, tx->tamanho_dados)) goto fim;

    /* accessList vazio = lista RLP vazia (0xc0). */
    {
        const unsigned char lista_vazia = 0xc0;
        if (!buffer_rlp_anexar(&campos, &lista_vazia, 1)) goto fim;
    }

    if (assinatura) {
        if (assinatura[64] != 27 && assinatura[64] != 28) goto fim;
        if (!rlp_anexar_u64(&campos, (uint64_t)(assinatura[64] - 27))) goto fim;

        size_t r_inicio = 0, s_inicio = 0;
        while (r_inicio < 32 && assinatura[r_inicio] == 0) ++r_inicio;
        while (s_inicio < 32 && assinatura[32 + s_inicio] == 0) ++s_inicio;
        if (r_inicio == 32 || s_inicio == 32 ||
            !rlp_anexar_bytes(&campos, assinatura + r_inicio, 32 - r_inicio) ||
            !rlp_anexar_bytes(&campos, assinatura + 32 + s_inicio, 32 - s_inicio)) goto fim;
    }

    if (!rlp_anexar_lista(lista_saida, campos.dados, campos.tamanho)) goto fim;
    ok = 1;

fim:
    OPENSSL_cleanse(destino, sizeof(destino));
    buffer_rlp_limpar(&campos);
    return ok;
}

static int validar_tx_eip1559(const TransacaoEIP1559 *tx) {
    if (!tx || tx->chain_id == 0 || tx->gas_limit == 0 ||
        /* max_fee_per_gas == 0 e permitido: a rede do consorcio (Besu, zeroBaseFee, min-gas-price=0) nao cobra gas. */
        tx->max_priority_fee_per_gas > tx->max_fee_per_gas ||
        tx->destinatario[TAM_ENDERECO - 1] != '\0' ||
        !carteira_endereco_validar(tx->destinatario) ||
        (!tx->dados && tx->tamanho_dados != 0) ||
        tx->tamanho_dados > (1024U * 1024U)) return 0;
    return 1;
}

int transacao_eip1559_calcular_digest(const TransacaoEIP1559 *tx,
                                     unsigned char digest_saida[32]) {
    if (!digest_saida || !validar_tx_eip1559(tx)) return 0;

    BufferRLP lista = {0};
    BufferRLP preimagem = {0};
    const unsigned char tipo = 0x02;
    int ok = 0;

    if (!rlp_montar_campos_eip1559(tx, NULL, &lista) ||
        !buffer_rlp_anexar(&preimagem, &tipo, 1) ||
        !buffer_rlp_anexar(&preimagem, lista.dados, lista.tamanho)) goto fim;

    ok = carteira_keccak256(preimagem.dados, preimagem.tamanho, digest_saida);

fim:
    buffer_rlp_limpar(&lista);
    buffer_rlp_limpar(&preimagem);
    return ok;
}

int transacao_eip1559_assinar_hex(
    const TransacaoEIP1559 *tx,
    const unsigned char chave_privada[CARTEIRA_CHAVE_PRIVADA_BYTES],
    char *raw_hex_saida, size_t capacidade_saida, size_t *tamanho_saida) {
    if (tamanho_saida) *tamanho_saida = 0;
    if (!chave_privada || !raw_hex_saida || !tamanho_saida || !validar_tx_eip1559(tx)) return -1;

    unsigned char digest[32] = {0};
    unsigned char assinatura[CARTEIRA_ASSINATURA_BYTES] = {0};
    BufferRLP lista_assinada = {0};
    BufferRLP raw = {0};
    const unsigned char tipo = 0x02;
    int ok = 0;

    if (!transacao_eip1559_calcular_digest(tx, digest) ||
        !carteira_assinar_digest(chave_privada, digest, assinatura) ||
        !rlp_montar_campos_eip1559(tx, assinatura, &lista_assinada) ||
        !buffer_rlp_anexar(&raw, &tipo, 1) ||
        !buffer_rlp_anexar(&raw, lista_assinada.dados, lista_assinada.tamanho)) goto fim;

    if (raw.tamanho > (SIZE_MAX - 3) / 2 || capacidade_saida < 2 + raw.tamanho * 2 + 1) goto fim;
    if (!bytes_para_hex_com_0x(raw.dados, raw.tamanho, raw_hex_saida, capacidade_saida)) goto fim;
    *tamanho_saida = 2 + raw.tamanho * 2;
    ok = 1;

fim:
    if (!ok && capacidade_saida > 0) raw_hex_saida[0] = '\0';
    OPENSSL_cleanse(digest, sizeof(digest));
    OPENSSL_cleanse(assinatura, sizeof(assinatura));
    buffer_rlp_limpar(&lista_assinada);
    buffer_rlp_limpar(&raw);
    return ok ? 0 : -1;
}
