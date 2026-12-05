#define _GNU_SOURCE
#include "vjcliente.h"
#include "vjabi.h"
#include "transacao.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <time.h>

#define LIMITE_RESP (8 * 1024 * 1024)

/* ------------------------------------------------------------- transporte */

static int ler_resposta(int sock, cJSON **json, char **texto) {
    size_t cap = 4096, total = 0;
    char *buf = malloc(cap);
    *json = NULL; *texto = NULL;
    if (!buf) return -1;
    buf[0] = 0;
    while (1) {
        if (total + 1 >= cap) {
            if (cap >= LIMITE_RESP) { free(buf); return -1; }
            char *n = realloc(buf, cap * 2);
            if (!n) { free(buf); return -1; }
            buf = n; cap *= 2;
        }
        ssize_t b = read(sock, buf + total, cap - 1 - total);
        if (b <= 0) { free(buf); return -1; }
        total += (size_t)b; buf[total] = 0;
        size_t ini = 0;
        while (buf[ini] == ' ' || buf[ini] == '\n' || buf[ini] == '\r') ini++;
        if (buf[ini] != '{' && buf[ini] != '[') { *texto = buf; return 0; }
        size_t fim = total;
        while (fim > ini && (buf[fim - 1] == ' ' || buf[fim - 1] == '\n' || buf[fim - 1] == '\r')) fim--;
        if (fim > ini && (buf[fim - 1] == '}' || buf[fim - 1] == ']')) {
            cJSON *o = cJSON_Parse(buf);
            if (o) { *json = o; *texto = buf; return 1; }
        }
    }
}

int vjc_pedir(int sock, cJSON *pedido, cJSON **json, char **texto) {
    char *m = cJSON_PrintUnformatted(pedido);
    cJSON_Delete(pedido);
    if (!m) return -1;
    size_t n = strlen(m), enviado = 0;
    while (enviado < n) {
        ssize_t w = write(sock, m + enviado, n - enviado);
        if (w <= 0) { free(m); return -1; }
        enviado += (size_t)w;
    }
    free(m);
    char *t = NULL; cJSON *j = NULL;
    int rc = ler_resposta(sock, &j, &t);
    if (json) *json = j; else cJSON_Delete(j);
    if (texto) *texto = t; else free(t);
    return rc;
}

static cJSON *pedido_base(const char *classe, const char *acao) {
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "classe", classe);
    cJSON_AddStringToObject(p, "acao", acao);
    return p;
}

/* ------------------------------------------------------------- parâmetros e assinatura */

static void copia_str(char *d, size_t n, const cJSON *o, const char *k) {
    const char *v = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive((cJSON *)o, k));
    snprintf(d, n, "%s", v ? v : "");
}

int vjc_parametros(int sock, const char *classe, const carteira *w, VjParams *p) {
    memset(p, 0, sizeof(*p));
    cJSON *q = pedido_base(classe, "bc_parametros");
    cJSON_AddStringToObject(q, "endereco", w->endereco);
    cJSON *j = NULL; char *t = NULL;
    int rc = vjc_pedir(sock, q, &j, &t);
    free(t);
    if (rc < 0) return 0;
    if (rc == 0 || !j || cJSON_GetObjectItemCaseSensitive(j, "erro")) { cJSON_Delete(j); return 1; } /* desabilitada */
    cJSON *c = cJSON_GetObjectItemCaseSensitive(j, "contratos");
    p->ativo = 1;
    p->chain_id = (unsigned long long)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(j, "chainId"));
    char tmp[40];
    copia_str(tmp, sizeof(tmp), j, "nonce"); p->nonce = strtoull(tmp, NULL, 10);
    copia_str(tmp, sizeof(tmp), j, "maxFeePerGas"); p->max_fee = strtoull(tmp, NULL, 10);
    copia_str(tmp, sizeof(tmp), j, "maxPriorityFeePerGas"); p->prio_fee = strtoull(tmp, NULL, 10);
    copia_str(tmp, sizeof(tmp), j, "gasLimit"); p->gas = strtoull(tmp, NULL, 10);
    copia_str(p->token, sizeof(p->token), c, "token");
    copia_str(p->escrow, sizeof(p->escrow), c, "escrow");
    copia_str(p->registro, sizeof(p->registro), c, "registro");
    copia_str(p->reputacao, sizeof(p->reputacao), c, "reputacao");
    cJSON_Delete(j);
    return 1;
}

