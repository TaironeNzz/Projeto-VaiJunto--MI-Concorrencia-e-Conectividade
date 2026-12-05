#!/usr/bin/env bash
# Simula um nó que ADULTERA O PRÓPRIO HISTÓRICO: para o contêiner, sobrescreve bytes do banco de dados da cadeia
# (RocksDB) no volume do nó e o reinicia. Rodar NO computador do nó:   ./adulterar-no.sh N
# O que esperar: o nó adulterado (a) recusa-se a abrir o banco corrompido, ou (b) abre com blocos cujo hash não
# confere. Em ambos os casos os demais validadores NÃO aceitam o histórico dele (o hash de cada bloco cobre o
# cabeçalho e inclui o hash do pai; um bloco só é aceito com as assinaturas de 2/3+ dos validadores) e a rede
# segue operando. Prove com:  node verificar-nos.js URL_DE_CADA_NO     (aponta o nó divergente)
# Para reintegrar o nó: ./recuperar-no.sh N  (apaga o banco adulterado; ele ressincroniza a cadeia correta).
set -euo pipefail
N="${1:?uso: $0 N (1..4)}"
C="besu-no$N"; V="besu-data-no$N"
docker stop "$C" >/dev/null
docker run --rm -v "$V":/d alpine sh -c '
  f=$(find /d/database -type f \( -name "*.sst" -o -name "*.log" \) -size +1k 2>/dev/null | head -1)
  [ -n "$f" ] || { echo "nenhum arquivo de banco encontrado em /d/database (o nó já produziu blocos?)"; exit 1; }
  dd if=/dev/urandom of="$f" bs=1 count=2048 seek=512 conv=notrunc 2>/dev/null
  echo "histórico adulterado em: $f"'
docker start "$C" >/dev/null
echo "nó $N reiniciado com histórico adulterado; acompanhe:  docker logs -f $C"
