#define _POSIX_C_SOURCE 200809L
#include "besu_client.h"

#include <curl/curl.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BESU_MAX_RESPOSTA (2U * 1024U * 1024U)

struct BufferHttp {
    char *dados;
    size_t tamanho;
    size_t capacidade;
    int excedeu_limite;
};

static pthread_once_t curl_once = PTHREAD_ONCE_INIT;
static CURLcode curl_init_result = CURLE_FAILED_INIT;
static unsigned int rpc_id = 1;

static void inicializar_curl_global(void) {
    curl_init_result = curl_global_init(CURL_GLOBAL_DEFAULT);
}

static void definir_erro(char *destino, size_t capacidade, const char *mensagem) {
    if (!destino || capacidade == 0) return;
    snprintf(destino, capacidade, "%s", mensagem ? mensagem : "erro desconhecido");
}

static size_t receber_http(char *dados, size_t tamanho, size_t nmemb, void *usuario) {
    struct BufferHttp *buffer = usuario;
    size_t bytes = tamanho * nmemb;
    if (!buffer || bytes == 0) return bytes;
    if (bytes > BESU_MAX_RESPOSTA - buffer->tamanho) {
        buffer->excedeu_limite = 1;
        return 0;
    }
    size_t necessario = buffer->tamanho + bytes + 1;
    if (necessario > buffer->capacidade) {
        size_t nova = buffer->capacidade ? buffer->capacidade : 4096;
        while (nova < necessario) nova *= 2;
        if (nova > BESU_MAX_RESPOSTA + 1) nova = BESU_MAX_RESPOSTA + 1;
        char *tmp = realloc(buffer->dados, nova);
        if (!tmp) return 0;
        buffer->dados = tmp;
        buffer->capacidade = nova;
    }
    memcpy(buffer->dados + buffer->tamanho, dados, bytes);
    buffer->tamanho += bytes;
    buffer->dados[buffer->tamanho] = '\0';
    return bytes;
}

int besu_cliente_inicializar(BesuCliente *cliente, const char *url, long timeout_ms) {
    if (!cliente || !url || !*url) return 0;
    memset(cliente, 0, sizeof(*cliente));
    cliente->url = strdup(url);
    if (!cliente->url) return 0;
    cliente->timeout_ms = timeout_ms > 0 ? timeout_ms : 10000;
    pthread_once(&curl_once, inicializar_curl_global);
    if (curl_init_result != CURLE_OK) {
        free(cliente->url);
        memset(cliente, 0, sizeof(*cliente));
        return 0;
    }
    return 1;
}

void besu_cliente_destruir(BesuCliente *cliente) {
    if (!cliente) return;
    free(cliente->url);
    memset(cliente, 0, sizeof(*cliente));
}

