
const fs = require("node:fs");
const path = require("node:path");
const { ethers } = require("hardhat");

async function main() {
    const root = path.join(__dirname, "..");
    const chainId = (await ethers.provider.getNetwork()).chainId;

    const readJson = file =>
        JSON.parse(fs.readFileSync(file, "utf8"));

    const deployment = readJson(
        path.join(root, "deployments", `${chainId}.json`)
    );

    const passengerData = readJson(
        path.join(root, ".dev-passenger.json")
    );

    const saved = readJson(
        path.join(root, ".dev-cancellation-reservation.json")
    );

    if (String(saved.chainId) !== String(chainId)) {
        throw new Error("A reserva pertence a outra rede.");
    }

    const passenger = new ethers.Wallet(
        passengerData.privateKey,
        ethers.provider
    );

    if (
        passenger.address.toLowerCase() !==
        saved.passenger.toLowerCase()
    ) {
        throw new Error("Carteira do passageiro incorreta.");
    }

    const escrow = await ethers.getContractAt(
        "VaiJuntoEscrow",
        deployment.escrow,
        passenger
    );

    const token = await ethers.getContractAt(
        "VaiJuntoToken",
        deployment.token,
        passenger
    );

    const id = saved.reservationId;

    let reservation = await escrow.getReservation(id);

    if (Number(reservation.status) === 3) {
        console.log("Reserva já cancelada. Nenhuma transação enviada.");
        return;
    }

    if (Number(reservation.status) !== 1) {
        throw new Error("A reserva não está no estado Held.");
    }

    if (
        reservation.passenger.toLowerCase() !==
        passenger.address.toLowerCase()
    ) {
        throw new Error("A reserva pertence a outro passageiro.");
    }

    const latestBlock = await ethers.provider.getBlock("latest");

    if (!latestBlock) {
        throw new Error("Não foi possível consultar o bloco.");
    }

    const remaining =
        BigInt(reservation.departureAt) -
        BigInt(latestBlock.timestamp);

    const fullWindow =
        await escrow.fullRefundBeforeSeconds();

    const partialWindow =
        await escrow.partialRefundBeforeSeconds();

    const partialBps =
        await escrow.partialRefundBps();

    const lateBps =
        await escrow.lateRefundBps();

    let expectedRefundBps;

    if (remaining >= fullWindow) {
        expectedRefundBps = 10000n;
    } else if (remaining >= partialWindow) {
        expectedRefundBps = partialBps;
    } else {
        expectedRefundBps = lateBps;
    }

    if (expectedRefundBps !== 5000n) {
        throw new Error(
            `Reembolso previsto: ${expectedRefundBps} bps. ` +
            "Esperado: 5000 bps. Cancelamento não executado."
        );
    }

    const amounts = saved.amounts.map(BigInt);

    const total = amounts.reduce(
        (sum, amount) => sum + amount,
        0n
    );

    const expectedRefund =
        total * expectedRefundBps / 10000n;

    const retained = total - expectedRefund;

    const driverWallets = saved.drivers;

    // Confirmar dados de cada trecho.
    for (let i = 0; i < driverWallets.length; i++) {
        const segment = await escrow.getSegment(id, i);

        if (
            segment.wallet.toLowerCase() !==
            driverWallets[i].toLowerCase()
        ) {
            throw new Error(`Motorista incorreto no trecho ${i}.`);
        }

        if (BigInt(segment.amount) !== amounts[i]) {
            throw new Error(`Valor incorreto no trecho ${i}.`);
        }
    }

    const passengerBefore = await token.balanceOf(
        passenger.address
    );

    const escrowBefore = await token.balanceOf(
        deployment.escrow
    );

    const driversBefore = [];

    for (const address of driverWallets) {
        driversBefore.push(
            await token.balanceOf(address)
        );
    }

    console.log("\n=== CANCELAMENTO DE RESERVA ===");
    console.log("Reserva:", id);
    console.log("Tempo até a partida:", remaining.toString(), "segundos");
    console.log("Reembolso previsto: 50%");
    console.log("Total:", ethers.formatUnits(total, 18), "VJT");
    console.log("Devolução:", ethers.formatUnits(expectedRefund, 18), "VJT");
    console.log("Retenção:", ethers.formatUnits(retained, 18), "VJT");

    // Cancelamento solicitado pelo passageiro.
    const cancelTx = await escrow.cancelReservation(id);
    const receipt = await cancelTx.wait();

    reservation = await escrow.getReservation(id);

    if (Number(reservation.status) !== 3) {
        throw new Error("Reserva não ficou no estado Cancelled.");
    }

    if (BigInt(reservation.refundBps) !== expectedRefundBps) {
        throw new Error("Percentual de reembolso inesperado.");
    }

    const passengerAfter = await token.balanceOf(
        passenger.address
    );

    const escrowAfter = await token.balanceOf(
        deployment.escrow
    );

    const passengerRefund =
        passengerAfter - passengerBefore;

    if (passengerRefund !== expectedRefund) {
        throw new Error("Reembolso do passageiro incorreto.");
    }

    // Validar distribuição proporcional aos motoristas.
    let distributed = 0n;
    const driverResults = [];

    for (let i = 0; i < driverWallets.length; i++) {
        const expectedShare =
            i + 1 === driverWallets.length
                ? retained - distributed
                : retained * amounts[i] / total;

        distributed += expectedShare;

        const after = await token.balanceOf(
            driverWallets[i]
        );

        const received = after - driversBefore[i];

        if (received !== expectedShare) {
            throw new Error(
                `Pagamento incorreto para motorista ${i + 1}.`
            );
        }

        driverResults.push(received);
    }

    // Verificar que o escrow liberou todo o valor desta reserva.
    if (escrowBefore - escrowAfter !== total) {
        throw new Error("Variação incorreta no saldo do escrow.");
    }

    // Registrar o resultado localmente.
    saved.cancellationTransaction = receipt.hash;
    saved.refundBps = expectedRefundBps.toString();
    saved.status = "CANCELLED";

    fs.writeFileSync(
        path.join(root, ".dev-cancellation-reservation.json"),
        JSON.stringify(saved, null, 2) + "\n",
        { mode: 0o600 }
    );

    console.log("\n=== RESULTADO DO CANCELAMENTO ===");
    console.log("Transação:", receipt.hash);

    console.log(
        "Passageiro recebeu:",
        ethers.formatUnits(passengerRefund, 18),
        "VJT"
    );

    for (let i = 0; i < driverResults.length; i++) {
        console.log(
            `Motorista ${i + 1} recebeu:`,
            ethers.formatUnits(driverResults[i], 18),
            "VJT"
        );
    }

    console.log(
        "Saldo restante no escrow:",
        ethers.formatUnits(escrowAfter, 18),
        "VJT"
    );

    console.log("Estado final: CANCELLED");
    console.log("\nCANCELAMENTO VALIDADO COM SUCESSO!");
}

main().catch(error => {
    console.error(
        "\nERRO:",
        error.shortMessage || error.message || error
    );

    process.exitCode = 1;
});
