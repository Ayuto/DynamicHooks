/**
* =============================================================================
* DynamicHooks
* Linux x86-64 System V calling convention support.
* =============================================================================
*/

#include "x64GccSystemV.h"

#include <cstdint>
#include <stdexcept>

bool x64GccSystemV::IsSseType(DataType_t type) const
{
	return type == DATA_TYPE_FLOAT || type == DATA_TYPE_DOUBLE;
}

std::list<Register_t> x64GccSystemV::GetRegisters()
{
	std::list<Register_t> registers;
	registers.push_back(RAX);
	registers.push_back(RDI);
	registers.push_back(RSI);
	registers.push_back(RDX);
	registers.push_back(RCX);
	registers.push_back(R8);
	registers.push_back(R9);
	registers.push_back(RSP);
	registers.push_back(XMM0);
	registers.push_back(XMM1);
	registers.push_back(XMM2);
	registers.push_back(XMM3);
	registers.push_back(XMM4);
	registers.push_back(XMM5);
	registers.push_back(XMM6);
	registers.push_back(XMM7);
	return registers;
}

int x64GccSystemV::GetPopSize()
{
	return 0;
}

void* x64GccSystemV::GetArgumentPtr(int iIndex, CRegisters* pRegisters)
{
	if (iIndex < 0 || static_cast<size_t>(iIndex) >= m_vecArgTypes.size())
		throw std::out_of_range("Argument index is out of range.");

	static const Register_t integerRegisters[] = {
		RDI, RSI, RDX, RCX, R8, R9
	};
	static const Register_t sseRegisters[] = {
		XMM0, XMM1, XMM2, XMM3, XMM4, XMM5, XMM6, XMM7
	};

	size_t integerIndex = 0;
	size_t sseIndex = 0;
	size_t stackOffset = sizeof(void*);

	for (int index = 0; index <= iIndex; ++index)
	{
		DataType_t type = m_vecArgTypes[index];
		CRegister* argument = NULL;

		if (IsSseType(type))
		{
			if (sseIndex < sizeof(sseRegisters) / sizeof(sseRegisters[0]))
				argument = GetRegister(sseRegisters[sseIndex++], pRegisters);
		}
		else if (integerIndex < sizeof(integerRegisters) / sizeof(integerRegisters[0]))
		{
			argument = GetRegister(integerRegisters[integerIndex++], pRegisters);
		}

		if (argument)
		{
			if (index == iIndex)
				return argument->m_pAddress;
			continue;
		}

		if (index == iIndex)
		{
			uintptr_t stack = pRegisters->m_rsp->GetValue<uintptr_t>();
			return reinterpret_cast<void*>(stack + stackOffset);
		}

		stackOffset += Align(GetDataTypeSize(type, 1), 8);
	}

	return NULL;
}

void x64GccSystemV::ArgumentPtrChanged(
	int iIndex, CRegisters* pRegisters, void* pArgumentPtr)
{
	(void) iIndex;
	(void) pRegisters;
	(void) pArgumentPtr;
}

void* x64GccSystemV::GetReturnPtr(CRegisters* pRegisters)
{
	if (m_returnType == DATA_TYPE_VOID)
		return NULL;
	if (IsSseType(m_returnType))
		return pRegisters->m_xmm0->m_pAddress;
	return pRegisters->m_rax->m_pAddress;
}

void x64GccSystemV::ReturnPtrChanged(
	CRegisters* pRegisters, void* pReturnPtr)
{
	(void) pRegisters;
	(void) pReturnPtr;
}

CRegister* x64GccSystemV::GetRegister(
	Register_t reg, CRegisters* pRegisters)
{
	switch (reg)
	{
		case RAX: return pRegisters->m_rax;
		case RDI: return pRegisters->m_rdi;
		case RSI: return pRegisters->m_rsi;
		case RDX: return pRegisters->m_rdx;
		case RCX: return pRegisters->m_rcx;
		case R8: return pRegisters->m_r8;
		case R9: return pRegisters->m_r9;
		case RSP: return pRegisters->m_rsp;
		case XMM0: return pRegisters->m_xmm0;
		case XMM1: return pRegisters->m_xmm1;
		case XMM2: return pRegisters->m_xmm2;
		case XMM3: return pRegisters->m_xmm3;
		case XMM4: return pRegisters->m_xmm4;
		case XMM5: return pRegisters->m_xmm5;
		case XMM6: return pRegisters->m_xmm6;
		case XMM7: return pRegisters->m_xmm7;
		default: return NULL;
	}
}
