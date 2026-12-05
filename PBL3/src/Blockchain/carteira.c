#define _POSIX_C_SOURCE 200809L
#define OPENSSL_SUPPRESS_DEPRECATED
#include "carteira.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <openssl/bn.h>
#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#include <openssl/rand.h>

/* ------------------------------------------------------------------------- */
/* Keccak-256 (padding legado Ethereum: 0x01 ... 0x80; SHA3-256 usa 0x06).   */
/* Implementação local para não confundir Keccak-256 com SHA3-256.           */
/* ------------------------------------------------------------------------- */

static uint64_t rotl64(uint64_t x, unsigned int n) {
    return n ? ((x << n) | (x >> (64U - n))) : x;
}

static void keccak_f1600(uint64_t estado[25]) {
    static const uint64_t rc[24] = {
        UINT64_C(0x0000000000000001), UINT64_C(0x0000000000008082),
        UINT64_C(0x800000000000808a), UINT64_C(0x8000000080008000),
        UINT64_C(0x000000000000808b), UINT64_C(0x0000000080000001),
        UINT64_C(0x8000000080008081), UINT64_C(0x8000000000008009),
        UINT64_C(0x000000000000008a), UINT64_C(0x0000000000000088),
        UINT64_C(0x0000000080008009), UINT64_C(0x000000008000000a),
        UINT64_C(0x000000008000808b), UINT64_C(0x800000000000008b),
        UINT64_C(0x8000000000008089), UINT64_C(0x8000000000008003),
        UINT64_C(0x8000000000008002), UINT64_C(0x8000000000000080),
        UINT64_C(0x000000000000800a), UINT64_C(0x800000008000000a),
        UINT64_C(0x8000000080008081), UINT64_C(0x8000000000008080),
        UINT64_C(0x0000000080000001), UINT64_C(0x8000000080008008)
    };
    static const unsigned int rotc[24] = {
        1, 3, 6, 10, 15, 21, 28, 36, 45, 55, 2, 14,
        27, 41, 56, 8, 25, 43, 62, 18, 39, 61, 20, 44
    };
    static const unsigned int piln[24] = {
        10, 7, 11, 17, 18, 3, 5, 16, 8, 21, 24, 4,
        15, 23, 19, 13, 12, 2, 20, 14, 22, 9, 6, 1
    };

    uint64_t coluna[5];
    uint64_t t;

    for (size_t rodada = 0; rodada < 24; ++rodada) {
        /* Theta */
        for (size_t x = 0; x < 5; ++x) {
            coluna[x] = estado[x] ^ estado[x + 5] ^ estado[x + 10] ^
                        estado[x + 15] ^ estado[x + 20];
        }
        for (size_t x = 0; x < 5; ++x) {
            uint64_t d = coluna[(x + 4) % 5] ^ rotl64(coluna[(x + 1) % 5], 1);
            for (size_t y = 0; y < 25; y += 5) estado[y + x] ^= d;
        }

        /* Rho e Pi */
        t = estado[1];
        for (size_t i = 0; i < 24; ++i) {
            size_t j = piln[i];
            uint64_t tmp = estado[j];
            estado[j] = rotl64(t, rotc[i]);
            t = tmp;
        }

        /* Chi */
        for (size_t y = 0; y < 25; y += 5) {
            for (size_t x = 0; x < 5; ++x) coluna[x] = estado[y + x];
            for (size_t x = 0; x < 5; ++x) {
                estado[y + x] = coluna[x] ^ ((~coluna[(x + 1) % 5]) & coluna[(x + 2) % 5]);
            }
        }

        /* Iota */
        estado[0] ^= rc[rodada];
    }
}

