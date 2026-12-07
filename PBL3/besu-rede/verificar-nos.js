#!/usr/bin/env node
/*
 * Verificação cruzada dos nós da rede VAIJUNTO (sem dependências; Node >= 18).
 *
 *   node verificar-nos.js [--progresso N] [--espera S] URL_NO1 URL_NO2 ...
 *
 * 1) Para cada nó mostra: altura, nº de pares e validadores (qbft_getValidatorsByBlockNumber).
 * 2) Compara o hash de TODOS os blocos 0..H (H = menor altura entre os nós ativos). Como cada hash cobre o
 *    cabeçalho do bloco (inclui o hash do pai, a raiz das transações e a do estado), qualquer registro
 *    alterado num nó muda o hash daquele bloco e de todos os seguintes. O nó que discorda da MAIORIA é
 *    apontado, com o primeiro bloco divergente.
 * 3) Com --progresso N: exige que a rede produza N blocos novos em até --espera segundos (padrão 40).
 *    Serve para provar que a rede continua operando com nós parados.
 *
 * Saída: 0 = tudo consistente | 1 = menos de 2 nós ativos | 2 = divergência detectada | 3 = rede sem progresso.
 */
const args = process.argv.slice(2);
let progresso = 0, espera = 40;
const urls = [];
for (let i = 0; i < args.length; i++) {
  if (args[i] === "--progresso") progresso = Number(args[++i]);
  else if (args[i] === "--espera") espera = Number(args[++i]);
  else urls.push(args[i]);
}
if (urls.length < 2) { console.error("uso: node verificar-nos.js [--progresso N] [--espera S] URL1 URL2 ..."); process.exit(1); }

async function rpc(url, corpo, ms = 6000) {
  const c = new AbortController(); const t = setTimeout(() => c.abort(), ms);
  try {
    const r = await fetch(url, { method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify(corpo), signal: c.signal });
    return await r.json();
  } finally { clearTimeout(t); }
}
const hex = (x) => parseInt(x, 16);

async function altura(url) { const r = await rpc(url, { jsonrpc: "2.0", id: 1, method: "eth_blockNumber", params: [] }); return hex(r.result); }

async function hashes(url, ate) {
  const saida = [];
  for (let ini = 0; ini <= ate; ini += 100) {
    const lote = [];
    for (let n = ini; n < Math.min(ini + 100, ate + 1); n++)
      lote.push({ jsonrpc: "2.0", id: n, method: "eth_getBlockByNumber", params: ["0x" + n.toString(16), false] });
    const r = await rpc(url, lote, 20000);
    for (const item of r.sort((a, b) => a.id - b.id)) saida[item.id] = item.result ? item.result.hash : null;
  }
  return saida;
}

(async () => {
  const ativos = [];
  console.log("== nós ==");
  for (const u of urls) {
    try {
      const h = await altura(u);
      const p = (await rpc(u, { jsonrpc: "2.0", id: 1, method: "net_peerCount", params: [] })).result;
      const v = (await rpc(u, { jsonrpc: "2.0", id: 1, method: "qbft_getValidatorsByBlockNumber", params: ["latest"] })).result;
      console.log(`  ${u}  altura=${h}  pares=${p ? hex(p) : "?"}  validadores=${v ? v.length : "?"}`);
      ativos.push({ url: u, altura: h, pares: p ? hex(p) : undefined });
    } catch (e) { console.log(`  ${u}  INATIVO (${e.name === "AbortError" ? "timeout" : e.message})`); }
  }
  if (ativos.length < 2) { console.log("Menos de 2 nós ativos: nada a comparar."); process.exit(1); }

  const H = Math.min(...ativos.map((a) => a.altura));
  console.log(`\n== comparando os hashes dos blocos 0..${H} ==`);
  for (const a of ativos) a.hashes = await hashes(a.url, H);

  let divergencia = false;
  for (let n = 0; n <= H; n++) {
    const contagem = new Map();
    for (const a of ativos) contagem.set(a.hashes[n], (contagem.get(a.hashes[n]) || 0) + 1);
    if (contagem.size === 1) continue;
    divergencia = true;
    const [maioria] = [...contagem.entries()].sort((x, y) => y[1] - x[1])[0];
    for (const a of ativos) a.divergente = a.divergente ?? (a.hashes[n] !== maioria ? n : undefined);
    if (!ativos.some((a) => a.reportado)) {
      for (const a of ativos) if (a.hashes[n] !== maioria) console.log(`  DIVERGENTE: ${a.url} no bloco ${n}: ${a.hashes[n]} (maioria: ${maioria})`);
      ativos.forEach((a) => (a.reportado = true));
    }
  }
  if (divergencia) {
    for (const a of ativos) if (a.divergente !== undefined) console.log(`  >> ${a.url} tem histórico diferente da maioria a partir do bloco ${a.divergente}: deve ser REJEITADO/ressincronizado.${a.pares === 0 ? " (já isolado pela rede: 0 pares, nenhum validador aceitou o histórico dele)" : ""}`);
    process.exit(2);
  }
  console.log(`  OK: ${ativos.length} nós ativos concordam em todos os ${H + 1} blocos (0..${H}).`);

  if (progresso > 0) {
    const base = Math.max(...ativos.map((a) => a.altura));
    console.log(`\n== progresso: esperando ${progresso} bloco(s) novo(s) (até ${espera}s) ==`);
    const fim = Date.now() + espera * 1000;
    while (Date.now() < fim) {
      await new Promise((r) => setTimeout(r, 2000));
      let atual = 0;
      for (const a of ativos) { try { atual = Math.max(atual, await altura(a.url)); } catch {} }
      if (atual >= base + progresso) { console.log(`  OK: altura ${base} -> ${atual}; a rede continua produzindo blocos.`); return process.exit(0); }
    }
    console.log("  FALHA: a rede não produziu blocos novos (sem quórum de validadores?).");
    process.exit(3);
  }
})().catch((e) => { console.error("erro:", e.message); process.exit(1); });
