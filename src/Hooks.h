// Copyright (c) 2026 Ryan Zabcik
// SPDX-License-Identifier: MIT

#pragma once

#include "AddressLibrary.h"
#include "SkyrimTypes.h"

#include <cstddef>
#include <cstdint>

namespace Hooks
{
	using ExactDaysFn = double (*)(const RE::Calendar*);

	// Exported for both runtime moon hook and unit-test machine-code verification
	double GetExactDaysPassedForHook(const RE::Calendar* a_calendar) noexcept;

	// Scans a buffer (e.g. po3_MoonMod.dll .text) for po3_MoonMod's single-precision
	// Calendar::GetDaysPassed() -> cvtps2pd xmm6, xmm0 block and patches it in-place
	// with a 30-byte Win64 ABI-compliant call to a_fn. Returns patched address or 0.
	std::uintptr_t PatchPo3MoonModBuffer(
		std::uint8_t* a_buf,
		std::size_t   a_size,
		ExactDaysFn   a_fn = &GetExactDaysPassedForHook) noexcept;

	// Same patch for po3_MoonMod 2.1.0.1 (AE build), where the compiler moved the 1.0f fallback load out of line.
	// Called by PatchPo3MoonModBuffer when the contiguous block is not found. Returns patched address or 0.
	std::uintptr_t PatchPo3MoonModBufferSplit(
		std::uint8_t* a_buf,
		std::size_t   a_size,
		ExactDaysFn   a_fn = &GetExactDaysPassedForHook) noexcept;

	// Redirects RIP-relative loads of a_realCalendarPtrAddr inside [a_funcAddr, a_funcAddr + a_funcSize)
	// to read from a_trampCalendarPtrAddr instead. Returns number of patched instructions.
	std::size_t RedirectCalendarReadsInFunction(
		std::uintptr_t a_funcAddr,
		std::size_t    a_funcSize,
		std::uintptr_t a_realCalendarPtrAddr,
		std::uintptr_t a_trampCalendarPtrAddr) noexcept;

	bool Install(const AddressLibrary& a_addrLib, bool a_isAE);
	void OnDataLoaded() noexcept;
}
