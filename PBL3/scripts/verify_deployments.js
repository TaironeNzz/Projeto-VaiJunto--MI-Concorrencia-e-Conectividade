const fs = require('node:fs');
const path = require('node:path');
const assert = require('node:assert/strict');
const hre = require('hardhat');
const { ethers } = hre;

function sameAddress(a, b) {
    return String(a).toLowerCase() === String(b).toLowerCase();
}

async function requireCode(label, address) {
    assert.ok(
        ethers.isAddress(address),
        `${label}: endereço inválido (${address})`
    );

    const code = await ethers.provider.getCode(address);

    assert.notEqual(
        code,
        '0x',
        `${label}: nenhum bytecode encontrado em ${address}`
    );

    console.log(
        `OK ${label}: bytecode presente (${(code.length - 2) / 2} bytes)`
    );
}

async function main() {
    const chain = await ethers.provider.getNetwork();
    const chainId = chain.chainId.toString();

    const file = path.join(
        __dirname,
        '..',
        'deployments',
        `${chainId}.json`
    );

    assert.ok(fs.existsSync(file), `Arquivo não encontrado: ${file}`);

    const d = JSON.parse(fs.readFileSync(file, 'utf8'));

    assert.equal(
        String(d.chainId),
        chainId,
        'Chain ID do JSON não corresponde à rede conectada'
    );

    console.log(`Rede conectada: chainId=${chainId}`);
    console.log(
        `Status do arquivo: ${d.status} (recovery precisa de validação on-chain)`
    );

    // Verificar existência dos quatro contratos
    await requireCode('governance', d.governance);
    await requireCode('token', d.token);
    await requireCode('escrow', d.escrow);
    await requireCode('reputation', d.reputation);

    // Criar instâncias somente para consulta
    async function readOnlyContract(name, address) {
        const artifact = await hre.artifacts.readArtifact(name);

        return new ethers.Contract(
            address,
            artifact.abi,
            ethers.provider
        );
    }

    const governance = await readOnlyContract(
        'ConsortiumMultisig',
        d.governance
    );

    const token = await readOnlyContract(
        'VaiJuntoToken',
        d.token
    );

    const escrow = await readOnlyContract(
        'VaiJuntoEscrow',
        d.escrow
    );

    const reputation = await readOnlyContract(
        'VaiJuntoReputation',
        d.reputation
    );

    // -------------------------------------
    // VERIFICAR GOVERNANÇA
    // -------------------------------------

    const owners = await governance.getOwners();
    const expectedOwners = d.consortiumSigners || [];

    assert.equal(
        owners.length,
        expectedOwners.length,
        'Quantidade de signatários on-chain difere do JSON'
    );

    const ownerSet = new Set(
        owners.map(x => x.toLowerCase())
    );

    for (const expected of expectedOwners) {
        assert.ok(
            ownerSet.has(expected.toLowerCase()),
            `Signatário não encontrado na governança: ${expected}`
        );

        assert.equal(
            await governance.isOwner(expected),
            true,
            `isOwner falso para ${expected}`
        );
    }

    assert.equal(
        (await governance.threshold()).toString(),
        String(d.consortiumThreshold),
        'Threshold de governança não corresponde'
    );

    console.log(
        `OK governance: ${owners.length} signatários; threshold=${(await governance.threshold()).toString()}`
    );

    // -------------------------------------
    // VERIFICAR TOKEN
    // -------------------------------------

    assert.equal(
        await token.symbol(),
        d.tokenSymbol,
        'Símbolo do token não corresponde'
    );

    assert.equal(
        (await token.decimals()).toString(),
        String(d.tokenDecimals),
        'Decimais do token não correspondem'
    );

    assert.equal(
        (await token.cap()).toString(),
        String(d.tokenCap),
        'Cap do token não corresponde'
    );

    assert.ok(
        sameAddress(await token.governance(), d.governance),
        'Token aponta para outra governança'
    );

    console.log(
        `OK token: ${await token.symbol()}; decimals=${(await token.decimals()).toString()}; cap=${(await token.cap()).toString()}`
    );

    // -------------------------------------
    // VERIFICAR ESCROW
    // -------------------------------------

    assert.ok(
        sameAddress(await escrow.token(), d.token),
        'Escrow aponta para outro token'
    );

    assert.ok(
        sameAddress(await escrow.governance(), d.governance),
        'Escrow aponta para outra governança'
    );

    const policy = d.cancellationPolicy;

    assert.equal(
        (await escrow.fullRefundBeforeSeconds()).toString(),
        String(policy.fullRefundBeforeSeconds),
        'Prazo de reembolso integral diverge'
    );

    assert.equal(
        (await escrow.partialRefundBeforeSeconds()).toString(),
        String(policy.partialRefundBeforeSeconds),
        'Prazo de reembolso parcial diverge'
    );

    assert.equal(
        (await escrow.partialRefundBps()).toString(),
        String(policy.partialRefundBps),
        'Percentual parcial diverge'
    );

    assert.equal(
        (await escrow.lateRefundBps()).toString(),
        String(policy.lateRefundBps),
        'Percentual tardio diverge'
    );

    console.log(
        'OK escrow: token, governança e política de cancelamento conferem'
    );

    // -------------------------------------
    // VERIFICAR REPUTAÇÃO
    // -------------------------------------

    assert.ok(
        sameAddress(await reputation.escrow(), d.escrow),
        'Reputação aponta para outro escrow'
    );

    console.log(
        'OK reputation: aponta para o escrow esperado'
    );

    console.log(
        '\nVALIDAÇÃO CONCLUÍDA: os quatro endereços correspondem aos contratos esperados e aos parâmetros do deployments JSON.'
    );
}

main().catch(error => {
    console.error(
        '\nFALHA NA VALIDAÇÃO:',
        error.shortMessage || error.message || error
    );

    process.exitCode = 1;
});
