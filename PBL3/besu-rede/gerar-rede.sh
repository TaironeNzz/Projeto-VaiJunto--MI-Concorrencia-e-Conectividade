#!/usr/bin/env bash
# Gera static-nodes.json e permissions_config.toml com os IPs reais dos 4 computadores.
# Uso: ./gerar-rede.sh IP_NO1 IP_NO2 IP_NO3 IP_NO4
set -euo pipefail
cd "$(dirname "$0")"
[ $# -eq 4 ] || { echo "uso: $0 IP_NO1 IP_NO2 IP_NO3 IP_NO4" >&2; exit 1; }
enodes=()
for i in 1 2 3 4; do
  ip="${!i}"
  pub="$(tr -d '[:space:]' < nos/no$i/nodekey.pub)"
  [ "${#pub}" -eq 128 ] || { echo "nodekey.pub do nó $i inválida" >&2; exit 1; }
  enodes+=("enode://${pub}@${ip}:30303")
done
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
echo "Agora, em cada computador N:  NO=N MEU_IP=<ip do computador N> docker compose -f docker-compose.no.yml up -d"
