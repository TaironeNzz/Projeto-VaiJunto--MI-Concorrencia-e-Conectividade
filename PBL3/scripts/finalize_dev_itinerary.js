
const fs = require("node:fs");
const path = require("node:path");
const { ethers } = require("hardhat");

async function main() {
    const root = path.join(__dirname, "..");

    const chainId = (
        await ethers.provider.getNetwork()
    ).chainId.toString();

    // Arquivos da demonstração
    const deployment = JSON.parse(
        fs.readFileSync(
            path.join(root, "deployments", `${chainId}.json`)
        )
    );

    const passengerData = JSON.parse(
        fs.readFileSync(
            path.join(root, ".dev-passenger.json")
        )
    );

    const driversData = JSON.parse(
        fs.readFileSync(
            path.join(root, ".dev-drivers.json")
        )
    );

    const saved = JSON.parse(
        fs.readFileSync(
            path.join(root, ".dev-reservation.json")
        )
    );

    if (String(saved.chainId) !== chainId) {
        throw new Error("Chain ID da reserva incorreto.");
    }

    // Recuperar carteiras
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

    const drivers = driversData.map((data, i) => {
        const wallet = new ethers.Wallet(
            data.privateKey,
            ethers.provider
        );

        if (
            wallet.address.toLowerCase() !==
            saved.drivers[i].toLowerCase()
        ) {
            throw new Error(
                `Carteira do motorista ${i + 1} incorreta.`
            );
        }

        return wallet;
    });

    // Conectar aos contratos
    const escrow = await ethers.getContractAt(
        "VaiJuntoEscrow",
        deployment.escrow
    );

    const token = await ethers.getContractAt(
        "VaiJuntoToken",
        deployment.token
    );

    const id = saved.reservationId;

    console.log("\n=== CONCLUSÃO DO ITINERÁRIO ===");
    console.log("Reserva:", id);

    let reservation = await escrow.getReservation(id);

    // Status: 0=None, 1=Held, 2=Paid, 3=Cancelled
    let status = Number(reservation.status);

    if (status === 2) {
        console.log("Esta reserva já foi paga.");
        return;
    }

    if (status !== 1) {
        throw new Error(
            `Reserva não está em estado Held. Status: ${status}`
        );
    }

    // Verificar e confirmar cada trecho
    for (let i = 0; i < drivers.length; i++) {

        const segment = await escrow.getSegment(id, i);

        if (
            segment.wallet.toLowerCase() !==
            drivers[i].address.toLowerCase()
        ) {
            throw new Error(
                `Motorista incorreto no trecho ${i}.`
            );
        }

        if (
            BigInt(segment.amount) !==
            BigInt(saved.amounts[i])
        ) {
            throw new Error(
                `Valor incorreto no trecho ${i}.`
            );
        }

        if (!segment.completed) {
            console.log(
                `\nMotorista ${i + 1}: confirmando conclusão...`
            );

            const tx = await escrow
                .connect(drivers[i])
                .markSegmentCompleted(id, i);

            await tx.wait();

            console.log("Trecho confirmado:", i);
        } else {
            console.log(
                `Trecho ${i} já estava confirmado.`
            );
        }
    }

    // Verificar conclusão dos trechos
    reservation = await escrow.getReservation(id);

    if (
        Number(reservation.completedSegments) !==
        Number(reservation.segmentCount)
    ) {
        throw new Error(
            "Nem todos os trechos foram concluídos."
        );
    }

    // Passageiro confirma o itinerário completo
    if (!reservation.passengerConfirmed) {
        console.log(
            "\nPassageiro: confirmando conclusão da viagem..."
        );

        const tx = await escrow
            .connect(passenger)
            .confirmPassengerCompletion(id);

        await tx.wait();

        console.log("Conclusão do passageiro registrada.");
    }

    // Guardar saldos antes da distribuição
    const balancesBefore = [];

    for (const driver of drivers) {
        balancesBefore.push(
            await token.balanceOf(driver.address)
        );
    }

    // Liberar todos os pagamentos
    console.log(
        "\nLiberando pagamentos em uma única transação..."
    );

    const releaseTx = await escrow
        .connect(passenger)
        .releasePayment(id);

    const receipt = await releaseTx.wait();

    console.log("Transação:", receipt.hash);

    // Verificar estado final
    reservation = await escrow.getReservation(id);

    if (Number(reservation.status) !== 2) {
        throw new Error(
            "O estado final da reserva não é Paid."
        );
    }

    // Verificar pagamentos recebidos
    console.log("\n=== PAGAMENTOS ===");

    for (let i = 0; i < drivers.length; i++) {
        const balanceAfter = await token.balanceOf(
            drivers[i].address
        );

        const received =
            balanceAfter - balancesBefore[i];

        const expected = BigInt(saved.amounts[i]);

        if (received !== expected) {
            throw new Error(
                `Pagamento incorreto para motorista ${i + 1}.`
            );
        }

        console.log(
            `Motorista ${i + 1}:`,
            ethers.formatUnits(received, 18),
            "VJT recebidos."
        );
    }

    const escrowBalance = await token.balanceOf(
        deployment.escrow
    );

    console.log(
        "\nSaldo restante no escrow:",
        ethers.formatUnits(escrowBalance, 18),
        "VJT"
    );

    console.log("Estado final: PAID");
    console.log(
        "\nITINERÁRIO CONCLUÍDO E PAGAMENTOS LIBERADOS!"
    );
}

main().catch(error => {
    console.error(
        "\nERRO:",
        error.shortMessage || error.message
    );

    process.exitCode = 1;
});
