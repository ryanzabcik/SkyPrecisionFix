// Copyright (c) 2026 Ryan Zabcik
// SPDX-License-Identifier: MIT

#include "AddressLibrary.h"
#include "Hooks.h"
#include "Settings.h"
#include "SkyMath.h"
#include "SkyrimTypes.h"
#include "Trampoline.h"
#include "X64Decode.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

namespace
{
	int g_failures = 0;

	void Check(bool a_cond, const char* a_expr, int a_line)
	{
		if (!a_cond) {
			std::fprintf(stderr, "[FAIL] Line %d: %s\n", a_line, a_expr);
			++g_failures;
		}
	}

#define CHECK(expr) Check((expr), #expr, __LINE__)

	void TestSkyMathPrecisionAt521Days()
	{
		std::puts("Running TestSkyMathPrecisionAt521Days...");

		// Simulate 120 frames at 60 FPS (2.0 real seconds) at TimeScale = 20 on Day 521
		const float rawDays = 521.0f;
		float       gameHour = 21.5f;
		const float dtReal = 1.0f / 60.0f;
		const float timeScale = 20.0f;
		const float dHoursPerFrame = (dtReal * timeScale) / 3600.0f;

		int    vanillaStallFrames = 0;
		int    fixedStallFrames = 0;
		float  prevVanillaDays = rawDays + (gameHour / 24.0f);
		double prevExactDays = SkyMath::ComputeExactDaysPassed(prevVanillaDays, gameHour, rawDays);

		for (int frame = 0; frame < 120; ++frame) {
			gameHour += dHoursPerFrame;
			const float  vanillaDays = rawDays + (gameHour / 24.0f);
			const double exactDays = SkyMath::ComputeExactDaysPassed(vanillaDays, gameHour, rawDays);

			if (vanillaDays == prevVanillaDays) {
				++vanillaStallFrames;
			}
			if (exactDays <= prevExactDays) {
				++fixedStallFrames;
			}

			// Verify wrapped star phase matches exact astronomical phase modulo 1 revolution
			constexpr float kRotateDays = 1.002700f;
			const float     wrapped = SkyMath::ComputeWrappedStarDays(exactDays, kRotateDays, vanillaDays);
			CHECK(wrapped >= kRotateDays && wrapped < 2.0f * kRotateDays + 0.001f);

			const double exactPhase = std::fmod(exactDays / static_cast<double>(kRotateDays), 1.0);
			const double wrappedPhase = std::fmod(static_cast<double>(wrapped) / static_cast<double>(kRotateDays), 1.0);
			double       phaseDiff = std::abs(exactPhase - wrappedPhase);
			if (phaseDiff > 0.5) {
				phaseDiff = 1.0 - phaseDiff;
			}
			CHECK(phaseDiff < 1e-6);

			prevVanillaDays = vanillaDays;
			prevExactDays = exactDays;
		}

		// Vanilla 32-bit float at Day 521 MUST stall on >90% of 60-FPS frames (~112 of 120 frames),
		// whereas ComputeExactDaysPassed advances monotonically on EVERY single frame (0 stalls).
		std::printf("  Vanilla 32-bit stalled frames: %d / 120 | Fixed stalled frames: %d / 120\n",
			vanillaStallFrames, fixedStallFrames);
		CHECK(vanillaStallFrames > 100);
		CHECK(fixedStallFrames == 0);

		// Test midnight rollover continuity (521 23:59:59 -> 522 00:00:01)
		const float  hourBefore = 23.99972f;
		const float  daysBefore = 521.0f + (hourBefore / 24.0f);
		const double exactBefore = SkyMath::ComputeExactDaysPassed(daysBefore, hourBefore, 521.0f);

		const float  hourAfter = 0.00028f;
		const float  daysAfter = 522.0f + (hourAfter / 24.0f);
		const double exactAfter = SkyMath::ComputeExactDaysPassed(daysAfter, hourAfter, 522.0f);

		CHECK(exactAfter > exactBefore);
		CHECK(std::abs((exactAfter - exactBefore) - (0.00056 / 24.0)) < 1e-7);

		// Test console override fallback (GameDaysPassed set manually to 800.25 while rawDaysPassed remained 521)
		const double fallbackExact = SkyMath::ComputeExactDaysPassed(800.25f, 6.0f, 521.0f);
		CHECK(std::abs(fallbackExact - 800.25) < 1e-7);

		// Test 100,000 in-game days longevity
		const float  hugeRawDays = 100000.0f;
		const float  h1 = 22.0f;
		const float  h2 = 22.0f + dHoursPerFrame;
		const double d1 = SkyMath::ComputeExactDaysPassed(hugeRawDays + h1 / 24.0f, h1, hugeRawDays);
		const double d2 = SkyMath::ComputeExactDaysPassed(hugeRawDays + h2 / 24.0f, h2, hugeRawDays);
		CHECK(d2 > d1);
		CHECK(std::abs((d2 - d1) - ((static_cast<double>(h2) - static_cast<double>(h1)) / 24.0)) < 1e-10);
		CHECK(std::abs((d2 - d1) - (static_cast<double>(dHoursPerFrame) / 24.0)) < 1e-7);
	}

