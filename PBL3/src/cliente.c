#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <fcntl.h>
#include "cJSON.h"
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
#include <openssl/rand.h>

#define PORT 65432
#define LIMITE_RESPOSTA (16u * 1024u * 1024u)   //teto de segurança para uma resposta (16 MiB)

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

//Lê UMA resposta do servidor com um buffer que cresce por realloc (dobra de tamanho quando enche), sem tamanho máximo
//fixo: a lista de caronas de 3 empresas pode passar de qualquer buffer estático e chega dividida em vários pacotes TCP.
//  - resposta JSON ('{' ou '[')  : lê até o JSON ficar completo e o devolve parseado em *json
//  - qualquer outra coisa        : é mensagem de erro em texto (ASSENTO_INDISPONIVEL, NAO_AUTENTICADO...); devolvida
//                                  em *texto sem parse (senão o read ficaria esperando um JSON que nunca vem)
//*texto sempre recebe uma string alocada (o chamador faz free); *json é NULL quando a resposta não é JSON.
//Retorno:  1 = JSON completo | 0 = texto de erro | -1 = servidor offline | -2 = sem memória / resposta grande demais
static int lerResposta(int socketCliente, char **texto, cJSON **json) {
    size_t capacidade = 4096, total = 0;
    char *buf = malloc(capacidade);
    *texto = NULL;
    *json = NULL;
    if (buf == NULL) return -2;
    buf[0] = '\0';

    while (1) {
        if (total + 1 >= capacidade) {                         //buffer cheio: dobra com realloc
            if (capacidade >= LIMITE_RESPOSTA) { free(buf); return -2; }
            char *novo = realloc(buf, capacidade * 2);
            if (novo == NULL) { free(buf); return -2; }        //em falha o bloco original continua válido: libera aqui
            buf = novo;
            capacidade *= 2;
        }

        ssize_t bytes = read(socketCliente, buf + total, capacidade - 1 - total);
        if (bytes <= 0) { free(buf); return -1; }              //servidor caiu ou fechou a conexão
        total += (size_t)bytes;
        buf[total] = '\0';

        size_t ini = 0;
        while (buf[ini] == ' ' || buf[ini] == '\n' || buf[ini] == '\r' || buf[ini] == '\t') ini++;
        if (buf[ini] != '{' && buf[ini] != '[') {              //não é JSON: mensagem de erro em texto
            *texto = buf;
            return 0;
        }

        //só tenta o parse quando o texto termina com '}' ou ']' (evita reparsear a cada pedaço parcial)
        size_t fim = total;
        while (fim > ini && (buf[fim - 1] == ' ' || buf[fim - 1] == '\n' || buf[fim - 1] == '\r' || buf[fim - 1] == '\t')) fim--;
        if (fim > ini && (buf[fim - 1] == '}' || buf[fim - 1] == ']')) {
            cJSON *obj = cJSON_Parse(buf);
            if (obj != NULL) {
                *json = obj;
                *texto = buf;
                return 1;
            }
        }
    }
}

//Função para enviar a requisição de cadastrar
void enviarCadastro(int socketCliente, char *nome, char *email, char *senha, int escolha, const char *enderecoEthereum){
    cJSON *enviar_dados = cJSON_CreateObject();
    //Cria o pacote cJSON para a requisição
    cJSON_AddStringToObject(enviar_dados, "classe", "Cliente");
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
    //transforma o cJSON em string
    char *mensagem = cJSON_PrintUnformatted(enviar_dados);
    //envia a string para o servidor
    if (mensagem != NULL) {
        write(socketCliente, mensagem, strlen(mensagem));
        free(mensagem);
    }
    cJSON_Delete(enviar_dados);
}

//Envia o itinerário completo para o servidor (ação "confirmar_itinerario") e mostra o resultado.
//O servidor reserva TODOS os trechos ou NENHUM: se algum trecho não tiver mais assento, nada é reservado.
//'rota' é um array de {idTrecho, origem, destino} e não é consumido (a função usa uma cópia). Devolve 1 se confirmado.
//---------------------------------------------------------------- blockchain (lado do passageiro)
//cache dos trechos mostrados na busca: o passageiro precisa do id público (on-chain) e do preço para assinar a reserva
static struct { int id; char tid[67]; char preco[24]; } cacheTrechos[256];
static int nCacheTrechos = 0;

static void memorizarTrecho(cJSON *item) {
    int id = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(item, "id"));
    const char *tid = cJSON_GetStringValue(cJSON_GetObjectItem(item, "trechoIdChain"));
    double preco = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "preco"));
    int k = -1;
    for (int i = 0; i < nCacheTrechos; i++) if (cacheTrechos[i].id == id) k = i;
    if (k < 0) { if (nCacheTrechos >= 256) nCacheTrechos = 0; k = nCacheTrechos++; }
    cacheTrechos[k].id = id;
    snprintf(cacheTrechos[k].tid, sizeof(cacheTrechos[k].tid), "%s", tid ? tid : "");
    snprintf(cacheTrechos[k].preco, sizeof(cacheTrechos[k].preco), "%.2f", preco);
    cJSON *rep = cJSON_GetObjectItem(item, "reputacao");
    if (rep) {   //nota pública do motorista, lida do ledger (não da empresa)
        cJSON *m = cJSON_GetObjectItem(rep, "media");
        if (cJSON_IsNumber(m)) printf("Reputacao do motorista: %.2f/5 (%d aval.) | ausencias: %d | cancel. tardios: %d | denuncias: %d\n", m->valuedouble,
            (int)cJSON_GetNumberValue(cJSON_GetObjectItem(rep, "avaliacoes")), (int)cJSON_GetNumberValue(cJSON_GetObjectItem(rep, "ausenciasEmbarque")),
            (int)cJSON_GetNumberValue(cJSON_GetObjectItem(rep, "cancelamentosTardios")), (int)cJSON_GetNumberValue(cJSON_GetObjectItem(rep, "denuncias")));
        else printf("Reputacao do motorista: SEM AVALIACOES | ausencias: %d | cancel. tardios: %d | denuncias: %d\n",
            (int)cJSON_GetNumberValue(cJSON_GetObjectItem(rep, "ausenciasEmbarque")), (int)cJSON_GetNumberValue(cJSON_GetObjectItem(rep, "cancelamentosTardios")),
            (int)cJSON_GetNumberValue(cJSON_GetObjectItem(rep, "denuncias")));
    }
}
static const char *tidCache(int id) { for (int i = 0; i < nCacheTrechos; i++) if (cacheTrechos[i].id == id && cacheTrechos[i].tid[0]) return cacheTrechos[i].tid; return NULL; }
static const char *precoCache(int id) { for (int i = 0; i < nCacheTrechos; i++) if (cacheTrechos[i].id == id) return cacheTrechos[i].preco; return NULL; }

