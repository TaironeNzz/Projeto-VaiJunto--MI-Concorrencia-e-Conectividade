const fs = require("node:fs");
const path = require("node:path");
const { ethers } = require("hardhat");

function requiredEnv(name) {
  const value = process.env[name];
  if (!value || !value.trim()) throw new Error(`Defina a variável ${name}.`);
  return value.trim();
}

function parseAddresses(value) {
  const addresses = value.split(",").map((item) => item.trim()).filter(Boolean);
  if (addresses.length < 3 || addresses.some((address) => !ethers.isAddress(address))) {
    throw new Error("CONSORTIUM_SIGNERS deve conter pelo menos três endereços Ethereum válidos.");
  }
  if (new Set(addresses.map((address) => address.toLowerCase())).size !== addresses.length) {
    throw new Error("CONSORTIUM_SIGNERS contém endereços repetidos.");
  }
  return addresses;
}

async function main() {
  const privateKey = requiredEnv("DEPLOYER_PRIVATE_KEY");
  const signers = parseAddresses(requiredEnv("CONSORTIUM_SIGNERS"));
  const threshold = Number(process.env.CONSORTIUM_THRESHOLD || "2");
  if (!Number.isInteger(threshold) || threshold < 2 || threshold > signers.length) {
    throw new Error("CONSORTIUM_THRESHOLD inválido.");
  }

  const wallet = new ethers.Wallet(privateKey);
  const deployer = wallet.address;
  const network = await ethers.provider.getNetwork();
  const chainId = network.chainId.toString();
  const nonce = await ethers.provider.getTransactionCount(deployer, "latest");

  if (nonce < 4) {
    throw new Error(`Nonce atual (${nonce}) não permite recuperar quatro implantações recentes.`);
  }

  // O deploy.js publica nesta ordem: Governance, Token, Escrow e Reputation.
  // O erro reportado ocorreu depois de todos os waitForDeployment(), então
  // as quatro transações anteriores devem corresponder a esses contratos.
  const roles = ["governance", "token", "escrow", "reputation"];
  const addresses = [];

  console.log(`Rede: ${chainId}; deployer: ${deployer}; nonce confirmado: ${nonce}`);
  console.log("Verificando os quatro últimos endereços CREATE do deployer...");

  for (let i = nonce - 4; i < nonce; i++) {
    const address = ethers.getCreateAddress({ from: deployer, nonce: i });
    const code = await ethers.provider.getCode(address);
    if (!code || code === "0x") {
      throw new Error(`Não encontrei bytecode em ${address} (nonce ${i}). Nenhum arquivo foi salvo.`);
    }
    addresses.push(address);
    console.log(`${roles[addresses.length - 1]}: ${address} (nonce ${i})`);
  }

  const tokenCap = ethers.parseUnits(process.env.TOKEN_CAP || "1000000000", 18);
  const deployment = {
    network: "besu",
    chainId,
    status: "recovered",
    recoveredAt: new Date().toISOString(),
    deployer,
    governance: addresses[0],
    token: addresses[1],
    escrow: addresses[2],
    reputation: addresses[3],
    consortiumSigners: signers,
    consortiumThreshold: threshold,
    tokenSymbol: "VJT",
    tokenDecimals: 18,
    tokenCap: tokenCap.toString(),
    cancellationPolicy: {
      fullRefundBeforeSeconds: Number(process.env.FULL_REFUND_BEFORE_SECONDS || "86400"),
      partialRefundBeforeSeconds: Number(process.env.PARTIAL_REFUND_BEFORE_SECONDS || "7200"),
      partialRefundBps: Number(process.env.PARTIAL_REFUND_BPS || "5000"),
      lateRefundBps: Number(process.env.LATE_REFUND_BPS || "0"),
    },
    recoveryNote: "Endereços derivados dos quatro nonces CREATE mais recentes do deployer. Confirme a ordem com o histórico da rede antes de usar em operações reais.",
  };

  const outputDir = path.join(__dirname, "..", "deployments");
  fs.mkdirSync(outputDir, { recursive: true });
  const outputFile = path.join(outputDir, `${chainId}.json`);
  fs.writeFileSync(outputFile, `${JSON.stringify(deployment, null, 2)}\n`, { mode: 0o600 });

  console.log("\nArquivo de endereços recuperado:");
  console.log(path.relative(process.cwd(), outputFile));
  console.log(JSON.stringify(deployment, null, 2));
}

main().catch((error) => {
  console.error(error);
  process.exitCode = 1;
});