	void TestIniParsing()
	{
		std::puts("Running TestIniParsing...");

		// Test v2.0.2 po3_MoonMod.ini format
		PluginSettings s1;
		PluginSettings::ParsePo3MoonIniText(
			"[Masser]\nSpeed = 0.23958333333\nPhase Length in Days = 3\nDays Offset = 0.3125\n"
			"[Secunda]\nSpeed = 0.25\nDays Offset = 0.5\n",
			s1);
		CHECK(s1.hasPo3MoonIni);
		CHECK(std::abs(s1.masser.speed - 0.23958333333) < 1e-11);
		CHECK(std::abs(s1.masser.daysOffset - 0.3125) < 1e-9);
		CHECK(std::abs(s1.secunda.speed - 0.25) < 1e-9);
		CHECK(std::abs(s1.secunda.daysOffset - 0.5) < 1e-9);

		// Test v2.1.0+ po3_MoonMod.ini format
		PluginSettings s2;
		PluginSettings::ParsePo3MoonIniText(
			"[Masser]\nfSpeed = 0.21\nfDaysOffset = 0.125\n"
			"[Secunda]\nfSpeed = 0.2375\nfDaysOffset = 0.325\n",
			s2);
		CHECK(s2.hasPo3MoonIni);
		CHECK(std::abs(s2.masser.speed - 0.21) < 1e-9);
		CHECK(std::abs(s2.masser.daysOffset - 0.125) < 1e-9);
	}

	void TestAddressLibrary1597()
	{
		const std::filesystem::path binPath = "version-1-5-97-0.bin";
		if (!std::filesystem::exists(binPath)) {
			std::puts("Skipping TestAddressLibrary1597 (version-1-5-97-0.bin not in working directory)");
			return;
		}

		std::puts("Running TestAddressLibrary1597...");
		AddressLibrary lib;
		std::string    err;
		CHECK(lib.Load(binPath, &err));
		CHECK(lib.Size() == 778674);

		CHECK(lib.FindOffset(243012).value_or(0) == 0x15AB4D8);  // VTABLE_Stars
		CHECK(lib.FindOffset(25788).value_or(0) == 0x3B9CB0);    // Stars::Update
		CHECK(lib.FindOffset(25789).value_or(0) == 0x3BA0F0);    // Next function after Stars::Update
		CHECK(lib.FindOffset(25626).value_or(0) == 0x3ADF90);    // Moon::Update
		CHECK(lib.FindOffset(502601).value_or(0) == 0x1DD8230);  // fStarsRotateDays float value
		CHECK(lib.FindOffset(514287).has_value());               // Calendar singleton
	}

