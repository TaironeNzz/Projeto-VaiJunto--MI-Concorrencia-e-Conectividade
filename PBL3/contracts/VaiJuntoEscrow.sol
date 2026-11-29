// SPDX-License-Identifier: MIT
pragma solidity 0.8.24;

interface IVaiJuntoToken {
    function transfer(address to, uint256 amount) external returns (bool);
    function transferFrom(address from, address to, uint256 amount) external returns (bool);
}

/// @title VaiJuntoEscrow
/// @notice Bloqueia o preço total do itinerário e paga todos os motoristas atomicamente.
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
    }

    IVaiJuntoToken public immutable token;
    address public immutable governance;

    bytes32 private constant EIP712_DOMAIN_TYPEHASH = keccak256(
        "EIP712Domain(string name,string version,uint256 chainId,address verifyingContract)"
    );
    bytes32 private constant DRIVER_ACCEPTANCE_TYPEHASH = keccak256(
        "DriverAcceptance(bytes32 reservationId,address passenger,address driver,uint256 amount,uint64 departureAt)"
    );
    bytes32 private constant NAME_HASH = keccak256("VAIJUNTOEscrow");
    bytes32 private constant VERSION_HASH = keccak256("1");
    uint256 private constant SECP256K1_HALF_ORDER =
        0x7fffffffffffffffffffffffffffffff5d576e7357a4501ddfe92f46681b20a0;

    // Regras configuráveis por transação aprovada no multisig.
    uint64 public fullRefundBeforeSeconds;
    uint64 public partialRefundBeforeSeconds;
    uint16 public partialRefundBps;
    uint16 public lateRefundBps;

    mapping(bytes32 => Reservation) private reservations;
    mapping(bytes32 => mapping(uint256 => address)) private drivers;
    mapping(bytes32 => mapping(uint256 => uint256)) private driverAmounts;
    mapping(bytes32 => mapping(uint256 => bool)) private segmentCompleted;

    event ReservationFunded(bytes32 indexed reservationId, address indexed passenger, uint256 totalAmount, uint64 departureAt);
    event SegmentCompleted(bytes32 indexed reservationId, address indexed driver, uint256 indexed segmentIndex);
    event PassengerConfirmed(bytes32 indexed reservationId, address indexed passenger);
    event PaymentReleased(bytes32 indexed reservationId, uint256 totalAmount, uint256 segmentCount);
    event ReservationCancelled(bytes32 indexed reservationId, address indexed passenger, uint256 refunded, uint256 retained);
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
    error InvalidDriverSignature();

    modifier onlyGovernance() {
        if (msg.sender != governance) revert NotGovernance();
        _;
    }

    constructor(
        address tokenAddress,
        address governanceAddress,
        uint64 fullRefundSeconds,
        uint64 partialRefundSeconds,
        uint16 partialRefundBpsValue,
        uint16 lateRefundBpsValue
    ) {
        if (tokenAddress == address(0) || governanceAddress == address(0)) revert InvalidParticipants();
        token = IVaiJuntoToken(tokenAddress);
        governance = governanceAddress;
        _setCancellationPolicy(fullRefundSeconds, partialRefundSeconds, partialRefundBpsValue, lateRefundBpsValue);
    }

    /// @notice O passageiro aprova previamente o escrow no token e chama esta função.
    /// @param reservationId ID único derivado da transação/itinerário no servidor de origem.
    /// @param driverWallets Carteiras dos motoristas, uma por trecho.
    /// @param amounts Valor de cada trecho, na menor unidade do token (VJT tem 18 casas).
    /// @param driverApprovals Assinatura EIP-712 de cada motorista aceitando aquele trecho e preço.
    function reserveItinerary(
        bytes32 reservationId,
        address[] calldata driverWallets,
        uint256[] calldata amounts,
        uint64 departureAt,
        bytes[] calldata driverApprovals
    ) external {
        if (reservationId == bytes32(0) || reservations[reservationId].status != Status.None) revert InvalidReservation();
        uint256 n = driverWallets.length;
        if (n == 0 || n > 16 || n != amounts.length || n != driverApprovals.length || departureAt <= block.timestamp) revert InvalidParticipants();

        uint256 total;
        for (uint256 i; i < n; ++i) {
            if (driverWallets[i] == address(0) || driverWallets[i] == msg.sender || amounts[i] == 0) revert InvalidParticipants();
            bytes32 digest = _driverAcceptanceDigest(reservationId, msg.sender, driverWallets[i], amounts[i], departureAt);
            if (_recoverSigner(digest, driverApprovals[i]) != driverWallets[i]) revert InvalidDriverSignature();
            total += amounts[i];
        }
        if (total == 0) revert InvalidAmount();
        if (!token.transferFrom(msg.sender, address(this), total)) revert TokenTransferFailed();

        Reservation storage r = reservations[reservationId];
        r.passenger = msg.sender;
        r.departureAt = departureAt;
        r.createdAt = uint64(block.timestamp);
        r.segmentCount = uint16(n);
        r.totalAmount = total;
        r.status = Status.Held;

        for (uint256 i; i < n; ++i) {
            drivers[reservationId][i] = driverWallets[i];
            driverAmounts[reservationId][i] = amounts[i];
        }
        emit ReservationFunded(reservationId, msg.sender, total, departureAt);
    }

    /// @notice Cada motorista confirma apenas o trecho que dirigiu.
    function markSegmentCompleted(bytes32 reservationId, uint256 segmentIndex) external {
        Reservation storage r = reservations[reservationId];
        if (r.status != Status.Held) revert InvalidStatus();
        if (segmentIndex >= r.segmentCount || drivers[reservationId][segmentIndex] != msg.sender) revert NotDriver();
        if (segmentCompleted[reservationId][segmentIndex]) revert AlreadyCompleted();
        segmentCompleted[reservationId][segmentIndex] = true;
        r.completedSegments += 1;
        emit SegmentCompleted(reservationId, msg.sender, segmentIndex);
    }

    /// @notice O passageiro confirma que o itinerário inteiro foi concluído.
    function confirmPassengerCompletion(bytes32 reservationId) external {
        Reservation storage r = reservations[reservationId];
        if (r.status != Status.Held) revert InvalidStatus();
        if (msg.sender != r.passenger) revert NotPassenger();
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
        emit PaymentReleased(reservationId, total, n);
    }

    /// @notice Cancelamento aplica a política vigente no bloco em que o pedido é registrado.
    /// A parcela retida é distribuída proporcionalmente entre os motoristas do itinerário.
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

        if (refund > 0 && !token.transfer(r.passenger, refund)) revert TokenTransferFailed();
        if (retained > 0) _distributeProRata(reservationId, r, retained);
        emit ReservationCancelled(reservationId, r.passenger, refund, retained);
    }

    function setCancellationPolicy(
        uint64 fullRefundSeconds,
        uint64 partialRefundSeconds,
        uint16 partialRefundBpsValue,
        uint16 lateRefundBpsValue
    ) external onlyGovernance {
        _setCancellationPolicy(fullRefundSeconds, partialRefundSeconds, partialRefundBpsValue, lateRefundBpsValue);
    }


    function _driverAcceptanceDigest(
        bytes32 reservationId,
        address passenger,
        address driver,
        uint256 amount,
        uint64 departureAt
    ) private view returns (bytes32) {
        bytes32 domainSeparator = keccak256(abi.encode(
            EIP712_DOMAIN_TYPEHASH,
            NAME_HASH,
            VERSION_HASH,
            block.chainid,
            address(this)
        ));
        bytes32 structHash = keccak256(abi.encode(
            DRIVER_ACCEPTANCE_TYPEHASH,
            reservationId,
            passenger,
            driver,
            amount,
            departureAt
        ));
        return keccak256(abi.encodePacked("\x19\x01", domainSeparator, structHash));
    }

    function _recoverSigner(bytes32 digest, bytes calldata signature) private pure returns (address signer) {
        if (signature.length != 65) revert InvalidDriverSignature();
        bytes32 r;
        bytes32 s;
        uint8 v;
        assembly {
            r := calldataload(signature.offset)
            s := calldataload(add(signature.offset, 32))
            v := byte(0, calldataload(add(signature.offset, 64)))
        }
        if (uint256(s) > SECP256K1_HALF_ORDER) revert InvalidDriverSignature();
        if (v < 27) v += 27;
        if (v != 27 && v != 28) revert InvalidDriverSignature();
        signer = ecrecover(digest, v, r, s);
        if (signer == address(0)) revert InvalidDriverSignature();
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

    function getReservation(bytes32 reservationId) external view returns (
        address passenger, uint64 departureAt, uint64 createdAt, uint16 segmentCount,
        uint16 completedSegments, uint16 refundBps, uint256 totalAmount, Status status, bool passengerConfirmed
    ) {
        Reservation storage r = reservations[reservationId];
        return (r.passenger, r.departureAt, r.createdAt, r.segmentCount, r.completedSegments,
                r.refundBps, r.totalAmount, r.status, r.passengerConfirmed);
    }

    function getSegment(bytes32 reservationId, uint256 index) external view returns (address wallet, uint256 amount, bool completed) {
        return (drivers[reservationId][index], driverAmounts[reservationId][index],
                segmentCompleted[reservationId][index]);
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
}
