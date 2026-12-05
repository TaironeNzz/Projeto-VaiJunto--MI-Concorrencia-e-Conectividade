#include <sys/types.h>
#include <errno.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <fcntl.h>
#include "../cJSON/cJSON.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <netdb.h>
#include <signal.h>
#include <termios.h>
#include <strings.h>
#include <openssl/crypto.h>
#include "formatos.h"
#include "carteira.h"
#include "vjabi.h"
#include "vjcliente.h"

#define PORT 65432

/* Senha da carteira local: diferente da senha de login e nunca enviada ao servidor. */
static int lerSenhaCarteiraOculta(const char *prompt, char *saida, size_t capacidade) {
    struct termios antigo, novo;
    int ch;
    if (!saida || capacidade < 2) return 0;
    printf("%s", prompt);
    fflush(stdout);
    if (tcgetattr(STDIN_FILENO, &antigo) != 0) return 0;
    novo = antigo;
    novo.c_lflag &= (tcflag_t)~ECHO;
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &novo) != 0) return 0;
    char *r = fgets(saida, (int)capacidade, stdin);
    (void)tcsetattr(STDIN_FILENO, TCSAFLUSH, &antigo);
    printf("\n");
    if (!r) { saida[0] = '\0'; return 0; }
    size_t n = strcspn(saida, "\r\n");
    if (saida[n] == '\0' && n == capacidade - 1) {
        while ((ch = getchar()) != '\n' && ch != EOF) { }
        saida[0] = '\0';
        return 0;
    }
    saida[n] = '\0';
    return n >= 10;
}

static int prepararCarteiraCadastro(const char *papel, const char *email,
                                    carteira *wallet, char *caminho, size_t cap) {
    char senha_wallet[129] = {0};
    char confirmacao[129] = {0};
    int ok = 0;
    int ch;

    if (!carteira_caminho_local(papel, email, caminho, cap)) {
        printf("ERRO: nao foi possivel preparar o diretorio da carteira local.\n");
        goto fim;
    }
    if (access(caminho, F_OK) == 0) {
        printf("ERRO: ja existe uma carteira local para este email. Use login ou recupere a carteira existente.\n");
        goto fim;
    }
    while ((ch = getchar()) != '\n' && ch != EOF) { }
    if (!lerSenhaCarteiraOculta("Crie uma senha LOCAL para proteger sua carteira (minimo 10 caracteres): ", senha_wallet, sizeof(senha_wallet)) ||
        !lerSenhaCarteiraOculta("Confirme a senha da carteira: ", confirmacao, sizeof(confirmacao))) {
        printf("ERRO: senha da carteira deve ter pelo menos 10 caracteres.\n");
        goto fim;
    }
    if (strcmp(senha_wallet, confirmacao) != 0) {
        printf("ERRO: as senhas da carteira nao coincidem.\n");
        goto fim;
    }
    if (inicializar_carteira(wallet) != 0) {
        printf("ERRO: nao foi possivel gerar a carteira Ethereum.\n");
        goto fim;
    }
    if (!carteira_salvar_arquivo_criptografado(wallet, caminho, senha_wallet)) {
        printf("ERRO: nao foi possivel salvar a carteira criptografada.\n");
        limpar_carteira(wallet);
        goto fim;
    }
    ok = 1;

fim:
    OPENSSL_cleanse(senha_wallet, sizeof(senha_wallet));
    OPENSSL_cleanse(confirmacao, sizeof(confirmacao));
    return ok;
}

static int desbloquearCarteiraLocal(const char *papel, const char *email,
                                    const char *endereco_servidor, carteira *wallet) {
    if (wallet) limpar_carteira(wallet);
    char caminho[512];
    char senha_wallet[129] = {0};
    int ok = 0;
    if (!endereco_servidor || !*endereco_servidor ||
        !carteira_endereco_validar(endereco_servidor)) {
        printf("AVISO: esta conta ainda nao possui endereco Ethereum vinculado.\n");
        return 0;
    }
    if (!carteira_caminho_local(papel, email, caminho, sizeof(caminho))) {
        printf("AVISO: nao foi possivel localizar o diretorio da carteira local.\n");
        return 0;
    }
    if (access(caminho, R_OK) != 0) {
        printf("AVISO: carteira local nao encontrada neste dispositivo.\n");
        printf("Endereco vinculado: %s\n", endereco_servidor);
        return 0;
    }
    int ch;
    while ((ch = getchar()) != '\n' && ch != EOF) { }
    if (!lerSenhaCarteiraOculta("Senha LOCAL da carteira: ", senha_wallet, sizeof(senha_wallet))) {
        printf("AVISO: senha da carteira invalida ou leitura cancelada.\n");
        goto fim;
    }
    if (!carteira_carregar_arquivo_criptografado(wallet, caminho, senha_wallet)) {
        printf("AVISO: nao foi possivel desbloquear a carteira (senha incorreta ou arquivo invalido).\n");
        goto fim;
    }
    if (strcasecmp(wallet->endereco, endereco_servidor) != 0) {
        limpar_carteira(wallet);
        printf("AVISO: a carteira local nao corresponde ao endereco cadastrado no servidor.\n");
        goto fim;
    }
    ok = 1;
    printf("Carteira Ethereum desbloqueada: %s\n", wallet->endereco);

fim:
    OPENSSL_cleanse(senha_wallet, sizeof(senha_wallet));
    return ok;
}

/*
 * Envia todos os bytes de uma mensagem. write() pode enviar menos bytes
 * do que o solicitado, mesmo quando não ocorre erro.
 */
