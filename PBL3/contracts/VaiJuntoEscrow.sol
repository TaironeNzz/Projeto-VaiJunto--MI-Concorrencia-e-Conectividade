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
}

/// @title VaiJuntoEscrow
/// @notice Bloqueia o preço total do itinerário e paga todos os motoristas atomicamente.
/// @dev Quem recebe e quanto vêm do VaiJuntoRegistro (cadastrado pelo próprio motorista),
///      não do passageiro: ninguém consegue desviar um pagamento indicando outra carteira.
contract VaiJuntoEscrow {
    enum Status { None, Held, Paid, Cancelled }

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
    }

    IVaiJuntoToken public immutable token;
    IVaiJuntoRegistro public immutable registro;
    address public immutable governance;

    // Regras configuráveis por transação aprovada no multisig.
    uint64 public fullRefundBeforeSeconds;
    uint64 public partialRefundBeforeSeconds;
    uint16 public partialRefundBps;
    uint16 public lateRefundBps;

    mapping(bytes32 => Reservation) private reservations;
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
        Reservation storage r = reservations[reservationId];
        for (uint256 i; i < n; ++i) {
            if (driverWallets[i] == address(0) || amounts[i] == 0) revert InvalidParticipants();
            total += amounts[i];
            segmentTrecho[reservationId][i] = trechoIds[i];
            drivers[reservationId][i] = driverWallets[i];
            driverAmounts[reservationId][i] = amounts[i];
        }
        if (total == 0) revert InvalidAmount();

        // Efeitos antes da interação externa (token).
        r.passenger = msg.sender;
        r.departureAt = departureAt;
        r.createdAt = uint64(block.timestamp);
        r.segmentCount = uint16(n);
        r.totalAmount = total;
        r.status = Status.Held;
        if (!token.transferFrom(msg.sender, address(this), total)) revert TokenTransferFailed();
        emit ReservationFunded(reservationId, msg.sender, total, departureAt);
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
        if (r.completedSegments != r.segmentCount) revert NotAllSegmentsCompleted();
        if (!r.passengerConfirmed) revert PassengerNotConfirmed();

        r.status = Status.Paid;
        uint256 n = r.segmentCount;
        uint256 total = r.totalAmount;
        for (uint256 i; i < n; ++i) {
            if (!token.transfer(drivers[reservationId][i], driverAmounts[reservationId][i])) revert TokenTransferFailed();
        }
        registro.concluirItinerario(reservationId);
        emit PaymentReleased(reservationId, total, n);
    }

    /// @notice Cancelamento pelo passageiro: a política vigente no bloco em que o pedido é registrado
    /// define a devolução; a parcela retida é distribuída proporcionalmente entre os motoristas.
    function cancelReservation(bytes32 reservationId) external {
        Reservation storage r = reservations[reservationId];
        if (r.status != Status.Held) revert InvalidStatus();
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
            if (share > 0 && !token.transfer(drivers[reservationId][i], share)) revert TokenTransferFailed();
        }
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
}
