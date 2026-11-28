
// SPDX-License-Identifier: MIT
pragma solidity ^0.8.27;

import "@openzeppelin/contracts/access/Ownable.sol";
import "@openzeppelin/contracts/token/ERC20/IERC20.sol";
import "@openzeppelin/contracts/token/ERC20/utils/SafeERC20.sol";

contract VaijuntoCorridas is Ownable {
    using SafeERC20 for IERC20;

    IERC20 public immutable token;

    enum StatusCorrida {
        CRIADA,
        EM_ANDAMENTO,
        AGUARDANDO_CONFIRMACAO,
        CONCLUIDA,
        CANCELADA,
        EM_DISPUTA
    }

    struct Corrida {
        uint256 id;
        address passageiro;
        address motorista;
        uint256 valor;
        StatusCorrida status;
    }

    uint256 public proximoId = 1;

    mapping(uint256 => Corrida) public corridas;

    event CorridaCriada(
        uint256 indexed id,
        address indexed passageiro,
        address indexed motorista,
        uint256 valor
    );

    event CorridaIniciada(uint256 indexed id);

    event ConclusaoSolicitada(uint256 indexed id);

    event PagamentoLiberado(
        uint256 indexed id,
        address indexed motorista,
        uint256 valor
    );

    event CorridaCancelada(uint256 indexed id);

    event DisputaAberta(uint256 indexed id);

    event DisputaResolvida(
        uint256 indexed id,
        bool motoristaRecebeu
    );

    constructor(address enderecoToken)
        Ownable(msg.sender)
    {
        require(
            enderecoToken != address(0),
            "Endereco do token invalido"
        );

        token = IERC20(enderecoToken);
    }

    // Passageiro cria uma corrida e bloqueia os tokens.
    function solicitarCorrida(
        address motorista,
        uint256 valor
    ) external returns (uint256) {
        require(
            motorista != address(0),
            "Motorista invalido"
        );

        require(
            motorista != msg.sender,
            "Passageiro nao pode ser motorista"
        );

        require(valor > 0, "Valor invalido");

        uint256 id = proximoId++;

        token.safeTransferFrom(
            msg.sender,
            address(this),
            valor
        );

        corridas[id] = Corrida({
            id: id,
            passageiro: msg.sender,
            motorista: motorista,
            valor: valor,
            status: StatusCorrida.CRIADA
        });

        emit CorridaCriada(
            id,
            msg.sender,
            motorista,
            valor
        );

        return id;
    }

    // Motorista inicia a corrida.
    function iniciarCorrida(uint256 id) external {
        Corrida storage corrida = corridas[id];

        require(
            corrida.motorista == msg.sender,
            "Somente o motorista"
        );

        require(
            corrida.status == StatusCorrida.CRIADA,
            "Estado invalido"
        );

        corrida.status = StatusCorrida.EM_ANDAMENTO;

        emit CorridaIniciada(id);
    }

    // Motorista solicita a confirmacao da conclusao.
    function solicitarConclusao(uint256 id) external {
        Corrida storage corrida = corridas[id];

        require(
            corrida.motorista == msg.sender,
            "Somente o motorista"
        );

        require(
            corrida.status == StatusCorrida.EM_ANDAMENTO,
            "Corrida nao esta em andamento"
        );

        corrida.status =
            StatusCorrida.AGUARDANDO_CONFIRMACAO;

        emit ConclusaoSolicitada(id);
    }

    // Passageiro confirma a chegada e libera o pagamento.
    function confirmarConclusao(uint256 id) external {
        Corrida storage corrida = corridas[id];

        require(
            corrida.passageiro == msg.sender,
            "Somente o passageiro"
        );

        require(
            corrida.status ==
                StatusCorrida.AGUARDANDO_CONFIRMACAO,
            "Estado invalido"
        );

        corrida.status = StatusCorrida.CONCLUIDA;

        token.safeTransfer(
            corrida.motorista,
            corrida.valor
        );

        emit PagamentoLiberado(
            id,
            corrida.motorista,
            corrida.valor
        );
    }

    // Passageiro contesta a conclusao.
    function contestarCorrida(uint256 id) external {
        Corrida storage corrida = corridas[id];

        require(
            corrida.passageiro == msg.sender,
            "Somente o passageiro"
        );

        require(
            corrida.status ==
                StatusCorrida.AGUARDANDO_CONFIRMACAO,
            "Estado invalido"
        );

        corrida.status = StatusCorrida.EM_DISPUTA;

        emit DisputaAberta(id);
    }

    // Passageiro pode cancelar antes do inicio.
    function cancelarCorrida(uint256 id) external {
        Corrida storage corrida = corridas[id];

        require(
            corrida.passageiro == msg.sender,
            "Somente o passageiro"
        );

        require(
            corrida.status == StatusCorrida.CRIADA,
            "Corrida nao pode ser cancelada"
        );

        corrida.status = StatusCorrida.CANCELADA;

        token.safeTransfer(
            corrida.passageiro,
            corrida.valor
        );

        emit CorridaCancelada(id);
    }

    // Administrador resolve uma disputa.
    function resolverDisputa(
        uint256 id,
        bool motoristaRecebeu
    ) external onlyOwner {
        Corrida storage corrida = corridas[id];

        require(
            corrida.status == StatusCorrida.EM_DISPUTA,
            "Corrida nao esta em disputa"
        );

        if (motoristaRecebeu) {
            corrida.status = StatusCorrida.CONCLUIDA;

            token.safeTransfer(
                corrida.motorista,
                corrida.valor
            );
        } else {
            corrida.status = StatusCorrida.CANCELADA;

            token.safeTransfer(
                corrida.passageiro,
                corrida.valor
            );
        }

        emit DisputaResolvida(
            id,
            motoristaRecebeu
        );
    }

    // Consulta os dados completos de uma corrida.
    function consultarCorrida(
        uint256 id
    ) external view returns (Corrida memory) {
        require(
            corridas[id].id != 0,
            "Corrida inexistente"
        );

        return corridas[id];
    }
}
