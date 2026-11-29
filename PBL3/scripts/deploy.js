const fs = require("node:fs");
const path = require("node:path");
const { ethers } = require("hardhat");

function requiredEnv(name) {
  const value = process.env[name];
  if (!value || !value.trim()) throw new Error(`Defina a variável ${name}.`);
  return value.trim();
}

function parseAddresses(value) {
  const addresses = value.split(",").map((part) => part.trim()).filter(Boolean);
  if (addresses.length < 3) {
    throw new Error("CONSORTIUM_SIGNERS deve conter pelo menos três endereços separados por vírgula.");
  }
  for (const address of addresses) {
    if (!ethers.isAddress(address)) throw new Error(`Endereço inválido em CONSORTIUM_SIGNERS: ${address}`);
  }
  if (new Set(addresses.map((a) => a.toLowerCase())).size !== addresses.length) {
    throw new Error("CONSORTIUM_SIGNERS contém endereços repetidos.");
  }
  return addresses;
}

async function main() {
  requiredEnv("DEPLOYER_PRIVATE_KEY");
  const signers = parseAddresses(requiredEnv("CONSORTIUM_SIGNERS"));
  const threshold = Number(process.env.CONSORTIUM_THRESHOLD || "2");
  if (!Number.isInteger(threshold) || threshold < 2 || threshold > signers.length) {
    throw new Error("CONSORTIUM_THRESHOLD deve ser inteiro entre 2 e a quantidade de signatários.");
  }

  const [deployer] = await ethers.getSigners();
  const network = await ethers.provider.getNetwork();
  const chainId = network.chainId.toString();
  const tokenCap = ethers.parseUnits(process.env.TOKEN_CAP || "1000000000", 18);

  // Valores demonstrativos; o consórcio deve aprovar os prazos e percentuais definitivos.
  const fullRefundSeconds = Number(process.env.FULL_REFUND_BEFORE_SECONDS || "86400");
  const partialRefundSeconds = Number(process.env.PARTIAL_REFUND_BEFORE_SECONDS || "7200");
  const partialRefundBps = Number(process.env.PARTIAL_REFUND_BPS || "5000");
  const lateRefundBps = Number(process.env.LATE_REFUND_BPS || "0");

  console.log(`Rede Besu chainId=${chainId}; deployer=${await deployer.getAddress()}`);

  const Governance = await ethers.getContractFactory("ConsortiumMultisig");
  const governance = await Governance.deploy(signers, threshold);
  await governance.waitForDeployment();
  const governanceAddress = await governance.getAddress();

  const Token = await ethers.getContractFactory("VaiJuntoToken");
  const token = await Token.deploy(governanceAddress, tokenCap);
  await token.waitForDeployment();
  const tokenAddress = await token.getAddress();

  const Escrow = await ethers.getContractFactory("VaiJuntoEscrow");
  const escrow = await Escrow.deploy(
    tokenAddress,
    governanceAddress,
    fullRefundSeconds,
    partialRefundSeconds,
    partialRefundBps,
    lateRefundBps
  );
  await escrow.waitForDeployment();
  const escrowAddress = await escrow.getAddress();

  const Reputation = await ethers.getContractFactory("VaiJuntoReputation");
  const reputation = await Reputation.deploy(escrowAddress);
  await reputation.waitForDeployment();
  const reputationAddress = await reputation.getAddress();

  const deployment = {
    network: "besu",
    chainId,
    deployedAt: new Date().toISOString(),
    deployer: await deployer.getAddress(),
    governance: governanceAddress,
    token: tokenAddress,
    escrow: escrowAddress,
    reputation: reputationAddress,
    consortiumSigners: signers,
    consortiumThreshold: threshold,
    tokenSymbol: "VJT",
    tokenDecimals: 18,
    tokenCap: tokenCap.toString(),
    cancellationPolicy: {
      fullRefundBeforeSeconds,
      partialRefundBeforeSeconds,
      partialRefundBps,
      lateRefundBps,
    },
  };

  const outputDir = path.join(__dirname, "..", "deployments");
  fs.mkdirSync(outputDir, { recursive: true });
  const outputFile = path.join(outputDir, `${chainId}.json`);
  fs.writeFileSync(outputFile, `${JSON.stringify(deployment, null, 2)}\n`, { mode: 0o600 });

  console.log("Contratos implantados:");
  console.log(JSON.stringify(deployment, null, 2));
  console.log(`Endereços salvos em ${path.relative(process.cwd(), outputFile)}`);
}

main().catch((error) => {
  console.error(error);
  process.exitCode = 1;
});