char *vjc_assinar_chamada(const carteira *w, const VjParams *p, const char *contrato, const char *calldata) {
    unsigned char dados[8192];
    long nd = vjabi_hex_para_bytes(calldata, dados, sizeof(dados));
    if (nd <= 0) return NULL;
    TransacaoEIP1559 tx; memset(&tx, 0, sizeof(tx));
    tx.chain_id = p->chain_id; tx.nonce = p->nonce;
    tx.max_fee_per_gas = p->max_fee; tx.max_priority_fee_per_gas = p->prio_fee;
    tx.gas_limit = p->gas ? p->gas : 6000000ULL;
    snprintf(tx.destinatario, sizeof(tx.destinatario), "%s", contrato);
    tx.dados = dados; tx.tamanho_dados = (size_t)nd;
    size_t cap = 2 * (size_t)nd + 1024, n = 0;
    char *raw = malloc(cap);
    if (!raw) return NULL;
    if (transacao_eip1559_assinar_hex(&tx, w->chave_privada, raw, cap, &n) != 0) { free(raw); return NULL; }
    return raw;
}

int vjc_enviar(int sock, const char *classe, const carteira *w, const char *contrato_sel, const char *calldata,
               const char *rid, const char *pos, cJSON **resp) {
    VjParams p;
    if (resp) *resp = NULL;
    if (!vjc_parametros(sock, classe, w, &p) || !p.ativo) return 0;
    const char *dest = strcmp(contrato_sel, "token") == 0 ? p.token : strcmp(contrato_sel, "escrow") == 0 ? p.escrow
                     : strcmp(contrato_sel, "registro") == 0 ? p.registro : p.reputacao;
    char *raw = vjc_assinar_chamada(w, &p, dest, calldata);
    if (!raw) return 0;
    cJSON *q = pedido_base(classe, "bc_enviar");
    cJSON_AddStringToObject(q, "rawTransaction", raw);
    if (rid) cJSON_AddStringToObject(q, "reservationId", rid);
    if (pos) cJSON_AddStringToObject(q, "pos", pos);
    free(raw);
    cJSON *j = NULL; char *t = NULL;
    int rc = vjc_pedir(sock, q, &j, &t);
    free(t);
    int ok = 0;
    if (rc == 1 && j) {
        const char *st = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(j, "status"));
        ok = st && strcmp(st, "CONFIRMADA") == 0;
    }
    if (resp) *resp = j; else cJSON_Delete(j);
    return ok;
}

cJSON *vjc_consultar(int sock, const char *classe, const char *consulta, const char *endereco, const char *id) {
    cJSON *q = pedido_base(classe, "bc_consultar");
    cJSON_AddStringToObject(q, "consulta", consulta);
    if (endereco) cJSON_AddStringToObject(q, "endereco", endereco);
    if (id) cJSON_AddStringToObject(q, "id", id);
    cJSON *j = NULL; char *t = NULL;
    int rc = vjc_pedir(sock, q, &j, &t);
    if (rc != 1) { cJSON_Delete(j); j = NULL; }
    free(t);
    return j;
}

char *vjc_cd_id(const char *assinatura, const char *id_hex) {
    unsigned char id[32];
    if (!id_hex || vjabi_hex_para_bytes(id_hex, id, 32) != 32 || strlen(id_hex) != 66) return NULL;
    VjArg a[] = { vjarg_b32(id) };
    return vjabi_codificar(assinatura, a, 1);
}

/* ------------------------------------------------------------- terminal */

