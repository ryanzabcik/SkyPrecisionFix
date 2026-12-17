// Copyright (c) 2026 Ryan Zabcik
// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

class AddressLibrary
{
public:
	struct Entry
	{
		std::uint64_t id{ 0 };
		std::uint64_t offset{ 0 };
	};

	bool Load(const std::filesystem::path& a_binPath, std::string* a_errorOut = nullptr);
	bool LoadForRuntime(std::uint16_t a_major, std::uint16_t a_minor, std::uint16_t a_build, std::uint16_t a_sub, std::string* a_errorOut = nullptr);

	[[nodiscard]] std::optional<std::uint64_t> FindOffset(std::uint64_t a_id) const noexcept;
	[[nodiscard]] std::uintptr_t               ResolveAddress(std::uintptr_t a_moduleBase, std::uint64_t a_id) const noexcept;
	[[nodiscard]] std::size_t                  Size() const noexcept { return m_entries.size(); }

private:
	std::vector<Entry> m_entries;
};