//reservationId das caronas listadas (id local -> id on-chain do itinerário)
static struct { int id; char rid[67]; } cacheReservas[256];
static int nCacheReservas = 0;
static void memorizarReserva(cJSON *item) {
    const char *rid = cJSON_GetStringValue(cJSON_GetObjectItem(item, "reservationId"));
    int id = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(item, "id"));
    if (!rid) return;
    if (nCacheReservas >= 256) nCacheReservas = 0;
    cacheReservas[nCacheReservas].id = id;
    snprintf(cacheReservas[nCacheReservas].rid, 67, "%s", rid);
    nCacheReservas++;
    printf("Itinerario no ledger: %s\n", rid);
}
static const char *ridCache(int id) { for (int i = nCacheReservas - 1; i >= 0; i--) if (cacheReservas[i].id == id) return cacheReservas[i].rid; return NULL; }

static void somar_wei(unsigned char acc[32], const unsigned char v[32]) {
    unsigned c = 0;
    for (int i = 31; i >= 0; i--) { unsigned t = acc[i] + v[i] + c; acc[i] = (unsigned char)t; c = t >> 8; }
}

//Passageiro: aprova o escrow e ASSINA a reserva (reserveItinerary). Retorna 1 e preenche 'bc' (objeto "blockchain" do pedido).
static int prepararReservaChain(int sock, Cliente *cliente, cJSON *rota, cJSON *pedido) {
    VjParams p;
    if (!cliente->carteiraEthereumDisponivel) return -1;                       //sem carteira: deixa o servidor responder
    if (!vjc_parametros(sock, "Cliente", &cliente->carteiraEthereum, &p)) return -1;
    if (!p.ativo) return 1;                                                    //blockchain desligada neste servidor
    int n = cJSON_GetArraySize(rota);
    unsigned char ids[16][32], total[32] = {0}, wei[32];
    if (n < 1 || n > 16) return 0;
    for (int i = 0; i < n; i++) {
        int id = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(cJSON_GetArrayItem(rota, i), "idTrecho"));
        const char *tid = tidCache(id), *pr = precoCache(id);
        if (!tid || !pr || vjabi_hex_para_bytes(tid, ids[i], 32) != 32 || !vjabi_decimal_para_wei(pr, wei)) {
            printf("Trecho %d sem registro no ledger ou fora da ultima busca. Faca a busca novamente.\n", id);
            return 0;
        }
        somar_wei(total, wei);
    }
    unsigned char rid[32];
    if (RAND_bytes(rid, 32) != 1) return 0;
    char ridHex[67]; vjabi_bytes_para_hex(rid, 32, ridHex, sizeof(ridHex));
    char totalDec[64]; vjabi_wei_para_decimal(total, totalDec, sizeof(totalDec));

    //1) approve: autoriza o escrow a bloquear SOMENTE o total do itinerario
    VjArg ap[] = { vjarg_addr(p.escrow), vjarg_u256(total) };
    char *cdA = vjabi_codificar("approve(address,uint256)", ap, 2);
    cJSON *resp = NULL;
    int ok = cdA && vjc_enviar(sock, "Cliente", &cliente->carteiraEthereum, "token", cdA, NULL, NULL, &resp);
    free(cdA); cJSON_Delete(resp);
    if (!ok) { printf("A rede recusou a autorizacao de pagamento (approve).\n"); return 0; }

    //2) reserveItinerary assinado (nonce seguinte); o servidor so o envia depois que os assentos forem reservados (2PC)
    if (!vjc_parametros(sock, "Cliente", &cliente->carteiraEthereum, &p)) return 0;
    VjArg rv[] = { vjarg_b32(rid), vjarg_b32_array((const unsigned char (*)[32])ids, (size_t)n) };
    char *cdR = vjabi_codificar("reserveItinerary(bytes32,bytes32[])", rv, 2);
    char *raw = cdR ? vjc_assinar_chamada(&cliente->carteiraEthereum, &p, p.escrow, cdR) : NULL;
    free(cdR);
    if (!raw) return 0;
    cJSON *bc = cJSON_AddObjectToObject(pedido, "blockchain");
    cJSON_AddStringToObject(bc, "reservationId", ridHex);
    cJSON_AddStringToObject(bc, "passenger", cliente->carteiraEthereum.endereco);
    cJSON_AddStringToObject(bc, "rawTransaction", raw);
    free(raw);
    printf("Pagamento de %s VJT sera BLOQUEADO no contrato (escrow) e so sai para os motoristas apos a viagem.\n", totalDec);
    return 1;
}

//Passageiro: confirma a conclusão da viagem (assinada). Quando todos os motoristas já confirmaram, o pagamento é liberado.
static void concluirViagemCliente(int sock, Cliente *cliente) {
    if (!cliente->carteiraEthereumDisponivel) { printf("Carteira bloqueada.\n"); return; }
    cJSON *l = vjc_consultar(sock, "Cliente", "itinerarios_passageiro", cliente->carteiraEthereum.endereco, NULL);
    cJSON *ids = l ? cJSON_GetObjectItem(l, "itinerarios") : NULL, *r;
    char pend[16][67]; int np = 0;
    cJSON_ArrayForEach(r, ids) {
        const char *rid = cJSON_GetStringValue(r);
        cJSON *it = vjc_consultar(sock, "Cliente", "itinerario", NULL, rid);
        cJSON *esc = it ? cJSON_GetObjectItem(it, "escrow") : NULL;
        const char *st = esc ? cJSON_GetStringValue(cJSON_GetObjectItem(esc, "status")) : NULL;
        if (st && strcmp(st, "BLOQUEADO") == 0 && np < 16 && !cJSON_IsTrue(cJSON_GetObjectItem(esc, "passageiroConfirmou"))) {
            snprintf(pend[np], 67, "%s", rid);
            printf("[%d] ", np + 1); np++;
            vjc_mostrar_itinerario(it);
        }
        cJSON_Delete(it);
    }
    cJSON_Delete(l);
    if (np == 0) { printf("Nenhum itinerario aguardando a sua confirmacao.\n"); return; }
    printf("Qual itinerario voce CONCLUIU? (numero, 0 para voltar): ");
    int k; if (scanf("%d", &k) != 1 || k < 1 || k > np) return;
    char *cd = vjc_cd_id("confirmPassengerCompletion(bytes32)", pend[k - 1]);
    cJSON *resp = NULL;
    int ok = cd && vjc_enviar(sock, "Cliente", &cliente->carteiraEthereum, "escrow", cd, pend[k - 1], "liberar", &resp);
    free(cd);
    if (ok) {
        printf("Conclusao confirmada no ledger.\n");
        if (cJSON_IsTrue(cJSON_GetObjectItem(resp, "pagamentoLiberado"))) printf("PAGAMENTO LIBERADO: todos os motoristas do itinerario foram pagos na mesma transacao.\n");
        else printf("Aguardando os motoristas confirmarem seus trechos; o pagamento sera liberado quando todos confirmarem.\n");
        printf("Agora voce pode avaliar os motoristas (menu Ledger/Reputacao).\n");
    } else printf("A rede recusou (ainda nao chegou a hora da partida, ou o itinerario nao e seu).\n");
    cJSON_Delete(resp);
}