static int enviarTodos(int socket, const char *mensagem, size_t tamanho) {
    size_t enviados = 0;

    while (enviados < tamanho) {
        ssize_t n = send(socket, mensagem + enviados, tamanho - enviados, 0);

        if (n < 0) {
            if (errno == EINTR) continue;
            return 0;
        }

        if (n == 0) return 0;
        enviados += (size_t)n;
    }

    return 1;
}

/*
 * Função para receber a resposta do servidor. Ela lê os bytes do socket até encontrar
 */
static ssize_t receberRespostaServidor(
    int socket,
    char *buffer,
    size_t capacidade,
    const char *const tokens[],
    size_t quantidadeTokens
) {
    if (buffer == NULL || capacidade < 2) return -1;

    size_t total = 0;
    buffer[0] = '\0';

    while (total < capacidade - 1) {
        char caractere;
        ssize_t n = recv(socket, &caractere, 1, 0);

        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }

        if (n == 0) return -1;

        buffer[total++] = caractere;
        buffer[total] = '\0';

        for (size_t i = 0; i < quantidadeTokens; i++) {
            size_t tamanhoToken = strlen(tokens[i]);
            if (total == tamanhoToken &&
                memcmp(buffer, tokens[i], tamanhoToken) == 0) {
                return (ssize_t)total;
            }
        }

        if (buffer[0] == '{') {
            cJSON *json = cJSON_ParseWithLength(buffer, total);
            if (json != NULL) {
                cJSON_Delete(json);
                return (ssize_t)total;
            }
        }
    }

    return -1;
}

//função para a requisição de cadastrar
void enviarCadastro(int socketCliente, char *nome, char *email, char *senha, int escolha, const char *enderecoEthereum){
    cJSON *enviar_dados = cJSON_CreateObject();
    //monta o cjson para a requisição
    cJSON_AddStringToObject(enviar_dados, "classe", "Motorista");
    cJSON_AddStringToObject(enviar_dados, "nome", nome ? nome : "");
    cJSON_AddStringToObject(enviar_dados, "email", email ? email : "");
    cJSON_AddStringToObject(enviar_dados, "senha", senha ? senha : "");
    cJSON_AddStringToObject(enviar_dados, "status", "");
    if (escolha == 2 && enderecoEthereum != NULL) {
        cJSON_AddStringToObject(enviar_dados, "enderecoEthereum", enderecoEthereum);
    }
    
    if (escolha == 1) {
        cJSON_AddStringToObject(enviar_dados, "acao", "login");
    } else if (escolha == 2) {
        cJSON_AddStringToObject(enviar_dados, "acao", "cadastro");
    }
    //transforma a requisição em string
    char *mensagem = cJSON_PrintUnformatted(enviar_dados);
    //envia a requisição para o servidor
    if (mensagem != NULL) {
        size_t tamanho = strlen(mensagem);
        if (!enviarTodos(socketCliente, mensagem, tamanho)) {
            perror("Falha ao enviar requisicao ao servidor");
        }
        free(mensagem);
    } else {
        printf("Erro ao montar requisicao JSON.\n");
    }
    cJSON_Delete(enviar_dados);
}

//função para enviar uma requisição de cadastrar trecho
//retorna 0 se o servidor estiver offline e 1 nos outros casos
//ids on-chain dos trechos da última listagem (idLocal -> trechoId do registro público)
static struct { int id; char tid[67]; } ultimoTid[128];
static int nUltimoTid = 0;
static const char *tidDoTrecho(int id) {
    for (int i = 0; i < nUltimoTid; i++) if (ultimoTid[i].id == id && ultimoTid[i].tid[0]) return ultimoTid[i].tid;
    return NULL;
}

//2ª etapa do cadastro on-chain: o motorista ASSINA o registerTrecho com a própria carteira (a chave nunca sai daqui)
static void assinarCadastroTrecho(int sock, Motorista *m, cJSON *prep) {
    if (!m->carteiraEthereumDisponivel) { printf("Carteira bloqueada: nao foi possivel assinar. Trecho nao registrado.\n"); return; }
    VjParams p;
    if (!vjc_parametros(sock, "Motorista", &m->carteiraEthereum, &p) || !p.ativo) { printf("Blockchain indisponivel.\n"); return; }
    unsigned char wei[32];
    const char *preco = cJSON_GetStringValue(cJSON_GetObjectItem(prep, "precoVJT"));
    const char *ep = cJSON_GetStringValue(cJSON_GetObjectItem(prep, "partidaEpoch"));
    const char *o = cJSON_GetStringValue(cJSON_GetObjectItem(prep, "origem")), *d = cJSON_GetStringValue(cJSON_GetObjectItem(prep, "destino"));
    int id = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(prep, "idTrecho"));
    int emp = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(prep, "empresaId"));
    int cap = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(prep, "capacidade"));
    if (!preco || !ep || !o || !d || !vjabi_decimal_para_wei(preco, wei)) { printf("Resposta invalida do servidor.\n"); return; }
    VjArg a[] = { vjarg_u64((uint64_t)emp), vjarg_u64((uint64_t)id), vjarg_string(o), vjarg_string(d),
                  vjarg_u64(strtoull(ep, NULL, 10)), vjarg_u64((uint64_t)cap), vjarg_u256(wei) };
    char *cd = vjabi_codificar("registrarTrecho(uint32,uint32,string,string,uint64,uint16,uint256)", a, 7);
    char *raw = cd ? vjc_assinar_chamada(&m->carteiraEthereum, &p, p.registro, cd) : NULL;
    free(cd);
    if (!raw) { printf("Falha ao assinar.\n"); return; }
    cJSON *q = cJSON_CreateObject();
    cJSON_AddStringToObject(q, "classe", "Motorista");
    cJSON_AddStringToObject(q, "acao", "confirmar_trecho_chain");
    cJSON_AddStringToObject(q, "email", m->email);
    cJSON_AddNumberToObject(q, "idTrecho", id);
    cJSON *bc = cJSON_AddObjectToObject(q, "blockchain");
    cJSON_AddStringToObject(bc, "rawTransaction", raw);
    free(raw);
    cJSON *j = NULL; char *t = NULL;
    int rc = vjc_pedir(sock, q, &j, &t);
    const char *st = rc == 1 ? cJSON_GetStringValue(cJSON_GetObjectItem(j, "status")) : t;
    if (st && strcmp(st, "TRECHO_CADASTRADO") == 0) {
        printf("Trecho %d registrado na BLOCKCHAIN com a sua assinatura.\n", id);
        if (rc == 1) printf("Id publico do trecho: %s\n", cJSON_GetStringValue(cJSON_GetObjectItem(j, "trechoIdChain")));
    } else if (rc < 0) printf("ERRO: O SERVIDOR ESTA OFFLINE\n");
    else printf("Registro do trecho no ledger falhou: %s\n", st ? st : "?");
    cJSON_Delete(j); free(t);
}

