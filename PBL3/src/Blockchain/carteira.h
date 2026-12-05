#ifndef VAIJUNTO_CARTEIRA_H
#define VAIJUNTO_CARTEIRA_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Formato de conta Ethereum:
 * - chave privada: 32 bytes (secp256k1)
 * - chave pública: 65 bytes SEC1 não comprimidos (04 || X || Y)
 * - endereço: 0x seguido de 40 dígitos hexadecimais (20 bytes)
 * - assinatura: r || s || v (65 bytes), com v = 27 ou 28
 */
#define CARTEIRA_CHAVE_PRIVADA_BYTES 32
#define CARTEIRA_CHAVE_PUBLICA_BYTES 65
#define CARTEIRA_ENDERECO_BYTES 20
#define CARTEIRA_ENDERECO_HEX 40
#define CARTEIRA_ENDERECO_TAMANHO 43
#define CARTEIRA_HASH_BYTES 32
#define CARTEIRA_ASSINATURA_BYTES 65
#define CARTEIRA_DIGEST_BYTES 32

typedef struct {
    unsigned char chave_publica[CARTEIRA_CHAVE_PUBLICA_BYTES];
    unsigned char chave_privada[CARTEIRA_CHAVE_PRIVADA_BYTES];
    char endereco[CARTEIRA_ENDERECO_TAMANHO];
} carteira;

/* Cria uma conta Ethereum aleatória usando a curva secp256k1. */
carteira *criar_carteira(void);

/* Gera um novo par de chaves na estrutura recebida (0 sucesso, -1 erro). */
int inicializar_carteira(carteira *c);

/* Importa uma chave privada de 32 bytes e deriva chave pública/endereço (1 sucesso, 0 erro). */
int carteira_importar_chave_privada(carteira *c,
                                    const unsigned char chave_privada[CARTEIRA_CHAVE_PRIVADA_BYTES]);

/* Limpa a estrutura; destruir_carteira também libera a memória. */
void limpar_carteira(carteira *c);
void destruir_carteira(carteira *c);

/*
 * Armazena/recupera a chave privada em arquivo local criptografado com
 * PBKDF2-HMAC-SHA256 + AES-256-GCM. A senha da carteira nunca deve ser
 * enviada ao servidor. O arquivo é criado com permissão 0600 e não é
 * sobrescrito se já existir.
 */
int carteira_salvar_arquivo_criptografado(
    const carteira *c, const char *caminho, const char *senha);
int carteira_carregar_arquivo_criptografado(
    carteira *c, const char *caminho, const char *senha);

/* Cria/valida o diretório local e gera caminho usando hash do identificador.
 * Papel aceito: "cliente" ou "motorista". Diretório padrão: ./carteiras;
 * pode ser alterado pela variável VAIJUNTO_WALLET_DIR.
 */
int carteira_caminho_local(const char *papel, const char *identificador,
                           char *saida, size_t capacidade_saida);

/*
 * Keccak-256 do Ethereum (não confundir com SHA3-256 do NIST).
 * Retorna 1 em sucesso e 0 em erro.
 */
int carteira_keccak256(const unsigned char *mensagem, size_t tamanho_mensagem,
                       unsigned char saida[CARTEIRA_HASH_BYTES]);

/* Validação e conversão de endereços Ethereum. Retorna 1 em sucesso. */
int carteira_endereco_validar(const char *endereco);
int carteira_endereco_para_bytes(const char *endereco,
                                 unsigned char saida[CARTEIRA_ENDERECO_BYTES]);
int carteira_endereco_da_chave_publica(
    const unsigned char chave_publica[CARTEIRA_CHAVE_PUBLICA_BYTES],
    char *endereco_saida, size_t capacidade_saida);

/* Assina um digest já calculado de 32 bytes, sem aplicar outro hash. */
int carteira_assinar_digest(
    const unsigned char chave_privada[CARTEIRA_CHAVE_PRIVADA_BYTES],
    const unsigned char digest[CARTEIRA_DIGEST_BYTES],
    unsigned char assinatura[CARTEIRA_ASSINATURA_BYTES]);

/* Verifica um digest ECDSA secp256k1 usando uma chave pública conhecida. */
int carteira_verificar_digest(
    const unsigned char chave_publica[CARTEIRA_CHAVE_PUBLICA_BYTES],
    const unsigned char digest[CARTEIRA_DIGEST_BYTES],
    const unsigned char assinatura[CARTEIRA_ASSINATURA_BYTES]);

/* Recupera o endereço Ethereum diretamente de um digest e assinatura EVM. */
int carteira_recuperar_endereco(
    const unsigned char digest[CARTEIRA_DIGEST_BYTES],
    const unsigned char assinatura[CARTEIRA_ASSINATURA_BYTES],
    char *endereco_saida, size_t capacidade_saida);

/*
 * Compatibilidade de interface com a versão anterior:
 * estas funções aplicam Keccak-256 à mensagem e assinam/verificam o digest.
 * A assinatura produzida tem 65 bytes, não os 64 bytes do Ed25519.
 * Como no módulo antigo, retornam 0 em sucesso e -1 em falha.
 */
int carteira_assinar(const unsigned char *chave_privada,
                     const unsigned char *mensagem, size_t tamanho_mensagem,
                     unsigned char *assinatura, size_t capacidade_assinatura);
int carteira_verificar_assinatura(const unsigned char *chave_publica,
                                  const unsigned char *mensagem, size_t tamanho_mensagem,
                                  const unsigned char *assinatura, size_t tamanho_assinatura);

#ifdef __cplusplus
}
#endif

#endif /* VAIJUNTO_CARTEIRA_H */