int confirmarItinerario(int socketCliente, Cliente *cliente, const char *origemRota, const char *destinoRota, cJSON *rota) {
    cJSON *pedido = cJSON_CreateObject();
    cJSON_AddStringToObject(pedido, "classe", "Cliente");
    cJSON_AddStringToObject(pedido, "acao", "confirmar_itinerario");
    cJSON_AddStringToObject(pedido, "emailCliente", cliente->email);
    cJSON_AddStringToObject(pedido, "nomeCliente", cliente->nome);
    cJSON_AddStringToObject(pedido, "origemRota", origemRota);
    cJSON_AddStringToObject(pedido, "destinoRota", destinoRota);
    cJSON_AddItemToObject(pedido, "rota", cJSON_Duplicate(rota, 1));
    if (prepararReservaChain(socketCliente, cliente, rota, pedido) == 0) {
        cJSON_Delete(pedido);
        printf("Reserva nao realizada. Nenhum valor foi bloqueado alem de uma autorizacao (approve) que voce pode ignorar.\n");
        return 0;
    }
    char *mensagem = cJSON_PrintUnformatted(pedido);
    if (mensagem != NULL) { write(socketCliente, mensagem, strlen(mensagem)); free(mensagem); }
    cJSON_Delete(pedido);

    //a confirmação chega como JSON ({"status":"ITINERARIO_CONFIRMADO",...}); os erros chegam como texto simples
    char *buffer_mensagem = NULL;
    cJSON *resposta = NULL;
    int rc = lerResposta(socketCliente, &buffer_mensagem, &resposta);
    if (rc == -1) {
        printf("ERRO: O SERVIDOR ESTA OFFLINE\n");
        return 0;
    }
    if (rc == -2) {
        printf("ERRO: resposta do servidor invalida ou memoria insuficiente\n");
        return 0;
    }

    int confirmado = 0;
    if (resposta != NULL) {
        char *status = cJSON_GetStringValue(cJSON_GetObjectItem(resposta, "status"));
        if (status != NULL && strcmp(status, "ITINERARIO_CONFIRMADO") == 0) {
            int idItinerario = cJSON_GetNumberValue(cJSON_GetObjectItem(resposta, "idItinerario"));
            printf("Itinerario %d confirmado com sucesso! Todos os trechos foram reservados.\n", idItinerario);
            confirmado = 1;
        } else {
            printf("Resposta desconhecida do servidor: %s\n", buffer_mensagem);
        }
        cJSON_Delete(resposta);
    } else if (strcmp(buffer_mensagem, "ASSENTO_INDISPONIVEL") == 0) {
        printf("Um dos trechos ficou sem assento disponivel. Nenhuma reserva foi feita.\n");
    } else if (strcmp(buffer_mensagem, "TRECHO_NAO_ENCONTRADO") == 0) {
        printf("Um dos trechos nao existe mais (cancelado pelo motorista) ou os dados nao conferem. Nenhuma reserva foi feita.\n");
    } else if (strcmp(buffer_mensagem, "RESERVA_DUPLICADA") == 0) {
        printf("Voce ja possui reserva em um dos trechos do itinerario. Nenhuma reserva foi feita.\n");
    } else if (strcmp(buffer_mensagem, "ITINERARIO_INVALIDO") == 0) {
        printf("Itinerario invalido (trechos nao formam um caminho continuo da origem ao destino).\n");
    } else if (strcmp(buffer_mensagem, "FALHA_ITINERARIO") == 0) {
        printf("O servidor nao conseguiu registrar o itinerario. Nenhuma reserva foi feita. Tente novamente.\n");
    } else if (strcmp(buffer_mensagem, "EMPRESA_INDISPONIVEL") == 0) {
        //consórcio: alguma empresa dona de um dos trechos está fora do ar (ou não respondeu a tempo)
        printf("Uma das empresas do itinerario esta fora do ar no momento. Nenhuma reserva foi feita. Tente novamente em instantes.\n");
    } else {
        printf("Resposta desconhecida do servidor: %s\n", buffer_mensagem);
    }
    free(buffer_mensagem);
    return confirmado;
}

