#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <microhttpd.h>
#include "cJSON.h"
#include "grafomapa.h"
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <fcntl.h>
#include <arpa/inet.h>
#include <time.h>
#include <stdarg.h>
#include <errno.h>
#include <sys/stat.h>
#include <dirent.h>
#include <signal.h>
#include "servidor.h"
#include "consorcio.h"
#include "lamport.h"
#include "carteira.h"
#include "vjchain.h"
#include "vjabi.h"
#include <strings.h>
#define PORT_PADRAO 65432

//grafo do mapa para verificação de caminhos
Grafo *mapa;

//id do próximo trecho e contador de trechos cadastrados (persistidos em ArquivoID/id.txt e ArquivoID/contadorTrechos.txt)
//são protegidos pelo idMutex; cada trecho fica em trechosCadastrados/trecho<ID>.json, protegido pelo mutex do próprio trecho
int idTrecho = 0;
int contadorTrechos = 0;

//mutexes para os arquivos
pthread_mutex_t loginMotoristaMutex = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t loginClienteMutex = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t avisosMutex = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t idMutex = PTHREAD_MUTEX_INITIALIZER;

//Se 1, os avisos são apagados do arquivo depois de entregues ao cliente (cada aviso é mostrado uma única vez)
//Se 0, os avisos permanecem no arquivo e o cliente recebe todos eles a cada consulta
#define REMOVER_AVISOS_APOS_ENVIO 1
#define MAX_TRECHOS 1000

typedef struct {
    pthread_mutex_t mutexTrecho;
    int ativo;
} TrechoLock;

TrechoLock travasTrechos[MAX_TRECHOS];
pthread_mutex_t gerencialTrechosMutex = PTHREAD_MUTEX_INITIALIZER;

// Função para inicializar/pegar o mutex de um trecho específico
// Os ids dos trechos só crescem, então a posição no vetor é id % MAX_TRECHOS (depois de MAX_TRECHOS ids a posição é reaproveitada).
// Dois ids só dividem o mesmo mutex se diferirem por múltiplo de MAX_TRECHOS. Quem precisa travar vários trechos
// ao mesmo tempo (confirmarItinerarioAtomico) ordena pela posição do mutex e trava cada posição uma única vez.
pthread_mutex_t* obterMutexTrecho(int idTrecho) {
    if (idTrecho < 0) {
        return NULL;
    }
    int posicao = idTrecho % MAX_TRECHOS;
    pthread_mutex_lock(&gerencialTrechosMutex);
    if (!travasTrechos[posicao].ativo) {
        pthread_mutex_init(&travasTrechos[posicao].mutexTrecho, NULL);
        travasTrechos[posicao].ativo = 1;
    }
    pthread_mutex_t *m = &travasTrechos[posicao].mutexTrecho;
    pthread_mutex_unlock(&gerencialTrechosMutex);
    return m;
}

//Destroi os mutexes ao encerrar o servidor
void destruirGerenciadorDeTravas() {
    pthread_mutex_lock(&gerencialTrechosMutex);
    for (int i = 0; i < MAX_TRECHOS; i++) {
        if (travasTrechos[i].ativo) {
            pthread_mutex_destroy(&travasTrechos[i].mutexTrecho);
            travasTrechos[i].ativo = 0;
        }
    }
    pthread_mutex_unlock(&gerencialTrechosMutex);
    pthread_mutex_destroy(&gerencialTrechosMutex);
}


// Mutex exclusivo para sincronizar a escrita de logs
pthread_mutex_t logMutex = PTHREAD_MUTEX_INITIALIZER;

void log_mensagem(LogLevel level, const char *format, ...) {
    time_t agora = time(NULL);
    struct tm tmLog;
    localtime_r(&agora, &tmLog); //localtime() não é thread-safe; localtime_r usa a struct local
    char buffer_data[20];
    strftime(buffer_data, sizeof(buffer_data), "%Y-%m-%d %H:%M:%S", &tmLog);

    const char *níveis[] = {"INFO", "WARN", "ERROR"};

    pthread_mutex_lock(&logMutex);

    // 1. Escreve no arquivo de log no disco
    FILE *arquivo = fopen("logs/servidor.log", "a");
    if (arquivo != NULL) {
        va_list args1;
        va_start(args1, format);
        fprintf(arquivo, "[%s] [%s] ", buffer_data, níveis[level]);
        vfprintf(arquivo, format, args1);
        fprintf(arquivo, "\n");
        va_end(args1);
        fclose(arquivo);
    }

    // 2. Imprime no terminal (stdout)
    va_list args2;
    va_start(args2, format);
    printf("[%s] [%s] ", buffer_data, níveis[level]);
    vprintf(format, args2);
    printf("\n");
    va_end(args2);

    pthread_mutex_unlock(&logMutex);
}

//Caminhos usados pelos trechos: cada trecho fica no seu próprio arquivo trechosCadastrados/trecho<ID>.json
#define DIR_TRECHOS  "trechosCadastrados"
#define ARQ_ID       "ArquivoID/id.txt"
#define ARQ_CONTADOR "ArquivoID/contadorTrechos.txt"

//função que carrega o próximo idTrecho e o contador de trechos dos arquivos (chamada na inicialização)
void encontrarID() {

    // Criar diretório caso não exista
    if (mkdir("ArquivoID", 0755) == -1 && errno != EEXIST) {
        perror("Erro ao criar diretório ArquivoID");
        exit(EXIT_FAILURE);
    }

    // Abrir ou criar arquivo de ID
    FILE *arquivo = fopen(ARQ_ID, "a+");

    if (arquivo == NULL) {
        perror("Erro ao abrir/criar arquivo de ID");
        exit(EXIT_FAILURE);
    }

    rewind(arquivo);

    if (fscanf(arquivo, "%d", &idTrecho) != 1) {
        idTrecho = 0;
        rewind(arquivo);
        fprintf(arquivo, "%d\n", idTrecho);
        fflush(arquivo);
    }

    fclose(arquivo);

    // Abrir ou criar contador
    FILE *arquivo2 = fopen(ARQ_CONTADOR, "a+");

    if (arquivo2 == NULL) {
        perror("Erro ao abrir/criar contador de trechos");
        exit(EXIT_FAILURE);
    }

    rewind(arquivo2);

    if (fscanf(arquivo2, "%d", &contadorTrechos) != 1) {
        contadorTrechos = 0;
        rewind(arquivo2);
        fprintf(arquivo2, "%d\n", contadorTrechos);
        fflush(arquivo2);
    }

    fclose(arquivo2);

    printf("ID carregado: %d\n", idTrecho);
    printf("Contador carregado: %d\n", contadorTrechos);
}

//grava o id e o contador de trechos nos arquivos. Chamar com idMutex travado (exceto na inicialização)
void atualizarID(int novoID, int novoContador) {
    FILE *arquivo = fopen(ARQ_ID, "w");
    if (arquivo == NULL) {
        perror("Erro ao abrir o arquivo de ID para escrita");
        return;
    }
    fprintf(arquivo, "%d", novoID);
    fclose(arquivo);

    FILE *arquivo2 = fopen(ARQ_CONTADOR, "w");
    if (arquivo2 == NULL) {
        perror("Erro ao abrir o arquivo de contador de trechos");
        return;
    }
    fprintf(arquivo2, "%d", novoContador);
    fclose(arquivo2);
}

//reserva 'quantidade' ids seguidos e devolve o primeiro. O id já é gravado no arquivo, então nunca se repete
int reservarIdsTrecho(int quantidade) {
    pthread_mutex_lock(&idMutex);
    int primeiro = idTrecho;
    idTrecho += quantidade;
    atualizarID(idTrecho, contadorTrechos);
    pthread_mutex_unlock(&idMutex);
    return primeiro;
}

//soma 'delta' ao contador de trechos cadastrados (+1 ao criar, -1 ao cancelar/expirar) e grava no arquivo
void ajustarContadorTrechos(int delta) {
    pthread_mutex_lock(&idMutex);
    contadorTrechos += delta;
    if (contadorTrechos < 0) contadorTrechos = 0;
    atualizarID(idTrecho, contadorTrechos);
    pthread_mutex_unlock(&idMutex);
}

//devolve o limite (exclusivo) dos ids já distribuídos; usado para percorrer todos os arquivos de trechos
int lerLimiteIdTrechos(void) {
    pthread_mutex_lock(&idMutex);
    int limite = idTrecho;
    pthread_mutex_unlock(&idMutex);
    return limite;
}

//monta o caminho do arquivo de um trecho
static void caminhoTrecho(int id, char *destino, size_t tamanho) {
    snprintf(destino, tamanho, "%s/trecho%d.json", DIR_TRECHOS, id);
}

//lê um arquivo inteiro para memória (quem chamar libera com free). Devolve NULL se não existir ou estiver vazio
static char *lerArquivoInteiro(const char *caminho) {
    FILE *arquivo = fopen(caminho, "r");
    if (arquivo == NULL) return NULL;

    fseek(arquivo, 0, SEEK_END);
    long tamanho = ftell(arquivo);
    rewind(arquivo);
    if (tamanho <= 0) {
        fclose(arquivo);
        return NULL;
    }

    char *conteudo = malloc(tamanho + 1);
    if (conteudo == NULL) {
        fclose(arquivo);
        return NULL;
    }
    size_t lidos = fread(conteudo, 1, tamanho, arquivo);
    conteudo[lidos] = '\0';
    fclose(arquivo);
    return conteudo;
}

//lê o trecho do arquivo
//Devolve NULL se o trecho não existe (nunca foi criado, foi cancelado ou expirou)
cJSON *lerTrechoNoLock(int id) {
    char caminho[128];
    caminhoTrecho(id, caminho, sizeof(caminho));
    char *conteudo = lerArquivoInteiro(caminho);
    if (conteudo == NULL) return NULL;
    cJSON *trecho = cJSON_Parse(conteudo);
    free(conteudo);
    return trecho;
}

//versão que trava e destrava o mutex do trecho sozinha (para leituras simples)
cJSON *lerTrecho(int id) {
    pthread_mutex_t *mutexTrecho = obterMutexTrecho(id);
    if (mutexTrecho == NULL) return NULL;
    pthread_mutex_lock(mutexTrecho);
    cJSON *trecho = lerTrechoNoLock(id);
    pthread_mutex_unlock(mutexTrecho);
    return trecho;
}

//grava o trecho no arquivo (deve chamar com a trava)
//Escreve num .tmp e usa rename, assim o arquivo nunca fica pela metade. Retorna 1 em sucesso e 0 em erro
int gravarTrechoNoLock(int id, cJSON *trecho) {
    char destino[128];
    char temporario[128];
    caminhoTrecho(id, destino, sizeof(destino));
    snprintf(temporario, sizeof(temporario), "%s/trecho%d.tmp", DIR_TRECHOS, id);

    char *saida = cJSON_PrintUnformatted(trecho);
    if (saida == NULL) return 0;

    FILE *arquivo = fopen(temporario, "w");
    if (arquivo == NULL) {
        perror("Erro ao abrir o arquivo do trecho");
        free(saida);
        return 0;
    }
    int ok = (fprintf(arquivo, "%s\n", saida) >= 0);
    //durabilidade: o conteúdo precisa estar em disco ANTES do rename (e antes de a decisão do 2PC ser dada como aplicada),
    //senão uma queda do sistema operacional/energia poderia deixar o trecho defasado em relação ao log de transações
    ok = (fflush(arquivo) == 0) && ok;
    ok = (fsync(fileno(arquivo)) == 0) && ok;
    ok = (fclose(arquivo) == 0) && ok;
    free(saida);

    if (ok && rename(temporario, destino) != 0) {
        ok = 0;
    }
    if (!ok) {
        remove(temporario);
    }
    return ok;
}

//garante que idTrecho seja maior que 'id' (usado na migração, para nunca reaproveitar um id existente)
static void garantirIdMinimo(int id) {
    pthread_mutex_lock(&idMutex);
    if (id >= idTrecho) {
        idTrecho = id + 1;
        atualizarID(idTrecho, contadorTrechos);
    }
    pthread_mutex_unlock(&idMutex);
}

/*
 * O sinalizador "cancelando" bloqueia novas reservas enquanto o motorista coordena
 * a compensação de todos os itinerários que usam o trecho. Se o processo cair nesse
 * intervalo, nenhuma resposta de sucesso foi enviada ao motorista. Na reinicialização,
 * retiramos o sinalizador para permitir nova tentativa; as transações já abortadas
 * continuam abortadas no log durável de seus coordenadores.
 */
static void recuperarTrechosEmCancelamento(void) {
    int limite = lerLimiteIdTrechos();
    for (int id = 0; id < limite; id++) {
        pthread_mutex_t *m = obterMutexTrecho(id);
        if (!m) continue;
        pthread_mutex_lock(m);
        cJSON *trecho = lerTrechoNoLock(id);
        if (trecho) {
            if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(trecho, "cancelando"))) {
                cJSON_DeleteItemFromObjectCaseSensitive(trecho, "cancelando");
                if (gravarTrechoNoLock(id, trecho))
                    log_mensagem(LOG_WARN, "Trecho %d: cancelamento interrompido por reinicializacao; liberado para nova tentativa", id);
                else
                    log_mensagem(LOG_ERROR, "Trecho %d: falha ao recuperar sinalizador de cancelamento", id);
            }
            cJSON_Delete(trecho);
        }
        pthread_mutex_unlock(m);
    }
}

//conta os arquivos de trechos que existem de verdade e acerta o contador (chamada na inicialização)
void recalcularContadorTrechos(void) {
    int limite = lerLimiteIdTrechos();
    int total = 0;
    for (int i = 0; i < limite; i++) {
        char caminho[128];
        caminhoTrecho(i, caminho, sizeof(caminho));
        if (access(caminho, F_OK) == 0) total++;
    }
    pthread_mutex_lock(&idMutex);
    contadorTrechos = total;
    atualizarID(idTrecho, contadorTrechos);
    pthread_mutex_unlock(&idMutex);
}

/*
 * Verifica se todos os itinerários associados ao trecho
 * foram encerrados definitivamente na blockchain.
 *
 * Status:
 * 2 = CONCLUIDO
 * 3 = CANCELADO
 *
 * Se houver erro na consulta ou algum itinerário ainda
 * estiver RESERVADO, o trecho não será removido.
 */
