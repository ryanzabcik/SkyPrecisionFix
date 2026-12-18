// Copyright (c) 2026 Ryan Zabcik
// SPDX-License-Identifier: MIT

#include "Hooks.h"

#include "Logger.h"
#include "Settings.h"
#include "SkyMath.h"
#include "Trampoline.h"
#include "X64Decode.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <cctype>
#include <cstring>
#include <string_view>

namespace Hooks
{
	namespace
	{
		struct RuntimeIds
		{
			std::uint64_t vtableStars;
			std::uint64_t starsUpdate;
			std::uint64_t afterStarsUpdate;
			std::uint64_t moonUpdate;
			std::uint64_t calendarSingleton;
			std::uint64_t fStarsRotateDaysVal;
			std::uintptr_t po3MoonHookOffset;  // po3_MoonMod's write_jmp<6> site inside Moon::Update
		};

		// Skyrim SE 1.5.97 Address Library IDs (verified against version-1-5-97-0.bin & SkyrimSE.exe)
		constexpr RuntimeIds kIdsSE{ 243012, 25788, 25789, 25626, 514287, 502601, 0x121 };

		// Skyrim AE 1.6.x Address Library IDs (verified against versionlib-1-6-1179-0.bin & GOG SkyrimSE.exe 1.6.1179;
		// see tools/ae_analysis.py). Note AE ID 25626 is an unrelated function (TESTopicInfo), so SE IDs must never be
		// reused on AE.
		constexpr RuntimeIds kIdsAE{ 196521, 26342, 26343, 26169, 400447, 370220, 0x146 };

		const RuntimeIds* g_ids{ &kIdsSE };

		using StarsUpdateFn = void (*)(RE::Stars*, RE::Sky*, float);

		RE::Calendar**  g_realCalendarSingleton{ nullptr };
		RE::Calendar**  g_trampStarsCalendarPtr{ nullptr };
		const float*    g_fStarsRotateDaysPtr{ nullptr };
		StarsUpdateFn   g_origStarsUpdate{ nullptr };

		RE::Calendar    g_fakeStarsCalendar{};
		RE::TESGlobal   g_fakeStarsDaysGlobal{};
		bool            g_starsCalendarRedirected{ false };
		bool            g_loggedFirstStarsFrame{ false };
		bool            g_starsUpdatesWorldInternally{ false };

		bool ContainsCaseInsensitive(const char* a_haystack, std::string_view a_needle) noexcept
		{
			if (!a_haystack || a_needle.empty()) {
				return false;
			}
			const std::string_view hay(a_haystack);
			if (hay.size() < a_needle.size()) {
				return false;
			}
			for (std::size_t i = 0; i + a_needle.size() <= hay.size(); ++i) {
				bool match = true;
				for (std::size_t j = 0; j < a_needle.size(); ++j) {
					if (std::tolower(static_cast<unsigned char>(hay[i + j])) !=
						std::tolower(static_cast<unsigned char>(a_needle[j]))) {
						match = false;
						break;
					}
				}
				if (match) {
					return true;
				}
			}
			return false;
		}

		// Fallback high-precision moon angle setter if po3_MoonMod.dll is recompiled with a different layout
		float SetMoonAngle_Fallback(RE::Moon* a_moon) noexcept
		{
			const auto& settings = GetSettings();
			const bool  isMasser = a_moon && ContainsCaseInsensitive(a_moon->stateTextures[0].data, "Masser");
			const auto& cfg = isMasser ? settings.masser : settings.secunda;

			const RE::Calendar* cal = g_realCalendarSingleton ? *g_realCalendarSingleton : nullptr;
			const double        exactDays = GetExactDaysPassedForHook(cal);
			const float         angle = SkyMath::ComputeMoonOrbitAngleDegrees(exactDays, cfg.speed, cfg.daysOffset);

			if (a_moon) {
				a_moon->unkCC = angle;
			}
			return angle;
		}

