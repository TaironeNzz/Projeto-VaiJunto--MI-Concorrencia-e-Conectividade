#!/usr/bin/env bash
# Sobe o(s) nó(s) validador(es) Besu DESTE computador (docker-compose.no.yml), um contêiner por nó.
#
#   ./subir-no.sh NÓS MEU_IP         NÓS = 1 | 2 | 3 | 4 | 3,4     MEU_IP = IP deste computador na rede do laboratório
#
# Padrão do laboratório (3 computadores; o nó 4, que só valida, roda no PC3 junto com o nó 3):
#   PC1:  ./subir-no.sh 1   192.168.0.11
#   PC2:  ./subir-no.sh 2   192.168.0.12
#   PC3:  ./subir-no.sh 3,4 192.168.0.13        # nó 3 (P2P 30303, RPC 8545) e nó 4 (P2P 30304, RPC 8546)
# Com 4 computadores:  ./subir-no.sh 4 192.168.0.14   (rede gerada com 4 IPs: o nó 4 usa 30303/8545)
#
# Regra das portas: o 1º nó da lista usa P2P 30303 e RPC 8545; o 2º, se houver, usa 30304 e 8546 (precisa
# bater com o endereço do nó 4 no gerar-rede.sh). Cada nó tem seu projeto Compose (-p besu-noN), por isso um não
# recria o outro, e adulterar-no.sh / recuperar-no.sh funcionam em qualquer um deles.
set -euo pipefail
cd "$(dirname "$0")"
[ $# -eq 2 ] || { echo "uso: $0 NÓS MEU_IP     (ex.: $0 3,4 192.168.0.13)" >&2; exit 1; }
LISTA="${1//,/ }"; IP="$2"
[[ "$IP" =~ ^[0-9]{1,3}(\.[0-9]{1,3}){3}$ ]] || { echo "MEU_IP inválido: '$IP'" >&2; exit 1; }
k=0
for n in $LISTA; do
  [[ "$n" =~ ^[1-4]$ ]] || { echo "nó inválido: '$n' (use 1, 2, 3, 4 ou 3,4)" >&2; exit 1; }
  p2p=$((30303 + k)); rpc=$((8545 + k)); k=$((k + 1))
  echo ">> nó $n: IP $IP, P2P $p2p, RPC $rpc"
  NO="$n" MEU_IP="$IP" P2P_PORT="$p2p" RPC_PORT="$rpc" docker compose -p "besu-no$n" -f docker-compose.no.yml up -d
done
