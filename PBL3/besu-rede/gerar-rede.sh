#!/usr/bin/env bash
# Gera static-nodes.json e permissions_config.toml com os endereços dos 4 validadores.
#
#  3 computadores (padrão do laboratório): o nó 4, que só valida, roda no computador 3, ao lado do nó 3:
#      ./gerar-rede.sh IP_PC1 IP_PC2 IP_PC3              (nó 4 = IP_PC3, porta P2P 30304)
#  4 computadores (um nó em cada):
#      ./gerar-rede.sh IP_PC1 IP_PC2 IP_PC3 IP_PC4        (cada END pode ser IP ou IP:PORTA_P2P; padrão da porta: 30303)
#
# Rode o MESMO comando, com os mesmos argumentos e na mesma ordem, em todos os computadores.
set -euo pipefail
cd "$(dirname "$0")"
if [ $# -eq 3 ]; then set -- "$1" "$2" "$3" "${3%%:*}:30304"; fi    # nó 4 no computador do nó 3, em outra porta
[ $# -eq 4 ] || { echo "uso: $0 IP_PC1 IP_PC2 IP_PC3 [IP_PC4]     (sem o 4º, o nó 4 roda no PC3 na porta 30304)" >&2; exit 1; }
enodes=()
for i in 1 2 3 4; do
  end="${!i}"
  ip="${end%%:*}"; porta=30303
  [[ "$end" == *:* ]] && porta="${end##*:}"
  [[ "$ip" =~ ^[0-9]{1,3}(\.[0-9]{1,3}){3}$ ]] || { echo "endereço do nó $i inválido: '$end' (use IP ou IP:PORTA)" >&2; exit 1; }
  [[ "$porta" =~ ^[0-9]+$ ]] && [ "$porta" -ge 1 ] && [ "$porta" -le 65535 ] || { echo "porta do nó $i inválida: '$end'" >&2; exit 1; }
  pub="$(tr -d '[:space:]' < nos/no$i/nodekey.pub)"
  [ "${#pub}" -eq 128 ] || { echo "nodekey.pub do nó $i inválida" >&2; exit 1; }
  enodes+=("enode://${pub}@${ip}:${porta}")
done
# dois nós não podem anunciar o mesmo IP:porta
[ "$(printf '%s\n' "${enodes[@]}" | sed 's/.*@//' | sort | uniq -d | wc -l)" -eq 0 ] || { echo "dois nós com o mesmo IP:porta; use portas P2P diferentes (ex.: IP:30304)" >&2; exit 1; }
{
  echo "["
  for i in 0 1 2 3; do
    sep=","; [ $i -eq 3 ] && sep=""
    echo "  \"${enodes[$i]}\"$sep"
  done
  echo "]"
} > config/static-nodes.json
{
  echo "nodes-allowlist=["
  for i in 0 1 2 3; do
    sep=","; [ $i -eq 3 ] && sep=""
    echo "  \"${enodes[$i]}\"$sep"
  done
  echo "]"
} > config/permissions_config.toml
chmod 644 nos/*/nodekey nos/*/nodekey.pub config/*
echo "OK: config/static-nodes.json e config/permissions_config.toml gerados para: $*"
echo "Agora, em cada computador:  ./subir-no.sh <nós> <ip deste computador>      (PC1: 1 | PC2: 2 | PC3: 3,4)"
