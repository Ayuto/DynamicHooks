#include <cassert>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <csignal>
#include <cstdlib>
#include <execinfo.h>
#include <stdexcept>
#include <ucontext.h>
#include <thread>
#include <vector>

#include "manager.h"
#include "conventions/x64GccSystemV.h"

static_assert(AL == 0, "legacy register ABI changed");
static_assert(EAX == 16, "legacy register ABI changed");
static_assert(XMM0 == 32, "legacy register ABI changed");
static_assert(ST7 == 53, "legacy register ABI changed");
static_assert(SPL == 54, "x64 registers must be appended");
static_assert(offsetof(CRegisters, m_spl) ==
	offsetof(CRegisters, m_st7) + sizeof(CRegister*),
	"x64 members must follow the complete legacy layout");

namespace
{
	int g_Pre = 0;
	int g_Post = 0;
	bool g_Override = false;
	std::atomic<int> g_RecursivePre(0);
	std::atomic<int> g_RecursivePost(0);
	std::atomic<int> g_ThreadPre(0);
	std::atomic<int> g_ThreadPost(0);

	void CrashHandler(int signal, siginfo_t* info, void* context)
	{
		ucontext_t* state = static_cast<ucontext_t*>(context);
		std::fprintf(stderr, "signal=%d address=%p rip=%p rsp=%p\n",
			signal, info->si_addr,
			reinterpret_cast<void*>(state->uc_mcontext.gregs[REG_RIP]),
			reinterpret_cast<void*>(state->uc_mcontext.gregs[REG_RSP]));
		void* frames[32];
		int count = backtrace(frames, 32);
		backtrace_symbols_fd(frames, count, 2);
		std::_Exit(128 + signal);
	}

	__attribute__((noinline, noclone, optimize("O0")))
	long IntegerTarget(long a, long b, long c, long d,
		long e, long f, long g, long h)
	{
		return a + b + c + d + e + f + g + h;
	}

	__attribute__((noinline, noclone, optimize("O0")))
	double FloatingTarget(double a, double b, double c, double d,
		double e, double f, double g, double h, double i)
	{
		return a + b + c + d + e + f + g + h + i;
	}

	__attribute__((noinline, noclone, optimize("O0")))
	long RecursiveTarget(long value)
	{
		return value <= 1 ? 1 : value * RecursiveTarget(value - 1);
	}

	__attribute__((noinline, noclone, optimize("O0")))
	long ThreadTarget(long value)
	{
		return value * 3 + 1;
	}

	extern "C" int UnsafeTarget(int value);
	asm(
		".text\n"
		".global UnsafeTarget\n"
		".type UnsafeTarget,@function\n"
		"UnsafeTarget:\n"
		"jmp 1f\n"
		"nop\n"
		"1: lea 1(%rdi), %eax\n"
		"ret\n"
		".size UnsafeTarget, .-UnsafeTarget\n");

	extern "C" int ShortTarget(int a, int b);
	asm(
		".text\n"
		".global ShortTarget\n"
		".type ShortTarget,@function\n"
		"ShortTarget:\n"
		"lea 7(%rdi,%rsi), %eax\n"
		"ret\n"
		".size ShortTarget, .-ShortTarget\n");

	bool IntegerPre(HookType_t, CHook* pHook)
	{
		++g_Pre;
		for (int index = 0; index < 8; ++index)
			assert(pHook->GetArgument<long>(index) == index + 1);
		if (g_Override)
		{
			pHook->SetReturnValue<long>(9001);
			return true;
		}
		pHook->SetArgument<long>(6, 70);
		return false;
	}

	bool IntegerPost(HookType_t, CHook* pHook)
	{
		++g_Post;
		long value = pHook->GetReturnValue<long>();
		pHook->SetReturnValue<long>(value + 100);
		return false;
	}

	bool FloatingPre(HookType_t, CHook* pHook)
	{
		++g_Pre;
		assert(std::fabs(pHook->GetArgument<double>(8) - 9.0) < 0.0001);
		pHook->SetArgument<double>(8, 90.0);
		return false;
	}