static int trechoConfirmadoNaBlockchain(const char *trechoIdChain) {
    if (!vjchain_habilitado() ||
        trechoIdChain == NULL ||
        strncmp(trechoIdChain, "0x", 2) != 0) {
        return 0;
    }

    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "consulta", "trecho");
    cJSON_AddStringToObject(req, "id", trechoIdChain);

    cJSON *resposta = vjchain_consultar(req);
    cJSON_Delete(req);

    if (resposta == NULL ||
        cJSON_GetObjectItemCaseSensitive(resposta, "erro") != NULL) {
        cJSON_Delete(resposta);
        return 0;
    }

    cJSON *itinerarios =
        cJSON_GetObjectItemCaseSensitive(resposta, "itinerarios");

    /* Sem itinerários, não existe confirmação para autorizar a remoção. */
    if (!cJSON_IsArray(itinerarios) ||
        cJSON_GetArraySize(itinerarios) == 0) {
        cJSON_Delete(resposta);
        return 0;
    }

    int todosConfirmados = 1;
    cJSON *item;

    cJSON_ArrayForEach(item, itinerarios) {
        const char *rid = cJSON_GetStringValue(item);

        if (rid == NULL) {
            todosConfirmados = 0;
            break;
        }

        int status = vjchain_status_itinerario(rid);

        if (status != 2 && status != 3) {
            todosConfirmados = 0;
            break;
        }
    }

    cJSON_Delete(resposta);
    return todosConfirmados;
}

/* Usa a mesma conversão de fuso horário do cadastro on-chain. */
static int calcularPartidaEpoch(
    const char *data,
    const char *hora,
    unsigned long long *epoch
);

//função auxiliar para remover trechos que chegaram na data de partida
int trechoExpirado(const char *data, const char *hora) {
    unsigned long long partidaEpoch = 0;

    if (!calcularPartidaEpoch(data, hora, &partidaEpoch)) {
        return 0;
    }

    return partidaEpoch <= (unsigned long long)time(NULL);
}

// Remove trechos expirados somente após confirmação definitiva na blockchain.
void limparTrechosExpirados(void) {
    int limiteId = lerLimiteIdTrechos();

    for (int i = 0; i < limiteId; i++) {
        pthread_mutex_t *mutexTrecho = obterMutexTrecho(i);

        if (mutexTrecho == NULL) {
            continue;
        }

        int expirado = 0;
        int removido = 0;
        char tidChain[67] = {0};

        /*
         * Primeiro, consulta o arquivo local e copia os dados.
         * Não fazemos chamadas RPC enquanto seguramos o mutex.
         */
        pthread_mutex_lock(mutexTrecho);

        cJSON *trecho = lerTrechoNoLock(i);

        if (trecho != NULL) {
            const char *data =
                cJSON_GetStringValue(
                    cJSON_GetObjectItemCaseSensitive(trecho, "data")
                );

            const char *hora =
                cJSON_GetStringValue(
                    cJSON_GetObjectItemCaseSensitive(trecho, "hora")
                );

            const char *tid =
                cJSON_GetStringValue(
                    cJSON_GetObjectItemCaseSensitive(trecho, "trechoIdChain")
                );

            expirado = trechoExpirado(data, hora);

            if (tid != NULL) {
                snprintf(tidChain, sizeof(tidChain), "%s", tid);
            }

            cJSON_Delete(trecho);
        }

        pthread_mutex_unlock(mutexTrecho);

        /*
         * Só continua se o horário passou e existe ID registrado
         * na blockchain com todos os itinerários encerrados.
         */
        if (!expirado ||
            tidChain[0] == '\0' ||
            !trechoConfirmadoNaBlockchain(tidChain)) {
            continue;
        }

        /*
         * Consulta novamente o arquivo para garantir que ele
         * não foi alterado durante a consulta à blockchain.
         */
        pthread_mutex_lock(mutexTrecho);

        trecho = lerTrechoNoLock(i);

        if (trecho != NULL) {
            const char *tidAtual =
                cJSON_GetStringValue(
                    cJSON_GetObjectItemCaseSensitive(trecho, "trechoIdChain")
                );

            const char *dataAtual =
                cJSON_GetStringValue(
                    cJSON_GetObjectItemCaseSensitive(trecho, "data")
                );

            const char *horaAtual =
                cJSON_GetStringValue(
                    cJSON_GetObjectItemCaseSensitive(trecho, "hora")
                );

            if (tidAtual != NULL &&
                strcasecmp(tidAtual, tidChain) == 0 &&
                trechoExpirado(dataAtual, horaAtual)) {

                char caminhoArquivo[128];
                caminhoTrecho(i, caminhoArquivo, sizeof(caminhoArquivo));

                if (remove(caminhoArquivo) == 0) {
                    removido = 1;
                }
            }

            cJSON_Delete(trecho);
        }

        pthread_mutex_unlock(mutexTrecho);

        // Atualiza o contador depois de liberar o mutex do trecho.
        if (removido) {
            ajustarContadorTrechos(-1);

            log_mensagem(
                LOG_INFO,
                "Trecho ID %d removido após confirmação definitiva na blockchain",
                i
            );
        }
    }
}

//rotina para a thread de limpeza
void *rotinaLimpezaTrechos(void *arg) {
    (void)arg;
    while (1) {
        limparTrechosExpirados();
        sleep(60);
    }
    return NULL;
}

//função para cadastrar o cliente
void cadastrarCliente(cJSON *jsonLogin, int socketCliente, FILE *arquivoLogin){
    char dadosLogin[1024] = {0};
    int emailEncontrado = 0;
    char *emailBuscado = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "email"));
    char *nome = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "nome"));
    char *senha = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "senha"));
    char *enderecoEthereum = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "enderecoEthereum"));

    if (emailBuscado == NULL || nome == NULL || senha == NULL ||
        (enderecoEthereum != NULL && *enderecoEthereum != '\0' &&
         !carteira_endereco_validar(enderecoEthereum))) {
        send(socketCliente, "DADOS_INVALIDOS", 15, 0);
        return;
    }

    pthread_mutex_lock(&loginClienteMutex);
    rewind(arquivoLogin);

    while(fgets(dadosLogin, sizeof(dadosLogin), arquivoLogin) != NULL) {
        cJSON *dadosJson = cJSON_Parse(dadosLogin);
        if(dadosJson != NULL) {
            char *email = cJSON_GetStringValue(cJSON_GetObjectItem(dadosJson, "email"));
            char *enderecoExistente = cJSON_GetStringValue(cJSON_GetObjectItem(dadosJson, "enderecoEthereum"));
            if (email != NULL && strcmp(email, emailBuscado) == 0) {
                send(socketCliente, "EMAIL_JA_CADASTRADO", 19, 0);
                emailEncontrado = 1;
                cJSON_Delete(dadosJson);
                break;
            }
            if (enderecoEthereum != NULL && enderecoExistente != NULL &&
                strcasecmp(enderecoEthereum, enderecoExistente) == 0) {
                send(socketCliente, "CARTEIRA_JA_VINCULADA", 21, 0);
                emailEncontrado = 1;
                cJSON_Delete(dadosJson);
                break;
            }
        }
        cJSON_Delete(dadosJson);
    }
    if (!emailEncontrado) {
        char *saida = cJSON_PrintUnformatted(jsonLogin);
        fprintf(arquivoLogin, "%s\n", saida);
        log_mensagem(LOG_INFO, "Novo cliente cadastrado - Nome: %s | Email: %s", nome, emailBuscado);
        send(socketCliente, "CADASTRO_REALIZADO", 18, 0);
        free(saida);
    }
    pthread_mutex_unlock(&loginClienteMutex);
    
    fflush(arquivoLogin);
}

//função para cadastrar o motorista
void cadastrarMotorista(cJSON *jsonLogin, int socketMotorista, FILE *arquivo){
    int emailEncontrado = 0;
    char dadosLogin[1024] = {0};
    char *emailBuscado = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "email"));
    char *nome = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "nome"));
    char *senha = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "senha"));
    char *enderecoEthereum = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "enderecoEthereum"));

    if (emailBuscado == NULL || nome == NULL || senha == NULL ||
        (enderecoEthereum != NULL && *enderecoEthereum != '\0' &&
         !carteira_endereco_validar(enderecoEthereum))) {
        send(socketMotorista, "DADOS_INVALIDOS", 15, 0);
        return;
    }

    pthread_mutex_lock(&loginMotoristaMutex);
    rewind(arquivo);

    while(fgets(dadosLogin, sizeof(dadosLogin), arquivo) != NULL) {
        cJSON *dadosJson = cJSON_Parse(dadosLogin);
        if(dadosJson != NULL) {
            char *email = cJSON_GetStringValue(cJSON_GetObjectItem(dadosJson, "email"));
            char *enderecoExistente = cJSON_GetStringValue(cJSON_GetObjectItem(dadosJson, "enderecoEthereum"));
            if (email != NULL && strcmp(email, emailBuscado) == 0) {
                send(socketMotorista, "EMAIL_JA_CADASTRADO", 19, 0);
                emailEncontrado = 1;
                cJSON_Delete(dadosJson);
                break;
            }
            if (enderecoEthereum != NULL && enderecoExistente != NULL &&
                strcasecmp(enderecoEthereum, enderecoExistente) == 0) {
                send(socketMotorista, "CARTEIRA_JA_VINCULADA", 21, 0);
                emailEncontrado = 1;
                cJSON_Delete(dadosJson);
                break;
            }
            }
        cJSON_Delete(dadosJson);
        }
        if (!emailEncontrado) {
            char *saida = cJSON_PrintUnformatted(jsonLogin);
            log_mensagem(LOG_INFO, "Novo motorista cadastrado - Nome: %s | Email: %s", nome, emailBuscado);
            fprintf(arquivo, "%s\n", saida);
            fflush(arquivo);
            send(socketMotorista, "CADASTRO_REALIZADO", 18, 0);
            free(saida);
        }
    pthread_mutex_unlock(&loginMotoristaMutex);
}

static int enviarTudo(int socket, const char *dados, size_t tamanho);
static const char *rawDe(cJSON *req);
static int repassarRaw(const char *raw, cJSON **resp);

/* envia um objeto JSON inteiro (loop de send) */
static void enviarJsonSocket(int socket, cJSON *obj) {
    char *txt = cJSON_PrintUnformatted(obj);
    if (txt) { enviarTudo(socket, txt, strlen(txt)); free(txt); }
}

/* carteira Ethereum cadastrada pelo motorista (vinda do cadastro; a chave privada nunca chega ao servidor) */
static int walletDoMotorista(const char *email, char *saida) {
    int achou = 0;
    if (!email) return 0;
    pthread_mutex_lock(&loginMotoristaMutex);
    FILE *f = fopen("dados/loginMotorista.json", "r");
    if (f) {
        char linha[4096];
        while (!achou && fgets(linha, sizeof(linha), f)) {
            cJSON *j = cJSON_Parse(linha);
            if (!j) continue;
            const char *e = cJSON_GetStringValue(cJSON_GetObjectItem(j, "email"));
            const char *w = cJSON_GetStringValue(cJSON_GetObjectItem(j, "enderecoEthereum"));
            if (e && w && strcmp(e, email) == 0 && carteira_endereco_validar(w)) { snprintf(saida, 43, "%s", w); achou = 1; }
            cJSON_Delete(j);
        }
        fclose(f);
    }
    pthread_mutex_unlock(&loginMotoristaMutex);
    return achou;
}

/* "dd/mm/aaaa" + "HH:MM" no fuso do consórcio (TZ_OFFSET_HORAS, padrão -3: Bahia) -> Unix timestamp UTC */
static int calcularPartidaEpoch(const char *data, const char *hora, unsigned long long *epoch) {
    int d, m, a, h, mi;
    if (!data || !hora || sscanf(data, "%d/%d/%d", &d, &m, &a) != 3 || sscanf(hora, "%d:%d", &h, &mi) != 2) return 0;
    if (a < 2000 || m < 1 || m > 12 || d < 1 || d > 31 || h < 0 || h > 23 || mi < 0 || mi > 59) return 0;
    struct tm tmv; memset(&tmv, 0, sizeof(tmv));
    tmv.tm_year = a - 1900; tmv.tm_mon = m - 1; tmv.tm_mday = d; tmv.tm_hour = h; tmv.tm_min = mi;
    time_t t = timegm(&tmv);
    const char *tz = getenv("TZ_OFFSET_HORAS");
    int off = (tz && *tz) ? atoi(tz) : -3;
    if (t < 0) return 0;
    *epoch = (unsigned long long)t - (long long)off * 3600LL;
    return 1;
}

int cadastrarTrecho(cJSON *jsonLogin, int socketMotorista){
    if (mapa == NULL) {
        printf("Mapa nao carregado. Nao e possivel cadastrar trecho.\n");
        send(socketMotorista, "MAPA_NAO_CARREGADO", 18, 0);
        return 0;
    }

    char *emailMotorista = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "emailMotorista"));
    char *nomeMotorista = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "nome"));
    char *origem = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "origem"));
    char *destino = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "destino"));
    int capacidade = cJSON_GetNumberValue(cJSON_GetObjectItem(jsonLogin, "capacidade"));
    char *data = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "data"));
    char *hora = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "hora"));
    float preco = cJSON_GetNumberValue(cJSON_GetObjectItem(jsonLogin, "preco"));
    cJSON *arrayClientes = cJSON_GetObjectItem(jsonLogin, "clientes");
    cJSON *arrayNomesClientes = cJSON_GetObjectItem(jsonLogin, "nomesClientes");

    if (nomeMotorista == NULL || emailMotorista == NULL || origem == NULL || destino == NULL || data == NULL || hora == NULL) {
        send(socketMotorista, "FALHA_CADASTRO_TRECHO", 21, 0);
        return 0;
    }

    char walletMotorista[43] = {0};
    unsigned long long partidaEpoch = 0;
    if (vjchain_habilitado()) {
        if (!walletDoMotorista(emailMotorista, walletMotorista)) {
            send(socketMotorista, "CARTEIRA_NAO_VINCULADA", 22, 0);
            return 0;
        }
        if (capacidade < 1 || capacidade > 60 || !(preco > 0.0f) || !calcularPartidaEpoch(data, hora, &partidaEpoch) ||
            partidaEpoch <= (unsigned long long)time(NULL) + 30) {
            send(socketMotorista, "FALHA_CADASTRO_TRECHO", 21, 0);
            return 0;
        }
    }

    //verifica se tem caminho pelo grafo do mapa
    if (existeCaminhoBFSPorNome(mapa, origem, destino)) {

        //pega um id novo (já gravado no arquivo de id)
        int meuIdTrecho = reservarIdsTrecho(1);

        cJSON *trecho = cJSON_CreateObject();
        cJSON_AddNumberToObject(trecho, "idTrecho", meuIdTrecho);
        cJSON_AddStringToObject(trecho, "nomeMotorista", nomeMotorista);
        cJSON_AddStringToObject(trecho, "emailMotorista", emailMotorista);
        cJSON_AddStringToObject(trecho, "origem", origem);
        cJSON_AddStringToObject(trecho, "destino", destino);
        cJSON_AddStringToObject(trecho, "data", data);
        cJSON_AddStringToObject(trecho, "hora", hora);
        cJSON_AddNumberToObject(trecho, "capacidade", capacidade);
        cJSON_AddNumberToObject(trecho, "capacidadeTotal", capacidade);
        cJSON_AddNumberToObject(trecho, "preco", preco);
        cJSON_AddItemToObject(trecho, "clientes", arrayClientes != NULL ? cJSON_Duplicate(arrayClientes, 1) : cJSON_CreateArray());
        cJSON_AddItemToObject(trecho, "nomesClientes", arrayNomesClientes != NULL ? cJSON_Duplicate(arrayNomesClientes, 1) : cJSON_CreateArray());
        if (vjchain_habilitado()) {
            /* O trecho só passa a existir para o consórcio depois do cadastro ASSINADO no ledger. */
            cJSON_AddStringToObject(trecho, "statusChain", "PENDENTE");
            cJSON_AddStringToObject(trecho, "walletMotorista", walletMotorista);
            char ep[32]; snprintf(ep, sizeof(ep), "%llu", partidaEpoch);
            cJSON_AddStringToObject(trecho, "partidaEpoch", ep);
        }

        //grava o trecho no arquivo próprio, protegido pelo mutex do trecho
        int gravou = 0;
        pthread_mutex_t *mutexTrecho = obterMutexTrecho(meuIdTrecho);
        if (mutexTrecho != NULL) {
            pthread_mutex_lock(mutexTrecho);
            gravou = gravarTrechoNoLock(meuIdTrecho, trecho);
            pthread_mutex_unlock(mutexTrecho);
        }
        cJSON_Delete(trecho);

        if (!gravou) {
            log_mensagem(LOG_ERROR, "Falha ao gravar o arquivo do trecho ID %d", meuIdTrecho);
            send(socketMotorista, "FALHA_CADASTRO_TRECHO", 21, 0);
            return 0;
        }

        ajustarContadorTrechos(1);

        log_mensagem(LOG_INFO, "Trecho ID %d cadastrado por %s (%s -> %s)", meuIdTrecho, nomeMotorista, origem, destino);
        if (vjchain_habilitado()) {
            /* Devolve ao motorista tudo que ele precisa para ASSINAR o registerTrecho; nada vale sem a assinatura dele. */
            cJSON *r = cJSON_CreateObject();
            cJSON_AddStringToObject(r, "status", "TRECHO_AGUARDA_ASSINATURA");
            cJSON_AddNumberToObject(r, "idTrecho", meuIdTrecho);
            cJSON_AddNumberToObject(r, "empresaId", consorcioEmpresaId());
            cJSON_AddStringToObject(r, "origem", origem);
            cJSON_AddStringToObject(r, "destino", destino);
            char ep[32], pr[32];
            snprintf(ep, sizeof(ep), "%llu", partidaEpoch);
            snprintf(pr, sizeof(pr), "%.2f", preco);
            cJSON_AddStringToObject(r, "partidaEpoch", ep);
            cJSON_AddNumberToObject(r, "capacidade", capacidade);
            cJSON_AddStringToObject(r, "precoVJT", pr);
            enviarJsonSocket(socketMotorista, r);
            cJSON_Delete(r);
            return 1;
        }
        send(socketMotorista, "TRECHO_CADASTRADO", 17, 0);
        return 1;
    } else {
        send(socketMotorista, "FALHA_CADASTRO_TRECHO", 21, 0);
        return 0;
    }
}

