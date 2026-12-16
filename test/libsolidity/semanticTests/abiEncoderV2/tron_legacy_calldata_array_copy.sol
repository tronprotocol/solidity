pragma abicoder v2;

interface I {}
type MyAddress is address;
type MyPayableAddress is address payable;

contract C {
    constructor() payable {}

    enum E { A, B }
    struct S {
        address a;
        bool b;
    }

    function copyAddrRaw(address[] calldata a) external payable returns (uint256 raw) {
        address[] memory m = a;
        address x = m[0];
        assembly { raw := x }
    }

    function copyFixedAddrRaw(address[2] calldata a) external payable returns (uint256 raw0, uint256 raw1) {
        address[2] memory m = a;
        address x0 = m[0];
        address x1 = m[1];
        assembly {
            raw0 := x0
            raw1 := x1
        }
    }

    function copySliceRaw(address[] calldata a, uint256 start, uint256 end) external payable returns (uint256 len, uint256 raw0) {
        address[] memory m = a[start:end];
        len = m.length;
        if (len > 0) {
            address x = m[0];
            assembly { raw0 := x }
        }
    }

    function copyPayableRaw(address payable[] calldata a) external payable returns (uint256 raw) {
        address payable[] memory m = a;
        address payable x = m[0];
        assembly { raw := x }
    }

    function copyContractRaw(I[] calldata a) external payable returns (uint256 raw) {
        I[] memory m = a;
        I x = m[0];
        assembly { raw := x }
    }

    function copyWrappedRaw(MyAddress[] calldata a) external payable returns (uint256 raw) {
        MyAddress[] memory m = a;
        MyAddress x = m[0];
        assembly { raw := x }
    }

    function copyWrappedPayableRaw(MyPayableAddress[] calldata a) external payable returns (uint256 raw) {
        MyPayableAddress[] memory m = a;
        MyPayableAddress x = m[0];
        assembly { raw := x }
    }

    function copyNestedDynamicRaw(address[2][] calldata a) external payable returns (uint256 raw) {
        address[2][] memory m = a;
        address x = m[0][1];
        assembly { raw := x }
    }

    function copyNestedFixedRaw(address[2][2] calldata a) external payable returns (uint256 raw) {
        address[2][2] memory m = a;
        address x = m[1][0];
        assembly { raw := x }
    }

    function copyStructArrayRaw(S[] calldata a) external payable returns (uint256 raw, bool flag) {
        S[] memory m = a;
        address x = m[0].a;
        flag = m[0].b;
        assembly { raw := x }
    }

    function copyBool(bool[] calldata a) external payable returns (bool) {
        bool[] memory m = a;
        return m[0];
    }

    function copyEnum(E[] calldata a) external payable returns (E) {
        E[] memory m = a;
        return m[0];
    }

    function copyUint8(uint8[] calldata a) external payable returns (uint256 raw) {
        uint8[] memory m = a;
        uint8 x = m[0];
        assembly { raw := x }
    }

    function copyBytes1(bytes1[] calldata a) external payable returns (uint256 raw) {
        bytes1[] memory m = a;
        bytes1 x = m[0];
        assembly { raw := x }
    }

    function copyExtFn(function() external[] calldata a) external payable returns (address addr, bytes4 sel) {
        function() external[] memory m = a;
        return (m[0].address, m[0].selector);
    }

    function copyUint256(uint256[] calldata a) external payable returns (uint256) {
        uint256[] memory m = a;
        return m[0];
    }

    function copyBytes(bytes calldata b) external payable returns (uint256 len, bytes1 first) {
        bytes memory m = b;
        len = m.length;
        if (len > 0)
            first = m[0];
    }

    function copyString(string calldata s) external payable returns (uint256 len, bytes1 first) {
        string memory m = s;
        bytes memory mb = bytes(m);
        len = mb.length;
        if (len > 0)
            first = mb[0];
    }
}
// ----
// copyAddrRaw(address[]): 0x20, 1, 0x0000000000000000000000411111111111111111111111111111111111111111 -> 0x1111111111111111111111111111111111111111
// copyAddrRaw(address[]): 0x20, 1, 0x0000000000000000000001001111111111111111111111111111111111111111 -> FAILURE
// copyFixedAddrRaw(address[2]): 0x0000000000000000000000411111111111111111111111111111111111111111, 0x0000000000000000000000412222222222222222222222222222222222222222 -> 0x1111111111111111111111111111111111111111, 0x2222222222222222222222222222222222222222
// copyFixedAddrRaw(address[2]): 0x0000000000000000000000411111111111111111111111111111111111111111, 0x0000000000000000000001002222222222222222222222222222222222222222 -> FAILURE
// copySliceRaw(address[],uint256,uint256): 0x60, 1, 2, 2, 0x0000000000000000000000411111111111111111111111111111111111111111, 0x0000000000000000000000412222222222222222222222222222222222222222 -> 1, 0x2222222222222222222222222222222222222222
// copySliceRaw(address[],uint256,uint256): 0x60, 1, 1, 2, 0x0000000000000000000000411111111111111111111111111111111111111111, 0x0000000000000000000000412222222222222222222222222222222222222222 -> 0, 0
// copySliceRaw(address[],uint256,uint256): 0x60, 1, 2, 2, 0x0000000000000000000000411111111111111111111111111111111111111111, 0x0000000000000000000001002222222222222222222222222222222222222222 -> FAILURE
// copyPayableRaw(address[]): 0x20, 1, 0x0000000000000000000000413333333333333333333333333333333333333333 -> 0x3333333333333333333333333333333333333333
// copyContractRaw(address[]): 0x20, 1, 0x0000000000000000000000414444444444444444444444444444444444444444 -> 0x4444444444444444444444444444444444444444
// copyWrappedRaw(address[]): 0x20, 1, 0x0000000000000000000000415555555555555555555555555555555555555555 -> 0x5555555555555555555555555555555555555555
// copyWrappedPayableRaw(address[]): 0x20, 1, 0x0000000000000000000000416666666666666666666666666666666666666666 -> 0x6666666666666666666666666666666666666666
// copyNestedDynamicRaw(address[2][]): 0x20, 1, 0x0000000000000000000000411111111111111111111111111111111111111111, 0x0000000000000000000000417777777777777777777777777777777777777777 -> 0x7777777777777777777777777777777777777777
// copyNestedDynamicRaw(address[2][]): 0x20, 1, 0x0000000000000000000000411111111111111111111111111111111111111111, 0x0000000000000000000001007777777777777777777777777777777777777777 -> FAILURE
// copyNestedFixedRaw(address[2][2]): 0x0000000000000000000000411111111111111111111111111111111111111111, 0x0000000000000000000000412222222222222222222222222222222222222222, 0x0000000000000000000000418888888888888888888888888888888888888888, 0x0000000000000000000000419999999999999999999999999999999999999999 -> 0x8888888888888888888888888888888888888888
// copyStructArrayRaw((address,bool)[]): 0x20, 1, 0x000000000000000000000041aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa, 1 -> 0xaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa, true
// copyStructArrayRaw((address,bool)[]): 0x20, 1, 0x000000000000000000000041aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa, 2 -> FAILURE
// copyBool(bool[]): 0x20, 1, 1 -> true
// copyBool(bool[]): 0x20, 1, 2 -> FAILURE
// copyEnum(uint8[]): 0x20, 1, 1 -> 1
// copyEnum(uint8[]): 0x20, 1, 2 -> FAILURE
// copyUint8(uint8[]): 0x20, 1, 0xff -> 0xff
// copyUint8(uint8[]): 0x20, 1, 0x100 -> FAILURE
// copyBytes1(bytes1[]): 0x20, 1, 0xab00000000000000000000000000000000000000000000000000000000000000 -> 0xab00000000000000000000000000000000000000000000000000000000000000
// copyBytes1(bytes1[]): 0x20, 1, 0xab00000000000000000000000000000000000000000000000000000000000001 -> FAILURE
// copyExtFn(function[]): 0x20, 1, 0x1111111111111111111111111111111111111111deadbeef0000000000000000 -> 0x1111111111111111111111111111111111111111, 0xdeadbeef00000000000000000000000000000000000000000000000000000000
// copyExtFn(function[]): 0x20, 1, 0x1111111111111111111111111111111111111111deadbeef0000000000000001 -> FAILURE
// copyUint256(uint256[]): 0x20, 1, 0xffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff -> 0xffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff
// copyBytes(bytes): 0x20, 3, 0x6162630000000000000000000000000000000000000000000000000000000000 -> 3, 0x6100000000000000000000000000000000000000000000000000000000000000
// copyString(string): 0x20, 3, 0x78797a0000000000000000000000000000000000000000000000000000000000 -> 3, 0x7800000000000000000000000000000000000000000000000000000000000000
