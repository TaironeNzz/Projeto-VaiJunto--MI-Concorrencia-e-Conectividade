// SPDX-License-Identifier: MIT
pragma solidity 0.8.24;

interface IVaiJuntoEscrowView {
    function isParticipant(bytes32 reservationId, address account) external view returns (bool);
    function passengerOf(bytes32 reservationId) external view returns (address);
    function segmentCount(bytes32 reservationId) external view returns (uint256);
    function driverAt(bytes32 reservationId, uint256 index) external view returns (address);
    function statusOf(bytes32 reservationId) external view returns (uint8);
}

/// @title VaiJuntoReputation
/// @notice Histórico append-only de avaliações e ocorrências associadas a itinerários.
/// @dev Evidências/documentos ficam fora da cadeia; apenas seu hash é registrado on-chain.
contract VaiJuntoReputation {
    enum RecordType { Review, NoShow, LateCancellation, Complaint }

    struct Record {
        uint256 id;
        bytes32 reservationId;
        address actor;
        address subject;
        RecordType recordType;
        uint8 score;
        bytes32 evidenceHash;
        uint64 timestamp;
    }

    IVaiJuntoEscrowView public immutable escrow;
    uint256 public nextRecordId = 1;

    mapping(uint256 => Record) private records;
    mapping(address => uint256[]) private recordsByUser;
    mapping(bytes32 => mapping(address => mapping(address => bool))) public hasReviewed;
    mapping(bytes32 => mapping(address => mapping(address => mapping(uint8 => bool)))) public incidentReported;

    event ReputationRecorded(
        uint256 indexed recordId,
        bytes32 indexed reservationId,
        address indexed actor,
        address subject,
        RecordType recordType,
        uint8 score,
        bytes32 evidenceHash,
        uint64 timestamp
    );

    error InvalidReservation();
    error NotParticipant();
    error InvalidSubject();
    error InvalidScore();
    error InvalidRecordType();
    error DuplicateRecord();

    constructor(address escrowAddress) {
        if (escrowAddress == address(0)) revert InvalidReservation();
        escrow = IVaiJuntoEscrowView(escrowAddress);
    }

    /// @notice Passageiro avalia um motorista que participou do itinerário pago.
    function recordReview(bytes32 reservationId, address subject, uint8 score, bytes32 evidenceHash) external {
        if (score < 1 || score > 5) revert InvalidScore();
        if (escrow.statusOf(reservationId) != 2) revert InvalidReservation(); // Status.Paid
        if (!escrow.isParticipant(reservationId, msg.sender)) revert NotParticipant();
        if (!escrow.isParticipant(reservationId, subject) || subject == msg.sender) revert InvalidSubject();

        // A avaliação é entre passageiro e motorista do mesmo itinerário, nos dois sentidos.
        address passenger = escrow.passengerOf(reservationId);
        bool actorIsPassenger = msg.sender == passenger;
        bool subjectIsPassenger = subject == passenger;
        if (actorIsPassenger == subjectIsPassenger) revert InvalidSubject();
        if (actorIsPassenger && !_isDriver(reservationId, subject)) revert InvalidSubject();
        if (!actorIsPassenger && !_isDriver(reservationId, msg.sender)) revert InvalidSubject();

        if (hasReviewed[reservationId][msg.sender][subject]) revert DuplicateRecord();
        hasReviewed[reservationId][msg.sender][subject] = true;
        _append(reservationId, msg.sender, subject, RecordType.Review, score, evidenceHash);
    }

    /// @notice Passageiro ou motorista registra ocorrência referente a outro participante.
    /// @dev A autoria é garantida por msg.sender; o contrato não declara a veracidade da denúncia.
    function recordIncident(bytes32 reservationId, address subject, RecordType recordType, bytes32 evidenceHash) external {
        if (recordType == RecordType.Review) revert InvalidRecordType();
        if (!escrow.isParticipant(reservationId, msg.sender)) revert NotParticipant();
        if (!escrow.isParticipant(reservationId, subject) || subject == msg.sender) revert InvalidSubject();
        uint8 kind = uint8(recordType);
        if (incidentReported[reservationId][msg.sender][subject][kind]) revert DuplicateRecord();
        incidentReported[reservationId][msg.sender][subject][kind] = true;
        _append(reservationId, msg.sender, subject, recordType, 0, evidenceHash);
    }

    function _isDriver(bytes32 reservationId, address candidate) private view returns (bool) {
        uint256 n = escrow.segmentCount(reservationId);
        for (uint256 i; i < n; ++i) if (escrow.driverAt(reservationId, i) == candidate) return true;
        return false;
    }

    function _append(
        bytes32 reservationId,
        address actor,
        address subject,
        RecordType recordType,
        uint8 score,
        bytes32 evidenceHash
    ) private {
        uint256 id = nextRecordId++;
        records[id] = Record(id, reservationId, actor, subject, recordType, score, evidenceHash, uint64(block.timestamp));
        recordsByUser[actor].push(id);
        recordsByUser[subject].push(id);
        emit ReputationRecorded(id, reservationId, actor, subject, recordType, score, evidenceHash, uint64(block.timestamp));
    }

    function getRecord(uint256 recordId) external view returns (Record memory) {
        return records[recordId];
    }

    function getUserRecordIds(address user) external view returns (uint256[] memory) {
        return recordsByUser[user];
    }

    function getUserRecordCount(address user) external view returns (uint256) {
        return recordsByUser[user].length;
    }
}