		void Stars_Update_Hook(RE::Stars* a_stars, RE::Sky* a_sky, float a_arg2)
		{
			RE::Calendar* realCal = g_realCalendarSingleton ? *g_realCalendarSingleton : nullptr;
			if (!g_starsCalendarRedirected || !g_trampStarsCalendarPtr || !realCal ||
				!realCal->gameDaysPassed || !realCal->gameHour || !a_stars) {
				if (g_trampStarsCalendarPtr) {
					*g_trampStarsCalendarPtr = realCal;
				}
				g_origStarsUpdate(a_stars, a_sky, a_arg2);
				return;
			}

			const float  rawGameDays = realCal->gameDaysPassed->value;
			const float  rawGameHour = realCal->gameHour->value;
			const float  rawIntDays = realCal->rawDaysPassed;
			const float  rotateDays = g_fStarsRotateDaysPtr ? *g_fStarsRotateDaysPtr : 1.002700f;

			const double exactDays = SkyMath::ComputeExactDaysPassed(rawGameDays, rawGameHour, rawIntDays);
			const float  wrappedDays = SkyMath::ComputeWrappedStarDays(exactDays, rotateDays, rawGameDays);

			// Build private Calendar + TESGlobal snapshot so realCal->gameDaysPassed->value is NEVER mutated
			g_fakeStarsDaysGlobal = *realCal->gameDaysPassed;
			g_fakeStarsDaysGlobal.value = wrappedDays;

			g_fakeStarsCalendar = *realCal;
			g_fakeStarsCalendar.gameDaysPassed = &g_fakeStarsDaysGlobal;

			// Pass 1: Execute vanilla Stars::Update with Day-1 high-precision wrapped sidereal time
			*g_trampStarsCalendarPtr = &g_fakeStarsCalendar;
			g_origStarsUpdate(a_stars, a_sky, a_arg2);
			*g_trampStarsCalendarPtr = realCal;

			if (!a_stars->stars) {
				return;
			}

			const RE::NiMatrix3 smoothStarsLocalRot = a_stars->stars->local.rotate;
			const RE::NiMatrix3 smoothStarsWorldRot = a_stars->stars->world.rotate;
			const bool          hasDistinctRoot = (a_stars->root != nullptr && a_stars->root != a_stars->stars);
			const RE::NiMatrix3 smoothRootLocalRot = hasDistinctRoot ? a_stars->root->local.rotate : RE::NiMatrix3{};

			// Pass 2: Execute vanilla Stars::Update with real Calendar to guarantee 100% vanilla alpha/fade/flags,
			// then restore the smooth sidereal rotation matrix from Pass 1.
			g_origStarsUpdate(a_stars, a_sky, a_arg2);

			if (a_stars->stars->world.rotate != smoothStarsWorldRot) {
				g_starsUpdatesWorldInternally = true;
			}

			a_stars->stars->local.rotate = smoothStarsLocalRot;
			if (hasDistinctRoot) {
				a_stars->root->local.rotate = smoothRootLocalRot;
			}

			if (g_starsUpdatesWorldInternally) {
				RE::NiUpdateData updateData{ 0.0f, 0 };
				if (hasDistinctRoot) {
					a_stars->root->UpdateTransformAndBounds(updateData);
				} else {
					a_stars->stars->UpdateTransformAndBounds(updateData);
				}
			}

			if (!g_loggedFirstStarsFrame && GetSettings().verboseLogging) {
				g_loggedFirstStarsFrame = true;
				Log::Info(
					"First Stars::Update frame: GameDaysPassed={:.6f}, GameHour={:.6f}, rawDaysPassed={:.1f} -> "
					"exactDays={:.9f}, fStarsRotateDays={:.6f}, wrappedDays={:.7f}, internalWorldUpdate={}",
					rawGameDays, rawGameHour, rawIntDays,
					exactDays, rotateDays, wrappedDays, g_starsUpdatesWorldInternally);
			}
		}

