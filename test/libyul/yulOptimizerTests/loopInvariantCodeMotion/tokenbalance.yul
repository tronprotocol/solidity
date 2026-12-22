{
    let addr := calldataload(0)
    let id := calldataload(32)
    for { let i := 0 } lt(i, calldataload(64)) { i := add(i, 1) } {
        if iszero(lt(0xf4240, id)) { revert(0, 0) }
        if iszero(gt(0x8000000000000000, id)) { revert(0, 0) }
        let bal := tokenbalance(id, addr)
        mstore(0, add(mload(0), bal))
    }
}
// ----
// step: loopInvariantCodeMotion
//
// {
//     let addr := calldataload(0)
//     let id := calldataload(32)
//     let i := 0
//     for { } lt(i, calldataload(64)) { i := add(i, 1) }
//     {
//         if iszero(lt(0xf4240, id)) { revert(0, 0) }
//         if iszero(gt(0x8000000000000000, id)) { revert(0, 0) }
//         let bal := tokenbalance(id, addr)
//         mstore(0, add(mload(0), bal))
//     }
// }
