{
    let addr := calldataload(0)
    let id := calldataload(32)
    pop(tokenbalance(id, addr))
    let unused := tokenbalance(id, addr)
}
// ----
// step: unusedPruner
//
// {
//     {
//         let addr := calldataload(0)
//         let id := calldataload(32)
//         pop(tokenbalance(id, addr))
//         pop(tokenbalance(id, addr))
//     }
// }