int cadastrarTrecho(int socketMotorista, Motorista *motorista) {
    char buffer_mensagem[1024] = {0};
    char origem[50], destino[50];
    char data[11], hora[6];
    int capacidade;
    float preco;

    printf("Digite a origem do trecho: ");
    scanf(" %49[^\n]", origem);
    printf("Digite o destino do trecho: ");
    scanf(" %49[^\n]", destino);
    printf("Digite a data do trecho: ");
    scanf(" %10[^\n]", data);
    printf("Digite a hora do trecho: ");
    scanf(" %5[^\n]", hora);
    printf("Digite a capacidade do trecho: ");
    scanf("%d", &capacidade);
    printf("Digite o preco do trecho: ");
    scanf("%f", &preco);

    cJSON *trecho = cJSON_CreateObject();
    cJSON *arrayClientes = cJSON_CreateArray();
    if (arrayClientes == NULL){
        printf("Array de clientes nao criado!\n");
        return 1;
    }
    cJSON *arrayNomesClientes = cJSON_CreateArray();
    if (arrayNomesClientes == NULL){
        printf("Array de nomes de clientes nao criado!\n");
        return 1;
    }

    char *email = motorista->email;
    if (email == NULL){
        printf("email inválido!\n");
        return 1;
    }
    //monta o cjson para a requisição
    cJSON_AddStringToObject(trecho, "classe", "Motorista");
    cJSON_AddStringToObject(trecho, "acao", "cadastrar_trecho");
    cJSON_AddStringToObject(trecho, "emailMotorista", email);
    cJSON_AddStringToObject(trecho, "origem", origem);
    cJSON_AddStringToObject(trecho, "destino", destino);
    cJSON_AddStringToObject(trecho, "data", data);
    cJSON_AddStringToObject(trecho, "hora", hora);
    cJSON_AddNumberToObject(trecho, "capacidade", capacidade);
    cJSON_AddNumberToObject(trecho, "preco", preco);
    cJSON_AddStringToObject(trecho, "nome", motorista->nome);
    cJSON_AddItemToObject(trecho, "clientes", arrayClientes);
    cJSON_AddItemToObject(trecho, "nomesClientes", arrayNomesClientes);
    char *mensagem = cJSON_PrintUnformatted(trecho);
    //envia a requisição
    if (mensagem != NULL) {
        write(socketMotorista, mensagem, strlen(mensagem));
        free(mensagem);
    }
    cJSON_Delete(trecho);

    ssize_t bytes = read(socketMotorista, buffer_mensagem, sizeof(buffer_mensagem) - 1);
    if (bytes > 0) {
        buffer_mensagem[bytes] = '\0';
        if (buffer_mensagem[0] == '{') {
            cJSON *prep = cJSON_Parse(buffer_mensagem);
            if (prep) { assinarCadastroTrecho(socketMotorista, motorista, prep); cJSON_Delete(prep); }
            else printf("Resposta invalida do servidor.\n");
        } else if (strcmp(buffer_mensagem, "CARTEIRA_NAO_VINCULADA") == 0) {
            printf("Sua conta nao tem carteira Ethereum vinculada; nao e possivel registrar trechos.\n");
        } else if (strcmp(buffer_mensagem, "TRECHO_CADASTRADO") == 0) {
            printf("Trecho cadastrado com sucesso!\n");
        } else {
            printf("Falha ao cadastrar trecho, caminho possivel nao encontrado\n");
        }
    } else {
        printf("ERRO: O SERVIDOR ESTA OFFLINE\n");
        return 0;
    }
    return 1;
}

//função para cadastrar n trechos
void cadastrarTrechos(int socketMotorista, Motorista *motorista) {
    int quantidade;
    printf("Digite a quantidade de trechos que deseja cadastrar: ");
    scanf("%d", &quantidade);

    for (int i = 0; i < quantidade; i++) {
        printf("Cadastro do trecho %d:\n", i + 1);
        if (!cadastrarTrecho(socketMotorista, motorista)) {
            break; //servidor offline, não adianta tentar os próximos trechos
        }
    }
}