//função para pegar os trechos de um motorista dos arquivos e retornar para o motorista
void listar_trechos(cJSON *jsonLogin, int socketMotorista){
    cJSON *arrayResposta = cJSON_CreateArray();
    char *nomeMotorista = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "nome"));
    char *emailMotorista = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "email"));

    log_mensagem(LOG_INFO, "Busca de trechos feito pelo motorista: %s", emailMotorista);

    int limite = lerLimiteIdTrechos();
    for (int i = 0; i < limite; i++) {
        cJSON *trechosJson = lerTrecho(i);
        if (trechosJson == NULL) continue;

        int id = cJSON_GetNumberValue(cJSON_GetObjectItem(trechosJson, "idTrecho"));
        char *nomeMotoristaTrecho = cJSON_GetStringValue(cJSON_GetObjectItem(trechosJson, "nomeMotorista"));
        char *cidadeOrigem = cJSON_GetStringValue(cJSON_GetObjectItem(trechosJson, "origem"));
        char *cidadeDestino = cJSON_GetStringValue(cJSON_GetObjectItem(trechosJson, "destino"));
        int capacidade = cJSON_GetNumberValue(cJSON_GetObjectItem(trechosJson, "capacidade"));
        char *data = cJSON_GetStringValue(cJSON_GetObjectItem(trechosJson, "data"));
        char *hora = cJSON_GetStringValue(cJSON_GetObjectItem(trechosJson, "hora"));
        float preco = cJSON_GetNumberValue(cJSON_GetObjectItem(trechosJson, "preco"));
        cJSON *arrayNomesClientes = cJSON_GetObjectItem(trechosJson, "nomesClientes");
        char *emailMotoristaTrecho = cJSON_GetStringValue(cJSON_GetObjectItem(trechosJson, "emailMotorista"));

        if (nomeMotoristaTrecho != NULL && nomeMotorista != NULL && emailMotorista != NULL && emailMotoristaTrecho != NULL
            && strcmp(nomeMotorista, nomeMotoristaTrecho) == 0 && strcmp(emailMotorista, emailMotoristaTrecho) == 0) {
            cJSON *item = cJSON_CreateObject();
            cJSON_AddNumberToObject(item, "id", id);
            cJSON_AddStringToObject(item, "origem", cidadeOrigem);
            cJSON_AddStringToObject(item, "destino", cidadeDestino);
            cJSON_AddNumberToObject(item, "capacidade", capacidade);
            cJSON_AddStringToObject(item, "data", data);
            cJSON_AddStringToObject(item, "hora", hora);
            cJSON_AddNumberToObject(item, "preco", preco);
            cJSON_AddItemToObject(item, "nomesClientes", cJSON_Duplicate(arrayNomesClientes, 1));
            const char *tidc = cJSON_GetStringValue(cJSON_GetObjectItem(trechosJson, "trechoIdChain"));
            if (tidc) cJSON_AddStringToObject(item, "trechoIdChain", tidc);
            if (cJSON_GetObjectItem(trechosJson, "statusChain")) cJSON_AddStringToObject(item, "statusChain", "PENDENTE");
            cJSON_AddItemToArray(arrayResposta, item);
        }
        cJSON_Delete(trechosJson);
    }
    char *resposta = cJSON_PrintUnformatted(arrayResposta);
    send(socketMotorista, resposta, strlen(resposta), 0);
    free(resposta);
    cJSON_Delete(arrayResposta);
}

//função para acessar o arquivo de login e verificar se o email e senha estão certos
void loginMotorista(cJSON *jsonLogin, int socketMotorista, FILE *arquivo){
    int emailEncontrado = 0;
    char dadosLogin[1024] = {0};
    char *emailBuscado = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "email"));
    char *senhaBuscada = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "senha"));

    if (emailBuscado == NULL || senhaBuscada == NULL) {
        send(socketMotorista, "DADOS_INVALIDOS", 15, 0);
        return;
    }

    pthread_mutex_lock(&loginMotoristaMutex);
    rewind(arquivo);

    while(fgets(dadosLogin, sizeof(dadosLogin), arquivo) != NULL) {
        cJSON *dadosJson = cJSON_Parse(dadosLogin);
        if(dadosJson != NULL) {
        char *email = cJSON_GetStringValue(cJSON_GetObjectItem(dadosJson, "email"));
        char *senha = cJSON_GetStringValue(cJSON_GetObjectItem(dadosJson, "senha"));
        if (strcmp(email, emailBuscado) == 0 && strcmp(senha, senhaBuscada) == 0) {
            char *nome = cJSON_GetStringValue(cJSON_GetObjectItem(dadosJson,"nome"));
            char *enderecoEthereum = cJSON_GetStringValue(cJSON_GetObjectItem(dadosJson,"enderecoEthereum"));
            cJSON *respostaJson = cJSON_CreateObject();
            if (respostaJson != NULL){
                if (nome != NULL) cJSON_AddStringToObject(respostaJson,"nome", nome);
                cJSON_AddStringToObject(respostaJson,"enderecoEthereum",
                                        enderecoEthereum != NULL ? enderecoEthereum : "");
            }
            char *resposta = cJSON_PrintUnformatted(respostaJson);
                log_mensagem(LOG_INFO, "Motorista logado - Nome: %s | Email: %s", nome, emailBuscado);
                send(socketMotorista, resposta, strlen(resposta), 0);
                emailEncontrado = 1;
                cJSON_Delete(respostaJson);
                break;
                }
            }
        cJSON_Delete(dadosJson);
        }
        if (!emailEncontrado) {
            log_mensagem(LOG_WARN, "Falha de autenticação para o email: %s", emailBuscado);
            send(socketMotorista, "NAO_AUTENTICADO", 15, 0);
        }
    pthread_mutex_unlock(&loginMotoristaMutex);
}

//Função auxiliar: lê avisos/avisos.json e devolve o objeto cJSON (chave = email, valor = array de avisos)
//Se o arquivo não existe ou está vazio, devolve um objeto vazio. Retorna 1 em sucesso e 0 em erro.
//Deve ser chamada com avisosMutex travado. Quem chamar deve liberar *raiz com cJSON_Delete.
static int carregarAvisos(cJSON **raiz) {
    *raiz = NULL;
    FILE *arquivo = fopen("Avisos/avisos.json", "r");
    if (arquivo != NULL) {
        fseek(arquivo, 0, SEEK_END);
        long tamanho = ftell(arquivo);
        rewind(arquivo);

        if (tamanho > 0) {
            char *conteudo = malloc(tamanho + 1);
            if (conteudo == NULL) {
                log_mensagem(LOG_ERROR, "Falha de memória ao ler arquivo de avisos");
                fclose(arquivo);
                return 0;
            }
            size_t lidos = fread(conteudo, 1, tamanho, arquivo);
            conteudo[lidos] = '\0';
            *raiz = cJSON_Parse(conteudo);
            free(conteudo);

            //não devolve nada se o arquivo estiver corrompido, para ninguém sobrescrevê-lo e perder avisos
            if (*raiz == NULL || !cJSON_IsObject(*raiz)) {
                log_mensagem(LOG_ERROR, "Arquivo de avisos com formato invalido");
                cJSON_Delete(*raiz);
                *raiz = NULL;
                fclose(arquivo);
                return 0;
            }
        }
        fclose(arquivo);
    }

    if (*raiz == NULL) {
        *raiz = cJSON_CreateObject();
        if (*raiz == NULL) {
            log_mensagem(LOG_ERROR, "Falha ao criar objeto JSON de avisos");
            return 0;
        }
    }
    return 1;
}

//Função auxiliar: grava o objeto em avisos/avisos.json usando um arquivo temporário (avisos.tmp) e rename,
//para nunca deixar o JSON pela metade. Retorna 1 em sucesso e 0 em erro. Chamar com avisosMutex travado.
static int salvarAvisos(cJSON *raiz) {
    char *saida = cJSON_Print(raiz);
    if (saida == NULL) {
        log_mensagem(LOG_ERROR, "Falha ao gerar string JSON dos avisos");
        return 0;
    }

    int ok = 0;
    FILE *temp = fopen("Avisos/avisos.tmp", "w");
    if (temp == NULL) {
        log_mensagem(LOG_ERROR, "Falha ao abrir arquivo temporario de avisos para escrita");
    } else {
        ok = (fprintf(temp, "%s\n", saida) >= 0);
        ok = (fclose(temp) == 0) && ok;
        if (ok && rename("Avisos/avisos.tmp", "Avisos/avisos.json") != 0) {
            ok = 0;
        }
        if (!ok) {
            log_mensagem(LOG_ERROR, "Falha ao gravar arquivo de avisos");
            remove("Avisos/avisos.tmp");
        }
    }
    free(saida);
    return ok;
}

//Função auxiliar: envia o buffer inteiro (send pode enviar menos bytes do que o pedido). Retorna 1 em sucesso.
static int enviarTudo(int socket, const char *dados, size_t tamanho) {
    size_t enviados = 0;
    while (enviados < tamanho) {
        ssize_t n = send(socket, dados + enviados, tamanho - enviados, MSG_NOSIGNAL);
        if (n <= 0) return 0;
        enviados += (size_t)n;
    }
    return 1;
}

//Função para adicionar no arquivo de avisos os trechos removidos
void adicionarAvisoTrechoRemovido(cJSON *trechoJson) {
    char *origem = cJSON_GetStringValue(cJSON_GetObjectItem(trechoJson, "origem"));
    char *destino = cJSON_GetStringValue(cJSON_GetObjectItem(trechoJson, "destino"));
    char *data = cJSON_GetStringValue(cJSON_GetObjectItem(trechoJson, "data"));
    char *hora = cJSON_GetStringValue(cJSON_GetObjectItem(trechoJson, "hora"));
    char *nomeMotorista = cJSON_GetStringValue(cJSON_GetObjectItem(trechoJson, "nomeMotorista"));
    cJSON *clientesArray = cJSON_GetObjectItem(trechoJson, "clientes");

    if (origem == NULL || destino == NULL || data == NULL || hora == NULL || nomeMotorista == NULL ||
        clientesArray == NULL || !cJSON_IsArray(clientesArray)) {
        log_mensagem(LOG_ERROR, "Falha ao adicionar aviso de trecho removido: dados incompletos");
        return;
    }

    int n = cJSON_GetArraySize(clientesArray);
    if (n == 0) {
        return; //nenhum cliente reservou esse trecho, não há ninguém para avisar
    }

    pthread_mutex_lock(&avisosMutex);

    //1. Lê o arquivo de avisos (ou cria um objeto vazio se ainda não existir)
    cJSON *raiz = NULL;
    if (!carregarAvisos(&raiz)) {
        log_mensagem(LOG_ERROR, "Aviso de trecho removido nao adicionado");
        pthread_mutex_unlock(&avisosMutex);
        return;
    }

    //2. Para cada cliente do trecho, adiciona o aviso no array da chave com o email dele
    int adicionados = 0;
    for (int i = 0; i < n; i++) {
        char *emailCliente = cJSON_GetStringValue(cJSON_GetArrayItem(clientesArray, i));
        if (emailCliente == NULL) {
            log_mensagem(LOG_WARN, "Falha ao adicionar aviso de trecho removido para cliente: email nulo");
            continue;
        }

        cJSON *listaAvisos = cJSON_GetObjectItemCaseSensitive(raiz, emailCliente);
        if (listaAvisos == NULL || !cJSON_IsArray(listaAvisos)) {
            //email ainda não existe no arquivo: cria a chave com um array novo
            if (listaAvisos != NULL) {
                cJSON_DeleteItemFromObjectCaseSensitive(raiz, emailCliente);
            }
            listaAvisos = cJSON_CreateArray();
            if (listaAvisos == NULL) continue;
            cJSON_AddItemToObject(raiz, emailCliente, listaAvisos);
        }
        //se o email já existe, apenas acrescenta o novo aviso no array existente

        cJSON *aviso = cJSON_CreateObject();
        if (aviso == NULL) continue;
        cJSON_AddStringToObject(aviso, "nomeMotorista", nomeMotorista);
        cJSON_AddStringToObject(aviso, "origem", origem);
        cJSON_AddStringToObject(aviso, "destino", destino);
        cJSON_AddStringToObject(aviso, "data", data);
        cJSON_AddStringToObject(aviso, "hora", hora);
        cJSON_AddItemToArray(listaAvisos, aviso);
        adicionados++;
    }

    //3. Grava de volta no arquivo de avisos (avisos.tmp + rename, independente dos arquivos dos trechos)
    if (salvarAvisos(raiz)) {
        log_mensagem(LOG_INFO, "Aviso de trecho removido adicionado para %d cliente(s): %s -> %s em %s %s pelo motorista %s",
                     adicionados, origem, destino, data, hora, nomeMotorista);
    }

    cJSON_Delete(raiz);
    pthread_mutex_unlock(&avisosMutex);
}