//Função para o cliente montar a rota (vários trechos, de motoristas diferentes) até a cidade destino.
//Os trechos são escolhidos apenas localmente: NADA é reservado até o itinerário completo ser confirmado no final.
void criarRota(int socketCliente, Cliente *cliente, char *origem, char *destino, char *data, char *hora) {
    cJSON *rota = cJSON_CreateArray();
    int servidorOffline = 0;
    if (rota == NULL) { printf("Erro ao criar objeto JSON\n"); return; }

    char origemAtual[50];
    strncpy(origemAtual, origem, sizeof(origemAtual) - 1);
    origemAtual[sizeof(origemAtual) - 1] = '\0';

    int sair = 0;
    while (!sair) {
        //Cria o pacote cJSON para a requisição
        cJSON *pedido = cJSON_CreateObject();
        cJSON_AddStringToObject(pedido, "classe", "Cliente");
        cJSON_AddStringToObject(pedido, "acao", "buscar_trechos_partida");
        cJSON_AddStringToObject(pedido, "origem", origemAtual);
        char *mensagem = cJSON_PrintUnformatted(pedido);
        //enviar a requisição para o servidor
        if (mensagem != NULL) { write(socketCliente, mensagem, strlen(mensagem)); free(mensagem); }
        cJSON_Delete(pedido);

        cJSON *arrayResposta = NULL;
        char *textoResposta = NULL;
        int rc = lerResposta(socketCliente, &textoResposta, &arrayResposta);   //buffer dinâmico (realloc)
        free(textoResposta);
        if (rc == -1) servidorOffline = 1;
        if (rc != 1 || !cJSON_IsArray(arrayResposta)) {                          //texto de erro, memória ou não é array
            cJSON_Delete(arrayResposta);
            arrayResposta = NULL;
        }
        if (servidorOffline) {
            printf("O SERVIDOR ESTA OFFLINE\n");
            printf("Itinerario nao concluido!\n");
            cJSON_Delete(arrayResposta);
            cJSON_Delete(rota);
            return;
        }
        if (arrayResposta == NULL) { printf("Erro ao obter lista de trechos.\n"); cJSON_Delete(rota); return; }

        int n = cJSON_GetArraySize(arrayResposta);
        if (n == 0) {
            printf("NENHUMA CARONA ENCONTRADA PARTINDO DE %s\n", origemAtual);
            printf("Itinerario nao concluido! Nenhuma reserva foi feita.\n");
            cJSON_Delete(arrayResposta);
            cJSON_Delete(rota);
            return;
        }
        printf("=============================================\n");
        printf("CARONAS DISPONIVEIS PARTINDO DE %s\n", origemAtual);
        printf("=============================================\n");
        //lista as possiveis caronas
        for (int i = 0; i < n; i++) {
            cJSON *item = cJSON_GetArrayItem(arrayResposta, i);
            int id = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "id"));
            char *cOrigem = cJSON_GetStringValue(cJSON_GetObjectItem(item, "origem"));
            char *cDestino = cJSON_GetStringValue(cJSON_GetObjectItem(item, "destino"));
            int capacidade = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "capacidade"));
            char *dItem = cJSON_GetStringValue(cJSON_GetObjectItem(item, "data"));
            char *hItem = cJSON_GetStringValue(cJSON_GetObjectItem(item, "hora"));
            char *nomeMotorista = cJSON_GetStringValue(cJSON_GetObjectItem(item, "nomeMotorista"));
            float preco = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "preco"));
            printf("=============================================\n");
            printf("ID: %d | Motorista: %s\n", id, nomeMotorista);
            printf("Origem: %s -> Destino: %s\n", cOrigem, cDestino);
            printf("Data: %s Hora: %s Capacidade: %d Preco: %.2f\n", dItem, hItem, capacidade, preco);
            memorizarTrecho(item);
        }
        printf("=============================================\n");

        printf("Digite o ID do trecho para adicionar a rota (ou -1 para cancelar): ");
        int idSelecionado;
        scanf("%d", &idSelecionado);
        if (idSelecionado == -1) {
            printf("Itinerario cancelado. Nenhuma reserva foi feita.\n");
            cJSON_Delete(arrayResposta);
            cJSON_Delete(rota);
            return;
        }

        //procura o trecho escolhido na lista recebida (origem e destino vêm do próprio servidor)
        cJSON *escolhido = NULL;
        for (int i = 0; i < n && escolhido == NULL; i++) {
            cJSON *item = cJSON_GetArrayItem(arrayResposta, i);
            if ((int)cJSON_GetNumberValue(cJSON_GetObjectItem(item, "id")) == idSelecionado) escolhido = item;
        }
        if (escolhido == NULL) {
            printf("ID invalido. Escolha um dos IDs listados.\n");
            cJSON_Delete(arrayResposta);
            continue;
        }

        //não deixa repetir um trecho que já está na rota (o servidor recusaria o itinerário inteiro)
        int repetido = 0;
        int qtdRota = cJSON_GetArraySize(rota);
        for (int i = 0; i < qtdRota; i++) {
            if ((int)cJSON_GetNumberValue(cJSON_GetObjectItem(cJSON_GetArrayItem(rota, i), "idTrecho")) == idSelecionado) repetido = 1;
        }
        if (repetido) {
            printf("Esse trecho ja esta na sua rota. Escolha outro.\n");
            cJSON_Delete(arrayResposta);
            continue;
        }

        char *trechoOrigem = cJSON_GetStringValue(cJSON_GetObjectItem(escolhido, "origem"));
        char *trechoDestino = cJSON_GetStringValue(cJSON_GetObjectItem(escolhido, "destino"));
        if (trechoOrigem == NULL || trechoDestino == NULL) {
            printf("Trecho com dados incompletos. Escolha outro.\n");
            cJSON_Delete(arrayResposta);
            continue;
        }

        cJSON *itemRota = cJSON_CreateObject();
        cJSON_AddNumberToObject(itemRota, "idTrecho", idSelecionado);
        cJSON_AddStringToObject(itemRota, "origem", trechoOrigem);
        cJSON_AddStringToObject(itemRota, "destino", trechoDestino);
        cJSON_AddItemToArray(rota, itemRota);

        strncpy(origemAtual, trechoDestino, sizeof(origemAtual) - 1);
        origemAtual[sizeof(origemAtual) - 1] = '\0';
        cJSON_Delete(arrayResposta);

        if (strcmp(origemAtual, destino) == 0) {
            printf("Voce chegou ao destino final! Confirmando o itinerario...\n");
            sair = 1;
        } else {
            printf("Trecho adicionado (ainda nao reservado)! Continuando de %s...\n", origemAtual);
        }
    }

    //envia o itinerário completo: o servidor reserva todos os trechos de uma vez ou nenhum
    confirmarItinerario(socketCliente, cliente, origem, destino, rota);
    cJSON_Delete(rota);
}

//função para buscar as caronas disponiveis 
void buscarCarona(int socketCliente, Cliente *cliente) {
    char origem[50], destino[50];
    char data[11], hora[6];
    int servidorOffline = 0;

    printf("Digite a origem da carona: ");
    scanf(" %49[^\n]", origem);
    printf("Digite o destino da carona: ");
    scanf(" %49[^\n]", destino);
    printf("Digite a data da carona ou digite (dd/mm/aaaa) para qualquer data: ");
    scanf(" %10[^\n]", data);
    printf("Digite a hora da carona: ");
    scanf(" %5[^\n]", hora);

    cJSON *carona = cJSON_CreateObject();
    cJSON_AddStringToObject(carona, "classe", "Cliente");
    cJSON_AddStringToObject(carona, "acao", "buscar_carona");
    cJSON_AddStringToObject(carona, "origem", origem);
    cJSON_AddStringToObject(carona, "destino", destino);
    cJSON_AddStringToObject(carona, "data", data);
    cJSON_AddStringToObject(carona, "hora", hora);

    char *mensagem = cJSON_PrintUnformatted(carona);
    if (mensagem != NULL) {
        write(socketCliente, mensagem, strlen(mensagem));
        free(mensagem);
    }
    cJSON_Delete(carona);

    cJSON *arrayResposta = NULL;
    char *textoResposta = NULL;
    int rc = lerResposta(socketCliente, &textoResposta, &arrayResposta);   //buffer dinâmico (realloc)
    free(textoResposta);
    if (rc == -1) servidorOffline = 1;
    if (rc != 1 || !cJSON_IsArray(arrayResposta)) {                          //texto de erro, memória ou não é array
        cJSON_Delete(arrayResposta);
        arrayResposta = NULL;
    }

    if (servidorOffline) {
        printf("O SERVIDOR ESTA OFFLINE\n");
        cJSON_Delete(arrayResposta);
        return;
    }
    if (arrayResposta == NULL) {
        printf("Erro ao obter lista de trechos.\n");
        return;
    }

    int n = cJSON_GetArraySize(arrayResposta);
    if (n == 0) {
        printf("CARONAS DIRETAS NAO ENCONTRADAS\n");
        int sair = 0;
        while(!sair){
            printf("================================================\n");
            printf("DESEJA CRIAR UMA ROTA COM MOTORISTAS DIFERENTES?\n");
            printf("================================================\n");
            printf(" 1- SIM\n");
            printf(" 2- NAO\n");
            printf("====================================\n");
            printf("Escolha uma opcao: ");
            int escolha;
            scanf("%d", &escolha);
            if (escolha == 1) {
                criarRota(socketCliente, cliente, origem, destino, data, hora);
                sair = 1;
            } else if (escolha == 2) {
                sair = 1;
            } else {
                printf("Opcao invalida. Tente novamente.\n");
            }
        }
        return;
    }
    printf("====================================\n");
    printf("         Caronas encontradas        \n");
    printf("====================================\n");

    for (int i = 0; i < n; i++) {
        cJSON *item = cJSON_GetArrayItem(arrayResposta, i);
        int id = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "id"));
        char *cidadeOrigem = cJSON_GetStringValue(cJSON_GetObjectItem(item, "origem"));
        char *cidadeDestino = cJSON_GetStringValue(cJSON_GetObjectItem(item, "destino"));
        int capacidade = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "capacidade"));
        char *data = cJSON_GetStringValue(cJSON_GetObjectItem(item, "data"));
        char *hora = cJSON_GetStringValue(cJSON_GetObjectItem(item, "hora"));
        char *nomeMotorista = cJSON_GetStringValue(cJSON_GetObjectItem(item, "nomeMotorista"));
        float preco = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "preco"));
        printf("====================================\n");
        printf("ID: %d\n", id);
        printf("Motorista: %s\n", nomeMotorista);
        printf("Origem: %s\n", cidadeOrigem);
        printf("Destino: %s\n", cidadeDestino);
        printf("Data: %s\n", data);
        printf("Hora: %s\n", hora);
        printf("Capacidade: %d\n", capacidade);
        printf("Preco: %.2f\n", preco);
        memorizarTrecho(item);
    }
    printf("====================================\n");
    cJSON_Delete(arrayResposta);

    printf("Selecione a carona desejada pelo ID (ou -1 para voltar): \n");
    int idSelecionado;
    scanf("%d", &idSelecionado);
    if (idSelecionado == -1) return;

    //a carona direta é um itinerário de um único trecho: usa o mesmo fluxo atômico e fica registrada em Itinerarios/
    cJSON *rotaDireta = cJSON_CreateArray();
    cJSON *itemDireto = cJSON_CreateObject();
    cJSON_AddNumberToObject(itemDireto, "idTrecho", idSelecionado);
    cJSON_AddStringToObject(itemDireto, "origem", origem);
    cJSON_AddStringToObject(itemDireto, "destino", destino);
    cJSON_AddItemToArray(rotaDireta, itemDireto);
    confirmarItinerario(socketCliente, cliente, origem, destino, rotaDireta);
    cJSON_Delete(rotaDireta);
}

