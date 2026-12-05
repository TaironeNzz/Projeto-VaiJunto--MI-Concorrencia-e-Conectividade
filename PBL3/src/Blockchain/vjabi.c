#include "vjabi.h"
#include "carteira.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>

static void zerar(VjArg *a) { memset(a, 0, sizeof(*a)); }

VjArg vjarg_u64(uint64_t v) {
    VjArg a; zerar(&a); a.tipo = VJ_ARG_PALAVRA;
    for (int i = 0; i < 8; i++) a.palavra[31 - i] = (unsigned char)(v >> (8 * i));
    return a;
}
VjArg vjarg_u256(const unsigned char be32[32]) {
    VjArg a; zerar(&a); a.tipo = VJ_ARG_PALAVRA; memcpy(a.palavra, be32, 32); return a;
}
VjArg vjarg_b32(const unsigned char b32[32]) { return vjarg_u256(b32); }
VjArg vjarg_addr(const char *e) {
    VjArg a; zerar(&a); a.tipo = VJ_ARG_PALAVRA;
    unsigned char b[20];
    if (e && carteira_endereco_para_bytes(e, b)) memcpy(a.palavra + 12, b, 20);
    else a.n = (size_t)-1; /* marca de erro */
    return a;
}
VjArg vjarg_string(const char *s) { VjArg a; zerar(&a); a.tipo = VJ_ARG_STRING; a.texto = s ? s : ""; return a; }
VjArg vjarg_b32_array(const unsigned char (*itens)[32], size_t n) {
    VjArg a; zerar(&a); a.tipo = VJ_ARG_B32_ARRAY; a.itens = itens; a.n = n; return a;
}

void vjabi_bytes_para_hex(const unsigned char *b, size_t n, char *s, size_t cap) {
    static const char h[] = "0123456789abcdef";
    if (!s || cap < 2 * n + 3) { if (s && cap) s[0] = 0; return; }
    s[0] = '0'; s[1] = 'x';
    for (size_t i = 0; i < n; i++) { s[2 + 2 * i] = h[b[i] >> 4]; s[3 + 2 * i] = h[b[i] & 15]; }
    s[2 + 2 * n] = 0;
}

long vjabi_hex_para_bytes(const char *hex, unsigned char *saida, size_t cap) {
    if (!hex) return -1;
    if (hex[0] == '0' && (hex[1] == 'x' || hex[1] == 'X')) hex += 2;
    size_t n = strlen(hex);
    if (n & 1) return -1;
    if (n / 2 > cap) return -1;
    for (size_t i = 0; i < n / 2; i++) {
        int v[2];
        for (int k = 0; k < 2; k++) {
            char c = hex[2 * i + k];
            v[k] = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
            if (v[k] < 0) return -1;
        }
        saida[i] = (unsigned char)(v[0] << 4 | v[1]);
    }
    return (long)(n / 2);
}

static size_t pad32(size_t n) { return (n + 31) / 32 * 32; }

char *vjabi_codificar(const char *assinatura, const VjArg *args, size_t n) {
    if (!assinatura) return NULL;
    unsigned char sel[32];
    if (!carteira_keccak256((const unsigned char *)assinatura, strlen(assinatura), sel)) return NULL;

    size_t cabeca = 32 * n, cauda = 0;
    for (size_t i = 0; i < n; i++) {
        if (args[i].tipo == VJ_ARG_PALAVRA && args[i].n == (size_t)-1) return NULL; /* endereço inválido */
        if (args[i].tipo == VJ_ARG_STRING) cauda += 32 + pad32(strlen(args[i].texto));
        else if (args[i].tipo == VJ_ARG_B32_ARRAY) cauda += 32 + 32 * args[i].n;
    }
    size_t total = 4 + cabeca + cauda;
    unsigned char *buf = calloc(1, total);
    if (!buf) return NULL;
    memcpy(buf, sel, 4);
    size_t off_cauda = cabeca;
    for (size_t i = 0; i < n; i++) {
        unsigned char *h = buf + 4 + 32 * i;
        if (args[i].tipo == VJ_ARG_PALAVRA) { memcpy(h, args[i].palavra, 32); continue; }
        for (int k = 0; k < 8; k++) h[31 - k] = (unsigned char)((uint64_t)off_cauda >> (8 * k));
        unsigned char *c = buf + 4 + off_cauda;
        if (args[i].tipo == VJ_ARG_STRING) {
            size_t len = strlen(args[i].texto);
            for (int k = 0; k < 8; k++) c[31 - k] = (unsigned char)((uint64_t)len >> (8 * k));
            memcpy(c + 32, args[i].texto, len);
            off_cauda += 32 + pad32(len);
        } else {
            for (int k = 0; k < 8; k++) c[31 - k] = (unsigned char)((uint64_t)args[i].n >> (8 * k));
            for (size_t j = 0; j < args[i].n; j++) memcpy(c + 32 + 32 * j, args[i].itens[j], 32);
            off_cauda += 32 + 32 * args[i].n;
        }
    }
    char *hex = malloc(2 * total + 3);
    if (hex) vjabi_bytes_para_hex(buf, total, hex, 2 * total + 3);
    free(buf);
    return hex;
}

