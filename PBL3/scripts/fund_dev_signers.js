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

    const [deployer] = await ethers.getSigners();

    const deployerAddress = await deployer.getAddress();

    if (
        deployerAddress.toLowerCase() !==
        deployment.deployer.toLowerCase()
    ) {
        throw new Error("Carteira de implantação divergente.");
    }

    if (!Array.isArray(accounts) || accounts.length !== 3) {
        throw new Error("Esperadas três carteiras de empresas.");
    }

    const expected = new Set(
        deployment.consortiumSigners.map(
            address => address.toLowerCase()
        )
    );

    const minimumBalance = ethers.parseEther("0.02");

    console.log("Financiando carteiras do consórcio...\n");

    for (const account of accounts) {
        const wallet = new ethers.Wallet(
            account.privateKey,
            ethers.provider
        );

        if (
            wallet.address.toLowerCase() !==
            account.address.toLowerCase()
        ) {
            throw new Error("Chave privada não corresponde ao endereço.");
        }

        if (!expected.has(wallet.address.toLowerCase())) {
            throw new Error(
                `Carteira não cadastrada na governança: ${wallet.address}`
            );
        }

        const balance = await ethers.provider.getBalance(
            wallet.address
        );

        if (balance < minimumBalance) {
            const amount = minimumBalance - balance;

            console.log(`Enviando ETH para empresa ${account.empresa}`);

            const tx = await deployer.sendTransaction({
                to: wallet.address,
                value: amount
            });

            await tx.wait();
        }

        const finalBalance = await ethers.provider.getBalance(
            wallet.address
        );

        console.log(
            `Empresa ${account.empresa}: ${ethers.formatEther(finalBalance)} ETH`
        );
    }

    console.log("\nFinanciamento concluído!");
}

main().catch(error => {
    console.error("Erro:", error.message);
    process.exitCode = 1;
});
