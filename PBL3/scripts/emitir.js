#!/usr/bin/env node
/*
 * EMITE VJT PARA UMA CARTEIRA, DEPOIS DO DEPLOY (decisão do consórcio: multisig 2 de 3).
 * Necessário porque a carteira do passageiro só passa a existir no primeiro login do cliente, depois do deploy.
 * O script propõe a emissão com o 1º signatário, confirma com o 2º e executa: é exatamente a regra "2 de 3" do contrato.
 *
 *   RPC_URL=http://127.0.0.1:8541 \
 *   VAIJUNTO_TOKEN_ADDRESS=0x.. VAIJUNTO_GOVERNANCE_ADDRESS=0x.. \      # (saem no deploy.env)
 *   [SIGNER_KEYS=0xchave1,0xchave2,0xchave3] \                          # opcional na rede 1337 (usa as chaves públicas do laboratório)
 *   node scripts/emitir.js 0x<carteira> <quantidade em VJT>
 *
 * Exemplo:  node scripts/emitir.js 0x15d34AAf54267DB7D7c367839AAf71A00a2C6A65 500
 * Para conferir:  node scripts/auditar.js saldo 0x<carteira>
 * Em produção cada empresa guardaria a sua própria chave; aqui o laboratório usa as chaves públicas do genesis.json.
 */
const fs = require("node:fs");
const path = require("node:path");
const { ethers } = require("ethers");
const { aplicarPadraoLab } = require("./chaves-lab");

const RPC = process.env.RPC_URL || process.env.BESU_RPC_URL || "http://127.0.0.1:8545";
function abi(nome) {
  const alt = process.env.VJ_ARTIFACTS_DIR && path.join(process.env.VJ_ARTIFACTS_DIR, `${nome}.json`);
  const p = alt && fs.existsSync(alt) ? alt : path.join(__dirname, "..", "artifacts", "contracts", `${nome}.sol`, `${nome}.json`);
  return JSON.parse(fs.readFileSync(p, "utf8")).abi;
}

async function main() {
  const [alvo, qtd] = process.argv.slice(2);
  if (!alvo || !qtd || !ethers.isAddress(alvo) || !(Number(qtd) > 0)) {
    console.error("Uso: node scripts/emitir.js 0x<carteira> <quantidade em VJT>");
    process.exit(1);
  }
  const provider = new ethers.JsonRpcProvider(RPC, undefined, { cacheTimeout: -1 });
  await aplicarPadraoLab(provider);   // sem SIGNER_KEYS: usa as chaves públicas de laboratório, só se a rede for a 1337
  const tokenAddr = process.env.VAIJUNTO_TOKEN_ADDRESS, govAddr = process.env.VAIJUNTO_GOVERNANCE_ADDRESS;
  const chaves = (process.env.SIGNER_KEYS || "").split(",").map((k) => k.trim()).filter(Boolean);
  if (!tokenAddr || !govAddr || chaves.length < 2) {
    throw new Error("Defina VAIJUNTO_TOKEN_ADDRESS, VAIJUNTO_GOVERNANCE_ADDRESS (deploy.env) e SIGNER_KEYS (ao menos 2 chaves)");
  }
  const [s1, s2] = chaves.slice(0, 2).map((k) => new ethers.Wallet(k, provider));
  const token = new ethers.Contract(tokenAddr, abi("VaiJuntoToken"), provider);
  const gov = new ethers.Contract(govAddr, abi("ConsortiumMultisig"), provider);

  const valor = ethers.parseUnits(String(qtd), 18);
  const dados = token.interface.encodeFunctionData("mint", [alvo, valor]);
  await (await gov.connect(s1).submitTransaction(tokenAddr, 0, dados)).wait();
  const id = (await gov.transactionCount()) - 1n;
  await (await gov.connect(s2).confirmTransaction(id)).wait();
  await (await gov.connect(s2).executeTransaction(id)).wait();
  const saldo = await token.balanceOf(alvo);
  console.log(`Emitidos ${qtd} VJT para ${alvo} (proposta ${id}, aprovada por ${s1.address} e ${s2.address}).`);
  console.log(`Saldo atual: ${ethers.formatUnits(saldo, 18)} VJT`);
}
main().catch((e) => { console.error(e.shortMessage || e.message || e); process.exit(1); });
