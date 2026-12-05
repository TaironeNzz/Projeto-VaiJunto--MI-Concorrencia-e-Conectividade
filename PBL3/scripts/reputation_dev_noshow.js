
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

    const reservationFile = path.join(
        root,
        ".dev-noshow-reservation.json"
    );

    const passenger = new ethers.Wallet(
        passengerData.privateKey,
        ethers.provider
    );

    const driverData = driversData[0];

    const driver = new ethers.Wallet(
        driverData.privateKey,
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
        driverData.address.toLowerCase()
    ) {
        throw new Error("Carteira do motorista inválida.");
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

    const reputation = await ethers.getContractAt(
        "VaiJuntoReputation",
        deployment.reputation,
        passenger
    );

    // Primeira execução: criar a reserva.
    if (!fs.existsSync(reservationFile)) {
        console.log("\n=== CRIANDO RESERVA NOSHOW ===");

        const amount = ethers.parseUnits("1", 18);

        const balance = await token.balanceOf(
            passenger.address
        );

        if (balance < amount) {
            throw new Error("Saldo insuficiente.");
        }

        const latestBlock = await ethers.provider.getBlock("latest");

        if (!latestBlock) {
            throw new Error("Bloco mais recente indisponível.");
        }

        // Partida prevista para três minutos.
        const departureAt = BigInt(latestBlock.timestamp) + 180n;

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

        // Aprovar créditos.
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

        // Bloquear 1 VJT no escrow.
        const reserveTx = await escrow.reserveItinerary(
            reservationId,
            [driver.address],
            [amount],
            departureAt,
            [signature]
        );

        const receipt = await reserveTx.wait();

        const reservation = await escrow.getReservation(
            reservationId
        );

        if (Number(reservation.status) !== 1) {
            throw new Error("Reserva não ficou em Held.");
        }

        const saved = {
            chainId,
            reservationId,
            passenger: passenger.address,
            driver: driver.address,
            amount: amount.toString(),
            departureAt: departureAt.toString(),
            transactionHash: receipt.hash
        };

        fs.writeFileSync(
            reservationFile,
            JSON.stringify(saved, null, 2) + "\n",
            { mode: 0o600 }
        );

        console.log("Reserva criada!");
        console.log("ID:", reservationId);
        console.log("Motorista:", driver.address);
        console.log("Valor bloqueado: 1 VJT");
        console.log(
            "Partida prevista:",
            new Date(Number(departureAt) * 1000).toISOString()
        );

        console.log("\nAguarde o horário de partida passar.");
        console.log(
            "Depois execute novamente este mesmo script."
        );

        return;
    }

    // Segunda execução: registrar a ausência.
    const saved = readJson(reservationFile);

    if (saved.chainId !== chainId) {
        throw new Error("Reserva pertence a outra rede.");
    }

    const latestBlock = await ethers.provider.getBlock("latest");

    if (!latestBlock) {
        throw new Error("Bloco indisponível.");
    }

    const remaining =
        BigInt(saved.departureAt) -
        BigInt(latestBlock.timestamp);

    if (remaining >= 0n) {
        console.log(
            `Partida ainda não passou. Restam ${remaining} segundos.`
        );
        console.log("Execute novamente depois do horário previsto.");
        return;
    }

    const reservation = await escrow.getReservation(
        saved.reservationId
    );

    if (Number(reservation.status) !== 1) {
        throw new Error("Reserva não está em Held.");
    }

    // Passageiro registra ausência do motorista.
    // Enum: Review=0, NoShow=1, LateCancellation=2, Complaint=3.
    const recordType = 1;

    const alreadyReported =
        await reputation.incidentReported(
            saved.reservationId,
            passenger.address,
            driver.address,
            recordType
        );

    if (alreadyReported) {
        console.log("Ausência já registrada.");
        return;
    }

    // Evidência sintética da demonstração.
    const evidenceHash = ethers.keccak256(
        ethers.toUtf8Bytes(
            `VAIJUNTO-DEMO-NOSHOW|${saved.reservationId}|${passenger.address}|${driver.address}`
        )
    );

    console.log("\n=== REGISTRANDO AUSÊNCIA ===");
    console.log("Reserva:", saved.reservationId);
    console.log("Autor:", passenger.address);
    console.log("Motorista identificado:", driver.address);
    console.log("Tipo: NoShow");

    const tx = await reputation.recordIncident(
        saved.reservationId,
        driver.address,
        recordType,
        evidenceHash
    );

    const receipt = await tx.wait();

    const confirmed =
        await reputation.incidentReported(
            saved.reservationId,
            passenger.address,
            driver.address,
            recordType
        );

    if (!confirmed) {
        throw new Error("Ocorrência não foi confirmada.");
    }

    const ids = await reputation.getUserRecordIds(
        passenger.address
    );

    const record = await reputation.getRecord(
        ids[ids.length - 1]
    );

    saved.status = "NOSHOW_RECORDED";
    saved.incidentTransaction = receipt.hash;
    saved.evidenceHash = evidenceHash;

    fs.writeFileSync(
        reservationFile,
        JSON.stringify(saved, null, 2) + "\n",
        { mode: 0o600 }
    );

    console.log("\n=== OCORRÊNCIA REGISTRADA ===");
    console.log("ID do registro:", record.id.toString());
    console.log("Tipo:", record.recordType.toString());
    console.log("Autor:", record.actor);
    console.log("Identificado:", record.subject);
    console.log("Evidência:", record.evidenceHash);
    console.log("Transação:", receipt.hash);

    console.log("\nNOSHOW REGISTRADO COM SUCESSO!");
}

main().catch(error => {
    console.error(
        "\nERRO:",
        error.shortMessage || error.message || error
    );

    process.exitCode = 1;
});
