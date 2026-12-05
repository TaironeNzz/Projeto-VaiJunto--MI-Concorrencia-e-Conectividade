#define _GNU_SOURCE
#include "vjchain.h"
#include "besu_client.h"
#include "vjabi.h"
#include "carteira.h"
#include "transacao.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>
#include <openssl/crypto.h>

static VjContratos cfg;
static BesuCliente rpc;
static int rpc_ok = 0;
static carteira conta_empresa;               /* conta própria da empresa (só para chamadas sem permissão) */
static pthread_mutex_t mutex_empresa = PTHREAD_MUTEX_INITIALIZER;
static unsigned long long max_fee = 0, prio_fee = 0;

#define GAS_LIMITE 6000000ULL

int vjchain_habilitado(void) { return cfg.habilitado; }
const VjContratos *vjchain_contratos(void) { return &cfg; }

static long long agora_ms(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void copiar_end(char *dest, const char *env) {
    const char *v = getenv(env);
    dest[0] = 0;
    if (v && carteira_endereco_validar(v)) snprintf(dest, 43, "%s", v);
}

int vjchain_iniciar(void) {
    memset(&cfg, 0, sizeof(cfg));
    const char *hab = getenv("VAIJUNTO_BESU_ENABLED");
    if (!hab || strcmp(hab, "1") != 0) return 0;
    const char *url = getenv("BESU_RPC_URL");
    if (!url || !*url) url = "http://127.0.0.1:8545";
    const char *cid = getenv("BESU_CHAIN_ID");
    cfg.chain_id = (cid && *cid) ? strtoull(cid, NULL, 10) : 0;
    copiar_end(cfg.token, "VAIJUNTO_TOKEN_ADDRESS");
    copiar_end(cfg.escrow, "BESU_ESCROW_ADDRESS");
    copiar_end(cfg.registro, "VAIJUNTO_REGISTRO_ADDRESS");
    copiar_end(cfg.reputacao, "VAIJUNTO_REPUTACAO_ADDRESS");
    if (!cfg.chain_id || !cfg.token[0] || !cfg.escrow[0] || !cfg.registro[0] || !cfg.reputacao[0]) return 0;
    long to = 15000;
    if (!besu_cliente_inicializar(&rpc, url, to)) return 0;
    rpc_ok = 1;
    const char *mf = getenv("BESU_MAX_FEE_WEI");
    if (mf && *mf) max_fee = strtoull(mf, NULL, 10);
    prio_fee = max_fee;

    const char *pk = getenv("EMPRESA_PRIVATE_KEY");
    unsigned char chave[32];
    if (pk && vjabi_hex_para_bytes(pk, chave, 32) == 32 && carteira_importar_chave_privada(&conta_empresa, chave)) {
        OPENSSL_cleanse(chave, sizeof(chave));
    } else if (inicializar_carteira(&conta_empresa) != 0) {
        return 0;
    }
    cfg.habilitado = 1;
    return 1;
}

/* ---------------------------------------------------------------- RPC básico */

static unsigned long long hex_u64(const char *h) { return h ? strtoull(h, NULL, 16) : 0; }

static int rpc_str(const char *metodo, cJSON *params, char **saida) {
    cJSON *res = NULL; char erro[256] = {0};
    *saida = NULL;
    int ok = besu_rpc(&rpc, metodo, params, &res, erro, sizeof(erro));
    cJSON_Delete(params);
    if (!ok) return 0;
    if (cJSON_IsString(res)) *saida = strdup(res->valuestring);
    cJSON_Delete(res);
    return *saida != NULL;
}

static unsigned long long nonce_pendente(const char *endereco) {
    cJSON *p = cJSON_CreateArray();
    cJSON_AddItemToArray(p, cJSON_CreateString(endereco));
    cJSON_AddItemToArray(p, cJSON_CreateString("pending"));
    char *s = NULL;
    unsigned long long n = 0;
    if (rpc_str("eth_getTransactionCount", p, &s)) n = hex_u64(s);
    free(s);
    return n;
}

/* eth_call. Devolve bytes alocados (free) e o tamanho; NULL se falhar/reverter. */
static unsigned char *chamar(const char *contrato, const char *calldata, size_t *tam) {
    cJSON *p = cJSON_CreateArray();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "from", conta_empresa.endereco);
    cJSON_AddStringToObject(o, "to", contrato);
    cJSON_AddStringToObject(o, "data", calldata);
    cJSON_AddItemToArray(p, o);
    cJSON_AddItemToArray(p, cJSON_CreateString("latest"));
    char *hex = NULL;
    if (!rpc_str("eth_call", p, &hex)) return NULL;
    size_t n = strlen(hex);
    unsigned char *b = malloc(n / 2 + 1);
    long len = b ? vjabi_hex_para_bytes(hex, b, n / 2 + 1) : -1;
    free(hex);
    if (len < 0) { free(b); return NULL; }
    *tam = (size_t)len;
    return b;
}