//função para mostrar as caronas que o cliente reservou
void ver_caronas(int socketCliente, Cliente *cliente){
    int servidorOffline = 0;

    cJSON *enviar_dados = cJSON_CreateObject();
    cJSON_AddStringToObject(enviar_dados, "classe", "Cliente");
    cJSON_AddStringToObject(enviar_dados, "nome", cliente->nome);
    cJSON_AddStringToObject(enviar_dados, "email", cliente->email);
    cJSON_AddStringToObject(enviar_dados, "senha", cliente->senha);
    cJSON_AddStringToObject(enviar_dados, "acao", "listar_caronas");

    char *mensagem = cJSON_PrintUnformatted(enviar_dados);
    if (mensagem != NULL) {
        write(socketCliente, mensagem, strlen(mensagem));
        free(mensagem);
    }
    cJSON_Delete(enviar_dados);

    cJSON *arrayResposta = NULL;
    char *textoResposta = NULL;
    int rc = lerResposta(socketCliente, &textoResposta, &arrayResposta);   //buffer dinâmico (realloc)
    free(textoResposta);
    if (rc == -1) servidorOffline = 1;
    if (rc != 1 || !cJSON_IsArray(arrayResposta)) {                          //texto de erro, memória ou não é array
        cJSON_Delete(arrayResposta);
        arrayResposta = NULL;
    }

    if (servidorOffline) {
        printf("O SERVIDOR ESTA OFFLINE\n");
        cJSON_Delete(arrayResposta);
        return;
    }
    if (arrayResposta == NULL) {
        printf("Erro ao obter lista de caronas.\n");
        return;
    }

    int n = cJSON_GetArraySize(arrayResposta);
    if (n == 0) {
        printf("NENHUMA CARONA CADASTRADA!\n");
        cJSON_Delete(arrayResposta);
    } else {
        printf("====================================\n");
        printf("           MINHAS CARONAS          \n");
        printf("====================================\n");

        for (int i = 0; i < n; i++) {
            cJSON *item = cJSON_GetArrayItem(arrayResposta, i);
            int id = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "id"));
            char *cidadeOrigem = cJSON_GetStringValue(cJSON_GetObjectItem(item, "origem"));
            char *cidadeDestino = cJSON_GetStringValue(cJSON_GetObjectItem(item, "destino"));
            int capacidade = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "capacidade"));
            char *data = cJSON_GetStringValue(cJSON_GetObjectItem(item, "data"));
            char *hora = cJSON_GetStringValue(cJSON_GetObjectItem(item, "hora"));
            char *nomeMotorista = cJSON_GetStringValue(cJSON_GetObjectItem(item, "nomeMotorista"));
            float preco = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "preco"));
            printf("====================================\n");
            printf("ID: %d\n", id);
            printf("Nome do Motorista: %s\n", nomeMotorista);
            printf("Origem: %s\n", cidadeOrigem);
            printf("Destino: %s\n", cidadeDestino);
            printf("Data: %s\n", data);
            printf("Hora: %s\n", hora);
            printf("Capacidade: %d\n", capacidade);
            printf("Preco: %.2f\n", preco);
            memorizarReserva(item);
        }
        printf("====================================\n");
        cJSON_Delete(arrayResposta);
    }
}