int besu_rpc(BesuCliente *cliente, const char *metodo, const cJSON *params,
             cJSON **resultado, char *erro, size_t tamanho_erro) {
    if (resultado) *resultado = NULL;
    if (!cliente || !cliente->url || !metodo || !*metodo || !cJSON_IsArray(params)) {
        definir_erro(erro, tamanho_erro, "cliente, método ou parâmetros JSON-RPC inválidos");
        return 0;
    }

    cJSON *pedido = cJSON_CreateObject();
    if (!pedido) {
        definir_erro(erro, tamanho_erro, "sem memória para montar pedido JSON-RPC");
        return 0;
    }
    unsigned int id = __sync_fetch_and_add(&rpc_id, 1);
    cJSON *params_copia = cJSON_Duplicate(params, 1);
    if (!params_copia) {
        cJSON_Delete(pedido);
        definir_erro(erro, tamanho_erro, "sem memória para copiar parâmetros JSON-RPC");
        return 0;
    }
    cJSON_AddStringToObject(pedido, "jsonrpc", "2.0");
    cJSON_AddStringToObject(pedido, "method", metodo);
    cJSON_AddItemToObject(pedido, "params", params_copia);
    cJSON_AddNumberToObject(pedido, "id", id);

    char *corpo = cJSON_PrintUnformatted(pedido);
    cJSON_Delete(pedido);
    if (!corpo) {
        definir_erro(erro, tamanho_erro, "falha ao serializar pedido JSON-RPC");
        return 0;
    }

    CURL *curl = curl_easy_init();
    if (!curl) {
        free(corpo);
        definir_erro(erro, tamanho_erro, "falha ao criar sessão HTTP");
        return 0;
    }

    struct BufferHttp resposta = {0};
    struct curl_slist *cabecalhos = NULL;
    cabecalhos = curl_slist_append(cabecalhos, "Content-Type: application/json");
    cabecalhos = curl_slist_append(cabecalhos, "Accept: application/json");

    curl_easy_setopt(curl, CURLOPT_URL, cliente->url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, cabecalhos);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, corpo);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)strlen(corpo));
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receber_http);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resposta);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, cliente->timeout_ms);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, cliente->timeout_ms < 3000 ? cliente->timeout_ms : 3000);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    CURLcode rc = curl_easy_perform(curl);
    long status_http = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status_http);
    curl_slist_free_all(cabecalhos);
    curl_easy_cleanup(curl);
    free(corpo);

    if (rc != CURLE_OK) {
        char mensagem[256];
        snprintf(mensagem, sizeof(mensagem), "falha HTTP/JSON-RPC: %s%s",
                 resposta.excedeu_limite ? "resposta excedeu o limite; " : "", curl_easy_strerror(rc));
        definir_erro(erro, tamanho_erro, mensagem);
        free(resposta.dados);
        return 0;
    }
    if (status_http < 200 || status_http >= 300 || !resposta.dados) {
        char mensagem[256];
        snprintf(mensagem, sizeof(mensagem), "endpoint Besu respondeu HTTP %ld", status_http);
        definir_erro(erro, tamanho_erro, mensagem);
        free(resposta.dados);
        return 0;
    }

    cJSON *json = cJSON_Parse(resposta.dados);
    free(resposta.dados);
    if (!json) {
        definir_erro(erro, tamanho_erro, "resposta do Besu não contém JSON válido");
        return 0;
    }

    cJSON *erro_rpc = cJSON_GetObjectItemCaseSensitive(json, "error");
    if (cJSON_IsObject(erro_rpc)) {
        const char *mensagem = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(erro_rpc, "message"));
        char texto[512];
        snprintf(texto, sizeof(texto), "erro JSON-RPC: %s", mensagem ? mensagem : "sem mensagem");
        definir_erro(erro, tamanho_erro, texto);
        cJSON_Delete(json);
        return 0;
    }

    cJSON *res = cJSON_GetObjectItemCaseSensitive(json, "result");
    if (!res) {
        definir_erro(erro, tamanho_erro, "resposta JSON-RPC sem campo result");
        cJSON_Delete(json);
        return 0;
    }
    if (resultado) {
        *resultado = cJSON_Duplicate(res, 1);
        if (!*resultado) {
            definir_erro(erro, tamanho_erro, "sem memória para copiar resultado JSON-RPC");
            cJSON_Delete(json);
            return 0;
        }
    }
    cJSON_Delete(json);
    if (erro && tamanho_erro) erro[0] = '\0';
    return 1;
}

static int hex_para_u64(const char *hex, uint64_t *valor) {
    if (!hex || !valor) return 0;
    if (strncmp(hex, "0x", 2) == 0) hex += 2;
    if (!*hex) return 0;
    char *fim = NULL;
    errno = 0;
    unsigned long long convertido = strtoull(hex, &fim, 16);
    if (errno == ERANGE || !fim || fim == hex || *fim != '\0') return 0;
    *valor = (uint64_t)convertido;
    return 1;
}

int besu_obter_chain_id(BesuCliente *cliente, uint64_t *chain_id,
                        char *erro, size_t tamanho_erro) {
    if (!chain_id) return 0;
    cJSON *params = cJSON_CreateArray(), *resultado = NULL;
    int ok = besu_rpc(cliente, "eth_chainId", params, &resultado, erro, tamanho_erro);
    cJSON_Delete(params);
    if (!ok) return 0;
    const char *valor = cJSON_GetStringValue(resultado);
    ok = hex_para_u64(valor, chain_id);
    if (!ok) definir_erro(erro, tamanho_erro, "eth_chainId retornou valor hexadecimal inválido");
    cJSON_Delete(resultado);
    return ok;
}

