#!/usr/bin/env node
/*
 * AUDITORIA INDEPENDENTE do ledger VAIJUNTO.
 * Fala direto com um nó Besu/JSON-RPC: não passa por NENHUM servidor de empresa, nem por código C do projeto.
 * Qualquer participante do consórcio (ou um auditor externo) pode rodar isto contra o próprio nó.
 *
 *   node scripts/auditar.js itinerario 0x<id>     histórico completo, saldos pagos e estado do escrow
 *   node scripts/auditar.js trecho 0x<id>         cadastro, cancelamento, ocupação e itinerários do trecho
 *   node scripts/auditar.js saldo 0x<carteira>    saldo VJT
 *   node scripts/auditar.js usuario 0x<carteira>  eventos + reputação + conferência dos contadores
 *   node scripts/auditar.js verificar             confere a integridade do ledger inteiro (contadores x registros)
 *
 * Endereços: variáveis VAIJUNTO_TOKEN_ADDRESS, BESU_ESCROW_ADDRESS, VAIJUNTO_REGISTRO_ADDRESS,
 * VAIJUNTO_REPUTACAO_ADDRESS ou o arquivo deployments/<chainId>.json. RPC em BESU_RPC_URL.
 */
const fs = require("node:fs");
const path = require("node:path");
const { ethers } = require("ethers");

const RPC = process.env.BESU_RPC_URL || process.env.RPC_URL || "http://127.0.0.1:8545";
const provider = new ethers.JsonRpcProvider(RPC, undefined, { cacheTimeout: -1 });

function abi(nome) {
  const p = path.join(__dirname, "..", "artifacts", "contracts", `${nome}.sol`, `${nome}.json`);
  if (process.env.VJ_ARTIFACTS_DIR && fs.existsSync(path.join(process.env.VJ_ARTIFACTS_DIR, `${nome}.json`)))
    return JSON.parse(fs.readFileSync(path.join(process.env.VJ_ARTIFACTS_DIR, `${nome}.json`))).abi;
  return JSON.parse(fs.readFileSync(p, "utf8")).abi;
}

async function contratos() {
  let e = {
    token: process.env.VAIJUNTO_TOKEN_ADDRESS, escrow: process.env.BESU_ESCROW_ADDRESS,
    registro: process.env.VAIJUNTO_REGISTRO_ADDRESS, reputacao: process.env.VAIJUNTO_REPUTACAO_ADDRESS,
  };
  if (!e.token || !e.escrow || !e.registro || !e.reputacao) {
    const chainId = (await provider.getNetwork()).chainId.toString();
    const f = path.join(__dirname, "..", "deployments", `${chainId}.json`);
    if (!fs.existsSync(f)) throw new Error("Informe os endereços por variável de ambiente ou deployments/<chainId>.json");
    const d = JSON.parse(fs.readFileSync(f, "utf8"));
    e = { token: d.token, escrow: d.escrow, registro: d.registro, reputacao: d.reputation };
  }
  return {
    token: new ethers.Contract(e.token, abi("VaiJuntoToken"), provider),
    escrow: new ethers.Contract(e.escrow, abi("VaiJuntoEscrow"), provider),
    registro: new ethers.Contract(e.registro, abi("VaiJuntoRegistro"), provider),
    rep: new ethers.Contract(e.reputacao, abi("VaiJuntoReputation"), provider),
  };
}

const TIPO_EVENTO = ["TRECHO_CADASTRADO", "TRECHO_CANCELADO", "ITINERARIO_RESERVADO", "TRECHO_CONCLUIDO", "ITINERARIO_CONCLUIDO", "ITINERARIO_CANCELADO"];
const TIPO_REP = ["AVALIACAO", "AUSENCIA_EMBARQUE", "CANCELAMENTO_TARDIO", "DENUNCIA"];
const hora = (t) => (Number(t) ? new Date(Number(t) * 1000).toISOString() : "-");
const vjt = (w) => ethers.formatUnits(w, 18) + " VJT";

async function eventos(c, ids) {
  const out = [];
  for (const i of ids) {
    const e = await c.registro.getEvento(i);
    out.push(`  #${e.id} ${hora(e.timestamp)} ${TIPO_EVENTO[Number(e.tipo)]} autor=${e.autor}`);
  }
  return out;
}

async function reputacao(c, addr) {
  const s = await c.rep.getSummary(addr);
  const ids = await c.rep.getUserRecordIds(addr);
  // recalcula os contadores a partir dos registros brutos: se alguém adulterasse o resumo, a diferença apareceria
  const calc = { reviews: 0n, soma: 0n, noShows: 0n, tardios: 0n, denuncias: 0n };
  const linhas = [];
  for (const id of ids) {
    const r = await c.rep.getRecord(id);
    linhas.push(`  #${r.id} ${hora(r.timestamp)} ${TIPO_REP[Number(r.recordType)]} autor=${r.actor} alvo=${r.subject} nota=${r.score} itinerario=${r.reservationId}`);
    if (r.subject.toLowerCase() !== addr.toLowerCase()) continue;
    const t = Number(r.recordType);
    if (t === 0) { calc.reviews++; calc.soma += BigInt(r.score); } else if (t === 1) calc.noShows++; else if (t === 2) calc.tardios++; else calc.denuncias++;
  }
  const confere = calc.reviews === s.reviews && calc.soma === s.scoreSum && calc.noShows === s.noShows && calc.tardios === s.lateCancellations && calc.denuncias === s.complaints;
  console.log(`Reputação de ${addr}: ${s.reviews} avaliações (${await c.rep.avaliadoresDistintos(addr)} avaliadores distintos), ` +
    `média ${(Number(await c.rep.averageScoreCents(addr)) / 100).toFixed(2)} (por avaliador distinto: ${(Number(await c.rep.mediaDistintaCents(addr)) / 100).toFixed(2)}), ` +
    `ausências ${s.noShows}, cancelamentos tardios ${s.lateCancellations}, denúncias ${s.complaints}`);
  linhas.forEach((l) => console.log(l));
  console.log(`Contadores recalculados dos registros brutos: ${confere ? "CONFEREM" : "DIVERGEM (!!)"}`);
  return confere;
}

