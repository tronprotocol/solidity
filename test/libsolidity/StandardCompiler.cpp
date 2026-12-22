/*
	This file is part of solidity.

	solidity is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	solidity is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with solidity.  If not, see <http://www.gnu.org/licenses/>.
*/
// SPDX-License-Identifier: GPL-3.0
/**
 * @date 2017
 * Unit tests for interface/StandardCompiler.h.
 */

#include <string>
#include <boost/test/unit_test.hpp>
#include <boost/test/data/test_case.hpp>
#include <boost/algorithm/string/replace.hpp>
#include <libevmasm/Instruction.h>
#include <liblangutil/EVMVersion.h>
#include <libsolidity/interface/OptimiserSettings.h>
#include <libsolidity/interface/StandardCompiler.h>
#include <libsolidity/interface/Version.h>
#include <libsolutil/JSON.h>
#include <libsolutil/CommonData.h>
#include <libsolutil/Keccak256.h>
#include <libsolutil/Numeric.h>
#include <test/Metadata.h>
#include <test/Common.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <optional>
#include <set>
#include <utility>
#include <vector>

using namespace solidity::evmasm;
using namespace solidity::langutil;
using namespace std::string_literals;

namespace solidity::frontend::test
{

namespace
{

Error::Severity str2Severity(std::string const& _cat)
{
	std::map<std::string, Error::Severity> cats{
		{"info", Error::Severity::Info},
		{"Info", Error::Severity::Info},
		{"warning", Error::Severity::Warning},
		{"Warning", Error::Severity::Warning},
		{"error", Error::Severity::Error},
		{"Error", Error::Severity::Error}
	};
	return cats.at(_cat);
}

/// Helper to match a specific error type and message
bool containsError(Json const& _compilerResult, std::string const& _type, std::string const& _message)
{
	if (!_compilerResult.contains("errors"))
		return false;

	for (auto const& error: _compilerResult["errors"])
	{
		BOOST_REQUIRE(error.is_object());
		BOOST_REQUIRE(error["type"].is_string());
		BOOST_REQUIRE(error["message"].is_string());
		if ((error["type"].get<std::string>() == _type) && (error["message"].get<std::string>() == _message))
			return true;
	}

	return false;
}

bool containsAtMostWarnings(Json const& _compilerResult)
{
	if (!_compilerResult.contains("errors"))
		return true;

	for (auto const& error: _compilerResult["errors"])
	{
		BOOST_REQUIRE(error.is_object());
		BOOST_REQUIRE(error["severity"].is_string());
		if (Error::isError(str2Severity(error["severity"].get<std::string>())))
			return false;
	}

	return true;
}

Json getContractResult(Json const& _compilerResult, std::string const& _file, std::string const& _name)
{
	if (!_compilerResult.contains("contracts") ||
		!_compilerResult["contracts"].is_object() ||
		!_compilerResult["contracts"][_file].is_object() ||
		!_compilerResult["contracts"][_file][_name].is_object()
	)
		return Json();
	return _compilerResult["contracts"][_file][_name];
}

void checkLinkReferencesSchema(Json const& _contractResult)
{
	BOOST_TEST_REQUIRE(_contractResult.is_object());
	BOOST_TEST_REQUIRE(_contractResult["evm"]["bytecode"].is_object());

	Json const& linkReferenceResult = _contractResult["evm"]["bytecode"]["linkReferences"];
	BOOST_TEST_REQUIRE(linkReferenceResult.is_object());

	for (auto const& [fileName, references]: linkReferenceResult.items())
	{
		BOOST_TEST_REQUIRE(references.is_object());
		for (auto const& [libraryName, libraryValue]: references.items())
		{
			BOOST_TEST_REQUIRE(libraryValue.is_array());
			BOOST_TEST_REQUIRE(!libraryValue.empty());
			for (size_t i = 0; i < static_cast<size_t>(linkReferenceResult.size()); ++i)
			{
				BOOST_TEST_REQUIRE(libraryValue[i].is_object());
				BOOST_TEST_REQUIRE(libraryValue[i].size() == 2);
				BOOST_TEST_REQUIRE(libraryValue[i]["length"].is_number_unsigned());
				BOOST_TEST_REQUIRE(libraryValue[i]["start"].is_number_unsigned());
			}
		}
	}
}

void expectLinkReferences(Json const& _contractResult, std::map<std::string, std::set<std::string>> const& _expectedLinkReferences)
{
	checkLinkReferencesSchema(_contractResult);

	Json const& linkReferenceResult = _contractResult["evm"]["bytecode"]["linkReferences"];
	BOOST_TEST(linkReferenceResult.size() == _expectedLinkReferences.size());

	for (auto const& [fileName, libraries]: _expectedLinkReferences)
	{
		BOOST_TEST(linkReferenceResult.contains(fileName));
		BOOST_TEST(linkReferenceResult[fileName].size() == libraries.size());
		for (std::string const& libraryName: libraries)
			BOOST_TEST(linkReferenceResult[fileName].contains(libraryName));
	}
}

Json compile(std::string _input)
{
	StandardCompiler compiler;
	std::string output = compiler.compile(std::move(_input));
	Json ret;
	BOOST_REQUIRE(util::jsonParseStrict(output, ret));
	return ret;
}

Json createLanguageAndSourcesSection(std::string const& _language, std::map<std::string, Json> const& _sources, bool _contentNode = true)
{
	Json result = Json::object();
	result["language"] = _language;
	result["sources"] = Json::object();
	for (auto const& source: _sources)
	{
		result["sources"][source.first] = Json::object();
		if (_contentNode)
			result["sources"][source.first]["content"] = source.second;
		else
			result["sources"][source.first] = source.second;
	}
	return result;
}

class Code
{
public:
	virtual ~Code() = default;
	explicit Code(std::map<std::string, Json> _code = {}) : m_code(std::move(_code)) {}
	[[nodiscard]] virtual Json json() const = 0;
protected:
	std::map<std::string, Json> m_code;
};

class SolidityCode: public Code
{
public:
	explicit SolidityCode(std::map<std::string, Json> _code = {
		{"fileA", "pragma solidity >=0.0; contract C { function f() public pure {} }"}
	}) : Code(std::move(_code)) {}
	[[nodiscard]] Json json() const override
	{
		return createLanguageAndSourcesSection("Solidity", m_code);
	}
};

class YulCode: public Code
{
public:
	explicit YulCode(std::map<std::string, Json> _code = {
		{"fileA", "{}"}
	}) : Code(std::move(_code)) {}
	[[nodiscard]] Json json() const override
	{
		return createLanguageAndSourcesSection("Yul", m_code);
	}
};

class EvmAssemblyCode: public Code
{
public:
	explicit EvmAssemblyCode(std::map<std::string, Json> _code = {
		{"fileA", Json::parse(R"(
			{
				"assemblyJson": {
					".code": [
						{
							"begin": 36,
							"end": 51,
							"name": "PUSH",
							"source": 0,
							"value": "0"
						}
					],
					"sourceList": [
						"<stdin>"
					]
				}
			}
			)")}
	}) : Code(std::move(_code)) {}
	[[nodiscard]] Json json() const override
	{
		return createLanguageAndSourcesSection("EVMAssembly", m_code, false);
	}
};

class SolidityAstCode: public Code
{
public:
	explicit SolidityAstCode(std::map<std::string, Json> _code = {
		{"fileA", Json::parse(R"(
		{
			"ast": {
				"absolutePath": "empty_contract.sol",
				"exportedSymbols": {
					"test": [
						1
					]
				},
				"id": 2,
				"nodeType": "SourceUnit",
				"nodes": [
				{
					"abstract": false,
					"baseContracts": [],
					"canonicalName": "test",
					"contractDependencies": [],
					"contractKind": "contract",
					"fullyImplemented": true,
					"id": 1,
					"linearizedBaseContracts": [
						1
					],
					"name": "test",
					"nameLocation": "9:4:0",
					"nodeType": "ContractDefinition",
					"nodes": [],
					"scope": 2,
					"src": "0:17:0",
					"usedErrors": []
				}
				],
			"src": "0:124:0"
			},
			"id": 0
		}
		)")}
	}) : Code(std::move(_code)) {}
	[[nodiscard]] Json json() const override
	{
		return createLanguageAndSourcesSection("SolidityAST", m_code);
	}
};

Json generateStandardJson(bool _viaIr, Json const& _debugInfoSelection, Json const& _outputSelection, Code const& _code = SolidityCode(), bool _advancedOutputSelection = false)
{
	Json result = _code.json();
	result["settings"] = Json::object();
	result["settings"]["viaIR"] = _viaIr;
	if (!_debugInfoSelection.empty())
		result["settings"]["debug"]["debugInfo"] = _debugInfoSelection;
	if (_advancedOutputSelection)
		result["settings"]["outputSelection"] = _outputSelection;
	else
		result["settings"]["outputSelection"]["*"]["*"] = _outputSelection;
	return result;
}

std::string stripLineComments(std::string const& _input)
{
	std::string out;
	size_t pos = 0;
	while (pos < _input.size())
	{
		size_t const nl = _input.find('\n', pos);
		std::string line = (nl == std::string::npos)
			? _input.substr(pos)
			: _input.substr(pos, nl - pos);
		size_t const comment = line.find("//");
		if (comment != std::string::npos)
			line.resize(comment);
		out += line;
		out += '\n';
		if (nl == std::string::npos)
			break;
		pos = nl + 1;
	}
	return out;
}

size_t find160MaskPos(std::string const& _text, size_t _from = 0)
{
	size_t pos = std::string::npos;
	auto recordCandidate = [&](size_t _candidate) {
		if (_candidate != std::string::npos && (pos == std::string::npos || _candidate < pos))
			pos = _candidate;
	};

	// Match exact 40-hex-digit 160-bit mask literal (never as a prefix of a wider hex literal).
	static std::string const hexMask160 = "0xffffffffffffffffffffffffffffffffffffffff";
	for (size_t searchPos = _from; (searchPos = _text.find(hexMask160, searchPos)) != std::string::npos;)
	{
		bool const leftOk = searchPos == 0 || (
			!std::isalnum(static_cast<unsigned char>(_text[searchPos - 1])) &&
			_text[searchPos - 1] != '_'
		);
		size_t const after = searchPos + hexMask160.size();
		bool const rightOk = after == _text.size() || (
			!std::isxdigit(static_cast<unsigned char>(_text[after])) &&
			_text[after] != '_'
		);
		if (leftOk && rightOk)
		{
			recordCandidate(searchPos);
			break;
		}
		searchPos += 1;
	}

	for (char const* token: {
		"sub(shl(160, 1), 1)",
		"sub(shl(0xa0, 1), 1)",
		"sub(shl(0xa0, 0x01), 0x01)"
	})
		recordCandidate(_text.find(token, _from));

	// Match only the exact unoptimized assembly sequence `0x01 (dup1|0x01) 0xa0 shl sub and`,
	// never a standalone `0xa0` constant such as a calldata/memory offset.
	std::vector<std::pair<std::string, size_t>> tokens;
	for (size_t i = _from; i < _text.size();)
	{
		while (i < _text.size() && std::isspace(static_cast<unsigned char>(_text[i])))
			++i;
		size_t const start = i;
		while (i < _text.size() && !std::isspace(static_cast<unsigned char>(_text[i])))
			++i;
		if (start < i)
			tokens.emplace_back(_text.substr(start, i - start), start);
	}
	for (size_t i = 0; i + 5 < tokens.size(); ++i)
	{
		if (
			tokens[i].first == "0x01" &&
			(tokens[i + 1].first == "dup1" || tokens[i + 1].first == "0x01") &&
			tokens[i + 2].first == "0xa0" &&
			tokens[i + 3].first == "shl" &&
			tokens[i + 4].first == "sub" &&
			tokens[i + 5].first == "and"
		)
		{
			recordCandidate(tokens[i].second);
			break;
		}
	}
	return pos;
}

bool has160Mask(std::string const& _text)
{
	return find160MaskPos(_text) != std::string::npos;
}

enum class TvmStopKind
{
	Stop,
	Return,
	Revert,
	Invalid
};

struct TvmExecResult
{
	TvmStopKind stopKind = TvmStopKind::Stop;
	bytes output;
	size_t createCount = 0;
	size_t create2Count = 0;
	size_t ecrecoverCount = 0;
};

struct TvmStubConfig
{
	u256 createReturn = 0;
	bytes createReturnData;
	std::optional<u256> ecrecoverReturn;
};

/// Minimal self-contained TVM bytecode executor for testing 21-byte (0x41-prefixed)
/// CREATE, CREATE2, and ecrecover return-value cleanup without external node dependencies.
TvmExecResult executeTvmBytecode(
	bytes const& _code,
	bytes const& _calldata,
	TvmStubConfig const& _cfg
)
{
	static u256 const maxMemoryBytes = u256(1u << 20);

	std::set<size_t> jumpdests;
	for (size_t i = 0; i < _code.size();)
	{
		auto const inst = static_cast<Instruction>(_code[i]);
		if (inst == Instruction::JUMPDEST)
			jumpdests.insert(i);
		i += isPushInstruction(inst) ? static_cast<size_t>(getPushNumber(inst)) + 1 : 1;
	}

	TvmExecResult res;
	std::vector<u256> stack;
	bytes memory;
	bytes lastReturnData;

	auto push = [&](u256 const& _v) {
		if (stack.size() >= 1024)
			BOOST_FAIL("TVM test stack overflow");
		stack.push_back(_v);
	};
	auto pop = [&]() -> u256 {
		if (stack.empty())
			BOOST_FAIL("TVM test stack underflow");
		u256 v = stack.back();
		stack.pop_back();
		return v;
	};
	auto ensureMemRange = [&](u256 const& _off, u256 const& _len) -> size_t {
		if (_len == 0)
			return 0;
		if (_off > maxMemoryBytes || _len > maxMemoryBytes - _off)
			BOOST_FAIL("TVM test memory range overflow");
		size_t const off = static_cast<size_t>(_off);
		size_t const end = off + static_cast<size_t>(_len);
		if (memory.size() < end)
			memory.resize(((end + 31) / 32) * 32, 0);
		return off;
	};
	auto copyPadded = [&](bytes const& _src, u256 const& _destOff, u256 const& _srcOff, u256 const& _sz) {
		if (_sz == 0)
			return;
		size_t const destOff = ensureMemRange(_destOff, _sz);
		size_t const sz = static_cast<size_t>(_sz);
		std::fill_n(memory.begin() + static_cast<ptrdiff_t>(destOff), sz, 0);
		if (_srcOff < u256(_src.size()))
		{
			size_t const srcOff = static_cast<size_t>(_srcOff);
			size_t const avail = std::min(sz, _src.size() - srcOff);
			std::copy_n(
				_src.begin() + static_cast<ptrdiff_t>(srcOff),
				avail,
				memory.begin() + static_cast<ptrdiff_t>(destOff)
			);
		}
	};
	auto validateJumpDest = [&](u256 const& _dest) -> size_t {
		if (_dest >= u256(_code.size()) || jumpdests.count(static_cast<size_t>(_dest)) != 1)
			BOOST_FAIL("TVM test invalid jump destination");
		return static_cast<size_t>(_dest);
	};

	size_t pc = 0;
	for (size_t steps = 0; steps < 50000; ++steps)
	{
		if (pc >= _code.size())
		{
			res.stopKind = TvmStopKind::Stop;
			return res;
		}
		size_t const curPc = pc;
		uint8_t const rawOp = _code[pc++];
		auto const inst = static_cast<Instruction>(rawOp);

		if (isPushInstruction(inst))
		{
			size_t const n = getPushNumber(inst);
			u256 val = 0;
			for (size_t k = 0; k < n; ++k)
			{
				val <<= 8;
				if (pc < _code.size())
					val |= _code[pc++];
			}
			push(val);
			continue;
		}
		if (Instruction::DUP1 <= inst && inst <= Instruction::DUP16)
		{
			size_t const n = static_cast<size_t>(rawOp - static_cast<uint8_t>(Instruction::DUP1) + 1);
			if (stack.size() < n)
				BOOST_FAIL("TVM test DUP underflow");
			push(stack[stack.size() - n]);
			continue;
		}
		if (Instruction::SWAP1 <= inst && inst <= Instruction::SWAP16)
		{
			size_t const n = static_cast<size_t>(rawOp - static_cast<uint8_t>(Instruction::SWAP1) + 1);
			if (stack.size() <= n)
				BOOST_FAIL("TVM test SWAP underflow");
			std::swap(stack.back(), stack[stack.size() - 1 - n]);
			continue;
		}

		switch (inst)
		{
		case Instruction::STOP:
			res.stopKind = TvmStopKind::Stop;
			return res;
		case Instruction::ADD:
		{
			u256 const a = pop();
			u256 const b = pop();
			push(a + b);
			break;
		}
		case Instruction::MUL:
		{
			u256 const a = pop();
			u256 const b = pop();
			push(a * b);
			break;
		}
		case Instruction::SUB:
		{
			u256 const a = pop();
			u256 const b = pop();
			push(a - b);
			break;
		}
		case Instruction::DIV:
		{
			u256 const a = pop();
			u256 const b = pop();
			push(b == 0 ? u256(0) : a / b);
			break;
		}
		case Instruction::MOD:
		{
			u256 const a = pop();
			u256 const b = pop();
			push(b == 0 ? u256(0) : a % b);
			break;
		}
		case Instruction::EXP:
		{
			u256 const base = pop();
			u256 const exponent = pop();
			push(exp256(base, exponent));
			break;
		}
		case Instruction::LT:
		{
			u256 const a = pop();
			u256 const b = pop();
			push(a < b ? 1 : 0);
			break;
		}
		case Instruction::GT:
		{
			u256 const a = pop();
			u256 const b = pop();
			push(a > b ? 1 : 0);
			break;
		}
		case Instruction::SLT:
		{
			s256 const a = u2s(pop());
			s256 const b = u2s(pop());
			push(a < b ? 1 : 0);
			break;
		}
		case Instruction::SGT:
		{
			s256 const a = u2s(pop());
			s256 const b = u2s(pop());
			push(a > b ? 1 : 0);
			break;
		}
		case Instruction::EQ:
		{
			u256 const a = pop();
			u256 const b = pop();
			push(a == b ? 1 : 0);
			break;
		}
		case Instruction::ISZERO:
			push(pop() == 0 ? 1 : 0);
			break;
		case Instruction::AND:
		{
			u256 const a = pop();
			u256 const b = pop();
			push(a & b);
			break;
		}
		case Instruction::OR:
		{
			u256 const a = pop();
			u256 const b = pop();
			push(a | b);
			break;
		}
		case Instruction::XOR:
		{
			u256 const a = pop();
			u256 const b = pop();
			push(a ^ b);
			break;
		}
		case Instruction::NOT:
			push(~pop());
			break;
		case Instruction::BYTE:
		{
			u256 const idx = pop();
			u256 const val = pop();
			push(idx >= 32 ? u256(0) : ((val >> (8 * (31 - static_cast<unsigned>(idx)))) & 0xff));
			break;
		}
		case Instruction::SHL:
		{
			u256 const shift = pop();
			u256 const val = pop();
			push(shift >= 256 ? u256(0) : (val << static_cast<unsigned>(shift)));
			break;
		}
		case Instruction::SHR:
		{
			u256 const shift = pop();
			u256 const val = pop();
			push(shift >= 256 ? u256(0) : (val >> static_cast<unsigned>(shift)));
			break;
		}
		case Instruction::SAR:
		{
			u256 const shift = pop();
			s256 const val = u2s(pop());
			if (shift >= 256)
				push(val < 0 ? ~u256(0) : u256(0));
			else
				push(s2u(val >> static_cast<unsigned>(shift)));
			break;
		}
		case Instruction::KECCAK256:
		{
			u256 const offArg = pop();
			u256 const szArg = pop();
			size_t const off = ensureMemRange(offArg, szArg);
			size_t const sz = static_cast<size_t>(szArg);
			bytesConstRef const slice(sz > 0 ? memory.data() + off : nullptr, sz);
			push(u256(util::keccak256(slice)));
			break;
		}
		case Instruction::ADDRESS:
			push(u256(0x1000));
			break;
		case Instruction::CALLER:
			push(u256(0x2000));
			break;
		case Instruction::CALLVALUE:
		case Instruction::CALLTOKENVALUE:
		case Instruction::CALLTOKENID:
			push(0);
			break;
		case Instruction::CALLDATALOAD:
		{
			u256 const offArg = pop();
			if (offArg >= u256(_calldata.size()))
				push(0);
			else
			{
				size_t const base = static_cast<size_t>(offArg);
				size_t const remaining = _calldata.size() - base;
				u256 word = 0;
				for (size_t k = 0; k < 32; ++k)
				{
					word <<= 8;
					if (k < remaining)
						word |= _calldata[base + k];
				}
				push(word);
			}
			break;
		}
		case Instruction::CALLDATASIZE:
			push(_calldata.size());
			break;
		case Instruction::CALLDATACOPY:
		{
			u256 const destOff = pop();
			u256 const srcOff = pop();
			u256 const sz = pop();
			copyPadded(_calldata, destOff, srcOff, sz);
			break;
		}
		case Instruction::CODESIZE:
			push(_code.size());
			break;
		case Instruction::CODECOPY:
		{
			u256 const destOff = pop();
			u256 const srcOff = pop();
			u256 const sz = pop();
			copyPadded(_code, destOff, srcOff, sz);
			break;
		}
		case Instruction::RETURNDATASIZE:
			push(lastReturnData.size());
			break;
		case Instruction::RETURNDATACOPY:
		{
			u256 const destOff = pop();
			u256 const srcOff = pop();
			u256 const sz = pop();
			if (srcOff > u256(lastReturnData.size()) || sz > u256(lastReturnData.size()) - srcOff)
				BOOST_FAIL("TVM test RETURNDATACOPY out of bounds");
			copyPadded(lastReturnData, destOff, srcOff, sz);
			break;
		}
		case Instruction::POP:
			(void)pop();
			break;
		case Instruction::MLOAD:
		{
			size_t const off = ensureMemRange(pop(), 32);
			push(fromBigEndian<u256>(bytesConstRef(memory.data() + off, 32)));
			break;
		}
		case Instruction::MSTORE:
		{
			u256 const offArg = pop();
			u256 const val = pop();
			size_t const off = ensureMemRange(offArg, 32);
			bytes const encoded = toBigEndian(val);
			std::copy(encoded.begin(), encoded.end(), memory.begin() + static_cast<ptrdiff_t>(off));
			break;
		}
		case Instruction::MSTORE8:
		{
			u256 const offArg = pop();
			u256 const val = pop();
			size_t const off = ensureMemRange(offArg, 1);
			memory[off] = static_cast<uint8_t>(val & 0xff);
			break;
		}
		case Instruction::JUMP:
			pc = validateJumpDest(pop());
			break;
		case Instruction::JUMPI:
		{
			u256 const dest = pop();
			u256 const cond = pop();
			if (cond != 0)
				pc = validateJumpDest(dest);
			break;
		}
		case Instruction::PC:
			push(curPc);
			break;
		case Instruction::MSIZE:
			push(memory.size());
			break;
		case Instruction::GAS:
			push(u256(10000000));
			break;
		case Instruction::JUMPDEST:
			break;
		case Instruction::MCOPY:
		{
			u256 const destOffArg = pop();
			u256 const srcOffArg = pop();
			u256 const szArg = pop();
			if (szArg > 0)
			{
				size_t const destOff = ensureMemRange(destOffArg, szArg);
				size_t const srcOff = ensureMemRange(srcOffArg, szArg);
				std::memmove(memory.data() + destOff, memory.data() + srcOff, static_cast<size_t>(szArg));
			}
			break;
		}
		case Instruction::CREATE:
		{
			(void)pop(); // value
			u256 const offArg = pop();
			u256 const szArg = pop();
			(void)ensureMemRange(offArg, szArg);
			++res.createCount;
			lastReturnData = _cfg.createReturnData;
			push(_cfg.createReturn);
			break;
		}
		case Instruction::CREATE2:
		{
			(void)pop(); // value
			u256 const offArg = pop();
			u256 const szArg = pop();
			(void)pop(); // salt
			(void)ensureMemRange(offArg, szArg);
			++res.create2Count;
			lastReturnData = _cfg.createReturnData;
			push(_cfg.createReturn);
			break;
		}
		case Instruction::STATICCALL:
		{
			(void)pop(); // gas
			u256 const target = pop();
			u256 const argOff = pop();
			u256 const argSize = pop();
			u256 const retOff = pop();
			u256 const retSize = pop();
			(void)ensureMemRange(argOff, argSize);
			(void)ensureMemRange(retOff, retSize);
			BOOST_REQUIRE_EQUAL(target, u256(1));
			++res.ecrecoverCount;
			if (_cfg.ecrecoverReturn.has_value())
			{
				lastReturnData = toBigEndian(*_cfg.ecrecoverReturn);
				u256 const toCopy = std::min(retSize, u256(lastReturnData.size()));
				copyPadded(lastReturnData, retOff, 0, toCopy);
			}
			else
				lastReturnData.clear();
			push(1);
			break;
		}
		case Instruction::RETURN:
		{
			u256 const offArg = pop();
			u256 const szArg = pop();
			size_t const off = ensureMemRange(offArg, szArg);
			size_t const sz = static_cast<size_t>(szArg);
			if (sz > 0)
				res.output.assign(
					memory.begin() + static_cast<ptrdiff_t>(off),
					memory.begin() + static_cast<ptrdiff_t>(off + sz)
				);
			res.stopKind = TvmStopKind::Return;
			return res;
		}
		case Instruction::REVERT:
		{
			u256 const offArg = pop();
			u256 const szArg = pop();
			size_t const off = ensureMemRange(offArg, szArg);
			size_t const sz = static_cast<size_t>(szArg);
			if (sz > 0)
				res.output.assign(
					memory.begin() + static_cast<ptrdiff_t>(off),
					memory.begin() + static_cast<ptrdiff_t>(off + sz)
				);
			res.stopKind = TvmStopKind::Revert;
			return res;
		}
		case Instruction::INVALID:
			res.stopKind = TvmStopKind::Invalid;
			return res;
		default:
			BOOST_FAIL("Unsupported opcode in TVM behavioral check: 0x" + util::toHex(bytes{rawOp}));
		}
	}
	BOOST_FAIL("TVM behavioral check exceeded step limit");
	return res;
}

Json generateExperimentalStandardJson(bool _viaIR, Json const& _debugInfoSelection, Json const& _outputSelection, Code const& _code = SolidityCode(), bool _advancedOutputSelection = false)
{
	Json result = generateStandardJson(_viaIR, _debugInfoSelection, _outputSelection, _code, _advancedOutputSelection);
	result["settings"]["experimental"] = true;
	return result;
}

} // end anonymous namespace

BOOST_AUTO_TEST_SUITE(StandardCompiler)

BOOST_AUTO_TEST_CASE(assume_object_input)
{
	Json result;

	/// Use the native JSON interface of StandardCompiler to trigger these
	frontend::StandardCompiler compiler;
	result = compiler.compile(Json());
	BOOST_CHECK(containsError(result, "JSONError", "Input is not a JSON object."));
	result = compiler.compile(Json("INVALID"));
	BOOST_CHECK(containsError(result, "JSONError", "Input is not a JSON object."));

	/// Use the string interface of StandardCompiler to trigger these
	result = compile("");
	BOOST_CHECK(containsError(result, "JSONError", "parse error at line 1, column 1: attempting to parse an empty input; check that your input string or stream contains the expected JSON"));
	result = compile("invalid");
	BOOST_CHECK(containsError(result, "JSONError", "parse error at line 1, column 1: syntax error while parsing value - invalid literal; last read: 'i'"));
	result = compile("\"invalid\"");
	BOOST_CHECK(containsError(result, "JSONError", "Input is not a JSON object."));
	result = compile("{}");
	BOOST_CHECK(containsError(result, "JSONError", "No input sources specified."));
	BOOST_CHECK(!containsAtMostWarnings(result));
}

BOOST_AUTO_TEST_CASE(settings_must_be_an_object)
{
	frontend::StandardCompiler compiler;
	for (Json const& invalidSettings: {Json(nullptr), Json::array()})
	{
		Json input = SolidityCode().json();
		input["settings"] = invalidSettings;
		Json result = compiler.compile(input);
		BOOST_CHECK(containsError(result, "JSONError", "\"settings\" must be an object"));
	}
}

BOOST_AUTO_TEST_CASE(metadata_settings_must_be_an_object)
{
	frontend::StandardCompiler compiler;
	for (Json const& invalidMetadataSettings: {Json(nullptr), Json::array()})
	{
		Json input = SolidityCode().json();
		input["settings"]["metadata"] = invalidMetadataSettings;
		Json result = compiler.compile(input);
		BOOST_CHECK(containsError(result, "JSONError", "\"settings.metadata\" must be an object"));
	}
}

BOOST_AUTO_TEST_CASE(output_selection_must_be_an_object)
{
	frontend::StandardCompiler compiler;
	for (Json const& invalidOutputSelection: {Json(nullptr), Json::array()})
	{
		Json input = SolidityCode().json();
		input["settings"]["outputSelection"] = invalidOutputSelection;
		Json result = compiler.compile(input);
		BOOST_CHECK(containsError(result, "JSONError", "\"settings.outputSelection\" must be an object"));
	}
}

BOOST_AUTO_TEST_CASE(language_must_be_a_string)
{
	frontend::StandardCompiler compiler;
	for (Json const& invalidLanguage: {Json(nullptr), Json::array()})
	{
		Json input = SolidityCode().json();
		input["language"] = invalidLanguage;
		Json result = compiler.compile(input);
		BOOST_CHECK(containsError(result, "JSONError", "\"language\" must be a string."));
	}
}

BOOST_AUTO_TEST_CASE(smtlib2responses_must_be_an_object)
{
	frontend::StandardCompiler compiler;
	for (Json const& invalidResponses: {Json(nullptr), Json::array()})
	{
		Json input = SolidityCode().json();
		input["auxiliaryInput"]["smtlib2responses"] = invalidResponses;
		Json result = compiler.compile(input);
		BOOST_CHECK(containsError(result, "JSONError", "\"auxiliaryInput.smtlib2responses\" must be an object."));
	}
}

BOOST_AUTO_TEST_CASE(debug_info_components_must_be_strings)
{
	frontend::StandardCompiler compiler;
	for (Json const& invalidComponent: {Json(nullptr), Json(1)})
	{
		Json input = SolidityCode().json();
		input["settings"]["debug"]["debugInfo"] = Json::array({invalidComponent});
		Json result = compiler.compile(input);
		BOOST_CHECK(containsError(result, "JSONError", "Every value in settings.debug.debugInfo must be a string."));
	}
}

BOOST_AUTO_TEST_CASE(invalid_language)
{
	char const* input = R"(
	{
		"language": "INVALID",
		"sources": { "name": { "content": "abc" } }
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsError(result, "JSONError", "Only \"Solidity\", \"Yul\", \"SolidityAST\" or \"EVMAssembly\" is supported as a language."));
}

BOOST_AUTO_TEST_CASE(valid_language)
{
	char const* input = R"(
	{
		"language": "Solidity"
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(!containsError(result, "JSONError", "Only \"Solidity\" or \"Yul\" is supported as a language."));
}

BOOST_AUTO_TEST_CASE(no_sources)
{
	char const* input = R"(
	{
		"language": "Solidity"
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsError(result, "JSONError", "No input sources specified."));
}

BOOST_AUTO_TEST_CASE(no_sources_empty_object)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"sources": {}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsError(result, "JSONError", "No input sources specified."));
}

BOOST_AUTO_TEST_CASE(no_sources_empty_array)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"sources": []
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsError(result, "JSONError", "\"sources\" is not a JSON object."));
}