static unsigned char *chamar_id(const char *contrato, const char *sig, const unsigned char id[32], size_t *tam) {
    VjArg a[] = { vjarg_b32(id) };
    char *cd = vjabi_codificar(sig, a, 1);
    unsigned char *r = cd ? chamar(contrato, cd, tam) : NULL;
    free(cd);
    return r;
}

static unsigned char *chamar_addr(const char *contrato, const char *sig, const char *addr, size_t *tam) {
    VjArg a[] = { vjarg_addr(addr) };
    char *cd = vjabi_codificar(sig, a, 1);
    unsigned char *r = cd ? chamar(contrato, cd, tam) : NULL;
    free(cd);
    return r;
}

static void hex32(const unsigned char *d, size_t n, size_t i, char out[67]) {
    if ((i + 1) * 32 > n) { out[0] = 0; return; }
    vjabi_bytes_para_hex(d + 32 * i, 32, out, 67);
}

static void wei_campos(cJSON *o, const char *chave, const unsigned char *d, size_t n, size_t i) {
    if ((i + 1) * 32 > n) return;
    char dec[64], exato[100], nome[64];
    vjabi_wei_para_decimal(d + 32 * i, dec, sizeof(dec));
    vjabi_wei_para_inteiro_str(d + 32 * i, exato, sizeof(exato));
    cJSON_AddStringToObject(o, chave, dec);
    snprintf(nome, sizeof(nome), "%sWei", chave);
    cJSON_AddStringToObject(o, nome, exato);
}

static int hex_id(const char *h, unsigned char id[32]) { return h && vjabi_hex_para_bytes(h, id, 32) == 32 && strlen(h) == 66; }

static cJSON *erro_json(const char *msg) { cJSON *o = cJSON_CreateObject(); cJSON_AddStringToObject(o, "erro", msg); return o; }

/* ------------------------------------------------------------------ parâmetros */

cJSON *vjchain_parametros(const char *endereco) {
    if (!cfg.habilitado) return erro_json("BLOCKCHAIN_DESABILITADA");
    if (!carteira_endereco_validar(endereco)) return erro_json("ENDERECO_INVALIDO");
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "chainId", (double)cfg.chain_id);
    cJSON *c = cJSON_AddObjectToObject(o, "contratos");
    cJSON_AddStringToObject(c, "token", cfg.token);
    cJSON_AddStringToObject(c, "escrow", cfg.escrow);
    cJSON_AddStringToObject(c, "registro", cfg.registro);
    cJSON_AddStringToObject(c, "reputacao", cfg.reputacao);
    char buf[32];
    snprintf(buf, sizeof(buf), "%llu", nonce_pendente(endereco));
    cJSON_AddStringToObject(o, "nonce", buf);
    snprintf(buf, sizeof(buf), "%llu", max_fee); cJSON_AddStringToObject(o, "maxFeePerGas", buf);
    snprintf(buf, sizeof(buf), "%llu", prio_fee); cJSON_AddStringToObject(o, "maxPriorityFeePerGas", buf);
    snprintf(buf, sizeof(buf), "%llu", GAS_LIMITE); cJSON_AddStringToObject(o, "gasLimit", buf);
    return o;
}

/* ---------------------------------------------------------------- repasse */

static const char *nome_evento(const char *topic0) {
    static const char *sigs[] = {
        "TrechoCadastrado(bytes32,address,uint32,uint32,string,string,uint64,uint16,uint256)",
        "TrechoCancelado(bytes32,address)", "ItinerarioReservado(bytes32,address,uint256)",
        "TrechoConcluido(bytes32,bytes32,address)", "ItinerarioConcluido(bytes32,address)",
        "ItinerarioCancelado(bytes32,address)", "ReservationFunded(bytes32,address,uint256,uint64)",
        "SegmentCompleted(bytes32,address,uint256)", "PassengerConfirmed(bytes32,address)",
        "PaymentReleased(bytes32,uint256,uint256)", "ReservationCancelled(bytes32,address,uint256,uint256)",
        "ReservationCancelledByDriver(bytes32,address,uint256)", "Transfer(address,address,uint256)",
        "Approval(address,address,uint256)",
        "ReputationRecorded(uint256,bytes32,address,address,uint8,uint8,bytes32,uint64)", NULL };
    static char nomes[16][40]; static char hashes[16][67]; static int pronto = 0;
    if (!pronto) {
        for (int i = 0; sigs[i]; i++) {
            unsigned char h[32];
            carteira_keccak256((const unsigned char *)sigs[i], strlen(sigs[i]), h);
            vjabi_bytes_para_hex(h, 32, hashes[i], 67);
            size_t k = strcspn(sigs[i], "(");
            snprintf(nomes[i], sizeof(nomes[i]), "%.*s", (int)k, sigs[i]);
        }
        pronto = 1;
    }
    for (int i = 0; sigs[i]; i++) if (topic0 && strcasecmp(topic0, hashes[i]) == 0) return nomes[i];
    return NULL;
}

