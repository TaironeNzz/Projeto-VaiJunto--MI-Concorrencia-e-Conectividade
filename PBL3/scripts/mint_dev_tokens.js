const fs = require("node:fs");
const path = require("node:path");
const { ethers } = require("hardhat");

async function main() {
    const root = path.join(__dirname, "..");

    const chainId = (
        await ethers.provider.getNetwork()
    ).chainId.toString();

    const deploymentPath = path.join(
        root,
        "deployments",
        `${chainId}.json`
    );

    const signersPath = path.join(
        root,
        ".dev-signers.json"
    );

    const passengerPath = path.join(
        root,
        ".dev-passenger.json"
    );

    if (!fs.existsSync(deploymentPath)) {
        throw new Error("Arquivo de implantação não encontrado.");
    }

    if (!fs.existsSync(signersPath)) {
        throw new Error("Arquivo .dev-signers.json não encontrado.");
    }

    const deployment = JSON.parse(
        fs.readFileSync(deploymentPath, "utf8")
    );

    const accounts = JSON.parse(
        fs.readFileSync(signersPath, "utf8")
    );

    if (accounts.length !== 3) {
        throw new Error("Esperadas três carteiras de empresas.");
    }

    // Verificar se a chave do deployer está disponível.
    const deployers = await ethers.getSigners();

    if (deployers.length === 0) {
        throw new Error(
            "DEPLOYER_PRIVATE_KEY não está disponível no terminal."
        );
    }

    const deployer = deployers[0];

    // Criar ou recuperar a carteira do passageiro.
    let passenger;

    if (fs.existsSync(passengerPath)) {
        passenger = JSON.parse(
            fs.readFileSync(passengerPath, "utf8")
        );

        const wallet = new ethers.Wallet(passenger.privateKey);

        if (
            wallet.address.toLowerCase() !==
            passenger.address.toLowerCase()
        ) {
            throw new Error("Carteira do passageiro inválida.");
        }

        console.log("Utilizando carteira existente do passageiro.");
    } else {
        const wallet = ethers.Wallet.createRandom();

        passenger = {
            address: wallet.address,
            privateKey: wallet.privateKey
        };

        fs.writeFileSync(
            passengerPath,
            JSON.stringify(passenger, null, 2) + "\n",
            { mode: 0o600 }
        );

        console.log("Carteira do passageiro criada.");
    }

    const passengerAddress = passenger.address;

    // Recuperar as carteiras de duas empresas.
    const empresa1 = new ethers.Wallet(
        accounts[0].privateKey,
        ethers.provider
    );

    const empresa2 = new ethers.Wallet(
        accounts[1].privateKey,
        ethers.provider
    );

    // Conferir se pertencem à governança.
    const expectedOwners = deployment.consortiumSigners.map(
        address => address.toLowerCase()
    );

    for (const wallet of [empresa1, empresa2]) {
        if (!expectedOwners.includes(wallet.address.toLowerCase())) {
            throw new Error(
                `Carteira não cadastrada na governança: ${wallet.address}`
            );
        }
    }

    const Governance = await ethers.getContractFactory(
        "ConsortiumMultisig",
        empresa1
    );

    const governance = Governance.attach(
        deployment.governance
    );

    const Token = await ethers.getContractFactory(
        "VaiJuntoToken",
        empresa1
    );

    const token = Token.attach(deployment.token);

    // Validar os parâmetros da governança.
    const threshold = await governance.threshold();

    if (threshold !== 2n) {
        throw new Error(
            `Threshold inesperado: ${threshold.toString()}`
        );
    }

    if (
        (await token.governance()).toLowerCase() !==
        deployment.governance.toLowerCase()
    ) {
        throw new Error("Token aponta para outra governança.");
    }

    // Financiar o passageiro para futuras operações.
    const minimumGasBalance = ethers.parseEther("0.02");

    const passengerBalance = await ethers.provider.getBalance(
        passengerAddress
    );

    if (passengerBalance < minimumGasBalance) {
        const tx = await deployer.sendTransaction({
            to: passengerAddress,
            value: minimumGasBalance - passengerBalance
        });

        await tx.wait();

        console.log("Carteira do passageiro financiada com ETH.");
    }

    // Definir quantidade de tokens.
    const amountHuman = process.env.MINT_AMOUNT_VJT || "100";

    const amount = ethers.parseUnits(
        amountHuman,
        18
    );

    if (amount <= 0n) {
        throw new Error("Quantidade de tokens inválida.");
    }

    console.log("\n=== EMISSÃO DE VJT ===");
    console.log("Passageiro:", passengerAddress);
    console.log("Quantidade:", amountHuman, "VJT");

    // Consultar saldo anterior.
    const balanceBefore = await token.balanceOf(
        passengerAddress
    );

    // Codificar a função mint do token.
    const mintData = token.interface.encodeFunctionData(
        "mint",
        [passengerAddress, amount]
    );

    // EMPRESA 1: enviar proposta.
    console.log("\n1. Empresa 1 submetendo proposta...");

    const proposalTx = await governance.submitTransaction(
        deployment.token,
        0,
        mintData
    );

    const proposalReceipt = await proposalTx.wait();

    let transactionId = null;

    for (const log of proposalReceipt.logs) {
        try {
            const parsed = governance.interface.parseLog(log);

            if (parsed && parsed.name === "TransactionSubmitted") {
                transactionId = parsed.args.transactionId;
                break;
            }
        } catch (_) {
            // Ignorar eventos de outros contratos.
        }
    }

    if (transactionId === null) {
        throw new Error("Não foi possível recuperar o ID da proposta.");
    }

    console.log("Proposta criada:", transactionId.toString());

    // EMPRESA 2: aprovar proposta.
    console.log("\n2. Empresa 2 aprovando proposta...");

    const governanceEmpresa2 = governance.connect(empresa2);

    const confirmTx = await governanceEmpresa2.confirmTransaction(
        transactionId
    );

    await confirmTx.wait();

    console.log("Segunda aprovação registrada.");

    // EMPRESA 1: executar proposta.
    console.log("\n3. Executando proposta...");

    const executeTx = await governance.executeTransaction(
        transactionId
    );

    const executeReceipt = await executeTx.wait();

    console.log("Execução confirmada:", executeReceipt.hash);

    // Verificar saldo após emissão.
    const balanceAfter = await token.balanceOf(
        passengerAddress
    );

    const difference = balanceAfter - balanceBefore;

    if (difference !== amount) {
        throw new Error("Saldo recebido diferente do esperado.");
    }

    console.log("\n=== RESULTADO ===");

    console.log(
        "Saldo anterior:",
        ethers.formatUnits(balanceBefore, 18),
        "VJT"
    );

    console.log(
        "Saldo atual:",
        ethers.formatUnits(balanceAfter, 18),
        "VJT"
    );

    console.log("Transação:", executeReceipt.hash);

    console.log("\nEMISSÃO CONCLUÍDA COM SUCESSO!");
}

main().catch(error => {
    console.error("\nERRO:", error.shortMessage || error.message);
    process.exitCode = 1;
});