BOOST_AUTO_TEST_CASE(sources_is_array)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"sources": ["aa", "bb"]
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsError(result, "JSONError", "\"sources\" is not a JSON object."));
}

BOOST_AUTO_TEST_CASE(unexpected_trailing_test)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"sources": {
			"A": {
				"content": "contract A { function f() {} }"
			}
		}
	}
	}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsError(result, "JSONError", "parse error at line 10, column 2: syntax error while parsing value - unexpected '}'; expected end of input"));
}

BOOST_AUTO_TEST_CASE(smoke_test)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"sources": {
			"empty": {
				"content": ""
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsAtMostWarnings(result));
}

BOOST_AUTO_TEST_CASE(optimizer_enabled_not_boolean)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"optimizer": {
				"enabled": "wrong"
			}
		},
		"sources": {
			"empty": {
				"content": ""
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsError(result, "JSONError", "The \"enabled\" setting must be a Boolean."));
}

BOOST_AUTO_TEST_CASE(optimizer_runs_not_a_number)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"optimizer": {
				"enabled": true,
				"runs": "not a number"
			}
		},
		"sources": {
			"empty": {
				"content": ""
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsError(result, "JSONError", "The \"runs\" setting must be an unsigned number."));
}

BOOST_AUTO_TEST_CASE(optimizer_runs_not_an_unsigned_number)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"optimizer": {
				"enabled": true,
				"runs": -1
			}
		},
		"sources": {
			"empty": {
				"content": ""
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsError(result, "JSONError", "The \"runs\" setting must be an unsigned number."));
}

BOOST_AUTO_TEST_CASE(basic_compilation)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"sources": {
			"fileA": {
				"content": "contract A { }"
			}
		},
		"settings": {
			"outputSelection": {
				"fileA": {
					"A": [ "abi", "devdoc", "userdoc", "evm.bytecode", "evm.assembly", "evm.gasEstimates", "evm.legacyAssembly", "metadata" ],
					"": [ "ast" ]
				}
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsAtMostWarnings(result));
	Json contract = getContractResult(result, "fileA", "A");
	BOOST_CHECK(contract.is_object());
	BOOST_CHECK(contract["abi"].is_array());
	BOOST_CHECK_EQUAL(util::jsonCompactPrint(contract["abi"]), "[]");
	BOOST_CHECK(contract["devdoc"].is_object());
	BOOST_CHECK_EQUAL(util::jsonCompactPrint(contract["devdoc"]), R"({"kind":"dev","methods":{},"version":1})");
	BOOST_CHECK(contract["userdoc"].is_object());
	BOOST_CHECK_EQUAL(util::jsonCompactPrint(contract["userdoc"]), R"({"kind":"user","methods":{},"version":1})");
	BOOST_CHECK(contract["evm"].is_object());
	/// @TODO check evm.methodIdentifiers, legacyAssembly, bytecode, deployedBytecode
	BOOST_CHECK(contract["evm"]["bytecode"].is_object());
	BOOST_CHECK(contract["evm"]["bytecode"]["object"].is_string());
	BOOST_CHECK_EQUAL(
		solidity::test::bytecodeSansMetadata(contract["evm"]["bytecode"]["object"].get<std::string>()),
		std::string("6080604052348015600e575f5ffd5b50d380156019575f5ffd5b50d280156024575f5ffd5b5060") +
		(VersionIsRelease ? "3e" : util::toHex(bytes{uint8_t(60 + VersionStringStrict.size())})) +
		"8060305f395ff3fe60806040525f5ffdfe"
	);
	BOOST_CHECK(contract["evm"]["assembly"].is_string());
	BOOST_CHECK(contract["evm"]["assembly"].get<std::string>().find(
		"    /* \"fileA\":0:14  contract A { } */\n  mstore(0x40, 0x80)\n  "
		"callvalue\n  dup1\n  "
		"iszero\n  tag_1\n  jumpi\n  "
		"revert(0x00, 0x00)\n"
		"tag_1:\n  pop\n  calltokenid\n  dup1\n  "
		"iszero\n  tag_2\n  jumpi\n  "
		"revert(0x00, 0x00)\n"
		"tag_2:\n  pop\n  calltokenvalue\n  dup1\n  "
		"iszero\n  tag_3\n  jumpi\n  "
		"revert(0x00, 0x00)\n"
		"tag_3:\n  pop\n  dataSize(sub_0)\n  dup1\n  "
		"dataOffset(sub_0)\n  0x00\n  codecopy\n  0x00\n  return\nstop\n\nsub_0: assembly {\n        "
		"/* \"fileA\":0:14  contract A { } */\n      mstore(0x40, 0x80)\n      "
		"revert(0x00, 0x00)\n\n    auxdata: 0xa26474726f6e582212"
	) == 0);
	BOOST_CHECK(contract["evm"]["gasEstimates"].is_object());
	BOOST_CHECK_EQUAL(contract["evm"]["gasEstimates"].size(), 1);
	BOOST_CHECK(contract["evm"]["gasEstimates"]["creation"].is_object());
	BOOST_CHECK_EQUAL(contract["evm"]["gasEstimates"]["creation"].size(), 3);
	BOOST_CHECK(contract["evm"]["gasEstimates"]["creation"]["codeDepositCost"].is_string());
	BOOST_CHECK(contract["evm"]["gasEstimates"]["creation"]["executionCost"].is_string());
	BOOST_CHECK(contract["evm"]["gasEstimates"]["creation"]["totalCost"].is_string());
	BOOST_CHECK_EQUAL(
		u256(contract["evm"]["gasEstimates"]["creation"]["codeDepositCost"].get<std::string>()) +
		u256(contract["evm"]["gasEstimates"]["creation"]["executionCost"].get<std::string>()),
		u256(contract["evm"]["gasEstimates"]["creation"]["totalCost"].get<std::string>())
	);
	// Lets take the top level `.code` section (the "deployer code"), that should expose most of the features of
	// the assembly JSON. What we want to check here is Operation, Push, PushTag, PushSub, PushSubSize and Tag.
	BOOST_CHECK(contract["evm"]["legacyAssembly"].is_object());
	BOOST_CHECK(contract["evm"]["legacyAssembly"][".code"].is_array());
	BOOST_CHECK_EQUAL(
		util::jsonCompactPrint(contract["evm"]["legacyAssembly"][".code"]),
		"[{\"begin\":0,\"end\":14,\"name\":\"PUSH\",\"source\":0,\"value\":\"80\"},"
		"{\"begin\":0,\"end\":14,\"name\":\"PUSH\",\"source\":0,\"value\":\"40\"},"
		"{\"begin\":0,\"end\":14,\"name\":\"MSTORE\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"CALLVALUE\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"DUP1\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"ISZERO\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"PUSH [tag]\",\"source\":0,\"value\":\"1\"},"
		"{\"begin\":0,\"end\":14,\"name\":\"JUMPI\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"PUSH\",\"source\":0,\"value\":\"0\"},"
		"{\"begin\":0,\"end\":14,\"name\":\"PUSH\",\"source\":0,\"value\":\"0\"},"
		"{\"begin\":0,\"end\":14,\"name\":\"REVERT\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"tag\",\"source\":0,\"value\":\"1\"},"
		"{\"begin\":0,\"end\":14,\"name\":\"JUMPDEST\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"POP\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"CALLTOKENID\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"DUP1\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"ISZERO\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"PUSH [tag]\",\"source\":0,\"value\":\"2\"},"
		"{\"begin\":0,\"end\":14,\"name\":\"JUMPI\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"PUSH\",\"source\":0,\"value\":\"0\"},"
		"{\"begin\":0,\"end\":14,\"name\":\"PUSH\",\"source\":0,\"value\":\"0\"},"
		"{\"begin\":0,\"end\":14,\"name\":\"REVERT\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"tag\",\"source\":0,\"value\":\"2\"},"
		"{\"begin\":0,\"end\":14,\"name\":\"JUMPDEST\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"POP\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"CALLTOKENVALUE\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"DUP1\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"ISZERO\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"PUSH [tag]\",\"source\":0,\"value\":\"3\"},"
		"{\"begin\":0,\"end\":14,\"name\":\"JUMPI\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"PUSH\",\"source\":0,\"value\":\"0\"},"
		"{\"begin\":0,\"end\":14,\"name\":\"PUSH\",\"source\":0,\"value\":\"0\"},"
		"{\"begin\":0,\"end\":14,\"name\":\"REVERT\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"tag\",\"source\":0,\"value\":\"3\"},"
		"{\"begin\":0,\"end\":14,\"name\":\"JUMPDEST\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"POP\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"PUSH #[$]\",\"source\":0,\"value\":\"0000000000000000000000000000000000000000000000000000000000000000\"},"
		"{\"begin\":0,\"end\":14,\"name\":\"DUP1\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"PUSH [$]\",\"source\":0,\"value\":\"0000000000000000000000000000000000000000000000000000000000000000\"},"
		"{\"begin\":0,\"end\":14,\"name\":\"PUSH\",\"source\":0,\"value\":\"0\"},"
		"{\"begin\":0,\"end\":14,\"name\":\"CODECOPY\",\"source\":0},"
		"{\"begin\":0,\"end\":14,\"name\":\"PUSH\",\"source\":0,\"value\":\"0\"},"
		"{\"begin\":0,\"end\":14,\"name\":\"RETURN\",\"source\":0}]"
	);
	BOOST_CHECK(contract["metadata"].is_string());
	BOOST_CHECK(solidity::test::isValidMetadata(contract["metadata"].get<std::string>()));
	BOOST_CHECK(result["sources"].is_object());
	BOOST_CHECK(result["sources"]["fileA"].is_object());
	BOOST_CHECK(result["sources"]["fileA"]["ast"].is_object());
	BOOST_CHECK_EQUAL(
		util::jsonCompactPrint(result["sources"]["fileA"]["ast"]),
		"{\"absolutePath\":\"fileA\",\"exportedSymbols\":{\"A\":[1]},\"id\":2,\"nodeType\":\"SourceUnit\",\"nodes\":[{\"abstract\":false,"
		"\"baseContracts\":[],\"canonicalName\":\"A\",\"contractDependencies\":[],"
		"\"contractKind\":\"contract\",\"fullyImplemented\":true,\"id\":1,"
		"\"linearizedBaseContracts\":[1],\"name\":\"A\",\"nameLocation\":\"9:1:0\",\"nodeType\":\"ContractDefinition\",\"nodes\":[],\"scope\":2,"
		"\"src\":\"0:14:0\",\"usedErrors\":[],\"usedEvents\":[]}],\"src\":\"0:14:0\"}"
	);
}