//função para fazer uma requisição para listar os trechos do motorista
//retorna a quantidade de trechos listados, ou -1 se o servidor estiver offline/houver erro
int listarTrechos(int socketMotorista, Motorista *motorista){
    char buffer_mensagem[4096] = {0};
    int total = 0;
    int servidorOffline = 0;

    cJSON *enviar_dados = cJSON_CreateObject();
    cJSON_AddStringToObject(enviar_dados, "classe", "Motorista");
    cJSON_AddStringToObject(enviar_dados, "nome", motorista->nome);
    cJSON_AddStringToObject(enviar_dados, "email", motorista->email);
    cJSON_AddStringToObject(enviar_dados, "senha", motorista->senha);
    cJSON_AddStringToObject(enviar_dados, "acao", "listar_trechos");

    char *mensagem = cJSON_PrintUnformatted(enviar_dados);
    if (mensagem != NULL) {
        write(socketMotorista, mensagem, strlen(mensagem));
        free(mensagem);
    }
    cJSON_Delete(enviar_dados);

    cJSON *arrayResposta = NULL;
    while (arrayResposta == NULL && total < (int)sizeof(buffer_mensagem) - 1) {
        ssize_t bytes = read(socketMotorista, buffer_mensagem + total, sizeof(buffer_mensagem) - 1 - total);
        if (bytes <= 0) {
            servidorOffline = 1;
            break;
        }
        total += bytes;
        buffer_mensagem[total] = '\0';
        arrayResposta = cJSON_Parse(buffer_mensagem);
    }

    if (servidorOffline) {
        printf("O SERVIDOR ESTA OFFLINE\n");
        cJSON_Delete(arrayResposta);
        return -1;
    }

    if (arrayResposta == NULL) {
        printf("Erro ao obter lista de trechos.\n");
        return -1;
    }

    int n = cJSON_GetArraySize(arrayResposta);
    if (n == 0) {
        printf("Nenhum trecho cadastrado\n");
        cJSON_Delete(arrayResposta);
        return 0;
    }
    printf("====================================\n");
    printf("          Meus Trechos              \n");

    for (int i = 0; i < n; i++) {
        cJSON *item = cJSON_GetArrayItem(arrayResposta, i);
        int id = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "id"));
        char *cidadeOrigem = cJSON_GetStringValue(cJSON_GetObjectItem(item, "origem"));
        char *cidadeDestino = cJSON_GetStringValue(cJSON_GetObjectItem(item, "destino"));
        int capacidade = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "capacidade"));
        char *data = cJSON_GetStringValue(cJSON_GetObjectItem(item, "data"));
        char *hora = cJSON_GetStringValue(cJSON_GetObjectItem(item, "hora"));
        printf("====================================\n");
        printf("ID: %d\n", id);
        printf("Origem: %s\n", cidadeOrigem);
        printf("Destino: %s\n", cidadeDestino);
        printf("Data: %s\n", data);
        printf("Hora: %s\n", hora);
        printf("Capacidade: %d\n", capacidade);
        {
            const char *tid = cJSON_GetStringValue(cJSON_GetObjectItem(item, "trechoIdChain"));
            if (i == 0) nUltimoTid = 0;
            if (nUltimoTid < 128) { ultimoTid[nUltimoTid].id = id; snprintf(ultimoTid[nUltimoTid].tid, 67, "%s", tid ? tid : ""); nUltimoTid++; }
            if (tid) printf("Id no ledger: %s\n", tid);
            else if (cJSON_GetObjectItem(item, "statusChain")) printf("Ledger: PENDENTE (nao registrado; invisivel para passageiros)\n");
        }
        printf("Passageiros: ");
        cJSON *arrayNomesClientes = cJSON_GetObjectItem(item, "nomesClientes");
        int numClientes = cJSON_GetArraySize(arrayNomesClientes);
        if (numClientes == 0){
            printf("Nenhum passageiro cadastrado\n");
        } else {
            for (int j = 0; j < numClientes; j++) {
                printf("%s", cJSON_GetStringValue(cJSON_GetArrayItem(arrayNomesClientes, j)));
                if (j < numClientes - 1) {
                    printf(", ");
                }
            }
            printf("\n");
        }

    }
    printf("====================================\n");
    cJSON_Delete(arrayResposta);
    return n;
}

