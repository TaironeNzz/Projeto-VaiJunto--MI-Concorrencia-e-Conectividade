#include <stdio.h>
#include <string.h>

#include "carteira.h"
#include "transacao.h"

static int falhar(const char *mensagem) {
    fprintf(stderr, "[FALHOU] %s\n", mensagem);
    return 1;
}

int main(void) {
    static const unsigned char keccak_vazio_esperado[32] = {
        0xc5, 0xd2, 0x46, 0x01, 0x86, 0xf7, 0x23, 0x3c,
        0x92, 0x7e, 0x7d, 0xb2, 0xdc, 0xc7, 0x03, 0xc0,
        0xe5, 0x00, 0xb6, 0x53, 0xca, 0x82, 0x27, 0x3b,
        0x7b, 0xfa, 0xd8, 0x04, 0x5d, 0x85, 0xa4, 0x70
    };

    unsigned char hash[32];
    if (!carteira_keccak256(NULL, 0, hash) ||
        memcmp(hash, keccak_vazio_esperado, sizeof(hash)) != 0) {
        return falhar("vetor conhecido de Keccak-256");
    }

    carteira *passageiro = criar_carteira();
    carteira *motorista = criar_carteira();
    if (!passageiro || !motorista) {
        destruir_carteira(passageiro);
        destruir_carteira(motorista);
        return falhar("criação das contas Ethereum");
    }

    unsigned char mensagem_digest[32];
    unsigned char assinatura[CARTEIRA_ASSINATURA_BYTES];
    if (!carteira_keccak256((const unsigned char *)"VAIJUNTO", 8, mensagem_digest) ||
        !carteira_assinar_digest(passageiro->chave_privada, mensagem_digest, assinatura) ||
        !carteira_verificar_digest(passageiro->chave_publica, mensagem_digest, assinatura)) {
        destruir_carteira(passageiro);
        destruir_carteira(motorista);
        return falhar("assinatura ECDSA secp256k1");
    }

    unsigned char assinatura_mensagem[CARTEIRA_ASSINATURA_BYTES];
    if (carteira_assinar(passageiro->chave_privada,
                         (const unsigned char *)"teste de compatibilidade", 24,
                         assinatura_mensagem, sizeof(assinatura_mensagem)) != 0 ||
        carteira_verificar_assinatura(passageiro->chave_publica,
                         (const unsigned char *)"teste de compatibilidade", 24,
                         assinatura_mensagem, sizeof(assinatura_mensagem)) != 0) {
        destruir_carteira(passageiro);
        destruir_carteira(motorista);
        return falhar("interface compatível de assinatura/verificação");
    }

    char endereco_recuperado[CARTEIRA_ENDERECO_TAMANHO];
    if (!carteira_recuperar_endereco(mensagem_digest, assinatura,
                                     endereco_recuperado, sizeof(endereco_recuperado)) ||
        strcmp(endereco_recuperado, passageiro->endereco) != 0) {
        destruir_carteira(passageiro);
        destruir_carteira(motorista);
        return falhar("recuperação do endereço via assinatura (ecrecover)");
    }

    Transacao tx = {0};
    snprintf(tx.remetente, sizeof(tx.remetente), "%s", passageiro->endereco);
    snprintf(tx.destinatario, sizeof(tx.destinatario), "%s", motorista->endereco);
    tx.versao = TRANSACAO_VERSAO_ATUAL;
    tx.chain_id = 1337;
    tx.valor = 7; /* sete VJT inteiros */
    tx.nonce = 1;
    tx.tipo = TOKEN_TRANSFERENCIA;

    if (transacao_assinar(&tx, passageiro->chave_publica, sizeof(passageiro->chave_publica),
                          passageiro->chave_privada, sizeof(passageiro->chave_privada)) != 0 ||
        transacao_verificar(&tx, 1337) != 0 || transacao_verificar(&tx, 1338) == 0) {
        destruir_carteira(passageiro);
        destruir_carteira(motorista);
        return falhar("assinatura, ID e validação do chainId da transação");
    }
    tx.valor++;
    if (transacao_verificar(&tx, 1337) == 0) {
        destruir_carteira(passageiro);
        destruir_carteira(motorista);
        return falhar("detecção de adulteração da transação");
    }

    unsigned char amount[32];
    if (!transacao_valor_vjt_para_uint256(7, amount)) {
        destruir_carteira(passageiro);
        destruir_carteira(motorista);
        return falhar("conversão de VJT para unidades ERC-20");
    }

    unsigned char reservation_id[32] = {0};
    reservation_id[31] = 1;
    unsigned char digest_aceite[32], assinatura_aceite[65];
    const char *escrow = "0x1111111111111111111111111111111111111111";
    if (!transacao_digest_aceite_motorista(1337, escrow, reservation_id,
            passageiro->endereco, motorista->endereco, amount, 1800000000ULL,
            digest_aceite) ||
        !transacao_assinar_aceite_motorista(motorista->chave_privada, 1337, escrow,
            reservation_id, passageiro->endereco, motorista->endereco, amount,
            1800000000ULL, assinatura_aceite) ||
        !carteira_verificar_digest(motorista->chave_publica, digest_aceite, assinatura_aceite)) {
        destruir_carteira(passageiro);
        destruir_carteira(motorista);
        return falhar("assinatura EIP-712 de aceite do motorista");
    }

    /* Monta e assina uma chamada EIP-1559 (dados simulam calldata ABI). */
    static const unsigned char calldata_exemplo[] = {0x12, 0x34, 0x56, 0x78};
    TransacaoEIP1559 tx_evm = {0};
    tx_evm.chain_id = 1337;
    tx_evm.nonce = 2;
    tx_evm.max_priority_fee_per_gas = 1000000000ULL;
    tx_evm.max_fee_per_gas = 2000000000ULL;
    tx_evm.gas_limit = 150000;
    snprintf(tx_evm.destinatario, sizeof(tx_evm.destinatario), "%s", escrow);
    tx_evm.valor_wei = 0;
    tx_evm.dados = calldata_exemplo;
    tx_evm.tamanho_dados = sizeof(calldata_exemplo);

    unsigned char tx_evm_digest[32];
    char raw_tx[2048];
    size_t raw_tx_tamanho = 0;
    if (!transacao_eip1559_calcular_digest(&tx_evm, tx_evm_digest) ||
        !carteira_assinar_digest(passageiro->chave_privada, tx_evm_digest, assinatura) ||
        !carteira_recuperar_endereco(tx_evm_digest, assinatura,
            endereco_recuperado, sizeof(endereco_recuperado)) ||
        strcmp(endereco_recuperado, passageiro->endereco) != 0 ||
        transacao_eip1559_assinar_hex(&tx_evm, passageiro->chave_privada,
            raw_tx, sizeof(raw_tx), &raw_tx_tamanho) != 0 ||
        strncmp(raw_tx, "0x02", 4) != 0 || raw_tx_tamanho < 20) {
        destruir_carteira(passageiro);
        destruir_carteira(motorista);
        return falhar("assinatura de transação Ethereum EIP-1559");
    }

    destruir_carteira(passageiro);
    destruir_carteira(motorista);
    puts("[OK] Keccak-256, contas Ethereum, assinatura ECDSA, ecrecover,");
    puts("[OK] transação VAIJUNTO, chainId, conversão ERC-20, aceite EIP-712 e raw EIP-1559.");
    puts("TODOS OS TESTES CRIPTOGRÁFICOS PASSARAM.");
    return 0;
}
