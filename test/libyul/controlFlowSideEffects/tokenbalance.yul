{
    function f(id, addr) -> b {
        b := tokenbalance(id, addr)
    }
    function g(id, addr) {
        pop(f(id, addr))
    }
}
// ----
// f: can revert, can continue
// g: can revert, can continue
