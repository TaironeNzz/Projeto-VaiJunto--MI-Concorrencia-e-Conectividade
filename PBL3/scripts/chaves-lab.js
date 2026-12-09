/*
 * CHAVES PÚBLICAS DE LABORATÓRIO: as 3 contas do genesis.json da rede besu-rede (chainId 1337).
 * Todo mundo as conhece: NUNCA as use em outra rede. Por isso só são aplicadas quando o nó RPC responde chainId 1337.
 * Permitem rodar `node contracts-test/deploy_dev.js` e `node scripts/emitir.js` sem exportar nada na rede de laboratório.
 * Se as variáveis DEPLOYER_PRIVATE_KEY / SIGNER_KEYS já estiverem definidas, elas têm prioridade e nada muda.
 */
const DEPLOYER = "0x8f2a55949038a9610f50fb23b5883af3b4ecb3c3bb792cbcefbd1542c692be63";
const SIGNERS = [
  "0x8f2a55949038a9610f50fb23b5883af3b4ecb3c3bb792cbcefbd1542c692be63",
  "0xc87509a1c067bbde78beb793e6fa76530b6382a4c0241e5e4a9ec0a0f44dc0d3",
  "0xae6ae8e5ccbfb04590405997ee2d52d2b330726137b875053c36d94e974d162f",
];
const CHAIN_ID_LAB = 1337n;

async function aplicarPadraoLab(provider) {
  const faltam = ["DEPLOYER_PRIVATE_KEY", "SIGNER_KEYS"].filter((v) => !process.env[v]);
  if (faltam.length === 0) return;
  let chainId;
  try {
    chainId = (await provider.getNetwork()).chainId;
  } catch (e) {
    console.error(`Não consegui falar com o nó RPC (RPC_URL=${process.env.RPC_URL || "http://127.0.0.1:8545"}). A rede Besu está no ar? (${e.shortMessage || e.message})`);
    process.exit(1);
  }
  if (chainId !== CHAIN_ID_LAB) {
    console.error(`Defina ${faltam.join(" e ")}: a rede em RPC_URL tem chainId ${chainId}, e as chaves de laboratório só são usadas automaticamente na rede ${CHAIN_ID_LAB} (README, seção 12.1).`);
    process.exit(1);
  }
  if (!process.env.DEPLOYER_PRIVATE_KEY) process.env.DEPLOYER_PRIVATE_KEY = DEPLOYER;
  if (!process.env.SIGNER_KEYS) process.env.SIGNER_KEYS = SIGNERS.join(",");
  console.error("AVISO: usando as chaves PÚBLICAS de laboratório (rede 1337). Não as use fora do laboratório.");
}
module.exports = { aplicarPadraoLab, DEPLOYER, SIGNERS, CHAIN_ID_LAB };