	bool FloatingPost(HookType_t, CHook* pHook)
	{
		++g_Post;
		assert(std::fabs(pHook->GetReturnValue<double>() - 126.0) < 0.0001);
		pHook->SetReturnValue<double>(321.5);
		return false;
	}

	bool ShortPre(HookType_t, CHook* pHook)
	{
		++g_Pre;
		assert(pHook->GetArgument<int>(0) == 3);
		assert(pHook->GetArgument<int>(1) == 4);
		return false;
	}

	bool ShortPost(HookType_t, CHook* pHook)
	{
		++g_Post;
		assert(pHook->GetReturnValue<int>() == 14);
		return false;
	}

	bool RecursivePre(HookType_t, CHook* pHook)
	{
		assert(pHook->GetArgument<long>(0) >= 1);
		++g_RecursivePre;
		return false;
	}

	bool RecursivePost(HookType_t, CHook* pHook)
	{
		assert(pHook->GetReturnValue<long>() >= 1);
		++g_RecursivePost;
		return false;
	}

	bool ThreadPre(HookType_t, CHook* pHook)
	{
		assert(pHook->GetArgument<long>(0) >= 0);
		++g_ThreadPre;
		return false;
	}

	bool ThreadPost(HookType_t, CHook* pHook)
	{
		assert(pHook->GetReturnValue<long>() >= 1);
		++g_ThreadPost;
		return false;
	}

	void Add(CHook* pHook, HookType_t type, HookHandlerFn callback)
	{
		pHook->AddCallback(type,
			reinterpret_cast<HookHandlerFn*>(reinterpret_cast<void*>(callback)));
	}
}

