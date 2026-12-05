/*
 * Teste ponta a ponta: servidores C (empresas) + contratos + usuários que ASSINAM localmente.
 * Reproduz exatamente o que os clientes C (cliente.c / motorista.c) fazem pelo protocolo TCP.
 * Pré-requisitos: rede com contas fundeadas ou gas zero, servidores no ar (veja testes/e2e_blockchain.sh).
 */
const net = require("node:net");
const assert = require("node:assert/strict");
const { ethers } = require("ethers");

const RPC = process.env.RPC_URL || "http://127.0.0.1:8545";
const provider = new ethers.JsonRpcProvider(RPC, undefined, { cacheTimeout: -1 });
const E18 = 10n ** 18n;
const PORTA = (e) => 17000 + e; // 17001 = empresa 1 ...

function tcp(porta, obj, esperaMs = 60000) {
  return new Promise((resolve, reject) => {
    const s = net.connect(porta, "127.0.0.1");
    let buf = ""; let idle = null;
    const fim = () => { s.destroy(); try { resolve(JSON.parse(buf)); } catch { resolve(buf); } };
    const t = setTimeout(() => { s.destroy(); reject(new Error("timeout " + JSON.stringify(obj).slice(0, 80))); }, esperaMs);
    s.on("data", (d) => { buf += d.toString(); clearTimeout(idle); idle = setTimeout(() => { clearTimeout(t); fim(); }, 250); });
    s.on("error", reject);
    s.on("connect", () => s.write(JSON.stringify(obj)));
  });
}

// A rede recusa a transação que reverteria: Besu a minera com status 0 (REVERTIDA); o node Hardhat a rejeita no envio (REJEITADA).
const recusada = (r) => ["REVERTIDA", "REJEITADA"].includes(r.status);
let passos = 0;
const ok = (m) => console.log(`  ✓ ${++passos}. ${m}`);

class Usuario {
  constructor(nome, emp, classe) {
    this.w = ethers.Wallet.createRandom(); this.nome = nome; this.emp = emp; this.classe = classe;
    this.email = `${nome.toLowerCase()}@teste.com`;
  }
  async req(obj) { return tcp(PORTA(this.emp), { classe: this.classe, ...obj }); }
  async cadastrar() {
    const r = await this.req({ acao: "cadastro", nome: this.nome, email: this.email, senha: "123456", status: "", enderecoEthereum: this.w.address });
    return r;
  }
  async params() { return this.req({ acao: "bc_parametros", endereco: this.w.address }); }
  async assinar(para, calldata) {
    const p = await this.params();
    return this.w.signTransaction({ type: 2, chainId: p.chainId, nonce: Number(p.nonce), gasLimit: 6000000n, maxFeePerGas: 0n,
      maxPriorityFeePerGas: 0n, to: para, data: calldata, value: 0 });
  }
  async enviar(contratoKey, calldata, extra = {}) {
    const p = await this.params();
    const raw = await this.assinar(p.contratos[contratoKey], calldata);
    return this.req({ acao: "bc_enviar", rawTransaction: raw, ...extra });
  }
}