//função para a requisição de cancelar um trecho do motorista
void cancelarTrecho(int socketMotorista, Motorista *motorista){
    if (listarTrechos(socketMotorista, motorista) <= 0) {
        return; //servidor offline, erro ou nenhum trecho para cancelar
    }

    printf("Digite o ID do trecho que deseja cancelar (ou -1 para voltar): ");
    int idSelecionado;
    scanf("%d", &idSelecionado);
    if (idSelecionado == -1) return;

    char *email = motorista->email;
    if (email == NULL){
        printf("email inválido!\n");
        return;
    }
    cJSON *cancelar = cJSON_CreateObject();
    cJSON_AddStringToObject(cancelar, "classe", "Motorista");
    cJSON_AddStringToObject(cancelar, "acao", "cancelar_trecho");
    cJSON_AddStringToObject(cancelar, "nome", motorista->nome);
    cJSON_AddStringToObject(cancelar, "email", email);
    cJSON_AddNumberToObject(cancelar, "idSelecionado", idSelecionado);
    if (tidDoTrecho(idSelecionado) && motorista->carteiraEthereumDisponivel) {
        /* blockchain: o cancelamento é uma transação assinada pela carteira do motorista dono do trecho */
        VjParams p;
        char *cdc = vjc_cd_id("cancelarTrecho(bytes32)", tidDoTrecho(idSelecionado));
        if (vjc_parametros(socketMotorista, "Motorista", &motorista->carteiraEthereum, &p) && p.ativo && cdc) {
            char *raw = vjc_assinar_chamada(&motorista->carteiraEthereum, &p, p.registro, cdc);
            if (raw) {
                cJSON *bc = cJSON_AddObjectToObject(cancelar, "blockchain");
                cJSON_AddStringToObject(bc, "rawTransaction", raw);
                free(raw);
            }
        }
        free(cdc);
    }
    char *mensagem = cJSON_PrintUnformatted(cancelar);
    if (mensagem != NULL) {
        write(socketMotorista, mensagem, strlen(mensagem));
        free(mensagem);
    }
    cJSON_Delete(cancelar);

    char buffer_mensagem[64] = {0};
    int bytes = read(socketMotorista, buffer_mensagem, sizeof(buffer_mensagem) - 1);
    if (bytes > 0) {
        buffer_mensagem[bytes] = '\0';
        if (strcmp(buffer_mensagem, "TRECHO_CANCELADO") == 0) {
            printf("Trecho cancelado com sucesso! Os itinerarios que utilizavam esse trecho tambem foram cancelados.\n");
            if (tidDoTrecho(idSelecionado)) printf("O cancelamento ficou registrado no ledger e os passageiros foram reembolsados 100%% pela rede.\n");
        } else if (strcmp(buffer_mensagem, "ASSINATURA_NECESSARIA") == 0 || strcmp(buffer_mensagem, "FALHA_CANCELAMENTO_CHAIN") == 0) {
            printf("A rede nao aceitou o cancelamento (%s). O trecho foi mantido.\n", buffer_mensagem);
        } else if (strcmp(buffer_mensagem, "EMPRESA_INDISPONIVEL") == 0) {
            printf("Nao foi possivel concluir o cancelamento porque uma empresa participante esta indisponivel. O trecho foi mantido. Tente novamente.\n");
        } else {
            printf("Trecho nao encontrado ou nao pertence a este motorista.\n");
        }
    } else {
        printf("ERRO: O SERVIDOR ESTA OFFLINE\n");
    }
}

//requisição para cadastrar uma rota do motorista
void cadastrarRotaMotorista(int socketMotorista, Motorista *motorista){
    cJSON *arrayTrechos = cJSON_CreateArray();
    if (arrayTrechos == NULL) { printf("Erro ao criar objeto JSON\n"); return; }

    char destinoAnterior[50] = {0};
    int totalAdicionados = 0;
    int sair = 0;

    char *email = motorista->email;
    if (email == NULL){
        printf("email inválido!\n");
        return;
    }

    while (!sair) {
        char origem[50], destino[50];
        char data[11], hora[6];
        int capacidade;
        float preco;

        printf("====================================\n");
        printf("     Trecho %d da rota               \n", totalAdicionados + 1);
        printf("====================================\n");

        if (totalAdicionados == 0) {
            printf("Digite a origem do trecho: ");
            scanf(" %49[^\n]", origem);
        } else {
            strncpy(origem, destinoAnterior, sizeof(origem) - 1);
            origem[sizeof(origem) - 1] = '\0';
            printf("Origem (continuando do trecho anterior): %s\n", origem);
        }

        printf("Digite o destino do trecho: ");
        scanf(" %49[^\n]", destino);
        printf("Digite a data do trecho: ");
        scanf(" %10[^\n]", data);
        printf("Digite a hora do trecho: ");
        scanf(" %5[^\n]", hora);
        printf("Digite a capacidade do trecho: ");
        scanf("%d", &capacidade);
        printf("Digite o preco do trecho: ");
        scanf("%f", &preco);

        //monta o cjson do trecho para a requisição
        cJSON *trecho = cJSON_CreateObject();
        cJSON_AddStringToObject(trecho, "origem", origem);
        cJSON_AddStringToObject(trecho, "destino", destino);
        cJSON_AddStringToObject(trecho, "nome", motorista->nome);
        cJSON_AddStringToObject(trecho, "emailMotorista", email);
        cJSON_AddStringToObject(trecho, "data", data);
        cJSON_AddStringToObject(trecho, "hora", hora);
        cJSON_AddNumberToObject(trecho, "capacidade", capacidade);
        cJSON_AddNumberToObject(trecho, "preco", preco);
        //adiciona o cjson no array cjson
        cJSON_AddItemToArray(arrayTrechos, trecho);

        strncpy(destinoAnterior, destino, sizeof(destinoAnterior) - 1);
        destinoAnterior[sizeof(destinoAnterior) - 1] = '\0';
        totalAdicionados++;

        printf("1- Adicionar mais um trecho a rota\n");
        printf("2- Finalizar e enviar a rota\n");
        printf("Escolha uma opcao: ");
        int escolha;
        scanf("%d", &escolha);
        if (escolha == 2) {
            sair = 1;
        } else if (escolha != 1) {
            printf("Digite uma opcao valida!\n");
        }
    }
    //criar um cjson final que contem o array de trechos da rota para a requisiçao
    cJSON *pedido = cJSON_CreateObject();
    cJSON_AddStringToObject(pedido, "classe", "Motorista");
    cJSON_AddStringToObject(pedido, "acao", "cadastrar_rota");
    cJSON_AddStringToObject(pedido, "nome", motorista->nome);
    cJSON_AddItemToObject(pedido, "trechos", arrayTrechos);
    //transforma em string
    char *mensagem = cJSON_PrintUnformatted(pedido);
    //envia a requisição para o servidor
    if (mensagem != NULL) {
        write(socketMotorista, mensagem, strlen(mensagem));
        free(mensagem);
    }
    cJSON_Delete(pedido);

    char buffer_mensagem[50] = {0};
    int bytes = read(socketMotorista, buffer_mensagem, sizeof(buffer_mensagem) - 1);

    if (bytes <= 0) {
        printf("ERRO: SERVIDOR OFFLINE\n");
        return;
    }

    if (bytes > 0) {
        buffer_mensagem[bytes] = '\0';
        if (strcmp(buffer_mensagem, "ROTA_CADASTRADA") == 0) {
            printf("Rota cadastrada com sucesso!\n");
        } else if (strcmp(buffer_mensagem, "ROTA_DESCONECTADA") == 0) {
            printf("Os trechos nao formam uma rota conectada.\n");
        } else if (strcmp(buffer_mensagem, "FALHA_CADASTRO_ROTA") == 0) {
            printf("Um ou mais trechos nao tem caminho possivel no mapa.\n");
        } else {
            printf("Resposta desconhecida do servidor: %s\n", buffer_mensagem);
        }
    }
}