static cJSON *resumo_recibo(cJSON *recibo, const char *hash) {
    cJSON *o = cJSON_CreateObject();
    const char *st = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(recibo, "status"));
    cJSON_AddStringToObject(o, "status", (st && strcmp(st, "0x1") == 0) ? "CONFIRMADA" : "REVERTIDA");
    cJSON_AddStringToObject(o, "txHash", hash);
    const char *bn = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(recibo, "blockNumber"));
    cJSON_AddNumberToObject(o, "blockNumber", (double)hex_u64(bn));
    cJSON *ev = cJSON_AddArrayToObject(o, "eventos"), *lg;
    cJSON_ArrayForEach(lg, cJSON_GetObjectItemCaseSensitive(recibo, "logs")) {
        const char *t0 = cJSON_GetStringValue(cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(lg, "topics"), 0));
        const char *nm = nome_evento(t0);
        if (nm) cJSON_AddItemToArray(ev, cJSON_CreateString(nm));
    }
    return o;
}

/* hash local da transação raw (keccak dos bytes) */
static int hash_raw(const char *raw, char saida[67]) {
    size_t n = strlen(raw);
    if (n < 6 || n > 131074) return 0;
    unsigned char *b = malloc(n / 2 + 1); unsigned char h[32];
    if (!b) return 0;
    long len = vjabi_hex_para_bytes(raw, b, n / 2 + 1);
    int ok = len > 0 && carteira_keccak256(b, (size_t)len, h);
    free(b);
    if (ok) vjabi_bytes_para_hex(h, 32, saida, 67);
    return ok;
}

static cJSON *esperar_recibo(const char *hash, int timeout_ms) {
    long long limite = agora_ms() + timeout_ms;
    char erro[256];
    do {
        cJSON *rec = NULL;
        if (besu_obter_recibo(&rpc, hash, &rec, erro, sizeof(erro)) && rec) {
            cJSON *r = resumo_recibo(rec, hash);
            cJSON_Delete(rec);
            return r;
        }
        usleep(150000);
    } while (agora_ms() < limite);
    return NULL;
}

cJSON *vjchain_repassar(const char *raw, int timeout_ms) {
    if (!cfg.habilitado) return erro_json("BLOCKCHAIN_DESABILITADA");
    char hash[67];
    if (!raw || strncmp(raw, "0x", 2) != 0 || !hash_raw(raw, hash)) return erro_json("TRANSACAO_INVALIDA");
    char hash_rpc[80] = {0}, erro[512] = {0};
    int enviado = besu_enviar_transacao_assinada(&rpc, raw, hash_rpc, sizeof(hash_rpc), erro, sizeof(erro));
    if (!enviado && !(strstr(erro, "already known") || strstr(erro, "known transaction") ||
                      strstr(erro, "already imported") || strstr(erro, "nonce too low"))) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "status", "REJEITADA");
        cJSON_AddStringToObject(o, "txHash", hash);
        cJSON_AddStringToObject(o, "erro", erro);
        return o;
    }
    cJSON *r = esperar_recibo(hash, timeout_ms > 0 ? timeout_ms : 15000);
    if (r) return r;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "status", "PENDENTE");
    cJSON_AddStringToObject(o, "txHash", hash);
    return o;
}

