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

  // =====================================================================================================
  // PARTE 2 — pagamento à empresa + repasse, saídas de emergência (prazo/disputa) e reputação distinta
  // =====================================================================================================
  async function governar(alvo, dados) {
    await (await gov.connect(o1).submitTransaction(await alvo.getAddress(), 0, dados)).wait();
    const id = (await gov.transactionCount()) - 1n;
    await (await gov.connect(o2).confirmTransaction(id)).wait();
    await (await gov.connect(o2).executeTransaction(id)).wait();
  }
  const E1 = await end(o1), E2 = await end(o2); // carteiras de governança das empresas 1 e 2
  const escrowAddr = await escrow.getAddress();
  const saldo = (x) => token.balanceOf(x);
  await emitir(await end(pax), 1000n * E18);
  await emitir(await end(pax2), 1000n * E18);
  await (await token.connect(pax).approve(escrowAddr, 10n ** 30n)).wait();
  await (await token.connect(pax2).approve(escrowAddr, 10n ** 30n)).wait();

  // ---- 21. empresa recebe; motorista só recebe via repasse registrado na rede
  await esperaRevert(escrow.connect(intruso).definirCarteiraEmpresa(1, E1), "NotGovernance");
  await esperaRevert(escrow.connect(intruso).setExigirEmpresa(true), "NotGovernance");
  await governar(escrow, escrow.interface.encodeFunctionData("definirCarteiraEmpresa", [1, E1]));
  await governar(escrow, escrow.interface.encodeFunctionData("definirCarteiraEmpresa", [2, E2]));
  assert.equal(await escrow.carteiraEmpresa(1), E1);
  ok("carteira das empresas só é registrada pelo multisig do consórcio (2 de 3)");

  const pF = (await agora()) + 3 * 86400;
  await (await registro.connect(drvA).registrarTrecho(1, 60, "Feira", "Salvador", pF, 2, 10n * E18)).wait();
  await (await registro.connect(drvB).registrarTrecho(2, 61, "Salvador", "Ilheus", pF + 600, 2, 20n * E18)).wait();
  const f1 = await registro.calcularTrechoId(1, 60, A), f2 = await registro.calcularTrechoId(2, 61, B);
  const R5 = ethers.id("E1-0500");
  await (await escrow.connect(pax).reserveItinerary(R5, [f1, f2])).wait();
  await avancar(3 * 86400 + 700);
  await (await escrow.connect(drvA).markSegmentCompleted(R5, 0)).wait();
  await (await escrow.connect(drvB).markSegmentCompleted(R5, 1)).wait();
  await (await escrow.connect(pax).confirmPassengerCompletion(R5)).wait();
  const a0 = await saldo(A), b0 = await saldo(B), e10 = await saldo(E1), e20 = await saldo(E2);
  await (await escrow.connect(intruso).releasePayment(R5)).wait();
  assert.equal(await saldo(A), a0); assert.equal(await saldo(B), b0);            // motoristas ainda não receberam
  assert.equal(await saldo(E1), e10 + 10n * E18); assert.equal(await saldo(E2), e20 + 20n * E18); // empresas receberam
  let rp = await escrow.getRepasse(R5, 0);
  assert.equal(rp.recebedor, E1); assert.equal(rp.motorista, A); assert.equal(rp.valorRepassar, 10n * E18); assert.equal(rp.repassadoAoMotorista, false);
  ok("pagamento vai para a carteira da EMPRESA de cada motorista, na mesma transação, e o repasse devido fica registrado");

  await esperaRevert(escrow.repassar(R5, 0), "InsufficientAllowance");            // empresa ainda não autorizou o escrow
  await (await token.connect(o1).approve(escrowAddr, 10n * E18)).wait();
  await (await escrow.connect(intruso).repassar(R5, 0)).wait();                    // qualquer um aciona; a rede executa
  assert.equal(await saldo(A), a0 + 10n * E18); assert.equal(await saldo(E1), e10);
  assert.equal((await escrow.getRepasse(R5, 0)).repassadoAoMotorista, true);
  await esperaRevert(escrow.repassar(R5, 0), "RepasseIndevido");                   // não repassa duas vezes
  await esperaRevert(escrow.repassar(R1, 0), "RepasseIndevido");                   // itinerário pago direto: nada a repassar
  assert.equal((await escrow.getRepasse(R5, 1)).repassadoAoMotorista, false);      // B ainda pendente: auditável
  await (await token.connect(o2).approve(escrowAddr, 20n * E18)).wait();
  await (await escrow.repassar(R5, 1)).wait();
  assert.equal(await saldo(B), b0 + 20n * E18);
  ok("repasse às empresas é executado pela rede, uma única vez por trecho, e o estado pendente/pago é público");

  // ---- 22. empresa não registrada não contorna a intermediação
  await governar(escrow, escrow.interface.encodeFunctionData("setExigirEmpresa", [true]));
  await (await registro.connect(drvA).registrarTrecho(9, 70, "Feira", "Salvador", (await agora()) + 5 * 86400, 2, 10n * E18)).wait();
  const x9 = await registro.calcularTrechoId(9, 70, A);
  await esperaRevert(escrow.connect(pax).reserveItinerary(ethers.id("E1-0600"), [x9]), "EmpresaNaoRegistrada");
  assert.equal((await registro.getTrecho(x9)).reservados, 0n);
  ok("com exigirEmpresa, motorista de empresa não registrada não consegue vender trecho (evita contornar a empresa)");

  // ---- 23. cancelamento tardio: a retenção também vai para a empresa, com repasse devido
  await (await registro.connect(drvA).registrarTrecho(1, 80, "Feira", "Salvador", (await agora()) + 3600, 2, 40n * E18)).wait();
  const g1 = await registro.calcularTrechoId(1, 80, A);
  const R6 = ethers.id("E1-0700");
  await (await escrow.connect(pax2).reserveItinerary(R6, [g1])).wait();
  const e1a = await saldo(E1), a1 = await saldo(A);
  await (await escrow.connect(pax2).cancelReservation(R6)).wait();
  assert.equal(await saldo(E1), e1a + 40n * E18); assert.equal(await saldo(A), a1);
  assert.equal((await escrow.getRepasse(R6, 0)).valorRepassar, 40n * E18);
  ok("cancelamento a <2h: retenção de 100% vai à empresa do motorista e o repasse devido fica registrado");
  await (await token.connect(o1).approve(escrowAddr, 40n * E18)).wait();
  await (await escrow.repassar(R6, 0)).wait();
  assert.equal(await saldo(A), a1 + 40n * E18);

  // ---- 24. motorista ausente: passageiro recupera o valor do trecho não concluído sem depender de ninguém
  const pG = (await agora()) + 3 * 86400;
  await (await registro.connect(drvA).registrarTrecho(1, 90, "Feira", "Humildes", pG, 2, 10n * E18)).wait();
  await (await registro.connect(drvB).registrarTrecho(2, 91, "Humildes", "Salvador", pG + 600, 2, 20n * E18)).wait();
  const h1 = await registro.calcularTrechoId(1, 90, A), h2 = await registro.calcularTrechoId(2, 91, B);
  const R7 = ethers.id("E1-0800");
  await (await escrow.connect(pax).reserveItinerary(R7, [h1, h2])).wait();
  await avancar(3 * 86400 + 700);
  await (await escrow.connect(drvA).markSegmentCompleted(R7, 0)).wait();            // B não aparece
  await esperaRevert(escrow.encerrarPorPrazo(R7), "TooEarly");
  await avancar(72 * 3600 + 10);
  const pb = await saldo(P), e1b = await saldo(E1);
  await (await escrow.connect(intruso).encerrarPorPrazo(R7)).wait();
  assert.equal(await saldo(P), pb + 20n * E18);                                    // devolveu o trecho do B
  assert.equal(await saldo(E1), e1b + 10n * E18);                                  // pagou o trecho concluído do A
  assert.equal(await escrow.statusOf(R7), 4n);
  assert.equal((await registro.getItinerario(R7)).status, 2n);
  await esperaRevert(escrow.releasePayment(R7), "InvalidStatus");
  await esperaRevert(escrow.encerrarPorPrazo(R7), "InvalidStatus");
  ok("motorista ausente: após o prazo, qualquer um encerra; concluído é pago e o trecho não cumprido volta ao passageiro");

  // ---- 25. passageiro silencioso: motoristas não ficam com o valor preso
  const pH = (await agora()) + 3 * 86400;
  await (await registro.connect(drvA).registrarTrecho(1, 95, "Feira", "Salvador", pH, 2, 5n * E18)).wait();
  const i1 = await registro.calcularTrechoId(1, 95, A);
  const R8 = ethers.id("E1-0900");
  await (await escrow.connect(pax).reserveItinerary(R8, [i1])).wait();
  await avancar(3 * 86400 + 100);
  await (await escrow.connect(drvA).markSegmentCompleted(R8, 0)).wait();
  await esperaRevert(escrow.releasePayment(R8), "PassengerNotConfirmed");
  await esperaRevert(escrow.encerrarPorPrazo(R8), "TooEarly");
  await avancar(72 * 3600 + 10);
  const e1c = await saldo(E1);
  await (await escrow.connect(intruso).encerrarPorPrazo(R8)).wait();
  assert.equal(await saldo(E1), e1c + 5n * E18);
  assert.equal(await escrow.statusOf(R8), 2n);                                     // Paid: libera avaliações
  ok("passageiro que não confirma nem contesta no prazo: todos os trechos concluídos são pagos (nada fica preso)");

  // ---- 26. disputa: passageiro contesta, só a governança (multisig) resolve
  const pI = (await agora()) + 3 * 86400;
  await (await registro.connect(drvB).registrarTrecho(2, 96, "Ilheus", "Itabuna", pI, 2, 20n * E18)).wait();
  const j1 = await registro.calcularTrechoId(2, 96, B);
  const R9 = ethers.id("E1-1000");
  await (await escrow.connect(pax).reserveItinerary(R9, [j1])).wait();
  await esperaRevert(escrow.connect(pax).contestar(R9), "TooEarly");
  await avancar(3 * 86400 + 100);
  await (await escrow.connect(drvB).markSegmentCompleted(R9, 0)).wait();
  await esperaRevert(escrow.connect(intruso).contestar(R9), "NotPassenger");
  await (await escrow.connect(pax).contestar(R9)).wait();
  for (const [f, m] of [[() => escrow.connect(pax).confirmPassengerCompletion(R9), "Disputed"],
    [() => escrow.releasePayment(R9), "Disputed"], [() => escrow.encerrarPorPrazo(R9), "Disputed"],
    [() => escrow.connect(pax).cancelReservation(R9), "Disputed"]]) await esperaRevert(f(), m);
  await esperaRevert(escrow.connect(intruso).resolverDisputa(R9, 5000), "NotGovernance");
  const pc = await saldo(P), e2c = await saldo(E2);
  await governar(escrow, escrow.interface.encodeFunctionData("resolverDisputa", [R9, 5000]));
  assert.equal(await saldo(P), pc + 10n * E18); assert.equal(await saldo(E2), e2c + 10n * E18);
  assert.equal(await escrow.statusOf(R9), 4n);
  ok("disputa: contestação trava a liberação; o multisig do consórcio divide o valor (50% / 50%) e o escrow zera");

  // ---- 27. reputação: avaliações repetidas da mesma carteira contam como UM avaliador
  const antesN = (await rep.getSummary(A)).reviews, dist0 = await rep.avaliadoresDistintos(A);
  await (await rep.connect(pax).recordReview(R8, A, 1, ethers.id("segunda nota do mesmo passageiro"))).wait();
  assert.equal((await rep.getSummary(A)).reviews, antesN + 1n);                    // o registro bruto cresce
  assert.equal(await rep.avaliadoresDistintos(A), dist0);                          // mas o avaliador é o mesmo
  assert.equal(await rep.mediaDistintaCents(A), 500n);                             // média distinta fica na 1ª nota (5)
  assert.ok((await rep.averageScoreCents(A)) < 500n);                              // a média bruta caiu com a nota 1
  ok("reputação: nota repetida da mesma carteira entra no histórico bruto, mas conta um único avaliador na média distinta");
  await esperaRevert(rep.connect(pax).recordReview(R7, A, 5, ethers.ZeroHash), "InvalidReservation"); // R7 encerrado parcial não libera avaliação
  ok("itinerário encerrado com trecho não cumprido (Settled) não libera avaliações");

  // ---- conservação final (inclui carteiras das empresas e o escrow)
  assert.equal(await saldo(escrowAddr), 0n);
  const tot2 = await token.totalSupply();
  const soma2 = (await Promise.all([P, await end(pax2), A, B, E1, E2].map((x) => saldo(x)))).reduce((a, b) => a + b, 0n);
  assert.equal(soma2, tot2);
  ok("conservação final: com empresas, repasses, prazos e disputas nenhum VJT foi criado ou perdido");

  const nEv = await registro.totalEventos();
  assert.ok(nEv >= 15n);
  console.log(`\nTODOS OS ${passos} CENÁRIOS PASSARAM (${nEv} eventos no registro).`);
}

main().catch((e) => { console.error("\nFALHA:", e.message || e); process.exit(1); });
