Scripts de desenvolvimento da versão anterior (escrow com assinatura EIP-712 do motorista e reputação lançada
manualmente). Eles NÃO funcionam com os contratos atuais (VaiJuntoRegistro + VaiJuntoEscrow v2). Foram substituídos por:

- `testes/e2e_blockchain.sh`  - fluxo completo (cadastro de trecho, reserva, cancelamento, conclusão, reputação);
- `contracts-test/registro_escrow_reputacao.test.js` - regras dos contratos;
- `scripts/auditar.js` - auditoria direta no nó Besu, sem servidor de empresa.
