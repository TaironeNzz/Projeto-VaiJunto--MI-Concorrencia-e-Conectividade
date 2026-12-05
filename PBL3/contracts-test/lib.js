// Utilitários compartilhados pelos testes de contrato (ethers v6, sem Hardhat Runtime).
// Carrega os ABIs/bytecodes de artifacts/ (gerados por `npm run compile`) ou, se existir,
// do diretório indicado em VJ_ARTIFACTS_DIR (formato simples {abi, bytecode}).
const fs = require("node:fs");
const path = require("node:path");
const { ethers } = require("ethers");

function carregarArtefato(nome) {
  const alt = process.env.VJ_ARTIFACTS_DIR;
  if (alt) {
    const p = path.join(alt, `${nome}.json`);
    if (fs.existsSync(p)) return JSON.parse(fs.readFileSync(p, "utf8"));
  }
  const p = path.join(__dirname, "..", "artifacts", "contracts", `${nome}.sol`, `${nome}.json`);
  if (!fs.existsSync(p)) throw new Error(`Artefato de ${nome} não encontrado. Rode: npm run compile`);
  return JSON.parse(fs.readFileSync(p, "utf8"));
}

async function implantar(nome, signer, ...args) {
  const a = carregarArtefato(nome);
  const f = new ethers.ContractFactory(a.abi, a.bytecode, signer);
  const c = await f.deploy(...args);
  await c.waitForDeployment();
  return c;
}

function contrato(nome, endereco, signer) {
  return new ethers.Contract(endereco, carregarArtefato(nome).abi, signer);
}

// Mapa selector -> nome do erro customizado, para identificar o motivo do revert em qualquer contrato.
let _erros = null;
function mapaErros() {
  if (_erros) return _erros;
  _erros = {};
  for (const n of ["VaiJuntoToken", "VaiJuntoRegistro", "VaiJuntoEscrow", "VaiJuntoReputation", "ConsortiumMultisig"]) {
    try {
      const iface = new ethers.Interface(carregarArtefato(n).abi);
      iface.forEachError((f) => { _erros[f.selector] = f.name; });
    } catch (_) { /* artefato ausente */ }
  }
  return _erros;
}

function nomeDoRevert(e) {
  let data = e.data || (e.info && e.info.error && e.info.error.data) || (e.error && e.error.data);
  if (data && typeof data === "object" && data.data) data = data.data;
  if (typeof data === "string" && data.length >= 10) {
    const nome = mapaErros()[data.slice(0, 10)];
    if (nome) return nome;
  }
  const m = /data="(0x[0-9a-fA-F]{8})/.exec(e.message || "");
  if (m && mapaErros()[m[1]]) return mapaErros()[m[1]];
  return e.revert ? e.revert.name : "";
}

async function esperaRevert(promessa, trecho) {
  try {
    const tx = await promessa;
    if (tx && tx.wait) await tx.wait();
  } catch (e) {
    const nome = nomeDoRevert(e);
    const msg = `${nome} ${e.shortMessage || ""} ${e.message || ""} ${e.reason || ""}`;
    if (!trecho || msg.includes(trecho)) return;
    throw new Error(`Reverteu, mas com motivo diferente de "${trecho}": [${nome}] ${msg.slice(0, 200)}`);
  }
  throw new Error(`Esperava revert${trecho ? " (" + trecho + ")" : ""}, mas a transação passou`);
}

module.exports = { carregarArtefato, implantar, contrato, esperaRevert, ethers };