async function main() {
  const [cmd, arg] = process.argv.slice(2);
  const c = await contratos();
  if (cmd === "saldo") { console.log(`${arg}: ${vjt(await c.token.balanceOf(arg))}`); return; }
  if (cmd === "trecho") {
    const t = await c.registro.getTrecho(arg);
    console.log(`Trecho ${t.id}\n  motorista ${t.motorista} (empresa ${t.empresaId}, id local ${t.idLocal})\n  ${t.origem} -> ${t.destino}, partida ${hora(t.partidaEm)}`);
    console.log(`  preço ${vjt(t.preco)}, vagas ocupadas ${t.reservados}/${t.capacidade}, status ${["INEXISTENTE", "ATIVO", "CANCELADO"][Number(t.status)]}`);
    (await eventos(c, await c.registro.eventosDoTrecho(arg))).forEach((l) => console.log(l));
    console.log("  Itinerários:", (await c.registro.itinerariosDoTrecho(arg)).join(", ") || "-");
    return;
  }
  if (cmd === "itinerario") {
    const it = await c.registro.getItinerario(arg);
    const r = await c.escrow.getReservation(arg);
    console.log(`Itinerário ${arg}\n  passageiro ${it.passageiro}\n  registro: ${["", "RESERVADO", "CONCLUIDO", "CANCELADO"][Number(it.status)]}  escrow: ${["", "BLOQUEADO", "PAGO", "CANCELADO", "LIQUIDADO_POR_PRAZO_OU_DISPUTA"][Number(r.status)]}  total ${vjt(r.totalAmount)}`);
    const pz = await c.escrow.getPrazos(arg);
    console.log(`  encerrável por prazo a partir de ${hora(pz.encerravelEm)}  contestada=${pz.contestada}`);
    for (let i = 0; i < it.ids.length; i++) {
      const s = await c.escrow.getSegment(arg, i);
      const t = await c.registro.getTrecho(it.ids[i]);
      console.log(`  trecho ${i}: ${t.origem}->${t.destino} motorista ${s.wallet} valor ${vjt(s.amount)} concluído=${s.completed}`);
      const rp = await c.escrow.getRepasse(arg, i);
      if (rp.recebedor !== ethers.ZeroAddress && rp.recebedor.toLowerCase() !== s.wallet.toLowerCase())
        console.log(`     pago à EMPRESA ${rp.recebedor}: repasse ao motorista ${vjt(rp.valorRepassar)} -> ${rp.repassadoAoMotorista ? "FEITO" : "PENDENTE"}`);
    }
    (await eventos(c, await c.registro.eventosDoItinerario(arg))).forEach((l) => console.log(l));
    return;
  }
  if (cmd === "usuario" || cmd === "reputacao") {
    if (cmd === "usuario") (await eventos(c, await c.registro.eventosDoUsuario(arg))).forEach((l) => console.log(l));
    await reputacao(c, arg);
    return;
  }
  if (cmd === "verificar") {
    const n = Number(await c.registro.totalEventos());
    let prev = 0; let ok = true;
    for (let i = 0; i < n; i++) {
      const e = await c.registro.getEvento(i);
      if (Number(e.id) !== i || Number(e.timestamp) < prev) { ok = false; console.log(`Evento ${i} fora de ordem!`); }
      prev = Number(e.timestamp);
    }
    console.log(`Registro: ${n} eventos, ordem/ids ${ok ? "OK" : "COM PROBLEMA"}`);
    const total = Number((await c.rep.nextRecordId()) - 1n);
    const donos = new Set();
    for (let id = 1; id <= total; id++) { const r = await c.rep.getRecord(id); donos.add(r.subject); }
    let tudo = true;
    for (const a of donos) { console.log(""); tudo = (await reputacao(c, a)) && tudo; }
    const bal = await c.token.balanceOf(await c.escrow.getAddress());
    console.log(`\nSaldo retido no escrow: ${vjt(bal)} | oferta total do token: ${vjt(await c.token.totalSupply())}`);
    console.log(ok && tudo ? "\nLEDGER ÍNTEGRO" : "\nINCONSISTÊNCIA DETECTADA");
    process.exitCode = ok && tudo ? 0 : 2;
    return;
  }
  console.log("Uso: node scripts/auditar.js <itinerario|trecho|saldo|usuario|reputacao|verificar> [id|carteira]");
}
main().catch((e) => { console.error(e.shortMessage || e.message || e); process.exit(1); });