//Função para retornar ao cliente os avisos de trechos removidos
//Requisição: {"classe":"Cliente","acao":"listar_avisos","email":"cliente@email.com"}
//Resposta: array JSON com os avisos do cliente (ou "[]" se não houver nenhum)
//Erros: "EMAIL_INVALIDO" (requisição sem email) e "FALHA_LER_AVISOS" (arquivo ilegível)
void listarAvisosCliente(cJSON *jsonLogin, int socketCliente) {
    char *emailCliente = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "email"));
    if (emailCliente == NULL) {
        emailCliente = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "emailCliente"));
    }
    if (emailCliente == NULL) {
        log_mensagem(LOG_WARN, "Consulta de avisos sem email do cliente");
        send(socketCliente, "EMAIL_INVALIDO", 14, 0);
        return;
    }

    pthread_mutex_lock(&avisosMutex);

    cJSON *raiz = NULL;
    if (!carregarAvisos(&raiz)) {
        pthread_mutex_unlock(&avisosMutex);
        send(socketCliente, "FALHA_LER_AVISOS", 16, 0);
        return;
    }

    //a chave do objeto é o email do cliente; o valor é o array de avisos dele
    cJSON *listaAvisos = cJSON_GetObjectItemCaseSensitive(raiz, emailCliente);
    int temAvisos = (listaAvisos != NULL && cJSON_IsArray(listaAvisos));

    char *resposta = temAvisos ? cJSON_PrintUnformatted(listaAvisos) : strdup("[]");
    if (resposta == NULL) {
        log_mensagem(LOG_ERROR, "Falha ao gerar resposta de avisos para o cliente: %s", emailCliente);
        cJSON_Delete(raiz);
        pthread_mutex_unlock(&avisosMutex);
        send(socketCliente, "FALHA_LER_AVISOS", 16, 0);
        return;
    }

    int enviou = enviarTudo(socketCliente, resposta, strlen(resposta));
    log_mensagem(LOG_INFO, "Consulta de avisos - Cliente: %s | Avisos enviados: %d", emailCliente,
                 temAvisos ? cJSON_GetArraySize(listaAvisos) : 0);

    //só apaga os avisos do arquivo se eles realmente foram enviados, para o cliente não perdê-los
    if (REMOVER_AVISOS_APOS_ENVIO && enviou && temAvisos) {
        cJSON_DeleteItemFromObjectCaseSensitive(raiz, emailCliente);
        salvarAvisos(raiz);
    }

    free(resposta);
    cJSON_Delete(raiz);
    pthread_mutex_unlock(&avisosMutex);
}

//definida mais abaixo, junto com o restante do código de itinerários
void removerItinerariosDoTrecho(int idTrechoCancelado);

//função para cancelar trecho de um motorista
void cancelarTrechoMotorista(cJSON *jsonLogin, int socketMotorista){
    int idSelecionado = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(jsonLogin, "idSelecionado"));
    char *nomeMotorista = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "nome"));
    char *emailMotorista = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "email"));
    if (emailMotorista == NULL){
        log_mensagem(LOG_ERROR, "Falha ao cancelar trecho do motorista %s -> email nulo", nomeMotorista ? nomeMotorista : "(desconhecido)");
        send(socketMotorista, "TRECHO_NAO_ENCONTRADO", 21, 0);
        return;
    }

    pthread_mutex_t *mutexTrecho = obterMutexTrecho(idSelecionado);
    if (mutexTrecho == NULL) {
        send(socketMotorista, "TRECHO_NAO_ENCONTRADO", 21, 0);
        return;
    }

    if (vjchain_habilitado()) {
        /* O cancelamento vale primeiro NO LEDGER (assinado pela carteira do motorista). Só depois a empresa desfaz o
         * que é local; o reembolso integral dos passageiros é executado pela própria rede. */
        cJSON *tl = lerTrecho(idSelecionado);
        const char *tidChain = tl ? cJSON_GetStringValue(cJSON_GetObjectItem(tl, "trechoIdChain")) : NULL;
        const char *donoEmail = tl ? cJSON_GetStringValue(cJSON_GetObjectItem(tl, "emailMotorista")) : NULL;
        if (!tidChain || !donoEmail || strcmp(donoEmail, emailMotorista) != 0) {
            cJSON_Delete(tl);
            send(socketMotorista, "TRECHO_NAO_ENCONTRADO", 21, 0);
            return;
        }
        const char *raw = rawDe(jsonLogin);
        char tidCopia[67]; snprintf(tidCopia, sizeof(tidCopia), "%s", tidChain);
        cJSON_Delete(tl);
        if (!raw) { send(socketMotorista, "ASSINATURA_NECESSARIA", 21, 0); return; }
        cJSON *rel = NULL;
        int ok = repassarRaw(raw, &rel);
        cJSON_Delete(rel);
        if (!ok) {   /* talvez já esteja cancelado no ledger (repetição do pedido) */
            cJSON *q = cJSON_CreateObject();
            cJSON_AddStringToObject(q, "consulta", "trecho");
            cJSON_AddStringToObject(q, "id", tidCopia);
            cJSON *c = vjchain_consultar(q);
            const char *stc = cJSON_GetStringValue(cJSON_GetObjectItem(c, "status"));
            ok = stc && strcmp(stc, "CANCELADO") == 0;
            cJSON_Delete(q); cJSON_Delete(c);
        }
        if (!ok) { send(socketMotorista, "FALHA_CANCELAMENTO_CHAIN", 24, 0); return; }
    }

    /* Primeiro marca o trecho como cancelando e coleta as transações que o utilizam.
       Isso impede que uma nova confirmação reserve o trecho durante a compensação. */
    char **transacoes = NULL;
    int nTransacoes = 0, marcado = 0;
    pthread_mutex_lock(mutexTrecho);
    cJSON *trechoJson = lerTrechoNoLock(idSelecionado);
    if (trechoJson != NULL) {
        const char *nomeTrecho = cJSON_GetStringValue(cJSON_GetObjectItem(trechoJson, "nomeMotorista"));
        const char *emailTrecho = cJSON_GetStringValue(cJSON_GetObjectItem(trechoJson, "emailMotorista"));
        if (nomeMotorista && emailTrecho && nomeTrecho &&
            strcmp(nomeMotorista, nomeTrecho) == 0 && strcmp(emailMotorista, emailTrecho) == 0 &&
            !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(trechoJson, "cancelando"))) {
            cJSON *reservas = cJSON_GetObjectItemCaseSensitive(trechoJson, "reservas");
            cJSON *bloqueios = cJSON_GetObjectItemCaseSensitive(trechoJson, "bloqueios");
            int nReservas = cJSON_IsArray(reservas) ? cJSON_GetArraySize(reservas) : 0;
            int nBloqueios = cJSON_IsArray(bloqueios) ? cJSON_GetArraySize(bloqueios) : 0;
            int total = nReservas + nBloqueios;
            if (total > 0) transacoes = calloc((size_t)total, sizeof(char *));
            int memoriaOk = (total == 0 || transacoes != NULL);
            /* Importante: PREPARED ainda está em bloqueios, não em reservas.
               O motorista precisa cancelar também essas transações antes de excluir o trecho. */
            cJSON *fontes[] = { reservas, bloqueios };
            for (size_t f = 0; f < sizeof(fontes) / sizeof(fontes[0]) && memoriaOk; f++) {
                cJSON *it;
                cJSON_ArrayForEach(it, fontes[f]) {
                    const char *tx = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "tx"));
                    if (!tx || !*tx) continue;
                    int repetida = 0;
                    for (int j = 0; j < nTransacoes; j++)
                        if (strcmp(transacoes[j], tx) == 0) { repetida = 1; break; }
                    if (!repetida) {
                        char *copiaTx = strdup(tx);
                        if (!copiaTx) { memoriaOk = 0; break; }
                        transacoes[nTransacoes++] = copiaTx;
                    }
                }
            }
            if (memoriaOk) {
                cJSON_DeleteItemFromObjectCaseSensitive(trechoJson, "cancelando");
                cJSON_AddBoolToObject(trechoJson, "cancelando", 1);
                marcado = gravarTrechoNoLock(idSelecionado, trechoJson);
            }
        }
        cJSON_Delete(trechoJson);
    }
    pthread_mutex_unlock(mutexTrecho);

    if (!marcado) {
        for (int i = 0; i < nTransacoes; i++) free(transacoes[i]);
        free(transacoes);
        send(socketMotorista, "TRECHO_NAO_ENCONTRADO", 21, 0);
        return;
    }

    int cancelamentoAceito = 1;
    for (int i = 0; i < nTransacoes; i++) {
        int rc = consorcioCancelarItinerarioTx(transacoes[i], "motorista cancelou um trecho participante");
        if (rc == 0) {
            cancelamentoAceito = 0;
            log_mensagem(LOG_ERROR, "Trecho %d: nao foi possivel coordenar o cancelamento da tx %s", idSelecionado, transacoes[i]);
        }
        free(transacoes[i]);
    }
    free(transacoes);

    if (!cancelamentoAceito) {
        /* Não remove o trecho se não foi possível contactar algum coordenador. */
        pthread_mutex_lock(mutexTrecho);
        trechoJson = lerTrechoNoLock(idSelecionado);
        if (trechoJson != NULL) {
            cJSON_DeleteItemFromObjectCaseSensitive(trechoJson, "cancelando");
            gravarTrechoNoLock(idSelecionado, trechoJson);
            cJSON_Delete(trechoJson);
        }
        pthread_mutex_unlock(mutexTrecho);
        send(socketMotorista, "EMPRESA_INDISPONIVEL", 20, 0);
        return;
    }

    /* A decisão de cancelar cada itinerário já está gravada nos respectivos coordenadores. */
    int trechoRemovido = 0;
    pthread_mutex_lock(mutexTrecho);
    trechoJson = lerTrechoNoLock(idSelecionado);
    if (trechoJson != NULL) {
        char caminho[128];
        caminhoTrecho(idSelecionado, caminho, sizeof(caminho));
        if (remove(caminho) == 0) {
            adicionarAvisoTrechoRemovido(trechoJson);
            log_mensagem(LOG_INFO, "Trecho ID %d cancelado pelo motorista %s; %d transacao(oes) de itinerario coordenadas",
                         idSelecionado, emailMotorista, nTransacoes);
            trechoRemovido = 1;
        } else {
            perror("Erro ao remover o arquivo do trecho");
        }
        cJSON_Delete(trechoJson);
    }
    pthread_mutex_unlock(mutexTrecho);

    if (trechoRemovido) {
        ajustarContadorTrechos(-1);
        /* Compatibilidade com itinerários antigos sem registro 2PC. */
        removerItinerariosDoTrecho(idSelecionado);
        send(socketMotorista, "TRECHO_CANCELADO", 16, 0);
    } else {
        send(socketMotorista, "TRECHO_NAO_ENCONTRADO", 21, 0);
    }
}

//função para um motorista cadastrar sua rota informando os trechos
void cadastrarRota(cJSON *jsonLogin, int socketMotorista){
    char *nomeMotorista = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "nome"));
    cJSON *trechosArray = cJSON_GetObjectItem(jsonLogin, "trechos");

    if (mapa == NULL) {
        send(socketMotorista, "MAPA_NAO_CARREGADO", 18, 0);
        return;
    }
    if (trechosArray == NULL || !cJSON_IsArray(trechosArray) || nomeMotorista == NULL) {
        send(socketMotorista, "ROTA_INVALIDA", 13, 0);
        return;
    }

    int totalTrechos = cJSON_GetArraySize(trechosArray);
    if (totalTrechos == 0) {
        send(socketMotorista, "ROTA_INVALIDA", 13, 0);
        return;
    }

    char *destinoAnterior = NULL;
    for (int i = 0; i < totalTrechos; i++) {
        cJSON *trecho = cJSON_GetArrayItem(trechosArray, i);
        if (trecho == NULL){
            send(socketMotorista, "FALHA_CADASTRO_ROTA", 19, 0);
            return;
        }
        char *origem = cJSON_GetStringValue(cJSON_GetObjectItem(trecho, "origem"));
        char *destino = cJSON_GetStringValue(cJSON_GetObjectItem(trecho, "destino"));
        char *data = cJSON_GetStringValue(cJSON_GetObjectItem(trecho, "data"));
        char *hora = cJSON_GetStringValue(cJSON_GetObjectItem(trecho, "hora"));
        char *email = cJSON_GetStringValue(cJSON_GetObjectItem(trecho, "emailMotorista"));

        if (origem == NULL || destino == NULL || data == NULL || hora == NULL || email == NULL) {
            send(socketMotorista, "ROTA_INVALIDA", 13, 0);
            return;
        }
        if (!existeCaminhoBFSPorNome(mapa, origem, destino)) {
            send(socketMotorista, "FALHA_CADASTRO_ROTA", 19, 0);
            return;
        }

        if (destinoAnterior != NULL && strcmp(origem, destinoAnterior) != 0) {
            send(socketMotorista, "ROTA_DESCONECTADA", 17, 0);
            return;
        }
        destinoAnterior = destino;
    }

    //reserva de uma vez todos os ids da rota (gravados no arquivo de id)
    int primeiroId = reservarIdsTrecho(totalTrechos);
    int gravados = 0;
    int falhou = 0;

    for (int i = 0; i < totalTrechos; i++) {
        cJSON *trechoOrigem = cJSON_GetArrayItem(trechosArray, i);
        char *origem = cJSON_GetStringValue(cJSON_GetObjectItem(trechoOrigem, "origem"));
        char *destino = cJSON_GetStringValue(cJSON_GetObjectItem(trechoOrigem, "destino"));
        char *data = cJSON_GetStringValue(cJSON_GetObjectItem(trechoOrigem, "data"));
        char *hora = cJSON_GetStringValue(cJSON_GetObjectItem(trechoOrigem, "hora"));
        int capacidade = cJSON_GetNumberValue(cJSON_GetObjectItem(trechoOrigem, "capacidade"));
        float preco = cJSON_GetNumberValue(cJSON_GetObjectItem(trechoOrigem, "preco"));
        char *email = cJSON_GetStringValue(cJSON_GetObjectItem(trechoOrigem, "emailMotorista"));
        int idAtual = primeiroId + i;

        cJSON *trechoSalvar = cJSON_CreateObject();
        cJSON_AddNumberToObject(trechoSalvar, "idTrecho", idAtual);
        cJSON_AddStringToObject(trechoSalvar, "nomeMotorista", nomeMotorista);
        cJSON_AddStringToObject(trechoSalvar, "emailMotorista", email);
        cJSON_AddStringToObject(trechoSalvar, "origem", origem);
        cJSON_AddStringToObject(trechoSalvar, "destino", destino);
        cJSON_AddStringToObject(trechoSalvar, "data", data);
        cJSON_AddStringToObject(trechoSalvar, "hora", hora);
        cJSON_AddNumberToObject(trechoSalvar, "capacidade", capacidade);
        cJSON_AddNumberToObject(trechoSalvar, "capacidadeTotal", capacidade);
        cJSON_AddNumberToObject(trechoSalvar, "preco", preco);

        cJSON *arrayClientesVazio = cJSON_CreateArray();
        cJSON *arrayNomesClientesVazio = cJSON_CreateArray();
        cJSON_AddItemToObject(trechoSalvar, "nomesClientes", arrayNomesClientesVazio);
        cJSON_AddItemToObject(trechoSalvar, "clientes", arrayClientesVazio);

        int ok = 0;
        pthread_mutex_t *mutexTrecho = obterMutexTrecho(idAtual);
        if (mutexTrecho != NULL) {
            pthread_mutex_lock(mutexTrecho);
            ok = gravarTrechoNoLock(idAtual, trechoSalvar);
            pthread_mutex_unlock(mutexTrecho);
        }
        cJSON_Delete(trechoSalvar);

        if (!ok) {
            falhou = 1;
            break;
        }
        gravados++;
    }

    if (falhou) {
        //desfaz os trechos já gravados, para a rota não ficar cadastrada pela metade
        for (int i = 0; i < gravados; i++) {
            int idAtual = primeiroId + i;
            pthread_mutex_t *mutexTrecho = obterMutexTrecho(idAtual);
            if (mutexTrecho == NULL) continue;
            char caminho[128];
            caminhoTrecho(idAtual, caminho, sizeof(caminho));
            pthread_mutex_lock(mutexTrecho);
            remove(caminho);
            pthread_mutex_unlock(mutexTrecho);
        }
        log_mensagem(LOG_ERROR, "Falha ao gravar a rota do motorista %s; trechos ja gravados foram desfeitos", nomeMotorista);
        send(socketMotorista, "FALHA_CADASTRO_ROTA", 19, 0);
        return;
    }

    ajustarContadorTrechos(totalTrechos);
    log_mensagem(LOG_INFO, "Rota (multi-trechos) cadastrada por %s | Total de trechos: %d", nomeMotorista, totalTrechos);
    send(socketMotorista, "ROTA_CADASTRADA", 16, 0);
}