BOOST_AUTO_TEST_CASE(tron_calldata_address_cleanup)
{
	std::string const sourceCode = R"(
// SPDX-License-Identifier: UNLICENSED
pragma solidity ^0.8.0;
interface I {}
type MyAddress is address;
type MyPayableAddress is address payable;
struct S {
    address a;
    address payable p;
    I c;
    MyAddress m;
    MyPayableAddress mp;
}
contract C {
    address[] storedAddrs;
    I[] storedContracts;
    MyAddress[] storedWrapped;
    S storedStruct;
    function readAddr(address[] calldata a) external payable returns (uint256 r) {
        address x = a[0];
        assembly { r := x }
    }
    function readPayable(address payable[] calldata a) external payable returns (uint256 r) {
        address payable x = a[0];
        assembly { r := x }
    }
    function readContract(I[] calldata a) external payable returns (uint256 r) {
        I x = a[0];
        assembly { r := x }
    }
    function readWrapped(MyAddress[] calldata a) external payable returns (uint256 r) {
        MyAddress x = a[0];
        assembly { r := x }
    }
    function readWrappedPayable(MyPayableAddress[] calldata a) external payable returns (uint256 r) {
        MyPayableAddress x = a[0];
        assembly { r := x }
    }
    function readStruct(S calldata s) external payable returns (S memory) {
        storedStruct = s;
        return s;
    }
    function readUint(uint24[] calldata u) external payable returns (uint24) {
        return u[0];
    }
    function storeArrays(address[] calldata a, I[] calldata c, MyAddress[] calldata m) external payable {
        storedAddrs = a;
        storedContracts = c;
        storedWrapped = m;
    }
}
)";
	for (bool viaIR: {false, true})
		for (bool optimize: {false, true})
		{
			Json input = createLanguageAndSourcesSection("Solidity", {{"A.sol", sourceCode}});
			input["settings"]["viaIR"] = viaIR;
			input["settings"]["optimizer"]["enabled"] = optimize;
			input["settings"]["outputSelection"]["*"]["*"] =
				viaIR ? Json::array({"ir", "evm.deployedBytecode.object"}) : Json::array({"evm.deployedBytecode.object"});
			Json const output = compile(input.dump());
			BOOST_REQUIRE(containsAtMostWarnings(output));

			if (viaIR && !optimize)
			{
				std::string const ir = output["contracts"]["A.sol"]["C"]["ir"].get<std::string>();
				auto extractFunction = [&](std::string const& _prefix) {
					size_t const start = ir.find("function " + _prefix);
					BOOST_REQUIRE_MESSAGE(start != std::string::npos, "Missing " + _prefix);
					size_t const openBrace = ir.find('{', start);
					BOOST_REQUIRE(openBrace != std::string::npos);
					size_t const openParen = ir.find('(', start);
					BOOST_REQUIRE(openParen != std::string::npos && openParen < openBrace);
					int depth = 0;
					for (size_t i = openBrace; i < ir.size(); ++i)
					{
						if (ir[i] == '{')
							++depth;
						else if (ir[i] == '}' && --depth == 0)
							return ir.substr(start, i - start + 1);
					}
					BOOST_FAIL("Unclosed function " + _prefix);
					return std::string{};
				};

				for (std::string const& helper: {
					std::string("read_from_calldatat_address("),
					std::string("read_from_calldatat_address_payable("),
					std::string("read_from_calldatat_contract$_I_$"),
					std::string("read_from_calldatat_userDefinedValueType$_MyAddress_$"),
					std::string("read_from_calldatat_userDefinedValueType$_MyPayableAddress_$")
				})
				{
					std::string const body = extractFunction(helper);
					BOOST_TEST_MESSAGE(helper);
					BOOST_TEST(body.find("validator_revert_") != std::string::npos);
					BOOST_TEST(body.find("cleanup_t_") != std::string::npos);
				}

				std::string const uintBody = extractFunction("read_from_calldatat_uint24(");
				BOOST_TEST(uintBody.find("validator_revert_") != std::string::npos);
				BOOST_TEST(uintBody.find("cleanup_") == std::string::npos);
			}
		}
}

