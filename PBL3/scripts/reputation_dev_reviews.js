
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

    // Esta é a primeira reserva, que já foi paga.
    const saved = readJson(
        path.join(root, ".dev-reservation.json")
    );

    if (String(saved.chainId) !== chainId) {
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

    const drivers = driversData.map((data, index) => {
        const wallet = new ethers.Wallet(
            data.privateKey,
            ethers.provider
        );

        if (
            wallet.address.toLowerCase() !==
            saved.drivers[index].toLowerCase()
        ) {
            throw new Error(
                `Motorista ${index + 1} não corresponde à reserva.`
            );
        }

        return wallet;
    });

    const escrow = await ethers.getContractAt(
        "VaiJuntoEscrow",
        deployment.escrow
    );

    const reputation = await ethers.getContractAt(
        "VaiJuntoReputation",
        deployment.reputation
    );

    const reservationId = saved.reservationId;

    // Confirmar que o itinerário foi realmente pago.
    const status = await escrow.statusOf(reservationId);

    if (status !== 2n) {
        throw new Error(
            "A avaliação exige uma reserva com status Paid."
        );
    }

    console.log("\n=== AVALIAÇÕES VAIJUNTO ===");
    console.log("Reserva:", reservationId);
    console.log("Passageiro:", passenger.address);

    // Avaliações de demonstração.
    // Cada pessoa avalia outro participante do itinerário.
    const reviews = [
        {
            actor: passenger,
            subject: drivers[0].address,
            score: 5,
            description: "Passageiro avaliando motorista 1"
        },
        {
            actor: passenger,
            subject: drivers[1].address,
            score: 4,
            description: "Passageiro avaliando motorista 2"
        },
        {
            actor: drivers[0],
            subject: passenger.address,
            score: 5,
            description: "Motorista 1 avaliando passageiro"
        },
        {
            actor: drivers[1],
            subject: passenger.address,
            score: 5,
            description: "Motorista 2 avaliando passageiro"
        }
    ];

    for (const review of reviews) {
        const actorAddress = review.actor.address;
        const subjectAddress = review.subject;

        // Evitar avaliações duplicadas.
        const alreadyReviewed = await reputation.hasReviewed(
            reservationId,
            actorAddress,
            subjectAddress
        );

        if (alreadyReviewed) {
            console.log(
                "\nAvaliação já registrada:",
                review.description
            );

            continue;
        }

        // Hash de evidência da avaliação de demonstração.
        const evidenceHash = ethers.keccak256(
            ethers.toUtf8Bytes(
                `VAIJUNTO-DEMO-REVIEW|${reservationId}|${actorAddress}|${subjectAddress}|${review.score}`
            )
        );

        console.log("\nRegistrando:", review.description);
        console.log("Nota:", review.score);

        const tx = await reputation
            .connect(review.actor)
            .recordReview(
                reservationId,
                subjectAddress,
                review.score,
                evidenceHash
            );

        const receipt = await tx.wait();

        console.log("Registro confirmado:", receipt.hash);
    }

    // Consultar histórico dos participantes.
    console.log("\n=== HISTÓRICO DE REPUTAÇÃO ===");

    const participants = [
        passenger.address,
        ...drivers.map(driver => driver.address)
    ];

    for (const address of participants) {
        const ids = await reputation.getUserRecordIds(address);

        console.log("\nUsuário:", address);
        console.log("Quantidade de registros:", ids.length);

        for (const id of ids) {
            const record = await reputation.getRecord(id);

            if (record.recordType === 0n) {
                console.log({
                    id: record.id.toString(),
                    tipo: "Review",
                    autor: record.actor,
                    avaliado: record.subject,
                    nota: record.score.toString(),
                    timestamp: record.timestamp.toString()
                });
            }
        }
    }

    console.log("\nAVALIAÇÕES REGISTRADAS COM SUCESSO!");
}

main().catch(error => {
    console.error(
        "\nERRO:",
        error.shortMessage || error.message || error
    );

    process.exitCode = 1;
});