		// If Stars::Update calls a small helper via E8 <rel32> that reads g_calendar, clone that leaf helper
		// into the trampoline with g_calendar repointed to g_trampStarsCalendarPtr and patch only Stars::Update's callsite.
		bool RedirectHelperCallsInStarsUpdate(
			std::uintptr_t a_funcAddr,
			std::size_t    a_funcSize,
			std::uintptr_t a_realCalendarPtrAddr,
			std::uintptr_t a_trampCalendarPtrAddr)
		{
			auto&       tramp = GetTrampoline();
			const auto* code = reinterpret_cast<const std::uint8_t*>(a_funcAddr);
			std::size_t patchedCalls = 0;

			std::size_t off = 0;
			while (off < a_funcSize) {
				const auto inst = X64Decode::DecodeOne(code + off, a_funcSize - off, a_funcAddr + off);
				if (inst.length == 0) {
					break;
				}

				if (inst.isRelCall && inst.branchTarget != 0) {
					// Inspect up to 0x60 bytes of callee for a RIP-relative read of g_calendar
					const auto* callee = reinterpret_cast<const std::uint8_t*>(inst.branchTarget);
					constexpr std::size_t kMaxCalleeBytes = 0x60;
					std::size_t calleeLen = 0;
					bool        touchesCalendar = false;
					bool        canClone = true;

					while (calleeLen < kMaxCalleeBytes) {
						const auto sub = X64Decode::DecodeOne(
							callee + calleeLen, kMaxCalleeBytes - calleeLen, inst.branchTarget + calleeLen);
						if (sub.length == 0) {
							canClone = false;
							break;
						}
						if (sub.hasRipDisp32 && sub.ripTarget == a_realCalendarPtrAddr) {
							touchesCalendar = true;
						}
						// Reject cloning if callee contains short/near relative jumps or calls we don't relocate
						if (sub.isRelCall || sub.isRelJmp ||
							(callee[calleeLen] >= 0x70 && callee[calleeLen] <= 0x7F) ||
							(sub.length >= 2 && callee[calleeLen] == 0x0F &&
							 callee[calleeLen + 1] >= 0x80 && callee[calleeLen + 1] <= 0x8F)) {
							// Allow simple je/jne inside leaf getter as long as jump stays within [0, kMaxCalleeBytes)
							if (callee[calleeLen] >= 0x70 && callee[calleeLen] <= 0x7F) {
								const auto rel8 = static_cast<std::int8_t>(callee[calleeLen + 1]);
								const auto dest = static_cast<std::intptr_t>(calleeLen + 2) + rel8;
								if (dest < 0 || dest >= static_cast<std::intptr_t>(kMaxCalleeBytes)) {
									canClone = false;
									break;
								}
							} else {
								canClone = false;
								break;
							}
						}
						calleeLen += sub.length;
						if (sub.isRet) {
							break;
						}
					}

					if (touchesCalendar && canClone && calleeLen > 0) {
						auto* cloned = static_cast<std::uint8_t*>(tramp.Allocate(calleeLen, 16));
						if (cloned) {
							std::memcpy(cloned, callee, calleeLen);
							const auto cloneBase = reinterpret_cast<std::uintptr_t>(cloned);

							// Relocate all RIP-relative displacements in cloned leaf function
							std::size_t cOff = 0;
							bool        relocOk = true;
							while (cOff < calleeLen) {
								const auto origSub = X64Decode::DecodeOne(
									callee + cOff, calleeLen - cOff, inst.branchTarget + cOff);
								if (origSub.length == 0) {
									relocOk = false;
									break;
								}
								if (origSub.hasRipDisp32) {
									const std::uintptr_t desiredTarget =
										(origSub.ripTarget == a_realCalendarPtrAddr)
											? a_trampCalendarPtrAddr
											: origSub.ripTarget;
									const std::uintptr_t cloneNextRip = cloneBase + cOff + origSub.length;
									if (!Trampoline::IsWithinRel32(cloneNextRip, desiredTarget)) {
										relocOk = false;
										break;
									}
									const auto newDisp = static_cast<std::int32_t>(
										static_cast<std::intptr_t>(desiredTarget) -
										static_cast<std::intptr_t>(cloneNextRip));
									std::memcpy(cloned + cOff + origSub.dispOffset, &newDisp, sizeof(newDisp));
								}
								cOff += origSub.length;
							}

							if (relocOk) {
								const auto callSite = a_funcAddr + off;
								const auto newRel = static_cast<std::int32_t>(
									static_cast<std::intptr_t>(cloneBase) -
									static_cast<std::intptr_t>(callSite + 5));
								if (Trampoline::IsWithinRel32(callSite + 5, cloneBase) &&
									Trampoline::SafeWriteValue(callSite + 1, newRel)) {
									++patchedCalls;
									Log::Info(
										"Stars::Update: redirected Calendar helper call at +0x{:X} -> cloned stub 0x{:X}",
										off, cloneBase);
								}
							}
						}
					}
				}

				off += inst.length;
			}

			return patchedCalls > 0;
		}