//função para tratar todas as ações do motorista
/* ===================== BLOCKCHAIN: ações TCP comuns a passageiro e motorista =====================
 * O servidor nunca recebe chaves privadas. Estas ações só (1) informam parâmetros de assinatura,
 * (2) repassam transações JÁ ASSINADAS pelo usuário e (3) respondem consultas ao ledger público. */

static const char *rawDe(cJSON *req) {
    cJSON *bc = cJSON_GetObjectItemCaseSensitive(req, "blockchain");
    const char *raw = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(bc ? bc : req, "rawTransaction"));
    return raw;
}

/* retorna 1 se a rede confirmou a transação; preenche *resp (liberar com cJSON_Delete) */
static int repassarRaw(const char *raw, cJSON **resp) {
    cJSON *r = vjchain_repassar(raw, 20000);
    const char *st = r ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(r, "status")) : NULL;
    int ok = st && strcmp(st, "CONFIRMADA") == 0;
    if (resp) *resp = r; else cJSON_Delete(r);
    return ok;
}

static int acaoBlockchain(cJSON *req, int sock, const char *acao) {
    if (strncmp(acao, "bc_", 3) != 0) return 0;
    if (!vjchain_habilitado()) { send(sock, "BLOCKCHAIN_DESABILITADA", 23, 0); return 1; }
    cJSON *resp = NULL;
    if (strcmp(acao, "bc_parametros") == 0) {
        resp = vjchain_parametros(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "endereco")));
    } else if (strcmp(acao, "bc_consultar") == 0) {
        resp = vjchain_consultar(req);
    } else if (strcmp(acao, "bc_enviar") == 0) {
        const char *raw = rawDe(req);
        const char *rid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "reservationId"));
        const char *pos = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "pos"));
        if (!raw) { send(sock, "TRANSACAO_AUSENTE", 17, 0); return 1; }
        int ok = repassarRaw(raw, &resp);
        if (ok && rid && pos) {
            /* Passos que a própria rede já autoriza; qualquer empresa (ou pessoa) poderia executá-los. */
            if (strcmp(pos, "liberar") == 0)
                cJSON_AddBoolToObject(resp, "pagamentoLiberado", vjchain_liberar_pagamento_se_pronto(rid));
            else if (strcmp(pos, "cancelamento") == 0)
                cJSON_AddBoolToObject(resp, "cancelamentoProcessado", vjchain_processar_cancelamento(rid));
        }
        if (ok) log_mensagem(LOG_INFO, "Transacao de usuario repassada ao ledger: %s", cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(resp, "txHash")));
    } else {
        send(sock, "ACAO_DESCONHECIDA", 17, 0);
        return 1;
    }
    if (!resp) resp = cJSON_CreateObject();
    enviarJsonSocket(sock, resp);
    cJSON_Delete(resp);
    return 1;
}

//Segunda etapa do cadastro de trecho (modo blockchain): o motorista devolve o registerTrecho ASSINADO.
void confirmarTrechoChain(cJSON *jsonLogin, int socketMotorista) {
    const char *email = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "email"));
    int id = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(jsonLogin, "idTrecho"));
    const char *raw = rawDe(jsonLogin);
    char wallet[43] = {0};
    if (!vjchain_habilitado()) { send(socketMotorista, "BLOCKCHAIN_DESABILITADA", 23, 0); return; }
    if (!email || !raw || !walletDoMotorista(email, wallet)) { send(socketMotorista, "DADOS_INVALIDOS", 15, 0); return; }

    pthread_mutex_t *m = obterMutexTrecho(id);
    if (!m) { send(socketMotorista, "TRECHO_NAO_ENCONTRADO", 21, 0); return; }
    pthread_mutex_lock(m);
    cJSON *t = lerTrechoNoLock(id);
    pthread_mutex_unlock(m);
    const char *dono = t ? cJSON_GetStringValue(cJSON_GetObjectItem(t, "emailMotorista")) : NULL;
    if (!t || !dono || strcmp(dono, email) != 0) { cJSON_Delete(t); send(socketMotorista, "TRECHO_NAO_ENCONTRADO", 21, 0); return; }
    if (cJSON_GetObjectItem(t, "trechoIdChain")) { cJSON_Delete(t); send(socketMotorista, "TRECHO_CADASTRADO", 17, 0); return; }

    unsigned char tid[32]; char tidHex[67];
    vjabi_trecho_id((uint32_t)consorcioEmpresaId(), (uint32_t)id, wallet, tid);
    vjabi_bytes_para_hex(tid, 32, tidHex, sizeof(tidHex));

    cJSON *rel = NULL;
    int ok = repassarRaw(raw, &rel);
    const char *st = rel ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(rel, "status")) : NULL;
    int definitivo = st && (strcmp(st, "REVERTIDA") == 0 || strcmp(st, "REJEITADA") == 0);
    cJSON_Delete(rel);
    if (!ok) {
        if (definitivo) {   /* a rede recusou: o trecho pendente é descartado */
            char caminho[128]; snprintf(caminho, sizeof(caminho), "%s/trecho%d.json", DIR_TRECHOS, id);
            pthread_mutex_lock(m); remove(caminho); pthread_mutex_unlock(m);
            ajustarContadorTrechos(-1);
            cJSON_Delete(t);
            send(socketMotorista, "FALHA_CADASTRO_TRECHO", 21, 0);
        } else {
            cJSON_Delete(t);
            send(socketMotorista, "TRECHO_PENDENTE", 15, 0);
        }
        return;
    }

    /* Confere no ledger se o que foi registrado é exatamente o trecho local. */
    cJSON *q = cJSON_CreateObject();
    cJSON_AddStringToObject(q, "consulta", "trecho");
    cJSON_AddStringToObject(q, "id", tidHex);
    cJSON *chain = vjchain_consultar(q);
    cJSON_Delete(q);
    char precoStr[32], precoWei[100]; unsigned char w32[32];
    snprintf(precoStr, sizeof(precoStr), "%.2f", cJSON_GetNumberValue(cJSON_GetObjectItem(t, "preco")));
    vjabi_decimal_para_wei(precoStr, w32);
    vjabi_wei_para_inteiro_str(w32, precoWei, sizeof(precoWei));
    const char *cw = cJSON_GetStringValue(cJSON_GetObjectItem(chain, "motorista"));
    const char *ep = cJSON_GetStringValue(cJSON_GetObjectItem(t, "partidaEpoch"));
    int confere = chain && cw && strcasecmp(cw, wallet) == 0 &&
        (int)cJSON_GetNumberValue(cJSON_GetObjectItem(chain, "capacidade")) == (int)cJSON_GetNumberValue(cJSON_GetObjectItem(t, "capacidade")) &&
        ep && (unsigned long long)cJSON_GetNumberValue(cJSON_GetObjectItem(chain, "partidaEm")) == strtoull(ep, NULL, 10) &&
        strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(chain, "precoWei")) ? cJSON_GetStringValue(cJSON_GetObjectItem(chain, "precoWei")) : "", precoWei) == 0 &&
        strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(chain, "origem")) ? cJSON_GetStringValue(cJSON_GetObjectItem(chain, "origem")) : "", cJSON_GetStringValue(cJSON_GetObjectItem(t, "origem"))) == 0 &&
        strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(chain, "destino")) ? cJSON_GetStringValue(cJSON_GetObjectItem(chain, "destino")) : "", cJSON_GetStringValue(cJSON_GetObjectItem(t, "destino"))) == 0;
    cJSON_Delete(chain);
    if (!confere) {
        log_mensagem(LOG_ERROR, "Trecho %d: registro no ledger diverge do cadastro local; trecho segue invisivel", id);
        cJSON_Delete(t);
        send(socketMotorista, "TRECHO_CHAIN_DIVERGENTE", 23, 0);
        return;
    }

    /* Ativa o trecho (relê sob o mutex para não perder reservas concorrentes: não há, pois estava invisível). */
    pthread_mutex_lock(m);
    cJSON *atual = lerTrechoNoLock(id);
    int gravou = 0;
    if (atual) {
        cJSON_DeleteItemFromObjectCaseSensitive(atual, "statusChain");
        cJSON_DeleteItemFromObjectCaseSensitive(atual, "trechoIdChain");
        cJSON_AddStringToObject(atual, "trechoIdChain", tidHex);
        gravou = gravarTrechoNoLock(id, atual);
        cJSON_Delete(atual);
    }
    pthread_mutex_unlock(m);
    cJSON_Delete(t);
    if (!gravou) { send(socketMotorista, "FALHA_CADASTRO_TRECHO", 21, 0); return; }
    log_mensagem(LOG_INFO, "Trecho %d registrado no ledger (id %s) pela carteira %s", id, tidHex, wallet);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "status", "TRECHO_CADASTRADO");
    cJSON_AddStringToObject(r, "trechoIdChain", tidHex);
    enviarJsonSocket(socketMotorista, r);
    cJSON_Delete(r);
}

void tratarMotorista(int socketMotorista, cJSON *jsonLogin, char *acao){
    char dadosLogin[4096] = {0};
    int emailEncontrado = 0;
    FILE *arquivo = fopen("dados/loginMotorista.json", "a+");
    if (arquivo == NULL) {
        perror("Erro ao abrir o arquivo");
        close(socketMotorista);
        return;
    }
    rewind(arquivo);


    char *emailBuscado = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "email"));
    char *senhaBuscada = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "senha"));
    
    if (acao && acaoBlockchain(jsonLogin, socketMotorista, acao)) {
        /* tratado: ações bc_* (parâmetros, repasse de transação assinada e consultas ao ledger) */
    } else if (strcmp(acao, "login") == 0) {
        loginMotorista(jsonLogin, socketMotorista, arquivo);
    } else if (strcmp(acao, "cadastro") == 0) {
        cadastrarMotorista(jsonLogin, socketMotorista, arquivo);
    } else if (strcmp(acao, "cadastrar_trecho") == 0) {
        cadastrarTrecho(jsonLogin, socketMotorista);
    } else if (strcmp(acao, "listar_trechos") == 0) {
        listar_trechos(jsonLogin, socketMotorista);
    } else if (strcmp(acao, "cancelar_trecho") == 0) {
        cancelarTrechoMotorista(jsonLogin, socketMotorista);
    } else if (strcmp(acao, "confirmar_trecho_chain") == 0) {
        confirmarTrechoChain(jsonLogin, socketMotorista);
    } else if (strcmp(acao, "cadastrar_rota") == 0) {
        if (vjchain_habilitado()) send(socketMotorista, "ROTA_REQUER_CADASTRO_ONCHAIN", 28, 0);
        else cadastrarRota(jsonLogin, socketMotorista);
    } else {
        send(socketMotorista, "ACAO_DESCONHECIDA", 17, 0);
    }
    fclose(arquivo);
    return;
}

//função para acessar o arquivo de login e verificar se o email e senha do cliente estão certos 
void loginCliente(cJSON *jsonLogin, int socketCliente, FILE *arquivoLogin){
    int emailEncontrado = 0;
    char dadosLogin[1024] = {0};
    char *emailBuscado = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "email"));
    char *senhaBuscada = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "senha"));

    if (emailBuscado == NULL || senhaBuscada == NULL) {
        send(socketCliente, "DADOS_INVALIDOS", 15, 0);
        return;
    }

    pthread_mutex_lock(&loginClienteMutex);
    rewind(arquivoLogin);

    while(fgets(dadosLogin, sizeof(dadosLogin), arquivoLogin) != NULL) {
        cJSON *dadosJson = cJSON_Parse(dadosLogin);
        if(dadosJson != NULL) {
            char *email = cJSON_GetStringValue(cJSON_GetObjectItem(dadosJson, "email"));
            char *senha = cJSON_GetStringValue(cJSON_GetObjectItem(dadosJson, "senha"));
            if (strcmp(email, emailBuscado) == 0 && strcmp(senha, senhaBuscada) == 0) {
                char *nome = cJSON_GetStringValue(cJSON_GetObjectItem(dadosJson,"nome"));
                char *enderecoEthereum = cJSON_GetStringValue(cJSON_GetObjectItem(dadosJson,"enderecoEthereum"));
                cJSON *respostaJson = cJSON_CreateObject();
                if (respostaJson != NULL){
                    if (nome != NULL) cJSON_AddStringToObject(respostaJson,"nome", nome);
                    cJSON_AddStringToObject(respostaJson,"enderecoEthereum",
                                            enderecoEthereum != NULL ? enderecoEthereum : "");
                }
                char *resposta = cJSON_PrintUnformatted(respostaJson);
                send(socketCliente, resposta, strlen(resposta), 0);
                log_mensagem(LOG_INFO, "Cliente logado - Nome: %s | Email: %s", nome, emailBuscado);
                emailEncontrado = 1;
                cJSON_Delete(respostaJson);
                break;
            }
        }
        cJSON_Delete(dadosJson);
    }
    if (!emailEncontrado) {
        log_mensagem(LOG_WARN, "Falha de autenticação para o email: %s", emailBuscado);
        send(socketCliente, "NAO_AUTENTICADO", 15, 0);
    }
    pthread_mutex_unlock(&loginClienteMutex);
}

