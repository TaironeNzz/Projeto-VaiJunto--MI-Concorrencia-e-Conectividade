/* Imprime calldatas ABI geradas pelo vjabi.c; testes/teste_vjabi.js compara com o ethers. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vjabi.h"

int main(void) {
    unsigned char id[32], wei[32], a[2][32];
    memset(id, 0xab, 32);
    memset(a[0], 0x11, 32); memset(a[1], 0x22, 32);
    vjabi_decimal_para_wei("12.5", wei);
    VjArg r[] = { vjarg_b32(id), vjarg_b32_array((const unsigned char (*)[32])a, 2) };
    char *c1 = vjabi_codificar("reserveItinerary(bytes32,bytes32[])", r, 2);
    VjArg t[] = { vjarg_u64(1), vjarg_u64(7), vjarg_string("Feira de Santana"), vjarg_string("Salvador"),
                  vjarg_u64(1893456000), vjarg_u64(3), vjarg_u256(wei) };
    char *c2 = vjabi_codificar("registrarTrecho(uint32,uint32,string,string,uint64,uint16,uint256)", t, 7);
    VjArg ap[] = { vjarg_addr("0x70997970C51812dc3A010C7d01b50e0d17dc79C8"), vjarg_u256(wei) };
    char *c3 = vjabi_codificar("approve(address,uint256)", ap, 2);
    unsigned char tid[32]; char hx[67];
    vjabi_trecho_id(1, 7, "0x70997970C51812dc3A010C7d01b50e0d17dc79C8", tid);
    vjabi_bytes_para_hex(tid, 32, hx, sizeof(hx));
    char dec[64]; vjabi_wei_para_decimal(wei, dec, sizeof(dec));
    printf("%s\n%s\n%s\n%s\n%s\n", c1, c2, c3, hx, dec);
    free(c1); free(c2); free(c3);
    return 0;
}
