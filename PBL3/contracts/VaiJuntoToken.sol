// SPDX-License-Identifier: MIT
pragma solidity 0.8.24;

/// @title VaiJuntoToken
/// @notice Token fungível VJT usado como crédito interno do consórcio.
/// @dev Implementação ERC-20 enxuta para o PBL; emissão controlada por multisig.
contract VaiJuntoToken {
    string public constant name = "VaiJunto Token";
    string public constant symbol = "VJT";
    uint8 public constant decimals = 18;

    uint256 public totalSupply;
    uint256 public immutable cap;
    address public immutable governance;

    mapping(address => uint256) public balanceOf;
    mapping(address => mapping(address => uint256)) public allowance;

    event Transfer(address indexed from, address indexed to, uint256 value);
    event Approval(address indexed owner, address indexed spender, uint256 value);
    event Minted(address indexed to, uint256 amount, address indexed approvedByGovernance);

    error ZeroAddress();
    error NotGovernance();
    error InsufficientBalance();
    error InsufficientAllowance();
    error CapExceeded();

    modifier onlyGovernance() {
        if (msg.sender != governance) revert NotGovernance();
        _;
    }

    constructor(address governanceAddress, uint256 supplyCap) {
        if (governanceAddress == address(0)) revert ZeroAddress();
        if (supplyCap == 0) revert CapExceeded();
        governance = governanceAddress;
        cap = supplyCap;
    }

    function transfer(address to, uint256 amount) external returns (bool) {
        _transfer(msg.sender, to, amount);
        return true;
    }

    function approve(address spender, uint256 amount) external returns (bool) {
        if (spender == address(0)) revert ZeroAddress();
        allowance[msg.sender][spender] = amount;
        emit Approval(msg.sender, spender, amount);
        return true;
    }

    function transferFrom(address from, address to, uint256 amount) external returns (bool) {
        uint256 permitted = allowance[from][msg.sender];
        if (permitted < amount) revert InsufficientAllowance();
        if (permitted != type(uint256).max) {
            allowance[from][msg.sender] = permitted - amount;
            emit Approval(from, msg.sender, allowance[from][msg.sender]);
        }
        _transfer(from, to, amount);
        return true;
    }

    function mint(address to, uint256 amount) external onlyGovernance {
        if (to == address(0)) revert ZeroAddress();
        if (amount == 0 || totalSupply + amount > cap) revert CapExceeded();
        totalSupply += amount;
        balanceOf[to] += amount;
        emit Transfer(address(0), to, amount);
        emit Minted(to, amount, msg.sender);
    }

    function _transfer(address from, address to, uint256 amount) private {
        if (to == address(0)) revert ZeroAddress();
        if (balanceOf[from] < amount) revert InsufficientBalance();
        balanceOf[from] -= amount;
        balanceOf[to] += amount;
        emit Transfer(from, to, amount);
    }
}