		bool InstallStarsFix(const AddressLibrary& a_addrLib, std::uintptr_t a_exeBase)
		{
			const auto vtableStarsAddr = a_addrLib.ResolveAddress(a_exeBase, g_ids->vtableStars);
			const auto starsUpdateAddr = a_addrLib.ResolveAddress(a_exeBase, g_ids->starsUpdate);
			const auto afterStarsAddr = a_addrLib.ResolveAddress(a_exeBase, g_ids->afterStarsUpdate);
			const auto calendarSingAddr = a_addrLib.ResolveAddress(a_exeBase, g_ids->calendarSingleton);
			const auto rotateDaysValAddr = a_addrLib.ResolveAddress(a_exeBase, g_ids->fStarsRotateDaysVal);

			if (!vtableStarsAddr || !starsUpdateAddr || !afterStarsAddr || !calendarSingAddr || !rotateDaysValAddr) {
				Log::Error("StarsFix: failed to resolve one or more Address Library IDs");
				return false;
			}

			const std::size_t starsUpdateSize = (afterStarsAddr > starsUpdateAddr && (afterStarsAddr - starsUpdateAddr) <= 0x1000)
			                                        ? (afterStarsAddr - starsUpdateAddr)
			                                        : 0x440;

			g_realCalendarSingleton = reinterpret_cast<RE::Calendar**>(calendarSingAddr);
			g_fStarsRotateDaysPtr = reinterpret_cast<const float*>(rotateDaysValAddr);

			auto& tramp = GetTrampoline();
			g_trampStarsCalendarPtr = tramp.Allocate<RE::Calendar*>();
			if (!g_trampStarsCalendarPtr) {
				Log::Error("StarsFix: failed to allocate near-module Calendar pointer in trampoline");
				return false;
			}
			*g_trampStarsCalendarPtr = *g_realCalendarSingleton;

			// Hook VTABLE_Stars[3] (Stars::Update) first so g_trampStarsCalendarPtr is always managed on entry
			auto* vtable = reinterpret_cast<std::uintptr_t*>(vtableStarsAddr);
			g_origStarsUpdate = reinterpret_cast<StarsUpdateFn>(vtable[3]);
			const auto hookAddr = reinterpret_cast<std::uintptr_t>(&Stars_Update_Hook);
			if (!Trampoline::SafeWriteValue(reinterpret_cast<std::uintptr_t>(&vtable[3]), hookAddr)) {
				Log::Error("StarsFix: failed to hook VTABLE_Stars[3]");
				return false;
			}

			// Redirect Stars::Update's own Calendar pointer read(s) to g_trampStarsCalendarPtr
			const auto trampCalPtrAddr = reinterpret_cast<std::uintptr_t>(g_trampStarsCalendarPtr);
			const std::size_t directCount = RedirectCalendarReadsInFunction(
				starsUpdateAddr, starsUpdateSize, calendarSingAddr, trampCalPtrAddr);

			if (directCount > 0) {
				g_starsCalendarRedirected = true;
				Log::Info(
					"StarsFix: hooked VTABLE_Stars[3] (0x{:X}) and redirected {} direct Calendar read(s) in Stars::Update (0x{:X}, size 0x{:X})",
					vtableStarsAddr, directCount, starsUpdateAddr, starsUpdateSize);
				return true;
			}

			if (RedirectHelperCallsInStarsUpdate(starsUpdateAddr, starsUpdateSize, calendarSingAddr, trampCalPtrAddr)) {
				g_starsCalendarRedirected = true;
				Log::Info("StarsFix: hooked VTABLE_Stars[3] and redirected Calendar helper call(s) in Stars::Update");
				return true;
			}

			Log::Warn("StarsFix: no Calendar reference found inside Stars::Update (0x{:X}..+0x{:X}); running pass-through",
				starsUpdateAddr, starsUpdateSize);
			return false;
		}