BOOST_AUTO_TEST_CASE(tron_builtin_via_ir_codegen_guards)
{
	Json input = createLanguageAndSourcesSection("Solidity", {{"A.sol", R"(
// SPDX-License-Identifier: UNLICENSED
pragma solidity ^0.8.30;
contract C {
    function validate(address account, bytes32 content, bytes[] memory signatures) public view returns (bool) {
        return validatemultisign(account, 0, content, signatures);
    }
    function transfer(address payable target, uint256 value, trcToken tokenId) public {
        target.transferToken(value, tokenId);
    }
    function mint(
        bytes32[9] memory output,
        bytes32[2] memory bindingSignature,
        uint64 value,
        bytes32 signHash,
        bytes32[33] memory frontier,
        uint256 leafCount
    ) public pure returns (bytes32[] memory) {
        return verifyMintProof(output, bindingSignature, value, signHash, frontier, leafCount);
    }
}
)"}});
	input["settings"]["viaIR"] = true;
	input["settings"]["outputSelection"]["*"]["*"] = Json::array({"ir"});

	Json const output = compile(input.dump());
	BOOST_REQUIRE(containsAtMostWarnings(output));
	std::string const ir = output["contracts"]["A.sol"]["C"]["ir"].get<std::string>();
	BOOST_TEST(ir.find("if iszero(gt(0x8000000000000000") != std::string::npos);
	BOOST_TEST(ir.find("exp(2, 63)") == std::string::npos);
	BOOST_TEST(ir.find("if lt(returndatasize(), 0x20)") != std::string::npos);
	BOOST_TEST(ir.find("if mod(returndatasize(), 0x20) { revert(0, 0) }") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(tron_coinbase_address_cleanup)
{
	std::string const sourceCode = R"(
// SPDX-License-Identifier: UNLICENSED
pragma solidity ^0.8.0;
contract HighLevelCoinbase {
    function readCleaned() external view returns (uint256 raw) {
        address a = block.coinbase;
        assembly { raw := a }
    }
}
contract PackedAndCompareCoinbase {
    enum Phase { Init, Running }
    address public lastWitness;
    Phase public phase;
    mapping(address => uint256) public rewards;

    function record(uint256 v) external {
        lastWitness = block.coinbase;
        rewards[block.coinbase] = v;
    }

    function isWitnessCaller() external view returns (bool) {
        return block.coinbase == msg.sender;
    }
}
contract ExplicitMaskCoinbase {
    function manualMask() external view returns (uint256 raw) {
        assembly {
            raw := and(coinbase(), 0xffffffffffffffffffffffffffffffffffffffff)
        }
    }
}
contract RawAssemblyCoinbase {
    function readRaw() external view returns (uint256 raw) {
        assembly { raw := coinbase() }
    }
}
)";

	auto hasCoinbase160Mask = [](std::string const& _code) {
		if (has160Mask(_code))
			return true;
		// Unoptimized via-IR `and(coinbase(), 0xffff...ffff)` emits:
		// `0x01 (dup1|0x01) 0xa0 shl sub coinbase and`.
		std::vector<std::string> tokens;
		for (size_t i = 0; i < _code.size();)
		{
			while (i < _code.size() && std::isspace(static_cast<unsigned char>(_code[i])))
				++i;
			size_t const start = i;
			while (i < _code.size() && !std::isspace(static_cast<unsigned char>(_code[i])))
				++i;
			if (start < i)
				tokens.emplace_back(_code.substr(start, i - start));
		}
		for (size_t i = 0; i + 6 < tokens.size(); ++i)
			if (
				tokens[i] == "0x01" &&
				(tokens[i + 1] == "dup1" || tokens[i + 1] == "0x01") &&
				tokens[i + 2] == "0xa0" &&
				tokens[i + 3] == "shl" &&
				tokens[i + 4] == "sub" &&
				tokens[i + 5] == "coinbase" &&
				tokens[i + 6] == "and"
			)
				return true;
		return false;
	};

	for (bool viaIR: {false, true})
		for (bool optimize: {false, true})
		{
			Json input = createLanguageAndSourcesSection("Solidity", {{"A.sol", sourceCode}});
			input["settings"]["viaIR"] = viaIR;
			input["settings"]["optimizer"]["enabled"] = optimize;
			input["settings"]["debug"]["debugInfo"] = Json::array();
			input["settings"]["outputSelection"]["*"]["*"] =
				viaIR
					? Json::array({"ir", "irOptimized", "evm.assembly"})
					: Json::array({"evm.assembly"});
			Json const output = compile(input.dump());
			BOOST_REQUIRE(containsAtMostWarnings(output));

			auto const& contracts = output["contracts"]["A.sol"];
			// Isolated high-level and explicit-mask contracts contain no other 160-bit masks,
			// so the presence of a 160-bit mask in stripped assembly directly verifies retention.
			for (std::string const& name: {
				std::string("HighLevelCoinbase"),
				std::string("ExplicitMaskCoinbase")
			})
			{
				std::string const asmCode = stripLineComments(
					contracts[name]["evm"]["assembly"].get<std::string>()
				);
				BOOST_TEST_MESSAGE(name + " viaIR=" + std::to_string(viaIR) + " opt=" + std::to_string(optimize));
				BOOST_TEST(asmCode.find("coinbase") != std::string::npos);
				BOOST_TEST(hasCoinbase160Mask(asmCode));
			}

			// Bare assembly `coinbase()` must stay unmasked in all four pipelines.
			std::string const rawAsm = stripLineComments(
				contracts["RawAssemblyCoinbase"]["evm"]["assembly"].get<std::string>()
			);
			BOOST_TEST(rawAsm.find("coinbase") != std::string::npos);
			BOOST_TEST(!hasCoinbase160Mask(rawAsm));

			if (viaIR && !optimize)
			{
				std::string const ir = stripLineComments(
					contracts["HighLevelCoinbase"]["ir"].get<std::string>()
				);
				BOOST_TEST(ir.find("cleanup_t_address_payable(coinbase())") != std::string::npos);
			}
			if (viaIR && optimize)
			{
				std::string const packedOpt = stripLineComments(
					contracts["PackedAndCompareCoinbase"]["irOptimized"].get<std::string>()
				);
				bool const hasCoinbaseMask =
					packedOpt.find("and(coinbase(),") != std::string::npos ||
					packedOpt.find(", coinbase())") != std::string::npos;
				BOOST_TEST(hasCoinbaseMask);
				BOOST_TEST(packedOpt.find("eq(coinbase(), caller())") == std::string::npos);
				BOOST_TEST(packedOpt.find("eq(caller(), coinbase())") == std::string::npos);
				BOOST_TEST(packedOpt.find("mstore(0, coinbase())") == std::string::npos);

				for (std::string const& name: {
					std::string("HighLevelCoinbase"),
					std::string("ExplicitMaskCoinbase")
				})
				{
					std::string const optIr = stripLineComments(
						contracts[name]["irOptimized"].get<std::string>()
					);
					bool const retainsMask =
						optIr.find("and(coinbase(),") != std::string::npos ||
						optIr.find(", coinbase())") != std::string::npos;
					BOOST_TEST(retainsMask);
				}

				std::string const rawOptIr = stripLineComments(
					contracts["RawAssemblyCoinbase"]["irOptimized"].get<std::string>()
				);
				BOOST_TEST(rawOptIr.find("coinbase()") != std::string::npos);
				BOOST_TEST(!has160Mask(rawOptIr));
				BOOST_TEST(rawOptIr.find("and(coinbase(),") == std::string::npos);
			}
		}
}

BOOST_AUTO_TEST_CASE(tron_transfer_token_narrowed_id)
{
	for (bool optimize: {false, true})
	{
		auto runtimeFor = [&](std::string const& _tokenId) {
			std::string sourceCode = R"(
// SPDX-License-Identifier: UNLICENSED
pragma solidity ^0.8.0;
contract C {
    function transfer(address payable recipient, uint256 x) external {
        recipient.transferToken(100, TOKEN_ID);
    }
    function transferConstant(address payable recipient) external {
        uint256 x = (1 << 64) + 1000001;
        recipient.transferToken(100, TOKEN_ID);
    }
}
)";
			boost::replace_all(sourceCode, "TOKEN_ID", _tokenId);
			Json input = createLanguageAndSourcesSection("Solidity", {{"A.sol", sourceCode}});
			input["settings"]["optimizer"]["enabled"] = optimize;
			input["settings"]["metadata"]["appendCBOR"] = false;
			input["settings"]["outputSelection"]["*"]["*"] = Json::array({"evm.deployedBytecode.object"});
			Json const output = compile(input.dump());
			BOOST_REQUIRE(containsAtMostWarnings(output));
			return output["contracts"]["A.sol"]["C"]["evm"]["deployedBytecode"]["object"].get<std::string>();
		};
		// Implicit widening to trcToken must consume the same value as explicit widening.
		std::string const cleaned = runtimeFor("uint256(uint24(x))");
		BOOST_CHECK_EQUAL(runtimeFor("uint24(x)"), cleaned);
		BOOST_CHECK(runtimeFor("x") != cleaned);
	}
}

BOOST_AUTO_TEST_CASE(tron_create_ecrecover_address_cleanup)
{
	std::string const sourceCode = R"(
// SPDX-License-Identifier: UNLICENSED
pragma solidity ^0.8.0;
contract Child {
    constructor(bool fail) {
        require(!fail, "boom");
    }
}
contract CreateOnly {
    function createRaw() external returns (uint256 raw) {
        Child c = new Child(false);
        assembly { raw := c }
    }
}
contract Create2Only {
    function create2Raw(bytes32 salt) external returns (uint256 raw) {
        Child c = new Child{salt: salt}(false);
        assembly { raw := c }
    }
}
contract TryCreateOnly {
    function tryCreateRaw(bool fail) external returns (bool ok, uint256 raw) {
        try new Child(fail) returns (Child c) {
            ok = true;
            assembly { raw := c }
        } catch {
            ok = false;
        }
    }
}
contract TryCreate2Only {
    function tryCreate2Raw(bytes32 salt, bool fail) external returns (bool ok, uint256 raw) {
        try new Child{salt: salt}(fail) returns (Child c) {
            ok = true;
            assembly { raw := c }
        } catch {
            ok = false;
        }
    }
}
contract EcrecoverOnly {
    function ecrecoverRaw(bytes32 h, uint8 v, bytes32 r, bytes32 s) external pure returns (uint256 raw) {
        address signer = ecrecover(h, v, r, s);
        assembly { raw := signer }
    }
}
contract ImmutableCreateOnly {
    Child immutable immChild;

    constructor() {
        immChild = new Child(false);
    }

    function readRaw() external view returns (uint256 rawChild) {
        Child c = immChild;
        assembly { rawChild := c }
    }
}
contract ImmutableEcrecoverOnly {
    address immutable immSigner;

    constructor(bytes32 h, uint8 v, bytes32 r, bytes32 s) {
        immSigner = ecrecover(h, v, r, s);
    }

    function readRaw() external view returns (uint256 rawSigner) {
        address s = immSigner;
        assembly { rawSigner := s }
    }
}
contract Sha256Only {
    function checkSha256(bytes memory data) external pure returns (bytes32) {
        return sha256(data);
    }
}
contract Ripemd160Only {
    function checkRipemd160(bytes memory data) external pure returns (bytes20) {
        return ripemd160(data);
    }
}
contract ValidateMultiSignOnly {
    function checkMulti(uint256 p, bytes32 h) external view returns (bool) {
        bytes[] memory sigs = new bytes[](0);
        return validatemultisign(address(0), p, h, sigs);
    }
}
contract BatchValidateSignOnly {
    function checkBatch(bytes32 h) external view returns (bytes32) {
        bytes[] memory sigs = new bytes[](0);
        address[] memory addrs = new address[](0);
        return batchvalidatesign(h, sigs, addrs);
    }
}
)";
	BOOST_TEST(!has160Mask("0xa0\nsub\n"));
	BOOST_TEST(!has160Mask("0xffffffffffffffffffffffffffffffffffffffffffff\n"));
	BOOST_TEST(has160Mask("0xffffffffffffffffffffffffffffffffffffffff\n"));
	BOOST_TEST(has160Mask("0x01\ndup1\n0xa0\nshl\nsub\nand\n"));

	for (bool viaIR: {false, true})
		for (bool optimize: {false, true})
		{
			Json input = createLanguageAndSourcesSection("Solidity", {{"A.sol", sourceCode}});
			input["settings"]["viaIR"] = viaIR;
			input["settings"]["optimizer"]["enabled"] = optimize;
			input["settings"]["debug"]["debugInfo"] = Json::array();
			input["settings"]["outputSelection"]["*"]["*"] =
				viaIR
					? Json::array({"ir", "irOptimized", "evm.assembly", "evm.deployedBytecode.object"})
					: Json::array({"evm.assembly", "evm.deployedBytecode.object"});
			Json const output = compile(input.dump());
			BOOST_REQUIRE(containsAtMostWarnings(output));

			auto const& contracts = output["contracts"]["A.sol"];
			// Every isolated single-producer contract (with no public getters or typed address
			// parameters) must emit a 160-bit mask in both Legacy and via-IR.
			for (std::string const& name: {
				std::string("CreateOnly"),
				std::string("Create2Only"),
				std::string("TryCreateOnly"),
				std::string("TryCreate2Only"),
				std::string("EcrecoverOnly"),
				std::string("ImmutableCreateOnly"),
				std::string("ImmutableEcrecoverOnly")
			})
			{
				std::string const asmText = stripLineComments(
					contracts[name]["evm"]["assembly"].get<std::string>()
				);
				BOOST_TEST_MESSAGE(
					name + " viaIR=" + std::to_string(viaIR) + " opt=" + std::to_string(optimize)
				);
				BOOST_TEST(has160Mask(asmText));
			}

			// Verify inline assembly ordering (raw create/create2 drives branch `jumpi` BEFORE
			// any 160-bit mask) and post-staticcall isolation whenever cleanup is inlined
			// (Legacy unoptimized/optimized and via-IR optimized).
			// Unoptimized via-IR calls out-of-line `cleanup_t_address(...)` and is verified on IR below.
			if (!viaIR || optimize)
			{
				for (auto const& [name, op]: std::vector<std::pair<std::string, std::string>>{
					{"CreateOnly", "create\n"},
					{"Create2Only", "create2\n"},
					{"TryCreateOnly", "create\n"},
					{"TryCreate2Only", "create2\n"},
					{"ImmutableCreateOnly", "create\n"}
				})
				{
					std::string const asmText = stripLineComments(
						contracts[name]["evm"]["assembly"].get<std::string>()
					);
					size_t const opPos = asmText.find(op);
					BOOST_REQUIRE_MESSAGE(opPos != std::string::npos, name + " missing " + op);
					size_t const jumpiPos = asmText.find("jumpi", opPos);
					size_t const maskPos = find160MaskPos(asmText, opPos);
					BOOST_REQUIRE_MESSAGE(jumpiPos != std::string::npos, name + " missing jumpi");
					BOOST_REQUIRE_MESSAGE(maskPos != std::string::npos, name + " missing 160-bit mask");
					BOOST_TEST_MESSAGE(
						name + " order viaIR=" + std::to_string(viaIR) + " opt=" + std::to_string(optimize)
					);
					BOOST_TEST(opPos < jumpiPos);
					// No 160-bit mask may appear between create/create2 and its raw-result branch.
					BOOST_TEST(jumpiPos < maskPos);
				}

				// Sha256Only has no address types at all: whole assembly must contain zero 160-bit masks.
				std::string const shaAsm = stripLineComments(
					contracts["Sha256Only"]["evm"]["assembly"].get<std::string>()
				);
				BOOST_TEST(!has160Mask(shaAsm));

				// For staticcall-based precompiles, slice from `staticcall` through the function
				// return (`jump\t` / `jump\n` / `return\n`, never stopping at `returndatasize` or `jumpi`).
				auto extractPostStaticcall = [](std::string const& _asmText) {
					size_t const scPos = _asmText.find("staticcall");
					BOOST_REQUIRE(scPos != std::string::npos);
					size_t const nextJumpOut = _asmText.find("jump\t", scPos);
					size_t const nextJumpNl = _asmText.find("jump\n", scPos);
					size_t const nextRetNl = _asmText.find("return\n", scPos);
					size_t const nextRetParen = _asmText.find("return(", scPos);
					size_t endPos = _asmText.size();
					for (size_t candidate: {nextJumpOut, nextJumpNl, nextRetNl, nextRetParen})
						if (candidate != std::string::npos && candidate < endPos)
							endPos = candidate;
					return _asmText.substr(scPos, endPos - scPos);
				};

				std::string const ecPostSc = extractPostStaticcall(
					stripLineComments(contracts["EcrecoverOnly"]["evm"]["assembly"].get<std::string>())
				);
				BOOST_TEST(has160Mask(ecPostSc));

				for (std::string const& name: {
					std::string("ValidateMultiSignOnly"),
					std::string("BatchValidateSignOnly")
				})
				{
					std::string const asmText = stripLineComments(
						contracts[name]["evm"]["assembly"].get<std::string>()
					);
					std::string const postSc = extractPostStaticcall(asmText);
					BOOST_TEST_MESSAGE(
						name + " isolation viaIR=" + std::to_string(viaIR) + " opt=" + std::to_string(optimize)
					);
					BOOST_TEST(postSc.find("mload") != std::string::npos);
					BOOST_TEST(!has160Mask(postSc));
				}
			}

			if (viaIR && !optimize)
			{
				auto verifyCreateOrder = [&](
					std::string const& _contractName,
					std::string const& _op,
					bool _isTry
				) {
					std::string const ir = stripLineComments(
						contracts[_contractName]["ir"].get<std::string>()
					);
					size_t const opPos = ir.find(":= " + _op + "(");
					BOOST_REQUIRE_MESSAGE(opPos != std::string::npos, _contractName + " missing " + _op);
					size_t const letPos = ir.rfind("let ", opPos);
					BOOST_REQUIRE(letPos != std::string::npos);
					std::string const varName = ir.substr(letPos + 4, opPos - (letPos + 4) - 1);
					std::string const checkToken = _isTry
						? ":= iszero(iszero(" + varName + "))"
						: "if iszero(" + varName + ")";
					std::string const cleanToken = varName + " := cleanup_t_address(" + varName + ")";
					size_t const checkPos = ir.find(checkToken, opPos);
					size_t const cleanPos = ir.find(cleanToken, opPos);
					BOOST_REQUIRE_MESSAGE(
						checkPos != std::string::npos, _contractName + " missing raw zero check"
					);
					BOOST_REQUIRE_MESSAGE(
						cleanPos != std::string::npos, _contractName + " missing cleanup"
					);
					BOOST_TEST(checkPos < cleanPos);
				};

				verifyCreateOrder("CreateOnly", "create", false);
				verifyCreateOrder("Create2Only", "create2", false);
				verifyCreateOrder("TryCreateOnly", "create", true);
				verifyCreateOrder("TryCreate2Only", "create2", true);
				verifyCreateOrder("ImmutableCreateOnly", "create", false);

				for (std::string const& name: {
					std::string("EcrecoverOnly"),
					std::string("ImmutableEcrecoverOnly")
				})
				{
					std::string const ir = stripLineComments(
						contracts[name]["ir"].get<std::string>()
					);
					BOOST_TEST(ir.find("cleanup_t_address(mload(0))") != std::string::npos);
				}

				for (std::string const& name: {
					std::string("Sha256Only"),
					std::string("ValidateMultiSignOnly"),
					std::string("BatchValidateSignOnly")
				})
				{
					std::string const ir = stripLineComments(
						contracts[name]["ir"].get<std::string>()
					);
					BOOST_TEST(ir.find("cleanup_t_address(mload(0))") == std::string::npos);
				}

				std::string const ripemdIr = stripLineComments(
					contracts["Ripemd160Only"]["ir"].get<std::string>()
				);
				BOOST_TEST(ripemdIr.find("cleanup_t_address(mload(0))") == std::string::npos);
				BOOST_TEST(ripemdIr.find("shift_left_96(mload(0))") != std::string::npos);
			}

			if (viaIR && optimize)
			{
				for (std::string const& name: {
					std::string("CreateOnly"),
					std::string("Create2Only"),
					std::string("TryCreateOnly"),
					std::string("TryCreate2Only"),
					std::string("EcrecoverOnly"),
					std::string("ImmutableCreateOnly"),
					std::string("ImmutableEcrecoverOnly")
				})
				{
					std::string const irOpt = stripLineComments(
						contracts[name]["irOptimized"].get<std::string>()
					);
					BOOST_TEST_MESSAGE(name + " irOptimized");
					BOOST_TEST(has160Mask(irOpt));
				}
				std::string const immCreateOpt = stripLineComments(
					contracts["ImmutableCreateOnly"]["irOptimized"].get<std::string>()
				);
				BOOST_TEST(immCreateOpt.find("setimmutable(") != std::string::npos);
				BOOST_TEST(immCreateOpt.find(", create(") == std::string::npos);

				std::string const immEcOpt = stripLineComments(
					contracts["ImmutableEcrecoverOnly"]["irOptimized"].get<std::string>()
				);
				BOOST_TEST(immEcOpt.find("setimmutable(") != std::string::npos);
				BOOST_TEST(immEcOpt.find(", mload(0))") == std::string::npos);
			}
		}
}

BOOST_AUTO_TEST_CASE(tron_create_ecrecover_tvm_behavior)
{
	std::string const sourceCode = R"(
// SPDX-License-Identifier: UNLICENSED
pragma solidity ^0.8.0;
contract Child {}
contract CreateBehavior {
    function createRaw() external returns (uint256 raw) {
        Child c = new Child();
        assembly { raw := c }
    }
}
contract Create2Behavior {
    function create2Raw(bytes32 salt) external returns (uint256 raw) {
        Child c = new Child{salt: salt}();
        assembly { raw := c }
    }
}
contract TryCreateBehavior {
    function tryCreateRaw() external returns (bool ok, uint256 raw, bytes memory reason) {
        try new Child() returns (Child c) {
            ok = true;
            assembly { raw := c }
        } catch (bytes memory err) {
            ok = false;
            reason = err;
        }
    }
}
contract TryCreate2Behavior {
    function tryCreate2Raw(bytes32 salt) external returns (bool ok, uint256 raw, bytes memory reason) {
        try new Child{salt: salt}() returns (Child c) {
            ok = true;
            assembly { raw := c }
        } catch (bytes memory err) {
            ok = false;
            reason = err;
        }
    }
}
contract EcrecoverBehavior {
    function ecrecoverRaw(bytes32 h, uint8 v, bytes32 r, bytes32 s) external pure returns (uint256 raw) {
        assembly {
            // Seed both via-IR scratch slot 0 and legacy's upcoming free-memory slot so an empty
            // ecrecover return must rely on Solidity's own zero-initialization.
            mstore(0x00, 0x410000000000000000000000deadbeefdeadbeefdeadbeefdeadbeefdeadbeef)
            let fp := mload(0x40)
            mstore(fp, 0x410000000000000000000000deadbeefdeadbeefdeadbeefdeadbeefdeadbeef)
            mstore(add(fp, 0x20), 0x410000000000000000000000deadbeefdeadbeefdeadbeefdeadbeefdeadbeef)
        }
        address signer = ecrecover(h, v, r, s);
        assembly { raw := signer }
    }
}
contract ImmutableCreateBehavior {
    Child immutable immChild;

    constructor() {
        immChild = new Child();
    }

    function readRaw() external view returns (uint256 rawChild) {
        Child c = immChild;
        assembly { rawChild := c }
    }
}
contract ImmutableEcrecoverBehavior {
    address immutable immSigner;

    constructor(bytes32 h, uint8 v, bytes32 r, bytes32 s) {
        assembly {
            mstore(0x00, 0x410000000000000000000000deadbeefdeadbeefdeadbeefdeadbeefdeadbeef)
            let fp := mload(0x40)
            mstore(fp, 0x410000000000000000000000deadbeefdeadbeefdeadbeefdeadbeefdeadbeef)
            mstore(add(fp, 0x20), 0x410000000000000000000000deadbeefdeadbeefdeadbeefdeadbeefdeadbeef)
        }
        immSigner = ecrecover(h, v, r, s);
    }

    function readRaw() external view returns (uint256 rawSigner) {
        address s = immSigner;
        assembly { rawSigner := s }
    }
}
)";
	auto encodeCall = [](std::string const& _sig, std::vector<u256> const& _words) -> bytes {
		util::FixedHash<32> const hash = util::keccak256(_sig);
		bytes data(hash.data(), hash.data() + 4);
		for (u256 const& w: _words)
		{
			bytes const encoded = toBigEndian(w);
			data.insert(data.end(), encoded.begin(), encoded.end());
		}
		return data;
	};
	auto decodeWord = [](bytes const& _out, size_t _wordIdx) -> u256 {
		BOOST_REQUIRE(_out.size() >= (_wordIdx + 1) * 32);
		return fromBigEndian<u256>(bytesConstRef(_out.data() + _wordIdx * 32, 32));
	};
	auto decodeBytesField = [&](bytes const& _out, size_t _offsetWordIdx) -> bytes {
		u256 const offVal = decodeWord(_out, _offsetWordIdx);
		BOOST_REQUIRE(offVal <= u256(_out.size()));
		size_t const off = static_cast<size_t>(offVal);
		BOOST_REQUIRE(_out.size() - off >= 32);
		u256 const lenVal = fromBigEndian<u256>(bytesConstRef(_out.data() + off, 32));
		BOOST_REQUIRE(lenVal <= u256(_out.size() - off - 32));
		size_t const len = static_cast<size_t>(lenVal);
		return bytes(
			_out.begin() + static_cast<ptrdiff_t>(off + 32),
			_out.begin() + static_cast<ptrdiff_t>(off + 32 + len)
		);
	};

	u256 const cleanChild("0x11223344556677889900aabbccddeeff12345678");
	u256 const tronChild = (u256(0x41) << 160) | cleanChild;
	u256 const nonZeroZeroLow = u256(0x41) << 160;
	u256 const cleanSigner("0xdeadbeef00112233445566778899aabbccddeeff");
	u256 const tronSigner = (u256(0x41) << 160) | cleanSigner;
	u256 const sampleSalt("0x0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20");
	bytes const sampleRevertData = util::fromHex("08c379a0deadbeef");
	std::vector<u256> const sampleSigArgs{
		u256("0x1111111111111111111111111111111111111111111111111111111111111111"),
		u256(27),
		u256("0x2222222222222222222222222222222222222222222222222222222222222222"),
		u256("0x3333333333333333333333333333333333333333333333333333333333333333")
	};

	for (bool viaIR: {false, true})
		for (bool optimize: {false, true})
			BOOST_TEST_CONTEXT("viaIR=" << viaIR << " optimize=" << optimize)
			{
				Json input = createLanguageAndSourcesSection("Solidity", {{"A.sol", sourceCode}});
			input["settings"]["viaIR"] = viaIR;
			input["settings"]["optimizer"]["enabled"] = optimize;
			input["settings"]["debug"]["debugInfo"] = Json::array();
			input["settings"]["outputSelection"]["*"]["*"] =
				Json::array({"evm.bytecode.object", "evm.deployedBytecode.object"});
			Json const output = compile(input.dump());
			BOOST_REQUIRE(containsAtMostWarnings(output));

			auto const& contracts = output["contracts"]["A.sol"];
			auto runtimeOf = [&](std::string const& _name) -> bytes {
				return util::fromHex(contracts[_name]["evm"]["deployedBytecode"]["object"].get<std::string>());
			};
			auto creationOf = [&](std::string const& _name) -> bytes {
				return util::fromHex(contracts[_name]["evm"]["bytecode"]["object"].get<std::string>());
			};

			BOOST_TEST_CONTEXT("CreateBehavior")
			{
				bytes const rt = runtimeOf("CreateBehavior");
				bytes const call = encodeCall("createRaw()", {});

				TvmExecResult const ok = executeTvmBytecode(rt, call, TvmStubConfig{tronChild, {}, std::nullopt});
				BOOST_TEST((ok.stopKind == TvmStopKind::Return));
				BOOST_TEST(ok.createCount == 1u);
				BOOST_TEST(decodeWord(ok.output, 0) == cleanChild);

				TvmExecResult const sentinel = executeTvmBytecode(rt, call, TvmStubConfig{nonZeroZeroLow, {}, std::nullopt});
				BOOST_TEST((sentinel.stopKind == TvmStopKind::Return));
				BOOST_TEST(sentinel.createCount == 1u);
				BOOST_TEST(decodeWord(sentinel.output, 0) == u256(0));

				TvmExecResult const fail = executeTvmBytecode(rt, call, TvmStubConfig{0, sampleRevertData, std::nullopt});
				BOOST_TEST((fail.stopKind == TvmStopKind::Revert));
				BOOST_TEST(fail.createCount == 1u);
				BOOST_TEST(fail.output == sampleRevertData);
			}

			BOOST_TEST_CONTEXT("Create2Behavior")
			{
				bytes const rt = runtimeOf("Create2Behavior");
				bytes const call = encodeCall("create2Raw(bytes32)", {sampleSalt});

				TvmExecResult const ok = executeTvmBytecode(rt, call, TvmStubConfig{tronChild, {}, std::nullopt});
				BOOST_TEST((ok.stopKind == TvmStopKind::Return));
				BOOST_TEST(ok.create2Count == 1u);
				BOOST_TEST(decodeWord(ok.output, 0) == cleanChild);

				TvmExecResult const sentinel = executeTvmBytecode(rt, call, TvmStubConfig{nonZeroZeroLow, {}, std::nullopt});
				BOOST_TEST((sentinel.stopKind == TvmStopKind::Return));
				BOOST_TEST(sentinel.create2Count == 1u);
				BOOST_TEST(decodeWord(sentinel.output, 0) == u256(0));

				TvmExecResult const fail = executeTvmBytecode(rt, call, TvmStubConfig{0, sampleRevertData, std::nullopt});
				BOOST_TEST((fail.stopKind == TvmStopKind::Revert));
				BOOST_TEST(fail.create2Count == 1u);
				BOOST_TEST(fail.output == sampleRevertData);
			}

			BOOST_TEST_CONTEXT("TryCreateBehavior")
			{
				bytes const rt = runtimeOf("TryCreateBehavior");
				bytes const call = encodeCall("tryCreateRaw()", {});

				TvmExecResult const ok = executeTvmBytecode(rt, call, TvmStubConfig{tronChild, {}, std::nullopt});
				BOOST_TEST((ok.stopKind == TvmStopKind::Return));
				BOOST_TEST(ok.createCount == 1u);
				BOOST_TEST(decodeWord(ok.output, 0) == u256(1));
				BOOST_TEST(decodeWord(ok.output, 1) == cleanChild);
				BOOST_TEST(decodeBytesField(ok.output, 2).empty());

				TvmExecResult const sentinel = executeTvmBytecode(rt, call, TvmStubConfig{nonZeroZeroLow, {}, std::nullopt});
				BOOST_TEST((sentinel.stopKind == TvmStopKind::Return));
				BOOST_TEST(sentinel.createCount == 1u);
				BOOST_TEST(decodeWord(sentinel.output, 0) == u256(1));
				BOOST_TEST(decodeWord(sentinel.output, 1) == u256(0));
				BOOST_TEST(decodeBytesField(sentinel.output, 2).empty());

				TvmExecResult const caught = executeTvmBytecode(rt, call, TvmStubConfig{0, sampleRevertData, std::nullopt});
				BOOST_TEST((caught.stopKind == TvmStopKind::Return));
				BOOST_TEST(caught.createCount == 1u);
				BOOST_TEST(decodeWord(caught.output, 0) == u256(0));
				BOOST_TEST(decodeWord(caught.output, 1) == u256(0));
				BOOST_TEST(decodeBytesField(caught.output, 2) == sampleRevertData);
			}

			BOOST_TEST_CONTEXT("TryCreate2Behavior")
			{
				bytes const rt = runtimeOf("TryCreate2Behavior");
				bytes const call = encodeCall("tryCreate2Raw(bytes32)", {sampleSalt});

				TvmExecResult const ok = executeTvmBytecode(rt, call, TvmStubConfig{tronChild, {}, std::nullopt});
				BOOST_TEST((ok.stopKind == TvmStopKind::Return));
				BOOST_TEST(ok.create2Count == 1u);
				BOOST_TEST(decodeWord(ok.output, 0) == u256(1));
				BOOST_TEST(decodeWord(ok.output, 1) == cleanChild);
				BOOST_TEST(decodeBytesField(ok.output, 2).empty());

				TvmExecResult const sentinel = executeTvmBytecode(rt, call, TvmStubConfig{nonZeroZeroLow, {}, std::nullopt});
				BOOST_TEST((sentinel.stopKind == TvmStopKind::Return));
				BOOST_TEST(sentinel.create2Count == 1u);
				BOOST_TEST(decodeWord(sentinel.output, 0) == u256(1));
				BOOST_TEST(decodeWord(sentinel.output, 1) == u256(0));
				BOOST_TEST(decodeBytesField(sentinel.output, 2).empty());

				TvmExecResult const caught = executeTvmBytecode(rt, call, TvmStubConfig{0, sampleRevertData, std::nullopt});
				BOOST_TEST((caught.stopKind == TvmStopKind::Return));
				BOOST_TEST(caught.create2Count == 1u);
				BOOST_TEST(decodeWord(caught.output, 0) == u256(0));
				BOOST_TEST(decodeWord(caught.output, 1) == u256(0));
				BOOST_TEST(decodeBytesField(caught.output, 2) == sampleRevertData);
			}

			BOOST_TEST_CONTEXT("EcrecoverBehavior")
			{
				bytes const rt = runtimeOf("EcrecoverBehavior");
				bytes const call = encodeCall("ecrecoverRaw(bytes32,uint8,bytes32,bytes32)", sampleSigArgs);

				TvmExecResult const ok = executeTvmBytecode(rt, call, TvmStubConfig{0, {}, tronSigner});
				BOOST_TEST((ok.stopKind == TvmStopKind::Return));
				BOOST_TEST(ok.ecrecoverCount == 1u);
				BOOST_TEST(decodeWord(ok.output, 0) == cleanSigner);

				TvmExecResult const empty = executeTvmBytecode(rt, call, TvmStubConfig{0, {}, std::nullopt});
				BOOST_TEST((empty.stopKind == TvmStopKind::Return));
				BOOST_TEST(empty.ecrecoverCount == 1u);
				BOOST_TEST(decodeWord(empty.output, 0) == u256(0));
			}

			BOOST_TEST_CONTEXT("ImmutableCreateBehavior")
			{
				bytes const init = creationOf("ImmutableCreateBehavior");
				bytes const readCall = encodeCall("readRaw()", {});

				TvmExecResult const deployOk = executeTvmBytecode(init, {}, TvmStubConfig{tronChild, {}, std::nullopt});
				BOOST_REQUIRE((deployOk.stopKind == TvmStopKind::Return));
				BOOST_TEST(deployOk.createCount == 1u);
				TvmExecResult const readOk = executeTvmBytecode(deployOk.output, readCall, TvmStubConfig{});
				BOOST_TEST((readOk.stopKind == TvmStopKind::Return));
				BOOST_TEST(decodeWord(readOk.output, 0) == cleanChild);

				TvmExecResult const deploySentinel = executeTvmBytecode(init, {}, TvmStubConfig{nonZeroZeroLow, {}, std::nullopt});
				BOOST_REQUIRE((deploySentinel.stopKind == TvmStopKind::Return));
				BOOST_TEST(deploySentinel.createCount == 1u);
				TvmExecResult const readSentinel = executeTvmBytecode(deploySentinel.output, readCall, TvmStubConfig{});
				BOOST_TEST((readSentinel.stopKind == TvmStopKind::Return));
				BOOST_TEST(decodeWord(readSentinel.output, 0) == u256(0));

				TvmExecResult const deployFail = executeTvmBytecode(init, {}, TvmStubConfig{0, sampleRevertData, std::nullopt});
				BOOST_TEST((deployFail.stopKind == TvmStopKind::Revert));
				BOOST_TEST(deployFail.createCount == 1u);
				BOOST_TEST(deployFail.output == sampleRevertData);
			}

			BOOST_TEST_CONTEXT("ImmutableEcrecoverBehavior")
			{
				bytes init = creationOf("ImmutableEcrecoverBehavior");
				for (u256 const& w: sampleSigArgs)
				{
					bytes const encoded = toBigEndian(w);
					init.insert(init.end(), encoded.begin(), encoded.end());
				}
				bytes const readCall = encodeCall("readRaw()", {});

				TvmExecResult const deployOk = executeTvmBytecode(init, {}, TvmStubConfig{0, {}, tronSigner});
				BOOST_REQUIRE((deployOk.stopKind == TvmStopKind::Return));
				BOOST_TEST(deployOk.ecrecoverCount == 1u);
				TvmExecResult const readOk = executeTvmBytecode(deployOk.output, readCall, TvmStubConfig{});
				BOOST_TEST((readOk.stopKind == TvmStopKind::Return));
				BOOST_TEST(decodeWord(readOk.output, 0) == cleanSigner);

				TvmExecResult const deployEmpty = executeTvmBytecode(init, {}, TvmStubConfig{0, {}, std::nullopt});
				BOOST_REQUIRE((deployEmpty.stopKind == TvmStopKind::Return));
				BOOST_TEST(deployEmpty.ecrecoverCount == 1u);
				TvmExecResult const readEmpty = executeTvmBytecode(deployEmpty.output, readCall, TvmStubConfig{});
				BOOST_TEST((readEmpty.stopKind == TvmStopKind::Return));
				BOOST_TEST(decodeWord(readEmpty.output, 0) == u256(0));
			}
		}
}

