/*
 * Implanta os contratos numa rede de DESENVOLVIMENTO usando só ethers (sem Hardhat Runtime) e imprime as
 * variáveis de ambiente dos servidores. Também emite VJT de teste para as carteiras informadas em MINT_TO.
 *   RPC_URL=http://127.0.0.1:8545 DEPLOYER_PRIVATE_KEY=0x.. SIGNER_KEYS=k1,k2,k3 MINT_TO=0xaaa,0xbbb node contracts-test/deploy_dev.js
 */
const { ethers, implantar } = require("./lib");

(async () => {
  const provider = new ethers.JsonRpcProvider(process.env.RPC_URL || "http://127.0.0.1:8545", undefined, { cacheTimeout: -1 });
  const deployer = new ethers.Wallet(process.env.DEPLOYER_PRIVATE_KEY, provider);
  const owners = process.env.SIGNER_KEYS.split(",").map((k) => new ethers.Wallet(k.trim(), provider));
  const E18 = 10n ** 18n;
  const full = Number(process.env.FULL_REFUND_BEFORE_SECONDS || 86400);
  const part = Number(process.env.PARTIAL_REFUND_BEFORE_SECONDS || 7200);
  const gov = await implantar("ConsortiumMultisig", deployer, owners.map((o) => o.address), 2);
  const token = await implantar("VaiJuntoToken", deployer, await gov.getAddress(), 1_000_000_000n * E18);
  const registro = await implantar("VaiJuntoRegistro", deployer);
  const escrow = await implantar("VaiJuntoEscrow", deployer, await token.getAddress(), await registro.getAddress(),
    await gov.getAddress(), full, part, Number(process.env.PARTIAL_REFUND_BPS || 5000), Number(process.env.LATE_REFUND_BPS || 0));
  const rep = await implantar("VaiJuntoReputation", deployer, await escrow.getAddress());
  await (await registro.vincularEscrow(await escrow.getAddress())).wait();

  for (const to of (process.env.MINT_TO || "").split(",").filter(Boolean)) {
    const dados = token.interface.encodeFunctionData("mint", [to, BigInt(process.env.MINT_AMOUNT || 1000) * E18]);
    await (await gov.connect(owners[0]).submitTransaction(await token.getAddress(), 0, dados)).wait();
    const id = (await gov.transactionCount()) - 1n;
    await (await gov.connect(owners[1]).confirmTransaction(id)).wait();
    await (await gov.connect(owners[1]).executeTransaction(id)).wait();
  }
  const net = await provider.getNetwork();
  console.log(`VAIJUNTO_BESU_ENABLED=1\nBESU_CHAIN_ID=${net.chainId}\nVAIJUNTO_TOKEN_ADDRESS=${await token.getAddress()}\nBESU_ESCROW_ADDRESS=${await escrow.getAddress()}\nVAIJUNTO_REGISTRO_ADDRESS=${await registro.getAddress()}\nVAIJUNTO_REPUTACAO_ADDRESS=${await rep.getAddress()}\nVAIJUNTO_GOVERNANCE_ADDRESS=${await gov.getAddress()}`);
})().catch((e) => { console.error(e); process.exit(1); });
