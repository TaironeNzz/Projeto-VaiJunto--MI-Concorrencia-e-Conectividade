// SPDX-License-Identifier: MIT
pragma solidity 0.8.24;

/// @title VaiJuntoRegistro
/// @notice Livro-razão público dos TRECHOS e dos ITINERÁRIOS do consórcio VAIJUNTO.
///
/// O que fica registrado de forma permanente e consultável por qualquer participante:
///   - CADASTRO de trecho   (assinado pela carteira do motorista: msg.sender é o motorista);
///   - CANCELAMENTO de trecho (somente a carteira do motorista dono do trecho);
///   - RESERVA / CONCLUSÃO / CANCELAMENTO de itinerário (somente o contrato VaiJuntoEscrow,
///     que é quem move o dinheiro, pode alterá-los - nenhuma empresa tem essa permissão).
///
/// Nada pode ser editado ou apagado: toda mudança acrescenta um Evento ao histórico e o
/// contador de eventos só cresce. Os preços e as carteiras de destino dos pagamentos são os
/// registrados aqui pelo próprio motorista, de modo que o passageiro não consegue indicar
/// um recebedor diferente e nenhum servidor de empresa precisa ser confiável para isso.
contract VaiJuntoRegistro {
    enum StatusTrecho { Inexistente, Ativo, Cancelado }
    enum StatusItinerario { Inexistente, Reservado, Concluido, Cancelado }
    enum TipoEvento {
        TrechoCadastrado,     // 0
        TrechoCancelado,      // 1
        ItinerarioReservado,  // 2
        TrechoConcluido,      // 3
        ItinerarioConcluido,  // 4
        ItinerarioCancelado   // 5
    }

    struct Trecho {
        bytes32 id;
        address motorista;
        uint32 empresaId;
        uint32 idLocal;
        uint64 partidaEm;     // Unix timestamp (UTC) da partida
        uint64 cadastradoEm;
        uint64 canceladoEm;   // 0 enquanto ativo
        uint16 capacidade;
        uint16 reservados;
        uint256 preco;        // menor unidade do VJT (18 casas)
        StatusTrecho status;
        string origem;
        string destino;
    }

    struct Itinerario {
        address passageiro;
        StatusItinerario status;
        uint64 criadoEm;
        uint64 encerradoEm;
        bytes32[] trechos;
    }

    struct Evento {
        uint256 id;
        TipoEvento tipo;
        bytes32 trechoId;       // 0 quando o evento é do itinerário inteiro
        bytes32 itinerarioId;   // 0 quando o evento é só do trecho
        address autor;          // carteira que originou a operação
        uint64 timestamp;
    }

    uint256 public constant MAX_TRECHOS_POR_ITINERARIO = 16;

    address public escrow;            // definido uma única vez
    address private implantador;      // só pode vincular o escrow, e só uma vez

    mapping(bytes32 => Trecho) private trechos;
    bytes32[] private todosTrechos;
    mapping(address => bytes32[]) private trechosPorMotorista;
    mapping(bytes32 => Itinerario) private itinerarios;
    bytes32[] private todosItinerarios;
    mapping(address => bytes32[]) private itinerariosPorPassageiro;
    mapping(bytes32 => bytes32[]) private itinerariosPorTrecho;
    // passageiro já tem lugar ativo neste trecho? (impede reserva dupla on-chain)
    mapping(bytes32 => mapping(address => bool)) public passageiroNoTrecho;

    Evento[] private eventos;
    mapping(bytes32 => uint256[]) private eventosPorTrecho;
    mapping(bytes32 => uint256[]) private eventosPorItinerario;
    mapping(address => uint256[]) private eventosPorUsuario;

    event TrechoCadastrado(bytes32 indexed trechoId, address indexed motorista, uint32 empresaId, uint32 idLocal,
        string origem, string destino, uint64 partidaEm, uint16 capacidade, uint256 preco);
    event TrechoCancelado(bytes32 indexed trechoId, address indexed motorista);
    event ItinerarioReservado(bytes32 indexed itinerarioId, address indexed passageiro, uint256 trechos);
    event TrechoConcluido(bytes32 indexed itinerarioId, bytes32 indexed trechoId, address indexed motorista);
    event ItinerarioConcluido(bytes32 indexed itinerarioId, address indexed passageiro);
    event ItinerarioCancelado(bytes32 indexed itinerarioId, address indexed autor);
    event EscrowVinculado(address escrow);

    error SomenteEscrow();
    error SomenteImplantador();
    error EscrowJaVinculado();
    error DadosInvalidos();
    error TrechoJaExiste();
    error TrechoInexistente();
    error NaoEhOMotorista();
    error TrechoNaoAtivo();
    error TrechoLotado();
    error TrechoJaPartiu();
    error ItinerarioInvalido();
    error ReservaDuplicada();
    error MotoristaNaoPodeSerPassageiro();

    modifier somenteEscrow() {
        if (msg.sender != escrow) revert SomenteEscrow();
        _;
    }

    constructor() {
        implantador = msg.sender;
    }

    /// @notice Liga o contrato de escrow uma única vez; depois disso o implantador perde qualquer poder.
    function vincularEscrow(address escrowAddress) external {
        if (msg.sender != implantador) revert SomenteImplantador();
        if (escrow != address(0)) revert EscrowJaVinculado();
        if (escrowAddress == address(0)) revert DadosInvalidos();
        escrow = escrowAddress;
        implantador = address(0);
        emit EscrowVinculado(escrowAddress);
    }

    // ------------------------------------------------------------------ trechos

    /// @notice Identificador determinístico: o servidor de qualquer empresa o calcula sem consultar a cadeia.
    function calcularTrechoId(uint32 empresaId, uint32 idLocal, address motorista) public pure returns (bytes32) {
        return keccak256(abi.encode(empresaId, idLocal, motorista));
    }

    /// @notice CADASTRO do trecho. msg.sender passa a ser o motorista e o destinatário dos pagamentos.
    function registrarTrecho(
        uint32 empresaId,
        uint32 idLocal,
        string calldata origem,
        string calldata destino,
        uint64 partidaEm,
        uint16 capacidade,
        uint256 preco
    ) external returns (bytes32 id) {
        if (empresaId == 0 || capacidade == 0 || preco == 0 || partidaEm <= block.timestamp) revert DadosInvalidos();
        if (bytes(origem).length == 0 || bytes(origem).length > 64) revert DadosInvalidos();
        if (bytes(destino).length == 0 || bytes(destino).length > 64) revert DadosInvalidos();

        id = calcularTrechoId(empresaId, idLocal, msg.sender);
        if (trechos[id].status != StatusTrecho.Inexistente) revert TrechoJaExiste();

        Trecho storage t = trechos[id];
        t.id = id;
        t.motorista = msg.sender;
        t.empresaId = empresaId;
        t.idLocal = idLocal;
        t.partidaEm = partidaEm;
        t.cadastradoEm = uint64(block.timestamp);
        t.capacidade = capacidade;
        t.preco = preco;
        t.status = StatusTrecho.Ativo;
        t.origem = origem;
        t.destino = destino;

        todosTrechos.push(id);
        trechosPorMotorista[msg.sender].push(id);
        _evento(TipoEvento.TrechoCadastrado, id, bytes32(0), msg.sender, msg.sender);
        emit TrechoCadastrado(id, msg.sender, empresaId, idLocal, origem, destino, partidaEm, capacidade, preco);
    }

    /// @notice CANCELAMENTO do trecho, somente pelo motorista. Os passageiros que já tinham reserva
    /// recebem reembolso integral pelo escrow (cancelarPorTrechoCancelado), sem depender de empresa alguma.
    function cancelarTrecho(bytes32 id) external {
        Trecho storage t = trechos[id];
        if (t.status == StatusTrecho.Inexistente) revert TrechoInexistente();
        if (t.motorista != msg.sender) revert NaoEhOMotorista();
        if (t.status != StatusTrecho.Ativo) revert TrechoNaoAtivo();
        t.status = StatusTrecho.Cancelado;
        t.canceladoEm = uint64(block.timestamp);
        _evento(TipoEvento.TrechoCancelado, id, bytes32(0), msg.sender, msg.sender);
        emit TrechoCancelado(id, msg.sender);
    }

    // ------------------------------------------------------------ itinerários (escrow)

    /// @notice Registra a reserva do itinerário, ocupa um assento em cada trecho e devolve ao escrow
    /// quem deve receber e quanto. Reverte se algum trecho não estiver ativo, lotado ou já partido.
    function reservarItinerario(bytes32 itinerarioId, address passageiro, bytes32[] calldata ids)
        external somenteEscrow
        returns (address[] memory motoristas, uint256[] memory precos, uint64 primeiraPartida)
    {
        uint256 n = ids.length;
        if (itinerarioId == bytes32(0) || itinerarios[itinerarioId].status != StatusItinerario.Inexistente) revert ItinerarioInvalido();
        if (n == 0 || n > MAX_TRECHOS_POR_ITINERARIO) revert ItinerarioInvalido();

        motoristas = new address[](n);
        precos = new uint256[](n);
        primeiraPartida = type(uint64).max;

        Itinerario storage it = itinerarios[itinerarioId];
        for (uint256 i; i < n; ++i) {
            for (uint256 j; j < i; ++j) if (ids[j] == ids[i]) revert ItinerarioInvalido();
            Trecho storage t = trechos[ids[i]];
            if (t.status == StatusTrecho.Inexistente) revert TrechoInexistente();
            if (t.status != StatusTrecho.Ativo) revert TrechoNaoAtivo();
            if (t.partidaEm <= block.timestamp) revert TrechoJaPartiu();
            if (t.reservados >= t.capacidade) revert TrechoLotado();
            if (t.motorista == passageiro) revert MotoristaNaoPodeSerPassageiro();
            if (passageiroNoTrecho[ids[i]][passageiro]) revert ReservaDuplicada();

            passageiroNoTrecho[ids[i]][passageiro] = true;
            t.reservados += 1;
            motoristas[i] = t.motorista;
            precos[i] = t.preco;
            if (t.partidaEm < primeiraPartida) primeiraPartida = t.partidaEm;
            it.trechos.push(ids[i]);
            itinerariosPorTrecho[ids[i]].push(itinerarioId);
        }
        it.passageiro = passageiro;
        it.status = StatusItinerario.Reservado;
        it.criadoEm = uint64(block.timestamp);
        todosItinerarios.push(itinerarioId);
        itinerariosPorPassageiro[passageiro].push(itinerarioId);
        _evento(TipoEvento.ItinerarioReservado, bytes32(0), itinerarioId, passageiro, passageiro);
        emit ItinerarioReservado(itinerarioId, passageiro, n);
    }

    function registrarTrechoConcluido(bytes32 itinerarioId, bytes32 trechoId, address motorista) external somenteEscrow {
        _evento(TipoEvento.TrechoConcluido, trechoId, itinerarioId, motorista, motorista);
        emit TrechoConcluido(itinerarioId, trechoId, motorista);
    }

    function concluirItinerario(bytes32 itinerarioId) external somenteEscrow {
        Itinerario storage it = itinerarios[itinerarioId];
        if (it.status != StatusItinerario.Reservado) revert ItinerarioInvalido();
        it.status = StatusItinerario.Concluido;
        it.encerradoEm = uint64(block.timestamp);
        _evento(TipoEvento.ItinerarioConcluido, bytes32(0), itinerarioId, it.passageiro, it.passageiro);
        emit ItinerarioConcluido(itinerarioId, it.passageiro);
    }

    /// @notice Cancela o itinerário e devolve os assentos. `autor` é quem pediu (passageiro ou motorista).
    function cancelarItinerario(bytes32 itinerarioId, address autor) external somenteEscrow {
        Itinerario storage it = itinerarios[itinerarioId];
        if (it.status != StatusItinerario.Reservado) revert ItinerarioInvalido();
        it.status = StatusItinerario.Cancelado;
        it.encerradoEm = uint64(block.timestamp);
        for (uint256 i; i < it.trechos.length; ++i) {
            Trecho storage t = trechos[it.trechos[i]];
            if (t.reservados > 0) t.reservados -= 1;
            passageiroNoTrecho[it.trechos[i]][it.passageiro] = false;
        }
        _evento(TipoEvento.ItinerarioCancelado, bytes32(0), itinerarioId, autor, it.passageiro);
        emit ItinerarioCancelado(itinerarioId, autor);
    }

    // ---------------------------------------------------------------- consultas

    function getTrecho(bytes32 id) external view returns (Trecho memory) {
        if (trechos[id].status == StatusTrecho.Inexistente) revert TrechoInexistente();
        return trechos[id];
    }

    /// @dev Visão enxuta usada pelo escrow e pelo servidor (sem strings).
    function resumoTrecho(bytes32 id) external view returns (
        address motorista, uint64 partidaEm, uint64 canceladoEm, uint16 capacidade,
        uint16 reservados, uint256 preco, StatusTrecho status
    ) {
        Trecho storage t = trechos[id];
        return (t.motorista, t.partidaEm, t.canceladoEm, t.capacidade, t.reservados, t.preco, t.status);
    }

    function getItinerario(bytes32 id) external view returns (
        address passageiro, StatusItinerario status, uint64 criadoEm, uint64 encerradoEm, bytes32[] memory ids
    ) {
        Itinerario storage it = itinerarios[id];
        if (it.status == StatusItinerario.Inexistente) revert ItinerarioInvalido();
        return (it.passageiro, it.status, it.criadoEm, it.encerradoEm, it.trechos);
    }

    /// @dev Empresa declarada pelo motorista no cadastro do trecho (o escrow a usa para achar a carteira da empresa).
    function empresaDoTrecho(bytes32 id) external view returns (uint32) { return trechos[id].empresaId; }

    function statusItinerario(bytes32 id) external view returns (StatusItinerario) { return itinerarios[id].status; }

    function totalTrechos() external view returns (uint256) { return todosTrechos.length; }
    function trechoPorIndice(uint256 i) external view returns (bytes32) { return todosTrechos[i]; }
    function totalItinerarios() external view returns (uint256) { return todosItinerarios.length; }
    function itinerarioPorIndice(uint256 i) external view returns (bytes32) { return todosItinerarios[i]; }

    function trechosDoMotorista(address motorista) external view returns (bytes32[] memory) { return trechosPorMotorista[motorista]; }
    function itinerariosDoPassageiro(address passageiro) external view returns (bytes32[] memory) { return itinerariosPorPassageiro[passageiro]; }
    function itinerariosDoTrecho(bytes32 id) external view returns (bytes32[] memory) { return itinerariosPorTrecho[id]; }

    function totalEventos() external view returns (uint256) { return eventos.length; }
    function getEvento(uint256 i) external view returns (Evento memory) { return eventos[i]; }
    function eventosDoTrecho(bytes32 id) external view returns (uint256[] memory) { return eventosPorTrecho[id]; }
    function eventosDoItinerario(bytes32 id) external view returns (uint256[] memory) { return eventosPorItinerario[id]; }
    function eventosDoUsuario(address u) external view returns (uint256[] memory) { return eventosPorUsuario[u]; }

    // ----------------------------------------------------------------- interno

    function _evento(TipoEvento tipo, bytes32 trechoId, bytes32 itinerarioId, address autor, address afetado) private {
        uint256 id = eventos.length;
        eventos.push(Evento(id, tipo, trechoId, itinerarioId, autor, uint64(block.timestamp)));
        if (trechoId != bytes32(0)) eventosPorTrecho[trechoId].push(id);
        if (itinerarioId != bytes32(0)) eventosPorItinerario[itinerarioId].push(id);
        eventosPorUsuario[autor].push(id);
        if (afetado != autor) eventosPorUsuario[afetado].push(id);
    }
}