int main()
{
	struct sigaction action = {};
	action.sa_sigaction = &CrashHandler;
	action.sa_flags = SA_SIGINFO;
	sigaction(SIGSEGV, &action, NULL);
	sigaction(SIGILL, &action, NULL);
	sigaction(SIGBUS, &action, NULL);

	CHookManager* pManager = GetHookManager();

	std::vector<DataType_t> integers(8, DATA_TYPE_LONG);
	CHook* pIntegerHook = pManager->HookFunction(
		reinterpret_cast<void*>(&IntegerTarget),
		new x64GccSystemV(integers, DATA_TYPE_LONG));
	Add(pIntegerHook, HOOKTYPE_PRE, &IntegerPre);
	Add(pIntegerHook, HOOKTYPE_POST, &IntegerPost);
	assert(IntegerTarget(1, 2, 3, 4, 5, 6, 7, 8) == 199);
	assert(g_Pre == 1 && g_Post == 1);
	typedef long (*IntegerFn)(long, long, long, long, long, long, long, long);
	IntegerFn integerTrampoline = reinterpret_cast<IntegerFn>(
		pIntegerHook->m_pTrampoline);
	assert(integerTrampoline(1, 2, 3, 4, 5, 6, 7, 8) == 36);
	assert(g_Pre == 1 && g_Post == 1);
	g_Override = true;
	assert(IntegerTarget(1, 2, 3, 4, 5, 6, 7, 8) == 9101);
	assert(g_Pre == 2 && g_Post == 2);
	pManager->UnhookFunction(reinterpret_cast<void*>(&IntegerTarget));
	assert(IntegerTarget(1, 2, 3, 4, 5, 6, 7, 8) == 36);

	g_Pre = g_Post = 0;
	g_Override = false;
	std::vector<DataType_t> floats(9, DATA_TYPE_DOUBLE);
	CHook* pFloatingHook = pManager->HookFunction(
		reinterpret_cast<void*>(&FloatingTarget),
		new x64GccSystemV(floats, DATA_TYPE_DOUBLE));
	Add(pFloatingHook, HOOKTYPE_PRE, &FloatingPre);
	Add(pFloatingHook, HOOKTYPE_POST, &FloatingPost);
	assert(std::fabs(FloatingTarget(1, 2, 3, 4, 5, 6, 7, 8, 9) - 321.5) < 0.0001);
	assert(g_Pre == 1 && g_Post == 1);
	pManager->UnhookFunction(reinterpret_cast<void*>(&FloatingTarget));

	g_Pre = g_Post = 0;
	std::vector<DataType_t> shortArguments(2, DATA_TYPE_INT);
	CHook* pShortHook = pManager->HookFunction(
		reinterpret_cast<void*>(&ShortTarget),
		new x64GccSystemV(shortArguments, DATA_TYPE_INT));
	Add(pShortHook, HOOKTYPE_PRE, &ShortPre);
	Add(pShortHook, HOOKTYPE_POST, &ShortPost);
	assert(ShortTarget(3, 4) == 14);
	assert(g_Pre == 1 && g_Post == 1);
	pManager->UnhookFunction(reinterpret_cast<void*>(&ShortTarget));
	assert(ShortTarget(3, 4) == 14);

	// Same-hook recursion must keep each invocation's registers and return
	// address isolated.
	std::vector<DataType_t> oneLong(1, DATA_TYPE_LONG);
	CHook* pRecursiveHook = pManager->HookFunction(
		reinterpret_cast<void*>(&RecursiveTarget),
		new x64GccSystemV(oneLong, DATA_TYPE_LONG));
	Add(pRecursiveHook, HOOKTYPE_PRE, &RecursivePre);
	Add(pRecursiveHook, HOOKTYPE_POST, &RecursivePost);
	assert(RecursiveTarget(6) == 720);
	assert(g_RecursivePre == 6 && g_RecursivePost == 6);
	pManager->UnhookFunction(reinterpret_cast<void*>(&RecursiveTarget));

	// Concurrent calls exercise the thread-local invocation stack.
	CHook* pThreadHook = pManager->HookFunction(
		reinterpret_cast<void*>(&ThreadTarget),
		new x64GccSystemV(oneLong, DATA_TYPE_LONG));
	Add(pThreadHook, HOOKTYPE_PRE, &ThreadPre);
	Add(pThreadHook, HOOKTYPE_POST, &ThreadPost);
	std::vector<std::thread> threads;
	for (int thread = 0; thread < 4; ++thread)
	{
		threads.push_back(std::thread([thread]() {
			for (int iteration = 0; iteration < 500; ++iteration)
			{
				long value = thread * 500 + iteration;
				assert(ThreadTarget(value) == value * 3 + 1);
			}
		}));
	}
	for (size_t index = 0; index < threads.size(); ++index)
		threads[index].join();
	assert(g_ThreadPre == 2000 && g_ThreadPost == 2000);
	pManager->UnhookFunction(reinterpret_cast<void*>(&ThreadTarget));

	// Repeated installation/removal catches stale patches and executable-map
	// lifetime errors.
	for (int cycle = 0; cycle < 100; ++cycle)
	{
		CHook* pCycleHook = pManager->HookFunction(
			reinterpret_cast<void*>(&ShortTarget),
			new x64GccSystemV(shortArguments, DATA_TYPE_INT));
		Add(pCycleHook, HOOKTYPE_PRE, &ShortPre);
		Add(pCycleHook, HOOKTYPE_POST, &ShortPost);
		assert(ShortTarget(3, 4) == 14);
		pManager->UnhookFunction(reinterpret_cast<void*>(&ShortTarget));
	}

	// Unsafe relative control flow must be rejected without touching the
	// function or retaining its convention.
	bool rejected = false;
	try
	{
		std::vector<DataType_t> oneInt(1, DATA_TYPE_INT);
		pManager->HookFunction(
			reinterpret_cast<void*>(&UnsafeTarget),
			new x64GccSystemV(oneInt, DATA_TYPE_INT));
	}
	catch (const std::invalid_argument&)
	{
		rejected = true;
	}
	assert(rejected);
	assert(UnsafeTarget(3) == 4);

	std::puts("DynamicHooks Linux x86-64 System V tests passed.");
	return 0;
}
