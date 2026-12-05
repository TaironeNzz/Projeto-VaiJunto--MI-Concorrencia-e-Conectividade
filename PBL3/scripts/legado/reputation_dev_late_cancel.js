
const fs = require("node:fs");
const path = require("node:path");
const { ethers } = require("hardhat");

async function main() {
    const root = path.join(__dirname, "..");

    const chainId = (
        await ethers.provider.getNetwork()
    ).chainId.toString();

    const readJson = file =>
        JSON.parse(fs.readFileSync(file, "utf8"));

    const deployment = readJson(
        path.join(root, "deployments", `${chainId}.json`)
    );

    const passengerData = readJson(
        path.join(root, ".dev-passenger.json")
    );

    const driversData = readJson(
        path.join(root, ".dev-drivers.json")
    );

    const savedFile = path.join(
        root,
        ".dev-late-cancellation.json"
    );

    if (driversData.length < 2) {
        throw new Error("Duas carteiras de motoristas são esperadas.");
    }

    const passenger = new ethers.Wallet(
        passengerData.privateKey,
        ethers.provider
    );

    // Utilizamos o motorista 2 nesta demonstração.
    const driver = new ethers.Wallet(
        driversData[1].privateKey,
        ethers.provider
    );

    if (
        passenger.address.toLowerCase() !==
        passengerData.address.toLowerCase()
    ) {
        throw new Error("Carteira do passageiro inválida.");
    }

    if (
        driver.address.toLowerCase() !==
        driversData[1].address.toLowerCase()
    ) {
        throw new Error("Carteira do motorista inválida.");
    }

    const token = await ethers.getContractAt(
        "VaiJuntoToken",
        deployment.token,
        passenger
    );

    const escrow = await ethers.getContractAt(
        "VaiJuntoEscrow",
        deployment.escrow,
        passenger
    );

    const reputation = await ethers.getContractAt(
        "VaiJuntoReputation",
        deployment.reputation,
        driver
    );

    const amount = ethers.parseUnits("1", 18);

    let saved;

    // =====================================
    // ETAPA 1: CRIAR RESERVA
    // =====================================

    if (!fs.existsSync(savedFile)) {
        console.log("\n=== CRIANDO RESERVA ===");

        const balance = await token.balanceOf(
            passenger.address
        );

        if (balance < amount) {
            throw new Error("Passageiro não possui 1 VJT.");
        }

        const latestBlock = await ethers.provider.getBlock("latest");

        if (!latestBlock) {
            throw new Error("Bloco indisponível.");
        }

        // Partida em uma hora.
        const departureAt =
            BigInt(latestBlock.timestamp) + 3600n;

        const reservationId = ethers.hexlify(
            ethers.randomBytes(32)
        );

        const domain = {
            name: "VAIJUNTOEscrow",
            version: "1",
            chainId: BigInt(chainId),
            verifyingContract: deployment.escrow
        };

        const types = {
            DriverAcceptance: [
                { name: "reservationId", type: "bytes32" },
                { name: "passenger", type: "address" },
                { name: "driver", type: "address" },
                { name: "amount", type: "uint256" },
                { name: "departureAt", type: "uint64" }
            ]
        };

        const signature = await driver.signTypedData(
            domain,
            types,
            {
                reservationId,
                passenger: passenger.address,
                driver: driver.address,
                amount,
                departureAt
            }
        );

        const allowance = await token.allowance(
            passenger.address,
            deployment.escrow
        );

        if (allowance < amount) {
            const approveTx = await token.approve(
                deployment.escrow,
                amount
            );

            await approveTx.wait();
        }

        const reserveTx = await escrow.reserveItinerary(
            reservationId,
            [driver.address],
            [amount],
            departureAt,
            [signature]
        );

        const reserveReceipt = await reserveTx.wait();

        const reservation = await escrow.getReservation(
            reservationId
        );

        if (Number(reservation.status) !== 1) {
            throw new Error("Reserva não está em Held.");
        }

        // Salvar os saldos anteriores ao cancelamento.
        const passengerBefore = await token.balanceOf(
            passenger.address
        );

        const driverBefore = await token.balanceOf(
            driver.address
        );

        saved = {
            chainId,
            reservationId,
            passenger: passenger.address,
            driver: driver.address,
            amount: amount.toString(),
            departureAt: departureAt.toString(),
            reserveTransaction: reserveReceipt.hash,
            passengerBefore: passengerBefore.toString(),
            driverBefore: driverBefore.toString(),
            cancellationTransaction: null
        };

        fs.writeFileSync(
            savedFile,
            JSON.stringify(saved, null, 2) + "\n",
            { mode: 0o600 }
        );

        console.log("Reserva criada!");
        console.log("ID:", reservationId);
        console.log("Valor bloqueado: 1 VJT");
        console.log("Motorista:", driver.address);
        console.log("Partida prevista em uma hora.");
    } else {
        saved = readJson(savedFile);

        console.log("\nReserva anterior recuperada.");
        console.log("ID:", saved.reservationId);
    }

    // =====================================
    // ETAPA 2: CANCELAR
    // =====================================

    if (saved.chainId !== chainId) {
        throw new Error("Reserva pertence a outra rede.");
    }

    const reservation = await escrow.getReservation(
        saved.reservationId
    );

    if (
        reservation.passenger.toLowerCase() !==
        passenger.address.toLowerCase()
    ) {
        throw new Error("Passageiro incorreto.");
    }

    if (reservation.status === 1n) {
        const latestBlock = await ethers.provider.getBlock("latest");

        const remaining =
            BigInt(saved.departureAt) -
            BigInt(latestBlock.timestamp);

        const partialWindow =
            await escrow.partialRefundBeforeSeconds();

        if (remaining <= 0n || remaining >= partialWindow) {
            throw new Error(
                "A reserva não está dentro da janela de cancelamento tardio."
            );
        }

        console.log("\n=== CANCELAMENTO TARDIO ===");
        console.log("Tempo até a partida:", remaining.toString(), "segundos");

        const cancelTx = await escrow.cancelReservation(
            saved.reservationId
        );

        const receipt = await cancelTx.wait();

        saved.cancellationTransaction = receipt.hash;

        fs.writeFileSync(
            savedFile,
            JSON.stringify(saved, null, 2) + "\n",
            { mode: 0o600 }
        );

        console.log("Cancelamento confirmado:", receipt.hash);
    }

    const finalReservation = await escrow.getReservation(
        saved.reservationId
    );

    if (finalReservation.status !== 3n) {
        throw new Error("Reserva não está Cancelled.");
    }

    const lateRefundBps = await escrow.lateRefundBps();

    const expectedRefund =
        BigInt(saved.amount) * lateRefundBps / 10000n;

    const expectedRetained =
        BigInt(saved.amount) - expectedRefund;

    if (BigInt(finalReservation.refundBps) !== lateRefundBps) {
        throw new Error("Percentual de reembolso inesperado.");
    }

    const passengerAfter = await token.balanceOf(
        passenger.address
    );

    const driverAfter = await token.balanceOf(
        driver.address
    );

    const passengerReceived =
        passengerAfter - BigInt(saved.passengerBefore);

    const driverReceived =
        driverAfter - BigInt(saved.driverBefore);

    if (passengerReceived !== expectedRefund) {
        throw new Error("Reembolso do passageiro incorreto.");
    }

    if (driverReceived !== expectedRetained) {
        throw new Error("Retenção recebida pelo motorista incorreta.");
    }

    console.log("\n=== RESULTADO FINANCEIRO ===");

    console.log(
        "Passageiro recebeu:",
        ethers.formatUnits(passengerReceived, 18),
        "VJT"
    );

    console.log(
        "Motorista recebeu:",
        ethers.formatUnits(driverReceived, 18),
        "VJT"
    );

    // =====================================
    // ETAPA 3: REGISTRAR OCORRÊNCIA
    // =====================================

    console.log("\n=== REGISTRO DE REPUTAÇÃO ===");

    // Enum: Review=0, NoShow=1,
    // LateCancellation=2, Complaint=3.
    const recordType = 2;

    const alreadyReported =
        await reputation.incidentReported(
            saved.reservationId,
            driver.address,
            passenger.address,
            recordType
        );

    if (!alreadyReported) {
        const evidenceHash = ethers.keccak256(
            ethers.toUtf8Bytes(
                `VAIJUNTO-DEMO-LATE-CANCELLATION|${saved.reservationId}|${driver.address}|${passenger.address}`
            )
        );

        const incidentTx = await reputation.recordIncident(
            saved.reservationId,
            passenger.address,
            recordType,
            evidenceHash
        );

        const incidentReceipt = await incidentTx.wait();

        console.log(
            "Ocorrência registrada:",
            incidentReceipt.hash
        );

        saved.incidentTransaction = incidentReceipt.hash;
        saved.evidenceHash = evidenceHash;

        fs.writeFileSync(
            savedFile,
            JSON.stringify(saved, null, 2) + "\n",
            { mode: 0o600 }
        );
    } else {
        console.log("Ocorrência já estava registrada.");
    }

    const confirmed =
        await reputation.incidentReported(
            saved.reservationId,
            driver.address,
            passenger.address,
            recordType
        );

    if (!confirmed) {
        throw new Error("Ocorrência não foi confirmada.");
    }

    console.log("\n=== RESULTADO FINAL ===");
    console.log("Tipo: LateCancellation");
    console.log("Autor:", driver.address);
    console.log("Responsável pelo cancelamento:", passenger.address);
    console.log("Reembolso:", lateRefundBps.toString(), "bps");
    console.log("Estado: CANCELLED");

    console.log("\nCANCELAMENTO TARDIO REGISTRADO COM SUCESSO!");
}

main().catch(error => {
    console.error(
        "\nERRO:",
        error.shortMessage || error.message || error
    );

    process.exitCode = 1;
});
