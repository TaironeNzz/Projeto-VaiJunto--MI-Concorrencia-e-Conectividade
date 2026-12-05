#ifndef formatos_h
#define formatos_h

#include "carteira.h"
//enum de status
typedef enum{
    DESCONECTADO,
    AUTENTICADO,
    EM_VIAGEM
} Status;
//strcut para ter uma lista de trecho
typedef struct lista_trechos {
    int ID_trecho_atual;
    struct lista_trechos *proximo_trecho;
} lista_trechos;
//struct para o cliente
typedef struct {
    int id;
    char nome[50];
    char email[50];
    char senha[65];
    Status status;
    carteira carteiraEthereum; /* chave privada permanece somente no processo cliente */
    int carteiraEthereumDisponivel;
} Cliente;
//struct para o motorista
typedef struct {
    int id;
    char nome[50];
    char email[50];
    char senha[65];
    int reservas;
    lista_trechos *trechos;
    Status status;
    carteira carteiraEthereum; /* chave privada permanece somente no processo motorista */
    int carteiraEthereumDisponivel;
} Motorista;

#endif