void vjc_ler_linha(const char *prompt, char *saida, size_t cap) {
    printf("%s", prompt);
    fflush(stdout);
    saida[0] = 0;
    int c;
    while ((c = getchar()) == '\n' || c == ' ') {}   /* descarta sobras do scanf anterior */
    size_t n = 0;
    while (c != EOF && c != '\n') { if (n + 1 < cap) saida[n++] = (char)c; c = getchar(); }
    saida[n] = 0;
}

static void fmt_hora(double ts, char *s, size_t n) {
    time_t t = (time_t)ts; struct tm tmv;
    if (ts <= 0) { snprintf(s, n, "-"); return; }
    localtime_r(&t, &tmv);
    strftime(s, n, "%d/%m/%Y %H:%M:%S", &tmv);
}

static const char *jstr_(const cJSON *o, const char *k) {
    const char *v = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive((cJSON *)o, k));
    return v ? v : "-";
}
static double jnum_(const cJSON *o, const char *k) { return cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive((cJSON *)o, k)); }

void vjc_mostrar_reputacao(const cJSON *rep) {
    if (!rep || cJSON_GetObjectItemCaseSensitive((cJSON *)rep, "erro")) { printf("Reputacao indisponivel.\n"); return; }
    cJSON *media = cJSON_GetObjectItemCaseSensitive((cJSON *)rep, "media");
    printf("--------- REPUTACAO (ledger publico) ---------\n");
    printf("Usuario: %s\n", jstr_(rep, "usuario"));
    if (cJSON_IsNumber(media)) printf("Nota media: %.2f / 5  (%d avaliacoes)\n", media->valuedouble, (int)jnum_(rep, "avaliacoes"));
    else printf("Nota media: SEM AVALIACOES ainda\n");
    printf("Ausencias no embarque: %d | Cancelamentos tardios: %d | Denuncias: %d\n",
           (int)jnum_(rep, "ausenciasEmbarque"), (int)jnum_(rep, "cancelamentosTardios"), (int)jnum_(rep, "denuncias"));
    cJSON *regs = cJSON_GetObjectItemCaseSensitive((cJSON *)rep, "registros"), *r;
    if (cJSON_IsArray(regs) && cJSON_GetArraySize(regs) > 0) {
        printf("Registros permanentes:\n");
        cJSON_ArrayForEach(r, regs) {
            char h[40]; fmt_hora(jnum_(r, "timestamp"), h, sizeof(h));
            printf("  #%d %s | %s | autor %.10s... | nota %d | %s\n", (int)jnum_(r, "id"), h, jstr_(r, "tipo"), jstr_(r, "autor"), (int)jnum_(r, "nota"), jstr_(r, "itinerarioId"));
        }
    }
    printf("-----------------------------------------------\n");
}

void vjc_mostrar_trecho(const cJSON *t) {
    if (!t || cJSON_GetObjectItemCaseSensitive((cJSON *)t, "erro")) { printf("Trecho nao encontrado no ledger.\n"); return; }
    char h[40]; fmt_hora(jnum_(t, "partidaEm"), h, sizeof(h));
    printf("--------- TRECHO NO LEDGER ---------\n");
    printf("Id: %s\nMotorista (carteira): %s\n", jstr_(t, "trechoId"), jstr_(t, "motorista"));
    printf("Empresa %d / id local %d | %s -> %s\n", (int)jnum_(t, "empresaId"), (int)jnum_(t, "idLocal"), jstr_(t, "origem"), jstr_(t, "destino"));
    printf("Partida: %s | Preco: %s VJT | Vagas: %d/%d ocupadas | Status: %s\n", h, jstr_(t, "preco"),
           (int)jnum_(t, "reservados"), (int)jnum_(t, "capacidade"), jstr_(t, "status"));
    cJSON *ev = cJSON_GetObjectItemCaseSensitive((cJSON *)t, "historico"), *e;
    cJSON_ArrayForEach(e, ev) { fmt_hora(jnum_(e, "timestamp"), h, sizeof(h)); printf("  [%s] %s por %.10s...\n", h, jstr_(e, "tipo"), jstr_(e, "autor")); }
    printf("------------------------------------\n");
}