/* ------------------------------------------------------------------ valores */

/* multiplica big-endian por 'm' e soma 'a' (in place) */
static void mul_add(unsigned char *x, int n, unsigned m, unsigned a) {
    unsigned carry = a;
    for (int i = n - 1; i >= 0; i--) { unsigned v = x[i] * m + carry; x[i] = (unsigned char)(v & 0xff); carry = v >> 8; }
}

int vjabi_decimal_para_wei(const char *dec, unsigned char out[32]) {
    memset(out, 0, 32);
    if (!dec || !*dec) return 0;
    int visto_ponto = 0, casas = 0, digitos = 0;
    for (const char *p = dec; *p; p++) {
        char c = *p == ',' ? '.' : *p;
        if (c == '.') { if (visto_ponto) return 0; visto_ponto = 1; continue; }
        if (!isdigit((unsigned char)c)) return 0;
        if (visto_ponto && ++casas > 18) return 0;
        mul_add(out, 32, 10, (unsigned)(c - '0'));
        digitos++;
    }
    if (!digitos) return 0;
    for (; casas < 18; casas++) mul_add(out, 32, 10, 0);
    return 1;
}

/* divide big-endian por 10; devolve resto */
static unsigned div10(unsigned char *x, int n) {
    unsigned rem = 0;
    for (int i = 0; i < n; i++) { unsigned v = rem * 256 + x[i]; x[i] = (unsigned char)(v / 10); rem = v % 10; }
    return rem;
}
static int zero(const unsigned char *x, int n) { for (int i = 0; i < n; i++) if (x[i]) return 0; return 1; }

void vjabi_wei_para_inteiro_str(const unsigned char be[32], char *s, size_t cap) {
    unsigned char t[32]; memcpy(t, be, 32);
    char tmp[100]; int k = 0;
    if (zero(t, 32)) tmp[k++] = '0';
    while (!zero(t, 32) && k < 99) tmp[k++] = (char)('0' + div10(t, 32));
    size_t j = 0;
    while (k > 0 && j + 1 < cap) s[j++] = tmp[--k];
    s[j] = 0;
}

void vjabi_wei_para_decimal(const unsigned char be[32], char *s, size_t cap) {
    char inteiro[100];
    vjabi_wei_para_inteiro_str(be, inteiro, sizeof(inteiro));
    size_t len = strlen(inteiro);
    char padded[120];
    if (len <= 18) { snprintf(padded, sizeof(padded), "%*s", 19, inteiro); for (char *p = padded; *p; p++) if (*p == ' ') *p = '0'; len = 19; }
    else snprintf(padded, sizeof(padded), "%s", inteiro);
    len = strlen(padded);
    snprintf(s, cap, "%.*s.%.4s", (int)(len - 18), padded, padded + len - 18);
}

uint64_t vjabi_palavra_u64(const unsigned char *d, size_t n, size_t i) {
    if (!d || (i + 1) * 32 > n) return 0;
    uint64_t v = 0;
    for (int k = 24; k < 32; k++) v = (v << 8) | d[i * 32 + k];
    return v;
}
void vjabi_palavra_endereco(const unsigned char *d, size_t n, size_t i, char out[43]) {
    out[0] = 0;
    if (!d || (i + 1) * 32 > n) return;
    vjabi_bytes_para_hex(d + i * 32 + 12, 20, out, 43);
}

int vjabi_trecho_id(uint32_t empresa, uint32_t id_local, const char *carteira_motorista, unsigned char saida[32]) {
    unsigned char b[96] = {0}, addr[20];
    if (!carteira_endereco_para_bytes(carteira_motorista, addr)) return 0;
    for (int i = 0; i < 4; i++) { b[31 - i] = (unsigned char)(empresa >> (8 * i)); b[63 - i] = (unsigned char)(id_local >> (8 * i)); }
    memcpy(b + 64 + 12, addr, 20);
    return carteira_keccak256(b, sizeof(b), saida);
}