//função para cancelar uma carona do cliente
void cancelar_carona(int socketCliente, Cliente *cliente){
    int servidorOffline = 0;

    cJSON *enviar_dados = cJSON_CreateObject();
    cJSON_AddStringToObject(enviar_dados, "classe", "Cliente");
    cJSON_AddStringToObject(enviar_dados, "nome", cliente->nome);
    cJSON_AddStringToObject(enviar_dados, "email", cliente->email);
    cJSON_AddStringToObject(enviar_dados, "senha", cliente->senha);
    cJSON_AddStringToObject(enviar_dados, "acao", "listar_caronas");

    char *mensagem = cJSON_PrintUnformatted(enviar_dados);
    if (mensagem != NULL) {
        write(socketCliente, mensagem, strlen(mensagem));
        free(mensagem);
    }
    cJSON_Delete(enviar_dados);

    cJSON *arrayResposta = NULL;
    char *textoResposta = NULL;
    int rc = lerResposta(socketCliente, &textoResposta, &arrayResposta);   //buffer dinâmico (realloc)
    free(textoResposta);
    if (rc == -1) servidorOffline = 1;
    if (rc != 1 || !cJSON_IsArray(arrayResposta)) {                          //texto de erro, memória ou não é array
        cJSON_Delete(arrayResposta);
        arrayResposta = NULL;
    }

    if (servidorOffline) {
        printf("O SERVIDOR ESTA OFFLINE\n");
        cJSON_Delete(arrayResposta);
        return;
    }
    if (arrayResposta == NULL) {
        printf("Erro ao obter lista de caronas.\n");
        return;
    }

    int n = cJSON_GetArraySize(arrayResposta);
    if (n == 0) {
        printf("NENHUMA CARONA CADASTRADA!\n");
        cJSON_Delete(arrayResposta);
    } else {
        printf("====================================\n");
        printf("           MINHAS CARONAS          \n");
        printf("====================================\n");

        for (int i = 0; i < n; i++) {
            cJSON *item = cJSON_GetArrayItem(arrayResposta, i);
            int id = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "id"));
            char *cidadeOrigem = cJSON_GetStringValue(cJSON_GetObjectItem(item, "origem"));
            char *cidadeDestino = cJSON_GetStringValue(cJSON_GetObjectItem(item, "destino"));
            int capacidade = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "capacidade"));
            char *data = cJSON_GetStringValue(cJSON_GetObjectItem(item, "data"));
            char *hora = cJSON_GetStringValue(cJSON_GetObjectItem(item, "hora"));
            char *nomeMotorista = cJSON_GetStringValue(cJSON_GetObjectItem(item, "nomeMotorista"));
            float preco = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "preco"));
            printf("====================================\n");
            printf("ID: %d\n", id);
            printf("Nome do Motorista: %s\n", nomeMotorista);
            printf("Origem: %s\n", cidadeOrigem);
            printf("Destino: %s\n", cidadeDestino);
            printf("Data: %s\n", data);
            printf("Hora: %s\n", hora);
            printf("Capacidade: %d\n", capacidade);
            printf("Preco: %.2f\n", preco);
            memorizarReserva(item);
        }
        printf("====================================\n");
        cJSON_Delete(arrayResposta);

        printf("Selecione a carona que voce deseja cancelar pelo ID (ou -1 para voltar): \n");
        int idSelecionado;
        scanf("%d", &idSelecionado);
        if (idSelecionado == -1){
            return;
        }
        printf("ATENCAO: se este trecho fizer parte de um itinerario, TODO o itinerario sera cancelado\n");
        printf("e os demais trechos dele serao liberados.\n");
        printf("Confirmar o cancelamento? (1- Sim / 2- Nao): ");
        int confirmaCancelamento = 0;
        scanf("%d", &confirmaCancelamento);
        if (confirmaCancelamento != 1) {
            printf("Cancelamento abortado. Nenhuma reserva foi alterada.\n");
            return;
        }
        cJSON *respostaSelecionada = cJSON_CreateObject();
        cJSON_AddStringToObject(respostaSelecionada, "classe", "Cliente");
        cJSON_AddStringToObject(respostaSelecionada, "acao", "cancelar_carona");
        cJSON_AddStringToObject(respostaSelecionada, "emailCliente", cliente->email);
        cJSON_AddStringToObject(respostaSelecionada, "nomeCliente", cliente->nome);
        cJSON_AddNumberToObject(respostaSelecionada, "idSelecionado", idSelecionado);
        if (ridCache(idSelecionado) && cliente->carteiraEthereumDisponivel) {
            //blockchain: o PASSAGEIRO assina o cancelamento; quanto volta (100%/50%/0%) é decidido pelo contrato
            VjParams p;
            char *cdc = vjc_cd_id("cancelReservation(bytes32)", ridCache(idSelecionado));
            if (cdc && vjc_parametros(socketCliente, "Cliente", &cliente->carteiraEthereum, &p) && p.ativo) {
                char *raw = vjc_assinar_chamada(&cliente->carteiraEthereum, &p, p.escrow, cdc);
                if (raw) {
                    cJSON_AddStringToObject(respostaSelecionada, "reservationId", ridCache(idSelecionado));
                    cJSON *bc = cJSON_AddObjectToObject(respostaSelecionada, "blockchain");
                    cJSON_AddStringToObject(bc, "rawTransaction", raw);
                    free(raw);
                }
            }
            free(cdc);
        }
        char *mensagemSelecionada = cJSON_PrintUnformatted(respostaSelecionada);
        if (mensagemSelecionada != NULL) {
            write(socketCliente, mensagemSelecionada, strlen(mensagemSelecionada));
            free(mensagemSelecionada);
        }
        cJSON_Delete(respostaSelecionada);

        char buffer_mensagem[128] = {0};   //resposta curta de status (CARONA_CANCELADA ou um código de erro)
        int bytes = read(socketCliente, buffer_mensagem, sizeof(buffer_mensagem) - 1);
        if (bytes > 0) {
            buffer_mensagem[bytes] = '\0';
            if (strcmp(buffer_mensagem, "CARONA_CANCELADA") == 0) {
                printf("Carona cancelada com sucesso!\n");
                if (ridCache(idSelecionado)) {
                    cJSON *it = vjc_consultar(socketCliente, "Cliente", "itinerario", NULL, ridCache(idSelecionado));
                    cJSON *esc = it ? cJSON_GetObjectItem(it, "escrow") : NULL;
                    if (esc) printf("Regra do consorcio aplicada pela rede: reembolso de %.0f%% do total de %s VJT.\n",
                                    cJSON_GetNumberValue(cJSON_GetObjectItem(esc, "reembolsoBps")) / 100.0, cJSON_GetStringValue(cJSON_GetObjectItem(esc, "total")));
                    cJSON_Delete(it);
                }
                printf("Se o trecho fazia parte de um itinerario, o itinerario inteiro foi cancelado e os outros trechos foram liberados.\n");
            } else if (strcmp(buffer_mensagem, "CANCELAMENTO_PENDENTE") == 0) {
                printf("Cancelamento registrado. Uma empresa participante esta indisponivel; a liberacao dos demais trechos sera retransmitida automaticamente.\n");
            } else {
                printf("Carona nao cancelada! motivo: %s\n", buffer_mensagem);
            }
        } else {
            printf("ERRO: O SERVIDOR ESTA OFFLINE\n");
        }
    }
}