BOOST_AUTO_TEST_CASE(tron_legacy_calldata_array_copy)
{
	std::string const sourceCodeV2 = R"(
// SPDX-License-Identifier: UNLICENSED
pragma solidity ^0.8.0;
pragma abicoder v2;
interface I {}
type MyAddress is address;
contract VoteOnly {
    function voteFromCalldata(address[] calldata srs, uint256[] calldata tps) external {
        vote(srs, tps);
    }
}
contract FullWidthOnly {
    function copyU256(uint256[] calldata a) external payable returns (uint256) {
        uint256[] memory m = a;
        return m[0];
    }
    function copyI256(int256[] calldata a) external payable returns (int256) {
        int256[] memory m = a;
        return m[0];
    }
    function copyB32(bytes32[] calldata a) external payable returns (bytes32) {
        bytes32[] memory m = a;
        return m[0];
    }
}
contract ValueArrays {
    struct S { address a; bool b; }
    function copyAddr(address[] calldata a) external payable returns (uint256 raw) {
        address[] memory m = a;
        address x = m[0];
        assembly { raw := x }
    }
    function copyFixed(address[2] calldata a) external payable returns (address[2] memory) {
        return a;
    }
    function copySlice(address[] calldata a) external payable returns (address[] memory) {
        return a[0:1];
    }
    function copyNested(address[2][] calldata a, S[] calldata s)
        external
        payable
        returns (address[2][] memory, S[] memory)
    {
        return (a, s);
    }
    function copyWrapped(I[] calldata c, MyAddress[] calldata w)
        external
        payable
        returns (I[] memory, MyAddress[] memory)
    {
        return (c, w);
    }
    function copyBytesAndString(bytes calldata b, string calldata s)
        external
        payable
        returns (bytes memory, string memory)
    {
        return (b, s);
    }
}
)";
	auto collectGeneratedYul = [](Json const& _contractJson) {
		std::string all;
		auto const& gen = _contractJson["evm"]["deployedBytecode"]["generatedSources"];
		for (auto const& src: gen)
			if (src.contains("contents") && src["contents"].is_string())
				all += src["contents"].get<std::string>() + "\n";
		return all;
	};

	for (bool viaIR: {false, true})
		for (bool optimize: {false, true})
		{
			Json input = createLanguageAndSourcesSection("Solidity", {{"A.sol", sourceCodeV2}});
			input["settings"]["viaIR"] = viaIR;
			input["settings"]["optimizer"]["enabled"] = optimize;
			input["settings"]["outputSelection"]["*"]["*"] =
				Json::array({"evm.deployedBytecode.object", "evm.deployedBytecode.generatedSources"});
			Json const output = compile(input.dump());
			BOOST_REQUIRE(containsAtMostWarnings(output));

			if (!viaIR && !optimize)
			{
				auto const& contracts = output["contracts"]["A.sol"];
				// VoteOnly must decode address[] calldata via Yul ABIv2 decoder (with 168-bit
				// validation + 160-bit cleanup) while keeping bulk calldatacopy for uint256[].
				std::string const voteYul = collectGeneratedYul(contracts["VoteOnly"]);
				BOOST_TEST(
					voteYul.find(
						"convert_array_t_array$_t_address_$dyn_calldata_ptr_to_t_array$_t_address_$dyn_memory_ptr"
					) != std::string::npos
				);
				BOOST_TEST(voteYul.find("abi_decode_t_address") != std::string::npos);
				BOOST_TEST(voteYul.find("cleanup_t_uint168") != std::string::npos);
				BOOST_TEST(
					voteYul.find("abi_decode_available_length_t_array$_t_uint256_") == std::string::npos
				);

				// Full-width 256-bit value arrays preserve fast bulk calldatacopy.
				std::string const fullWidthYul = collectGeneratedYul(contracts["FullWidthOnly"]);
				BOOST_TEST(
					fullWidthYul.find("abi_decode_available_length_t_array$_t_uint256_") == std::string::npos
				);
				BOOST_TEST(
					fullWidthYul.find("abi_decode_available_length_t_array$_t_int256_") == std::string::npos
				);
				BOOST_TEST(
					fullWidthYul.find("abi_decode_available_length_t_array$_t_bytes32_") == std::string::npos
				);
			}
		}

	// Legacy-only edge cases that must continue to compile without hitting unimplemented
	// Yul fixed-point cleanup or missing ABI decoding types for internal function pointers.
	std::string const legacyEdgeCases = R"(
// SPDX-License-Identifier: UNLICENSED
pragma solidity ^0.8.0;
pragma abicoder v2;
type MyFixed is fixed;
contract LegacyEdge {
    function copyFixedPoint(fixed[] calldata a) external pure returns (uint256) {
        fixed[] memory m = a;
        return m.length;
    }
    function copyWrappedFixedPoint(MyFixed[] calldata a) external pure returns (uint256) {
        MyFixed[] memory m = a;
        return m.length;
    }
    function copyInternalFn(function() internal[] calldata a) internal pure returns (uint256) {
        function() internal[] memory m = a;
        return m.length;
    }
    function triggerInternalFn() external pure returns (uint256) {
        function() internal[] calldata empty;
        assembly {
            empty.offset := 0
            empty.length := 0
        }
        return copyInternalFn(empty);
    }
}
)";
	for (bool optimize: {false, true})
	{
		Json input = createLanguageAndSourcesSection("Solidity", {{"Edge.sol", legacyEdgeCases}});
		input["settings"]["optimizer"]["enabled"] = optimize;
		input["settings"]["outputSelection"]["*"]["*"] = Json::array({"evm.deployedBytecode.object"});
		Json const output = compile(input.dump());
		BOOST_REQUIRE(containsAtMostWarnings(output));
	}

	// Verify pragma abicoder v1 continues to compile cleanly without hitting ABIv2 assertions.
	std::string const sourceCodeV1 = R"(
// SPDX-License-Identifier: UNLICENSED
pragma solidity ^0.8.0;
pragma abicoder v1;
contract V1 {
    function copyAddr(address[] calldata a) external payable returns (address[] memory) {
        address[] memory m = a;
        return m;
    }
    function voteFromCalldata(address[] calldata srs, uint256[] calldata tps) external {
        vote(srs, tps);
    }
}
)";
	for (bool optimize: {false, true})
	{
		Json input = createLanguageAndSourcesSection("Solidity", {{"V1.sol", sourceCodeV1}});
		input["settings"]["optimizer"]["enabled"] = optimize;
		input["settings"]["outputSelection"]["*"]["*"] = Json::array({"evm.deployedBytecode.object"});
		Json const output = compile(input.dump());
		BOOST_REQUIRE(containsAtMostWarnings(output));
	}
}

BOOST_AUTO_TEST_CASE(compilation_error)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"outputSelection": {
				"fileA": {
					"A": [
						"abi"
					]
				}
			}
		},
		"sources": {
			"fileA": {
				"content": "contract A { function }"
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(result.contains("errors"));
	BOOST_CHECK(result["errors"].size() >= 1);
	for (auto const& error: result["errors"])
	{
		BOOST_REQUIRE(error.is_object());
		BOOST_REQUIRE(error["message"].is_string());
		if (error["message"].get<std::string>().find("pre-release compiler") == std::string::npos)
		{
			BOOST_CHECK_EQUAL(
				util::jsonCompactPrint(error),
				"{\"component\":\"general\",\"errorCode\":\"2314\",\"formattedMessage\":\"ParserError: Expected identifier but got '}'\\n"
				" --> fileA:1:23:\\n  |\\n1 | contract A { function }\\n  |                       ^\\n\\n\",\"message\":\"Expected identifier but got '}'\","
				"\"severity\":\"error\",\"sourceLocation\":{\"end\":23,\"file\":\"fileA\",\"start\":22},\"type\":\"ParserError\"}"
			);
		}
	}
}

BOOST_AUTO_TEST_CASE(output_selection_explicit)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"outputSelection": {
				"fileA": {
					"A": [
						"abi"
					]
				}
			}
		},
		"sources": {
			"fileA": {
				"content": "contract A { }"
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsAtMostWarnings(result));
	Json contract = getContractResult(result, "fileA", "A");
	BOOST_CHECK(contract.is_object());
	BOOST_CHECK(contract["abi"].is_array());
	BOOST_CHECK_EQUAL(util::jsonCompactPrint(contract["abi"]), "[]");
}

BOOST_AUTO_TEST_CASE(output_selection_all_contracts)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"outputSelection": {
				"fileA": {
					"*": [
						"abi"
					]
				}
			}
		},
		"sources": {
			"fileA": {
				"content": "contract A { }"
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsAtMostWarnings(result));
	Json contract = getContractResult(result, "fileA", "A");
	BOOST_CHECK(contract.is_object());
	BOOST_CHECK(contract["abi"].is_array());
	BOOST_CHECK_EQUAL(util::jsonCompactPrint(contract["abi"]), "[]");
}

BOOST_AUTO_TEST_CASE(output_selection_all_files_single_contract)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"outputSelection": {
				"*": {
					"A": [
						"abi"
					]
				}
			}
		},
		"sources": {
			"fileA": {
				"content": "contract A { }"
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsAtMostWarnings(result));
	Json contract = getContractResult(result, "fileA", "A");
	BOOST_CHECK(contract.is_object());
	BOOST_CHECK(contract["abi"].is_array());
	BOOST_CHECK_EQUAL(util::jsonCompactPrint(contract["abi"]), "[]");
}

BOOST_AUTO_TEST_CASE(output_selection_all_files_all_contracts)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"outputSelection": {
				"*": {
					"*": [
						"abi"
					]
				}
			}
		},
		"sources": {
			"fileA": {
				"content": "contract A { }"
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsAtMostWarnings(result));
	Json contract = getContractResult(result, "fileA", "A");
	BOOST_CHECK(contract.is_object());
	BOOST_CHECK(contract["abi"].is_array());
	BOOST_CHECK_EQUAL(util::jsonCompactPrint(contract["abi"]), "[]");
}

BOOST_AUTO_TEST_CASE(output_selection_dependent_contract)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"outputSelection": {
				"*": {
					"A": [
						"abi"
					]
				}
			}
		},
		"sources": {
			"fileA": {
				"content": "contract B { } contract A { function f() public { new B(); } }"
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsAtMostWarnings(result));
	Json contract = getContractResult(result, "fileA", "A");
	BOOST_CHECK(contract.is_object());
	BOOST_CHECK(contract["abi"].is_array());
	BOOST_CHECK_EQUAL(util::jsonCompactPrint(contract["abi"]), "[{\"inputs\":[],\"name\":\"f\",\"outputs\":[],\"stateMutability\":\"nonpayable\",\"type\":\"function\"}]");
}

BOOST_AUTO_TEST_CASE(output_selection_dependent_contract_with_import)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"outputSelection": {
				"*": {
					"A": [
						"abi"
					]
				}
			}
		},
		"sources": {
			"fileA": {
				"content": "import \"fileB\"; contract A { function f() public { new B(); } }"
			},
			"fileB": {
				"content": "contract B { }"
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsAtMostWarnings(result));
	Json contract = getContractResult(result, "fileA", "A");
	BOOST_CHECK(contract.is_object());
	BOOST_CHECK(contract["abi"].is_array());
	BOOST_CHECK_EQUAL(util::jsonCompactPrint(contract["abi"]), "[{\"inputs\":[],\"name\":\"f\",\"outputs\":[],\"stateMutability\":\"nonpayable\",\"type\":\"function\"}]");
}

BOOST_AUTO_TEST_CASE(filename_with_colon)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"outputSelection": {
				"https://github.com/argotorg/solidity/blob/develop/test/compilationTests/gnosis/Tokens/StandardToken.sol": {
					"A": [
						"abi"
					]
				}
			}
		},
		"sources": {
			"https://github.com/argotorg/solidity/blob/develop/test/compilationTests/gnosis/Tokens/StandardToken.sol": {
				"content": "contract A { }"
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsAtMostWarnings(result));
	Json contract = getContractResult(result, "https://github.com/argotorg/solidity/blob/develop/test/compilationTests/gnosis/Tokens/StandardToken.sol", "A");
	BOOST_CHECK(contract.is_object());
	BOOST_CHECK(contract["abi"].is_array());
	BOOST_CHECK_EQUAL(util::jsonCompactPrint(contract["abi"]), "[]");
}