//Conclusão da viagem de um trecho: o motorista assina markSegmentCompleted para cada itinerário reservado nele.
//O pagamento só sai quando TODOS os trechos do itinerário forem concluídos e o passageiro confirmar.
void concluirTrechoMotorista(int sock, Motorista *m) {
    if (!m->carteiraEthereumDisponivel) { printf("Carteira bloqueada.\n"); return; }
    if (listarTrechos(sock, m) <= 0) return;
    printf("Digite o ID do trecho que voce concluiu (ou -1 para voltar): ");
    int id; if (scanf("%d", &id) != 1 || id == -1) return;
    const char *tid = tidDoTrecho(id);
    if (!tid) { printf("Trecho sem registro no ledger.\n"); return; }
    cJSON *t = vjc_consultar(sock, "Motorista", "trecho", NULL, tid);
    cJSON *its = t ? cJSON_GetObjectItem(t, "itinerarios") : NULL, *r;
    int feitos = 0;
    cJSON_ArrayForEach(r, its) {
        const char *rid = cJSON_GetStringValue(r);
        cJSON *it = vjc_consultar(sock, "Motorista", "itinerario", NULL, rid);
        const char *st = it ? cJSON_GetStringValue(cJSON_GetObjectItem(it, "statusRegistro")) : NULL;
        if (st && strcmp(st, "RESERVADO") == 0) {
            int idx = -1, i = 0; cJSON *tr;
            cJSON_ArrayForEach(tr, cJSON_GetObjectItem(it, "trechos")) {
                const char *x = cJSON_GetStringValue(cJSON_GetObjectItem(tr, "trechoId"));
                if (x && strcasecmp(x, tid) == 0) { idx = i; if (cJSON_IsTrue(cJSON_GetObjectItem(tr, "concluidoPeloMotorista"))) idx = -2; }
                i++;
            }
            if (idx >= 0) {
                unsigned char rb[32]; vjabi_hex_para_bytes(rid, rb, 32);
                VjArg a[] = { vjarg_b32(rb), vjarg_u64((uint64_t)idx) };
                char *cd = vjabi_codificar("markSegmentCompleted(bytes32,uint256)", a, 2);
                cJSON *resp = NULL;
                int ok = vjc_enviar(sock, "Motorista", &m->carteiraEthereum, "escrow", cd, rid, "liberar", &resp);
                free(cd);
                if (ok) {
                    feitos++;
                    printf("Itinerario %.14s...: trecho concluido e registrado.%s\n", rid,
                           cJSON_IsTrue(cJSON_GetObjectItem(resp, "pagamentoLiberado")) ? " PAGAMENTO LIBERADO para todos os motoristas!" : " Aguardando os demais trechos/confirmacao do passageiro.");
                } else printf("Itinerario %.14s...: a rede recusou (ainda nao chegou a hora de partida?).\n", rid);
                cJSON_Delete(resp);
            }
        }
        cJSON_Delete(it);
    }
    if (!feitos) printf("Nenhum itinerario pendente de conclusao neste trecho.\n");
    cJSON_Delete(t);
}

void telaMenu(int socketMotorista, Motorista *motorista){
    char buffer_mensagem[18] = {0};
    int escolha = 0;
    int sair = 0;
    int enviou = 0;

    while(sair != 1){
        printf("====================================\n");
        printf("                MENU                \n");
        printf("====================================\n");
        printf(" 1- Cadastrar um Trecho\n");
        printf(" 2- Cadastrar Trechos\n");
        printf(" 3- Ver meus Trechos\n");
        printf(" 4- Cancelar Trecho\n");
        printf(" 5- Cadastrar Rota (varios trechos conectados)\n");
        printf(" 6- Concluir viagem de um Trecho (liberar pagamento)\n");
        printf(" 7- Ledger: saldo, reputacao, auditoria, avaliar\n");
        printf(" 8- Voltar\n");
        printf("====================================\n");
        printf("Escolha uma opcao: ");
        scanf("%d", &escolha);

        if (escolha == 1) {
            cadastrarTrecho(socketMotorista, motorista);
        } else if (escolha == 2) {
            cadastrarTrechos(socketMotorista, motorista);
        } else if (escolha == 3) {
            listarTrechos(socketMotorista, motorista);
        } else if (escolha == 4) {
            cancelarTrecho(socketMotorista, motorista);
        } else if (escolha == 5) {
            cadastrarRotaMotorista(socketMotorista, motorista);
        } else if (escolha == 6) {
            concluirTrechoMotorista(socketMotorista, motorista);
        } else if (escolha == 7) {
            vjc_menu_ledger(socketMotorista, "Motorista", &motorista->carteiraEthereum);
        } else if (escolha == 8) {
            sair = 1;
        } else {
            printf("Opcao invalida. Tente novamente.\n");
        }
    }
    limpar_carteira(&motorista->carteiraEthereum);
    motorista->carteiraEthereumDisponivel = 0;
    motorista->status = DESCONECTADO;
}