//função para pedir ao servidor os avisos de trechos removidos (cancelados pelo motorista) e mostrá-los ao cliente
void ver_notificacoes(int socketCliente, Cliente *cliente){
    int servidorOffline = 0;
    const char *erroServidor = NULL;

    //Cria o pacote cJSON para a requisição
    cJSON *enviar_dados = cJSON_CreateObject();
    cJSON_AddStringToObject(enviar_dados, "classe", "Cliente");
    cJSON_AddStringToObject(enviar_dados, "nome", cliente->nome);
    cJSON_AddStringToObject(enviar_dados, "email", cliente->email);
    cJSON_AddStringToObject(enviar_dados, "acao", "listar_avisos");

    char *mensagem = cJSON_PrintUnformatted(enviar_dados);
    if (mensagem != NULL) {
        write(socketCliente, mensagem, strlen(mensagem));
        free(mensagem);
    }
    cJSON_Delete(enviar_dados);

    //a resposta pode chegar dividida em vários pacotes e não tem tamanho fixo (depende de quantos avisos existem),
    //por isso o buffer cresce conforme necessário até conseguir parsear o JSON completo
    size_t capacidade = 4096;
    size_t total = 0;
    char *buffer_mensagem = malloc(capacidade);
    if (buffer_mensagem == NULL) {
        printf("Erro de memoria ao obter avisos.\n");
        return;
    }
    buffer_mensagem[0] = '\0';

    cJSON *arrayAvisos = NULL;
    while (arrayAvisos == NULL) {
        if (total + 1 >= capacidade) {
            char *novo = realloc(buffer_mensagem, capacidade * 2);
            if (novo == NULL) {
                printf("Erro de memoria ao obter avisos.\n");
                free(buffer_mensagem);
                return;
            }
            buffer_mensagem = novo;
            capacidade *= 2;
        }

        ssize_t bytes = read(socketCliente, buffer_mensagem + total, capacidade - 1 - total);
        if (bytes <= 0) {
            servidorOffline = 1;
            break;
        }
        total += bytes;
        buffer_mensagem[total] = '\0';

        //a resposta válida é sempre um array JSON (começa com '['); qualquer outra coisa é uma mensagem de erro em texto
        //(EMAIL_INVALIDO, FALHA_LER_AVISOS, ACAO_DESCONHECIDA...) e não pode ir para o parse, senão o read ficaria travado
        if (buffer_mensagem[0] != '[') {
            erroServidor = buffer_mensagem;
            break;
        }

        arrayAvisos = cJSON_Parse(buffer_mensagem);
    }

    if (servidorOffline) {
        printf("O SERVIDOR ESTA OFFLINE\n");
    } else if (erroServidor != NULL) {
        printf("Nao foi possivel obter os avisos. Motivo: %s\n", erroServidor);
    } else if (!cJSON_IsArray(arrayAvisos)) {
        printf("Erro ao obter avisos.\n");
    } else {
        int n = cJSON_GetArraySize(arrayAvisos);
        if (n == 0) {
            printf("NENHUM AVISO NOVO!\n");
        } else {
            printf("====================================\n");
            printf("   AVISOS DE TRECHOS CANCELADOS (%d)\n", n);
            printf("====================================\n");
            for (int i = 0; i < n; i++) {
                cJSON *item = cJSON_GetArrayItem(arrayAvisos, i);
                char *nomeMotorista = cJSON_GetStringValue(cJSON_GetObjectItem(item, "nomeMotorista"));
                char *cidadeOrigem = cJSON_GetStringValue(cJSON_GetObjectItem(item, "origem"));
                char *cidadeDestino = cJSON_GetStringValue(cJSON_GetObjectItem(item, "destino"));
                char *data = cJSON_GetStringValue(cJSON_GetObjectItem(item, "data"));
                char *hora = cJSON_GetStringValue(cJSON_GetObjectItem(item, "hora"));
                printf("Aviso %d\n", i + 1);
                printf("O motorista %s cancelou o trecho que voce reservou:\n", nomeMotorista ? nomeMotorista : "(desconhecido)");
                printf("(se ele fazia parte de um itinerario, o itinerario inteiro foi cancelado e seus outros trechos liberados)\n");
                printf("Origem: %s\n", cidadeOrigem ? cidadeOrigem : "-");
                printf("Destino: %s\n", cidadeDestino ? cidadeDestino : "-");
                printf("Data: %s\n", data ? data : "-");
                printf("Hora: %s\n", hora ? hora : "-");
                printf("====================================\n");
            }
        }
    }

    cJSON_Delete(arrayAvisos);
    free(buffer_mensagem);
}

void telaMenu(int socketCliente, Cliente *cliente){
    int escolha = 0;
    int sair = 0;

    while(sair != 1){
        printf("====================================\n");
        printf("                MENU                \n");
        printf("====================================\n");
        printf(" 1- Buscar Carona\n");
        printf(" 2- Cancelar Reserva\n");
        printf(" 3- Ver minhas Caronas\n");
        printf(" 4- Ver Notificacoes\n");
        printf(" 5- Concluir viagem (confirmar e liberar pagamento)\n");
        printf(" 6- Ledger: saldo, reputacao, auditoria, avaliar\n");
        printf(" 7- Sair da Conta\n");
        printf("====================================\n");
        printf("Escolha uma opcao: ");
        scanf("%d", &escolha);

        if (escolha == 1) {
            buscarCarona(socketCliente, cliente);
        } else if (escolha == 2) {
            cancelar_carona(socketCliente, cliente);
        } else if (escolha == 3) {
            ver_caronas(socketCliente, cliente);
        } else if (escolha == 4) {
            ver_notificacoes(socketCliente, cliente);
        } else if (escolha == 5) {
            concluirViagemCliente(socketCliente, cliente);
        } else if (escolha == 6) {
            if (cliente->carteiraEthereumDisponivel) vjc_menu_ledger(socketCliente, "Cliente", &cliente->carteiraEthereum);
            else printf("Carteira bloqueada.\n");
        } else if (escolha == 7) {
            sair = 1;
        } else {
            printf("Opcao invalida. Tente novamente.\n");
        }
    }
    limpar_carteira(&cliente->carteiraEthereum);
    cliente->carteiraEthereumDisponivel = 0;
    cliente->status = DESCONECTADO;

}

void telaLogin(int socketCliente, Cliente *cliente){
    int escolha = 0;
    int sair = 0;
    int autenticado = 0;
    fflush(stdin);

    while (!autenticado && !sair) {
        int enviou = 0;
        while (sair != 1 && !enviou) {
            printf("====================================\n");
            printf("                Login               \n");
            printf("====================================\n");
            printf(" 1- Email: %s\n", cliente->email);
            printf(" 2- Senha: ********\n");
            printf(" 3- Enviar Login                    \n");
            printf(" 4- Voltar                          \n");
            printf("====================================\n");
            printf("Escolha uma opcao: ");
            scanf("%d", &escolha);

            if (escolha == 1) {
                printf("Digite seu email: ");
                scanf(" %49[^\n]", cliente->email);
            } else if (escolha == 2) {
                printf("Digite sua senha: ");
                scanf(" %64[^\n]", cliente->senha);
            } else if (escolha == 3) {
                enviarCadastro(socketCliente, cliente->nome, cliente->email, cliente->senha, 1, NULL);
                enviou = 1;
            } else if (escolha == 4) {
                sair = 1;
            } else {
                printf("Opcao invalida. Tente novamente.\n");
            }
        }

        if (sair) {
            return;
        }

        //a resposta do login é {"nome":"..."} (tamanho depende do nome) ou um texto de erro: leitura com buffer dinâmico
        char *textoResposta = NULL;
        cJSON *respostaJSON = NULL;
        int rc = lerResposta(socketCliente, &textoResposta, &respostaJSON);
        if (rc == -1) {
            printf("ERRO: O SERVIDOR ESTA OFFLINE\n");
        } else if (rc == -2) {
            printf("ERRO: resposta do servidor invalida ou memoria insuficiente\n");
        } else if (rc == 0) {
            if (strcmp(textoResposta, "NAO_AUTENTICADO") == 0) {
                printf("Email ou senha incorretos. Tente novamente.\n");
            } else if (strcmp(textoResposta, "DADOS_INVALIDOS") == 0) {
                printf("Preencha todos os campos! Tente novamente.\n");
            } else {
                printf("Resposta desconhecida do servidor: %s\n", textoResposta);
            }
        } else {
            char *nome = cJSON_GetStringValue(cJSON_GetObjectItem(respostaJSON, "nome"));
            if (nome != NULL) {
                printf("Login realizado com sucesso!\n");
                cliente->status = AUTENTICADO;
                strncpy(cliente->nome, nome, sizeof(cliente->nome) - 1);
                cliente->nome[sizeof(cliente->nome) - 1] = '\0';
                const char *enderecoEthereum = cJSON_GetStringValue(
                    cJSON_GetObjectItem(respostaJSON, "enderecoEthereum"));
                cliente->carteiraEthereumDisponivel = desbloquearCarteiraLocal(
                    "cliente", cliente->email, enderecoEthereum,
                    &cliente->carteiraEthereum);
                autenticado = 1;
            }
        }
        cJSON_Delete(respostaJSON);
        free(textoResposta);
        if (autenticado) telaMenu(socketCliente, cliente);   //depois de liberar a resposta (o menu é longo)
    }
}

