#!/usr/bin/env bash
# Teste da REDE (itens 2, 3 e 10 do barema): tolerância a falha de nós e rejeição de histórico adulterado.
# Sobe 4 validadores Besu/QBFT em contêineres (docker-compose.local.yml) e verifica:
#   1. os 4 nós concordam em todos os blocos e a rede produz blocos;
#   2. com 1 nó parado (f=1) a rede continua produzindo blocos; ao religar, o nó volta a concordar;
#   3. com 2 nós parados (quórum perdido) a rede PARA (segurança acima de disponibilidade) e retoma ao religar;
#   4. um nó que REESCREVE o próprio histórico (genesis alterado) é recusado pelos pares: 0 pares, hash do bloco 0
#      divergente, apontado por verificar-nos.js, enquanto os demais seguem em consenso; após recuperar-no.sh volta a
#      concordar (o teste é estrito: nó apenas parado NÃO conta como detecção);
#   5. corrupção de disco: não contamina a rede (informativo).
# Requisitos: docker, docker compose, node >= 18. Duração: ~5 min.   Uso:  ./testes/teste_rede_besu.sh
set -uo pipefail
cd "$(dirname "$0")/../besu-rede"
U1=http://127.0.0.1:8541; U2=http://127.0.0.1:8542; U3=http://127.0.0.1:8543; U4=http://127.0.0.1:8544
OK=0; FALHAS=0
ok(){ echo "  [PASSOU] $1"; OK=$((OK+1)); }
falha(){ echo "  [FALHOU] $1"; FALHAS=$((FALHAS+1)); }
espera_rede(){ for _ in $(seq 1 40); do node verificar-nos.js --progresso 1 --espera 12 "$@" >/dev/null 2>&1 && return 0; sleep 3; done; return 1; }
limpar(){ docker compose -f docker-compose.local.yml down -v >/dev/null 2>&1; }
trap limpar EXIT

./gerar-rede.sh 172.30.0.11 172.30.0.12 172.30.0.13 172.30.0.14 >/dev/null
limpar
docker compose -f docker-compose.local.yml up -d >/dev/null || { echo "docker compose falhou"; exit 1; }

echo "== 1. rede completa =="
espera_rede $U1 $U2 $U3 $U4 && ok "4 validadores produzindo blocos" || { falha "rede não subiu"; exit 1; }
node verificar-nos.js $U1 $U2 $U3 $U4 >/dev/null && ok "os 4 nós concordam em todos os blocos" || falha "nós divergem"

echo "== 2. um nó parado (f=1) =="
docker stop besu-no4 >/dev/null
node verificar-nos.js --progresso 2 --espera 40 $U1 $U2 $U3 >/dev/null && ok "com 3 de 4 validadores a rede continua produzindo blocos" || falha "rede parou com 1 nó caído"
docker start besu-no4 >/dev/null
espera_rede $U1 $U2 $U3 $U4 && ok "nó religado voltou a concordar com a rede (sincronizou os blocos perdidos)" || falha "nó religado não sincronizou"

echo "== 3. quórum perdido (2 nós parados) =="
docker stop besu-no3 besu-no4 >/dev/null
node verificar-nos.js --progresso 1 --espera 25 $U1 $U2 >/dev/null; rc=$?
[ $rc -eq 3 ] && ok "sem 2f+1 validadores a rede não confirma blocos (não há bifurcação)" || falha "esperava rede parada (rc=$rc)"
docker start besu-no3 besu-no4 >/dev/null
espera_rede $U1 $U2 $U3 $U4 && ok "rede retomou ao voltar o quórum" || falha "rede não retomou"

echo "== 4. nó REESCREVE o próprio histórico (genesis alterado) =="
export COMPOSE_ARQ=docker-compose.local.yml
./adulterar-no.sh 2 historico >/dev/null 2>&1 || falha "adulterar-no.sh historico não executou"
sleep 25
node verificar-nos.js --progresso 2 --espera 40 $U1 $U3 $U4 >/dev/null && ok "os demais validadores seguem em consenso e produzindo blocos" || falha "rede afetada pelo nó adulterado"
node verificar-nos.js $U1 $U2 $U3 $U4 >/tmp/vj_adulteracao.txt 2>&1; rc=$?
# Estrito: só passa se o nó foi apontado como DIVERGENTE (saída 2). Nó parado/inativo NÃO conta como detecção.
if [ $rc -eq 2 ] && grep -q "DIVERGENTE: $U2" /tmp/vj_adulteracao.txt; then ok "nó adulterado DETECTADO: hash do bloco 0 diverge da maioria"; else falha "nó adulterado não foi apontado como divergente (rc=$rc)"; fi
grep -q "$U2  altura=0  pares=0" /tmp/vj_adulteracao.txt && ok "a rede ISOLOU o nó adulterado (0 pares, sem blocos aceitos)" || falha "nó adulterado ainda tem pares ou avançou"
./recuperar-no.sh 2 >/dev/null 2>&1
espera_rede $U1 $U2 $U3 $U4 && ok "após recuperar-no.sh o nó ressincronizou e concorda com a rede" || falha "nó não reintegrou"

echo "== 5. corrupção de disco (informativo: corrupção acidental não vira histórico falso) =="
./adulterar-no.sh 2 disco >/dev/null 2>&1 || echo "  (aviso: sem arquivo de banco para corromper)"
sleep 15
node verificar-nos.js --progresso 2 --espera 40 $U1 $U3 $U4 >/dev/null && ok "demais validadores seguem em consenso com o nó corrompido" || falha "rede afetada pela corrupção"
node verificar-nos.js $U1 $U2 $U3 $U4 >/tmp/vj_disco.txt 2>&1; rc=$?
{ [ $rc -eq 0 ] || [ $rc -eq 2 ] || grep -q INATIVO /tmp/vj_disco.txt; } && ok "nó corrompido: ou voltou a concordar com a rede (rc=$rc) ou foi apontado/isolado" || falha "resultado inesperado (rc=$rc)"
./recuperar-no.sh 2 >/dev/null 2>&1
espera_rede $U1 $U2 $U3 $U4 && ok "nó recuperado concorda com a rede" || falha "nó não reintegrou"

echo; echo "Resultado: $OK passaram, $FALHAS falharam."; [ $FALHAS -eq 0 ]
