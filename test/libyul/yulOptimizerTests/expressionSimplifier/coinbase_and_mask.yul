{
    // On TRON, coinbase() pushes a 21-byte (0x41-prefixed) witness address,
    // so 160-bit masking must not be elided.
    let a := and(coinbase(), 0xffffffffffffffffffffffffffffffffffffffff)
    let b := and(0xffffffffffffffffffffffffffffffffffffffff, coinbase())
    let c := and(caller(), 0xffffffffffffffffffffffffffffffffffffffff)
    sstore(a, b)
    sstore(0, c)
}
// ====
// bytecodeFormat: legacy
// ----
// step: expressionSimplifier
//
// {
//     {
//         let _1 := 0xffffffffffffffffffffffffffffffffffffffff
//         let _2 := coinbase()
//         let a := and(_2, _1)
//         let b := and(_1, _2)
//         let c := caller()
//         sstore(a, b)
//         sstore(0, c)
//     }
// }