void telaLogin(int socketMotorista, Motorista *motorista) {
    char buffer_mensagem[1024] = {0};
    const char *tokens[] = {"NAO_AUTENTICADO", "DADOS_INVALIDOS"};

    int escolha = 0;
    int sair = 0;
    int enviou = 0;
    int c;

    while ((c = getchar()) != '\n' && c != EOF) {}

    while (!sair) {
        printf("====================================\n");
        printf("                Login               \n");
        printf("====================================\n");
        printf(" 1- Email: %s\n", motorista->email);
        printf(" 2- Senha: ********\n");
        printf(" 3- Enviar Login\n");
        printf(" 4- Voltar\n");
        printf("====================================\n");
        printf("Escolha uma opcao: ");

        if (scanf("%d", &escolha) != 1) {
            printf("Opcao invalida.\n");
            while ((c = getchar()) != '\n' && c != EOF) {}
            continue;
        }

        if (escolha == 1) {
            printf("Digite seu email: ");
            scanf(" %49[^\n]", motorista->email);
        } else if (escolha == 2) {
            printf("Digite sua senha: ");
            scanf(" %64[^\n]", motorista->senha);
        } else if (escolha == 3) {
            if (motorista->email[0] == '\0' || motorista->senha[0] == '\0') {
                printf("Preencha email e senha antes de enviar.\n");
                continue;
            }

            enviarCadastro(socketMotorista, motorista->nome,
                           motorista->email, motorista->senha, 1, NULL);
            enviou = 1;
            break;
        } else if (escolha == 4) {
            sair = 1;
        } else {
            printf("Opcao invalida. Tente novamente.\n");
        }
    }

    if (!enviou) return;

    ssize_t bytes = receberRespostaServidor(
        socketMotorista, buffer_mensagem, sizeof(buffer_mensagem),
        tokens, sizeof(tokens) / sizeof(tokens[0])
    );

    if (bytes <= 0) {
        printf("Erro ao receber resposta do servidor. Verifique a conexao.\n");
        return;
    }

    if (strcmp(buffer_mensagem, "NAO_AUTENTICADO") == 0) {
        printf("Email ou senha incorretos. Tente novamente.\n");
        telaLogin(socketMotorista, motorista);
        return;
    }

    if (strcmp(buffer_mensagem, "DADOS_INVALIDOS") == 0) {
        printf("Preencha todos os campos corretamente.\n");
        telaLogin(socketMotorista, motorista);
        return;
    }

    cJSON *respostaJSON = cJSON_Parse(buffer_mensagem);
    if (respostaJSON == NULL) {
        printf("Resposta JSON invalida do servidor: %s\n", buffer_mensagem);
        return;
    }

    const char *nome = cJSON_GetStringValue(
        cJSON_GetObjectItemCaseSensitive(respostaJSON, "nome")
    );
    const char *enderecoRecebido = cJSON_GetStringValue(
        cJSON_GetObjectItemCaseSensitive(respostaJSON, "enderecoEthereum")
    );

    char enderecoEthereum[43] = {0};

    if (nome == NULL) {
        printf("Resposta de login nao contem o nome do motorista.\n");
        cJSON_Delete(respostaJSON);
        return;
    }

    if (enderecoRecebido != NULL &&
        strlen(enderecoRecebido) < sizeof(enderecoEthereum)) {
        strcpy(enderecoEthereum, enderecoRecebido);
    }

    strncpy(motorista->nome, nome, sizeof(motorista->nome) - 1);
    motorista->nome[sizeof(motorista->nome) - 1] = '\0';

    cJSON_Delete(respostaJSON);

    printf("Login realizado com sucesso!\n");
    motorista->status = AUTENTICADO;

    motorista->carteiraEthereumDisponivel = desbloquearCarteiraLocal(
        "motorista", motorista->email, enderecoEthereum,
        &motorista->carteiraEthereum
    );

    telaMenu(socketMotorista, motorista);
}