BOOST_AUTO_TEST_CASE(library_filename_with_colon)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"outputSelection": {
				"fileA": {
					"A": [
						"evm.bytecode"
					]
				}
			}
		},
		"sources": {
			"fileA": {
				"content": "import \"git:library.sol\"; contract A { function f() public returns (uint) { return L.g(); } }"
			},
			"git:library.sol": {
				"content": "library L { function g() public returns (uint) { return 1; } }"
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsAtMostWarnings(result));
	Json contract = getContractResult(result, "fileA", "A");
	BOOST_CHECK(contract.is_object());
	expectLinkReferences(contract, {{"git:library.sol", {"L"}}});
}

BOOST_AUTO_TEST_CASE(libraries_invalid_top_level)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"libraries": "42"
		},
		"sources": {
			"empty": {
				"content": ""
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsError(result, "JSONError", "\"libraries\" is not a JSON object."));
}

BOOST_AUTO_TEST_CASE(libraries_invalid_entry)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"libraries": {
				"L": "42"
			}
		},
		"sources": {
			"empty": {
				"content": ""
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsError(result, "JSONError", "Library entry is not a JSON object."));
}

BOOST_AUTO_TEST_CASE(libraries_invalid_hex)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"libraries": {
				"library.sol": {
					"L": "0x4200000000000000000000000000000000000xx1"
				}
			}
		},
		"sources": {
			"empty": {
				"content": ""
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsError(result, "JSONError", "Invalid library address (\"0x4200000000000000000000000000000000000xx1\") supplied."));
}

BOOST_AUTO_TEST_CASE(libraries_invalid_length)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"libraries": {
				"library.sol": {
					"L1": "0x42",
					"L2": "0x4200000000000000000000000000000000000001ff"
				}
			}
		},
		"sources": {
			"empty": {
				"content": ""
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsError(result, "JSONError", "Library address is of invalid length."));
}

BOOST_AUTO_TEST_CASE(libraries_missing_hex_prefix)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"libraries": {
				"library.sol": {
					"L": "4200000000000000000000000000000000000001"
				}
			}
		},
		"sources": {
			"empty": {
				"content": ""
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsError(result, "JSONError", "Library address is not prefixed with \"0x\"."));
}

BOOST_AUTO_TEST_CASE(library_linking)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"libraries": {
				"library.sol": {
					"L": "0x4200000000000000000000000000000000000001"
				}
			},
			"outputSelection": {
				"fileA": {
					"A": [
						"evm.bytecode"
					]
				}
			}
		},
		"sources": {
			"fileA": {
				"content": "import \"library.sol\"; import \"library2.sol\"; contract A { function f() public returns (uint) { L2.g(); return L.g(); } }"
			},
			"library.sol": {
				"content": "library L { function g() public returns (uint) { return 1; } }"
			},
			"library2.sol": {
				"content": "library L2 { function g() public { } }"
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_TEST(containsAtMostWarnings(result));
	Json contractResult = getContractResult(result, "fileA", "A");
	expectLinkReferences(contractResult, {{"library2.sol", {"L2"}}});
}

BOOST_AUTO_TEST_CASE(linking_yul)
{
	char const* input = R"(
	{
		"language": "Yul",
		"settings": {
			"libraries": {
				"fileB": {
					"L": "0x4200000000000000000000000000000000000001"
				}
			},
			"outputSelection": {
				"fileA": {
					"*": [
						"evm.bytecode.linkReferences"
					]
				}
			}
		},
		"sources": {
			"fileA": {
				"content": "object \"a\" { code { let addr := linkersymbol(\"fileB:L\") sstore(0, addr) } }"
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_TEST(containsAtMostWarnings(result));
	Json contractResult = getContractResult(result, "fileA", "a");
	expectLinkReferences(contractResult, {});
}

BOOST_AUTO_TEST_CASE(linking_yul_empty_link_reference)
{
	char const* input = R"(
	{
		"language": "Yul",
		"settings": {
			"libraries": {
				"": {
					"": "0x4200000000000000000000000000000000000001"
				}
			},
			"outputSelection": {
				"fileA": {
					"*": [
						"evm.bytecode.linkReferences"
					]
				}
			}
		},
		"sources": {
			"fileA": {
				"content": "object \"a\" { code { let addr := linkersymbol(\"\") sstore(0, addr) } }"
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_TEST(containsAtMostWarnings(result));
	Json contractResult = getContractResult(result, "fileA", "a");
	expectLinkReferences(contractResult, {{"", {""}}});
}

BOOST_AUTO_TEST_CASE(linking_yul_no_filename_in_link_reference)
{
	char const* input = R"(
	{
		"language": "Yul",
		"settings": {
			"libraries": {
				"": {
					"L": "0x4200000000000000000000000000000000000001"
				}
			},
			"outputSelection": {
				"fileA": {
					"*": [
						"evm.bytecode.linkReferences"
					]
				}
			}
		},
		"sources": {
			"fileA": {
				"content": "object \"a\" { code { let addr := linkersymbol(\"L\") sstore(0, addr) } }"
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_TEST(containsAtMostWarnings(result));
	Json contractResult = getContractResult(result, "fileA", "a");
	expectLinkReferences(contractResult, {{"", {"L"}}});
}

BOOST_AUTO_TEST_CASE(linking_yul_same_library_name_different_files)
{
	char const* input = R"(
	{
		"language": "Yul",
		"settings": {
			"libraries": {
				"fileB": {
					"L": "0x4200000000000000000000000000000000000001"
				}
			},
			"outputSelection": {
				"fileA": {
					"*": [
						"evm.bytecode.linkReferences"
					]
				}
			}
		},
		"sources": {
			"fileA": {
				"content": "object \"a\" { code { let addr := linkersymbol(\"fileC:L\") sstore(0, addr) } }"
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_TEST(containsAtMostWarnings(result));
	Json contractResult = getContractResult(result, "fileA", "a");
	expectLinkReferences(contractResult, {{"fileC", {"L"}}});
}

BOOST_AUTO_TEST_CASE(evm_version)
{
	auto inputForVersion = [](std::string const& _version)
	{
		return R"(
			{
				"language": "Solidity",
				"sources": { "fileA": { "content": "contract A { }" } },
				"settings": {
					)" + _version + R"(
					"outputSelection": {
						"fileA": {
							"A": [ "metadata" ]
						}
					}
				}
			}
		)";
	};
	Json result;
	for (auto const& version: EVMVersion::allVersions())
	{
		if (version.isExperimental())
			result = compile(inputForVersion(fmt::format("\"evmVersion\": \"{}\", \"experimental\": {},", version.name(), "true")));
		else
			result = compile(inputForVersion(fmt::format("\"evmVersion\": \"{}\",", version.name())));
		BOOST_CHECK(result["contracts"]["fileA"]["A"]["metadata"].get<std::string>().find(fmt::format("\"evmVersion\":\"{}\"", version.name())) != std::string::npos);
	}
	// test default
	result = compile(inputForVersion(""));
	BOOST_CHECK(result["contracts"]["fileA"]["A"]["metadata"].get<std::string>().find(fmt::format("\"evmVersion\":\"{}\"", EVMVersion::current().name())) != std::string::npos);
	// test invalid
	result = compile(inputForVersion("\"evmVersion\": \"invalid\","));
	BOOST_CHECK(result["errors"][0]["message"].get<std::string>() == "Invalid EVM version requested.");
}

BOOST_AUTO_TEST_CASE(optimizer_settings_default_disabled)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"outputSelection": {
				"fileA": { "A": [ "metadata" ] }
			}
		},
		"sources": {
			"fileA": {
				"content": "contract A { }"
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsAtMostWarnings(result));
	Json contract = getContractResult(result, "fileA", "A");
	BOOST_CHECK(contract.is_object());
	BOOST_CHECK(contract["metadata"].is_string());
	Json metadata;
	BOOST_CHECK(util::jsonParseStrict(contract["metadata"].get<std::string>(), metadata));

	Json const& optimizer = metadata["settings"]["optimizer"];
	BOOST_CHECK(optimizer.contains("enabled"));
	BOOST_CHECK(optimizer["enabled"].get<bool>() == false);
	BOOST_CHECK(!optimizer.contains("details"));
	BOOST_CHECK(optimizer["runs"].get<unsigned>() == 200);
}

BOOST_AUTO_TEST_CASE(optimizer_settings_default_enabled)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"outputSelection": {
				"fileA": { "A": [ "metadata" ] }
			},
			"optimizer": { "enabled": true }
		},
		"sources": {
			"fileA": {
				"content": "contract A { }"
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsAtMostWarnings(result));
	Json contract = getContractResult(result, "fileA", "A");
	BOOST_CHECK(contract.is_object());
	BOOST_CHECK(contract["metadata"].is_string());
	Json metadata;
	BOOST_CHECK(util::jsonParseStrict(contract["metadata"].get<std::string>(), metadata));

	Json const& optimizer = metadata["settings"]["optimizer"];
	BOOST_CHECK(optimizer.contains("enabled"));
	BOOST_CHECK(optimizer["enabled"].get<bool>() == true);
	BOOST_CHECK(!optimizer.contains("details"));
	BOOST_CHECK(optimizer["runs"].get<unsigned>() == 200);
}

BOOST_AUTO_TEST_CASE(optimizer_settings_details_exactly_as_default_disabled)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"outputSelection": {
				"fileA": { "A": [ "metadata" ] }
			},
			"optimizer": { "details": {
				"constantOptimizer" : false,
				"cse" : false,
				"deduplicate" : false,
				"jumpdestRemover" : true,
				"orderLiterals" : false,
				"peephole" : true
			} }
		},
		"sources": {
			"fileA": {
				"content": "contract A { }"
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsAtMostWarnings(result));
	Json contract = getContractResult(result, "fileA", "A");
	BOOST_CHECK(contract.is_object());
	BOOST_CHECK(contract["metadata"].is_string());
	Json metadata;
	BOOST_CHECK(util::jsonParseStrict(contract["metadata"].get<std::string>(), metadata));

	Json const& optimizer = metadata["settings"]["optimizer"];
	BOOST_CHECK(optimizer.contains("enabled"));
	// enabled is switched to false instead!
	BOOST_CHECK(optimizer["enabled"].get<bool>() == false);
	BOOST_CHECK(!optimizer.contains("details"));
	BOOST_CHECK(optimizer["runs"].get<unsigned>() == 200);
}

BOOST_AUTO_TEST_CASE(optimizer_settings_details_different)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"outputSelection": {
				"fileA": { "A": [ "metadata" ] }
			},
			"optimizer": { "runs": 600, "details": {
				"constantOptimizer" : true,
				"cse" : false,
				"deduplicate" : true,
				"jumpdestRemover" : true,
				"orderLiterals" : false,
				"peephole" : true,
				"yul": true,
				"inliner": true
			} }
		},
		"sources": {
			"fileA": {
				"content": "contract A { }"
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsAtMostWarnings(result));
	Json contract = getContractResult(result, "fileA", "A");
	BOOST_CHECK(contract.is_object());
	BOOST_CHECK(contract["metadata"].is_string());
	Json metadata;
	BOOST_CHECK(util::jsonParseStrict(contract["metadata"].get<std::string>(), metadata));

	Json const& optimizer = metadata["settings"]["optimizer"];
	BOOST_CHECK(!optimizer.contains("enabled"));
	BOOST_CHECK(optimizer.contains("details"));
	BOOST_CHECK(optimizer["details"]["constantOptimizer"].get<bool>() == true);
	BOOST_CHECK(optimizer["details"]["cse"].get<bool>() == false);
	BOOST_CHECK(optimizer["details"]["deduplicate"].get<bool>() == true);
	BOOST_CHECK(optimizer["details"]["jumpdestRemover"].get<bool>() == true);
	BOOST_CHECK(optimizer["details"]["orderLiterals"].get<bool>() == false);
	BOOST_CHECK(optimizer["details"]["peephole"].get<bool>() == true);
	BOOST_CHECK(optimizer["details"]["yul"].get<bool>() == true);
	BOOST_CHECK(optimizer["details"]["yulDetails"].is_object());
//	BOOST_CHECK(
//		util::convertContainer<std::set<std::string>>(optimizer["details"]["yulDetails"].getMemberNames()) ==
//		(std::set<std::string>{"stackAllocation", "optimizerSteps"})
//	);
	BOOST_CHECK(optimizer["details"]["yulDetails"]["stackAllocation"].get<bool>() == true);
	BOOST_CHECK(
		optimizer["details"]["yulDetails"]["optimizerSteps"].get<std::string>() ==
		OptimiserSettings::DefaultYulOptimiserSteps + ":"s + OptimiserSettings::DefaultYulOptimiserCleanupSteps
 	);
	BOOST_CHECK_EQUAL(optimizer["details"].size(), 10);
	BOOST_CHECK(optimizer["runs"].get<unsigned>() == 600);
}

BOOST_AUTO_TEST_CASE(metadata_without_compilation)
{
	// NOTE: the contract code here should fail to compile due to "out of stack"
	// If the metadata is successfully returned, that means no compilation was attempted.
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"outputSelection": {
				"fileA": { "A": [ "metadata" ] }
			}
		},
		"sources": {
			"fileA": {
				"content": "contract A {
  function x(uint a, uint b, uint c, uint d, uint e, uint f, uint g, uint h, uint i, uint j, uint k, uint l, uint m, uint n, uint o, uint p) pure public {}
  function y() pure public {
    uint a; uint b; uint c; uint d; uint e; uint f; uint g; uint h; uint i; uint j; uint k; uint l; uint m; uint n; uint o; uint p;
    x(a, b, c, d, e, f, g, h, i, j, k, l, m, n, o, p);
  }
}"
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsAtMostWarnings(result));
	Json contract = getContractResult(result, "fileA", "A");
	BOOST_CHECK(contract.is_object());
	BOOST_CHECK(contract["metadata"].is_string());
	BOOST_CHECK(solidity::test::isValidMetadata(contract["metadata"].get<std::string>()));
}


BOOST_AUTO_TEST_CASE(license_in_metadata)
{
	std::string const input = R"(
			{
				"language": "Solidity",
				"sources": {
					"fileA": { "content": "import \"fileB\"; contract A { } // SPDX-License-Identifier: GPL-3.0 \n" },
					"fileB": { "content": "import \"fileC\"; /* SPDX-License-Identifier: MIT */ contract B { }" },
					"fileC": { "content": "import \"fileD\"; /* SPDX-License-Identifier: MIT AND GPL-3.0 */ contract C { }" },
					"fileD": { "content": "// SPDX-License-Identifier: (GPL-3.0+ OR MIT) AND MIT \n import \"fileE\"; contract D { }" },
					"fileE": { "content": "import \"fileF\"; /// SPDX-License-Identifier: MIT   \n contract E { }" },
					"fileF": { "content": "/*\n * SPDX-License-Identifier: MIT\n */ contract F { }" }
				},
				"settings": {
					"outputSelection": {
						"fileA": {
							"*": [ "metadata" ]
						}
					}
				}
			}
		)";
	Json result = compile(input);
	BOOST_CHECK(containsAtMostWarnings(result));
	Json contract = getContractResult(result, "fileA", "A");
	BOOST_CHECK(contract.is_object());
	BOOST_CHECK(contract["metadata"].is_string());
	Json metadata;
	BOOST_REQUIRE(util::jsonParseStrict(contract["metadata"].get<std::string>(), metadata));
	BOOST_CHECK_EQUAL(metadata["sources"]["fileA"]["license"], "GPL-3.0");
	BOOST_CHECK_EQUAL(metadata["sources"]["fileB"]["license"], "MIT");
	BOOST_CHECK_EQUAL(metadata["sources"]["fileC"]["license"], "MIT AND GPL-3.0");
	BOOST_CHECK_EQUAL(metadata["sources"]["fileD"]["license"], "(GPL-3.0+ OR MIT) AND MIT");
	// This is actually part of the docstring, but still picked up
	// because the source location of the contract does not cover the docstring.
	BOOST_CHECK_EQUAL(metadata["sources"]["fileE"]["license"], "MIT");
	BOOST_CHECK_EQUAL(metadata["sources"]["fileF"]["license"], "MIT");
}

BOOST_AUTO_TEST_CASE(common_pattern)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"outputSelection": {
				"*": {
					"*": [ "evm.bytecode.object", "metadata" ]
				}
			}
		},
		"sources": {
			"fileA": {
				"content": "contract A { function f() pure public {} }"
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsAtMostWarnings(result));
	Json contract = getContractResult(result, "fileA", "A");
	BOOST_CHECK(contract.is_object());
	BOOST_CHECK(contract["metadata"].is_string());
	BOOST_CHECK(solidity::test::isValidMetadata(contract["metadata"].get<std::string>()));
	BOOST_CHECK(contract["evm"]["bytecode"].is_object());
	BOOST_CHECK(contract["evm"]["bytecode"]["object"].is_string());
}

BOOST_AUTO_TEST_CASE(use_stack_optimization)
{
	// NOTE: the contract code here should fail to compile due to "out of stack"
	// If we enable stack optimization, though, it will compile.
	char const* input = R"(
	{
		"language": "Solidity",
		"settings": {
			"optimizer": { "enabled": true, "details": { "yul": true } },
			"outputSelection": {
				"fileA": { "A": [ "evm.bytecode.object" ] }
			}
		},
		"sources": {
			"fileA": {
				"content": "contract A {
					function y() public {
						assembly {
							function fun() -> a3, b3, c3, d3, e3, f3, g3, h3, i3, j3, k3, l3, m3, n3, o3, p3
							{
								let a := 1
								let b := 1
								let z3 := 1
								sstore(a, b)
								sstore(add(a, 1), b)
								sstore(add(a, 2), b)
								sstore(add(a, 3), b)
								sstore(add(a, 4), b)
								sstore(add(a, 5), b)
								sstore(add(a, 6), b)
								sstore(add(a, 7), b)
								sstore(add(a, 8), b)
								sstore(add(a, 9), b)
								sstore(add(a, 10), b)
								sstore(add(a, 11), b)
								sstore(add(a, 12), b)
							}
							let a1, b1, c1, d1, e1, f1, g1, h1, i1, j1, k1, l1, m1, n1, o1, p1 := fun()
							let a2, b2, c2, d2, e2, f2, g2, h2, i2, j2, k2, l2, m2, n2, o2, p2 := fun()
							sstore(a1, a2)
						}
					}
				}"
			}
		}
	}
	)";

	Json parsedInput;
	BOOST_REQUIRE(util::jsonParseStrict(input, parsedInput));

	solidity::frontend::StandardCompiler compiler;
	Json result = compiler.compile(parsedInput);

	BOOST_CHECK(containsAtMostWarnings(result));
	Json contract = getContractResult(result, "fileA", "A");
	BOOST_REQUIRE(contract.is_object());
	BOOST_REQUIRE(contract["evm"]["bytecode"]["object"].is_string());
	BOOST_CHECK(contract["evm"]["bytecode"]["object"].get<std::string>().length() > 20);

	// Now disable stack optimizations and UnusedFunctionParameterPruner (p)
	// results in "stack too deep"
	std::string optimiserSteps = OptimiserSettings::DefaultYulOptimiserSteps;
	optimiserSteps.erase(
		remove_if(optimiserSteps.begin(), optimiserSteps.end(), [](char ch) { return ch == 'p'; }),
		optimiserSteps.end()
	);
	parsedInput["settings"]["optimizer"]["details"]["yulDetails"]["stackAllocation"] = false;
	parsedInput["settings"]["optimizer"]["details"]["yulDetails"]["optimizerSteps"] = optimiserSteps;

	result = compiler.compile(parsedInput);
	BOOST_REQUIRE(result["errors"].is_array());
	BOOST_CHECK(result["errors"][0]["severity"] == "error");
	BOOST_REQUIRE(result["errors"][0]["message"].is_string());
	BOOST_CHECK(result["errors"][0]["message"].get<std::string>().find("When compiling inline assembly") != std::string::npos);
	BOOST_CHECK(result["errors"][0]["type"] == "CompilerError");
}

BOOST_AUTO_TEST_CASE(standard_output_selection_wildcard)
{
	char const* input = R"(
	{
		"language": "Solidity",
			"sources":
		{
			"A":
			{
				"content": "pragma solidity >=0.0; contract C { function f() public pure {} }"
			}
		},
		"settings":
		{
			"outputSelection":
			{
				"*": { "C": ["evm.bytecode"] }
			}
		}
	}
	)";

	Json parsedInput;
	BOOST_REQUIRE(util::jsonParseStrict(input, parsedInput));

	solidity::frontend::StandardCompiler compiler;
	Json result = compiler.compile(parsedInput);

	BOOST_REQUIRE(result["contracts"].is_object());
	BOOST_REQUIRE(result["contracts"].size() == 1);
	BOOST_REQUIRE(result["contracts"]["A"].is_object());
	BOOST_REQUIRE(result["contracts"]["A"].size() == 1);
	BOOST_REQUIRE(result["contracts"]["A"]["C"].is_object());
	BOOST_REQUIRE(result["contracts"]["A"]["C"]["evm"].is_object());
	BOOST_REQUIRE(result["contracts"]["A"]["C"]["evm"]["bytecode"].is_object());
	BOOST_REQUIRE(result["sources"].is_object());
	BOOST_REQUIRE(result["sources"].size() == 1);
	BOOST_REQUIRE(result["sources"]["A"].is_object());

}

BOOST_AUTO_TEST_CASE(standard_output_selection_wildcard_colon_source)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"sources":
		{
			":A":
			{
				"content": "pragma solidity >=0.0; contract C { function f() public pure {} }"
			}
		},
		"settings":
		{
			"outputSelection":
			{
				"*": { "C": ["evm.bytecode"] }
			}
		}
	}
	)";

	Json parsedInput;
	BOOST_REQUIRE(util::jsonParseStrict(input, parsedInput));

	solidity::frontend::StandardCompiler compiler;
	Json result = compiler.compile(parsedInput);

	BOOST_REQUIRE(result["contracts"].is_object());
	BOOST_REQUIRE(result["contracts"].size() == 1);
	BOOST_REQUIRE(result["contracts"][":A"].is_object());
	BOOST_REQUIRE(result["contracts"][":A"].size() == 1);
	BOOST_REQUIRE(result["contracts"][":A"]["C"].is_object());
	BOOST_REQUIRE(result["contracts"][":A"]["C"]["evm"].is_object());
	BOOST_REQUIRE(result["contracts"][":A"]["C"]["evm"]["bytecode"].is_object());
	BOOST_REQUIRE(result["sources"].is_object());
	BOOST_REQUIRE(result["sources"].size() == 1);
	BOOST_REQUIRE(result["sources"][":A"].is_object());
}

