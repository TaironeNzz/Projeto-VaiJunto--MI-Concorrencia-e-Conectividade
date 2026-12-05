const fs = require("node:fs");
const path = require("node:path");
const { ethers } = require("hardhat");

function requiredEnv(name) {
  const value = process.env[name];
  if (!value || !value.trim()) {
    throw new Error(`Defina a variável ${name}.`);
  }
  return value.trim();
}

function parseAddresses(value) {
  const addresses = value.split(",").map((part) => part.trim()).filter(Boolean);
  if (addresses.length < 3) {
    throw new Error("CONSORTIUM_SIGNERS deve conter pelo menos três endereços separados por vírgula.");
  }
  for (const address of addresses) {
    if (!ethers.isAddress(address)) {
      throw new Error(`Endereço inválido em CONSORTIUM_SIGNERS: ${address}`);
    }
  }
  if (new Set(addresses.map((address) => address.toLowerCase())).size !== addresses.length) {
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

  // Valores demonstrativos; devem ser aprovados pelo consórcio antes de produção.
  const fullRefundSeconds = Number(process.env.FULL_REFUND_BEFORE_SECONDS || "86400");
  const partialRefundSeconds = Number(process.env.PARTIAL_REFUND_BEFORE_SECONDS || "7200");
  const partialRefundBps = Number(process.env.PARTIAL_REFUND_BPS || "5000");
  const lateRefundBps = Number(process.env.LATE_REFUND_BPS || "0");

  const outputDir = path.join(__dirname, "..", "deployments");
  fs.mkdirSync(outputDir, { recursive: true });
  const outputFile = path.join(outputDir, `${chainId}.json`);

  const deployment = {
    network: "besu",
    chainId,
    deployedAt: new Date().toISOString(),
    status: "incomplete",
    deployer: await deployer.getAddress(),
    governance: null,
    token: null,
    registro: null,
    escrow: null,
    reputation: null,
    consortiumSigners: signers,
    consortiumThreshold: threshold,
    tokenSymbol: "VJT",
    tokenDecimals: 18,
    tokenCap: tokenCap.toString(),
    cancellationPolicy: {
      fullRefundBeforeSeconds: fullRefundSeconds,
      partialRefundBeforeSeconds: partialRefundSeconds,
      partialRefundBps,
      lateRefundBps,
    },
  };

  // Persistir progresso após cada contrato ajuda a recuperar uma implantação parcial.
  const persist = () => {
    fs.writeFileSync(outputFile, `${JSON.stringify(deployment, null, 2)}\n`, { mode: 0o600 });
  };

  console.log(`Rede Besu chainId=${chainId}; deployer=${deployment.deployer}`);

  console.log("Implantando ConsortiumMultisig...");
  const Governance = await ethers.getContractFactory("ConsortiumMultisig");
  const governance = await Governance.deploy(signers, threshold);
  await governance.waitForDeployment();
  deployment.governance = await governance.getAddress();
  persist();
  console.log(`ConsortiumMultisig: ${deployment.governance}`);

  console.log("Implantando VaiJuntoToken...");
  const Token = await ethers.getContractFactory("VaiJuntoToken");
  const token = await Token.deploy(deployment.governance, tokenCap);
  await token.waitForDeployment();
  deployment.token = await token.getAddress();
  persist();
  console.log(`VaiJuntoToken: ${deployment.token}`);

  console.log("Implantando VaiJuntoRegistro (livro-razão de trechos e itinerários)...");
  const Registro = await ethers.getContractFactory("VaiJuntoRegistro");
  const registro = await Registro.deploy();
  await registro.waitForDeployment();
  deployment.registro = await registro.getAddress();
  persist();
  console.log(`VaiJuntoRegistro: ${deployment.registro}`);

  console.log("Implantando VaiJuntoEscrow...");
  const Escrow = await ethers.getContractFactory("VaiJuntoEscrow");
  const escrow = await Escrow.deploy(
    deployment.token,
    deployment.registro,
    deployment.governance,
    fullRefundSeconds,
    partialRefundSeconds,
    partialRefundBps,
    lateRefundBps
  );
  await escrow.waitForDeployment();
  deployment.escrow = await escrow.getAddress();
  persist();
  console.log(`VaiJuntoEscrow: ${deployment.escrow}`);

  // Vínculo único: só o escrow pode alterar itinerários no registro; depois disso o deployer perde todo poder.
  console.log("Vinculando o escrow ao registro (operação única)...");
  await (await registro.vincularEscrow(deployment.escrow)).wait();

  console.log("Implantando VaiJuntoReputation...");
  const Reputation = await ethers.getContractFactory("VaiJuntoReputation");
  const reputation = await Reputation.deploy(deployment.escrow);
  await reputation.waitForDeployment();
  deployment.reputation = await reputation.getAddress();
  deployment.status = "complete";
  persist();
  console.log(`VaiJuntoReputation: ${deployment.reputation}`);

  console.log("\nVariáveis para os servidores (exporte antes de subir as empresas):");
  console.log(`VAIJUNTO_BESU_ENABLED=1\nBESU_CHAIN_ID=${chainId}\nVAIJUNTO_TOKEN_ADDRESS=${deployment.token}\nBESU_ESCROW_ADDRESS=${deployment.escrow}\nVAIJUNTO_REGISTRO_ADDRESS=${deployment.registro}\nVAIJUNTO_REPUTACAO_ADDRESS=${deployment.reputation}`);
  console.log("Contratos implantados:");
  console.log(JSON.stringify(deployment, null, 2));
  console.log(`Endereços salvos em ${path.relative(process.cwd(), outputFile)}`);
}

main().catch((error) => {
  console.error(error);
  process.exitCode = 1;
});