int carteira_keccak256(const unsigned char *mensagem, size_t tamanho_mensagem,
                       unsigned char saida[CARTEIRA_HASH_BYTES]) {
    const size_t taxa = 136; /* 1088 bits para Keccak-256 */
    uint64_t estado[25] = {0};
    size_t offset = 0;
    unsigned char bloco[136];

    if ((!mensagem && tamanho_mensagem != 0) || !saida) return 0;

    while (tamanho_mensagem - offset >= taxa) {
        for (size_t i = 0; i < taxa; ++i) {
            estado[i / 8] ^= (uint64_t)mensagem[offset + i] << ((i % 8) * 8);
        }
        keccak_f1600(estado);
        offset += taxa;
    }

    memset(bloco, 0, sizeof(bloco));
    if (tamanho_mensagem > offset) {
        memcpy(bloco, mensagem + offset, tamanho_mensagem - offset);
    }
    bloco[tamanho_mensagem - offset] = 0x01; /* domínio Keccak, não SHA3 */
    bloco[taxa - 1] |= 0x80;

    for (size_t i = 0; i < taxa; ++i) {
        estado[i / 8] ^= (uint64_t)bloco[i] << ((i % 8) * 8);
    }
    keccak_f1600(estado);

    for (size_t i = 0; i < CARTEIRA_HASH_BYTES; ++i) {
        saida[i] = (unsigned char)((estado[i / 8] >> ((i % 8) * 8)) & 0xffU);
    }

    OPENSSL_cleanse(estado, sizeof(estado));
    OPENSSL_cleanse(bloco, sizeof(bloco));
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Utilitários secp256k1, endereços e chaves.                                 */
/* ------------------------------------------------------------------------- */

static EC_KEY *criar_chave_de_privada(const unsigned char privada[32]) {
    if (!privada) return NULL;

    EC_KEY *chave = EC_KEY_new_by_curve_name(NID_secp256k1);
    BN_CTX *ctx = BN_CTX_new();
    BIGNUM *d = BN_bin2bn(privada, 32, NULL);
    EC_POINT *ponto = NULL;

    if (!chave || !ctx || !d) goto falha;

    const EC_GROUP *grupo = EC_KEY_get0_group(chave);
    ponto = EC_POINT_new(grupo);
    if (!ponto || EC_POINT_mul(grupo, ponto, d, NULL, NULL, ctx) != 1 ||
        EC_KEY_set_private_key(chave, d) != 1 ||
        EC_KEY_set_public_key(chave, ponto) != 1 || EC_KEY_check_key(chave) != 1) {
        goto falha;
    }

    EC_POINT_free(ponto);
    BN_clear_free(d);
    BN_CTX_free(ctx);
    return chave;

falha:
    EC_POINT_free(ponto);
    BN_clear_free(d);
    BN_CTX_free(ctx);
    EC_KEY_free(chave);
    return NULL;
}

static int serializar_chave_publica(const EC_KEY *chave,
                                    unsigned char saida[CARTEIRA_CHAVE_PUBLICA_BYTES]) {
    if (!chave || !saida) return 0;
    const EC_GROUP *grupo = EC_KEY_get0_group(chave);
    const EC_POINT *ponto = EC_KEY_get0_public_key(chave);
    if (!grupo || !ponto) return 0;
    size_t tamanho = EC_POINT_point2oct(grupo, ponto, POINT_CONVERSION_UNCOMPRESSED,
                                        saida, CARTEIRA_CHAVE_PUBLICA_BYTES, NULL);
    return tamanho == CARTEIRA_CHAVE_PUBLICA_BYTES && saida[0] == 0x04;
}

static int chave_publica_para_ec_key(
    const unsigned char chave_publica[CARTEIRA_CHAVE_PUBLICA_BYTES], EC_KEY **saida);

int carteira_endereco_da_chave_publica(
    const unsigned char chave_publica[CARTEIRA_CHAVE_PUBLICA_BYTES],
    char *endereco_saida, size_t capacidade_saida) {
    if (!chave_publica || !endereco_saida || capacidade_saida < CARTEIRA_ENDERECO_TAMANHO ||
        chave_publica[0] != 0x04) return 0;

    /* Não deriva endereço de um ponto SEC1 malformado ou fora da curva. */
    EC_KEY *chave_validada = NULL;
    if (!chave_publica_para_ec_key(chave_publica, &chave_validada)) return 0;
    EC_KEY_free(chave_validada);

    unsigned char hash[CARTEIRA_HASH_BYTES];
    if (!carteira_keccak256(chave_publica + 1, 64, hash)) return 0;

    int escritos = snprintf(endereco_saida, capacidade_saida, "0x");
    if (escritos != 2) {
        OPENSSL_cleanse(hash, sizeof(hash));
        return 0;
    }
    for (size_t i = 0; i < CARTEIRA_ENDERECO_BYTES; ++i) {
        snprintf(endereco_saida + 2 + (i * 2), capacidade_saida - 2 - (i * 2),
                 "%02x", hash[12 + i]);
    }
    endereco_saida[CARTEIRA_ENDERECO_TAMANHO - 1] = '\0';
    OPENSSL_cleanse(hash, sizeof(hash));
    return 1;
}

int carteira_endereco_validar(const char *endereco) {
    if (!endereco || strlen(endereco) != CARTEIRA_ENDERECO_TAMANHO - 1 ||
        endereco[0] != '0' || (endereco[1] != 'x' && endereco[1] != 'X')) return 0;
    for (size_t i = 2; i < CARTEIRA_ENDERECO_TAMANHO - 1; ++i) {
        if (!isxdigit((unsigned char)endereco[i])) return 0;
    }
    return 1;
}

int carteira_endereco_para_bytes(const char *endereco,
                                 unsigned char saida[CARTEIRA_ENDERECO_BYTES]) {
    if (!saida || !carteira_endereco_validar(endereco)) return 0;
    for (size_t i = 0; i < CARTEIRA_ENDERECO_BYTES; ++i) {
        unsigned int byte = 0;
        char par[3] = {endereco[2 + (i * 2)], endereco[3 + (i * 2)], '\0'};
        if (sscanf(par, "%2x", &byte) != 1) return 0;
        saida[i] = (unsigned char)byte;
    }
    return 1;
}

static int chave_publica_para_ec_key(
    const unsigned char chave_publica[CARTEIRA_CHAVE_PUBLICA_BYTES], EC_KEY **saida) {
    if (!chave_publica || !saida || chave_publica[0] != 0x04) return 0;

    EC_KEY *chave = EC_KEY_new_by_curve_name(NID_secp256k1);
    BN_CTX *ctx = BN_CTX_new();
    EC_POINT *ponto = NULL;
    if (!chave || !ctx) goto falha;

    const EC_GROUP *grupo = EC_KEY_get0_group(chave);
    ponto = EC_POINT_new(grupo);
    if (!ponto || EC_POINT_oct2point(grupo, ponto, chave_publica,
                                     CARTEIRA_CHAVE_PUBLICA_BYTES, ctx) != 1 ||
        EC_KEY_set_public_key(chave, ponto) != 1 || EC_KEY_check_key(chave) != 1) {
        goto falha;
    }

    EC_POINT_free(ponto);
    BN_CTX_free(ctx);
    *saida = chave;
    return 1;

falha:
    EC_POINT_free(ponto);
    BN_CTX_free(ctx);
    EC_KEY_free(chave);
    return 0;
}

carteira *criar_carteira(void) {
    carteira *nova = calloc(1, sizeof(*nova));
    if (!nova) return NULL;
    if (inicializar_carteira(nova) != 0) {
        limpar_carteira(nova);
        free(nova);
        return NULL;
    }
    return nova;
}

int inicializar_carteira(carteira *c) {
    if (!c) return -1;
    limpar_carteira(c);

    EC_KEY *chave = EC_KEY_new_by_curve_name(NID_secp256k1);
    if (!chave || EC_KEY_generate_key(chave) != 1) {
        EC_KEY_free(chave);
        limpar_carteira(c);
        return -1;
    }

    const BIGNUM *privada = EC_KEY_get0_private_key(chave);
    if (!privada || BN_bn2binpad(privada, c->chave_privada,
                                 CARTEIRA_CHAVE_PRIVADA_BYTES) != CARTEIRA_CHAVE_PRIVADA_BYTES ||
        !serializar_chave_publica(chave, c->chave_publica) ||
        !carteira_endereco_da_chave_publica(c->chave_publica, c->endereco,
                                            sizeof(c->endereco))) {
        EC_KEY_free(chave);
        limpar_carteira(c);
        return -1;
    }

    EC_KEY_free(chave);
    return 0;
}

int carteira_importar_chave_privada(carteira *c,
                                    const unsigned char chave_privada[CARTEIRA_CHAVE_PRIVADA_BYTES]) {
    if (!c || !chave_privada) return 0;
    limpar_carteira(c);

    EC_KEY *chave = criar_chave_de_privada(chave_privada);
    if (!chave) return 0;

    memcpy(c->chave_privada, chave_privada, CARTEIRA_CHAVE_PRIVADA_BYTES);
    if (!serializar_chave_publica(chave, c->chave_publica) ||
        !carteira_endereco_da_chave_publica(c->chave_publica, c->endereco,
                                            sizeof(c->endereco))) {
        EC_KEY_free(chave);
        limpar_carteira(c);
        return 0;
    }

    EC_KEY_free(chave);
    return 1;
}

void limpar_carteira(carteira *c) {
    if (c) OPENSSL_cleanse(c, sizeof(*c));
}

void destruir_carteira(carteira *c) {
    if (!c) return;
    limpar_carteira(c);
    free(c);
}

/* ------------------------------------------------------------------------- */
/* Recuperação ECDSA: necessária para obter o v 27/28 que o ecrecover usa.     */
/* ------------------------------------------------------------------------- */

static int recuperar_ponto_publico(const unsigned char digest[32],
                                   const BIGNUM *r, const BIGNUM *s,
                                   int recovery_id,
                                   unsigned char saida[65]) {
    int ok = 0;
    EC_GROUP *grupo = EC_GROUP_new_by_curve_name(NID_secp256k1);
    BN_CTX *ctx = BN_CTX_new();
    BIGNUM *ordem = BN_new();
    BIGNUM *campo = BN_new();
    BIGNUM *x = BN_new();
    BIGNUM *e = BN_bin2bn(digest, 32, NULL);
    BIGNUM *rinv = NULL;
    EC_POINT *R = NULL;
    EC_POINT *sR = NULL;
    EC_POINT *eG = NULL;
    EC_POINT *Q = NULL;

    if (!grupo || !ctx || !ordem || !campo || !x || !e) goto fim;
    if (EC_GROUP_get_order(grupo, ordem, ctx) != 1 ||
        EC_GROUP_get_curve(grupo, campo, NULL, NULL, ctx) != 1) goto fim;

    if (BN_copy(x, r) == NULL) goto fim;
    if (recovery_id >= 2 && BN_add(x, x, ordem) != 1) goto fim;
    if (BN_cmp(x, campo) >= 0) goto fim;

    R = EC_POINT_new(grupo);
    sR = EC_POINT_new(grupo);
    eG = EC_POINT_new(grupo);
    Q = EC_POINT_new(grupo);
    if (!R || !sR || !eG || !Q) goto fim;

    if (EC_POINT_set_compressed_coordinates(grupo, R, x, recovery_id & 1, ctx) != 1) goto fim;
    if (EC_POINT_is_on_curve(grupo, R, ctx) != 1) goto fim;

    /* Verifica que R pertence ao subgrupo de ordem n. */
    if (EC_POINT_mul(grupo, Q, NULL, R, ordem, ctx) != 1 ||
        EC_POINT_is_at_infinity(grupo, Q) != 1) goto fim;

    if (BN_mod(e, e, ordem, ctx) != 1) goto fim;
    rinv = BN_mod_inverse(NULL, r, ordem, ctx);
    if (!rinv) goto fim;

    if (EC_POINT_mul(grupo, sR, NULL, R, s, ctx) != 1 ||
        EC_POINT_mul(grupo, eG, e, NULL, NULL, ctx) != 1 ||
        EC_POINT_invert(grupo, eG, ctx) != 1 ||
        EC_POINT_add(grupo, Q, sR, eG, ctx) != 1 ||
        EC_POINT_mul(grupo, Q, NULL, Q, rinv, ctx) != 1) goto fim;

    if (EC_POINT_is_at_infinity(grupo, Q) == 1) goto fim;
    if (EC_POINT_point2oct(grupo, Q, POINT_CONVERSION_UNCOMPRESSED, saida, 65, ctx) != 65) goto fim;
    ok = 1;

fim:
    BN_clear_free(rinv);
    BN_clear_free(ordem);
    BN_clear_free(campo);
    BN_clear_free(x);
    BN_clear_free(e);
    EC_POINT_free(R);
    EC_POINT_free(sR);
    EC_POINT_free(eG);
    EC_POINT_free(Q);
    BN_CTX_free(ctx);
    EC_GROUP_free(grupo);
    return ok;
}

int carteira_assinar_digest(
    const unsigned char chave_privada[CARTEIRA_CHAVE_PRIVADA_BYTES],
    const unsigned char digest[CARTEIRA_DIGEST_BYTES],
    unsigned char assinatura[CARTEIRA_ASSINATURA_BYTES]) {
    if (!chave_privada || !digest || !assinatura) return 0;

    int ok = 0;
    EC_KEY *chave = criar_chave_de_privada(chave_privada);
    ECDSA_SIG *sig = NULL;
    BIGNUM *r = NULL;
    BIGNUM *s = NULL;
    BIGNUM *ordem = NULL;
    BIGNUM *metade = NULL;
    BN_CTX *ctx = NULL;
    unsigned char pub_esperada[65] = {0};
    unsigned char pub_recuperada[65] = {0};

    if (!chave || !serializar_chave_publica(chave, pub_esperada)) goto fim;
    sig = ECDSA_do_sign(digest, 32, chave);
    if (!sig) goto fim;

    const BIGNUM *r_original = NULL;
    const BIGNUM *s_original = NULL;
    ECDSA_SIG_get0(sig, &r_original, &s_original);
    r = BN_dup(r_original);
    s = BN_dup(s_original);
    ordem = BN_new();
    metade = BN_new();
    ctx = BN_CTX_new();
    if (!r || !s || !ordem || !metade || !ctx) goto fim;

    if (EC_GROUP_get_order(EC_KEY_get0_group(chave), ordem, ctx) != 1 ||
        BN_rshift1(metade, ordem) != 1) goto fim;

    /* Ethereum exige assinatura low-s (EIP-2). */
    if (BN_cmp(s, metade) > 0 && BN_sub(s, ordem, s) != 1) goto fim;
    if (ECDSA_SIG_set0(sig, r, s) != 1) goto fim;
    r = NULL;
    s = NULL;

    const BIGNUM *r_final = NULL;
    const BIGNUM *s_final = NULL;
    ECDSA_SIG_get0(sig, &r_final, &s_final);

    /* Descobre o recovery id comparando a chave recuperada com a pública. */
    int recovery_id = -1;
    for (int candidato = 0; candidato < 4; ++candidato) {
        if (recuperar_ponto_publico(digest, r_final, s_final, candidato,
                                    pub_recuperada) &&
            CRYPTO_memcmp(pub_recuperada, pub_esperada, sizeof(pub_esperada)) == 0) {
            recovery_id = candidato;
            break;
        }
    }

    /* ecrecover aceita v=27/28. IDs 2/3 são extremamente raros e não cabem no padrão EVM. */
    if (recovery_id < 0 || recovery_id > 1) goto fim;

    if (BN_bn2binpad(r_final, assinatura, 32) != 32 ||
        BN_bn2binpad(s_final, assinatura + 32, 32) != 32) goto fim;
    assinatura[64] = (unsigned char)(27 + recovery_id);
    ok = 1;

fim:
    if (!ok) OPENSSL_cleanse(assinatura, CARTEIRA_ASSINATURA_BYTES);
    OPENSSL_cleanse(pub_esperada, sizeof(pub_esperada));
    OPENSSL_cleanse(pub_recuperada, sizeof(pub_recuperada));
    BN_clear_free(r);
    BN_clear_free(s);
    BN_clear_free(ordem);
    BN_clear_free(metade);
    BN_CTX_free(ctx);
    ECDSA_SIG_free(sig);
    EC_KEY_free(chave);
    return ok;
}

int carteira_verificar_digest(
    const unsigned char chave_publica[CARTEIRA_CHAVE_PUBLICA_BYTES],
    const unsigned char digest[CARTEIRA_DIGEST_BYTES],
    const unsigned char assinatura[CARTEIRA_ASSINATURA_BYTES]) {
    if (!chave_publica || !digest || !assinatura ||
        (assinatura[64] != 27 && assinatura[64] != 28)) return 0;

    EC_KEY *chave = NULL;
    ECDSA_SIG *sig = ECDSA_SIG_new();
    BIGNUM *r = BN_bin2bn(assinatura, 32, NULL);
    BIGNUM *s = BN_bin2bn(assinatura + 32, 32, NULL);
    int ok = 0;

    if (!sig || !r || !s || !chave_publica_para_ec_key(chave_publica, &chave)) goto fim;
    if (ECDSA_SIG_set0(sig, r, s) != 1) goto fim;
    r = NULL;
    s = NULL;

    /* Impede assinaturas high-s, conforme as regras de transação Ethereum. */
    {
        BIGNUM *ordem = BN_new();
        BIGNUM *metade = BN_new();
        BN_CTX *ctx = BN_CTX_new();
        const BIGNUM *s_atual = NULL;
        const BIGNUM *r_atual = NULL;
        ECDSA_SIG_get0(sig, &r_atual, &s_atual);
        if (!ordem || !metade || !ctx ||
            EC_GROUP_get_order(EC_KEY_get0_group(chave), ordem, ctx) != 1 ||
            BN_rshift1(metade, ordem) != 1 || BN_cmp(s_atual, metade) > 0) {
            BN_free(ordem);
            BN_free(metade);
            BN_CTX_free(ctx);
            goto fim;
        }
        BN_free(ordem);
        BN_free(metade);
        BN_CTX_free(ctx);
    }

    ok = ECDSA_do_verify(digest, 32, sig, chave) == 1;

fim:
    BN_clear_free(r);
    BN_clear_free(s);
    ECDSA_SIG_free(sig);
    EC_KEY_free(chave);
    return ok;
}

int carteira_recuperar_endereco(
    const unsigned char digest[CARTEIRA_DIGEST_BYTES],
    const unsigned char assinatura[CARTEIRA_ASSINATURA_BYTES],
    char *endereco_saida, size_t capacidade_saida) {
    if (!digest || !assinatura || !endereco_saida ||
        capacidade_saida < CARTEIRA_ENDERECO_TAMANHO ||
        (assinatura[64] != 27 && assinatura[64] != 28)) return 0;

    BIGNUM *r = BN_bin2bn(assinatura, 32, NULL);
    BIGNUM *s = BN_bin2bn(assinatura + 32, 32, NULL);
    unsigned char pub[65] = {0};
    int ok = 0;

    if (!r || !s || !recuperar_ponto_publico(digest, r, s,
                                              (int)assinatura[64] - 27, pub)) goto fim;
    ok = carteira_endereco_da_chave_publica(pub, endereco_saida, capacidade_saida);

fim:
    BN_clear_free(r);
    BN_clear_free(s);
    OPENSSL_cleanse(pub, sizeof(pub));
    return ok;
}

int carteira_assinar(const unsigned char *chave_privada,
                     const unsigned char *mensagem, size_t tamanho_mensagem,
                     unsigned char *assinatura, size_t capacidade_assinatura) {
    unsigned char digest[32];
    if (!chave_privada || (!mensagem && tamanho_mensagem != 0) || !assinatura ||
        capacidade_assinatura < CARTEIRA_ASSINATURA_BYTES ||
        !carteira_keccak256(mensagem, tamanho_mensagem, digest)) return -1;
    int ok = carteira_assinar_digest(chave_privada, digest, assinatura);
    OPENSSL_cleanse(digest, sizeof(digest));
    return ok ? 0 : -1;
}

int carteira_verificar_assinatura(const unsigned char *chave_publica,
                                  const unsigned char *mensagem, size_t tamanho_mensagem,
                                  const unsigned char *assinatura, size_t tamanho_assinatura) {
    unsigned char digest[32];
    if (!chave_publica || (!mensagem && tamanho_mensagem != 0) || !assinatura ||
        tamanho_assinatura != CARTEIRA_ASSINATURA_BYTES ||
        !carteira_keccak256(mensagem, tamanho_mensagem, digest)) return -1;
    int ok = carteira_verificar_digest(chave_publica, digest, assinatura);
    OPENSSL_cleanse(digest, sizeof(digest));
    return ok ? 0 : -1;
}


/* ------------------------------------------------------------------------- */
/* Keystore local criptografado para clientes e motoristas.                  */
/* Formato: magic(8) || salt(16) || iv(12) || ciphertext(32) || tag(16).      */
/* ------------------------------------------------------------------------- */
#define VJ_KEYSTORE_MAGIC "VJKEY01\0"
#define VJ_KEYSTORE_MAGIC_BYTES 8U
#define VJ_KEYSTORE_SALT_BYTES 16U
#define VJ_KEYSTORE_IV_BYTES 12U
#define VJ_KEYSTORE_TAG_BYTES 16U
#define VJ_KEYSTORE_CIPHER_BYTES CARTEIRA_CHAVE_PRIVADA_BYTES
#define VJ_KEYSTORE_FILE_BYTES (VJ_KEYSTORE_MAGIC_BYTES + VJ_KEYSTORE_SALT_BYTES + VJ_KEYSTORE_IV_BYTES + VJ_KEYSTORE_CIPHER_BYTES + VJ_KEYSTORE_TAG_BYTES)
#define VJ_KEYSTORE_PBKDF2_ITERATIONS 600000

static int escrever_tudo(int fd, const unsigned char *dados, size_t tamanho) {
    size_t offset = 0;
    while (offset < tamanho) {
        ssize_t n = write(fd, dados + offset, tamanho - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        offset += (size_t)n;
    }
    return 1;
}

static int ler_tudo(int fd, unsigned char *dados, size_t tamanho) {
    size_t offset = 0;
    while (offset < tamanho) {
        ssize_t n = read(fd, dados + offset, tamanho - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        offset += (size_t)n;
    }
    return 1;
}

int carteira_salvar_arquivo_criptografado(
    const carteira *c, const char *caminho, const char *senha) {
    if (!c || !caminho || !*caminho || !senha || strlen(senha) < 10 ||
        strlen(senha) > 1024) return 0;

    char endereco_derivado[CARTEIRA_ENDERECO_TAMANHO];
    if (!carteira_endereco_da_chave_publica(c->chave_publica,
                                             endereco_derivado,
                                             sizeof(endereco_derivado)) ||
        strcasecmp(endereco_derivado, c->endereco) != 0) {
        OPENSSL_cleanse(endereco_derivado, sizeof(endereco_derivado));
        return 0;
    }
    OPENSSL_cleanse(endereco_derivado, sizeof(endereco_derivado));

    unsigned char salt[VJ_KEYSTORE_SALT_BYTES];
    unsigned char iv[VJ_KEYSTORE_IV_BYTES];
    unsigned char chave_aes[32];
    unsigned char ciphertext[VJ_KEYSTORE_CIPHER_BYTES];
    unsigned char tag[VJ_KEYSTORE_TAG_BYTES];
    int ok = 0, len = 0, total = 0;
    EVP_CIPHER_CTX *ctx = NULL;
    unsigned char arquivo[VJ_KEYSTORE_FILE_BYTES];
    int fd = -1;

    memset(chave_aes, 0, sizeof(chave_aes));
    memset(ciphertext, 0, sizeof(ciphertext));
    memset(tag, 0, sizeof(tag));
    memset(arquivo, 0, sizeof(arquivo));

    if (RAND_bytes(salt, sizeof(salt)) != 1 ||
        RAND_bytes(iv, sizeof(iv)) != 1 ||
        PKCS5_PBKDF2_HMAC(senha, (int)strlen(senha), salt, sizeof(salt),
                          VJ_KEYSTORE_PBKDF2_ITERATIONS, EVP_sha256(),
                          sizeof(chave_aes), chave_aes) != 1) {
        goto fim;
    }

    ctx = EVP_CIPHER_CTX_new();
    if (!ctx ||
        EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), NULL, NULL, NULL) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, sizeof(iv), NULL) != 1 ||
        EVP_EncryptInit_ex(ctx, NULL, NULL, chave_aes, iv) != 1 ||
        EVP_EncryptUpdate(ctx, ciphertext, &len, c->chave_privada,
                          CARTEIRA_CHAVE_PRIVADA_BYTES) != 1) {
        goto fim;
    }
    total = len;
    if (EVP_EncryptFinal_ex(ctx, ciphertext + total, &len) != 1) goto fim;
    total += len;
    if (total != (int)sizeof(ciphertext) ||
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, sizeof(tag), tag) != 1) {
        goto fim;
    }

    memcpy(arquivo, VJ_KEYSTORE_MAGIC, VJ_KEYSTORE_MAGIC_BYTES);
    memcpy(arquivo + VJ_KEYSTORE_MAGIC_BYTES, salt, sizeof(salt));
    memcpy(arquivo + VJ_KEYSTORE_MAGIC_BYTES + sizeof(salt), iv, sizeof(iv));
    memcpy(arquivo + VJ_KEYSTORE_MAGIC_BYTES + sizeof(salt) + sizeof(iv),
           ciphertext, sizeof(ciphertext));
    memcpy(arquivo + VJ_KEYSTORE_FILE_BYTES - sizeof(tag), tag, sizeof(tag));

    fd = open(caminho, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
              S_IRUSR | S_IWUSR);
    if (fd < 0) goto fim;
    if (fchmod(fd, S_IRUSR | S_IWUSR) != 0 ||
        !escrever_tudo(fd, arquivo, sizeof(arquivo)) || fsync(fd) != 0) {
        close(fd);
        fd = -1;
        unlink(caminho);
        goto fim;
    }
    if (close(fd) != 0) {
        fd = -1;
        unlink(caminho);
        goto fim;
    }
    fd = -1;
    ok = 1;