/* chamada com a conta da empresa (somente funções sem permissão) */
int vjchain_chamada_empresa(const char *contrato, const char *calldata, char *erro, size_t tam_erro) {
    if (erro && tam_erro) erro[0] = 0;
    if (!cfg.habilitado) return 0;
    pthread_mutex_lock(&mutex_empresa);
    unsigned char dados[4096];
    long nd = vjabi_hex_para_bytes(calldata, dados, sizeof(dados));
    int ok = 0;
    if (nd > 0) {
        TransacaoEIP1559 tx; memset(&tx, 0, sizeof(tx));
        tx.chain_id = cfg.chain_id;
        tx.nonce = nonce_pendente(conta_empresa.endereco);
        tx.max_fee_per_gas = max_fee; tx.max_priority_fee_per_gas = prio_fee;
        tx.gas_limit = GAS_LIMITE;
        snprintf(tx.destinatario, sizeof(tx.destinatario), "%s", contrato);
        tx.dados = dados; tx.tamanho_dados = (size_t)nd;
        char *raw = malloc(2 * (size_t)nd + 1024);
        size_t rn = 0;
        if (raw && transacao_eip1559_assinar_hex(&tx, conta_empresa.chave_privada, raw, 2 * (size_t)nd + 1024, &rn) == 0) {
            cJSON *r = vjchain_repassar(raw, 15000);
            const char *st = r ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(r, "status")) : NULL;
            ok = st && strcmp(st, "CONFIRMADA") == 0;
            if (!ok && erro && tam_erro) snprintf(erro, tam_erro, "%s", st ? st : "sem resposta");
            cJSON_Delete(r);
        }
        free(raw);
    }
    pthread_mutex_unlock(&mutex_empresa);
    return ok;
}

/* ------------------------------------------------------- consultas decodificadas */

static const char *NOME_STATUS_TRECHO[] = { "INEXISTENTE", "ATIVO", "CANCELADO" };
static const char *NOME_STATUS_ITIN[] = { "INEXISTENTE", "RESERVADO", "CONCLUIDO", "CANCELADO" };
static const char *NOME_STATUS_ESCROW[] = { "INEXISTENTE", "BLOQUEADO", "PAGO", "CANCELADO" };
static const char *NOME_EVENTO[] = { "TRECHO_CADASTRADO", "TRECHO_CANCELADO", "ITINERARIO_RESERVADO",
                                     "TRECHO_CONCLUIDO", "ITINERARIO_CONCLUIDO", "ITINERARIO_CANCELADO" };
static const char *NOME_REP[] = { "AVALIACAO", "AUSENCIA_EMBARQUE", "CANCELAMENTO_TARDIO", "DENUNCIA" };

static const char *nome_de(const char **tab, size_t n, uint64_t i) { return i < n ? tab[i] : "?"; }
#define NOME(tab, i) nome_de(tab, sizeof(tab) / sizeof(tab[0]), i)

static void str_dinamica(cJSON *o, const char *chave, const unsigned char *base, size_t n, size_t off) {
    if (off + 32 > n) return;
    uint64_t len = vjabi_palavra_u64(base + off, n - off, 0);
    if (off + 32 + len > n) return;
    char *s = calloc(1, len + 1);
    if (!s) return;
    memcpy(s, base + off + 32, len);
    cJSON_AddStringToObject(o, chave, s);
    free(s);
}

static cJSON *json_trecho(const unsigned char id[32]) {
    size_t n = 0;
    unsigned char *d = chamar_id(cfg.registro, "getTrecho(bytes32)", id, &n);
    if (!d || n < 32 * 14) { free(d); return NULL; }
    const unsigned char *s = d + 32;           /* struct dinâmica: 1ª palavra é o offset (0x20) */
    size_t ns = n - 32;
    cJSON *o = cJSON_CreateObject();
    char h[67], a[43];
    hex32(s, ns, 0, h); cJSON_AddStringToObject(o, "trechoId", h);
    vjabi_palavra_endereco(s, ns, 1, a); cJSON_AddStringToObject(o, "motorista", a);
    cJSON_AddNumberToObject(o, "empresaId", (double)vjabi_palavra_u64(s, ns, 2));
    cJSON_AddNumberToObject(o, "idLocal", (double)vjabi_palavra_u64(s, ns, 3));
    cJSON_AddNumberToObject(o, "partidaEm", (double)vjabi_palavra_u64(s, ns, 4));
    cJSON_AddNumberToObject(o, "cadastradoEm", (double)vjabi_palavra_u64(s, ns, 5));
    cJSON_AddNumberToObject(o, "canceladoEm", (double)vjabi_palavra_u64(s, ns, 6));
    cJSON_AddNumberToObject(o, "capacidade", (double)vjabi_palavra_u64(s, ns, 7));
    cJSON_AddNumberToObject(o, "reservados", (double)vjabi_palavra_u64(s, ns, 8));
    wei_campos(o, "preco", s, ns, 9);
    cJSON_AddStringToObject(o, "status", NOME(NOME_STATUS_TRECHO, vjabi_palavra_u64(s, ns, 10)));
    str_dinamica(o, "origem", s, ns, (size_t)vjabi_palavra_u64(s, ns, 11));
    str_dinamica(o, "destino", s, ns, (size_t)vjabi_palavra_u64(s, ns, 12));
    free(d);
    return o;
}