//função para buscar as caronas que o usuário pediu (origem -> destino direto, em TODAS as empresas do consórcio)
//Os itens trazem "id" (o que deve ser devolvido em confirmar_itinerario) e "empresaId".
void buscar_carona(cJSON *jsonLogin, int socketCliente){
    char *origemBuscada = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "origem"));
    char *destinoBuscado = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "destino"));
    char *dataBuscada = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "data"));

    cJSON *todos = listarTrechosConsorcio(dataBuscada);
    cJSON *arrayResposta = cJSON_CreateArray();
    cJSON *item;
    cJSON_ArrayForEach(item, todos) {
        char *o = cJSON_GetStringValue(cJSON_GetObjectItem(item, "origem"));
        char *d = cJSON_GetStringValue(cJSON_GetObjectItem(item, "destino"));
        if (origemBuscada != NULL && destinoBuscado != NULL && o != NULL && d != NULL &&
            strcmp(o, origemBuscada) == 0 && strcmp(d, destinoBuscado) == 0) {
            cJSON_AddItemToArray(arrayResposta, cJSON_Duplicate(item, 1));
        }
    }
    cJSON_Delete(todos);
    char *resposta = cJSON_PrintUnformatted(arrayResposta);
    enviarTudo(socketCliente, resposta, strlen(resposta));
    free(resposta);
    cJSON_Delete(arrayResposta);
}

//busca itinerários completos (cadeias de trechos, de qualquer empresa) entre origem e destino
//Requisição: {"classe":"Cliente","acao":"buscar_rotas","origem":"A","destino":"C","data":"dd/mm/aaaa"(opcional)}
//Resposta: [{"trechos":[{id,empresaId,origem,destino,nomeMotorista,data,hora,preco}, ...]}, ...]
void buscar_rotas_cliente(cJSON *jsonLogin, int socketCliente){
    cJSON *rotas = buscar_rotas_no_grafo(jsonLogin);
    char *resposta = cJSON_PrintUnformatted(rotas);
    enviarTudo(socketCliente, resposta, strlen(resposta));
    free(resposta);
    cJSON_Delete(rotas);
}

//resultados possíveis da tentativa de reservar um assento
#define RESERVA_OK              1
#define RESERVA_NAO_ENCONTRADO  0
#define RESERVA_SEM_ASSENTO    -1
#define RESERVA_ERRO           -2

//Reserva um assento no trecho idSelecionado (lido de jsonLogin), travando só o mutex desse trecho.
//Se jsonTrecho != NULL e a reserva der certo, devolve nele o JSON do trecho atualizado (quem chamar libera com free).
static int reservarAssentoTrecho(cJSON *jsonLogin, char **jsonTrecho) {
    int idSelecionado = cJSON_GetNumberValue(cJSON_GetObjectItem(jsonLogin, "idSelecionado"));
    char *emailStr = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "emailCliente"));
    char *nomeCliente = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "nomeCliente"));
    char *cidadeOrigemCliente = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "origem"));
    char *cidadeDestinoCliente = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "destino"));

    if (jsonTrecho != NULL) *jsonTrecho = NULL;

    pthread_mutex_t *mutexTrecho = obterMutexTrecho(idSelecionado);
    if (mutexTrecho == NULL) return RESERVA_NAO_ENCONTRADO;

    int resultado = RESERVA_NAO_ENCONTRADO;

    pthread_mutex_lock(mutexTrecho);
    cJSON *trechoJson = lerTrechoNoLock(idSelecionado);
    if (trechoJson != NULL) {
        char *cidadeOrigem = cJSON_GetStringValue(cJSON_GetObjectItem(trechoJson, "origem"));
        char *cidadeDestino = cJSON_GetStringValue(cJSON_GetObjectItem(trechoJson, "destino"));

        if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(trechoJson, "cancelando")) &&
            cidadeOrigem != NULL && cidadeDestino != NULL &&
            cidadeOrigemCliente != NULL && cidadeDestinoCliente != NULL &&
            strcmp(cidadeOrigem, cidadeOrigemCliente) == 0 &&
            strcmp(cidadeDestino, cidadeDestinoCliente) == 0) {

            int capacidadeAtual = cJSON_GetNumberValue(cJSON_GetObjectItem(trechoJson, "capacidade"));
            if (capacidadeAtual > 0) {
                cJSON_ReplaceItemInObject(trechoJson, "capacidade", cJSON_CreateNumber(capacidadeAtual - 1));
                cJSON *arrayClientes = cJSON_GetObjectItem(trechoJson, "clientes");
                cJSON *arrayNomesClientes = cJSON_GetObjectItem(trechoJson, "nomesClientes");
                if (emailStr != NULL && arrayClientes != NULL) {
                    cJSON_AddItemToArray(arrayClientes, cJSON_CreateString(emailStr));
                }
                if (nomeCliente != NULL && arrayNomesClientes != NULL) {
                    cJSON_AddItemToArray(arrayNomesClientes, cJSON_CreateString(nomeCliente));
                }

                if (gravarTrechoNoLock(idSelecionado, trechoJson)) {
                    resultado = RESERVA_OK;
                    if (jsonTrecho != NULL) {
                        *jsonTrecho = cJSON_PrintUnformatted(trechoJson);
                    }
                } else {
                    log_mensagem(LOG_ERROR, "Falha ao gravar a reserva no trecho ID %d", idSelecionado);
                    resultado = RESERVA_ERRO;
                }
            } else {
                resultado = RESERVA_SEM_ASSENTO;
            }
        }
        cJSON_Delete(trechoJson);
    }
    pthread_mutex_unlock(mutexTrecho);

    return resultado;
}

//função para reservar a carona que o cliente escolheu
void selecionar_carona(cJSON *jsonLogin, int socketCliente){
    int resultado = reservarAssentoTrecho(jsonLogin, NULL);

    if (resultado == RESERVA_OK) {
        char *emailStr = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "emailCliente"));
        int idSelecionado = cJSON_GetNumberValue(cJSON_GetObjectItem(jsonLogin, "idSelecionado"));
        log_mensagem(LOG_INFO, "Reserva realizada - Cliente: %s | Trecho ID: %d", emailStr, idSelecionado);
        send(socketCliente, "CARONA_RESERVADA", 16, 0);
    } else if (resultado == RESERVA_SEM_ASSENTO || resultado == RESERVA_ERRO) {
        send(socketCliente, "ASSENTO_INDISPONIVEL", 20, 0);
    } else {
        send(socketCliente, "TRECHO_NAO_ENCONTRADO", 21, 0);
    }
}

//função para adicionar o trecho na rota do cliente
void AddTrechoNaRota(cJSON *jsonLogin, int socketCliente){
    char *retornoTrecho = NULL;
    int resultado = reservarAssentoTrecho(jsonLogin, &retornoTrecho);

    if (resultado == RESERVA_OK && retornoTrecho != NULL) {
        send(socketCliente, retornoTrecho, strlen(retornoTrecho), 0);
    } else if (resultado == RESERVA_OK || resultado == RESERVA_SEM_ASSENTO || resultado == RESERVA_ERRO) {
        send(socketCliente, "ASSENTO_INDISPONIVEL", 20, 0);
    } else {
        send(socketCliente, "TRECHO_NAO_ENCONTRADO", 21, 0);
    }
    free(retornoTrecho);
}

//função para o cliente cancelar uma reserva da carona
int cancelarReservaInterna(int idSelecionado, char *emailCliente, char *nomeCliente) {
    int clienteEncontrado = 0;
    pthread_mutex_t *mutexTrecho = obterMutexTrecho(idSelecionado);
    if (mutexTrecho == NULL) return 0;

    pthread_mutex_lock(mutexTrecho);
    cJSON *trechoJson = lerTrechoNoLock(idSelecionado);
    if (trechoJson != NULL) {
        cJSON *arrayClientes = cJSON_GetObjectItemCaseSensitive(trechoJson, "clientes");
        cJSON *arrayNomes = cJSON_GetObjectItemCaseSensitive(trechoJson, "nomesClientes");
        cJSON *arrayReservas = cJSON_GetObjectItemCaseSensitive(trechoJson, "reservas");
        int total = cJSON_IsArray(arrayClientes) ? cJSON_GetArraySize(arrayClientes) : 0;
        int indice = -1;

        for (int i = 0; i < total; i++) {
            const char *email = cJSON_GetStringValue(cJSON_GetArrayItem(arrayClientes, i));
            if (email && emailCliente && strcmp(email, emailCliente) == 0) {
                indice = i;
                break;
            }
        }

        if (indice >= 0) {
            cJSON_DeleteItemFromArray(arrayClientes, indice);
            if (cJSON_IsArray(arrayNomes) && indice < cJSON_GetArraySize(arrayNomes)) {
                cJSON_DeleteItemFromArray(arrayNomes, indice);
            } else if (nomeCliente && cJSON_IsArray(arrayNomes)) {
                /* Recupera arquivos antigos em que nomesClientes ficou desalinhado. */
                int nNomes = cJSON_GetArraySize(arrayNomes);
                for (int i = 0; i < nNomes; i++) {
                    const char *nome = cJSON_GetStringValue(cJSON_GetArrayItem(arrayNomes, i));
                    if (nome && strcmp(nome, nomeCliente) == 0) {
                        cJSON_DeleteItemFromArray(arrayNomes, i);
                        break;
                    }
                }
            }

            /* O registro tx/id precisa acompanhar a remoção do passageiro; caso contrário,
               a auditoria conta uma reserva que já não ocupa assento. */
            if (cJSON_IsArray(arrayReservas)) {
                for (int i = cJSON_GetArraySize(arrayReservas) - 1; i >= 0; i--) {
                    cJSON *r = cJSON_GetArrayItem(arrayReservas, i);
                    const char *pid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(r, "id"));
                    if (pid && emailCliente && strcmp(pid, emailCliente) == 0)
                        cJSON_DeleteItemFromArray(arrayReservas, i);
                }
            }

            int capacidadeAtual = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(trechoJson, "capacidade"));
            cJSON_ReplaceItemInObject(trechoJson, "capacidade", cJSON_CreateNumber(capacidadeAtual + 1));
            clienteEncontrado = 1;
        }

        if (clienteEncontrado && !gravarTrechoNoLock(idSelecionado, trechoJson)) {
            log_mensagem(LOG_ERROR, "Falha ao gravar o cancelamento da reserva no trecho ID %d", idSelecionado);
            clienteEncontrado = 0;
        }
        cJSON_Delete(trechoJson);
    }
    pthread_mutex_unlock(mutexTrecho);
    return clienteEncontrado;
}

/* ================= ITINERÁRIOS =================
 * O cliente envia o itinerário completo numa única requisição "confirmar_itinerario":
 *   {"classe":"Cliente","acao":"confirmar_itinerario","emailCliente":"a@b.com","nomeCliente":"Ana",
 *    "origemRota":"A","destinoRota":"C",
 *    "rota":[{"idTrecho":3,"origem":"A","destino":"B"},{"idTrecho":2000008,"origem":"B","destino":"C"}]}
 * Os ids >= 1000000 pertencem a outras empresas (id = empresa*1000000 + idLocal), como devolvidos por "buscar_rotas".
 * A decisão é tomada por Two-Phase Commit entre os servidores (consorcio.c); o arquivo Itinerarios/itinerario<ID>.json
 * só é criado depois que a decisão COMMIT foi gravada no log do coordenador.
 */
#define DIR_ITINERARIOS         "Itinerarios"
#define MAX_TRECHOS_ITINERARIO  16

//próximo id de itinerário (definido na inicialização por recuperarItinerarios, protegido por itinerarioIdMutex)
static int idItinerario = 0;
static pthread_mutex_t itinerarioIdMutex = PTHREAD_MUTEX_INITIALIZER;

int proximoIdItinerario(void) {
    pthread_mutex_lock(&itinerarioIdMutex);
    int id = idItinerario++;
    pthread_mutex_unlock(&itinerarioIdMutex);
    return id;
}

//garante que o próximo id de itinerário seja >= id (usado na recuperação do coordenador)
void garantirIdItinerarioMinimo(int id) {
    pthread_mutex_lock(&itinerarioIdMutex);
    if (id > idItinerario) idItinerario = id;
    pthread_mutex_unlock(&itinerarioIdMutex);
}

static void caminhoItinerario(int id, char *destino, size_t tamanho) {
    snprintf(destino, tamanho, "%s/itinerario%d.json", DIR_ITINERARIOS, id);
}

//grava o itinerário em arquivo (.tmp + fsync + rename, o arquivo nunca fica pela metade). Retorna 1 em sucesso
int gravarItinerario(int id, cJSON *itinerario) {
    char destino[128], temporario[128];
    caminhoItinerario(id, destino, sizeof(destino));
    snprintf(temporario, sizeof(temporario), "%s/itinerario%d.tmp", DIR_ITINERARIOS, id);

    char *saida = cJSON_Print(itinerario);
    if (saida == NULL) return 0;

    FILE *arquivo = fopen(temporario, "w");
    if (arquivo == NULL) {
        perror("Erro ao abrir o arquivo do itinerario");
        free(saida);
        return 0;
    }
    int ok = (fprintf(arquivo, "%s\n", saida) >= 0);
    ok = (fflush(arquivo) == 0) && ok;
    if (ok) fsync(fileno(arquivo));
    ok = (fclose(arquivo) == 0) && ok;
    free(saida);

    if (ok && rename(temporario, destino) != 0) ok = 0;
    if (!ok) remove(temporario);
    return ok;
}

static void trocarStatusItinerario(cJSON *itinerario, const char *status, const char *motivo) {
    cJSON_ReplaceItemInObject(itinerario, "status", cJSON_CreateString(status));
    if (motivo != NULL && motivo[0] != '\0') {
        cJSON_DeleteItemFromObject(itinerario, "motivo");
        cJSON_AddStringToObject(itinerario, "motivo", motivo);
    }
}

