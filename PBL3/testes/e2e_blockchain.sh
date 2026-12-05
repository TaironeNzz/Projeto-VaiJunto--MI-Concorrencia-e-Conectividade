#!/bin/bash
# Teste ponta a ponta com rede Hardhat local (DESENVOLVIMENTO): contratos + 3 empresas (servidores C) + usuários que assinam.
# Requisitos: um node com JSON-RPC em $RPC_URL (npx hardhat node), contas fundeadas ou gas zero, contratos compilados
# (npm run compile; ou VJ_ARTIFACTS_DIR) e suporte a evm_increaseTime (o teste avança o relógio da rede).
set -e
cd "$(dirname "$0")/.."
export RPC_URL=${RPC_URL:-http://127.0.0.1:8545}
export DEPLOYER_PRIVATE_KEY=${DEPLOYER_PRIVATE_KEY:-0xac0974bec39a17e36ba4a6b4d238ff944bacb478cbed5efcae784d7bf4f2ff80}
export SIGNER_KEYS=${SIGNER_KEYS:-0x59c6995e998f97a5a0044966f0945389dc9e86dae88c7a8412f4603b6b78690d,0x5de4111afa1a4b94908f83103eb1f1706367c2e68ca870fc3fb9a804cdab365a,0x7c852118294e51e653712a81e05800f419141751be58f605c371e15141b007a6}
make bin/servidor >/dev/null
make cluster-down >/dev/null 2>&1 || true
for e in 1 2 3; do make cluster-kill EMPRESA=$e >/dev/null 2>&1 || true; done
rm -rf run
[ -z "$KEEP" ] && trap 'for e in 1 2 3; do make cluster-kill EMPRESA=$e >/dev/null 2>&1 || true; done' EXIT

echo "== implantando contratos =="
node contracts-test/deploy_dev.js > /tmp/vj_deploy.env
cat /tmp/vj_deploy.env
set -a; . /tmp/vj_deploy.env; set +a
export BESU_RPC_URL=$RPC_URL

echo "== subindo as 3 empresas =="
make cluster-up >/dev/null
sleep 2
echo "== cenarios =="
node testes/e2e_blockchain.js
