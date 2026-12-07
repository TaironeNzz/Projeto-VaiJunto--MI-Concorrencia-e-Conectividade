// SPDX-License-Identifier: MIT
pragma solidity 0.8.24;

interface IVaiJuntoEscrowView {
    function isParticipant(bytes32 reservationId, address account) external view returns (bool);
    function passengerOf(bytes32 reservationId) external view returns (address);
    function segmentCount(bytes32 reservationId) external view returns (uint256);
    function driverAt(bytes32 reservationId, uint256 index) external view returns (address);
    function statusOf(bytes32 reservationId) external view returns (uint8);
    function departureOf(bytes32 reservationId) external view returns (uint64);
    function fullRefundBeforeSeconds() external view returns (uint64);
    function cancelInfo(bytes32 reservationId) external view returns (
        address cancelledBy, uint64 cancelledAt, uint64 departureAt, uint16 refundBps
    );
}

/// @title VaiJuntoReputation
/// @notice Histórico PÚBLICO e append-only de avaliações e ocorrências, vinculado à carteira do usuário
///         (e não à empresa em que ele se cadastrou). Não existe função de editar, ocultar ou apagar.
/// @dev Evidências/documentos ficam fora da cadeia; apenas seu hash é registrado on-chain.
///      A autoria vem de msg.sender: ninguém registra em nome de outro.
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

    /// @dev Contadores recalculáveis a partir dos registros; ficam on-chain para que a nota seja verificável.
    struct Summary {
        uint32 reviews;
        uint32 scoreSum;
        uint32 noShows;
        uint32 lateCancellations;
        uint32 complaints;
        uint64 firstRecordAt;
    }

    IVaiJuntoEscrowView public immutable escrow;
    uint256 public nextRecordId = 1;

    mapping(uint256 => Record) private records;
    mapping(address => uint256[]) private recordsByUser;
    mapping(address => Summary) private summaries;
    mapping(bytes32 => mapping(address => mapping(address => bool))) public hasReviewed;
    mapping(bytes32 => mapping(address => mapping(address => mapping(uint8 => bool)))) public incidentReported;
    mapping(bytes32 => bool) public lateCancellationRecorded;

    // Métrica resistente a repetição: cada AVALIADOR distinto conta uma vez por alvo (sua primeira nota).
    // Uma carteira que se avalia mil vezes continua valendo um voto. (Não impede várias carteiras: ver README.)
    mapping(address => mapping(address => bool)) private jaAvaliou;   // alvo => avaliador => já avaliou?
    mapping(address => uint32) public avaliadoresDistintos;
    mapping(address => uint32) public somaNotasDistintas;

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
    error NotLateCancellation();
    error TooEarly();

    constructor(address escrowAddress) {
        if (escrowAddress == address(0)) revert InvalidReservation();
        escrow = IVaiJuntoEscrowView(escrowAddress);
    }

    /// @notice Avaliação (1 a 5) entre passageiro e motorista de um itinerário JÁ PAGO (concluído).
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
        if (!jaAvaliou[subject][msg.sender]) {
            jaAvaliou[subject][msg.sender] = true;
            avaliadoresDistintos[subject] += 1;
            somaNotasDistintas[subject] += score;
        }
        _append(reservationId, msg.sender, subject, RecordType.Review, score, evidenceHash);
    }

    /// @notice Ausência no embarque (NoShow) ou denúncia (Complaint) sobre outro participante do itinerário.
    /// @dev NoShow só pode ser lançada depois do horário de partida. A autoria é garantida por msg.sender;
    ///      o contrato prova QUEM registrou e QUANDO, não a veracidade do relato.
    ///      O cancelamento tardio NÃO é lançado por aqui: é derivado da própria cadeia (registrarCancelamentoTardio).
    function recordIncident(bytes32 reservationId, address subject, RecordType recordType, bytes32 evidenceHash) external {
        if (recordType != RecordType.NoShow && recordType != RecordType.Complaint) revert InvalidRecordType();
        if (!escrow.isParticipant(reservationId, msg.sender)) revert NotParticipant();
        if (!escrow.isParticipant(reservationId, subject) || subject == msg.sender) revert InvalidSubject();
        if (recordType == RecordType.NoShow && block.timestamp < escrow.departureOf(reservationId)) revert TooEarly();
        uint8 kind = uint8(recordType);
        if (incidentReported[reservationId][msg.sender][subject][kind]) revert DuplicateRecord();
        incidentReported[reservationId][msg.sender][subject][kind] = true;
        _append(reservationId, msg.sender, subject, recordType, 0, evidenceHash);
    }

    /// @notice Cancelamento tardio, derivado do estado do escrow. QUALQUER pessoa (ou o servidor de qualquer
    ///         empresa) pode acionar; ninguém consegue impedir nem alterar o registro. O autor registrado é o
    ///         próprio escrow, o que indica "regra aplicada pela rede".
    function registrarCancelamentoTardio(bytes32 reservationId) external {
        if (escrow.statusOf(reservationId) != 3) revert NotLateCancellation(); // Status.Cancelled
        if (lateCancellationRecorded[reservationId]) revert DuplicateRecord();
        (address culpado, uint64 quando, uint64 partida,) = escrow.cancelInfo(reservationId);
        // tardio = o cancelamento ocorreu dentro da janela de reembolso integral
        if (culpado == address(0) || uint256(quando) + escrow.fullRefundBeforeSeconds() <= partida) revert NotLateCancellation();
        lateCancellationRecorded[reservationId] = true;
        _append(reservationId, address(escrow), culpado, RecordType.LateCancellation, 0, reservationId);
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

        Summary storage s = summaries[subject];
        if (s.firstRecordAt == 0) s.firstRecordAt = uint64(block.timestamp);
        if (recordType == RecordType.Review) { s.reviews += 1; s.scoreSum += score; }
        else if (recordType == RecordType.NoShow) s.noShows += 1;
        else if (recordType == RecordType.LateCancellation) s.lateCancellations += 1;
        else s.complaints += 1;

        emit ReputationRecorded(id, reservationId, actor, subject, recordType, score, evidenceHash, uint64(block.timestamp));
    }

    // ------------------------------------------------------------------ consultas

    function getRecord(uint256 recordId) external view returns (Record memory) {
        return records[recordId];
    }

    function getUserRecordIds(address user) external view returns (uint256[] memory) {
        return recordsByUser[user];
    }

    function getUserRecordCount(address user) external view returns (uint256) {
        return recordsByUser[user].length;
    }

    /// @notice Resumo da reputação de um usuário COMO ALVO de avaliações/ocorrências.
    function getSummary(address user) external view returns (Summary memory) {
        return summaries[user];
    }

    /// @notice Média em centésimos contando cada avaliador distinto uma só vez (primeira nota dele). Zero sem avaliações.
    function mediaDistintaCents(address user) external view returns (uint256) {
        uint32 n = avaliadoresDistintos[user];
        return n == 0 ? 0 : (uint256(somaNotasDistintas[user]) * 100) / n;
    }

    /// @notice Média das notas em centésimos (475 = 4,75). Zero quando ainda não há avaliações.
    function averageScoreCents(address user) external view returns (uint256) {
        Summary storage s = summaries[user];
        return s.reviews == 0 ? 0 : (uint256(s.scoreSum) * 100) / s.reviews;
    }
}
