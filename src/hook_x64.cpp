/**
* =============================================================================
* DynamicHooks
* Linux System V AMD64 hook backend.
* =============================================================================
*/

#if defined(__linux__) && defined(__x86_64__)

#include "hook.h"
#include "utilities.h"
#include "thirdparty/HDE64/hde64.h"

#include "x86.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <vector>

#include <sys/mman.h>
#include <unistd.h>

using namespace asmjit;
using namespace asmjit::x86;

namespace
{
	const size_t ABSOLUTE_JUMP_SIZE = 14;
	const size_t RELATIVE_JUMP_SIZE = 5;
	const size_t ENDBR64_SIZE = 4;
	const size_t MAX_PROLOGUE_SIZE = 32;

	struct alignas(16) X64Snapshot
	{
		uint64_t rax;
		uint64_t rbx;
		uint64_t rcx;
		uint64_t rdx;
		uint64_t rsi;
		uint64_t rdi;
		uint64_t rbp;
		uint64_t rsp;
		uint64_t r8;
		uint64_t r9;
		uint64_t r10;
		uint64_t r11;
		uint64_t r12;
		uint64_t r13;
		uint64_t r14;
		uint64_t r15;
		uint64_t rflags;
		uint64_t dispatchReturn;
		unsigned char xmm[16][16];
	};

	static_assert(sizeof(X64Snapshot) % 16 == 0,
		"The post-hook snapshot must preserve stack alignment.");

	struct X64Invocation
	{
		X64Invocation(CHook* pOwner, ICallingConvention* pConvention)
			: pHook(pOwner),
			  pPre(new CRegisters(pConvention->GetRegisters())),
			  pPost(new CRegisters(pConvention->GetRegisters())),
			  pReturnAddress(NULL)
		{
		}

		CHook* pHook;
		std::unique_ptr<CRegisters> pPre;
		std::unique_ptr<CRegisters> pPost;
		void* pReturnAddress;
	};

	thread_local std::vector<std::unique_ptr<X64Invocation> > s_Invocations;
	thread_local X64Invocation* s_pCurrentInvocation = NULL;
	thread_local bool s_bUsePreRegisters = true;

	size_t PageSize()
	{
		static const size_t pageSize = static_cast<size_t>(sysconf(_SC_PAGESIZE));
		return pageSize;
	}

	uintptr_t PageAlign(uintptr_t address)
	{
		return address & ~(PageSize() - 1);
	}

	void Protect(void* pAddress, size_t size, int protection)
	{
		uintptr_t first = PageAlign(reinterpret_cast<uintptr_t>(pAddress));
		uintptr_t last = PageAlign(
			reinterpret_cast<uintptr_t>(pAddress) + size - 1);
		if (mprotect(reinterpret_cast<void*>(first), last - first + PageSize(),
			protection) != 0)
		{
			throw std::runtime_error("Unable to change hook page protection.");
		}
	}

	void FlushInstructions(void* pAddress, size_t size)
	{
		char* pBegin = static_cast<char*>(pAddress);
		__builtin___clear_cache(pBegin, pBegin + size);
	}

	void WriteAbsoluteJump(unsigned char* pSource, const void* pDestination)
	{
		pSource[0] = 0xff;
		pSource[1] = 0x25;
		std::memset(pSource + 2, 0, 4);
		std::memcpy(pSource + 6, &pDestination, sizeof(pDestination));
	}

	void WriteEndbr64(unsigned char* pDestination)
	{
		static const unsigned char instruction[ENDBR64_SIZE] = {
			0xf3, 0x0f, 0x1e, 0xfa
		};
		std::memcpy(pDestination, instruction, sizeof(instruction));
	}

	bool FitsRelativeJump(const void* pSource, const void* pDestination)
	{
		intptr_t displacement = reinterpret_cast<const unsigned char*>(pDestination)
			- (reinterpret_cast<const unsigned char*>(pSource) + RELATIVE_JUMP_SIZE);
		return displacement >= INT32_MIN && displacement <= INT32_MAX;
	}