void vjc_mostrar_itinerario(const cJSON *it) {
    if (!it || cJSON_GetObjectItemCaseSensitive((cJSON *)it, "erro")) { printf("Itinerario nao encontrado no ledger.\n"); return; }
    char h[40];
    printf("--------- ITINERARIO NO LEDGER ---------\n");
    printf("Id: %s\nPassageiro: %s\nStatus no registro: %s\n", jstr_(it, "itinerarioId"), jstr_(it, "passageiro"), jstr_(it, "statusRegistro"));
    cJSON *f = cJSON_GetObjectItemCaseSensitive((cJSON *)it, "escrow");
    if (f) printf("Escrow: %s | total %s VJT | trechos concluidos: %d | passageiro confirmou: %s\n", jstr_(f, "status"), jstr_(f, "total"),
                  (int)jnum_(f, "trechosConcluidos"), cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(f, "passageiroConfirmou")) ? "sim" : "nao");
    cJSON *ts = cJSON_GetObjectItemCaseSensitive((cJSON *)it, "trechos"), *t; int i = 0;
    cJSON_ArrayForEach(t, ts) {
        printf("  Trecho %d: %s -> %s | motorista %.12s... | %s VJT | concluido: %s\n", i++, jstr_(t, "origem"), jstr_(t, "destino"),
               jstr_(t, "motorista"), jstr_(t, "valorPago"), cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(t, "concluidoPeloMotorista")) ? "sim" : "nao");
    }
    cJSON *ev = cJSON_GetObjectItemCaseSensitive((cJSON *)it, "historico"), *e;
    printf("Historico imutavel:\n");
    cJSON_ArrayForEach(e, ev) { fmt_hora(jnum_(e, "timestamp"), h, sizeof(h)); printf("  [%s] %s por %.10s...\n", h, jstr_(e, "tipo"), jstr_(e, "autor")); }
    printf("----------------------------------------\n");
}

/* --- avaliação / ocorrência --- */
static void registrar_reputacao(int sock, const char *classe, const carteira *w) {
    char rid[80], alvo[64], op[8], nota[8], motivo[200];
    printf("Registrar:\n 1- Avaliacao (nota 1 a 5, itinerario ja pago)\n 2- Ausencia no embarque\n 3- Denuncia\nOpcao: ");
    vjc_ler_linha("", op, sizeof(op));
    int o = atoi(op);
    if (o < 1 || o > 3) { printf("Opcao invalida.\n"); return; }
    vjc_ler_linha("Id do itinerario (0x...): ", rid, sizeof(rid));
    vjc_ler_linha("Carteira do usuario alvo (0x...): ", alvo, sizeof(alvo));
    unsigned char ridb[32], ev[32] = {0};
    if (vjabi_hex_para_bytes(rid, ridb, 32) != 32 || strlen(rid) != 66 || !carteira_endereco_validar(alvo)) { printf("Dados invalidos.\n"); return; }
    vjc_ler_linha("Comentario/evidencia (so o HASH vai para a blockchain; vazio = nenhum): ", motivo, sizeof(motivo));
    if (motivo[0]) carteira_keccak256((const unsigned char *)motivo, strlen(motivo), ev);
    char *cd = NULL;
    if (o == 1) {
        vjc_ler_linha("Nota (1-5): ", nota, sizeof(nota));
        int n = atoi(nota);
        if (n < 1 || n > 5) { printf("Nota invalida.\n"); return; }
        VjArg a[] = { vjarg_b32(ridb), vjarg_addr(alvo), vjarg_u64((uint64_t)n), vjarg_b32(ev) };
        cd = vjabi_codificar("recordReview(bytes32,address,uint8,bytes32)", a, 4);
    } else {
        VjArg a[] = { vjarg_b32(ridb), vjarg_addr(alvo), vjarg_u64(o == 2 ? 1 : 3), vjarg_b32(ev) };
        cd = vjabi_codificar("recordIncident(bytes32,address,uint8,bytes32)", a, 4);
    }
    if (!cd) { printf("Falha ao montar a transacao.\n"); return; }
    cJSON *resp = NULL;
    int ok = vjc_enviar(sock, classe, w, "reputacao", cd, NULL, NULL, &resp);
    free(cd);
    if (ok) printf("Registro gravado de forma PERMANENTE no ledger (tx %s, bloco %d). Ninguem pode edita-lo ou apaga-lo.\n", jstr_(resp, "txHash"), (int)jnum_(resp, "blockNumber"));
    else printf("A rede recusou o registro (%s). Causas comuns: itinerario nao pago/concluido, voce nao participou dele, registro duplicado, ou ausencia antes do horario de partida.\n",
                resp ? jstr_(resp, "status") : "sem resposta");
    cJSON_Delete(resp);
}

