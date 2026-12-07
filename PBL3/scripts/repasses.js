#!/usr/bin/env node
/*
 * REPASSES DAS EMPRESAS AOS MOTORISTAS (modo "pagamento à empresa").
 * No modo empresa, o escrow paga o valor de cada trecho à carteira da EMPRESA do motorista e grava na cadeia o repasse
 * devido. Este utilitário mostra o que está pendente e executa o repasse. Fala direto com um nó Besu.
 *
 *   node scripts/repasses.js pendentes 0x<reservationId>      lista recebedor, motorista, valor e se já foi repassado
 *   node scripts/repasses.js aprovar [valorVJT|max]           a EMPRESA (EMPRESA_PRIVATE_KEY) autoriza o escrow a repassar
 *   node scripts/repasses.js executar 0x<reservationId>       executa os repasses pendentes (PRIVATE_KEY de QUALQUER conta)
 *
 * O repasse é uma função do contrato: debita a carteira da empresa (que deve ter aprovado o escrow e ter saldo) e credita
 * o motorista. Se a empresa não repassa, a pendência continua pública e verificável por qualquer participante.
 *
 * Variáveis: BESU_RPC_URL, VAIJUNTO_TOKEN_ADDRESS, BESU_ESCROW_ADDRESS (como em auditar.js), VJ_ARTIFACTS_DIR (opcional).
 */
const fs = require("node:fs");
const path = require("node:path");
const { ethers } = require("ethers");

const RPC = process.env.BESU_RPC_URL || process.env.RPC_URL || "http://127.0.0.1:8545";
const provider = new ethers.JsonRpcProvider(RPC, undefined, { cacheTimeout: -1 });

function abi(nome) {
  const alt = process.env.VJ_ARTIFACTS_DIR && path.join(process.env.VJ_ARTIFACTS_DIR, `${nome}.json`);
  const p = alt && fs.existsSync(alt) ? alt : path.join(__dirname, "..", "artifacts", "contracts", `${nome}.sol`, `${nome}.json`);
  return JSON.parse(fs.readFileSync(p, "utf8")).abi;
}
const vjt = (w) => ethers.formatUnits(w, 18) + " VJT";

async function main() {
  const [cmd, arg] = process.argv.slice(2);
  const tokenAddr = process.env.VAIJUNTO_TOKEN_ADDRESS, escrowAddr = process.env.BESU_ESCROW_ADDRESS;
  if (!tokenAddr || !escrowAddr) throw new Error("Defina VAIJUNTO_TOKEN_ADDRESS e BESU_ESCROW_ADDRESS");
  const leitura = { token: new ethers.Contract(tokenAddr, abi("VaiJuntoToken"), provider), escrow: new ethers.Contract(escrowAddr, abi("VaiJuntoEscrow"), provider) };

  if (cmd === "pendentes" || cmd === "executar") {
    const n = Number(await leitura.escrow.segmentCount(arg));
    if (n === 0) throw new Error("Reserva inexistente");
    let pend = 0;
    const alvos = [];
    for (let i = 0; i < n; i++) {
      const r = await leitura.escrow.getRepasse(arg, i);
      if (r.valorRepassar === 0n) { console.log(`  trecho ${i}: sem repasse (pago direto ao motorista ${r.motorista}, ou ainda não liquidado)`); continue; }
      console.log(`  trecho ${i}: empresa ${r.recebedor} -> motorista ${r.motorista}  ${vjt(r.valorRepassar)}  ${r.repassadoAoMotorista ? "REPASSADO" : "PENDENTE"}`);
      if (!r.repassadoAoMotorista) { pend++; alvos.push(i); }
    }
    console.log(`${pend} repasse(s) pendente(s)`);
    if (cmd === "executar") {
      const w = new ethers.Wallet(process.env.PRIVATE_KEY, provider);
      const escrow = leitura.escrow.connect(w);
      for (const i of alvos) {
        try { await (await escrow.repassar(arg, i)).wait(); console.log(`  trecho ${i}: repasse executado`); }
        catch (e) { console.log(`  trecho ${i}: NÃO executado (${e.shortMessage || e.message}) — a empresa precisa de saldo e de 'aprovar'`); process.exitCode = 2; }
      }
    }
    return;
  }
  if (cmd === "aprovar") {
    const w = new ethers.Wallet(process.env.EMPRESA_PRIVATE_KEY, provider);
    const v = !arg || arg === "max" ? ethers.MaxUint256 : ethers.parseUnits(arg, 18);
    await (await leitura.token.connect(w).approve(escrowAddr, v)).wait();
    console.log(`Empresa ${w.address} autorizou o escrow a repassar até ${v === ethers.MaxUint256 ? "ilimitado" : vjt(v)}`);
    return;
  }
  console.log("Uso: node scripts/repasses.js <pendentes|aprovar|executar> [reservationId|valor]");
}
main().catch((e) => { console.error(e.shortMessage || e.message || e); process.exit(1); });