//usado pelo coordenador (consorcio.c) quando um COMMIT precisou ser compensado: marca o itinerário como CANCELADO
void cancelarItinerarioCompensado(int id, const char *motivo) {
    if (id < 0) return;
    char caminho[128];
    caminhoItinerario(id, caminho, sizeof(caminho));
    FILE *f = fopen(caminho, "r");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char *buf = (n > 0) ? malloc(n + 1) : NULL;
    if (!buf) { fclose(f); return; }
    size_t lidos = fread(buf, 1, n, f);
    buf[lidos] = '\0';
    fclose(f);
    cJSON *it = cJSON_Parse(buf);
    free(buf);
    if (!it) return;
    trocarStatusItinerario(it, "CANCELADO", motivo);
    gravarItinerario(id, it);
    cJSON_Delete(it);
}

//função chamada pelo tratarCliente para a ação "confirmar_itinerario".
//A confirmação passa pelo 2PC do consórcio (consorcio.c): atômica mesmo com trechos de várias empresas.
//Resposta de sucesso: {"status":"ITINERARIO_CONFIRMADO","idItinerario":N,"idTransacao":"E1-..."}
//Erros (texto puro): ITINERARIO_INVALIDO | TRECHO_NAO_ENCONTRADO | ASSENTO_INDISPONIVEL | RESERVA_DUPLICADA |
//                    EMPRESA_INDISPONIVEL | FALHA_ITINERARIO
void confirmar_itinerario(cJSON *jsonLogin, int socketCliente) {
    int idItin = -1;
    char idTx[80] = {0};
    int resultado = consorcioConfirmarItinerario(jsonLogin, &idItin, idTx, sizeof(idTx));

    if (resultado == ITIN_OK) {
        char resposta[256];
        snprintf(resposta, sizeof(resposta), "{\"status\":\"ITINERARIO_CONFIRMADO\",\"idItinerario\":%d,\"idTransacao\":\"%s\"}", idItin, idTx);
        enviarTudo(socketCliente, resposta, strlen(resposta));
    } else if (resultado == ITIN_PENDENTE) {
        char resposta[320];
        snprintf(resposta, sizeof(resposta), "{\"status\":\"ITINERARIO_PENDENTE\",\"idItinerario\":%d,\"idTransacao\":\"%s\",\"mensagem\":\"Aguardando confirmacao do escrow na blockchain. Consulte o status da transacao.\"}", idItin, idTx);
        enviarTudo(socketCliente, resposta, strlen(resposta));
    } else if (resultado == ITIN_INVALIDO) {
        send(socketCliente, "ITINERARIO_INVALIDO", 19, 0);
    } else if (resultado == ITIN_NAO_ENCONTRADO) {
        send(socketCliente, "TRECHO_NAO_ENCONTRADO", 21, 0);
    } else if (resultado == ITIN_SEM_ASSENTO) {
        send(socketCliente, "ASSENTO_INDISPONIVEL", 20, 0);
    } else if (resultado == ITIN_DUPLICADO) {
        send(socketCliente, "RESERVA_DUPLICADA", 17, 0);
    } else if (resultado == ITIN_EMPRESA_INDISPONIVEL) {
        send(socketCliente, "EMPRESA_INDISPONIVEL", 20, 0);
    } else {
        send(socketCliente, "FALHA_ITINERARIO", 16, 0);
    }
}

//Cancela todo itinerário CONFIRMADO que contém o trecho idTrechoCancelado: o arquivo do itinerário é removido e
//o passageiro tem o assento liberado nos OUTROS trechos do itinerário (o trecho cancelado já foi tratado por quem chamou).
//emailFiltro != NULL restringe aos itinerários desse cliente (cancelamento feito pelo cliente);
//emailFiltro == NULL vale para todos os clientes (cancelamento feito pelo motorista). quemCancelou só aparece no log.
//Chamar com nenhum mutex de trecho travado. O mutex abaixo serializa as remoções, para que dois cancelamentos
//simultâneos de trechos do mesmo itinerário não o processem duas vezes.
static pthread_mutex_t removerItinerariosMutex = PTHREAD_MUTEX_INITIALIZER;

static void removerItinerariosQueContem(int idTrechoCancelado, const char *emailFiltro, const char *quemCancelou) {
    pthread_mutex_lock(&itinerarioIdMutex);
    int limite = idItinerario;
    pthread_mutex_unlock(&itinerarioIdMutex);

    pthread_mutex_lock(&removerItinerariosMutex);
    for (int id = 0; id < limite; id++) {
        char caminho[128];
        caminhoItinerario(id, caminho, sizeof(caminho));
        char *conteudo = lerArquivoInteiro(caminho);
        if (conteudo == NULL) continue;
        cJSON *itinerario = cJSON_Parse(conteudo);
        free(conteudo);
        if (itinerario == NULL) continue;

        char *status = cJSON_GetStringValue(cJSON_GetObjectItem(itinerario, "status"));
        cJSON *lista = cJSON_GetObjectItem(itinerario, "trechos");
        int total = lista ? cJSON_GetArraySize(lista) : 0;

        int participa = 0;
        for (int i = 0; i < total && status != NULL && strcmp(status, "CONFIRMADO") == 0; i++) {
            int idTrecho = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(cJSON_GetArrayItem(lista, i), "idTrecho"));
            if (idTrecho == idTrechoCancelado) participa = 1;
        }
        if (participa && emailFiltro != NULL) {
            char *emailItinerario = cJSON_GetStringValue(cJSON_GetObjectItem(itinerario, "emailCliente"));
            if (emailItinerario == NULL || strcmp(emailItinerario, emailFiltro) != 0) participa = 0;
        }

        if (participa) {
            char *email = cJSON_GetStringValue(cJSON_GetObjectItem(itinerario, "emailCliente"));
            char *nome = cJSON_GetStringValue(cJSON_GetObjectItem(itinerario, "nomeCliente"));
            int liberadas = 0;
            for (int i = 0; i < total && email != NULL; i++) {
                int idTrecho = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(cJSON_GetArrayItem(lista, i), "idTrecho"));
                if (idTrecho == idTrechoCancelado) continue; //o arquivo desse trecho já foi removido
                if (cancelarReservaInterna(idTrecho, email, nome)) liberadas++;
            }
            if (remove(caminho) == 0) {
                log_mensagem(LOG_INFO, "Itinerario %d removido: o trecho ID %d foi cancelado pelo %s (%d reserva(s) liberada(s) nos outros trechos)",
                             id, idTrechoCancelado, quemCancelou, liberadas);
            } else {
                log_mensagem(LOG_ERROR, "Falha ao remover o arquivo do itinerario %d", id);
            }
        }
        cJSON_Delete(itinerario);
    }
    pthread_mutex_unlock(&removerItinerariosMutex);
}

//o motorista cancelou o trecho: cancela o itinerário de todos os passageiros que o usavam
void removerItinerariosDoTrecho(int idTrechoCancelado) {
    removerItinerariosQueContem(idTrechoCancelado, NULL, "motorista");
}

//o cliente cancelou sua reserva num trecho: cancela o itinerário dele que contém esse trecho (e libera os demais trechos)
void cancelarItinerariosDoCliente(int idTrechoCancelado, const char *emailCliente) {
    if (emailCliente == NULL) return;
    removerItinerariosQueContem(idTrechoCancelado, emailCliente, "cliente");
}

//Chamada na inicialização (antes de aceitar conexões):
//  - define o próximo id de itinerário (maior id existente + 1);
//  - desfaz itinerários que ficaram PENDENTES (o servidor caiu no meio da confirmação e o cliente nunca recebeu resposta).
void recuperarItinerarios(void) {
    DIR *dir = opendir(DIR_ITINERARIOS);
    if (dir == NULL) return;

    int maior = -1;
    struct dirent *entrada;
    while ((entrada = readdir(dir)) != NULL) {
        int id;
        char extensao[8];
        if (sscanf(entrada->d_name, "itinerario%d.%7s", &id, extensao) == 2 && strcmp(extensao, "json") == 0 && id > maior) {
            maior = id;
        }
    }
    closedir(dir);

    pthread_mutex_lock(&itinerarioIdMutex);
    if (maior + 1 > idItinerario) idItinerario = maior + 1;
    pthread_mutex_unlock(&itinerarioIdMutex);

    for (int id = 0; id <= maior; id++) {
        char caminho[128];
        caminhoItinerario(id, caminho, sizeof(caminho));
        char *conteudo = lerArquivoInteiro(caminho);
        if (conteudo == NULL) continue;
        cJSON *itinerario = cJSON_Parse(conteudo);
        free(conteudo);
        if (itinerario == NULL) continue;

        char *status = cJSON_GetStringValue(cJSON_GetObjectItem(itinerario, "status"));
        if (status != NULL && strcmp(status, "PENDENTE") == 0) {
            char *email = cJSON_GetStringValue(cJSON_GetObjectItem(itinerario, "emailCliente"));
            char *nome = cJSON_GetStringValue(cJSON_GetObjectItem(itinerario, "nomeCliente"));
            cJSON *lista = cJSON_GetObjectItem(itinerario, "trechos");
            int total = lista ? cJSON_GetArraySize(lista) : 0;
            int desfeitos = 0;
            for (int i = 0; i < total && email != NULL; i++) {
                int idTrecho = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(cJSON_GetArrayItem(lista, i), "idTrecho"));
                if (cancelarReservaInterna(idTrecho, email, nome)) desfeitos++;
            }
            trocarStatusItinerario(itinerario, "ABORTADO", "servidor encerrado antes da confirmacao");
            gravarItinerario(id, itinerario);
            log_mensagem(LOG_WARN, "Itinerario %d estava PENDENTE na inicializacao: abortado (%d reserva(s) desfeita(s))", id, desfeitos);
        }
        cJSON_Delete(itinerario);
    }
}

//função para verificar se a rota cumpre o caminho da origem até o destino, caso não, as reservas são canceladas
void finalizar_Rota(cJSON *jsonLogin, int socketCliente){
    int idSelecionado = cJSON_GetNumberValue(cJSON_GetObjectItem(jsonLogin, "idSelecionado"));
    int trechoEncontrado = 0;
    char *destinoRota = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "destinoRota"));
    char *origemRota = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "origemRota"));

    cJSON *rota = cJSON_GetObjectItem(jsonLogin, "rota");
    if (rota == NULL){
        printf("Objeto rotas nao criado!\n");
        return;
    }
    int total = cJSON_GetArraySize(rota);

    char origemTemporaria[50] = {0};
    char destinoTemporario[50] = {0};
    for (int i=0; i<total; i++){
        cJSON *trecho = cJSON_GetArrayItem(rota, i);
        if (trecho == NULL){
            printf("Objeto trecho nao encontrado!\n");
            continue;
        }
        int idTrecho = cJSON_GetNumberValue(cJSON_GetObjectItem(trecho, "id"));
        char *destino = cJSON_GetStringValue(cJSON_GetObjectItem(trecho, "destino"));
        char *origem = cJSON_GetStringValue(cJSON_GetObjectItem(trecho, "origem"));
        if (i == 0){
            strcpy(origemTemporaria, origem);
        }
        if (existeCaminhoBFSPorNome(mapa, origem, destino)){
            strcpy(destinoTemporario, destino);
        }
    }

    if (strcmp(origemTemporaria, origemRota) == 0 && strcmp(destinoTemporario, destinoRota) == 0) {
        log_mensagem(LOG_INFO, "Rota finalizada com sucesso (%s -> %s)", origemRota, destinoRota);
        send(socketCliente, "CARONA_CADASTRADA", 17, 0);
    } else {
        char *email = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "email"));
        char *nomeCliente = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "nomeCliente"));
        log_mensagem(LOG_WARN, "Falha ao finalizar rota para o email: %s", email);

        if (total > 0){
            printf("EMAIL CLIENTE: %s\nROTA REMOVIDA [IDs TRECHOS]: |", email);
        }

        for (int i=0; i<total; i++){
            cJSON *trecho = cJSON_GetArrayItem(rota, i);
            if (trecho == NULL){
                printf("Objeto trecho nao encontrado!\n");
                continue;
            }
            int idTrecho = cJSON_GetNumberValue(cJSON_GetObjectItem(trecho, "idTrecho"));
            int removeu = cancelarReservaInterna(idTrecho, email, nomeCliente);
            if (removeu){
                printf(" %d |", idTrecho);
            }
        }
        
        printf("\n");
        send(socketCliente, "CARONA_NAO_CADASTRADA", 21, 0); 
    }
}

//função para obter as reservas do cliente
void listar_reservas(cJSON *jsonLogin, int socketCliente){
    const char *emailCliente = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(jsonLogin, "email"));
    if (!emailCliente) emailCliente = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(jsonLogin, "emailCliente"));
    log_mensagem(LOG_INFO, "Consulta de reservas solicitada - Cliente: %s", emailCliente ? emailCliente : "(sem email)");

    cJSON *arrayResposta = consorcioListarReservasCliente(emailCliente);
    if (!cJSON_IsArray(arrayResposta)) arrayResposta = cJSON_CreateArray();

    /* Mantém compatibilidade com reservas antigas, anteriores ao 2PC, feitas nesta empresa. */
    int limite = lerLimiteIdTrechos();
    for (int t = 0; t < limite; t++) {
        cJSON *trecho = lerTrecho(t);
        if (!trecho) continue;
        if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(trecho, "cancelando"))) {
            cJSON_Delete(trecho);
            continue;
        }
        cJSON *clientes = cJSON_GetObjectItemCaseSensitive(trecho, "clientes");
        int total = cJSON_IsArray(clientes) ? cJSON_GetArraySize(clientes) : 0;
        int jaListada = 0;
        for (int k = 0; k < cJSON_GetArraySize(arrayResposta); k++) {
            if ((int)cJSON_GetNumberValue(cJSON_GetObjectItem(cJSON_GetArrayItem(arrayResposta, k), "id")) == t) {
                jaListada = 1;
                break;
            }
        }
        for (int i = 0; i < total && !jaListada; i++) {
            const char *email = cJSON_GetStringValue(cJSON_GetArrayItem(clientes, i));
            if (!emailCliente || !email || strcmp(email, emailCliente) != 0) continue;
            cJSON *item = cJSON_CreateObject();
            cJSON_AddNumberToObject(item, "id", t);
            cJSON_AddNumberToObject(item, "empresaId", consorcioEmpresaId());
            const char *campos[] = { "nomeMotorista", "origem", "destino", "data", "hora" };
            for (size_t k = 0; k < sizeof(campos) / sizeof(campos[0]); k++) {
                const char *v = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(trecho, campos[k]));
                cJSON_AddStringToObject(item, campos[k], v ? v : "-");
            }
            cJSON_AddNumberToObject(item, "capacidade", cJSON_GetNumberValue(cJSON_GetObjectItem(trecho, "capacidade")));
            cJSON_AddNumberToObject(item, "preco", cJSON_GetNumberValue(cJSON_GetObjectItem(trecho, "preco")));
            cJSON_AddItemToArray(arrayResposta, item);
            jaListada = 1;
        }
        cJSON_Delete(trecho);
    }

    char *resposta = cJSON_PrintUnformatted(arrayResposta);
    if (resposta) {
        enviarTudo(socketCliente, resposta, strlen(resposta));
        free(resposta);
    } else {
        send(socketCliente, "FALHA_LISTAR_RESERVAS", 21, 0);
    }
    cJSON_Delete(arrayResposta);
}