	void TestCalendarRedirectLiveExecution()
	{
		std::puts("Running TestCalendarRedirectLiveExecution...");

		// Allocate a single executable page holding both mock global pointer, trampoline pointer, and mock Stars::Update
		auto* page = static_cast<std::uint8_t*>(
			::VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
		CHECK(page != nullptr);
		if (!page) return;

		auto* realCalGlobalSlot = reinterpret_cast<RE::Calendar**>(page + 0x100);
		auto* trampCalGlobalSlot = reinterpret_cast<RE::Calendar**>(page + 0x108);
		auto* codeBuf = page + 0x200;

		RE::TESGlobal realDaysGlobal{};
		realDaysGlobal.value = 521.5f;
		RE::Calendar realCal{};
		realCal.gameDaysPassed = &realDaysGlobal;

		RE::TESGlobal fakeDaysGlobal{};
		fakeDaysGlobal.value = 1.25f;
		RE::Calendar fakeCal{};
		fakeCal.gameDaysPassed = &fakeDaysGlobal;

		*realCalGlobalSlot = &realCal;
		*trampCalGlobalSlot = &fakeCal;

		// Emit x64 function:
		//   48 8B 05 <disp32 to realCalGlobalSlot>   mov rax, qword ptr [rip + disp32]
		//   48 8B 40 28                              mov rax, qword ptr [rax + 28h]
		//   F3 0F 10 40 34                           movss xmm0, dword ptr [rax + 34h]
		//   C3                                       ret
		const auto codeAddr = reinterpret_cast<std::uintptr_t>(codeBuf);
		const auto realSlotAddr = reinterpret_cast<std::uintptr_t>(realCalGlobalSlot);
		const auto trampSlotAddr = reinterpret_cast<std::uintptr_t>(trampCalGlobalSlot);

		codeBuf[0] = 0x48;
		codeBuf[1] = 0x8B;
		codeBuf[2] = 0x05;
		const auto origDisp = static_cast<std::int32_t>(
			static_cast<std::intptr_t>(realSlotAddr) - static_cast<std::intptr_t>(codeAddr + 7));
		std::memcpy(codeBuf + 3, &origDisp, 4);
		const std::uint8_t tail[] = {
			0x48, 0x8B, 0x40, 0x28,
			0xF3, 0x0F, 0x10, 0x40, 0x34,
			0xC3, 0xCC, 0xCC
		};
		std::memcpy(codeBuf + 7, tail, sizeof(tail));

		using SimFn = float (*)();
		auto fn = reinterpret_cast<SimFn>(codeBuf);
		CHECK(fn() == 521.5f);

		const std::size_t count = Hooks::RedirectCalendarReadsInFunction(
			codeAddr, 32, realSlotAddr, trampSlotAddr);
		CHECK(count == 1);
		CHECK(fn() == 1.25f);
		CHECK(realDaysGlobal.value == 521.5f);  // Untouched!

		::VirtualFree(page, 0, MEM_RELEASE);
	}

	void TestPo3MoonModBinaryPatchAndLiveExecution()
	{
		const std::filesystem::path dllPath = "po3_MoonMod.dll";
		if (!std::filesystem::exists(dllPath)) {
			std::puts("Skipping TestPo3MoonModBinaryPatchAndLiveExecution (po3_MoonMod.dll not in working directory)");
			return;
		}

		std::puts("Running TestPo3MoonModBinaryPatchAndLiveExecution...");
		std::ifstream in(dllPath, std::ios::in | std::ios::binary | std::ios::ate);
		CHECK(in.is_open());
		const auto sz = static_cast<std::size_t>(in.tellg());
		in.seekg(0, std::ios::beg);
		std::vector<std::uint8_t> dllBytes(sz);
		CHECK(static_cast<bool>(in.read(reinterpret_cast<char*>(dllBytes.data()), static_cast<std::streamsize>(sz))));

		// Copy into an executable buffer so we can both patch the real po3_MoonMod.dll bytes and execute the patched block!
		const std::uintptr_t patchedAddr = Hooks::PatchPo3MoonModBuffer(dllBytes.data(), dllBytes.size());
		CHECK(patchedAddr != 0);
		if (!patchedAddr) return;

		const std::size_t patchedOffset = patchedAddr - reinterpret_cast<std::uintptr_t>(dllBytes.data());
		std::printf("  Matched & patched po3_MoonMod.dll at file offset 0x%zX\n", patchedOffset);
		CHECK(patchedOffset == 0xA15);

		// Build a live executable harness around those exact 30 patched bytes:
		// Input: rcx = RE::Calendar** (moved to rax before entering the 30-byte block, matching po3_MoonMod 0x1615).
		// Must preserve callee-saved xmm6 and return the new xmm6 value in xmm0!
		auto* execBuf = static_cast<std::uint8_t*>(
			::VirtualAlloc(nullptr, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
		CHECK(execBuf != nullptr);
		if (!execBuf) return;

		std::size_t p = 0;
		// sub rsp, 28h (align stack to 16 bytes + save xmm6 at [rsp+10h])
		const std::uint8_t prolog[] = {
			0x48, 0x83, 0xEC, 0x28,              // sub rsp, 28h
			0x66, 0x0F, 0x7F, 0x74, 0x24, 0x10,  // movdqa [rsp+10h], xmm6
			0x48, 0x8B, 0xC1                     // mov rax, rcx (rax = Calendar**, matching po3_MoonMod 0x1615!)
		};
		std::memcpy(execBuf + p, prolog, sizeof(prolog));
		p += sizeof(prolog);

		// Copy the exact 30 patched bytes from po3_MoonMod.dll!
		std::memcpy(execBuf + p, dllBytes.data() + patchedOffset, 30);
		p += 30;

		// Epilog: movapd xmm0, xmm6; restore xmm6; add rsp, 28h; ret
		const std::uint8_t epilog[] = {
			0x66, 0x0F, 0x28, 0xC6,              // movapd xmm0, xmm6
			0x66, 0x0F, 0x6F, 0x74, 0x24, 0x10,  // movdqa xmm6, [rsp+10h]
			0x48, 0x83, 0xC4, 0x28,              // add rsp, 28h
			0xC3                                 // ret
		};
		std::memcpy(execBuf + p, epilog, sizeof(epilog));
		p += sizeof(epilog);
		::FlushInstructionCache(::GetCurrentProcess(), execBuf, p);

		RE::TESGlobal hourGlob{};
		hourGlob.value = 18.3456f;
		RE::TESGlobal daysGlob{};
		daysGlob.value = 521.0f + (hourGlob.value / 24.0f);  // Quantized 32-bit float!

		RE::Calendar cal{};
		cal.gameHour = &hourGlob;
		cal.gameDaysPassed = &daysGlob;
		cal.rawDaysPassed = 521.0f;

		RE::Calendar* calPtr = &cal;

		using HarnessFn = double (*)(RE::Calendar**);
		auto harness = reinterpret_cast<HarnessFn>(execBuf);
		const double gotExactDays = harness(&calPtr);
		const double expectedExactDays = 521.0 + static_cast<double>(hourGlob.value) / 24.0;

		std::printf("  Live patched x64 execution result: %.12f (expected %.12f, quantized float was %.12f)\n",
			gotExactDays, expectedExactDays, static_cast<double>(daysGlob.value));

		CHECK(std::abs(gotExactDays - expectedExactDays) < 1e-12);
		CHECK(std::abs(gotExactDays - static_cast<double>(daysGlob.value)) > 1e-6);  // Proves higher precision than float!

		::VirtualFree(execBuf, 0, MEM_RELEASE);
	}
}

int main()
{
	TestSkyMathPrecisionAt521Days();
	TestIniParsing();
	TestAddressLibrary1597();
	TestCalendarRedirectLiveExecution();
	TestPo3MoonModBinaryPatchAndLiveExecution();

	if (g_failures == 0) {
		std::puts("\nAll SkyPrecisionFix tests PASSED.");
		return 0;
	}
	std::fprintf(stderr, "\n%d test assertion(s) FAILED.\n", g_failures);
	return 1;
}
