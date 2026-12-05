/*
 * Teste de integração dos contratos VAIJUNTO (token, registro de trechos, escrow, reputação).
 * Uso:  RPC_URL=http://127.0.0.1:8545 node contracts-test/registro_escrow_reputacao.test.js
 * Requer uma rede de desenvolvimento com contas pré-fundidas e suporte a evm_increaseTime
 * (Hardhat node). Em Besu, ajuste os tempos (o teste avança o relógio com evm_increaseTime).
 */
const { ethers, implantar, contrato, esperaRevert } = require("./lib");
const assert = require("node:assert/strict");

const RPC = process.env.RPC_URL || "http://127.0.0.1:8545";
const E18 = 10n ** 18n;

// Chaves públicas conhecidas do Hardhat node (NUNCA usar fora de desenvolvimento).
const CHAVES = [
  "0xac0974bec39a17e36ba4a6b4d238ff944bacb478cbed5efcae784d7bf4f2ff80",
  "0x59c6995e998f97a5a0044966f0945389dc9e86dae88c7a8412f4603b6b78690d",
  "0x5de4111afa1a4b94908f83103eb1f1706367c2e68ca870fc3fb9a804cdab365a",
  "0x7c852118294e51e653712a81e05800f419141751be58f605c371e15141b007a6",
  "0x47e179ec197488593b187f80a00eb0da91f1b9d0b13f8733639f19c30a34926a",
  "0x8b3a350cf5c34c9194ca85829a2df0ec3153be0318b5e2d3348e872092edffba",
  "0x92db14e403b83dfe3df233f83dfa3a0d7096f21ca9b0d6d6b8d88b2b4ec1564e",
  "0x4bbbf85ce3377467afe5d46f804f221813b2bb87f24d81f60f1fcdbf7cbf4356",
  "0xdbda1821b80551c9d65939329250298aa3472ba22feea921c0cf5d620ea67b97",
];

let provider;
async function avancar(segundos) {
  await provider.send("evm_increaseTime", [segundos]);
  await provider.send("evm_mine", []);
}
async function agora() { return (await provider.getBlock("latest")).timestamp; }