BOOST_AUTO_TEST_CASE(standard_output_selection_wildcard_empty_source)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"sources":
		{
			"":
			{
				"content": "pragma solidity >=0.0; contract C { function f() public pure {} }"
			}
		},
		"settings":
		{
			"outputSelection":
			{
				"*": { "C": ["evm.bytecode"] }
			}
		}
	}
	)";

	Json parsedInput;
	BOOST_REQUIRE(util::jsonParseStrict(input, parsedInput));

	solidity::frontend::StandardCompiler compiler;
	Json result = compiler.compile(parsedInput);

	BOOST_REQUIRE(result["contracts"].is_object());
	BOOST_REQUIRE(result["contracts"].size() == 1);
	BOOST_REQUIRE(result["contracts"][""].is_object());
	BOOST_REQUIRE(result["contracts"][""].size() == 1);
	BOOST_REQUIRE(result["contracts"][""]["C"].is_object());
	BOOST_REQUIRE(result["contracts"][""]["C"]["evm"].is_object());
	BOOST_REQUIRE(result["contracts"][""]["C"]["evm"]["bytecode"].is_object());
	BOOST_REQUIRE(result["sources"].is_object());
	BOOST_REQUIRE(result["sources"].size() == 1);
	BOOST_REQUIRE(result["sources"][""].is_object());
}

BOOST_AUTO_TEST_CASE(standard_output_selection_wildcard_multiple_sources)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"sources":
		{
			"A":
			{
				"content": "pragma solidity >=0.0; contract C { function f() public pure {} }"
			},
			"B":
			{
				"content": "pragma solidity >=0.0; contract D { function f() public pure {} }"
			}
		},
		"settings":
		{
			"outputSelection":
			{
				"*": { "D": ["evm.bytecode"] }
			}
		}
	}
	)";

	Json parsedInput;
	BOOST_REQUIRE(util::jsonParseStrict(input, parsedInput));

	solidity::frontend::StandardCompiler compiler;
	Json result = compiler.compile(parsedInput);

	BOOST_REQUIRE(result["contracts"].is_object());
	BOOST_REQUIRE(result["contracts"].size() == 1);
	BOOST_REQUIRE(result["contracts"]["B"].is_object());
	BOOST_REQUIRE(result["contracts"]["B"].size() == 1);
	BOOST_REQUIRE(result["contracts"]["B"]["D"].is_object());
	BOOST_REQUIRE(result["contracts"]["B"]["D"]["evm"].is_object());
	BOOST_REQUIRE(result["contracts"]["B"]["D"]["evm"]["bytecode"].is_object());
	BOOST_REQUIRE(result["sources"].is_object());
	BOOST_REQUIRE(result["sources"].size() == 2);
	BOOST_REQUIRE(result["sources"]["A"].is_object());
	BOOST_REQUIRE(result["sources"]["B"].is_object());
}

BOOST_AUTO_TEST_CASE(stopAfter_invalid_value)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"sources":
		{ "": { "content": "pragma solidity >=0.0; contract C { function f() public pure {} }" } },
		"settings":
		{
			"stopAfter": "rrr",
			"outputSelection":
			{
				"*": { "C": ["evm.bytecode"] }
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsError(result, "JSONError", "Invalid value for \"settings.stopAfter\". Only valid value is \"parsing\"."));
}

BOOST_AUTO_TEST_CASE(stopAfter_invalid_type)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"sources":
		{ "": { "content": "pragma solidity >=0.0; contract C { function f() public pure {} }" } },
		"settings":
		{
			"stopAfter": 3,
			"outputSelection":
			{
				"*": { "C": ["evm.bytecode"] }
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsError(result, "JSONError", "\"settings.stopAfter\" must be a string."));
}

BOOST_AUTO_TEST_CASE(stopAfter_bin_conflict)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"sources":
		{ "": { "content": "pragma solidity >=0.0; contract C { function f() public pure {} }" } },
		"settings":
		{
			"stopAfter": "parsing",
			"outputSelection":
			{
				"*": { "C": ["evm.bytecode"] }
			}
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(containsError(result, "JSONError", "Requested output selection conflicts with \"settings.stopAfter\"."));
}

BOOST_AUTO_TEST_CASE(stopAfter_ast_output)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"sources": {
			"a.sol": {
				"content": "// SPDX-License-Identifier: GPL-3.0\nimport \"tes32.sol\";\n contract C is X { constructor() {} }"
			}
		},
		"settings": {
			"stopAfter": "parsing",
			"outputSelection": { "*": { "": [ "ast" ] } }
		}
	}
	)";
	Json result = compile(input);
	BOOST_CHECK(result["sources"].is_object());
	BOOST_CHECK(result["sources"]["a.sol"].is_object());
	BOOST_CHECK(result["sources"]["a.sol"]["ast"].is_object());
}

BOOST_AUTO_TEST_CASE(solidity_ast_rejects_ethereum_subdenominations)
{
	frontend::StandardCompiler compiler;
	Json sourceInput = createLanguageAndSourcesSection("Solidity", {{
		"A.sol",
		"contract C { function f() public pure returns (uint256) { return 1 trx; } }"
	}});
	sourceInput["settings"]["outputSelection"]["*"][""] = Json::array({"ast"});

	Json sourceResult = compiler.compile(sourceInput);
	BOOST_REQUIRE(containsAtMostWarnings(sourceResult));
	BOOST_REQUIRE(sourceResult["sources"]["A.sol"]["ast"].is_object());

	for (std::string const& subdenomination: {"wei"s, "gwei"s, "ether"s})
	{
		Json ast = sourceResult["sources"]["A.sol"]["ast"];
		bool literalFound = false;
		auto replaceSubdenomination = [&](auto&& _replaceSubdenomination, Json& _node) -> void {
			if (_node.is_object())
			{
				if (_node.value("nodeType", "") == "Literal" && _node.value("subdenomination", "") == "trx")
				{
					_node["subdenomination"] = subdenomination;
					literalFound = true;
				}
				for (Json& value: _node)
					_replaceSubdenomination(_replaceSubdenomination, value);
			}
			else if (_node.is_array())
				for (Json& value: _node)
					_replaceSubdenomination(_replaceSubdenomination, value);
		};
		replaceSubdenomination(replaceSubdenomination, ast);
		BOOST_REQUIRE(literalFound);

		Json astInput = Json::object();
		astInput["language"] = "SolidityAST";
		astInput["settings"]["experimental"] = true;
		astInput["sources"]["A.sol"]["ast"] = std::move(ast);
		astInput["settings"]["outputSelection"]["*"]["*"] = Json::array({"evm.bytecode.object"});

		Json astResult = compiler.compile(astInput);
		BOOST_CHECK(containsError(
			astResult,
			"JSONError",
			"Failed to import AST: Ether unit denomination is not supported by the compiler"
		));
		BOOST_CHECK(!astResult.contains("contracts"));
	}
}

BOOST_AUTO_TEST_CASE(dependency_tracking_of_abstract_contract)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"sources": {
			"BlockRewardAuRaBase.sol": {
				"content": " contract Sacrifice { constructor() payable {} } abstract contract BlockRewardAuRaBase { function _transferNativeReward() internal { new Sacrifice(); } function _distributeTokenRewards() internal virtual; } "
			},
			"BlockRewardAuRaCoins.sol": {
				"content": " import \"./BlockRewardAuRaBase.sol\"; contract BlockRewardAuRaCoins is BlockRewardAuRaBase { function transferReward() public { _transferNativeReward(); } function _distributeTokenRewards() internal override {} } "
			}
		},
		"settings": {
			"outputSelection": {
				"BlockRewardAuRaCoins.sol": {
					"BlockRewardAuRaCoins": ["ir", "evm.bytecode.sourceMap"]
				}
			}
		}
	}
	)";

	Json parsedInput;
	BOOST_REQUIRE(util::jsonParseStrict(input, parsedInput));

	solidity::frontend::StandardCompiler compiler;
	Json result = compiler.compile(parsedInput);

	BOOST_REQUIRE(result["contracts"].is_object());
	BOOST_REQUIRE(result["contracts"].size() == 1);
	BOOST_REQUIRE(result["contracts"]["BlockRewardAuRaCoins.sol"].is_object());
	BOOST_REQUIRE(result["contracts"]["BlockRewardAuRaCoins.sol"].size() == 1);
	BOOST_REQUIRE(result["contracts"]["BlockRewardAuRaCoins.sol"]["BlockRewardAuRaCoins"].is_object());
	BOOST_REQUIRE(result["contracts"]["BlockRewardAuRaCoins.sol"]["BlockRewardAuRaCoins"]["evm"].is_object());
	BOOST_REQUIRE(result["contracts"]["BlockRewardAuRaCoins.sol"]["BlockRewardAuRaCoins"]["ir"].is_string());
	BOOST_REQUIRE(result["contracts"]["BlockRewardAuRaCoins.sol"]["BlockRewardAuRaCoins"]["evm"]["bytecode"].is_object());
	BOOST_REQUIRE(result["sources"].is_object());
	BOOST_REQUIRE(result["sources"].size() == 2);
}

BOOST_AUTO_TEST_CASE(dependency_tracking_of_abstract_contract_yul)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"sources": {
			"A.sol": {
				"content": "contract A {} contract B {} contract C { constructor() { new B(); } } contract D {}"
			}
		},
		"settings": {
			"outputSelection": {
				"A.sol": {
					"C": ["ir"]
				}
			}
		}
	}
	)";

	Json parsedInput;
	BOOST_REQUIRE(util::jsonParseStrict(input, parsedInput));

	solidity::frontend::StandardCompiler compiler;
	Json result = compiler.compile(parsedInput);

	BOOST_REQUIRE(result["contracts"].is_object());
	BOOST_REQUIRE(result["contracts"].size() == 1);
	BOOST_REQUIRE(result["contracts"]["A.sol"].is_object());
	BOOST_REQUIRE(result["contracts"]["A.sol"].size() == 1);
	BOOST_REQUIRE(result["contracts"]["A.sol"]["C"].is_object());
	BOOST_REQUIRE(result["contracts"]["A.sol"]["C"]["ir"].is_string());

	const std::string& irCode = result["contracts"]["A.sol"]["C"]["ir"].get<std::string>();

	// Make sure C and B contracts are deployed
	BOOST_REQUIRE(irCode.find("object \"C") != std::string::npos);
	BOOST_REQUIRE(irCode.find("object \"B") != std::string::npos);

	// Make sure A and D are NOT deployed as they were not requested and are not
	// in any dependency
	BOOST_REQUIRE(irCode.find("object \"A") == std::string::npos);
	BOOST_REQUIRE(irCode.find("object \"D") == std::string::npos);


	BOOST_REQUIRE(result["sources"].is_object());
	BOOST_REQUIRE(result["sources"].size() == 1);
}

BOOST_AUTO_TEST_CASE(source_location_of_bare_block)
{
	char const* input = R"(
	{
		"language": "Solidity",
		"sources": {
			"A.sol": {
				"content": "contract A { constructor() { uint x = 2; { uint y = 3; } } }"
			}
		},
		"settings": {
			"outputSelection": {
				"A.sol": {
					"A": ["evm.bytecode.sourceMap"]
				}
			}
		}
	}
	)";

	Json parsedInput;
	BOOST_REQUIRE(util::jsonParseStrict(input, parsedInput));

	solidity::frontend::StandardCompiler compiler;
	Json result = compiler.compile(parsedInput);

	std::string sourceMap = result["contracts"]["A.sol"]["A"]["evm"]["bytecode"]["sourceMap"].get<std::string>();

	// Check that the bare block's source location is referenced.
	std::string sourceRef =
		";" +
		std::to_string(std::string{"contract A { constructor() { uint x = 2; "}.size()) +
		":" +
		std::to_string(std::string{"{ uint y = 3; }"}.size());
	BOOST_REQUIRE(sourceMap.find(sourceRef) != std::string::npos);
}

BOOST_AUTO_TEST_CASE(ethdebug_excluded_from_wildcards)
{
	frontend::StandardCompiler compiler;
	// excluded from output selection wildcard
	Json result = compiler.compile(generateStandardJson(true, {}, Json::array({"*"})));
	BOOST_REQUIRE(result.dump().find("ethdebug") == std::string::npos);
	// excluded from debug info selection wildcard
	result = compiler.compile(generateStandardJson(true, {"*"}, Json::array({"ir"})));
	BOOST_REQUIRE(result.dump().find("ethdebug") == std::string::npos);
	// excluded from both - just in case ;)
	result = compiler.compile(generateStandardJson(true, {"*"}, Json::array({"*"})));
	BOOST_REQUIRE(result.dump().find("ethdebug") == std::string::npos);
}

BOOST_AUTO_TEST_CASE(ethdebug_debug_info_ethdebug)
{
	static std::vector<std::tuple<Json, std::optional<std::function<bool(Json)>>>> tests{
		{
			generateExperimentalStandardJson(false, Json::array({"ethdebug"}), Json::array({"*"})),
			std::nullopt,
		},
		{
			generateExperimentalStandardJson(true, Json::array({"ethdebug"}), Json::array({"*"})),
			std::nullopt,
		},
		{
			generateExperimentalStandardJson(false, Json::array({"ethdebug"}), Json::array({"evm.bytecode.ethdebug"})),
			std::nullopt,
		},
		{
			generateExperimentalStandardJson(false, Json::array({"ethdebug"}), Json::array({"evm.deployedBytecode.ethdebug"})),
			std::nullopt,
		},
		{
			generateExperimentalStandardJson(false, Json::array({"ethdebug"}), Json::array({"evm.bytecode.ethdebug", "evm.deployedBytecode.ethdebug"})),
			std::nullopt,
		},
		{
			generateExperimentalStandardJson(false, Json::array({"ethdebug"}), Json::array({"irOptimized"})),
			[](const Json& result)
			{
				return result.dump().find("/// ethdebug: enabled") != std::string::npos;
			}
		},
		{
			generateExperimentalStandardJson(false, Json::array({"ethdebug"}), Json::array({"irOptimized"})),
			[](const Json& result)
			{
				return result.dump().find("/// ethdebug: enabled") != std::string::npos;
			}
		},
		{
			generateExperimentalStandardJson(true, {}, Json::array({"irOptimized", "evm.bytecode.ethdebug"})),
			[](const Json& result)
			{
				return result.dump().find("/// ethdebug: enabled") != std::string::npos;
			}
		},
		{
			generateExperimentalStandardJson(true, {}, Json::array({"irOptimized", "evm.deployedBytecode.ethdebug"})),
			[](const Json& result)
			{
				return result.dump().find("/// ethdebug: enabled") != std::string::npos;
			}
		},
		{
			generateExperimentalStandardJson(true, {}, Json::array({"irOptimized", "evm.bytecode.ethdebug", "evm.deployedBytecode.ethdebug"})),
			[](const Json& result)
			{
				return result.dump().find("/// ethdebug: enabled") != std::string::npos;
			}
		},
		{
			generateExperimentalStandardJson(true, {}, Json::array({"irOptimized", "evm.bytecode.ethdebug"})),
			[](const Json& result)
			{
				return result.dump().find("/// ethdebug: enabled") != std::string::npos;
			}
		},
		{
			generateExperimentalStandardJson(true, {}, Json::array({"irOptimized", "evm.deployedBytecode.ethdebug"})),
			[](const Json& result)
			{
				return result.dump().find("/// ethdebug: enabled") != std::string::npos;
			}
		},
		{
			generateExperimentalStandardJson(true, {}, Json::array({"irOptimized", "evm.bytecode.ethdebug", "evm.deployedBytecode.ethdebug"})),
			[](const Json& result)
			{
				return result.dump().find("/// ethdebug: enabled") != std::string::npos;
			}
		},
		{
			generateExperimentalStandardJson(true, Json::array({"ethdebug"}), Json::array({"irOptimized"}), YulCode()),
			[](const Json& result)
			{
				return result.dump().find("/// ethdebug: enabled") != std::string::npos;
			}
		},
		{
			generateExperimentalStandardJson(true, Json::array({"ethdebug"}), Json::array({"irOptimized"}), YulCode()),
			{}
		},
		{
			generateExperimentalStandardJson(true, Json::array({"ethdebugs"}), Json::array({"irOptimized"}), YulCode()), {}
		},
		{
			generateExperimentalStandardJson(
				true, Json::array({"ethdebug"}), {
					{"fileA", {{"contractA", Json::array({"evm.deployedBytecode.bin"})}}},
					{"fileB", {{"contractB", Json::array({"evm.bytecode.bin"})}}}
				},
				SolidityCode({
					{"fileA", "pragma solidity >=0.0; contract contractA { function f() public pure {} }"},
					{"fileB", "pragma solidity >=0.0; contract contractB { function f() public pure {} }"}
				}), true
			),
			std::nullopt,
		},
		{
			generateExperimentalStandardJson(true, Json::array({"ethdebug"}), Json::array({"*"}), EvmAssemblyCode()),
			std::nullopt,
		},
		{
			generateExperimentalStandardJson(true, Json::array({"ethdebug"}), Json::array({"*"}), SolidityAstCode()),
			std::nullopt,
		},
	};
	frontend::StandardCompiler compiler;
	for (auto const& test: tests)
	{
		Json result = compiler.compile(std::get<0>(test));
		if (std::get<1>(test).has_value())
			BOOST_REQUIRE((*std::get<1>(test))(result));
	}
}

