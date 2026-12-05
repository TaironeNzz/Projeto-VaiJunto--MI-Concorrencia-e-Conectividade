const fs = require("node:fs");
const path = require("node:path");
const { ethers } = require("hardhat");

async function main() {
    const root = path.join(__dirname, "..");

    const chainId = (
        await ethers.provider.getNetwork()
    ).chainId;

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

    const driverFile = path.join(
        root,
        ".dev-drivers.json"
    );

    const reservationFile = path.join(
        root,
        ".dev-reservation.json"
    );

    if (fs.existsSync(reservationFile)) {
        throw new Error(
            "Já existe uma reserva de demonstração. Consulte o arquivo .dev-reservation.json antes de criar outra."
        );
    }

    const [deployer] = await ethers.getSigners();

    if (!deployer) {
        throw new Error("Carteira de implantação indisponível.");
    }

    // Carteira do passageiro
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

    // Criar duas carteiras de motoristas.
    let driversData;

    if (fs.existsSync(driverFile)) {
        driversData = JSON.parse(
            fs.readFileSync(driverFile, "utf8")
        );
    } else {
        driversData = Array.from(
            { length: 2 },
            (_, index) => {
                const wallet = ethers.Wallet.createRandom();

                return {
                    motorista: index + 1,
                    address: wallet.address,
                    privateKey: wallet.privateKey
                };
            }
        );

        fs.writeFileSync(
            driverFile,
            JSON.stringify(driversData, null, 2) + "\n",
            { mode: 0o600 }
        );
    }

    if (!Array.isArray(driversData) || driversData.length !== 2) {
        throw new Error("Esperadas duas carteiras de motoristas.");
    }

    const drivers = driversData.map(data => {
        const wallet = new ethers.Wallet(
            data.privateKey,
            ethers.provider
        );

        if (
            wallet.address.toLowerCase() !==
            data.address.toLowerCase()
        ) {
            throw new Error("Chave de motorista inválida.");
        }

        return wallet;
    });

    if (
        new Set(
            [passenger.address, ...drivers.map(d => d.address)]
                .map(a => a.toLowerCase())
        ).size !== 3
    ) {
        throw new Error("Existem carteiras duplicadas.");
    }

    // Financiar os motoristas com ETH para operações futuras.
    const minimumBalance = ethers.parseEther("0.02");

    for (let i = 0; i < drivers.length; i++) {
        const balance = await ethers.provider.getBalance(
            drivers[i].address
        );

        if (balance < minimumBalance) {
            const tx = await deployer.sendTransaction({
                to: drivers[i].address,
                value: minimumBalance - balance
            });

            await tx.wait();
        }
    }

    // Contratos
    const tokenArtifact = await ethers.getContractFactory(
        "VaiJuntoToken"
    );

    const escrowArtifact = await ethers.getContractFactory(
        "VaiJuntoEscrow"
    );

    const token = tokenArtifact.attach(
        deployment.token
    ).connect(passenger);

    const escrow = escrowArtifact.attach(
        deployment.escrow
    ).connect(passenger);

    // Valores por trecho.
    const amounts = [
        ethers.parseUnits("30", 18),
        ethers.parseUnits("40", 18)
    ];

    const total = amounts.reduce(
        (sum, value) => sum + value,
        0n
    );

    // Verificar saldo.
    const balanceBefore = await token.balanceOf(
        passenger.address
    );

    if (balanceBefore < total) {
        throw new Error("Passageiro não possui VJT suficiente.");
    }

    console.log("\n=== RESERVA VAIJUNTO ===");
    console.log("Passageiro:", passenger.address);
    console.log("Saldo inicial:", ethers.formatUnits(balanceBefore, 18), "VJT");

    // Identificador único da reserva.
    const reservationId = ethers.hexlify(
        ethers.randomBytes(32)
    );

    // Partida prevista para daqui a três dias.
    const latestBlock = await ethers.provider.getBlock("latest");

    const departureAt = BigInt(
        latestBlock.timestamp + 3 * 24 * 60 * 60
    );

    // EIP-712: domínio exigido pelo VaiJuntoEscrow.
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

    // Cada motorista assina sua aceitação.
    const approvals = [];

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

        approvals.push(signature);

        console.log(
            `Motorista ${i + 1} aceitou ${ethers.formatUnits(amounts[i], 18)} VJT`
        );
    }

    // Passageiro autoriza o escrow.
    console.log("\n1. Aprovando créditos para o escrow...");

    const approveTx = await token.approve(
        deployment.escrow,
        total
    );

    await approveTx.wait();

    console.log("Aprovação confirmada.");

    // Criar a reserva e bloquear os créditos.
    console.log("\n2. Registrando itinerário na blockchain...");

    const reserveTx = await escrow.reserveItinerary(
        reservationId,
        drivers.map(driver => driver.address),
        amounts,
        departureAt,
        approvals
    );

    const receipt = await reserveTx.wait();

    // Conferir estado da reserva.
    const reservation = await escrow.getReservation(
        reservationId
    );

    const balanceAfter = await token.balanceOf(
        passenger.address
    );

    const escrowBalance = await token.balanceOf(
        deployment.escrow
    );

    if (reservation.status !== 1n) {
        throw new Error("Reserva não está no estado Held.");
    }

    if (balanceBefore - balanceAfter !== total) {
        throw new Error("Saldo do passageiro inconsistente.");
    }

    if (escrowBalance < total) {
        throw new Error("Créditos não encontrados no escrow.");
    }

    // Salvar os dados da reserva.
    fs.writeFileSync(
        reservationFile,
        JSON.stringify({
            chainId: chainId.toString(),
            reservationId,
            passenger: passenger.address,
            drivers: drivers.map(d => d.address),
            amounts: amounts.map(String),
            departureAt: departureAt.toString(),
            transactionHash: receipt.hash
        }, null, 2) + "\n",
        { mode: 0o600 }
    );

    console.log("\n=== RESERVA CONFIRMADA ===");
    console.log("ID:", reservationId);
    console.log("Transação:", receipt.hash);

    console.log(
        "Passageiro:",
        ethers.formatUnits(balanceAfter, 18),
        "VJT restantes"
    );

    console.log(
        "Bloqueado no escrow:",
        ethers.formatUnits(escrowBalance, 18),
        "VJT"
    );

    console.log("Estado: HELD");

    console.log("\nRESERVA CONCLUÍDA!");
}

main().catch(error => {
    console.error("\nERRO:", error.shortMessage || error.message);
    process.exitCode = 1;
});