int besu_obter_numero_bloco(BesuCliente *cliente, uint64_t *numero_bloco,
                            char *erro, size_t tamanho_erro) {
    if (!numero_bloco) return 0;
    cJSON *params = cJSON_CreateArray(), *resultado = NULL;
    int ok = besu_rpc(cliente, "eth_blockNumber", params, &resultado, erro, tamanho_erro);
    cJSON_Delete(params);
    if (!ok) return 0;
    const char *valor = cJSON_GetStringValue(resultado);
    ok = hex_para_u64(valor, numero_bloco);
    if (!ok) definir_erro(erro, tamanho_erro, "eth_blockNumber retornou valor hexadecimal inválido");
    cJSON_Delete(resultado);
    return ok;
}

int besu_eth_call(BesuCliente *cliente, const char *contrato,
                  const char *remetente, const char *calldata,
                  char *retorno_hex, size_t tamanho_retorno,
                  char *erro, size_t tamanho_erro) {
    if (!contrato || !calldata || !retorno_hex || tamanho_retorno == 0) {
        definir_erro(erro, tamanho_erro, "parâmetros de eth_call inválidos");
        return 0;
    }
    cJSON *params = cJSON_CreateArray();
    cJSON *chamada = cJSON_CreateObject();
    cJSON_AddStringToObject(chamada, "to", contrato);
    if (remetente && *remetente) cJSON_AddStringToObject(chamada, "from", remetente);
    cJSON_AddStringToObject(chamada, "data", calldata);
    cJSON_AddItemToArray(params, chamada);
    cJSON_AddItemToArray(params, cJSON_CreateString("latest"));

    cJSON *resultado = NULL;
    int ok = besu_rpc(cliente, "eth_call", params, &resultado, erro, tamanho_erro);
    cJSON_Delete(params);
    if (!ok) return 0;
    const char *valor = cJSON_GetStringValue(resultado);
    if (!valor || strlen(valor) + 1 > tamanho_retorno) {
        definir_erro(erro, tamanho_erro, "retorno de eth_call ausente ou buffer insuficiente");
        cJSON_Delete(resultado);
        return 0;
    }
    strcpy(retorno_hex, valor);
    cJSON_Delete(resultado);
    return 1;
}

int besu_enviar_transacao_assinada(BesuCliente *cliente, const char *transacao_raw,
                                   char *hash_tx, size_t tamanho_hash,
                                   char *erro, size_t tamanho_erro) {
    if (!transacao_raw || strncmp(transacao_raw, "0x", 2) != 0 || !hash_tx || tamanho_hash < 67) {
        definir_erro(erro, tamanho_erro, "transação raw ou buffer de hash inválido");
        return 0;
    }
    cJSON *params = cJSON_CreateArray(), *resultado = NULL;
    cJSON_AddItemToArray(params, cJSON_CreateString(transacao_raw));
    int ok = besu_rpc(cliente, "eth_sendRawTransaction", params, &resultado, erro, tamanho_erro);
    cJSON_Delete(params);
    if (!ok) return 0;
    const char *hash = cJSON_GetStringValue(resultado);
    if (!hash || strlen(hash) + 1 > tamanho_hash) {
        definir_erro(erro, tamanho_erro, "hash retornado pelo Besu inválido ou buffer insuficiente");
        cJSON_Delete(resultado);
        return 0;
    }
    strcpy(hash_tx, hash);
    cJSON_Delete(resultado);
    return 1;
}

int besu_obter_recibo(BesuCliente *cliente, const char *hash_tx, cJSON **resultado,
                      char *erro, size_t tamanho_erro) {
    if (resultado) *resultado = NULL;
    if (!hash_tx || strncmp(hash_tx, "0x", 2) != 0) {
        definir_erro(erro, tamanho_erro, "hash de transação inválido");
        return 0;
    }
    cJSON *params = cJSON_CreateArray(), *res = NULL;
    cJSON_AddItemToArray(params, cJSON_CreateString(hash_tx));
    int ok = besu_rpc(cliente, "eth_getTransactionReceipt", params, &res, erro, tamanho_erro);
    cJSON_Delete(params);
    if (!ok) return 0;
    if (cJSON_IsNull(res)) {
        cJSON_Delete(res);
        return 1; /* operação bem-sucedida; ainda não minerada */
    }
    if (!cJSON_IsObject(res)) {
        cJSON_Delete(res);
        definir_erro(erro, tamanho_erro, "recibo retornado pelo Besu não é um objeto");
        return 0;
    }
    if (resultado) *resultado = res;
    else cJSON_Delete(res);
    return 1;
}