static cJSON *lista_u256(const unsigned char *d, size_t n, int como_b32) {
    cJSON *arr = cJSON_CreateArray();
    if (n < 64) return arr;
    size_t off = (size_t)vjabi_palavra_u64(d, n, 0), len;
    if (off + 32 > n) return arr;
    len = (size_t)vjabi_palavra_u64(d + off, n - off, 0);
    for (size_t i = 0; i < len && off + 32 * (i + 2) <= n; i++) {
        if (como_b32) { char h[67]; vjabi_bytes_para_hex(d + off + 32 * (i + 1), 32, h, 67); cJSON_AddItemToArray(arr, cJSON_CreateString(h)); }
        else cJSON_AddItemToArray(arr, cJSON_CreateNumber((double)vjabi_palavra_u64(d + off + 32, n - off - 32, i)));
    }
    return arr;
}

static cJSON *json_evento(uint64_t idx) {
    unsigned char w[32] = {0};
    for (int k = 0; k < 8; k++) w[31 - k] = (unsigned char)(idx >> (8 * k));
    VjArg a[] = { vjarg_u256(w) };
    char *cd = vjabi_codificar("getEvento(uint256)", a, 1);
    size_t n = 0;
    unsigned char *d = cd ? chamar(cfg.registro, cd, &n) : NULL;
    free(cd);
    if (!d || n < 32 * 6) { free(d); return NULL; }
    cJSON *o = cJSON_CreateObject(); char h[67], ad[43];
    cJSON_AddNumberToObject(o, "id", (double)vjabi_palavra_u64(d, n, 0));
    cJSON_AddStringToObject(o, "tipo", NOME(NOME_EVENTO, vjabi_palavra_u64(d, n, 1)));
    hex32(d, n, 2, h); if (strcmp(h, "0x0000000000000000000000000000000000000000000000000000000000000000") != 0) cJSON_AddStringToObject(o, "trechoId", h);
    hex32(d, n, 3, h); if (strcmp(h, "0x0000000000000000000000000000000000000000000000000000000000000000") != 0) cJSON_AddStringToObject(o, "itinerarioId", h);
    vjabi_palavra_endereco(d, n, 4, ad); cJSON_AddStringToObject(o, "autor", ad);
    cJSON_AddNumberToObject(o, "timestamp", (double)vjabi_palavra_u64(d, n, 5));
    free(d);
    return o;
}

static cJSON *json_itinerario(const unsigned char id[32]) {
    size_t n = 0;
    unsigned char *d = chamar_id(cfg.registro, "getItinerario(bytes32)", id, &n);
    if (!d || n < 32 * 6) { free(d); return erro_json("ITINERARIO_INEXISTENTE"); }
    cJSON *o = cJSON_CreateObject(); char h[67], a[43];
    vjabi_bytes_para_hex(id, 32, h, 67); cJSON_AddStringToObject(o, "itinerarioId", h);
    vjabi_palavra_endereco(d, n, 0, a); cJSON_AddStringToObject(o, "passageiro", a);
    cJSON_AddStringToObject(o, "statusRegistro", NOME(NOME_STATUS_ITIN, vjabi_palavra_u64(d, n, 1)));
    cJSON_AddNumberToObject(o, "criadoEm", (double)vjabi_palavra_u64(d, n, 2));
    cJSON_AddNumberToObject(o, "encerradoEm", (double)vjabi_palavra_u64(d, n, 3));
    size_t off = (size_t)vjabi_palavra_u64(d, n, 4);
    size_t qt = off + 32 <= n ? (size_t)vjabi_palavra_u64(d + off, n - off, 0) : 0;

    /* estado financeiro no escrow */
    size_t ne = 0;
    unsigned char *e = chamar_id(cfg.escrow, "getReservation(bytes32)", id, &ne);
    if (e && ne >= 32 * 9) {
        cJSON *f = cJSON_AddObjectToObject(o, "escrow");
        cJSON_AddStringToObject(f, "status", NOME(NOME_STATUS_ESCROW, vjabi_palavra_u64(e, ne, 7)));
        wei_campos(f, "total", e, ne, 6);
        cJSON_AddNumberToObject(f, "partidaEm", (double)vjabi_palavra_u64(e, ne, 1));
        cJSON_AddNumberToObject(f, "trechosConcluidos", (double)vjabi_palavra_u64(e, ne, 4));
        cJSON_AddNumberToObject(f, "reembolsoBps", (double)vjabi_palavra_u64(e, ne, 5));
        cJSON_AddBoolToObject(f, "passageiroConfirmou", vjabi_palavra_u64(e, ne, 8) != 0);
    }
    free(e);

    cJSON *trs = cJSON_AddArrayToObject(o, "trechos");
    for (size_t i = 0; i < qt && off + 32 * (i + 2) <= n; i++) {
        unsigned char tid[32]; memcpy(tid, d + off + 32 * (i + 1), 32);
        cJSON *t = json_trecho(tid);
        if (!t) continue;
        unsigned char w[32] = {0}; w[31] = (unsigned char)i;
        VjArg a2[] = { vjarg_b32(id), vjarg_u256(w) };
        char *cd = vjabi_codificar("getSegment(bytes32,uint256)", a2, 2);
        size_t ns = 0; unsigned char *sg = cd ? chamar(cfg.escrow, cd, &ns) : NULL;
        free(cd);
        if (sg && ns >= 32 * 4) {
            wei_campos(t, "valorPago", sg, ns, 1);
            cJSON_AddBoolToObject(t, "concluidoPeloMotorista", vjabi_palavra_u64(sg, ns, 2) != 0);
        }
        free(sg);
        cJSON_AddItemToArray(trs, t);
    }
    free(d);

    /* histórico imutável */
    size_t nv = 0;
    unsigned char *ev = chamar_id(cfg.registro, "eventosDoItinerario(bytes32)", id, &nv);
    cJSON *evs = cJSON_AddArrayToObject(o, "historico");
    if (ev) {
        cJSON *ids = lista_u256(ev, nv, 0), *it;
        cJSON_ArrayForEach(it, ids) { cJSON *e2 = json_evento((uint64_t)it->valuedouble); if (e2) cJSON_AddItemToArray(evs, e2); }
        cJSON_Delete(ids);
    }
    free(ev);
    return o;
}

