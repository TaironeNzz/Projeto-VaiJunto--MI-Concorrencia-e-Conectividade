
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

    const saved = readJson(
        path.join(root, ".dev-reservation.json")
    );

    const passenger = new ethers.Wallet(
        passengerData.privateKey,
        ethers.provider
    );

    const driver = new ethers.Wallet(
        driversData[0].privateKey,
        ethers.provider
    );

    if (
        passenger.address.toLowerCase() !==
        saved.passenger.toLowerCase()
    ) {
        throw new Error("Passageiro não corresponde à reserva.");
    }

    if (
        driver.address.toLowerCase() !==
        saved.drivers[0].toLowerCase()
    ) {
        throw new Error("Motorista não corresponde à reserva.");
    }

    const escrow = await ethers.getContractAt(
        "VaiJuntoEscrow",
        deployment.escrow
    );

    const reputation = await ethers.getContractAt(
        "VaiJuntoReputation",
        deployment.reputation
    );

    const reservationId = saved.reservationId;

    // A viagem precisa estar efetivamente paga.
    const status = await escrow.statusOf(reservationId);

    if (status !== 2n) {
        throw new Error("A viagem não está no estado Paid.");
    }

    // Passageiro registra uma denúncia contra o motorista 1.
    const actor = passenger;
    const subject = driver.address;

    // Enum: Review=0, NoShow=1, LateCancellation=2, Complaint=3.
    const recordType = 3;

    const alreadyReported =
        await reputation.incidentReported(
            reservationId,
            actor.address,
            subject,
            recordType
        );

    if (alreadyReported) {
        console.log("Essa denúncia já foi registrada.");
        return;
    }

    // Hash sintético para demonstração.
    // Não representa uma evidência real.
    const evidenceHash = ethers.keccak256(
        ethers.toUtf8Bytes(
            `VAIJUNTO-DEMO-COMPLAINT|${reservationId}|${actor.address}|${subject}`
        )
    );

    console.log("\n=== DENÚNCIA VAIJUNTO ===");
    console.log("Reserva:", reservationId);
    console.log("Autor:", actor.address);
    console.log("Denunciado:", subject);
    console.log("Tipo: Complaint");
    console.log("Hash de evidência:", evidenceHash);

    const tx = await reputation
        .connect(actor)
        .recordIncident(
            reservationId,
            subject,
            recordType,
            evidenceHash
        );

    const receipt = await tx.wait();

    console.log("Transação confirmada:", receipt.hash);

    // Confirmar que a ocorrência foi registrada.
    const confirmed =
        await reputation.incidentReported(
            reservationId,
            actor.address,
            subject,
            recordType
        );

    if (!confirmed) {
        throw new Error("Denúncia não foi encontrada.");
    }

    // Consultar histórico do passageiro.
    const ids = await reputation.getUserRecordIds(
        actor.address
    );

    console.log("\n=== HISTÓRICO ATUALIZADO ===");

    for (const id of ids) {
        const record = await reputation.getRecord(id);

        if (
            record.reservationId.toLowerCase() ===
            reservationId.toLowerCase()
        ) {
            console.log({
                id: record.id.toString(),
                tipo: record.recordType.toString(),
                autor: record.actor,
                avaliado: record.subject,
                evidencia: record.evidenceHash,
                timestamp: record.timestamp.toString()
            });
        }
    }

    console.log("\nDENÚNCIA REGISTRADA COM SUCESSO!");
}

main().catch(error => {
    console.error(
        "\nERRO:",
        error.shortMessage || error.message || error
    );

    process.exitCode = 1;
});
