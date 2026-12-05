// Compara a codificação ABI do C (vjabi.c) com a do ethers. Uso: node testes/teste_vjabi.js ./bin/teste_vjabi
const { ethers } = require("ethers");
const { execFileSync } = require("node:child_process");
const assert = require("node:assert/strict");
const [c1, c2, c3, tid, dec] = execFileSync(process.argv[2] || "./bin/teste_vjabi").toString().trim().split("\n");
const id = "0x" + "ab".repeat(32), a = ["0x" + "11".repeat(32), "0x" + "22".repeat(32)];
const wei = ethers.parseUnits("12.5", 18);
const esc = new ethers.Interface(["function reserveItinerary(bytes32,bytes32[])",
  "function registrarTrecho(uint32,uint32,string,string,uint64,uint16,uint256)", "function approve(address,uint256)"]);
assert.equal(c1, esc.encodeFunctionData("reserveItinerary", [id, a]));
assert.equal(c2, esc.encodeFunctionData("registrarTrecho", [1, 7, "Feira de Santana", "Salvador", 1893456000, 3, wei]));
assert.equal(c3, esc.encodeFunctionData("approve", ["0x70997970C51812dc3A010C7d01b50e0d17dc79C8", wei]));
assert.equal(tid, ethers.keccak256(ethers.AbiCoder.defaultAbiCoder().encode(["uint32", "uint32", "address"], [1, 7, "0x70997970C51812dc3A010C7d01b50e0d17dc79C8"])));
assert.equal(dec, "12.5000");
console.log("vjabi.c == ethers (reserveItinerary, registrarTrecho, approve, trechoId, valores): OK");