fim:
    if (fd >= 0) close(fd);
    EVP_CIPHER_CTX_free(ctx);
    OPENSSL_cleanse(chave_aes, sizeof(chave_aes));
    OPENSSL_cleanse(ciphertext, sizeof(ciphertext));
    OPENSSL_cleanse(tag, sizeof(tag));
    OPENSSL_cleanse(arquivo, sizeof(arquivo));
    OPENSSL_cleanse(salt, sizeof(salt));
    OPENSSL_cleanse(iv, sizeof(iv));
    return ok;
}

int carteira_carregar_arquivo_criptografado(
    carteira *c, const char *caminho, const char *senha) {
    if (!c || !caminho || !*caminho || !senha || strlen(senha) < 10 ||
        strlen(senha) > 1024) return 0;

    unsigned char arquivo[VJ_KEYSTORE_FILE_BYTES];
    unsigned char chave_aes[32];
    unsigned char privada[CARTEIRA_CHAVE_PRIVADA_BYTES];
    unsigned char *salt = arquivo + VJ_KEYSTORE_MAGIC_BYTES;
    unsigned char *iv = salt + VJ_KEYSTORE_SALT_BYTES;
    unsigned char *ciphertext = iv + VJ_KEYSTORE_IV_BYTES;
    unsigned char *tag = ciphertext + VJ_KEYSTORE_CIPHER_BYTES;
    int fd = -1, ok = 0, len = 0, total = 0;
    struct stat st;
    EVP_CIPHER_CTX *ctx = NULL;

    memset(arquivo, 0, sizeof(arquivo));
    memset(chave_aes, 0, sizeof(chave_aes));
    memset(privada, 0, sizeof(privada));

    fd = open(caminho, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) goto fim;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size != (off_t)sizeof(arquivo) ||
        (st.st_mode & (S_IRWXG | S_IRWXO)) != 0 ||
        !ler_tudo(fd, arquivo, sizeof(arquivo))) {
        goto fim;
    }
    {
        unsigned char extra;
        ssize_t n = read(fd, &extra, 1);
        if (n != 0) goto fim;
    }
    close(fd);
    fd = -1;

    if (CRYPTO_memcmp(arquivo, VJ_KEYSTORE_MAGIC,
                      VJ_KEYSTORE_MAGIC_BYTES) != 0) goto fim;

    if (PKCS5_PBKDF2_HMAC(senha, (int)strlen(senha), salt,
                          VJ_KEYSTORE_SALT_BYTES,
                          VJ_KEYSTORE_PBKDF2_ITERATIONS, EVP_sha256(),
                          sizeof(chave_aes), chave_aes) != 1) goto fim;

    ctx = EVP_CIPHER_CTX_new();
    if (!ctx ||
        EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), NULL, NULL, NULL) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN,
                            VJ_KEYSTORE_IV_BYTES, NULL) != 1 ||
        EVP_DecryptInit_ex(ctx, NULL, NULL, chave_aes, iv) != 1 ||
        EVP_DecryptUpdate(ctx, privada, &len, ciphertext,
                          VJ_KEYSTORE_CIPHER_BYTES) != 1) goto fim;
    total = len;
    if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG,
                            VJ_KEYSTORE_TAG_BYTES, tag) != 1 ||
        EVP_DecryptFinal_ex(ctx, privada + total, &len) != 1) goto fim;
    total += len;
    if (total != CARTEIRA_CHAVE_PRIVADA_BYTES) goto fim;

    if (!carteira_importar_chave_privada(c, privada)) goto fim;
    ok = 1;