void vjc_menu_ledger(int sock, const char *classe, const carteira *w) {
    VjParams p;
    if (!w || !vjc_parametros(sock, classe, w, &p)) { printf("Servidor offline.\n"); return; }
    if (!p.ativo) { printf("A integracao com a blockchain esta desabilitada neste servidor.\n"); return; }
    char op[8], tmp[100];
    for (;;) {
        printf("====================================\n        LEDGER / REPUTACAO          \n====================================\n");
        printf(" 1- Meu saldo VJT\n 2- Minha reputacao\n 3- Reputacao de outro usuario (carteira)\n 4- Auditar itinerario (historico completo)\n");
        printf(" 5- Auditar trecho\n 6- Historico de um usuario (carteira)\n 7- Avaliar / registrar ausencia / denunciar\n 8- Voltar\nOpcao: ");
        vjc_ler_linha("", op, sizeof(op));
        int o = atoi(op);
        cJSON *r = NULL;
        if (o == 1) {
            r = vjc_consultar(sock, classe, "saldo", w->endereco, NULL);
            if (r && !cJSON_GetObjectItemCaseSensitive(r, "erro")) printf("Saldo: %s VJT (carteira %s)\n", jstr_(r, "saldo"), w->endereco);
            else printf("Falha ao consultar saldo.\n");
        } else if (o == 2) {
            r = vjc_consultar(sock, classe, "reputacao", w->endereco, NULL); vjc_mostrar_reputacao(r);
        } else if (o == 3) {
            vjc_ler_linha("Carteira (0x...): ", tmp, sizeof(tmp));
            r = vjc_consultar(sock, classe, "reputacao", tmp, NULL); vjc_mostrar_reputacao(r);
        } else if (o == 4) {
            vjc_ler_linha("Id do itinerario (0x...): ", tmp, sizeof(tmp));
            r = vjc_consultar(sock, classe, "itinerario", NULL, tmp); vjc_mostrar_itinerario(r);
        } else if (o == 5) {
            vjc_ler_linha("Id do trecho (0x...): ", tmp, sizeof(tmp));
            r = vjc_consultar(sock, classe, "trecho", NULL, tmp); vjc_mostrar_trecho(r);
        } else if (o == 6) {
            vjc_ler_linha("Carteira (0x...): ", tmp, sizeof(tmp));
            r = vjc_consultar(sock, classe, "usuario", tmp, NULL);
            if (r) {
                cJSON *ev = cJSON_GetObjectItemCaseSensitive(r, "eventos"), *e;
                cJSON_ArrayForEach(e, ev) { char h[40]; fmt_hora(jnum_(e, "timestamp"), h, sizeof(h)); printf("  [%s] %s | itin %.12s... | trecho %.12s...\n", h, jstr_(e, "tipo"), jstr_(e, "itinerarioId"), jstr_(e, "trechoId")); }
                vjc_mostrar_reputacao(cJSON_GetObjectItemCaseSensitive(r, "reputacao"));
            }
        } else if (o == 7) {
            registrar_reputacao(sock, classe, w);
        } else if (o == 8) {
            return;
        } else printf("Opcao invalida.\n");
        cJSON_Delete(r);
    }
}
