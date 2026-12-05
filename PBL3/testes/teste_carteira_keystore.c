#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "carteira.h"

static int falhar(const char *msg, const char *path) {
    fprintf(stderr, "[FALHOU] %s\n", msg);
    if (path) unlink(path);
    return 1;
}

int main(void) {
    char diretorio[] = "/tmp/vaijunto-keystore-XXXXXX";
    if (!mkdtemp(diretorio)) return falhar("criação do diretório temporário", NULL);

    char caminho_dir[512];
    char caminho[640];
    if (snprintf(caminho_dir, sizeof(caminho_dir), "%s/carteiras", diretorio) >= (int)sizeof(caminho_dir))
        return falhar("caminho do diretório", NULL);
    if (setenv("VAIJUNTO_WALLET_DIR", caminho_dir, 1) != 0)
        return falhar("configuração do diretório", NULL);
    if (!carteira_caminho_local("cliente", "teste@vaijunto.local", caminho, sizeof(caminho)))
        return falhar("geração do caminho local", NULL);

    carteira original = {0}, recuperada = {0}, incorreta = {0};
    if (inicializar_carteira(&original) != 0)
        return falhar("geração de carteira Ethereum", caminho);

    if (!carteira_salvar_arquivo_criptografado(&original, caminho, "senha-local-de-teste-2026"))
        return falhar("gravação do keystore criptografado", caminho);

    struct stat st_dir, st_file;
    if (stat(caminho_dir, &st_dir) != 0 || (st_dir.st_mode & 0777) != 0700)
        return falhar("permissões 0700 do diretório", caminho);
    if (stat(caminho, &st_file) != 0 || (st_file.st_mode & 0777) != 0600)
        return falhar("permissões 0600 do arquivo", caminho);

    if (!carteira_carregar_arquivo_criptografado(&recuperada, caminho, "senha-local-de-teste-2026"))
        return falhar("leitura do keystore com senha correta", caminho);
    if (strcmp(original.endereco, recuperada.endereco) != 0)
        return falhar("endereço derivado após descriptografia", caminho);

    if (carteira_carregar_arquivo_criptografado(&incorreta, caminho, "senha-incorreta-nao-valida"))
        return falhar("rejeição de senha incorreta", caminho);

    /* Não deve sobrescrever um keystore já criado. */
    if (carteira_salvar_arquivo_criptografado(&original, caminho, "outra-senha-local-de-teste"))
        return falhar("recusa de sobrescrita", caminho);

    limpar_carteira(&original);
    limpar_carteira(&recuperada);
    limpar_carteira(&incorreta);
    unlink(caminho);
    rmdir(caminho_dir);
    rmdir(diretorio);

    puts("[OK] keystore AES-256-GCM e PBKDF2-HMAC-SHA256");
    puts("[OK] restauração de endereço, senha incorreta e recusa de sobrescrita");
    puts("[OK] permissões 0700 no diretório e 0600 no arquivo");
    puts("TESTES DO KEYSTORE PASSARAM.");
    return 0;
}