fim:
    if (fd >= 0) close(fd);
    EVP_CIPHER_CTX_free(ctx);
    OPENSSL_cleanse(arquivo, sizeof(arquivo));
    OPENSSL_cleanse(chave_aes, sizeof(chave_aes));
    OPENSSL_cleanse(privada, sizeof(privada));
    if (!ok) limpar_carteira(c);
    return ok;
}

int carteira_caminho_local(const char *papel, const char *identificador,
                           char *saida, size_t capacidade_saida) {
    if (!papel || !identificador || !*identificador || !saida || capacidade_saida == 0 ||
        (strcmp(papel, "cliente") != 0 && strcmp(papel, "motorista") != 0)) return 0;

    const char *diretorio = getenv("VAIJUNTO_WALLET_DIR");
    if (!diretorio || !*diretorio) diretorio = "carteiras";

    struct stat st;
    if (mkdir(diretorio, S_IRWXU) != 0 && errno != EEXIST) return 0;
    if (lstat(diretorio, &st) != 0 || !S_ISDIR(st.st_mode) || S_ISLNK(st.st_mode)) return 0;
    if (chmod(diretorio, S_IRWXU) != 0) return 0;

    unsigned char hash[CARTEIRA_HASH_BYTES];
    char hash_hex[CARTEIRA_HASH_BYTES * 2 + 1];
    if (!carteira_keccak256((const unsigned char *)identificador,
                            strlen(identificador), hash)) return 0;
    for (size_t i = 0; i < sizeof(hash); ++i) {
        snprintf(hash_hex + i * 2, sizeof(hash_hex) - i * 2, "%02x", hash[i]);
    }
    hash_hex[sizeof(hash_hex) - 1] = '\0';

    int n = snprintf(saida, capacidade_saida, "%s/%s_%s.vjkey",
                     diretorio, papel, hash_hex);
    OPENSSL_cleanse(hash, sizeof(hash));
    OPENSSL_cleanse(hash_hex, sizeof(hash_hex));
    if (n < 0 || (size_t)n >= capacidade_saida) {
        saida[0] = '\0';
        return 0;
    }
    return 1;
}