BOOST_AUTO_TEST_CASE(ethdebug_ethdebug_output)
{
	static std::vector<std::tuple<Json, std::optional<std::function<bool(Json)>>>> tests{
		{
			generateExperimentalStandardJson(false, Json::array({"ethdebug"}), Json::array({"evm.bytecode.ethdebug"})),
			std::nullopt
		},
		{
			generateExperimentalStandardJson(false, {}, Json::array({"evm.bytecode.ethdebug"})),
			std::nullopt
		},
		{
			generateExperimentalStandardJson(false, Json::array({"ethdebug"}), Json::array({"evm.deployedBytecode.ethdebug"})),
			std::nullopt
		},
		{
			generateExperimentalStandardJson(false, {}, Json::array({"evm.deployedBytecode.ethdebug"})),
			std::nullopt
		},
		{
			generateExperimentalStandardJson(false, Json::array({"ethdebug"}), Json::array({"evm.bytecode.ethdebug", "evm.deployedBytecode.ethdebug"})),
			std::nullopt
		},
		{
			generateExperimentalStandardJson(false, {}, Json::array({"evm.bytecode.ethdebug", "evm.deployedBytecode.ethdebug"})),
			std::nullopt
		},
		{
			generateExperimentalStandardJson(true, Json::array({"location"}), Json::array({"evm.bytecode.ethdebug"})),
			std::nullopt
		},
		{
			generateExperimentalStandardJson(true, Json::array({"location"}), Json::array({"evm.deployedBytecode.ethdebug"})),
			std::nullopt
		},
		{
			generateExperimentalStandardJson(true, Json::array({"location"}), Json::array({"evm.bytecode.ethdebug", "evm.deployedBytecode.ethdebug"})),
			std::nullopt
		},
		{
			generateExperimentalStandardJson(true, Json::array({"ethdebug"}), Json::array({"evm.bytecode.ethdebug"})),
			[](const Json& result)
			{
				return result["contracts"]["fileA"]["C"]["evm"]["bytecode"].contains("ethdebug");
			}
		},
		{
			generateExperimentalStandardJson(true, Json::array({"ethdebug"}), Json::array({"evm.deployedBytecode.ethdebug"})),
			[](const Json& result)
			{
				return result["contracts"]["fileA"]["C"]["evm"]["deployedBytecode"].contains("ethdebug");
			}
		},
		{
			generateExperimentalStandardJson(true, Json::array({"ethdebug"}), Json::array({"evm.bytecode.ethdebug", "evm.deployedBytecode.ethdebug"})),
			[](const Json& result)
			{
				return result["contracts"]["fileA"]["C"]["evm"]["deployedBytecode"].contains("ethdebug") &&
					 result["contracts"]["fileA"]["C"]["evm"]["bytecode"].contains("ethdebug");
			}
		},
		{
			generateExperimentalStandardJson(true, {}, Json::array({"evm.bytecode.ethdebug"})),
			[](const Json& result)
			{
				return result["contracts"]["fileA"]["C"]["evm"]["bytecode"].contains("ethdebug");
			}
		},
		{
			generateExperimentalStandardJson(true, {}, Json::array({"evm.deployedBytecode.ethdebug"})),
			[](const Json& result)
			{
				return result["contracts"]["fileA"]["C"]["evm"]["deployedBytecode"].contains("ethdebug");
			}
		},
		{
			generateExperimentalStandardJson(true, {}, Json::array({"evm.bytecode.ethdebug", "evm.deployedBytecode.ethdebug"})),
			[](const Json& result)
			{
				return result["contracts"]["fileA"]["C"]["evm"]["deployedBytecode"].contains("ethdebug") &&
					 result["contracts"]["fileA"]["C"]["evm"]["bytecode"].contains("ethdebug");
			}
		},
		{
			generateExperimentalStandardJson(true, {}, Json::array({"evm.bytecode.ethdebug", "ir"})),
			[](const Json& result)
			{
				return result.dump().find("/// ethdebug: enabled") != std::string::npos && result["contracts"]["fileA"]["C"]["evm"]["bytecode"].contains("ethdebug");
			}
		},
		{
			generateExperimentalStandardJson(true, {}, Json::array({"evm.deployedBytecode.ethdebug", "ir"})),
			[](const Json& result)
			{
				return result.dump().find("/// ethdebug: enabled") != std::string::npos && result["contracts"]["fileA"]["C"]["evm"]["deployedBytecode"].contains("ethdebug");
			}
		},
		{
			generateExperimentalStandardJson(true, {}, Json::array({"evm.bytecode.ethdebugs"})),
			std::nullopt
		},
		{
			generateExperimentalStandardJson(true, {}, Json::array({"evm.deployedBytecode.ethdebugs"})),
			std::nullopt
		},
		{
			generateExperimentalStandardJson(true, {}, Json::array({"evm.bytecode.ethdebug", "evm.deployedBytecode.ethdebug", "ir"})),
			[](const Json& result)
			{
				return result.dump().find("/// ethdebug: enabled") != std::string::npos && result["contracts"]["fileA"]["C"]["evm"]["deployedBytecode"].contains("ethdebug") &&
					 result["contracts"]["fileA"]["C"]["evm"]["bytecode"].contains("ethdebug");
			}
		},
		{
			generateExperimentalStandardJson(true, {}, Json::array({"evm.bytecode.ethdebug", "ir"}), YulCode()),
			[](const Json& result)
			{
				return result.dump().find("/// ethdebug: enabled") != std::string::npos && result["contracts"]["fileA"]["object"]["evm"]["bytecode"].contains("ethdebug");
			}
		},
		{
			generateExperimentalStandardJson(true, {}, Json::array({"evm.deployedBytecode.ethdebug", "ir"}), YulCode()),
			std::nullopt
		},
		{
			generateExperimentalStandardJson(true, {}, Json::array({"evm.bytecode.ethdebug", "evm.deployedBytecode.ethdebug", "ir"}), YulCode()),
			std::nullopt
		},
		{
			generateExperimentalStandardJson(true, {}, Json::array({"evm.bytecode"})),
			[](const Json& result)
			{
				return result.dump().find("ethdebug") == std::string::npos;
			}
		},
		{
			generateExperimentalStandardJson(true, {}, Json::array({"evm.deployedBytecode"})),
			[](const Json& result)
			{
				return result.dump().find("ethdebug") == std::string::npos;
			}
		},
		{
			generateExperimentalStandardJson(
				true, {}, {
					{"fileA", {{"contractA", Json::array({"evm.deployedBytecode.ethdebug"})}}},
					{"fileB", {{"contractB", Json::array({"evm.bytecode.ethdebug"})}}}
				},
				SolidityCode({
					{"fileA", "pragma solidity >=0.0; contract contractA { function f() public pure {} }"},
					{"fileB", "pragma solidity >=0.0; contract contractB { function f() public pure {} }"}
				}), true
			),
			[](const Json& result)
			{
				return result["contracts"]["fileA"]["contractA"]["evm"]["deployedBytecode"].contains("ethdebug") &&
					result["contracts"]["fileB"]["contractB"]["evm"]["bytecode"].contains("ethdebug");
			}
		}
	};
	frontend::StandardCompiler compiler;
	for (auto const& [standardJsonToCompile, optionalCheck]: tests)
	{
		Json result = compiler.compile(standardJsonToCompile);
		BOOST_REQUIRE(!optionalCheck.has_value() ? result.contains("errors") : result.contains("contracts"));
		if (optionalCheck.has_value())
			BOOST_REQUIRE((*optionalCheck)(result));
	}
}

BOOST_DATA_TEST_CASE(ethdebug_output_instructions_smoketest, boost::unit_test::data::make({"deployedBytecode", "bytecode"}), bytecodeType)
{
	frontend::StandardCompiler compiler;
	Json result = compiler.compile(generateExperimentalStandardJson(true, {}, Json::array({std::string("evm.") + bytecodeType + ".ethdebug"})));
	BOOST_REQUIRE(result["contracts"]["fileA"]["C"]["evm"][bytecodeType].contains("ethdebug"));
	bool creation = std::string(bytecodeType) == "bytecode";
	Json ethdebugInstructionsToCheck = result["contracts"]["fileA"]["C"]["evm"][bytecodeType]["ethdebug"];
	BOOST_REQUIRE(ethdebugInstructionsToCheck["contract"]["definition"]["source"]["id"] == 0);
	BOOST_REQUIRE(ethdebugInstructionsToCheck["contract"]["name"] == "C");
	BOOST_REQUIRE(ethdebugInstructionsToCheck["environment"] == (creation ? "create" : "call"));
	BOOST_REQUIRE(ethdebugInstructionsToCheck["instructions"].is_array());
	for (auto const& instruction: ethdebugInstructionsToCheck["instructions"])
	{
		BOOST_REQUIRE(instruction.contains("offset"));
		BOOST_REQUIRE(instruction.contains("operation"));
		BOOST_REQUIRE(instruction["operation"].contains("mnemonic"));
		if (instruction.contains("context"))
		{
			BOOST_REQUIRE(instruction["context"]["code"]["range"].contains("length"));
			BOOST_REQUIRE(instruction["context"]["code"]["range"].contains("offset"));
			BOOST_REQUIRE(instruction["context"]["code"]["source"].contains("id"));
		}
		std::string mnemonic = instruction["operation"]["mnemonic"];
		if (mnemonic.find("PUSH") != std::string::npos)
		{
			size_t bytesToPush = boost::lexical_cast<size_t>(mnemonic.substr(4));
			if (bytesToPush > 0)
			{
				BOOST_REQUIRE(instruction["operation"].contains("arguments"));
				BOOST_REQUIRE(instruction["operation"]["arguments"].is_array());
				BOOST_REQUIRE(instruction["operation"]["arguments"].size() == 1);
				std::string argument = instruction["operation"]["arguments"][0];
				BOOST_REQUIRE(argument.length() % 2 == 0);
				BOOST_REQUIRE(bytesToPush == (argument.length() - 2) / 2); // remove "0x" and calculate actual byte size from hex.
			}
			else
				BOOST_REQUIRE(!instruction["operation"].contains("arguments"));
		}
		else
			BOOST_REQUIRE(!instruction["operation"].contains("arguments"));
	}
}

BOOST_AUTO_TEST_CASE(no_experimental_import_ast_solidity_evmasm)
{
	frontend::StandardCompiler compiler;
	{
		char const* input = R"(
		{
			"language": "SolidityAST",
			"sources": {
				"A": {
		            "assemblyJson": {
		                ".code": [
		                    { "name": "PUSH", "value": "0" }
						]
					}
				}
			}
		}
		)";

		Json parsedInput;
		BOOST_REQUIRE(util::jsonParseStrict(input, parsedInput));
		Json result = compiler.compile(parsedInput);
		BOOST_CHECK(containsError(result, "FatalError", "'SolidityAST' and 'EVMAssembly' inputs are experimental and can only be used with the 'settings.experimental' option enabled."));
	}
}

BOOST_AUTO_TEST_CASE(no_experimental_invalid_output_selection)
{
	frontend::StandardCompiler compiler;
	char const* input = R"(
	{
		"language": "Solidity",
		"sources": {
			"A.sol": {
				"content": "contract A { constructor() { uint x = 2; { uint y = 3; } } }"
			}
		},
		"settings": {
			"outputSelection": {
				"A.sol": {
					"A": ["irOptimizedAst"]
				}
			}
		}
	}
	)";

	Json parsedInput;
	BOOST_REQUIRE(util::jsonParseStrict(input, parsedInput));
	Json result = compiler.compile(parsedInput);
	BOOST_CHECK(
		containsError(
			result,
			"FatalError", "'irAst', 'irOptimizedAst', 'yulCFGJson', and 'ethdebug' outputs are experimental and can only be used with the 'settings.experimental' option enabled."
		)
	);
}

BOOST_AUTO_TEST_CASE(experimental_non_boolean)
{
	frontend::StandardCompiler compiler;
	char const* input = R"(
	{
		"language": "Solidity",
		"sources": {
			"A.sol": {
				"content": "contract A { constructor() { uint x = 2; { uint y = 3; } } }"
			}
		},
		"settings": {
			"experimental": 1
		}
	}
	)";

	Json parsedInput;
	BOOST_REQUIRE(util::jsonParseStrict(input, parsedInput));
	Json result = compiler.compile(parsedInput);
	BOOST_CHECK(containsError(result, "JSONError", "'settings.experimental' must be a Boolean."));
}

BOOST_AUTO_TEST_CASE(via_ssa_cfg_with_experimental)
{
	frontend::StandardCompiler compiler;
	static auto constexpr input = R"(
	{
		"language": "Solidity",
		"sources": {
			"A.sol": {
				"content": "// SPDX-License-Identifier: GPL-2.0\npragma solidity >=0.0;\ncontract A { function f() public pure returns (uint) { return 1; } }"
			}
		},
		"settings": {
			"experimental": true,
			"viaSSACFG": true,
			"outputSelection": {"*": {"*": ["evm.bytecode"]}}
		}
	}
	)";

	Json parsedInput;
	BOOST_REQUIRE(util::jsonParseStrict(input, parsedInput));
	Json result = compiler.compile(parsedInput);
	// Should compile without fatal errors (warnings are acceptable)
	BOOST_CHECK(!containsError(result, "FatalError", ""));
}

BOOST_AUTO_TEST_CASE(tron_tokenbalance_not_hoisted_or_pruned)
{
	char const* sourceCode = R"(
// SPDX-License-Identifier: GPL-3.0
pragma solidity >=0.8.0;

contract LoopTokenBalance {
    function sumInLoop(address addr, trcToken id, uint256 n) external view returns (uint256 total) {
        for (uint256 i = 0; i < n; ++i) {
            total += addr.tokenBalance(id);
        }
    }
}

contract DiscardedTokenBalance {
    function check(address addr, uint256 id) external view {
        assembly {
            pop(tokenbalance(id, addr))
        }
    }
}
)";

	for (bool viaIR: {false, true})
	{
		Json input = createLanguageAndSourcesSection("Solidity", {{"A.sol", sourceCode}});
		input["settings"]["viaIR"] = viaIR;
		input["settings"]["optimizer"]["enabled"] = true;
		input["settings"]["optimizer"]["runs"] = 200;
		input["settings"]["outputSelection"]["*"]["*"] =
			viaIR
				? Json::array({"irOptimized", "evm.assembly", "evm.deployedBytecode.object"})
				: Json::array({"evm.assembly", "evm.deployedBytecode.object"});
		Json const output = compile(input.dump());
		BOOST_REQUIRE(containsAtMostWarnings(output));

		auto const& contracts = output["contracts"]["A.sol"];
		std::string const discardedAsm = contracts["DiscardedTokenBalance"]["evm"]["assembly"].get<std::string>();
		BOOST_CHECK(discardedAsm.find("tokenbalance") != std::string::npos);

		if (viaIR)
		{
			std::string const loopIr = contracts["LoopTokenBalance"]["irOptimized"].get<std::string>();
			size_t const deployedPos = loopIr.find("object \"LoopTokenBalance_");
			BOOST_REQUIRE(deployedPos != std::string::npos);
			size_t const deployedBodyPos = loopIr.find("_deployed\"", deployedPos);
			BOOST_REQUIRE(deployedBodyPos != std::string::npos);

			size_t const forPos = loopIr.find("for {", deployedBodyPos);
			size_t const tbPos = loopIr.find("tokenbalance(", deployedBodyPos);
			BOOST_REQUIRE(forPos != std::string::npos);
			BOOST_REQUIRE(tbPos != std::string::npos);
			// tokenbalance must stay inside the loop rather than being hoisted before `for`.
			BOOST_CHECK_LT(forPos, tbPos);

			// The tokenId validation revert guards must execute before tokenbalance inside the loop body.
			size_t const guardRevertPos = loopIr.find("revert(", forPos);
			BOOST_REQUIRE(guardRevertPos != std::string::npos);
			BOOST_CHECK_LT(guardRevertPos, tbPos);

			std::string const discardedIr = contracts["DiscardedTokenBalance"]["irOptimized"].get<std::string>();
			BOOST_CHECK(discardedIr.find("tokenbalance(") != std::string::npos);
		}
	}
}

BOOST_AUTO_TEST_CASE(tron_ripemd160_emits_precompile_warning)
{
	char const* ripemdSource = R"(
// SPDX-License-Identifier: GPL-3.0
pragma solidity >=0.8.0;

contract RipemdCaller {
    function h(bytes memory data) external pure returns (bytes20) {
        return ripemd160(data);
    }
}
)";
	char const* otherHashSource = R"(
// SPDX-License-Identifier: GPL-3.0
pragma solidity >=0.8.0;

contract OtherHashCaller {
    function h(bytes memory data) external pure returns (bytes32, bytes32) {
        return (sha256(data), keccak256(data));
    }
}
)";

	for (bool viaIR: {false, true})
	{
		Json input = createLanguageAndSourcesSection("Solidity", {{"A.sol", ripemdSource}});
		input["settings"]["viaIR"] = viaIR;
		input["settings"]["outputSelection"]["*"]["*"] = Json::array({"evm.deployedBytecode.object"});
		Json const output = compile(input.dump());
		BOOST_REQUIRE(containsAtMostWarnings(output));
		BOOST_CHECK(containsError(
			output,
			"Warning",
			"On TRON, \"ripemd160(...)\" calls legacy TVM precompile 0x3, which does not compute standard RIPEMD-160. "
			"Do not rely on it for standard RIPEMD-160 compatibility."
		));
		bool found8503 = false;
		for (auto const& err: output["errors"])
			if (err.value("errorCode", "") == "8503" && err.value("severity", "") == "warning")
				found8503 = true;
		BOOST_CHECK(found8503);
	}

	Json cleanInput = createLanguageAndSourcesSection("Solidity", {{"B.sol", otherHashSource}});
	cleanInput["settings"]["outputSelection"]["*"]["*"] = Json::array({"evm.deployedBytecode.object"});
	Json const cleanOutput = compile(cleanInput.dump());
	BOOST_REQUIRE(containsAtMostWarnings(cleanOutput));
	if (cleanOutput.contains("errors"))
		for (auto const& err: cleanOutput["errors"])
			BOOST_CHECK(err.value("errorCode", "") != "8503");
}

BOOST_AUTO_TEST_SUITE_END()

} // end namespaces