		bool TryPatchPo3XbyakStubFallback(const AddressLibrary& a_addrLib, std::uintptr_t a_exeBase)
		{
			const auto moonUpdateAddr = a_addrLib.ResolveAddress(a_exeBase, g_ids->moonUpdate);
			if (!moonUpdateAddr) {
				return false;
			}

			// po3_MoonMod hooks Moon::Update + 0x121 (1.5.97) / + 0x146 (AE) via trampoline.write_jmp<6> (FF 25 <disp32>)
			const std::uintptr_t hookSite = moonUpdateAddr + g_ids->po3MoonHookOffset;
			const auto*          siteBytes = reinterpret_cast<const std::uint8_t*>(hookSite);
			if (siteBytes[0] != 0xFF || siteBytes[1] != 0x25) {
				return false;
			}

			const auto jmpInst = X64Decode::DecodeOne(siteBytes, 6, hookSite);
			if (!jmpInst.hasRipDisp32 || !jmpInst.ripTarget) {
				return false;
			}

			const std::uintptr_t stubAddr = *reinterpret_cast<const std::uintptr_t*>(jmpInst.ripTarget);
			if (!stubAddr) {
				return false;
			}

			const auto* stub = reinterpret_cast<const std::uint8_t*>(stubAddr);
			// Verify po3_MoonMod Xbyak Patch prologue:
			// 48 8B CF        mov rcx, rdi
			// 48 83 EC 20     sub rsp, 0x20
			// FF 15 <disp32>  call qword ptr [rip + funcLabel]
			if (stub[0] != 0x48 || stub[1] != 0x8B || stub[2] != 0xCF ||
				stub[3] != 0x48 || stub[4] != 0x83 || stub[5] != 0xEC || stub[6] != 0x20 ||
				stub[7] != 0xFF || stub[8] != 0x15) {
				return false;
			}

			const auto callInst = X64Decode::DecodeOne(stub + 7, 6, stubAddr + 7);
			if (!callInst.hasRipDisp32 || !callInst.ripTarget) {
				return false;
			}

			const auto newFn = reinterpret_cast<std::uintptr_t>(&SetMoonAngle_Fallback);
			if (!Trampoline::SafeWriteValue(callInst.ripTarget, newFn)) {
				return false;
			}

			Log::Info(
				"MoonsFix: redirected po3_MoonMod Xbyak stub funcLabel (0x{:X}) -> high-precision SetMoonAngle_Fallback "
				"(Masser speed={:.8f} offset={:.4f}, Secunda speed={:.8f} offset={:.4f})",
				callInst.ripTarget,
				GetSettings().masser.speed, GetSettings().masser.daysOffset,
				GetSettings().secunda.speed, GetSettings().secunda.daysOffset);
			return true;
		}

		bool InstallMoonsFix(const AddressLibrary& a_addrLib, std::uintptr_t a_exeBase)
		{
			HMODULE po3Mod = ::GetModuleHandleW(L"po3_MoonMod.dll");
			if (!po3Mod) {
				Log::Info("MoonsFix: po3_MoonMod.dll is not loaded; skipping po3_MoonMod precision patch");
				return true;
			}

			const auto modBase = reinterpret_cast<std::uintptr_t>(po3Mod);
			const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(modBase);
			if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
				return false;
			}
			const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(modBase + dos->e_lfanew);
			if (nt->Signature != IMAGE_NT_SIGNATURE) {
				return false;
			}

			const auto* sec = IMAGE_FIRST_SECTION(nt);
			for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
				if ((sec->Characteristics & IMAGE_SCN_CNT_CODE) != 0 ||
					std::memcmp(sec->Name, ".text", 5) == 0) {
					auto*       secPtr = reinterpret_cast<std::uint8_t*>(modBase + sec->VirtualAddress);
					const auto  secSize = static_cast<std::size_t>(sec->Misc.VirtualSize);
					const auto  patchedAt = PatchPo3MoonModBuffer(secPtr, secSize, &GetExactDaysPassedForHook);
					if (patchedAt != 0) {
						Log::Info(
							"MoonsFix: patched po3_MoonMod.dll set_moon_angle at 0x{:X} (RVA +0x{:X}) to use 64-bit double exact elapsed days",
							patchedAt, patchedAt - modBase);
						return true;
					}
				}
			}

			if (TryPatchPo3XbyakStubFallback(a_addrLib, a_exeBase)) {
				return true;
			}

