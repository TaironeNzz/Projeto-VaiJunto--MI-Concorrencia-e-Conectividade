require("dotenv").config();
require("@nomicfoundation/hardhat-ethers");

const accounts = process.env.DEPLOYER_PRIVATE_KEY
  ? [process.env.DEPLOYER_PRIVATE_KEY]
  : [];

const besuNetwork = {
  url: process.env.BESU_RPC_URL || "http://127.0.0.1:8545",
  accounts,
};

if (process.env.BESU_CHAIN_ID) {
  besuNetwork.chainId = Number(process.env.BESU_CHAIN_ID);
}

module.exports = {
  solidity: {
    version: "0.8.24",
    settings: {
      optimizer: { enabled: true, runs: 200 },
      // Compatibilidade conservadora com a EVM de redes privadas Besu.
      evmVersion: "paris",
    },
  },
  networks: {
    besu: besuNetwork,
    // Node de desenvolvimento (`npx hardhat node`) usado por test:contratos e test:e2e. O projeto assume gás zero
    // (como no Besu, min-gas-price=0): sem a taxa-base zero, as transações assinadas com maxFeePerGas=0 são recusadas.
    hardhat: { initialBaseFeePerGas: 0, gasPrice: 0 },
  },
  paths: {
    sources: "./contracts",
    tests: "./contracts-test",
    cache: "./cache",
    artifacts: "./artifacts",
  },
};