//função para cancelar a reserva do cliente
void cancelar_carona(cJSON *jsonLogin, int socketCliente){
    int idSelecionado = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(jsonLogin, "idSelecionado"));
    char *emailCliente = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "emailCliente"));
    char *nomeCliente = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "nomeCliente"));

    if (vjchain_habilitado()) {
        /* As regras de cancelamento (devolução/retenção) são executadas pelo contrato. O passageiro assina o
         * cancelReservation; este servidor só repassa. Sem a assinatura nada é liberado localmente. */
        const char *raw = rawDe(jsonLogin);
        const char *rid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(jsonLogin, "reservationId"));
        if (!raw || !rid) { send(socketCliente, "ASSINATURA_NECESSARIA", 21, 0); return; }
        cJSON *rel = NULL;
        int ok = repassarRaw(raw, &rel);
        if (!ok && vjchain_status_itinerario(rid) != 3) {
            cJSON_Delete(rel);
            send(socketCliente, "FALHA_CANCELAMENTO_CHAIN", 24, 0);
            return;
        }
        cJSON_Delete(rel);
        vjchain_processar_cancelamento(rid);     /* registra cancelamento tardio na reputação, se for o caso */
    }

    /* O servidor de origem do cliente é o coordenador da reserva. Ele localiza a tx
       pelo e-mail + ID global, então desfaz todos os trechos, inclusive os remotos. */
    int resultadoConsorcio = consorcioCancelarReservaCliente(emailCliente, idSelecionado);
    if (resultadoConsorcio == 1) {
        log_mensagem(LOG_INFO, "Itinerario cancelado pelo cliente %s a partir do trecho global %d", emailCliente, idSelecionado);
        send(socketCliente, "CARONA_CANCELADA", 16, 0);
        return;
    }
    if (resultadoConsorcio == 2) {
        log_mensagem(LOG_WARN, "Cancelamento do itinerario do cliente %s registrado; aguardando empresas participantes", emailCliente);
        send(socketCliente, "CANCELAMENTO_PENDENTE", 21, 0);
        return;
    }
    if (resultadoConsorcio < 0) {
        send(socketCliente, "EMPRESA_INDISPONIVEL", 20, 0);
        return;
    }

    /* Reserva antiga, fora do protocolo de itinerários: preserva o fluxo local. */
    int cancelou = cancelarReservaInterna(idSelecionado, emailCliente, nomeCliente);
    if (cancelou) {
        log_mensagem(LOG_INFO, "Reserva legada cancelada pelo cliente - Cliente: %s | ID Trecho: %d", emailCliente, idSelecionado);
        cancelarItinerariosDoCliente(idSelecionado, emailCliente);
        send(socketCliente, "CARONA_CANCELADA", 16, 0);
    } else {
        log_mensagem(LOG_WARN, "Falha ao cancelar reserva - Cliente: %s | ID Trecho: %d", emailCliente, idSelecionado);
        send(socketCliente, "TRECHO_NAO_ENCONTRADO", 21, 0);
    }
}

//função para buscar os possiveis trechos partindo de uma origem (em todas as empresas do consórcio)
void buscar_trechos_partida(cJSON *jsonLogin, int socketCliente){
    char *origemBuscada = cJSON_GetStringValue(cJSON_GetObjectItem(jsonLogin, "origem"));
    cJSON *todos = listarTrechosConsorcio(NULL);
    cJSON *arrayResposta = cJSON_CreateArray();
    cJSON *item;
    cJSON_ArrayForEach(item, todos) {
        char *o = cJSON_GetStringValue(cJSON_GetObjectItem(item, "origem"));
        if (origemBuscada != NULL && o != NULL && strcmp(o, origemBuscada) == 0) {
            cJSON_AddItemToArray(arrayResposta, cJSON_Duplicate(item, 1));
        }
    }
    cJSON_Delete(todos);
    char *resposta = cJSON_PrintUnformatted(arrayResposta);
    enviarTudo(socketCliente, resposta, strlen(resposta));
    free(resposta);
    cJSON_Delete(arrayResposta);
}

//função para tratar as ações do cliente
void tratarCliente(int socketCliente, cJSON *jsonLogin, char *acao){
    char dadosLogin[1024] = {0};
    char dadosTrechos[4096] = {0};
    int emailEncontrado = 0;
    FILE *arquivo = fopen("dados/loginCliente.json", "a+");
    if (arquivo == NULL) {
        perror("Erro ao abrir o arquivo");
        close(socketCliente);
        return;
    }
    rewind(arquivo);

    if (acao && acaoBlockchain(jsonLogin, socketCliente, acao)) {
        /* tratado: ações bc_* */
    } else if (strcmp(acao, "login") == 0) {
        loginCliente(jsonLogin, socketCliente, arquivo);
    } else if (strcmp(acao, "cadastro") == 0) {
        cadastrarCliente(jsonLogin, socketCliente, arquivo);
    } else if (strcmp(acao, "buscar_carona") == 0) {
        buscar_carona(jsonLogin, socketCliente);
    } else if (strcmp(acao, "selecionar_carona") == 0) {
        selecionar_carona(jsonLogin, socketCliente);
    } else if (strcmp(acao, "selecionar_trecho") == 0) {
        AddTrechoNaRota(jsonLogin, socketCliente);
    } else if (strcmp(acao, "confirmar_itinerario") == 0) {
        confirmar_itinerario(jsonLogin, socketCliente);
    } else if (strcmp(acao, "finalizar_rota") == 0) {
        finalizar_Rota(jsonLogin, socketCliente);
    } else if (strcmp(acao, "listar_caronas") == 0) {
        listar_reservas(jsonLogin, socketCliente);
    } else if (strcmp(acao, "cancelar_carona") == 0) {
        cancelar_carona(jsonLogin, socketCliente);
    } else if (strcmp(acao, "buscar_rotas") == 0) {
        buscar_rotas_cliente(jsonLogin, socketCliente);
    } else if (strcmp(acao, "buscar_trechos_partida") == 0) {
        buscar_trechos_partida(jsonLogin, socketCliente);
    } else if (strcmp(acao, "listar_avisos") == 0) {
        listarAvisosCliente(jsonLogin, socketCliente);
    } else {
        send(socketCliente, "ACAO_DESCONHECIDA", 17, 0);
    }
    fclose(arquivo);
    return;
}

//rotina de tratamento para cada thread
void *rotinaTratamento(void *arg){
    int socket = *(int*)arg;
    free(arg);
    char buffer_mensagem [8192];
    cJSON *json = NULL;
    int desconectar = 0;

    while (1){
        memset(buffer_mensagem, 0, sizeof(buffer_mensagem));
        int total = 0;
        json = NULL;

        /* Acumula os bytes recebidos ate conseguir parsear um JSON completo.
         * porque uma unica mensagem pode chegar dividida em varios pacotes TCP
         * (especialmente entre maquinas diferentes), e uma unica chamada
         * a read() nao garante receber a mensagem inteira de uma vez. */
        while (json == NULL && total < (int)sizeof(buffer_mensagem) - 1) {
            ssize_t bytes_lidos = read(socket, buffer_mensagem + total, sizeof(buffer_mensagem) - 1 - total);
            if (bytes_lidos <= 0) {
                desconectar = 1;
                break;
            }
            total += bytes_lidos;
            buffer_mensagem[total] = '\0';

            if (strcmp(buffer_mensagem, "DESCONECTADO") == 0) {
                desconectar = 1;
                break;
            }

            json = cJSON_Parse(buffer_mensagem);
        }

        if (desconectar) {
            break;
        }

        if (json == NULL) {
            log_mensagem(LOG_ERROR, "Erro ao analisar JSON do socket %d: mensagem invalida ou excede o buffer (%d bytes recebidos)", socket, total);
            close(socket);
            return NULL;
        }
        if (cJSON_GetStringValue(cJSON_GetObjectItem(json, "classe")) != NULL) {
            const char *classe = cJSON_GetStringValue(cJSON_GetObjectItem(json, "classe"));
            if (strcmp(classe, "Cliente") == 0) {
                tratarCliente(socket, json, cJSON_GetStringValue(cJSON_GetObjectItem(json, "acao")));
            } else if (strcmp(classe, "Motorista") == 0) {
                tratarMotorista(socket, json, cJSON_GetStringValue(cJSON_GetObjectItem(json, "acao")));
            } else {
                printf("Classe desconhecida: %s\n", classe);
                close(socket);
                cJSON_Delete(json);
                return NULL;
            }
        } else {
            printf("Campo 'classe' não encontrado no JSON.\n");
            close(socket);
            cJSON_Delete(json);
            return NULL;
        }
        cJSON_Delete(json);
        fflush(stdout);
        }
    
    log_mensagem(LOG_INFO, "Dispositivo desconectado. Socket ID: %d", socket);
    fflush(stdout);
    close(socket);
    return NULL;
}


int main(){
    int socketServidor;
    int socketCliente;
    struct sockaddr_in endereco_servidor;
    struct sockaddr_in endereco_conexao;
    int limite_clientes = 128;
    socklen_t tamanho_endereco;
    int valor_opcao = 1;
    //cria as pastas de dados (o servidor pode iniciar num diretório/volume vazio)
    const char *pastas[] = {"logs", "dados", "ArquivoID", DIR_TRECHOS, "Avisos", "transacoes"};
    for (size_t k = 0; k < sizeof(pastas) / sizeof(pastas[0]); k++) mkdir(pastas[k], 0755);
    signal(SIGPIPE, SIG_IGN);
    //atualiza o id do trecho
    encontrarID();
    //acerta o contador conforme os arquivos que existem
    recalcularContadorTrechos();
    //remove travas transitórias deixadas por uma queda durante o cancelamento do motorista
    recuperarTrechosEmCancelamento();
    //pasta dos itinerários; desfaz os que ficaram PENDENTES se o servidor tiver caído antes
    mkdir(DIR_ITINERARIOS, 0755);
    recuperarItinerarios();
    mapa = carregarGrafoDeArquivo("mapa.txt");

    if (mapa == NULL){
        log_mensagem(LOG_ERROR, "Falha ao criar o grafo de mapa: %m");
        exit(EXIT_FAILURE);
    }
    
    //configuração do consórcio + recuperação após queda (participante e coordenador do 2PC).
    //Precisa vir depois de recuperarItinerarios e ANTES de aceitar qualquer requisição.
    if (!consorcioIniciar()) {
        log_mensagem(LOG_ERROR, "Falha ao iniciar o modulo do consorcio");
        exit(EXIT_FAILURE);
    }
    const int PORT = consorcioPortaClientes();
    const int REST_PORT = consorcioPortaRest();

    /* API REST para comunicação entre empresas do consórcio. Uma thread por conexão: um PREPARE pode esperar
       (wait-die) por um COMMIT/ABORT que chega em outra conexão, então não pode haver uma única thread atendendo tudo. */
    struct MHD_Daemon *apiRest = MHD_start_daemon(
        MHD_USE_INTERNAL_POLLING_THREAD | MHD_USE_THREAD_PER_CONNECTION,
        REST_PORT,
        NULL, NULL,
        &consorcioHandlerRest, NULL,
        MHD_OPTION_NOTIFY_COMPLETED, &consorcioLiberarRequisicao, NULL,
        MHD_OPTION_CONNECTION_TIMEOUT, (unsigned int)15,
        MHD_OPTION_CONNECTION_LIMIT, (unsigned int)1000,
        MHD_OPTION_END);
    if (apiRest == NULL) {
        log_mensagem(LOG_ERROR, "Não foi possível iniciar a API REST na porta %d", REST_PORT);
        exit(EXIT_FAILURE);
    }
    log_mensagem(LOG_INFO, "API REST entre servidores iniciada na porta %d", REST_PORT);

    //cria o socket do servidor
    if ((socketServidor = socket(AF_INET, SOCK_STREAM, 0)) < 0){
        log_mensagem(LOG_ERROR, "Falha ao criar o socket do servidor: %m");
        exit(EXIT_FAILURE);
    }

    int status = setsockopt(socketServidor, SOL_SOCKET,SO_REUSEADDR , &valor_opcao,sizeof(valor_opcao));

    if(status < 0){
        log_mensagem(LOG_ERROR, "Falha ao criar o socket do servidor: %m");
        exit(EXIT_FAILURE);
    }

    //relaciona o endereço
    memset(&endereco_servidor, 0, sizeof(endereco_servidor));
    endereco_servidor.sin_family = AF_INET;
    endereco_servidor.sin_port = htons(PORT);
    endereco_servidor.sin_addr.s_addr = INADDR_ANY;

    //ativa o socket 
    status = bind(socketServidor, (struct sockaddr*)&endereco_servidor, sizeof(struct sockaddr));

    if(status < 0){
        log_mensagem(LOG_ERROR, "Falha ao criar o socket do servidor: %m");
        exit(EXIT_FAILURE);
    }

    //espera outros sockets conectarem
    status = listen(socketServidor, limite_clientes);

    if(status < 0){
        log_mensagem(LOG_ERROR, "Falha ao criar esperar dispositivos: %m");
        exit(EXIT_FAILURE);
    }

    pthread_t threadLimpeza;
    //cria a thread de limpeza
    if (pthread_create(&threadLimpeza, NULL, rotinaLimpezaTrechos, NULL) != 0) {
        log_mensagem(LOG_ERROR, "Falha ao criar a thread de limpeza: %m");
    } else {
        pthread_detach(threadLimpeza);
    }

    tamanho_endereco = sizeof(endereco_conexao);
    
    printf("==================================================\n");
    printf("        DISPOSITIVOS CONECTADOS NA PORTA %d\n", PORT);
    printf("==================================================\n");
    log_mensagem(LOG_INFO, "Servidor iniciado na porta %d", PORT);

    int i = 0;
    while (1){
        //função para aceitar a conexão de outros sockets
        socketCliente = accept(socketServidor, (struct sockaddr*)&endereco_conexao, &tamanho_endereco);
        if(socketCliente < 0){
            log_mensagem(LOG_ERROR, "Falha ao criar o socket do servidor: %m");
            continue;
        }
            
        log_mensagem(LOG_INFO, "Novo dispositivo conectado. Socket ID: %d", socketCliente);

        int *novo_sock = malloc(sizeof(int));
        *novo_sock = socketCliente;
        pthread_t threadID;
        //cria e coloca a thread para cuidar do socket que chegou (cliente ou motorista)
        if ((pthread_create(&threadID, NULL, rotinaTratamento, novo_sock)) != 0){
            log_mensagem(LOG_ERROR, "Falha ao criar a thread para o cliente: %m");
            free(novo_sock);
            close(socketCliente);
        } else {
            pthread_detach(threadID);
        }
        i++;
    }
    //fecha o socket do servidor
    close(socketServidor);
    MHD_stop_daemon(apiRest);
    pthread_mutex_destroy(&logMutex);
    destruirGerenciadorDeTravas();
    return 0;
}