void telaCadastro(int socketMotorista, Motorista *motorista) {
    int escolha = 0;
    int sair = 0;
    int enviou = 0;
    int c;

    char buffer_mensagem[128] = {0};
    const char *tokens[] = {
        "EMAIL_JA_CADASTRADO",
        "CADASTRO_REALIZADO",
        "CARTEIRA_JA_VINCULADA",
        "DADOS_INVALIDOS"
    };

    while (!sair) {
        printf("====================================\n");
        printf("              Cadastro              \n");
        printf("====================================\n");
        printf(" 1- Nome: %s\n", motorista->nome);
        printf(" 2- Email: %s\n", motorista->email);
        printf(" 3- Senha: ********\n");
        printf(" 4- Enviar Cadastro\n");
        printf(" 5- Voltar\n");
        printf("====================================\n");
        printf("Escolha uma opcao: ");

        if (scanf("%d", &escolha) != 1) {
            printf("Opcao invalida.\n");
            while ((c = getchar()) != '\n' && c != EOF) {}
            continue;
        }

        if (escolha == 1) {
            printf("Digite seu nome: ");
            scanf(" %49[^\n]", motorista->nome);
        } else if (escolha == 2) {
            printf("Digite seu email: ");
            scanf(" %49[^\n]", motorista->email);
        } else if (escolha == 3) {
            printf("Digite sua senha: ");
            scanf(" %64[^\n]", motorista->senha);
        } else if (escolha == 4) {
            if (motorista->nome[0] == '\0' ||
                motorista->email[0] == '\0' ||
                motorista->senha[0] == '\0') {
                printf("Preencha nome, email e senha antes de enviar.\n");
                continue;
            }

            char caminhoCarteira[512] = {0};
            if (!prepararCarteiraCadastro(
                    "motorista", motorista->email,
                    &motorista->carteiraEthereum,
                    caminhoCarteira, sizeof(caminhoCarteira))) {
                continue;
            }

            enviarCadastro(socketMotorista, motorista->nome,
                           motorista->email, motorista->senha, 2,
                           motorista->carteiraEthereum.endereco);
            enviou = 1;
            break;
        } else if (escolha == 5) {
            sair = 1;
        } else {
            printf("Opcao invalida. Tente novamente.\n");
        }
    }

    if (!enviou) return;

    ssize_t bytes = receberRespostaServidor(
        socketMotorista, buffer_mensagem, sizeof(buffer_mensagem),
        tokens, sizeof(tokens) / sizeof(tokens[0])
    );

    if (bytes <= 0) {
        printf("Erro ao receber resposta do servidor. A carteira local foi preservada.\n");
        return;
    }

    if (strcmp(buffer_mensagem, "CADASTRO_REALIZADO") == 0) {
        printf("Cadastro realizado com sucesso!\n");
        printf("Carteira Ethereum vinculada: %s\n",
               motorista->carteiraEthereum.endereco);

        motorista->carteiraEthereumDisponivel = 1;
        motorista->status = AUTENTICADO;
        telaMenu(socketMotorista, motorista);
        return;
    }

    if (strcmp(buffer_mensagem, "EMAIL_JA_CADASTRADO") == 0 ||
        strcmp(buffer_mensagem, "CARTEIRA_JA_VINCULADA") == 0 ||
        strcmp(buffer_mensagem, "DADOS_INVALIDOS") == 0) {

        char caminhoCarteira[512];
        if (carteira_caminho_local("motorista", motorista->email,
                                   caminhoCarteira, sizeof(caminhoCarteira))) {
            unlink(caminhoCarteira);
        }

        limpar_carteira(&motorista->carteiraEthereum);
        motorista->carteiraEthereumDisponivel = 0;

        if (strcmp(buffer_mensagem, "EMAIL_JA_CADASTRADO") == 0) {
            printf("Email ja cadastrado. Tente novamente.\n");
        } else if (strcmp(buffer_mensagem, "CARTEIRA_JA_VINCULADA") == 0) {
            printf("Esta carteira ja esta vinculada a outra conta.\n");
        } else {
            printf("Dados invalidos. Confira as informacoes e tente novamente.\n");
        }

        telaCadastro(socketMotorista, motorista);
        return;
    }

    printf("Resposta desconhecida do servidor: %s\n", buffer_mensagem);
}

void telaInicial(int socketMotorista, Motorista *motorista){
    int sair = 0;
    while (!sair) {
        int opcao = 0;
        printf("====================================\n");
        printf("     Sistema de Login motorista     \n");
        printf("====================================\n");
        printf("| 1- LOGIN                         |\n");
        printf("| 2- CADASTRAR                     |\n");
        printf("| 3- SAIR                          |\n");
        printf("====================================\n");
        printf("Escolha uma opcao: ");
        scanf("%d", &opcao);

        switch (opcao) {
            case 1:
                telaLogin(socketMotorista, motorista);
                break;
            case 2:
                telaCadastro(socketMotorista, motorista);
                break;
            case 3:
                printf("Saindo...\n");
                send(socketMotorista, "DESCONECTADO", 13, 0);
                motorista->status = DESCONECTADO;
                sair = 1;
                break;
            default:
                printf("Opcao invalida. Tente novamente.\n");
                break;
        }
    }
}

int main(){
    //signal para o programa não encerrar caso o servidor feche a conexão
    signal(SIGPIPE, SIG_IGN);
    int socketMotorista;
    struct sockaddr_in endereco_servidor;
    Motorista *motorista = calloc(1, sizeof(Motorista));
    //cria o socket do motorista
    if ((socketMotorista = socket(AF_INET, SOCK_STREAM, 0)) < 0){
        perror("Socket nao criado");
        free(motorista);
        exit(EXIT_FAILURE);
    }
    //relaciona o endereço
    memset(&endereco_servidor, 0, sizeof(endereco_servidor));
    endereco_servidor.sin_family = AF_INET;
    endereco_servidor.sin_port = htons(PORT);

    char ip_servidor[100];
    
    printf("Digite o IP do servidor: ");
    scanf("%99s", ip_servidor);

    struct hostent *host = gethostbyname(ip_servidor);
    if (host == NULL) {
        perror("Erro ao resolver nome do host");
        free(motorista);
        close(socketMotorista);
        exit(EXIT_FAILURE);
    }

    memcpy(&endereco_servidor.sin_addr, host->h_addr_list[0], host->h_length);
    //conecta ao servidor
    int status = connect(socketMotorista, (struct sockaddr*)&endereco_servidor, sizeof(endereco_servidor));

    if (status < 0){
        perror("conexao com o servidor nao estabelecida");
        free(motorista);
        close(socketMotorista);
        exit(EXIT_FAILURE);
    }

    telaInicial(socketMotorista, motorista);

    limpar_carteira(&motorista->carteiraEthereum);
    free(motorista);
    close(socketMotorista);
    return 0;
}