	void WriteRelativeJump(unsigned char* pSource, const void* pDestination)
	{
		intptr_t distance = reinterpret_cast<const unsigned char*>(pDestination)
			- (pSource + RELATIVE_JUMP_SIZE);
		if (distance < INT32_MIN || distance > INT32_MAX)
			throw std::runtime_error("Unable to encode a relative hook jump.");
		int32_t displacement = static_cast<int32_t>(distance);
		pSource[0] = 0xe9;
		std::memcpy(pSource + 1, &displacement, sizeof(displacement));
	}

	void* AllocateExecutable(size_t size)
	{
		void* pMemory = mmap(NULL, size, PROT_READ | PROT_WRITE | PROT_EXEC,
			MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (pMemory == MAP_FAILED)
			throw std::bad_alloc();
		return pMemory;
	}

	void* AllocateExecutableNear(void* pTarget, size_t size)
	{
#ifdef MAP_FIXED_NOREPLACE
		const uintptr_t target = PageAlign(reinterpret_cast<uintptr_t>(pTarget));
		const uintptr_t step = PageSize() * 16;
		const uintptr_t limit = static_cast<uintptr_t>(INT32_MAX);

		for (uintptr_t distance = step; distance < limit; distance += step)
		{
			uintptr_t candidates[2] = {
				target >= distance ? target - distance : 0,
				target <= UINTPTR_MAX - distance ? target + distance : 0
			};
			for (size_t index = 0; index < 2; ++index)
			{
				if (!candidates[index])
					continue;
				void* pMemory = mmap(
					reinterpret_cast<void*>(candidates[index]), size,
					PROT_READ | PROT_WRITE | PROT_EXEC,
					MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
				if (pMemory != MAP_FAILED && FitsRelativeJump(pTarget, pMemory))
					return pMemory;
				if (pMemory != MAP_FAILED)
					munmap(pMemory, size);
			}
		}
#endif
		throw std::runtime_error(
			"Unable to allocate an executable relay within relative-jump range.");
	}

	void SaveSnapshot(Assembler& a, int originalStackOffset)
	{
#define SAVE_GPR(name) a.mov(ptr(rsp, offsetof(X64Snapshot, name)), name)
		SAVE_GPR(rax); SAVE_GPR(rbx); SAVE_GPR(rcx); SAVE_GPR(rdx);
		SAVE_GPR(rsi); SAVE_GPR(rdi); SAVE_GPR(rbp);
		SAVE_GPR(r8); SAVE_GPR(r9); SAVE_GPR(r10); SAVE_GPR(r11);
		SAVE_GPR(r12); SAVE_GPR(r13); SAVE_GPR(r14); SAVE_GPR(r15);
#undef SAVE_GPR
		a.lea(r10, ptr(rsp, originalStackOffset));
		a.mov(ptr(rsp, offsetof(X64Snapshot, rsp)), r10);
		a.pushfq();
		a.pop(rax);
		a.mov(ptr(rsp, offsetof(X64Snapshot, rflags)), rax);

		const Xmm registers[] = {
			xmm0, xmm1, xmm2, xmm3, xmm4, xmm5, xmm6, xmm7,
			xmm8, xmm9, xmm10, xmm11, xmm12, xmm13, xmm14, xmm15
		};
		for (size_t index = 0; index < 16; ++index)
			a.movdqu(ptr(rsp, offsetof(X64Snapshot, xmm) + index * 16),
				registers[index]);
	}

	void RestoreSnapshot(Assembler& a)
	{
		const Xmm registers[] = {
			xmm0, xmm1, xmm2, xmm3, xmm4, xmm5, xmm6, xmm7,
			xmm8, xmm9, xmm10, xmm11, xmm12, xmm13, xmm14, xmm15
		};
		for (size_t index = 0; index < 16; ++index)
			a.movdqu(registers[index],
				ptr(rsp, offsetof(X64Snapshot, xmm) + index * 16));

#define RESTORE_GPR(name) a.mov(name, ptr(rsp, offsetof(X64Snapshot, name)))
		RESTORE_GPR(rbx); RESTORE_GPR(rcx); RESTORE_GPR(rdx);
		RESTORE_GPR(rsi); RESTORE_GPR(rdi); RESTORE_GPR(rbp);
		RESTORE_GPR(r8); RESTORE_GPR(r9); RESTORE_GPR(r10);
		RESTORE_GPR(r11); RESTORE_GPR(r12); RESTORE_GPR(r13);
		RESTORE_GPR(r14); RESTORE_GPR(r15);
		a.mov(rax, ptr(rsp, offsetof(X64Snapshot, rflags)));
		a.push(rax);
		a.popfq();
		RESTORE_GPR(rax);
#undef RESTORE_GPR
	}

	CRegister* RegisterFor(CRegisters* pRegisters, Register_t reg)
	{
		switch (reg)
		{
			case RAX: return pRegisters->m_rax;
			case RBX: return pRegisters->m_rbx;
			case RCX: return pRegisters->m_rcx;
			case RDX: return pRegisters->m_rdx;
			case RSI: return pRegisters->m_rsi;
			case RDI: return pRegisters->m_rdi;
			case RBP: return pRegisters->m_rbp;
			case RSP: return pRegisters->m_rsp;
			case R8: return pRegisters->m_r8;
			case R9: return pRegisters->m_r9;
			case R10: return pRegisters->m_r10;
			case R11: return pRegisters->m_r11;
			case R12: return pRegisters->m_r12;
			case R13: return pRegisters->m_r13;
			case R14: return pRegisters->m_r14;
			case R15: return pRegisters->m_r15;
			case XMM0: return pRegisters->m_xmm0;
			case XMM1: return pRegisters->m_xmm1;
			case XMM2: return pRegisters->m_xmm2;
			case XMM3: return pRegisters->m_xmm3;
			case XMM4: return pRegisters->m_xmm4;
			case XMM5: return pRegisters->m_xmm5;
			case XMM6: return pRegisters->m_xmm6;
			case XMM7: return pRegisters->m_xmm7;
			case XMM8: return pRegisters->m_xmm8;
			case XMM9: return pRegisters->m_xmm9;
			case XMM10: return pRegisters->m_xmm10;
			case XMM11: return pRegisters->m_xmm11;
			case XMM12: return pRegisters->m_xmm12;
			case XMM13: return pRegisters->m_xmm13;
			case XMM14: return pRegisters->m_xmm14;
			case XMM15: return pRegisters->m_xmm15;
			default: return NULL;
		}
	}
}

CHook::CHook(void* pFunc, ICallingConvention* pConvention)
	: m_pFunc(pFunc),
	  m_pCallingConvention(pConvention),
	  m_pBridge(NULL),
	  m_pTrampoline(NULL),
	  m_pRegistersPre(NULL),
	  m_pRegistersPost(NULL),
	  m_pNewRetAddr(NULL),
	  m_bUsePreRegisters(true),
	  m_iCopiedBytes(0),
	  m_iTrampolineSize(0),
	  m_pRelay(NULL),
	  m_iRelaySize(0),
	  m_bTargetPatched(false)
{
	if (!pFunc || !pConvention)
		throw std::invalid_argument("A hook requires a function and convention.");

	std::memset(m_CopiedBytes, 0, sizeof(m_CopiedBytes));
	unsigned char* pTarget = static_cast<unsigned char*>(pFunc);
	bool shortTerminal = false;

	while (m_iCopiedBytes < ABSOLUTE_JUMP_SIZE)
	{
		hde64s instruction;
		hde64_disasm(pTarget + m_iCopiedBytes, &instruction);
		if (!instruction.len || (instruction.flags & F_ERROR))
			throw std::invalid_argument("Unable to decode the target prologue.");
		if (instruction.flags & F_RELATIVE)
			throw std::invalid_argument(
				"Relative control flow in the target prologue is unsupported.");
		if ((instruction.flags & F_MODRM) && instruction.modrm_mod == 0 &&
			instruction.modrm_rm == 5 && !instruction.p_67)
		{
			throw std::invalid_argument(
				"RIP-relative addressing in the target prologue is unsupported.");
		}
		if (instruction.opcode == 0xc3 || instruction.opcode == 0xc2)
		{
			if (instruction.opcode == 0xc3 && m_iCopiedBytes == 4 &&
				instruction.len == 1)
			{
				m_iCopiedBytes += instruction.len;
				shortTerminal = true;
				break;
			}
			throw std::invalid_argument(
				"Terminating control flow appears before the detour boundary.");
		}
		m_iCopiedBytes += instruction.len;
		if (m_iCopiedBytes > MAX_PROLOGUE_SIZE)
			throw std::invalid_argument("The target prologue is too large.");
	}

	std::memcpy(m_CopiedBytes, pTarget, m_iCopiedBytes);

	if (shortTerminal)
	{
		m_iRelaySize = PageSize();
		m_pRelay = AllocateExecutableNear(pFunc, m_iRelaySize);
		m_pTrampoline = static_cast<unsigned char*>(m_pRelay) + 32;
		m_iTrampolineSize = ENDBR64_SIZE + m_iCopiedBytes;
		WriteEndbr64(static_cast<unsigned char*>(m_pTrampoline));
		std::memcpy(static_cast<unsigned char*>(m_pTrampoline) + ENDBR64_SIZE,
			m_CopiedBytes, m_iCopiedBytes);
	}
	else
	{
		m_iTrampolineSize = ENDBR64_SIZE + m_iCopiedBytes + ABSOLUTE_JUMP_SIZE;
		m_pTrampoline = AllocateExecutable(m_iTrampolineSize);
		WriteEndbr64(static_cast<unsigned char*>(m_pTrampoline));
		std::memcpy(static_cast<unsigned char*>(m_pTrampoline) + ENDBR64_SIZE,
			m_CopiedBytes, m_iCopiedBytes);
		WriteAbsoluteJump(static_cast<unsigned char*>(m_pTrampoline) +
			ENDBR64_SIZE + m_iCopiedBytes, pTarget + m_iCopiedBytes);
	}

	if (!CreatePostCallback() || !CreateBridge())
		throw std::runtime_error("Unable to create the AMD64 hook bridge.");

	Protect(pTarget, m_iCopiedBytes, PROT_READ | PROT_WRITE | PROT_EXEC);
	if (shortTerminal)
	{
		WriteAbsoluteJump(static_cast<unsigned char*>(m_pRelay), m_pBridge);
		WriteRelativeJump(pTarget, m_pRelay);
	}
	else
	{
		WriteAbsoluteJump(pTarget, m_pBridge);
		std::fill(pTarget + ABSOLUTE_JUMP_SIZE,
			pTarget + m_iCopiedBytes, static_cast<unsigned char>(0x90));
	}
	FlushInstructions(pTarget, m_iCopiedBytes);
	Protect(pTarget, m_iCopiedBytes, PROT_READ | PROT_EXEC);
	m_bTargetPatched = true;
	m_pCallingConvention->m_bHooked = true;
}

CHook::~CHook()
{
	if (m_bTargetPatched)
	{
		Protect(m_pFunc, m_iCopiedBytes, PROT_READ | PROT_WRITE | PROT_EXEC);
		std::memcpy(m_pFunc, m_CopiedBytes, m_iCopiedBytes);
		FlushInstructions(m_pFunc, m_iCopiedBytes);
		Protect(m_pFunc, m_iCopiedBytes, PROT_READ | PROT_EXEC);
	}
	if (m_pBridge)
		m_asmjit_rt.release(m_pBridge);
	if (m_pNewRetAddr)
		m_asmjit_rt.release(m_pNewRetAddr);
	if (m_pRelay)
		munmap(m_pRelay, m_iRelaySize);
	else if (m_pTrampoline)
		munmap(m_pTrampoline, m_iTrampolineSize);
	delete m_pCallingConvention;
}

void CHook::AddCallback(HookType_t type, HookHandlerFn* pCallback)
{
	if (pCallback && !IsCallbackRegistered(type, pCallback))
		m_hookHandler[type].push_back(pCallback);
}

void CHook::RemoveCallback(HookType_t type, HookHandlerFn* pCallback)
{
	if (IsCallbackRegistered(type, pCallback))
		m_hookHandler[type].remove(pCallback);
}

bool CHook::IsCallbackRegistered(HookType_t type, HookHandlerFn* pCallback)
{
	std::list<HookHandlerFn*>& callbacks = m_hookHandler[type];
	return std::find(callbacks.begin(), callbacks.end(), pCallback) !=
		callbacks.end();
}

CRegisters* CHook::GetRegisters()
{
	if (!s_pCurrentInvocation)
		return NULL;
	return s_bUsePreRegisters ? s_pCurrentInvocation->pPre.get() :
		s_pCurrentInvocation->pPost.get();
}

bool CHook::GetUsePreRegisters()
{
	return s_bUsePreRegisters;
}

void CHook::SetUsePreRegisters(bool value)
{
	s_bUsePreRegisters = value;
}

void* CHook::GetCurrentReturnAddress()
{
	return s_pCurrentInvocation ? s_pCurrentInvocation->pReturnAddress : NULL;
}

bool CHook::HookHandler(HookType_t type)
{
	s_bUsePreRegisters = type == HOOKTYPE_PRE;
	bool overrideResult = false;
	std::list<HookHandlerFn*> callbacks = m_hookHandler[type];
	for (std::list<HookHandlerFn*>::iterator it = callbacks.begin();
		it != callbacks.end(); ++it)
	{
		if (reinterpret_cast<HookHandlerFn>(*it)(type, this))
			overrideResult = true;
	}
	return overrideResult;
}

bool CHook::DispatchPre(CHook* pHook, void* pSnapshot, void* pStack)
{
	std::unique_ptr<X64Invocation> invocation(
		new X64Invocation(pHook, pHook->m_pCallingConvention));
	invocation->pReturnAddress = *static_cast<void**>(pStack);
	pHook->SnapshotToRegisters(pSnapshot, invocation->pPre.get(), false);

	X64Invocation* pPrevious = s_pCurrentInvocation;
	bool previousUsePre = s_bUsePreRegisters;
	s_Invocations.push_back(std::move(invocation));
	s_pCurrentInvocation = s_Invocations.back().get();
	bool overrideResult = pHook->HookHandler(HOOKTYPE_PRE);
	pHook->RegistersToSnapshot(s_pCurrentInvocation->pPre.get(), pSnapshot, false);
	s_pCurrentInvocation = pPrevious;
	s_bUsePreRegisters = previousUsePre;
	return overrideResult;
}

void* CHook::DispatchPost(CHook* pHook, void* pSnapshot, void* pStack)
{
	(void) pStack;
	if (s_Invocations.empty() || s_Invocations.back()->pHook != pHook)
		return NULL;

	X64Invocation* pPrevious = s_pCurrentInvocation;
	bool previousUsePre = s_bUsePreRegisters;
	X64Invocation* pInvocation = s_Invocations.back().get();
	pHook->CopyRegisters(pInvocation->pPre.get(), pInvocation->pPost.get());
	pHook->SnapshotToRegisters(pSnapshot, pInvocation->pPost.get(), true);
	s_pCurrentInvocation = pInvocation;
	pHook->HookHandler(HOOKTYPE_POST);
	pHook->RegistersToSnapshot(pInvocation->pPost.get(), pSnapshot, true);
	void* pReturnAddress = pInvocation->pReturnAddress;
	s_Invocations.pop_back();
	s_pCurrentInvocation = pPrevious;
	s_bUsePreRegisters = previousUsePre;
	return pReturnAddress;
}

void CHook::SnapshotToRegisters(
	void* pRawSnapshot, CRegisters* pRegisters, bool bPost)
{
	X64Snapshot* pSnapshot = static_cast<X64Snapshot*>(pRawSnapshot);
#define SNAPSHOT_GPR(reg, field) \
	do { if (pRegisters->reg) pRegisters->reg->SetValue<uint64_t>(pSnapshot->field); } while (0)
	SNAPSHOT_GPR(m_rax, rax); SNAPSHOT_GPR(m_rbx, rbx);
	SNAPSHOT_GPR(m_rcx, rcx); SNAPSHOT_GPR(m_rdx, rdx);
	SNAPSHOT_GPR(m_rsi, rsi); SNAPSHOT_GPR(m_rdi, rdi);
	SNAPSHOT_GPR(m_rbp, rbp); SNAPSHOT_GPR(m_r8, r8);
	SNAPSHOT_GPR(m_r9, r9); SNAPSHOT_GPR(m_r10, r10);
	SNAPSHOT_GPR(m_r11, r11); SNAPSHOT_GPR(m_r12, r12);
	SNAPSHOT_GPR(m_r13, r13); SNAPSHOT_GPR(m_r14, r14);
	SNAPSHOT_GPR(m_r15, r15);
#undef SNAPSHOT_GPR
	if (pRegisters->m_rsp && !bPost)
		pRegisters->m_rsp->SetValue<uint64_t>(pSnapshot->rsp);

	CRegister* xmmRegisters[] = {
		pRegisters->m_xmm0, pRegisters->m_xmm1,
		pRegisters->m_xmm2, pRegisters->m_xmm3,
		pRegisters->m_xmm4, pRegisters->m_xmm5,
		pRegisters->m_xmm6, pRegisters->m_xmm7,
		pRegisters->m_xmm8, pRegisters->m_xmm9,
		pRegisters->m_xmm10, pRegisters->m_xmm11,
		pRegisters->m_xmm12, pRegisters->m_xmm13,
		pRegisters->m_xmm14, pRegisters->m_xmm15
	};
	for (size_t index = 0; index < 16; ++index)
		if (xmmRegisters[index])
			std::memcpy(xmmRegisters[index]->m_pAddress,
				pSnapshot->xmm[index], 16);
}

void CHook::RegistersToSnapshot(
	CRegisters* pRegisters, void* pRawSnapshot, bool bPost)
{
	(void) bPost;
	X64Snapshot* pSnapshot = static_cast<X64Snapshot*>(pRawSnapshot);
#define REGISTERS_GPR(reg, field) \
	do { if (pRegisters->reg) pSnapshot->field = pRegisters->reg->GetValue<uint64_t>(); } while (0)
	REGISTERS_GPR(m_rax, rax); REGISTERS_GPR(m_rbx, rbx);
	REGISTERS_GPR(m_rcx, rcx); REGISTERS_GPR(m_rdx, rdx);
	REGISTERS_GPR(m_rsi, rsi); REGISTERS_GPR(m_rdi, rdi);
	REGISTERS_GPR(m_rbp, rbp); REGISTERS_GPR(m_r8, r8);
	REGISTERS_GPR(m_r9, r9); REGISTERS_GPR(m_r10, r10);
	REGISTERS_GPR(m_r11, r11); REGISTERS_GPR(m_r12, r12);
	REGISTERS_GPR(m_r13, r13); REGISTERS_GPR(m_r14, r14);
	REGISTERS_GPR(m_r15, r15);
#undef REGISTERS_GPR

	CRegister* xmmRegisters[] = {
		pRegisters->m_xmm0, pRegisters->m_xmm1,
		pRegisters->m_xmm2, pRegisters->m_xmm3,
		pRegisters->m_xmm4, pRegisters->m_xmm5,
		pRegisters->m_xmm6, pRegisters->m_xmm7,
		pRegisters->m_xmm8, pRegisters->m_xmm9,
		pRegisters->m_xmm10, pRegisters->m_xmm11,
		pRegisters->m_xmm12, pRegisters->m_xmm13,
		pRegisters->m_xmm14, pRegisters->m_xmm15
	};
	for (size_t index = 0; index < 16; ++index)
		if (xmmRegisters[index])
			std::memcpy(pSnapshot->xmm[index],
				xmmRegisters[index]->m_pAddress, 16);
}

void CHook::CopyRegisters(CRegisters* pSource, CRegisters* pDestination)
{
	std::list<Register_t> registers = m_pCallingConvention->GetRegisters();
	for (std::list<Register_t>::iterator it = registers.begin();
		it != registers.end(); ++it)
	{
		CRegister* pFrom = RegisterFor(pSource, *it);
		CRegister* pTo = RegisterFor(pDestination, *it);
		if (pFrom && pTo)
			std::memcpy(pTo->m_pAddress, pFrom->m_pAddress,
				static_cast<size_t>(pFrom->m_iSize));
	}
}

bool CHook::CreateBridge()
{
	CodeHolder code;
	code.init(m_asmjit_rt.environment(), m_asmjit_rt.cpuFeatures());
	Assembler a(&code);
	const int frameSize = static_cast<int>(sizeof(X64Snapshot) + 8);
	Label overrideOriginal = a.newLabel();

	a.endbr64();
	a.sub(rsp, frameSize);
	SaveSnapshot(a, frameSize);
	a.mov(rdi, imm(reinterpret_cast<uint64_t>(this)));
	a.mov(rsi, rsp);
	a.mov(rdx, ptr(rsp, offsetof(X64Snapshot, rsp)));
	a.mov(rax, imm(reinterpret_cast<uint64_t>(&CHook::DispatchPre)));
	a.call(rax);
	a.test(al, al);
	a.jnz(overrideOriginal);

	// Normal path: redirect the original return to the post bridge and tail
	// jump through the trampoline with the entry stack restored exactly.
	a.mov(r11, ptr(rsp, offsetof(X64Snapshot, rsp)));
	a.mov(r10, imm(reinterpret_cast<uint64_t>(m_pNewRetAddr)));
	a.mov(ptr(r11), r10);
	RestoreSnapshot(a);
	a.add(rsp, frameSize);
	a.mov(r10, imm(reinterpret_cast<uint64_t>(m_pTrampoline)));
	a.jmp(r10);

	// Override path: use the callback-provided return registers, then enter
	// the same post bridge without calling the original function.
	a.bind(overrideOriginal);
	a.mov(r11, ptr(rsp, offsetof(X64Snapshot, rsp)));
	a.mov(r10, imm(reinterpret_cast<uint64_t>(m_pNewRetAddr)));
	a.mov(ptr(r11), r10);
	RestoreSnapshot(a);
	a.add(rsp, frameSize);
	a.ret();

	return m_asmjit_rt.add(&m_pBridge, &code) == kErrorOk;
}

bool CHook::CreatePostCallback()
{
	CodeHolder code;
	code.init(m_asmjit_rt.environment(), m_asmjit_rt.cpuFeatures());
	Assembler a(&code);
	const int frameSize = static_cast<int>(sizeof(X64Snapshot));

	a.endbr64();
	a.sub(rsp, frameSize);
	SaveSnapshot(a, frameSize - static_cast<int>(sizeof(void*)));
	a.mov(rdi, imm(reinterpret_cast<uint64_t>(this)));
	a.mov(rsi, rsp);
	a.lea(rdx, ptr(rsp, frameSize));
	a.mov(rax, imm(reinterpret_cast<uint64_t>(&CHook::DispatchPost)));
	a.call(rax);
	a.mov(ptr(rsp, offsetof(X64Snapshot, dispatchReturn)), rax);
	a.mov(r11, ptr(rsp, offsetof(X64Snapshot, dispatchReturn)));
	a.mov(ptr(rsp, frameSize - static_cast<int>(sizeof(void*))), r11);
	RestoreSnapshot(a);
	a.add(rsp, frameSize - static_cast<int>(sizeof(void*)));
	a.ret();

	return m_asmjit_rt.add(&m_pNewRetAddr, &code) == kErrorOk;
}

#endif // defined(__linux__) && defined(__x86_64__)