static cJSON *json_reputacao(const char *addr) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "usuario", addr);
    size_t n = 0;
    unsigned char *s = chamar_addr(cfg.reputacao, "getSummary(address)", addr, &n);
    if (s && n >= 32 * 6) {
        uint64_t rev = vjabi_palavra_u64(s, n, 0), soma = vjabi_palavra_u64(s, n, 1);
        cJSON_AddNumberToObject(o, "avaliacoes", (double)rev);
        cJSON_AddNumberToObject(o, "somaNotas", (double)soma);
        if (rev) cJSON_AddNumberToObject(o, "media", (double)(soma * 100 / rev) / 100.0);
        else cJSON_AddNullToObject(o, "media");
        cJSON_AddNumberToObject(o, "ausenciasEmbarque", (double)vjabi_palavra_u64(s, n, 2));
        cJSON_AddNumberToObject(o, "cancelamentosTardios", (double)vjabi_palavra_u64(s, n, 3));
        cJSON_AddNumberToObject(o, "denuncias", (double)vjabi_palavra_u64(s, n, 4));
        cJSON_AddNumberToObject(o, "primeiroRegistroEm", (double)vjabi_palavra_u64(s, n, 5));
    }
    free(s);
    size_t ni = 0;
    unsigned char *ids = chamar_addr(cfg.reputacao, "getUserRecordIds(address)", addr, &ni);
    cJSON *regs = cJSON_AddArrayToObject(o, "registros");
    if (ids) {
        cJSON *tmp = lista_u256(ids, ni, 0), *it;
        int cont = 0;
        cJSON_ArrayForEach(it, tmp) {
            if (++cont > 200) break;
            unsigned char w[32] = {0}; uint64_t id = (uint64_t)it->valuedouble;
            for (int k = 0; k < 8; k++) w[31 - k] = (unsigned char)(id >> (8 * k));
            VjArg a[] = { vjarg_u256(w) };
            char *cd = vjabi_codificar("getRecord(uint256)", a, 1);
            size_t nr = 0; unsigned char *r = cd ? chamar(cfg.reputacao, cd, &nr) : NULL;
            free(cd);
            if (r && nr >= 32 * 8) {
                cJSON *x = cJSON_CreateObject(); char h[67], ad[43];
                cJSON_AddNumberToObject(x, "id", (double)vjabi_palavra_u64(r, nr, 0));
                hex32(r, nr, 1, h); cJSON_AddStringToObject(x, "itinerarioId", h);
                vjabi_palavra_endereco(r, nr, 2, ad); cJSON_AddStringToObject(x, "autor", ad);
                vjabi_palavra_endereco(r, nr, 3, ad); cJSON_AddStringToObject(x, "alvo", ad);
                cJSON_AddStringToObject(x, "tipo", NOME(NOME_REP, vjabi_palavra_u64(r, nr, 4)));
                cJSON_AddNumberToObject(x, "nota", (double)vjabi_palavra_u64(r, nr, 5));
                hex32(r, nr, 6, h); cJSON_AddStringToObject(x, "hashEvidencia", h);
                cJSON_AddNumberToObject(x, "timestamp", (double)vjabi_palavra_u64(r, nr, 7));
                cJSON_AddItemToArray(regs, x);
            }
            free(r);
        }
        cJSON_Delete(tmp);
    }
    free(ids);
    return o;
}