			Log::Warn("MoonsFix: po3_MoonMod.dll loaded at 0x{:X}, but neither inline pattern nor Xbyak stub matched", modBase);
			return false;
		}
	}

	double GetExactDaysPassedForHook(const RE::Calendar* a_calendar) noexcept
	{
		if (!a_calendar || !a_calendar->gameDaysPassed) {
			return 1.0;
		}
		const float gameDays = a_calendar->gameDaysPassed->value;
		const float gameHour = a_calendar->gameHour ? a_calendar->gameHour->value : std::numeric_limits<float>::quiet_NaN();
		return SkyMath::ComputeExactDaysPassed(gameDays, gameHour, a_calendar->rawDaysPassed);
	}

	std::uintptr_t PatchPo3MoonModBuffer(
		std::uint8_t* a_buf,
		std::size_t   a_size,
		ExactDaysFn   a_fn) noexcept
	{
		if (!a_buf || a_size < 30 || !a_fn) {
			return 0;
		}

		// Exact 30-byte block in po3_MoonMod.dll Hooks::Position::set_moon_angle:
		//   +00: 48 8B 08                    mov     rcx, qword ptr [rax]      ; Calendar*
		//   +03: 48 8B 41 28                 mov     rax, qword ptr [rcx+28h]  ; gameDaysPassed
		//   +07: 48 85 C0                    test    rax, rax
		//   +0A: 74 07                       je      +7
		//   +0C: F3 0F 10 40 34              movss   xmm0, dword ptr [rax+34h] ; 32-bit float value
		//   +11: EB 08                       jmp     +8
		//   +13: F3 0F 10 05 ?? ?? ?? ??     movss   xmm0, dword ptr [rip+...] ; 1.0f fallback
		//   +1B: 0F 5A F0                    cvtps2pd xmm6, xmm0               ; float -> double
		constexpr std::uint8_t kPrefix[23] = {
			0x48, 0x8B, 0x08,
			0x48, 0x8B, 0x41, 0x28,
			0x48, 0x85, 0xC0,
			0x74, 0x07,
			0xF3, 0x0F, 0x10, 0x40, 0x34,
			0xEB, 0x08,
			0xF3, 0x0F, 0x10, 0x05
		};
		constexpr std::uint8_t kSuffix[3] = { 0x0F, 0x5A, 0xF0 };

		for (std::size_t i = 0; i + 30 <= a_size; ++i) {
			if (std::memcmp(a_buf + i, kPrefix, sizeof(kPrefix)) == 0 &&
				std::memcmp(a_buf + i + 27, kSuffix, sizeof(kSuffix)) == 0) {
				// Build 30-byte Win64 ABI-compliant replacement:
				//   48 8B 08                       mov    rcx, qword ptr [rax]
				//   48 B8 <imm64>                  mov    rax, a_fn
				//   48 83 EC 20                    sub    rsp, 20h
				//   FF D0                          call   rax
				//   48 83 C4 20                    add    rsp, 20h
				//   66 0F 28 F0                    movapd xmm6, xmm0
				//   0F 1F 00                       nop    dword ptr [rax]
				std::uint8_t patch[30]{};
				patch[0] = 0x48;
				patch[1] = 0x8B;
				patch[2] = 0x08;
				patch[3] = 0x48;
				patch[4] = 0xB8;
				const auto fnAddr = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(a_fn));
				std::memcpy(patch + 5, &fnAddr, sizeof(fnAddr));
				patch[13] = 0x48;
				patch[14] = 0x83;
				patch[15] = 0xEC;
				patch[16] = 0x20;
				patch[17] = 0xFF;
				patch[18] = 0xD0;
				patch[19] = 0x48;
				patch[20] = 0x83;
				patch[21] = 0xC4;
				patch[22] = 0x20;
				patch[23] = 0x66;
				patch[24] = 0x0F;
				patch[25] = 0x28;
				patch[26] = 0xF0;
				patch[27] = 0x0F;
				patch[28] = 0x1F;
				patch[29] = 0x00;

				const auto targetAddr = reinterpret_cast<std::uintptr_t>(a_buf + i);
				if (Trampoline::SafeWrite(targetAddr, patch, sizeof(patch))) {
					return targetAddr;
				}
				return 0;
			}
		}

		return PatchPo3MoonModBufferSplit(a_buf, a_size, a_fn);
	}

	std::uintptr_t PatchPo3MoonModBufferSplit(
		std::uint8_t* a_buf,
		std::size_t   a_size,
		ExactDaysFn   a_fn) noexcept
	{
		if (!a_buf || a_size < 19 || !a_fn) {
			return 0;
		}

		// po3_MoonMod 2.1.0.1 (the AE build) compiles the same read with the 1.0f fallback moved out of line:
		//   A+00: 48 8B 08                    mov     rcx, qword ptr [rax]      ; Calendar*
		//   A+03: 48 8B 41 28                 mov     rax, qword ptr [rcx+28h]  ; gameDaysPassed
		//   A+07: 48 85 C0                    test    rax, rax
		//   A+0A: 74 j1                       je      L1
		//   A+0C: F3 0F 10 40 34              movss   xmm0, dword ptr [rax+34h] ; 32-bit float value
		//   A+11: EB j2                       jmp     L2
		//   A+13: ...                         (unrelated code of the same function, left untouched)
		//   L1:   F3 0F 10 05 ?? ?? ?? ??     movss   xmm0, dword ptr [rip+...] ; 1.0f fallback
		//   L2:   0F 5A F0                    cvtps2pd xmm6, xmm0               ; L2 == L1 + 8
		// Rewritten as (A..A+13 and L1..L2+3 only):
		//   A+00: 48 8B 08                    mov    rcx, qword ptr [rax]
		//   A+03: 48 B8 <imm64>               mov    rax, a_fn
		//   A+0D: FF D0                       call   rax       ; rsp is 16-aligned in the function body
		//   A+0F: EB <rel8>                   jmp    L2-1
		//   A+11: 66 90                       nop
		//   L1:   90 x 7                      nop              ; no longer reachable
		//   L2-1: 66 0F 28 F0                 movapd xmm6, xmm0 ; ends exactly at L2+3
		// After L2+3 po3 only uses callee-saved registers (xmm6-xmm8, r12), so the call clobbers nothing it needs.
		// Like the contiguous patch this runs at kPostPostLoad, before any Sky update executes this code.
		constexpr std::uint8_t kHead[11] = {
			0x48, 0x8B, 0x08,
			0x48, 0x8B, 0x41, 0x28,
			0x48, 0x85, 0xC0,
			0x74
		};
		constexpr std::uint8_t kLoad[5] = { 0xF3, 0x0F, 0x10, 0x40, 0x34 };

		for (std::size_t i = 0; i + 0x13 <= a_size; ++i) {
			if (std::memcmp(a_buf + i, kHead, sizeof(kHead)) != 0 ||
				std::memcmp(a_buf + i + 0x0C, kLoad, sizeof(kLoad)) != 0 ||
				a_buf[i + 0x11] != 0xEB) {
				continue;
			}

			const std::size_t l1 = i + 0x0C + static_cast<std::size_t>(static_cast<std::int8_t>(a_buf[i + 0x0B]));
			const std::size_t l2 = i + 0x13 + static_cast<std::size_t>(static_cast<std::int8_t>(a_buf[i + 0x12]));
			if (l1 < i + 0x13 || l2 != l1 + 8 || l2 + 3 > a_size) {
				continue;
			}
			if (a_buf[l1] != 0xF3 || a_buf[l1 + 1] != 0x0F || a_buf[l1 + 2] != 0x10 || a_buf[l1 + 3] != 0x05 ||
				a_buf[l2] != 0x0F || a_buf[l2 + 1] != 0x5A || a_buf[l2 + 2] != 0xF0) {
				continue;
			}

			const std::size_t rel = (l2 - 1) - (i + 0x11);
			if (rel > 127) {
				continue;
			}

			std::uint8_t head[0x13]{};
			head[0] = 0x48;
			head[1] = 0x8B;
			head[2] = 0x08;
			head[3] = 0x48;
			head[4] = 0xB8;
			const auto fnAddr = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(a_fn));
			std::memcpy(head + 5, &fnAddr, sizeof(fnAddr));
			head[13] = 0xFF;
			head[14] = 0xD0;
			head[15] = 0xEB;
			head[16] = static_cast<std::uint8_t>(rel);
			head[17] = 0x66;
			head[18] = 0x90;

			constexpr std::uint8_t tail[11] = { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x66, 0x0F, 0x28, 0xF0 };

			const auto headAddr = reinterpret_cast<std::uintptr_t>(a_buf + i);
			const auto tailAddr = reinterpret_cast<std::uintptr_t>(a_buf + l1);
			if (Trampoline::SafeWrite(headAddr, head, sizeof(head)) &&
				Trampoline::SafeWrite(tailAddr, tail, sizeof(tail))) {
				return headAddr;
			}
			return 0;
		}

		return 0;
	}

	std::size_t RedirectCalendarReadsInFunction(
		std::uintptr_t a_funcAddr,
		std::size_t    a_funcSize,
		std::uintptr_t a_realCalendarPtrAddr,
		std::uintptr_t a_trampCalendarPtrAddr) noexcept
	{
		if (!a_funcAddr || a_funcSize == 0 || !a_realCalendarPtrAddr || !a_trampCalendarPtrAddr) {
			return 0;
		}

		const auto* code = reinterpret_cast<const std::uint8_t*>(a_funcAddr);
		std::size_t patched = 0;
		std::size_t off = 0;

		while (off < a_funcSize) {
			if (code[off] == 0xCC && (off + 1 < a_funcSize) && code[off + 1] == 0xCC) {
				break;  // Reached inter-function INT3 alignment padding
			}
			const auto inst = X64Decode::DecodeOne(code + off, a_funcSize - off, a_funcAddr + off);
			if (inst.length == 0) {
				// Advance 1 byte only if padding/data encountered so we don't spin
				++off;
				continue;
			}

			if (inst.hasRipDisp32 && inst.ripTarget == a_realCalendarPtrAddr) {
				const std::uintptr_t nextRip = a_funcAddr + off + inst.length;
				if (Trampoline::IsWithinRel32(nextRip, a_trampCalendarPtrAddr)) {
					const auto newDisp = static_cast<std::int32_t>(
						static_cast<std::intptr_t>(a_trampCalendarPtrAddr) -
						static_cast<std::intptr_t>(nextRip));
					if (Trampoline::SafeWriteValue(a_funcAddr + off + inst.dispOffset, newDisp)) {
						++patched;
					}
				}
			}

			off += inst.length;
		}

		return patched;
	}

	bool Install(const AddressLibrary& a_addrLib, bool a_isAE)
	{
		const auto& settings = GetSettings();
		const auto  exeBase = reinterpret_cast<std::uintptr_t>(::GetModuleHandleW(nullptr));

		g_ids = a_isAE ? &kIdsAE : &kIdsSE;
		Log::Info("Using {} Address Library IDs", a_isAE ? "AE (1.6.x)" : "SE (1.5.97)");

		// Anchor the trampoline next to Stars::Update (SE: +0x3B9CB0) so every rel32 redirect reaches it
		const auto anchor = a_addrLib.ResolveAddress(exeBase, g_ids->starsUpdate);
		if (!GetTrampoline().CreateNearModule(anchor ? anchor : exeBase, 4096)) {
			Log::Error("Failed to allocate near-module trampoline within +-2GB of SkyrimSE.exe (0x{:X})", exeBase);
			return false;
		}

		bool ok = true;
		if (settings.fixStars) {
			ok = InstallStarsFix(a_addrLib, exeBase) && ok;
		} else {
			Log::Info("bFixStars is disabled in SkyPrecisionFix.ini");
		}

		if (settings.fixMoons) {
			ok = InstallMoonsFix(a_addrLib, exeBase) && ok;
		} else {
			Log::Info("bFixMoons is disabled in SkyPrecisionFix.ini");
		}

		return ok;
	}

	void OnDataLoaded() noexcept
	{
		if (g_trampStarsCalendarPtr && g_realCalendarSingleton) {
			*g_trampStarsCalendarPtr = *g_realCalendarSingleton;
		}
		if (g_fStarsRotateDaysPtr) {
			Log::Info("DataLoaded: active fStarsRotateDays = {:.6f}", *g_fStarsRotateDaysPtr);
		}
	}
}
