contract A {
    bytes data = hex"ffff";
    bytes32 constant sha = sha256(data);
    bytes20 constant ripemd = ripemd160(data);
    address constant addr = ecrecover("1234", 1, "0", abi.decode(data, (bytes2)));
}
// ----
// TypeError 8349: (68-80): Initial value for constant variable has to be compile-time constant.
// Warning 8503: (112-127): On TRON, "ripemd160(...)" calls legacy TVM precompile 0x3, which does not compute standard RIPEMD-160. Do not rely on it for standard RIPEMD-160 compatibility.
// TypeError 8349: (112-127): Initial value for constant variable has to be compile-time constant.
// TypeError 8349: (157-210): Initial value for constant variable has to be compile-time constant.
