// SPDX-License-Identifier: MIT
pragma solidity 0.8.24;

/// @title ConsortiumMultisig
/// @notice Multisig simples para decisões administrativas do consórcio VAIJUNTO.
/// @dev Use endereços de governança das empresas, nunca chaves de validadores.
contract ConsortiumMultisig {
    struct Transaction {
        address target;
        uint256 value;
        bytes data;
        bool executed;
        uint256 confirmations;
    }

    address[] private owners;
    mapping(address => bool) public isOwner;
    mapping(uint256 => mapping(address => bool)) public confirmed;
    Transaction[] private transactions;
    uint256 public immutable threshold;

    event TransactionSubmitted(uint256 indexed transactionId, address indexed proposer, address indexed target);
    event TransactionConfirmed(uint256 indexed transactionId, address indexed owner);
    event TransactionExecuted(uint256 indexed transactionId, address indexed executor);
    event OwnerAdded(address indexed owner);

    error NotOwner();
    error InvalidOwners();
    error InvalidThreshold();
    error InvalidTransaction();
    error AlreadyConfirmed();
    error AlreadyExecuted();
    error NotEnoughConfirmations();
    error TargetCallFailed(bytes returnData);

    modifier onlyOwner() {
        if (!isOwner[msg.sender]) revert NotOwner();
        _;
    }

    constructor(address[] memory initialOwners, uint256 requiredConfirmations) {
        uint256 count = initialOwners.length;
        if (count < 2) revert InvalidOwners();
        if (requiredConfirmations < 2 || requiredConfirmations > count) revert InvalidThreshold();

        for (uint256 i; i < count; ++i) {
            address owner = initialOwners[i];
            if (owner == address(0) || isOwner[owner]) revert InvalidOwners();
            isOwner[owner] = true;
            owners.push(owner);
            emit OwnerAdded(owner);
        }
        threshold = requiredConfirmations;
    }

    function submitTransaction(address target, uint256 value, bytes calldata data)
        external onlyOwner returns (uint256 transactionId)
    {
        if (target == address(0)) revert InvalidTransaction();
        transactionId = transactions.length;
        transactions.push(Transaction({
            target: target,
            value: value,
            data: data,
            executed: false,
            confirmations: 0
        }));
        emit TransactionSubmitted(transactionId, msg.sender, target);
        _confirm(transactionId, msg.sender);
    }

    function confirmTransaction(uint256 transactionId) external onlyOwner {
        if (transactionId >= transactions.length) revert InvalidTransaction();
        _confirm(transactionId, msg.sender);
    }

    function executeTransaction(uint256 transactionId) external onlyOwner returns (bytes memory result) {
        if (transactionId >= transactions.length) revert InvalidTransaction();
        Transaction storage transaction = transactions[transactionId];
        if (transaction.executed) revert AlreadyExecuted();
        if (transaction.confirmations < threshold) revert NotEnoughConfirmations();

        // A marcação ocorre antes da chamada externa; se ela falhar, o revert desfaz a marcação.
        transaction.executed = true;
        (bool success, bytes memory returnData) = transaction.target.call{value: transaction.value}(transaction.data);
        if (!success) revert TargetCallFailed(returnData);
        emit TransactionExecuted(transactionId, msg.sender);
        return returnData;
    }

    function _confirm(uint256 transactionId, address owner) private {
        if (transactions[transactionId].executed) revert AlreadyExecuted();
        if (confirmed[transactionId][owner]) revert AlreadyConfirmed();
        confirmed[transactionId][owner] = true;
        transactions[transactionId].confirmations += 1;
        emit TransactionConfirmed(transactionId, owner);
    }

    function getOwners() external view returns (address[] memory) { return owners; }
    function transactionCount() external view returns (uint256) { return transactions.length; }

    function getTransaction(uint256 transactionId) external view returns (
        address target, uint256 value, bytes memory data, bool executed, uint256 confirmations
    ) {
        if (transactionId >= transactions.length) revert InvalidTransaction();
        Transaction storage t = transactions[transactionId];
        return (t.target, t.value, t.data, t.executed, t.confirmations);
    }

    receive() external payable {}
}
