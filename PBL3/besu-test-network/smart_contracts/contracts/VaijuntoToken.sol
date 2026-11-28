
// SPDX-License-Identifier: MIT
pragma solidity ^0.8.27;

import "@openzeppelin/contracts/token/ERC20/ERC20.sol";
import "@openzeppelin/contracts/access/Ownable.sol";

contract VaijuntoToken is ERC20, Ownable {

    constructor(uint256 fornecimentoInicial)
        ERC20("VAIJUNTO", "VJT")
        Ownable(msg.sender)
    {
        _mint(msg.sender, fornecimentoInicial);
    }

    // Permite ao administrador emitir novos tokens.
    function emitirTokens(
        address destinatario,
        uint256 quantidade
    ) external onlyOwner {
        require(destinatario != address(0), "Endereco invalido");
        require(quantidade > 0, "Quantidade invalida");

        _mint(destinatario, quantidade);
    }
}