cJSON *vjchain_consultar(const cJSON *req) {
    if (!cfg.habilitado) return erro_json("BLOCKCHAIN_DESABILITADA");
    const char *q = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive((cJSON *)req, "consulta"));
    const char *end = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive((cJSON *)req, "endereco"));
    const char *ids = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive((cJSON *)req, "id"));
    if (!q) return erro_json("CONSULTA_INVALIDA");
    unsigned char id[32];

    if (strcmp(q, "saldo") == 0) {
        size_t n = 0;
        if (!carteira_endereco_validar(end)) return erro_json("ENDERECO_INVALIDO");
        unsigned char *d = chamar_addr(cfg.token, "balanceOf(address)", end, &n);
        if (!d || n < 32) { free(d); return erro_json("FALHA_RPC"); }
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "endereco", end);
        wei_campos(o, "saldo", d, n, 0);
        cJSON_AddStringToObject(o, "simbolo", "VJT");
        free(d);
        return o;
    }
    if (strcmp(q, "trecho") == 0) {
        if (!hex_id(ids, id)) return erro_json("ID_INVALIDO");
        cJSON *t = json_trecho(id);
        if (!t) return erro_json("TRECHO_INEXISTENTE");
        size_t n = 0;
        unsigned char *il = chamar_id(cfg.registro, "itinerariosDoTrecho(bytes32)", id, &n);
        if (il) cJSON_AddItemToObject(t, "itinerarios", lista_u256(il, n, 1));
        free(il);
        size_t nv = 0;
        unsigned char *ev = chamar_id(cfg.registro, "eventosDoTrecho(bytes32)", id, &nv);
        cJSON *evs = cJSON_AddArrayToObject(t, "historico");
        if (ev) {
            cJSON *l = lista_u256(ev, nv, 0), *it;
            cJSON_ArrayForEach(it, l) { cJSON *e = json_evento((uint64_t)it->valuedouble); if (e) cJSON_AddItemToArray(evs, e); }
            cJSON_Delete(l);
        }
        free(ev);
        return t;
    }
    if (strcmp(q, "itinerario") == 0) {
        if (!hex_id(ids, id)) return erro_json("ID_INVALIDO");
        return json_itinerario(id);
    }
    if (strcmp(q, "trechos_motorista") == 0) {
        if (!carteira_endereco_validar(end)) return erro_json("ENDERECO_INVALIDO");
        size_t n = 0;
        unsigned char *d = chamar_addr(cfg.registro, "trechosDoMotorista(address)", end, &n);
        cJSON *arr = cJSON_CreateArray();
        if (d) {
            cJSON *l = lista_u256(d, n, 1), *it;
            cJSON_ArrayForEach(it, l) {
                unsigned char tid[32];
                if (hex_id(it->valuestring, tid)) { cJSON *t = json_trecho(tid); if (t) cJSON_AddItemToArray(arr, t); }
            }
            cJSON_Delete(l);
        }
        free(d);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddItemToObject(o, "trechos", arr);
        return o;
    }
    if (strcmp(q, "itinerarios_passageiro") == 0) {
        if (!carteira_endereco_validar(end)) return erro_json("ENDERECO_INVALIDO");
        size_t n = 0;
        unsigned char *d = chamar_addr(cfg.registro, "itinerariosDoPassageiro(address)", end, &n);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddItemToObject(o, "itinerarios", d ? lista_u256(d, n, 1) : cJSON_CreateArray());
        free(d);
        return o;
    }
    if (strcmp(q, "reputacao") == 0) {
        if (!carteira_endereco_validar(end)) return erro_json("ENDERECO_INVALIDO");
        return json_reputacao(end);
    }
    if (strcmp(q, "usuario") == 0) { /* histórico completo de um usuário (eventos do registro) */
        if (!carteira_endereco_validar(end)) return erro_json("ENDERECO_INVALIDO");
        size_t n = 0;
        unsigned char *d = chamar_addr(cfg.registro, "eventosDoUsuario(address)", end, &n);
        cJSON *o = cJSON_CreateObject();
        cJSON *evs = cJSON_AddArrayToObject(o, "eventos");
        if (d) {
            cJSON *l = lista_u256(d, n, 0), *it; int c = 0;
            cJSON_ArrayForEach(it, l) { if (++c > 200) break; cJSON *e = json_evento((uint64_t)it->valuedouble); if (e) cJSON_AddItemToArray(evs, e); }
            cJSON_Delete(l);
        }
        free(d);
        cJSON_AddItemToObject(o, "reputacao", json_reputacao(end));
        return o;
    }
    return erro_json("CONSULTA_DESCONHECIDA");
}