void telaCadastro(int socketCliente, Cliente *cliente){
    int escolha = 0;
    char buffer_mensagem[64] = {0};
    int sair = 0;
    int enviou = 0;
    while(sair != 1){
        printf("====================================\n");
        printf("              Cadastro              \n");
        printf("====================================\n");
        printf(" 1- Nome: %s\n", cliente->nome);
        printf(" 2- Email: %s\n", cliente->email);
        printf(" 3- Senha: ********\n");
        printf(" 4- Enviar Cadastro                 \n");
        printf(" 5- Voltar                          \n");
        printf("====================================\n");
        printf("Escolha uma opcao: ");
        scanf("%d", &escolha);

        if (escolha == 1) {
            printf("Digite seu nome: ");
            scanf(" %49[^\n]", cliente->nome);
        } else if (escolha == 2) {
            printf("Digite seu email: ");
            scanf(" %49[^\n]", cliente->email);
        } else if (escolha == 3) {
            printf("Digite sua senha: ");
            scanf(" %64[^\n]", cliente->senha);
        } else if (escolha == 4) {
            char caminhoCarteira[512] = {0};
            if (!prepararCarteiraCadastro("cliente", cliente->email,
                                          &cliente->carteiraEthereum,
                                          caminhoCarteira, sizeof(caminhoCarteira))) {
                continue;
            }
            enviarCadastro(socketCliente, cliente->nome, cliente->email,
                           cliente->senha, 2, cliente->carteiraEthereum.endereco);
            enviou = 1;
            break;
        } else if (escolha == 5) {
            sair = 1;
        } else {
            printf("Opcao invalida. Tente novamente.\n");
        }
    }

    if (!enviou) {
        return;
    }

    ssize_t bytes = read(socketCliente, buffer_mensagem, sizeof(buffer_mensagem) - 1);
    if (bytes > 0) {
        buffer_mensagem[bytes] = '\0';
        if (strcmp(buffer_mensagem, "EMAIL_JA_CADASTRADO") == 0) {
            char caminhoCarteira[512];
            if (carteira_caminho_local("cliente", cliente->email, caminhoCarteira, sizeof(caminhoCarteira))) unlink(caminhoCarteira);
            limpar_carteira(&cliente->carteiraEthereum);
            printf("Email ja cadastrado. Tente novamente.\n");
            telaCadastro(socketCliente, cliente);
        } else if (strcmp(buffer_mensagem, "CADASTRO_REALIZADO") == 0) {
            printf("Cadastro realizado com sucesso!\n");
            printf("Carteira Ethereum vinculada: %s\n", cliente->carteiraEthereum.endereco);
            cliente->carteiraEthereumDisponivel = 1;
            cliente->status = AUTENTICADO;
        } else if (strcmp(buffer_mensagem, "CARTEIRA_JA_VINCULADA") == 0 ||
                   strcmp(buffer_mensagem, "DADOS_INVALIDOS") == 0) {
            char caminhoCarteira[512];
            if (carteira_caminho_local("cliente", cliente->email, caminhoCarteira, sizeof(caminhoCarteira))) unlink(caminhoCarteira);
            limpar_carteira(&cliente->carteiraEthereum);
            printf("Dados invalidos ou carteira ja vinculada. Tente novamente.\n");
            telaCadastro(socketCliente, cliente);
        } else {
            printf("Resposta desconhecida do servidor: %s\n", buffer_mensagem);
        }
    } else {
        printf("ERRO: O SERVIDOR ESTA OFFLINE\n");
    }
}

void telaInicial(int socketCliente, Cliente *cliente){
    int sair = 0;
    while (!sair) {
        int opcao = 0;
        printf("====================================\n");
        printf("      Sistema de Login Cliente      \n");
        printf("====================================\n");
        printf("| 1- LOGIN                         |\n");
        printf("| 2- CADASTRAR                     |\n");
        printf("| 3- SAIR                          |\n");
        printf("====================================\n");
        printf("Escolha uma opcao: ");
        scanf("%d", &opcao);

        switch (opcao) {
            case 1:
                telaLogin(socketCliente, cliente);
                break;
            case 2:
                telaCadastro(socketCliente, cliente);
                break;
            case 3:
                printf("Saindo...\n");
                send(socketCliente, "DESCONECTADO", 13, 0);
                cliente->status = DESCONECTADO;
                sair = 1;
                break;
            default:
                printf("Opcao invalida. Tente novamente.\n");
                break;
        }
    }
}

int main(){
    //signal para evitar que o programa seja encerrado quando o servidor for desligado
    signal(SIGPIPE, SIG_IGN);
    int socketCliente;
    struct sockaddr_in endereco_servidor;
    char buffer_mensagem[81] = {0};
    char ip_servidor[100];

    Cliente *cliente = calloc(1, sizeof(Cliente));
    //cria o socket do cliente
    if ((socketCliente = socket(AF_INET, SOCK_STREAM, 0)) < 0){
        perror("Socket nao criado");
        free(cliente);
        exit(EXIT_FAILURE);
    }
    //relaciona os endereços
    memset(&endereco_servidor, 0, sizeof(endereco_servidor));
    endereco_servidor.sin_family = AF_INET;
    endereco_servidor.sin_port = htons(PORT);
    
    printf("Digite o IP do servidor: ");
    scanf("%99s", ip_servidor);

    struct hostent *host = gethostbyname(ip_servidor);
    if (host == NULL) {
        perror("ENDERECO IP NAO ENCONTRADO NA REDE!");
        free(cliente);
        close(socketCliente);
        exit(EXIT_FAILURE);
    }

    memcpy(&endereco_servidor.sin_addr, host->h_addr_list[0], host->h_length);
    //conecta com o servidor
    int status = connect(socketCliente, (struct sockaddr*)&endereco_servidor, sizeof(endereco_servidor));

    if (status < 0){
        perror("conexao com o servidor nao estabelecida");
        free(cliente);
        close(socketCliente);
        exit(EXIT_FAILURE);
    }

    telaInicial(socketCliente, cliente);
    
    ssize_t bytes = read(socketCliente, buffer_mensagem, 80);
    if (bytes > 0) {
        buffer_mensagem[bytes] = '\0';
        printf("Mensagem do servidor: %s\n", buffer_mensagem);
    } else {
        printf("ERRO: O SERVIDOR ESTA OFFLINE\n");
    }
    
    limpar_carteira(&cliente->carteiraEthereum);
    free(cliente);
    close(socketCliente);
    return 0;
}