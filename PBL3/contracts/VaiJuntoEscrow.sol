// SPDX-License-Identifier: MIT
pragma solidity 0.8.24;

interface IVaiJuntoToken {
    function transfer(address to, uint256 amount) external returns (bool);
    function transferFrom(address from, address to, uint256 amount) external returns (bool);
}

interface IVaiJuntoRegistro {
    function reservarItinerario(bytes32 itinerarioId, address passageiro, bytes32[] calldata ids)
        external returns (address[] memory motoristas, uint256[] memory precos, uint64 primeiraPartida);
    function registrarTrechoConcluido(bytes32 itinerarioId, bytes32 trechoId, address motorista) external;
    function concluirItinerario(bytes32 itinerarioId) external;
    function cancelarItinerario(bytes32 itinerarioId, address autor) external;
    function resumoTrecho(bytes32 id) external view returns (
        address motorista, uint64 partidaEm, uint64 canceladoEm, uint16 capacidade,
        uint16 reservados, uint256 preco, uint8 status
    );
    function empresaDoTrecho(bytes32 id) external view returns (uint32);
}

/// @title VaiJuntoEscrow
/// @notice Bloqueia o preço total do itinerário e paga todos os motoristas atomicamente.
/// @dev Quem recebe e quanto vêm do VaiJuntoRegistro (cadastrado pelo próprio motorista),
///      não do passageiro: ninguém consegue desviar um pagamento indicando outra carteira.
///
///      PAGAMENTO À EMPRESA (opt-in por governança): quando o consórcio registra a carteira de uma empresa
///      (`definirCarteiraEmpresa`), o valor do trecho vai para a carteira da EMPRESA do motorista e o contrato
///      grava, trecho a trecho, o repasse devido ao motorista. O repasse (`repassar`) é executado pela rede
///      (qualquer pessoa pode acioná-lo, usando a autorização `approve` que a empresa deu ao escrow) e fica
///      registrado: o motorista e qualquer auditor veem se o repasse foi feito, sem depender de relatório da empresa.
///
///      SAÍDAS DE EMERGÊNCIA (sem depender de ninguém): `encerrarPorPrazo` (passageiro silencioso ou motorista
///      ausente), `contestar` + `resolverDisputa` (arbitragem do multisig do consórcio).
contract VaiJuntoEscrow {
    // Settled = encerrada por prazo com parte dos trechos não concluídos, ou por decisão de disputa.
    enum Status { None, Held, Paid, Cancelled, Settled }

    struct Reservation {
        address passenger;
        uint64 departureAt;
        uint64 createdAt;
        uint16 segmentCount;
        uint16 completedSegments;
        uint16 refundBps;
        uint256 totalAmount;
        Status status;
        bool passengerConfirmed;
        address cancelledBy;   // carteira responsável pelo cancelamento (passageiro ou motorista)
        uint64 cancelledAt;    // instante do fato gerador do cancelamento
        uint64 lastDepartureAt; // partida do último trecho (base do prazo de encerramento)
        bool disputed;         // passageiro contestou a conclusão: só a governança resolve
    }

    IVaiJuntoToken public immutable token;
    IVaiJuntoRegistro public immutable registro;
    address public immutable governance;

    // Regras configuráveis por transação aprovada no multisig.
    uint64 public fullRefundBeforeSeconds;
    uint64 public partialRefundBeforeSeconds;
    uint16 public partialRefundBps;
    uint16 public lateRefundBps;

    // Prazo após a partida do último trecho para o passageiro confirmar/contestar e os motoristas concluírem.
    uint64 public janelaPosViagem = 72 hours;
    // Se verdadeiro, todo trecho precisa pertencer a uma empresa com carteira registrada (impede contornar a empresa).
    bool public exigirEmpresa;
    mapping(uint32 => address) public carteiraEmpresa;

    mapping(bytes32 => Reservation) private reservations;
    mapping(bytes32 => mapping(uint256 => address)) private payees;        // quem recebe (empresa ou motorista)
    mapping(bytes32 => mapping(uint256 => uint256)) private repasseValor;  // valor pago à empresa que ela deve repassar
    mapping(bytes32 => mapping(uint256 => bool)) private repassado;
    mapping(bytes32 => mapping(uint256 => bytes32)) private segmentTrecho;
    mapping(bytes32 => mapping(uint256 => address)) private drivers;
    mapping(bytes32 => mapping(uint256 => uint256)) private driverAmounts;
    mapping(bytes32 => mapping(uint256 => bool)) private segmentCompleted;

    event ReservationFunded(bytes32 indexed reservationId, address indexed passenger, uint256 totalAmount, uint64 departureAt);
    event SegmentCompleted(bytes32 indexed reservationId, address indexed driver, uint256 indexed segmentIndex);
    event PassengerConfirmed(bytes32 indexed reservationId, address indexed passenger);
    event PaymentReleased(bytes32 indexed reservationId, uint256 totalAmount, uint256 segmentCount);
    event ReservationCancelled(bytes32 indexed reservationId, address indexed passenger, uint256 refunded, uint256 retained);
    event ReservationCancelledByDriver(bytes32 indexed reservationId, address indexed driver, uint256 refunded);
    event ReservationDisputed(bytes32 indexed reservationId, address indexed passenger);
    event DisputeResolved(bytes32 indexed reservationId, uint16 refundBps, uint256 refunded, uint256 paidToDrivers);
    event ReservationSettledByDeadline(bytes32 indexed reservationId, uint256 paidToDrivers, uint256 refunded);
    event RepasseDevido(bytes32 indexed reservationId, uint256 indexed segmentIndex, address indexed empresa, address motorista, uint256 valor);
    event RepassePago(bytes32 indexed reservationId, uint256 indexed segmentIndex, address indexed motorista, address empresa, uint256 valor);
    event CarteiraEmpresaDefinida(uint32 indexed empresaId, address carteira);
    event ExigirEmpresaAlterado(bool exigir);
    event JanelaPosViagemAlterada(uint64 segundos);
    event CancellationPolicyChanged(uint64 fullRefundBeforeSeconds, uint64 partialRefundBeforeSeconds, uint16 partialRefundBps, uint16 lateRefundBps);

    error NotGovernance();
    error InvalidReservation();
    error InvalidParticipants();
    error InvalidAmount();
    error InvalidStatus();
    error NotPassenger();
    error NotDriver();
    error AlreadyCompleted();
    error NotAllSegmentsCompleted();
    error PassengerNotConfirmed();
    error TokenTransferFailed();
    error InvalidPolicy();
    error TooEarly();
    error NoCancelledSegment();
    error Disputed();
    error EmpresaNaoRegistrada();
    error RepasseIndevido();

    modifier onlyGovernance() {
        if (msg.sender != governance) revert NotGovernance();
        _;
    }

    constructor(
        address tokenAddress,
        address registroAddress,
        address governanceAddress,
        uint64 fullRefundSeconds,
        uint64 partialRefundSeconds,
        uint16 partialRefundBpsValue,
        uint16 lateRefundBpsValue
    ) {
        if (tokenAddress == address(0) || registroAddress == address(0) || governanceAddress == address(0)) revert InvalidParticipants();
        token = IVaiJuntoToken(tokenAddress);
        registro = IVaiJuntoRegistro(registroAddress);
        governance = governanceAddress;
        _setCancellationPolicy(fullRefundSeconds, partialRefundSeconds, partialRefundBpsValue, lateRefundBpsValue);
    }

    /// @notice O passageiro aprova previamente o escrow no token e chama esta função.
    /// @param reservationId ID único derivado da transação/itinerário no servidor de origem.
    /// @param trechoIds Trechos (cadastrados no VaiJuntoRegistro) que compõem o itinerário, na ordem da viagem.
    /// O registro verifica trecho ativo, assento livre e devolve motorista e preço de cada um.
    function reserveItinerary(bytes32 reservationId, bytes32[] calldata trechoIds) external {
        if (reservationId == bytes32(0) || reservations[reservationId].status != Status.None) revert InvalidReservation();
        uint256 n = trechoIds.length;
        if (n == 0 || n > 16) revert InvalidParticipants();

        (address[] memory driverWallets, uint256[] memory amounts, uint64 departureAt) =
            registro.reservarItinerario(reservationId, msg.sender, trechoIds);

        uint256 total;
        uint64 ultimaPartida;
        for (uint256 i; i < n; ++i) {
            total += amounts[i];
            uint64 partida = _registrarSegmento(reservationId, i, trechoIds[i], driverWallets[i], amounts[i]);
            if (partida > ultimaPartida) ultimaPartida = partida;
        }
        if (total == 0) revert InvalidAmount();

        // Efeitos antes da interação externa (token).
        Reservation storage r = reservations[reservationId];
        r.passenger = msg.sender;
        r.departureAt = departureAt;
        r.lastDepartureAt = ultimaPartida;
        r.createdAt = uint64(block.timestamp);
        r.segmentCount = uint16(n);
        r.totalAmount = total;
        r.status = Status.Held;
        if (!token.transferFrom(msg.sender, address(this), total)) revert TokenTransferFailed();
        emit ReservationFunded(reservationId, msg.sender, total, departureAt);
    }

    /// @dev Grava o segmento e decide QUEM recebe: a carteira da empresa do motorista (se registrada) ou o próprio motorista.
    function _registrarSegmento(bytes32 reservationId, uint256 i, bytes32 trechoId, address motorista, uint256 valor)
        private returns (uint64 partida)
    {
        if (motorista == address(0) || valor == 0) revert InvalidParticipants();
        address pagador = carteiraEmpresa[registro.empresaDoTrecho(trechoId)];
        if (pagador == address(0)) {
            if (exigirEmpresa) revert EmpresaNaoRegistrada();
            pagador = motorista;
        }
        segmentTrecho[reservationId][i] = trechoId;
        drivers[reservationId][i] = motorista;
        driverAmounts[reservationId][i] = valor;
        payees[reservationId][i] = pagador;
        (, partida,,,,,) = registro.resumoTrecho(trechoId);
    }

    /// @dev Paga o segmento a quem de direito. Se foi à empresa, registra o repasse devido ao motorista.
    function _pagar(bytes32 reservationId, uint256 i, uint256 valor) private {
        if (valor == 0) return;
        address to = payees[reservationId][i];
        if (!token.transfer(to, valor)) revert TokenTransferFailed();
        address motorista = drivers[reservationId][i];
        if (to != motorista) {
            repasseValor[reservationId][i] += valor;
            emit RepasseDevido(reservationId, i, to, motorista, valor);
        }
    }

    /// @notice Cada motorista confirma apenas o trecho que dirigiu (e só depois da partida daquele trecho).
    function markSegmentCompleted(bytes32 reservationId, uint256 segmentIndex) external {
        Reservation storage r = reservations[reservationId];
        if (r.status != Status.Held) revert InvalidStatus();
        if (segmentIndex >= r.segmentCount || drivers[reservationId][segmentIndex] != msg.sender) revert NotDriver();
        if (segmentCompleted[reservationId][segmentIndex]) revert AlreadyCompleted();
        (, uint64 partida,,,,,) = registro.resumoTrecho(segmentTrecho[reservationId][segmentIndex]);
        if (block.timestamp < partida) revert TooEarly();
        segmentCompleted[reservationId][segmentIndex] = true;
        r.completedSegments += 1;
        registro.registrarTrechoConcluido(reservationId, segmentTrecho[reservationId][segmentIndex], msg.sender);
        emit SegmentCompleted(reservationId, msg.sender, segmentIndex);
    }

    /// @notice O passageiro confirma que o itinerário inteiro foi concluído (só depois da partida).
    function confirmPassengerCompletion(bytes32 reservationId) external {
        Reservation storage r = reservations[reservationId];
        if (r.status != Status.Held) revert InvalidStatus();
        if (r.disputed) revert Disputed();
        if (msg.sender != r.passenger) revert NotPassenger();
        if (block.timestamp < r.departureAt) revert TooEarly();
        if (!r.passengerConfirmed) {
            r.passengerConfirmed = true;
            emit PassengerConfirmed(reservationId, msg.sender);
        }
    }

    /// @notice Qualquer participante pode acionar o pagamento depois das confirmações.
    /// @dev Todas as transferências ocorrem na mesma transação EVM: ou todas são concluídas ou nenhuma.
    function releasePayment(bytes32 reservationId) external {
        Reservation storage r = reservations[reservationId];
        if (r.status != Status.Held) revert InvalidStatus();
        if (r.disputed) revert Disputed();
        if (r.completedSegments != r.segmentCount) revert NotAllSegmentsCompleted();
        if (!r.passengerConfirmed) revert PassengerNotConfirmed();

        r.status = Status.Paid;
        uint256 n = r.segmentCount;
        uint256 total = r.totalAmount;
        for (uint256 i; i < n; ++i) {
            _pagar(reservationId, i, driverAmounts[reservationId][i]);
        }
        registro.concluirItinerario(reservationId);
        emit PaymentReleased(reservationId, total, n);
    }

    /// @notice Cancelamento pelo passageiro: a política vigente no bloco em que o pedido é registrado
    /// define a devolução; a parcela retida é distribuída proporcionalmente entre os motoristas.
    function cancelReservation(bytes32 reservationId) external {
        Reservation storage r = reservations[reservationId];
        if (r.status != Status.Held) revert InvalidStatus();
        if (r.disputed) revert Disputed();
        if (msg.sender != r.passenger) revert NotPassenger();

        uint16 refundBps = _refundBps(r.departureAt);
        uint256 total = r.totalAmount;
        uint256 refund = (total * refundBps) / 10000;
        uint256 retained = total - refund;
        r.status = Status.Cancelled;
        r.refundBps = refundBps;
        r.cancelledBy = msg.sender;
        r.cancelledAt = uint64(block.timestamp);

        registro.cancelarItinerario(reservationId, msg.sender);
        if (refund > 0 && !token.transfer(r.passenger, refund)) revert TokenTransferFailed();
        if (retained > 0) _distributeProRata(reservationId, r, retained);
        emit ReservationCancelled(reservationId, r.passenger, refund, retained);
    }

    /// @notice Se o motorista cancelou um trecho do itinerário no registro, qualquer pessoa (inclusive o
    /// servidor de uma empresa) pode acionar o reembolso INTEGRAL ao passageiro. Quem decide é a rede.
    function cancelarPorTrechoCancelado(bytes32 reservationId) external {
        Reservation storage r = reservations[reservationId];
        if (r.status != Status.Held) revert InvalidStatus();

        address culpado;
        uint64 quando;
        for (uint256 i; i < r.segmentCount; ++i) {
            (address motorista,, uint64 canceladoEm,,,, uint8 st) = registro.resumoTrecho(segmentTrecho[reservationId][i]);
            if (st == 2 /* Cancelado */) {
                if (culpado == address(0) || canceladoEm < quando) { culpado = motorista; quando = canceladoEm; }
            }
        }
        if (culpado == address(0)) revert NoCancelledSegment();

        uint256 total = r.totalAmount;
        r.status = Status.Cancelled;
        r.refundBps = 10000;
        r.cancelledBy = culpado;
        r.cancelledAt = quando;
        registro.cancelarItinerario(reservationId, culpado);
        if (!token.transfer(r.passenger, total)) revert TokenTransferFailed();
        emit ReservationCancelledByDriver(reservationId, culpado, total);
    }

    function setCancellationPolicy(
        uint64 fullRefundSeconds,
        uint64 partialRefundSeconds,
        uint16 partialRefundBpsValue,
        uint16 lateRefundBpsValue
    ) external onlyGovernance {
        _setCancellationPolicy(fullRefundSeconds, partialRefundSeconds, partialRefundBpsValue, lateRefundBpsValue);
    }

    function _setCancellationPolicy(uint64 fullRefundSeconds, uint64 partialRefundSeconds, uint16 partialBps, uint16 lateBps) private {
        if (fullRefundSeconds <= partialRefundSeconds || partialBps > 10000 || lateBps > partialBps) revert InvalidPolicy();
        fullRefundBeforeSeconds = fullRefundSeconds;
        partialRefundBeforeSeconds = partialRefundSeconds;
        partialRefundBps = partialBps;
        lateRefundBps = lateBps;
        emit CancellationPolicyChanged(fullRefundSeconds, partialRefundSeconds, partialBps, lateBps);
    }

    function _refundBps(uint64 departureAt) private view returns (uint16) {
        uint256 remaining = departureAt > block.timestamp ? departureAt - block.timestamp : 0;
        if (remaining >= fullRefundBeforeSeconds) return 10000;
        if (remaining >= partialRefundBeforeSeconds) return partialRefundBps;
        return lateRefundBps;
    }

    function _distributeProRata(bytes32 reservationId, Reservation storage r, uint256 amount) private {
        uint256 distributed;
        for (uint256 i; i < r.segmentCount; ++i) {
            uint256 share = i + 1 == r.segmentCount
                ? amount - distributed
                : (amount * driverAmounts[reservationId][i]) / r.totalAmount;
            distributed += share;
            _pagar(reservationId, i, share);
        }
    }

    // ------------------------------------------------------------------ repasse às empresas

    /// @notice Executa o repasse de um segmento pago à EMPRESA: debita a carteira da empresa (que autorizou o escrow
    /// com `approve` no token) e credita o motorista. Qualquer pessoa pode acionar; só ocorre uma vez por segmento.
    function repassar(bytes32 reservationId, uint256 segmentIndex) external {
        uint256 valor = repasseValor[reservationId][segmentIndex];
        if (valor == 0 || repassado[reservationId][segmentIndex]) revert RepasseIndevido();
        repassado[reservationId][segmentIndex] = true;
        address empresa = payees[reservationId][segmentIndex];
        address motorista = drivers[reservationId][segmentIndex];
        if (!token.transferFrom(empresa, motorista, valor)) revert TokenTransferFailed();
        emit RepassePago(reservationId, segmentIndex, motorista, empresa, valor);
    }

    // ------------------------------------------------------- saídas de emergência (sem depender de ninguém)

    /// @notice Encerra por prazo, `janelaPosViagem` depois da partida do último trecho. Quem concluiu o trecho é pago;
    /// o valor dos trechos NÃO concluídos (motorista ausente) volta ao passageiro. Se o passageiro ficou em silêncio
    /// e todos concluíram, todos são pagos. Qualquer pessoa pode acionar. Não vale se o passageiro contestou.
    function encerrarPorPrazo(bytes32 reservationId) external {
        Reservation storage r = reservations[reservationId];
        if (r.status != Status.Held) revert InvalidStatus();
        if (r.disputed) revert Disputed();
        if (block.timestamp < uint256(r.lastDepartureAt) + janelaPosViagem) revert TooEarly();

        uint256 n = r.segmentCount;
        bool todos = r.completedSegments == n;
        r.status = todos ? Status.Paid : Status.Settled;
        uint256 devolver;
        for (uint256 i; i < n; ++i) {
            if (segmentCompleted[reservationId][i]) _pagar(reservationId, i, driverAmounts[reservationId][i]);
            else devolver += driverAmounts[reservationId][i];
        }
        registro.concluirItinerario(reservationId);
        if (devolver > 0 && !token.transfer(r.passenger, devolver)) revert TokenTransferFailed();
        emit ReservationSettledByDeadline(reservationId, r.totalAmount - devolver, devolver);
        if (todos) emit PaymentReleased(reservationId, r.totalAmount, n);
    }

    /// @notice O passageiro contesta a conclusão (depois da partida). Trava a liberação automática; o multisig do
    /// consórcio decide com `resolverDisputa`.
    function contestar(bytes32 reservationId) external {
        Reservation storage r = reservations[reservationId];
        if (r.status != Status.Held || r.disputed) revert InvalidStatus();
        if (msg.sender != r.passenger) revert NotPassenger();
        if (block.timestamp < r.departureAt) revert TooEarly();
        r.disputed = true;
        emit ReservationDisputed(reservationId, msg.sender);
    }

    /// @notice Decisão da governança (multisig) sobre uma disputa: `refundBps` volta ao passageiro; o resto é dividido
    /// entre os motoristas proporcionalmente ao preço de cada trecho.
    function resolverDisputa(bytes32 reservationId, uint16 refundBps) external onlyGovernance {
        Reservation storage r = reservations[reservationId];
        if (r.status != Status.Held || !r.disputed) revert InvalidStatus();
        if (refundBps > 10000) revert InvalidPolicy();
        uint256 total = r.totalAmount;
        uint256 refund = (total * refundBps) / 10000;
        r.status = Status.Settled;
        r.refundBps = refundBps;
        registro.concluirItinerario(reservationId);
        if (refund > 0 && !token.transfer(r.passenger, refund)) revert TokenTransferFailed();
        if (total > refund) _distributeProRata(reservationId, r, total - refund);
        emit DisputeResolved(reservationId, refundBps, refund, total - refund);
    }

    // ------------------------------------------------------------ governança (multisig)

    /// @notice Registra a carteira que recebe os pagamentos dos motoristas da empresa.
    function definirCarteiraEmpresa(uint32 empresaId, address carteira) external onlyGovernance {
        if (empresaId == 0 || carteira == address(0)) revert InvalidParticipants();
        carteiraEmpresa[empresaId] = carteira;
        emit CarteiraEmpresaDefinida(empresaId, carteira);
    }

    /// @notice Passa a exigir que todo trecho pertença a uma empresa com carteira registrada.
    function setExigirEmpresa(bool exigir) external onlyGovernance {
        exigirEmpresa = exigir;
        emit ExigirEmpresaAlterado(exigir);
    }

    function setJanelaPosViagem(uint64 segundos) external onlyGovernance {
        if (segundos < 1 hours) revert InvalidPolicy();
        janelaPosViagem = segundos;
        emit JanelaPosViagemAlterada(segundos);
    }

    // ------------------------------------------------------------------ consultas

    function getReservation(bytes32 reservationId) external view returns (
        address passenger, uint64 departureAt, uint64 createdAt, uint16 segmentCount_,
        uint16 completedSegments, uint16 refundBps, uint256 totalAmount, Status status, bool passengerConfirmed
    ) {
        Reservation storage r = reservations[reservationId];
        return (r.passenger, r.departureAt, r.createdAt, r.segmentCount, r.completedSegments,
                r.refundBps, r.totalAmount, r.status, r.passengerConfirmed);
    }

    function getSegment(bytes32 reservationId, uint256 index) external view returns (
        address wallet, uint256 amount, bool completed, bytes32 trechoId
    ) {
        return (drivers[reservationId][index], driverAmounts[reservationId][index],
                segmentCompleted[reservationId][index], segmentTrecho[reservationId][index]);
    }

    /// @dev Usado pelo contrato de reputação para derivar cancelamentos tardios sem confiar em ninguém.
    function cancelInfo(bytes32 reservationId) external view returns (
        address cancelledBy, uint64 cancelledAt, uint64 departureAt, uint16 refundBps
    ) {
        Reservation storage r = reservations[reservationId];
        return (r.cancelledBy, r.cancelledAt, r.departureAt, r.refundBps);
    }

    function isParticipant(bytes32 reservationId, address account) external view returns (bool) {
        Reservation storage r = reservations[reservationId];
        if (r.status == Status.None) return false;
        if (account == r.passenger) return true;
        for (uint256 i; i < r.segmentCount; ++i) if (drivers[reservationId][i] == account) return true;
        return false;
    }

    function passengerOf(bytes32 reservationId) external view returns (address) { return reservations[reservationId].passenger; }
    function segmentCount(bytes32 reservationId) external view returns (uint256) { return reservations[reservationId].segmentCount; }
    function driverAt(bytes32 reservationId, uint256 index) external view returns (address) { return drivers[reservationId][index]; }
    function statusOf(bytes32 reservationId) external view returns (uint8) { return uint8(reservations[reservationId].status); }
    function departureOf(bytes32 reservationId) external view returns (uint64) { return reservations[reservationId].departureAt; }

    /// @notice Quem recebeu/receberá o segmento, o repasse devido ao motorista e se já foi feito.
    function getRepasse(bytes32 reservationId, uint256 index) external view returns (
        address recebedor, address motorista, uint256 valorRepassar, bool repassadoAoMotorista
    ) {
        return (payees[reservationId][index], drivers[reservationId][index],
                repasseValor[reservationId][index], repassado[reservationId][index]);
    }

    /// @notice Prazos e disputa (a função getReservation foi mantida intacta por compatibilidade).
    function getPrazos(bytes32 reservationId) external view returns (uint64 ultimaPartida, uint64 encerravelEm, bool contestada) {
        Reservation storage r = reservations[reservationId];
        return (r.lastDepartureAt, r.lastDepartureAt + janelaPosViagem, r.disputed);
    }
}