/* --------------------------------------------------------- atalhos dos fluxos */

int vjchain_status_itinerario(const char *rid) {
    unsigned char id[32]; size_t n = 0;
    if (!cfg.habilitado || !hex_id(rid, id)) return -1;
    unsigned char *d = chamar_id(cfg.registro, "statusItinerario(bytes32)", id, &n);
    if (!d || n < 32) { free(d); return -1; }
    int s = (int)vjabi_palavra_u64(d, n, 0);
    free(d);
    return s;
}

int vjchain_itinerario_confere(const char *rid, const unsigned char (*ids)[32], size_t qt) {
    unsigned char id[32]; size_t n = 0;
    if (!cfg.habilitado || !hex_id(rid, id)) return 0;
    unsigned char *d = chamar_id(cfg.registro, "getItinerario(bytes32)", id, &n);
    int ok = 0;
    if (d && n >= 32 * 6) {
        size_t off = (size_t)vjabi_palavra_u64(d, n, 4);
        if (off + 32 <= n && vjabi_palavra_u64(d + off, n - off, 0) == qt && off + 32 * (qt + 1) <= n) {
            ok = 1;
            for (size_t i = 0; i < qt; i++) if (memcmp(d + off + 32 * (i + 1), ids[i], 32) != 0) ok = 0;
        }
    }
    free(d);
    return ok;
}

int vjchain_trecho_ativo(const unsigned char id[32], char motorista[43], unsigned char preco[32],
                         unsigned long long *partida, unsigned long long *capacidade) {
    size_t n = 0;
    unsigned char *d = chamar_id(cfg.registro, "resumoTrecho(bytes32)", id, &n);
    int ok = 0;
    if (d && n >= 32 * 7) {
        if (vjabi_palavra_u64(d, n, 6) == 1) {
            ok = 1;
            if (motorista) vjabi_palavra_endereco(d, n, 0, motorista);
            if (preco) memcpy(preco, d + 32 * 5, 32);
            if (partida) *partida = vjabi_palavra_u64(d, n, 1);
            if (capacidade) *capacidade = vjabi_palavra_u64(d, n, 3);
        }
    }
    free(d);
    return ok;
}

static int enviar_se_possivel(const char *contrato, const char *sig, const unsigned char id[32]) {
    VjArg a[] = { vjarg_b32(id) };
    char *cd = vjabi_codificar(sig, a, 1);
    int ok = 0;
    if (cd) {
        size_t n = 0;
        unsigned char *probe = chamar(contrato, cd, &n);  /* eth_call falha se a regra ainda não permite */
        if (probe) {
            free(probe);
            char e[128];
            ok = vjchain_chamada_empresa(contrato, cd, e, sizeof(e));
            if (!ok && getenv("VJ_DEBUG")) fprintf(stderr, "[vjchain] %s falhou: %s\n", sig, e);
        } else if (getenv("VJ_DEBUG")) fprintf(stderr, "[vjchain] simulacao de %s recusada pela rede (regra ainda nao permite)\n", sig);
    }
    free(cd);
    return ok;
}

int vjchain_liberar_pagamento_se_pronto(const char *rid) {
    unsigned char id[32];
    if (!cfg.habilitado || !hex_id(rid, id)) return 0;
    return enviar_se_possivel(cfg.escrow, "releasePayment(bytes32)", id);
}

int vjchain_processar_cancelamento(const char *rid) {
    unsigned char id[32];
    if (!cfg.habilitado || !hex_id(rid, id)) return 0;
    int feito = 0;
    /* 1. motorista cancelou trecho com reserva ainda bloqueada -> reembolso integral */
    feito |= enviar_se_possivel(cfg.escrow, "cancelarPorTrechoCancelado(bytes32)", id);
    /* 2. cancelamento tardio (de passageiro ou motorista) -> registro de reputação */
    feito |= enviar_se_possivel(cfg.reputacao, "registrarCancelamentoTardio(bytes32)", id);
    return feito;
}
