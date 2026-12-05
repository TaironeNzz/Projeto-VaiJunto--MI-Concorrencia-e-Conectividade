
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

    const driversData = readJson(
        path.join(root, ".dev-drivers.json")
    );

    const reservationFile = path.join(
        root,
        ".dev-cancellation-reservation.json"
    );

    if (fs.existsSync(reservationFile)) {
        throw new Error(
            "Já existe uma reserva de cancelamento. " +
            "Confira seu estado antes de criar outra."
        );
    }

    if (!Array.isArray(driversData) || driversData.length !== 2) {
        throw new Error("São esperados dois motoristas.");
    }

    const [deployer] = await ethers.getSigners();

    if (!deployer) {
        throw new Error("DEPLOYER_PRIVATE_KEY indisponível.");
    }

    const passenger = new ethers.Wallet(
        passengerData.privateKey,
        ethers.provider
    );

    if (
        passenger.address.toLowerCase() !==
        passengerData.address.toLowerCase()
    ) {
        throw new Error("Carteira do passageiro inválida.");
    }

    const drivers = driversData.map((data, index) => {
        const wallet = new ethers.Wallet(
            data.privateKey,
            ethers.provider
        );

        if (
            wallet.address.toLowerCase() !==
            data.address.toLowerCase()
        ) {
            throw new Error(
                `Chave inválida para o motorista ${index + 1}.`
            );
        }

        return wallet;
    });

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

    const amounts = [
        ethers.parseUnits("30", 18),
        ethers.parseUnits("40", 18)
    ];

    const total = amounts.reduce(
        (sum, amount) => sum + amount,
        0n
    );

    const passengerBalance = await token.balanceOf(
        passenger.address
    );

    if (passengerBalance < total) {
        throw new Error("Saldo insuficiente para reservar 70 VJT.");
    }

    const latestBlock = await ethers.provider.getBlock("latest");

    if (!latestBlock) {
        throw new Error("Não foi possível consultar o último bloco.");
    }

    // Partida prevista para daqui a 12 horas.
    const departureAt =
        BigInt(latestBlock.timestamp) + 12n * 60n * 60n;

    const fullWindow = await escrow.fullRefundBeforeSeconds();
    const partialWindow = await escrow.partialRefundBeforeSeconds();

    const remaining =
        departureAt - BigInt(latestBlock.timestamp);

    if (!(remaining < fullWindow && remaining >= partialWindow)) {
        throw new Error(
            "O horário escolhido não corresponde à faixa de reembolso parcial."
        );
    }

    const reservationId = ethers.hexlify(
        ethers.randomBytes(32)
    );

    // Domínio EIP-712 do contrato.
    const domain = {
        name: "VAIJUNTOEscrow",
        version: "1",
        chainId,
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

    // Cada motorista aceita seu respectivo trecho.
    const driverApprovals = [];

    for (let i = 0; i < drivers.length; i++) {
        const signature = await drivers[i].signTypedData(
            domain,
            types,
            {
                reservationId,
                passenger: passenger.address,
                driver: drivers[i].address,
                amount: amounts[i],
                departureAt
            }
        );

        driverApprovals.push(signature);
    }

    console.log("\n=== RESERVA PARA TESTE DE CANCELAMENTO ===");
    console.log("Passageiro:", passenger.address);
    console.log("Motorista 1: 30 VJT");
    console.log("Motorista 2: 40 VJT");
    console.log("Partida em aproximadamente 12 horas.");

    // Aprovar o escrow para utilizar os créditos.
    const currentAllowance = await token.allowance(
        passenger.address,
        deployment.escrow
    );

    if (currentAllowance !== total) {
        const approveTx = await token.approve(
            deployment.escrow,
            total
        );

        await approveTx.wait();

        console.log("Aprovação de 70 VJT concedida ao escrow.");
    }

    // Criar a reserva.
    const reserveTx = await escrow.reserveItinerary(
        reservationId,
        drivers.map(driver => driver.address),
        amounts,
        departureAt,
        driverApprovals
    );

    const receipt = await reserveTx.wait();

    const reservation = await escrow.getReservation(
        reservationId
    );

    if (Number(reservation.status) !== 1) {
        throw new Error("A reserva não ficou no estado Held.");
    }

    const passengerAfter = await token.balanceOf(
        passenger.address
    );

    const escrowAfter = await token.balanceOf(
        deployment.escrow
    );

    if (passengerBalance - passengerAfter !== total) {
        throw new Error("Débito do passageiro incorreto.");
    }

    if (escrowAfter < total) {
        throw new Error("Créditos não encontrados no escrow.");
    }

    // Salvar os dados para o script de cancelamento.
    const saved = {
        chainId: chainId.toString(),
        reservationId,
        passenger: passenger.address,
        drivers: drivers.map(driver => driver.address),
        amounts: amounts.map(String),
        departureAt: departureAt.toString(),
        transactionHash: receipt.hash,
        purpose: "partial-refund-cancellation-demo"
    };

    fs.writeFileSync(
        reservationFile,
        JSON.stringify(saved, null, 2) + "\n",
        { mode: 0o600 }
    );

    console.log("\nReserva criada e créditos bloqueados.");
    console.log("ID:", reservationId);
    console.log("Transação:", receipt.hash);

    console.log(
        "Saldo do passageiro:",
        ethers.formatUnits(passengerAfter, 18),
        "VJT"
    );

    console.log(
        "Saldo do escrow:",
        ethers.formatUnits(escrowAfter, 18),
        "VJT"
    );

    console.log("Status: HELD");
    console.log("Arquivo salvo: .dev-cancellation-reservation.json");
}

main().catch(error => {
    console.error(
        "\nERRO:",
        error.shortMessage || error.message || error
    );

    process.exitCode = 1;
});
