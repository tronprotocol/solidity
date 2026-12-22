contract C {
    function f(bytes memory data) public pure returns (bytes20, bytes32, bytes32) {
        return (ripemd160(data), sha256(data), keccak256(data));
    }
}
// ----
// Warning 8503: (113-128): On TRON, "ripemd160(...)" calls legacy TVM precompile 0x3, which does not compute standard RIPEMD-160. Do not rely on it for standard RIPEMD-160 compatibility.