async function main() {
  const C = {
    token: new ethers.Interface(["function approve(address,uint256)", "function balanceOf(address) view returns (uint256)"]),
    escrow: new ethers.Interface(["function reserveItinerary(bytes32,bytes32[])", "function markSegmentCompleted(bytes32,uint256)",
      "function confirmPassengerCompletion(bytes32)", "function cancelReservation(bytes32)"]),
    registro: new ethers.Interface(["function registrarTrecho(uint32,uint32,string,string,uint64,uint16,uint256)", "function cancelarTrecho(bytes32)"]),
    rep: new ethers.Interface(["function recordReview(bytes32,address,uint8,bytes32)", "function recordIncident(bytes32,address,uint8,bytes32)"]),
  };

  const pax = new Usuario("Paula", 1, "Cliente");
  const drvA = new Usuario("Alberto", 1, "Motorista");
  const drvB = new Usuario("Beatriz", 2, "Motorista");
  const intruso = new Usuario("Ivo", 2, "Cliente");
  for (const u of [pax, drvA, drvB, intruso]) await u.cadastrar();

  // fundos: emissão de VJT pelo multisig do consórcio (2 de 3 assinaturas), como na operação real
  {
    const { contrato } = require("../contracts-test/lib");
    const owners = process.env.SIGNER_KEYS.split(",").map((k) => new ethers.Wallet(k.trim(), provider));
    const gov = contrato("ConsortiumMultisig", process.env.VAIJUNTO_GOVERNANCE_ADDRESS, owners[0]);
    const tk = contrato("VaiJuntoToken", process.env.VAIJUNTO_TOKEN_ADDRESS, owners[0]);
    const dados = tk.interface.encodeFunctionData("mint", [pax.w.address, 1000n * E18]);
    await (await gov.submitTransaction(process.env.VAIJUNTO_TOKEN_ADDRESS, 0, dados)).wait();
    const id = (await gov.transactionCount()) - 1n;
    await (await gov.connect(owners[1]).confirmTransaction(id)).wait();
    await (await gov.connect(owners[1]).executeTransaction(id)).wait();
  }
  const par = await pax.params();
  assert.ok(par.contratos && par.contratos.escrow, "blockchain desabilitada no servidor? " + JSON.stringify(par));
  const sal = (await pax.req({ acao: "bc_consultar", consulta: "saldo", endereco: pax.w.address }));
  assert.ok(BigInt(sal.saldoWei) >= 500n * E18, "passageiro sem saldo: rode com MINT_TO (veja e2e_blockchain.sh)");
  ok(`servidor informa contratos/nonce; passageiro tem ${sal.saldo} VJT (consulta via empresa 1)`);

  const d = new Date(Date.now() + 3 * 86400 * 1000);
  const data = `${String(d.getUTCDate()).padStart(2, "0")}/${String(d.getUTCMonth() + 1).padStart(2, "0")}/${d.getUTCFullYear()}`;

  // ---------- cadastro de trecho on-chain (2 etapas)
  async function cadastrarTrecho(drv, origem, destino, hora, cap, preco) {
    const prep = await drv.req({ acao: "cadastrar_trecho", emailMotorista: drv.email, nome: drv.nome, origem, destino, data, hora,
      capacidade: cap, preco, clientes: [], nomesClientes: [] });
    assert.equal(prep.status, "TRECHO_AGUARDA_ASSINATURA", JSON.stringify(prep));
    const cd = C.registro.encodeFunctionData("registrarTrecho", [prep.empresaId, prep.idTrecho, prep.origem, prep.destino,
      BigInt(prep.partidaEpoch), prep.capacidade, ethers.parseUnits(prep.precoVJT, 18)]);
    const p = await drv.params();
    const raw = await drv.assinar(p.contratos.registro, cd);
    return { prep, raw };
  }

  const tA = await cadastrarTrecho(drvA, "Feira_de_Santana", "Humildes", "10:00", 1, 10);
  // antes de assinar, o trecho NÃO pode aparecer para passageiros
  let busca = await pax.req({ acao: "buscar_trechos_partida", origem: "Feira_de_Santana" });
  assert.ok(!busca.some((x) => x.nomeMotorista === "Alberto"), "trecho pendente apareceu na busca!");
  ok("trecho sem assinatura/registro on-chain fica invisível para passageiros");
  let c = await drvA.req({ acao: "confirmar_trecho_chain", email: drvA.email, idTrecho: tA.prep.idTrecho, blockchain: { rawTransaction: tA.raw } });
  assert.equal(c.status, "TRECHO_CADASTRADO", JSON.stringify(c));
  ok(`motorista A assinou o cadastro; empresa 1 repassou; trecho ${c.trechoIdChain.slice(0, 12)}… registrado no ledger`);
  const tB = await cadastrarTrecho(drvB, "Humildes", "Amelia_Rodrigues", "14:00", 3, 20);
  c = await drvB.req({ acao: "confirmar_trecho_chain", email: drvB.email, idTrecho: tB.prep.idTrecho, blockchain: { rawTransaction: tB.raw } });
  assert.equal(c.status, "TRECHO_CADASTRADO");
  ok("motorista B (empresa 2) registrou outro trecho com a própria carteira");

  // uma assinatura de OUTRO motorista não vale para o meu trecho pendente
  const tX = await cadastrarTrecho(drvA, "Feira_de_Santana", "Santa_Barbara", "11:00", 2, 7);
  const fraude = await drvA.req({ acao: "confirmar_trecho_chain", email: drvA.email, idTrecho: tX.prep.idTrecho, blockchain: { rawTransaction: tB.raw } });
  assert.notEqual(fraude.status, "TRECHO_CADASTRADO");
  ok("reaproveitar a transação de outro motorista não ativa o trecho");

  // ---------- consulta pública do trecho (qualquer empresa responde o mesmo)
  const idA = (await pax.req({ acao: "buscar_trechos_partida", origem: "Feira_de_Santana" })).find((x) => x.nomeMotorista === "Alberto" && x.destino === "Humildes").trechoIdChain;
  const q1 = await drvB.req({ acao: "bc_consultar", consulta: "trecho", id: idA });
  assert.equal(q1.origem, "Feira_de_Santana"); assert.equal(q1.status, "ATIVO");
  assert.equal(q1.motorista.toLowerCase(), drvA.w.address.toLowerCase());
  ok("empresa 2 consulta no ledger o trecho cadastrado via empresa 1 (sem depender dela)");

  // ---------- busca com reputação + reserva
  busca = await pax.req({ acao: "buscar_trechos_partida", origem: "Feira_de_Santana" });
  const itA = busca.find((x) => x.nomeMotorista === "Alberto" && x.destino === "Humildes");
  assert.ok(itA && itA.trechoIdChain && itA.reputacao, JSON.stringify(busca).slice(0, 300));
  assert.equal(itA.reputacao.avaliacoes, 0);
  const busca2 = await pax.req({ acao: "buscar_trechos_partida", origem: "Humildes" });
  const itB = busca2.find((x) => x.nomeMotorista === "Beatriz");
  assert.ok(itB && itB.trechoIdChain);
  ok("busca do passageiro mostra o id on-chain e a reputação (lida do ledger) do motorista");

  async function reservar(rota, ids, precoTotal, extra = {}) {
    const rid = ethers.hexlify(ethers.randomBytes(32));
    const p = await pax.params();
    const aprov = await pax.enviar("token", C.token.encodeFunctionData("approve", [p.contratos.escrow, ethers.parseUnits(String(precoTotal), 18)]));
    assert.equal(aprov.status, "CONFIRMADA");
    const raw = await pax.assinar(p.contratos.escrow, C.escrow.encodeFunctionData("reserveItinerary", [rid, ids]));
    const resp = await pax.req({ acao: "confirmar_itinerario", emailCliente: pax.email, nomeCliente: pax.nome,
      origemRota: rota[0].origem, destinoRota: rota[rota.length - 1].destino, rota,
      blockchain: { reservationId: rid, passenger: pax.w.address, rawTransaction: raw, ...extra } });
    return { rid, resp };
  }
  const rota = [{ idTrecho: itA.id, origem: itA.origem, destino: itA.destino }, { idTrecho: itB.id, origem: itB.origem, destino: itB.destino }];
  const antes = BigInt((await pax.req({ acao: "bc_consultar", consulta: "saldo", endereco: pax.w.address })).saldoWei);
  const R1 = await reservar(rota, [itA.trechoIdChain, itB.trechoIdChain], 30);
  assert.equal(R1.resp.status, "ITINERARIO_CONFIRMADO", JSON.stringify(R1.resp));
  const it1 = await drvB.req({ acao: "bc_consultar", consulta: "itinerario", id: R1.rid });
  assert.equal(it1.statusRegistro, "RESERVADO"); assert.equal(it1.escrow.status, "BLOQUEADO"); assert.equal(it1.escrow.total, "30.0000");
  assert.equal(it1.trechos.length, 2);
  const depois = BigInt((await pax.req({ acao: "bc_consultar", consulta: "saldo", endereco: pax.w.address })).saldoWei);
  assert.equal(antes - depois, 30n * E18);
  ok("itinerário de 2 trechos (2 empresas): 2PC + escrow on-chain; 30 VJT bloqueados; reserva visível para a empresa 2");

  // a mesma vaga (capacidade 1) não pode ser vendida de novo
  const intrusoSaldo = await intruso.params(); void intrusoSaldo;
  // pax tenta reservar de novo o trecho A (lotado) -> rejeitado pelo 2PC/rede
  const dup = await reservar([rota[0]], [itA.trechoIdChain], 10);
  assert.notEqual(dup.resp.status, "ITINERARIO_CONFIRMADO");
  ok("segunda reserva do mesmo trecho lotado/duplicada é recusada (sem assento vendido 2x)");

  // ---------- cancelamento do passageiro (>24h: 100% de volta, regra aplicada pelo contrato)
  const tZ = await cadastrarTrecho(drvB, "Humildes", "Amelia_Rodrigues", "15:00", 3, 20);
  const cZ = await drvB.req({ acao: "confirmar_trecho_chain", email: drvB.email, idTrecho: tZ.prep.idTrecho, blockchain: { rawTransaction: tZ.raw } });
  assert.equal(cZ.status, "TRECHO_CADASTRADO");
  const itC = (await pax.req({ acao: "buscar_trechos_partida", origem: "Humildes" })).find((x) => x.trechoIdChain === cZ.trechoIdChain);
  const R2 = await reservar([{ idTrecho: itC.id, origem: itC.origem, destino: itC.destino }], [itC.trechoIdChain], 20);
  assert.equal(R2.resp.status, "ITINERARIO_CONFIRMADO", JSON.stringify(R2.resp));
  const mid = BigInt((await pax.req({ acao: "bc_consultar", consulta: "saldo", endereco: pax.w.address })).saldoWei);
  // sem assinatura a empresa NÃO cancela
  const semAss = await pax.req({ acao: "cancelar_carona", emailCliente: pax.email, nomeCliente: pax.nome, idSelecionado: itC.id });
  assert.equal(semAss, "ASSINATURA_NECESSARIA");
  // outro usuário tentando cancelar com a PRÓPRIA assinatura: a rede recusa
  const rawI = await intruso.assinar((await pax.params()).contratos.escrow, C.escrow.encodeFunctionData("cancelReservation", [R2.rid]));
  const fraudeC = await pax.req({ acao: "cancelar_carona", emailCliente: pax.email, nomeCliente: pax.nome, idSelecionado: itC.id,
    reservationId: R2.rid, blockchain: { rawTransaction: rawI } });
  assert.equal(fraudeC, "FALHA_CANCELAMENTO_CHAIN");
  ok("empresa não cancela sem assinatura; assinatura de terceiro é rejeitada pelo contrato");
  const rawC = await pax.assinar((await pax.params()).contratos.escrow, C.escrow.encodeFunctionData("cancelReservation", [R2.rid]));
  const canc = await pax.req({ acao: "cancelar_carona", emailCliente: pax.email, nomeCliente: pax.nome, idSelecionado: itC.id,
    reservationId: R2.rid, blockchain: { rawTransaction: rawC } });
  assert.equal(canc, "CARONA_CANCELADA");
  const pos = BigInt((await pax.req({ acao: "bc_consultar", consulta: "saldo", endereco: pax.w.address })).saldoWei);
  assert.equal(pos - mid, 20n * E18);
  const it2 = await pax.req({ acao: "bc_consultar", consulta: "itinerario", id: R2.rid });
  assert.equal(it2.statusRegistro, "CANCELADO"); assert.equal(it2.escrow.reembolsoBps, 10000);
  assert.deepEqual(it2.historico.map((h) => h.tipo), ["ITINERARIO_RESERVADO", "ITINERARIO_CANCELADO"]);
  ok("cancelamento assinado: contrato devolveu 100% (20 VJT); histórico imutável mostra reserva → cancelamento");
  busca2.length = 0;

  // ---------- motorista cancela o trecho: passageiro reembolsado pela rede
  const tY = await cadastrarTrecho(drvB, "Humildes", "Amelia_Rodrigues", "16:00", 2, 12);
  const cY = await drvB.req({ acao: "confirmar_trecho_chain", email: drvB.email, idTrecho: tY.prep.idTrecho, blockchain: { rawTransaction: tY.raw } });
  assert.equal(cY.status, "TRECHO_CADASTRADO");
  const bY = (await pax.req({ acao: "buscar_trechos_partida", origem: "Humildes" })).find((x) => x.trechoIdChain === cY.trechoIdChain);
  const R3 = await reservar([{ idTrecho: bY.id, origem: bY.origem, destino: bY.destino }], [bY.trechoIdChain], 12);
  assert.equal(R3.resp.status, "ITINERARIO_CONFIRMADO", JSON.stringify(R3.resp));
  const antesC = BigInt((await pax.req({ acao: "bc_consultar", consulta: "saldo", endereco: pax.w.address })).saldoWei);
  const semRaw = await drvB.req({ acao: "cancelar_trecho", nome: drvB.nome, email: drvB.email, idSelecionado: tY.prep.idTrecho });
  assert.equal(semRaw, "ASSINATURA_NECESSARIA");
  const rawT = await drvB.assinar((await drvB.params()).contratos.registro, C.registro.encodeFunctionData("cancelarTrecho", [cY.trechoIdChain]));
  const rc = await drvB.req({ acao: "cancelar_trecho", nome: drvB.nome, email: drvB.email, idSelecionado: tY.prep.idTrecho, blockchain: { rawTransaction: rawT } });
  assert.equal(rc, "TRECHO_CANCELADO", JSON.stringify(rc));
  const posC = BigInt((await pax.req({ acao: "bc_consultar", consulta: "saldo", endereco: pax.w.address })).saldoWei);
  assert.equal(posC - antesC, 12n * E18);
  const it3 = await pax.req({ acao: "bc_consultar", consulta: "itinerario", id: R3.rid });
  assert.equal(it3.statusRegistro, "CANCELADO");
  ok("motorista cancelou o trecho assinando; passageiro recebeu 100% de volta sem ação da empresa");

  // ---------- cancelamento TARDIO (< 2h da partida): rede retém 100% e registra na reputação do passageiro
  const em1h = new Date(Date.now() + 3600 * 1000 - 3 * 3600 * 1000); // horário de Bahia (UTC-3) de "daqui a 1h"
  const dataH = `${String(em1h.getUTCDate()).padStart(2, "0")}/${String(em1h.getUTCMonth() + 1).padStart(2, "0")}/${em1h.getUTCFullYear()}`;
  const horaH = `${String(em1h.getUTCHours()).padStart(2, "0")}:${String(em1h.getUTCMinutes()).padStart(2, "0")}`;
  const prepL = await drvA.req({ acao: "cadastrar_trecho", emailMotorista: drvA.email, nome: drvA.nome, origem: "Feira_de_Santana", destino: "Bonfim_da_Feira",
    data: dataH, hora: horaH, capacidade: 2, preco: 8, clientes: [], nomesClientes: [] });
  assert.equal(prepL.status, "TRECHO_AGUARDA_ASSINATURA", JSON.stringify(prepL));
  const rawL = await drvA.assinar((await drvA.params()).contratos.registro, C.registro.encodeFunctionData("registrarTrecho",
    [prepL.empresaId, prepL.idTrecho, prepL.origem, prepL.destino, BigInt(prepL.partidaEpoch), prepL.capacidade, ethers.parseUnits(prepL.precoVJT, 18)]));
  const cL = await drvA.req({ acao: "confirmar_trecho_chain", email: drvA.email, idTrecho: prepL.idTrecho, blockchain: { rawTransaction: rawL } });
  assert.equal(cL.status, "TRECHO_CADASTRADO", JSON.stringify(cL));
  const bL = (await pax.req({ acao: "buscar_trechos_partida", origem: "Feira_de_Santana" })).find((x) => x.trechoIdChain === cL.trechoIdChain);
  const R5 = await reservar([{ idTrecho: bL.id, origem: bL.origem, destino: bL.destino }], [bL.trechoIdChain], 8);
  assert.equal(R5.resp.status, "ITINERARIO_CONFIRMADO", JSON.stringify(R5.resp));
  const antesL = BigInt((await pax.req({ acao: "bc_consultar", consulta: "saldo", endereco: pax.w.address })).saldoWei);
  const rawCL = await pax.assinar((await pax.params()).contratos.escrow, C.escrow.encodeFunctionData("cancelReservation", [R5.rid]));
  const cancL = await pax.req({ acao: "cancelar_carona", emailCliente: pax.email, nomeCliente: pax.nome, idSelecionado: bL.id, reservationId: R5.rid, blockchain: { rawTransaction: rawCL } });
  assert.equal(cancL, "CARONA_CANCELADA");
  const posL = BigInt((await pax.req({ acao: "bc_consultar", consulta: "saldo", endereco: pax.w.address })).saldoWei);
  assert.equal(posL, antesL, "cancelamento tardio nao deve devolver nada");
  const repP = await pax.req({ acao: "bc_consultar", consulta: "reputacao", endereco: pax.w.address });
  assert.equal(repP.cancelamentosTardios, 1);
  assert.equal(repP.registros[0].tipo, "CANCELAMENTO_TARDIO");
  ok("cancelamento a <2h: contrato reteve 100% e o REGISTRO DE REPUTAÇÃO foi criado pela rede contra o passageiro");

  // ---------- conclusão (avança o relógio da rede: só em rede de teste)
  await provider.send("evm_increaseTime", [4 * 86400]); await provider.send("evm_mine", []);
  const cdMark = (i) => C.escrow.encodeFunctionData("markSegmentCompleted", [R1.rid, i]);
  const fraudeM = await intruso.enviar("escrow", cdMark(0));
  assert.ok(recusada(fraudeM), JSON.stringify(fraudeM));
  const saldoA0 = BigInt((await drvA.req({ acao: "bc_consultar", consulta: "saldo", endereco: drvA.w.address })).saldoWei);
  assert.equal(saldoA0, 8n * E18); // só a retenção do cancelamento tardio (8 VJT); nada do itinerário concluído ainda
  ok("quem não é o motorista do trecho não consegue marcar conclusão");
  let m1 = await drvA.enviar("escrow", cdMark(0), { reservationId: R1.rid, pos: "liberar" });
  assert.equal(m1.status, "CONFIRMADA"); assert.equal(m1.pagamentoLiberado, false);
  let m2 = await drvB.enviar("escrow", cdMark(1), { reservationId: R1.rid, pos: "liberar" });
  assert.equal(m2.status, "CONFIRMADA"); assert.equal(m2.pagamentoLiberado, false);
  assert.equal(BigInt((await drvA.req({ acao: "bc_consultar", consulta: "saldo", endereco: drvA.w.address })).saldoWei), 8n * E18);
  const conf = await pax.enviar("escrow", C.escrow.encodeFunctionData("confirmPassengerCompletion", [R1.rid]), { reservationId: R1.rid, pos: "liberar" });
  assert.equal(conf.status, "CONFIRMADA"); assert.equal(conf.pagamentoLiberado, true);
  const sA = BigInt((await drvA.req({ acao: "bc_consultar", consulta: "saldo", endereco: drvA.w.address })).saldoWei);
  const sB = BigInt((await drvB.req({ acao: "bc_consultar", consulta: "saldo", endereco: drvB.w.address })).saldoWei);
  assert.equal(sA, 18n * E18); assert.equal(sB, 20n * E18); // A: 10 do itinerário + 8 retidos no cancelamento tardio
  const it4 = await pax.req({ acao: "bc_consultar", consulta: "itinerario", id: R1.rid });
  assert.equal(it4.statusRegistro, "CONCLUIDO"); assert.equal(it4.escrow.status, "PAGO");
  assert.deepEqual(it4.historico.map((h) => h.tipo), ["ITINERARIO_RESERVADO", "TRECHO_CONCLUIDO", "TRECHO_CONCLUIDO", "ITINERARIO_CONCLUIDO"]);
  ok("pagamento liberado só com todos os trechos + passageiro; A recebeu 10 e B recebeu 20 (empresas distintas)");

  // ---------- reputação
  const bytes = (t) => ethers.id(t);
  const fraudeR = await intruso.enviar("reputacao", C.rep.encodeFunctionData("recordReview", [R1.rid, drvA.w.address, 1, bytes("falso")]));
  assert.ok(recusada(fraudeR), JSON.stringify(fraudeR));
  ok("quem não viajou não consegue avaliar (rede rejeita avaliação falsa)");
  const rvA = await pax.enviar("reputacao", C.rep.encodeFunctionData("recordReview", [R1.rid, drvA.w.address, 5, bytes("otimo")]));
  const rvB = await pax.enviar("reputacao", C.rep.encodeFunctionData("recordReview", [R1.rid, drvB.w.address, 2, bytes("atrasou")]));
  assert.equal(rvA.status, "CONFIRMADA"); assert.equal(rvB.status, "CONFIRMADA");
  const dupl = await pax.enviar("reputacao", C.rep.encodeFunctionData("recordReview", [R1.rid, drvA.w.address, 1, bytes("de novo")]));
  assert.ok(recusada(dupl), JSON.stringify(dupl));
  const rvP = await drvA.enviar("reputacao", C.rep.encodeFunctionData("recordReview", [R1.rid, pax.w.address, 4, ethers.ZeroHash]));
  assert.equal(rvP.status, "CONFIRMADA");
  const dn = await drvB.enviar("reputacao", C.rep.encodeFunctionData("recordIncident", [R1.rid, pax.w.address, 3, bytes("grosseiro")]));
  assert.equal(dn.status, "CONFIRMADA");
  ok("avaliações (nos dois sentidos), duplicidade barrada, denúncia registrada");
  const rA = await intruso.req({ acao: "bc_consultar", consulta: "reputacao", endereco: drvA.w.address });
  assert.equal(rA.avaliacoes, 1); assert.equal(rA.media, 5);
  const rB = await intruso.req({ acao: "bc_consultar", consulta: "reputacao", endereco: drvB.w.address });
  assert.equal(rB.media, 2);
  const rP = await drvA.req({ acao: "bc_consultar", consulta: "reputacao", endereco: pax.w.address });
  assert.equal(rP.denuncias, 1); assert.equal(rP.cancelamentosTardios, 1); assert.equal(rP.avaliacoes, 1);
  assert.equal(rP.registros.length, 5); // 1 tardio + 1 avaliação recebida + 1 denúncia recebida + 2 avaliações que ele emitiu
  ok("reputação é vinculada à carteira e lida igual em qualquer empresa (média 5.00 / 2.00; passageiro: 1 denúncia, 1 cancelamento tardio)");
  // 'migrar para outra empresa' não apaga o passado: o histórico segue a carteira
  const hist = await drvB.req({ acao: "bc_consultar", consulta: "usuario", endereco: drvA.w.address });
  assert.ok(hist.eventos.length >= 3 && hist.eventos.some((e) => e.tipo === "TRECHO_CADASTRADO") && hist.eventos.some((e) => e.tipo === "TRECHO_CONCLUIDO"));
  // busca agora exibe a nota nova
  const bNova = await pax.req({ acao: "buscar_trechos_partida", origem: "Feira_de_Santana" });
  const algumA = bNova.find((x) => x.nomeMotorista === "Alberto");
  if (algumA) { assert.equal(algumA.reputacao.avaliacoes, 1); }
  ok("busca de caronas já mostra a nova nota do motorista");

  console.log(`\nTODOS OS ${passos} CENÁRIOS PONTA A PONTA PASSARAM.`);
}

main().then(() => process.exit(0)).catch((e) => { console.error("\nFALHA:", e.message || e); process.exit(1); });