async function main() {
  provider = new ethers.JsonRpcProvider(RPC, undefined, { cacheTimeout: -1 });
  const [deployer, o1, o2, o3, pax, pax2, drvA, drvB, intruso] =
    CHAVES.map((k) => new ethers.Wallet(k, provider));
  const end = async (s) => s.getAddress();
  let passos = 0;
  const ok = (m) => console.log(`  ✓ ${++passos}. ${m}`);

  console.log("== Implantação ==");
  const gov = await implantar("ConsortiumMultisig", deployer, [await end(o1), await end(o2), await end(o3)], 2);
  const token = await implantar("VaiJuntoToken", deployer, await gov.getAddress(), 1_000_000n * E18);
  const registro = await implantar("VaiJuntoRegistro", deployer);
  // 24h = 100%; 2h-24h = 50%; < 2h = 0%
  const escrow = await implantar("VaiJuntoEscrow", deployer, await token.getAddress(), await registro.getAddress(),
    await gov.getAddress(), 86400, 7200, 5000, 0);
  const rep = await implantar("VaiJuntoReputation", deployer, await escrow.getAddress());
  await (await registro.vincularEscrow(await escrow.getAddress())).wait();
  await esperaRevert(registro.vincularEscrow(await intruso.getAddress()), "SomenteImplantador");
  ok("contratos implantados e escrow vinculado uma única vez ao registro");

  // ---- emissão via multisig (2 de 3)
  async function emitir(dest, valor) {
    const dados = token.interface.encodeFunctionData("mint", [dest, valor]);
    const g1 = gov.connect(o1);
    await (await g1.submitTransaction(await token.getAddress(), 0, dados)).wait();
    const id = (await gov.transactionCount()) - 1n;
    await esperaRevert(gov.connect(o1).executeTransaction(id), "NotEnoughConfirmations");
    await (await gov.connect(o2).confirmTransaction(id)).wait();
    await (await gov.connect(o2).executeTransaction(id)).wait();
  }
  await esperaRevert(token.connect(intruso).mint(await end(intruso), 1n), "NotGovernance");
  await emitir(await end(pax), 1000n * E18);
  await emitir(await end(pax2), 1000n * E18);
  assert.equal(await token.balanceOf(await end(pax)), 1000n * E18);
  ok("emissão de VJT só passa com 2 de 3 assinaturas do consórcio");

  // ---- trechos
  const t0 = await agora();
  const partida = t0 + 3 * 86400; // daqui a 3 dias
  const A = await end(drvA), B = await end(drvB);
  await (await registro.connect(drvA).registrarTrecho(1, 7, "Feira", "Salvador", partida, 1, 10n * E18)).wait();
  await (await registro.connect(drvB).registrarTrecho(2, 9, "Salvador", "Ilheus", partida + 3600, 3, 20n * E18)).wait();
  const idA = await registro.calcularTrechoId(1, 7, A);
  const idB = await registro.calcularTrechoId(2, 9, B);
  const trA = await registro.getTrecho(idA);
  assert.equal(trA.motorista, A); assert.equal(trA.origem, "Feira"); assert.equal(trA.preco, 10n * E18);
  ok("cadastro de trecho grava motorista (msg.sender), preço e horário on-chain");
  await esperaRevert(registro.connect(drvA).registrarTrecho(1, 7, "Feira", "Salvador", partida, 1, 10n * E18), "TrechoJaExiste");
  await esperaRevert(registro.connect(drvA).registrarTrecho(1, 8, "Feira", "Salvador", t0 - 10, 1, 10n * E18), "DadosInvalidos");
  await esperaRevert(registro.connect(drvA).registrarTrecho(1, 8, "", "Salvador", partida, 1, 10n * E18), "DadosInvalidos");
  ok("cadastro duplicado, no passado ou sem origem é rejeitado");
  // Outro motorista com o mesmo (empresa,idLocal) NÃO consegue ocupar o id do primeiro: o id inclui a carteira.
  await (await registro.connect(drvB).registrarTrecho(1, 7, "Qualquer", "Lugar", partida, 1, 1n * E18)).wait();
  assert.notEqual(await registro.calcularTrechoId(1, 7, B), idA);
  ok("id do trecho depende da carteira: não há como 'tomar' o id de outro motorista");
  await esperaRevert(registro.connect(intruso).cancelarTrecho(idA), "NaoEhOMotorista");
  await esperaRevert(registro.connect(intruso).reservarItinerario(ethers.id("x"), await end(intruso), [idA]), "SomenteEscrow");
  await esperaRevert(registro.connect(intruso).concluirItinerario(ethers.id("x")), "SomenteEscrow");
  ok("somente o motorista cancela o trecho; somente o escrow mexe em itinerários");

  // ---- reserva
  const R1 = ethers.id("E1-0001");
  const P = await end(pax);
  await esperaRevert(escrow.connect(pax).reserveItinerary(R1, [idA, idB]), "InsufficientAllowance");
  await (await token.connect(pax).approve(await escrow.getAddress(), 30n * E18)).wait();
  await esperaRevert(escrow.connect(pax).reserveItinerary(R1, [idA, idA]), "ItinerarioInvalido");
  await esperaRevert(escrow.connect(pax).reserveItinerary(R1, [ethers.id("inexistente")]), "TrechoInexistente");
  await esperaRevert(escrow.connect(drvA).reserveItinerary(R1, [idA]), "MotoristaNaoPodeSerPassageiro");
  await (await escrow.connect(pax).reserveItinerary(R1, [idA, idB])).wait();
  assert.equal(await token.balanceOf(P), 970n * E18);
  assert.equal(await token.balanceOf(await escrow.getAddress()), 30n * E18);
  const resv = await escrow.getReservation(R1);
  assert.equal(resv.totalAmount, 30n * E18); assert.equal(resv.status, 1n); assert.equal(resv.departureAt, BigInt(partida));
  ok("reserva bloqueia o total (30 VJT) no escrow; valores vieram do registro, não do passageiro");
  await esperaRevert(escrow.connect(pax).reserveItinerary(R1, [idB]), "InvalidReservation");
  // gasto duplo: mesmos créditos já comprometidos; segundo itinerário reutilizando trecho lotado (capacidade 1)
  await (await token.connect(pax2).approve(await escrow.getAddress(), 1000n * E18)).wait();
  await esperaRevert(escrow.connect(pax2).reserveItinerary(ethers.id("E2-0001"), [idA]), "TrechoLotado");
  ok("trecho com 1 vaga não é vendido duas vezes (nem com créditos próprios suficientes)");
  await esperaRevert(escrow.connect(pax).reserveItinerary(ethers.id("E1-0002"), [idB]), "ReservaDuplicada");
  ok("o mesmo passageiro não reserva duas vezes o mesmo trecho");
  // saldo insuficiente
  await (await token.connect(pax).approve(await escrow.getAddress(), 10000n * E18)).wait();
  
  const reg2 = await agora();
  await (await registro.connect(drvB).registrarTrecho(2, 10, "Ilheus", "Itabuna", reg2 + 5 * 86400, 5, 5000n * E18)).wait();
  await esperaRevert(escrow.connect(pax).reserveItinerary(ethers.id("E1-0003"), [await registro.calcularTrechoId(2, 10, B)]), "InsufficientBalance");
  ok("saldo insuficiente impede a reserva (sem gasto duplo)");

  // ---- conclusão antes da hora, por impostor e correta
  await esperaRevert(escrow.connect(drvA).markSegmentCompleted(R1, 0), "TooEarly");
  await esperaRevert(escrow.connect(pax).confirmPassengerCompletion(R1), "TooEarly");
  await avancar(3 * 86400 + 7200); // passa das duas partidas
  await esperaRevert(escrow.connect(intruso).markSegmentCompleted(R1, 0), "NotDriver");
  await esperaRevert(escrow.connect(drvB).markSegmentCompleted(R1, 0), "NotDriver"); // trecho 0 é do A
  await esperaRevert(escrow.connect(intruso).confirmPassengerCompletion(R1), "NotPassenger");
  await esperaRevert(escrow.releasePayment(R1), "NotAllSegmentsCompleted");
  await (await escrow.connect(drvA).markSegmentCompleted(R1, 0)).wait();
  await esperaRevert(escrow.connect(drvA).markSegmentCompleted(R1, 0), "AlreadyCompleted");
  await esperaRevert(escrow.releasePayment(R1), "NotAllSegmentsCompleted");
  await (await escrow.connect(drvB).markSegmentCompleted(R1, 1)).wait();
  await esperaRevert(escrow.releasePayment(R1), "PassengerNotConfirmed");
  // antes da liberação, nenhum motorista recebeu nada
  assert.equal(await token.balanceOf(A), 0n);
  await (await escrow.connect(pax).confirmPassengerCompletion(R1)).wait();
  await (await escrow.connect(intruso).releasePayment(R1)).wait(); // qualquer um pode acionar
  assert.equal(await token.balanceOf(A), 10n * E18);
  assert.equal(await token.balanceOf(B), 20n * E18);
  assert.equal(await token.balanceOf(await escrow.getAddress()), 0n);
  assert.equal(await escrow.statusOf(R1), 2n);
  ok("pagamento só sai depois de TODOS os trechos + passageiro; todos os motoristas recebem juntos");
  await esperaRevert(escrow.releasePayment(R1), "InvalidStatus");
  const it1 = await registro.getItinerario(R1);
  assert.equal(it1.status, 2n);
  const evs = await registro.eventosDoItinerario(R1);
  const tipos = [];
  for (const e of evs) tipos.push(Number((await registro.getEvento(e)).tipo));
  assert.deepEqual(tipos, [2, 3, 3, 4]);
  ok("registro guarda reserva → trecho concluído ×2 → itinerário concluído (histórico consultável)");

  // ---- reputação
  await esperaRevert(rep.connect(drvA).recordReview(ethers.id("E1-9999"), P, 5, ethers.ZeroHash), "InvalidReservation");
  await esperaRevert(rep.connect(intruso).recordReview(R1, A, 5, ethers.ZeroHash), "NotParticipant");
  await esperaRevert(rep.connect(pax).recordReview(R1, A, 6, ethers.ZeroHash), "InvalidScore");
  await esperaRevert(rep.connect(pax).recordReview(R1, await end(pax2), 5, ethers.ZeroHash), "InvalidSubject");
  await esperaRevert(rep.connect(drvA).recordReview(R1, B, 5, ethers.ZeroHash), "InvalidSubject"); // motorista x motorista
  await (await rep.connect(pax).recordReview(R1, A, 5, ethers.id("otimo"))).wait();
  await (await rep.connect(pax).recordReview(R1, B, 2, ethers.id("atrasou"))).wait();
  await (await rep.connect(drvA).recordReview(R1, P, 4, ethers.ZeroHash)).wait();
  await esperaRevert(rep.connect(pax).recordReview(R1, A, 1, ethers.ZeroHash), "DuplicateRecord");
  const sA = await rep.getSummary(A);
  assert.equal(sA.reviews, 1n); assert.equal(sA.scoreSum, 5n);
  assert.equal(await rep.averageScoreCents(B), 200n);
  ok("avaliação só por participante de itinerário PAGO, sem duplicidade e sem se passar por outro");
  await (await rep.connect(drvB).recordIncident(R1, P, 3, ethers.id("grosseiro"))).wait(); // Complaint
  await (await rep.connect(pax).recordIncident(R1, B, 1, ethers.id("nao apareceu"))).wait(); // NoShow
  await esperaRevert(rep.connect(pax).recordIncident(R1, B, 1, ethers.id("de novo")), "DuplicateRecord");
  await esperaRevert(rep.connect(pax).recordIncident(R1, B, 0, ethers.ZeroHash), "InvalidRecordType");
  await esperaRevert(rep.connect(pax).recordIncident(R1, B, 2, ethers.ZeroHash), "InvalidRecordType"); // tardio não é manual
  await esperaRevert(rep.connect(intruso).recordIncident(R1, A, 3, ethers.ZeroHash), "NotParticipant");
  const sB = await rep.getSummary(B);
  assert.equal(sB.noShows, 1n); assert.equal((await rep.getSummary(P)).complaints, 1n);
  ok("denúncia e ausência registradas on-chain; cancelamento tardio não pode ser lançado à mão");

  // ---- cancelamento pelo passageiro: tardio x antecipado
  const tC = await agora();
  const pC = tC + 3600; // daqui a 1h: política => 0% de reembolso
  await (await registro.connect(drvA).registrarTrecho(1, 20, "Feira", "Salvador", pC, 2, 40n * E18)).wait();
  await (await registro.connect(drvB).registrarTrecho(2, 21, "Salvador", "Ilheus", pC + 600, 2, 60n * E18)).wait();
  const c1 = await registro.calcularTrechoId(1, 20, A), c2 = await registro.calcularTrechoId(2, 21, B);
  const R2 = ethers.id("E1-0100");
  await (await escrow.connect(pax).reserveItinerary(R2, [c1, c2])).wait();
  const antes = await token.balanceOf(P);
  await esperaRevert(escrow.connect(intruso).cancelReservation(R2), "NotPassenger");
  await (await escrow.connect(pax).cancelReservation(R2)).wait();
  assert.equal(await token.balanceOf(P), antes); // 0% devolvido
  assert.equal(await token.balanceOf(A), 10n * E18 + 40n * E18); // retenção pro-rata (40/100 de 100)
  assert.equal(await token.balanceOf(B), 20n * E18 + 60n * E18);
  assert.equal((await registro.getTrecho(c1)).reservados, 0n);
  ok("cancelamento a <2h: regra aplicada pelo contrato (0% devolvido; retenção dividida entre os motoristas)");
  await (await rep.connect(intruso).registrarCancelamentoTardio(R2)).wait();
  assert.equal((await rep.getSummary(P)).lateCancellations, 1n);
  await esperaRevert(rep.registrarCancelamentoTardio(R2), "DuplicateRecord");
  ok("cancelamento tardio vira registro público de reputação, acionável por qualquer um (inclusive empresas)");
  assert.equal((await registro.getItinerario(R2)).status, 3n);

  const pD = (await agora()) + 3 * 86400;
  await (await registro.connect(drvA).registrarTrecho(1, 30, "Feira", "Salvador", pD, 2, 10n * E18)).wait();
  const d1 = await registro.calcularTrechoId(1, 30, A);
  const R3 = ethers.id("E1-0200");
  await (await escrow.connect(pax).reserveItinerary(R3, [d1])).wait();
  const b3 = await token.balanceOf(P);
  await (await escrow.connect(pax).cancelReservation(R3)).wait();
  assert.equal(await token.balanceOf(P), b3 + 10n * E18);
  await esperaRevert(rep.registrarCancelamentoTardio(R3), "NotLateCancellation");
  ok("cancelamento com >24h devolve 100% e não gera registro de cancelamento tardio");

  // ---- motorista cancela trecho com reservas: reembolso integral pela rede
  const pE = (await agora()) + 3600;
  await (await registro.connect(drvB).registrarTrecho(2, 40, "Ilheus", "Itabuna", pE, 3, 25n * E18)).wait();
  const e1 = await registro.calcularTrechoId(2, 40, B);
  const R4 = ethers.id("E1-0300");
  await (await escrow.connect(pax2).reserveItinerary(R4, [e1])).wait();
  await esperaRevert(escrow.cancelarPorTrechoCancelado(R4), "NoCancelledSegment");
  const b4 = await token.balanceOf(await end(pax2));
  await (await registro.connect(drvB).cancelarTrecho(e1)).wait();
  await esperaRevert(registro.connect(drvB).cancelarTrecho(e1), "TrechoNaoAtivo");
  await esperaRevert(escrow.connect(pax).reserveItinerary(ethers.id("E1-0301"), [e1]), "TrechoNaoAtivo");
  await (await escrow.connect(intruso).cancelarPorTrechoCancelado(R4)).wait();
  assert.equal(await token.balanceOf(await end(pax2)), b4 + 25n * E18);
  await (await rep.registrarCancelamentoTardio(R4)).wait();
  assert.equal((await rep.getSummary(B)).lateCancellations, 1n);
  ok("motorista cancela trecho: passageiro reembolsado 100%, cancelamento tardio registrado contra o MOTORISTA");
  const evTrecho = await registro.eventosDoTrecho(e1);
  const tiposT = []; for (const e of evTrecho) tiposT.push(Number((await registro.getEvento(e)).tipo));
  assert.deepEqual(tiposT, [0, 1]);
  ok("histórico do trecho mostra cadastro → cancelamento");

  // ---- invariantes: tokens do escrow == soma das reservas em aberto; supply constante
  assert.equal(await token.balanceOf(await escrow.getAddress()), 0n);
  const tot = await token.totalSupply();
  const soma = (await Promise.all([P, await end(pax2), A, B].map((x) => token.balanceOf(x)))).reduce((a, b) => a + b, 0n);
  assert.equal(soma, tot);
  ok("conservação: nenhum VJT foi criado/perdido (soma dos saldos == oferta emitida)");
  const nEv = await registro.totalEventos();
  assert.ok(nEv >= 15n);
  console.log(`\nTODOS OS ${passos} CENÁRIOS PASSARAM (${nEv} eventos no registro).`);
}

main().catch((e) => { console.error("\nFALHA:", e.message || e); process.exit(1); });
