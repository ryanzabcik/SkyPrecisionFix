// Copyright (c) 2026 Ryan Zabcik
// SPDX-License-Identifier: MIT

#include "AddressLibrary.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <fstream>

namespace
{
	class BufferReader
	{
	public:
		explicit BufferReader(const std::vector<std::uint8_t>& a_buf) noexcept :
			m_data(a_buf.data()),
			m_size(a_buf.size())
		{}

		template <class T>
		bool Read(T& a_out) noexcept
		{
			if (m_pos + sizeof(T) > m_size) {
				return false;
			}
			std::memcpy(&a_out, m_data + m_pos, sizeof(T));
			m_pos += sizeof(T);
			return true;
		}

		bool Skip(std::size_t a_bytes) noexcept
		{
			if (m_pos + a_bytes > m_size) {
				return false;
			}
			m_pos += a_bytes;
			return true;
		}

	private:
		const std::uint8_t* m_data{ nullptr };
		std::size_t         m_size{ 0 };
		std::size_t         m_pos{ 0 };
	};
}

bool AddressLibrary::LoadForRuntime(
	std::uint16_t a_major,
	std::uint16_t a_minor,
	std::uint16_t a_build,
	std::uint16_t a_sub,
	std::string*  a_errorOut)
{
	// SE bins are "version-*.bin", AE bins are "versionlib-*.bin" (try the runtime's own family first).
	// Address Library always ships the ".0" file name, while SKSE can report a non-zero sub-version
	// (GOG 1.6.1179 reports 1.6.1179.1), so the "-0" name is tried as well.
	const bool                  isAE = a_major > 1 || (a_major == 1 && a_minor >= 6);
	const std::array<const char*, 2> prefixes = isAE ? std::array<const char*, 2>{ "versionlib", "version" }
	                                                 : std::array<const char*, 2>{ "version", "versionlib" };

	std::vector<std::filesystem::path> tried;
	for (const auto* prefix : prefixes) {
		for (const std::uint16_t sub : { a_sub, std::uint16_t{ 0 } }) {
			auto path = std::filesystem::path(std::format(
				"Data\\SKSE\\Plugins\\{}-{}-{}-{}-{}.bin", prefix, a_major, a_minor, a_build, sub));
			if (std::find(tried.begin(), tried.end(), path) != tried.end()) {
				continue;
			}
			if (std::filesystem::exists(path)) {
				return Load(path, a_errorOut);
			}
			tried.push_back(std::move(path));
		}
	}

	if (a_errorOut) {
		std::string list;
		for (const auto& path : tried) {
			list += list.empty() ? "" : ", ";
			list += "'" + path.string() + "'";
		}
		*a_errorOut = std::format(
			"Address Library file not found (tried {}); install Address Library for SKSE Plugins", list);
	}
	return false;
}

bool AddressLibrary::Load(const std::filesystem::path& a_binPath, std::string* a_errorOut)
{
	std::ifstream file(a_binPath, std::ios::in | std::ios::binary | std::ios::ate);
	if (!file.is_open()) {
		if (a_errorOut) {
			*a_errorOut = std::format("Failed to open '{}'", a_binPath.string());
		}
		return false;
	}

	const auto fileSize = static_cast<std::size_t>(file.tellg());
	file.seekg(0, std::ios::beg);

	std::vector<std::uint8_t> buf(fileSize);
	if (!file.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(fileSize))) {
		if (a_errorOut) {
			*a_errorOut = "Failed to read Address Library bytes";
		}
		return false;
	}

	BufferReader reader(buf);
	std::uint32_t format = 0;
	std::uint32_t ver[4]{};
	std::uint32_t nameLen = 0;
	if (!reader.Read(format) || (format != 1 && format != 2)) {
		if (a_errorOut) {
			*a_errorOut = std::format("Unsupported Address Library format: {}", format);
		}
		return false;
	}
	if (!reader.Read(ver) || !reader.Read(nameLen) || nameLen > 256 || !reader.Skip(nameLen)) {
		if (a_errorOut) {
			*a_errorOut = "Malformed Address Library header";
		}
		return false;
	}

	std::int32_t pointerSize = 0;
	std::int32_t addressCount = 0;
	if (!reader.Read(pointerSize) || !reader.Read(addressCount) || pointerSize <= 0 || addressCount <= 0) {
		if (a_errorOut) {
			*a_errorOut = "Invalid Address Library counts";
		}
		return false;
	}

	const auto ptrSz = static_cast<std::uint64_t>(pointerSize);
	m_entries.clear();
	m_entries.resize(static_cast<std::size_t>(addressCount));

	std::uint64_t prevId = 0;
	std::uint64_t prevOffset = 0;

	for (auto& entry : m_entries) {
		std::uint8_t type = 0;
		if (!reader.Read(type)) {
			if (a_errorOut) {
				*a_errorOut = "Unexpected EOF in Address Library table";
			}
			return false;
		}

		const std::uint8_t lo = type & 0x0F;
		const std::uint8_t hi = type >> 4;
		std::uint64_t      id = 0;
		std::uint64_t      offset = 0;

		switch (lo) {
		case 0:
			if (!reader.Read(id)) return false;
			break;
		case 1:
			id = prevId + 1;
			break;
		case 2: {
			std::uint8_t d = 0;
			if (!reader.Read(d)) return false;
			id = prevId + d;
			break;
		}
		case 3: {
			std::uint8_t d = 0;
			if (!reader.Read(d)) return false;
			id = prevId - d;
			break;
		}
		case 4: {
			std::uint16_t d = 0;
			if (!reader.Read(d)) return false;
			id = prevId + d;
			break;
		}
		case 5: {
			std::uint16_t d = 0;
			if (!reader.Read(d)) return false;
			id = prevId - d;
			break;
		}
		case 6: {
			std::uint16_t v = 0;
			if (!reader.Read(v)) return false;
			id = v;
			break;
		}
		case 7: {
			std::uint32_t v = 0;
			if (!reader.Read(v)) return false;
			id = v;
			break;
		}
		default:
			if (a_errorOut) *a_errorOut = "Unknown ID delta tag in Address Library";
			return false;
		}

		const std::uint64_t baseOff = (hi & 8) != 0 ? (prevOffset / ptrSz) : prevOffset;
		switch (hi & 7) {
		case 0:
			if (!reader.Read(offset)) return false;
			break;
		case 1:
			offset = baseOff + 1;
			break;
		case 2: {
			std::uint8_t d = 0;
			if (!reader.Read(d)) return false;
			offset = baseOff + d;
			break;
		}
		case 3: {
			std::uint8_t d = 0;
			if (!reader.Read(d)) return false;
			offset = baseOff - d;
			break;
		}
		case 4: {
			std::uint16_t d = 0;
			if (!reader.Read(d)) return false;
			offset = baseOff + d;
			break;
		}
		case 5: {
			std::uint16_t d = 0;
			if (!reader.Read(d)) return false;
			offset = baseOff - d;
			break;
		}
		case 6: {
			std::uint16_t v = 0;
			if (!reader.Read(v)) return false;
			offset = v;
			break;
		}
		case 7: {
			std::uint32_t v = 0;
			if (!reader.Read(v)) return false;
			offset = v;
			break;
		}
		default:
			if (a_errorOut) *a_errorOut = "Unknown offset delta tag in Address Library";
			return false;
		}

		if ((hi & 8) != 0) {
			offset *= ptrSz;
		}

		entry = { id, offset };
		prevId = id;
		prevOffset = offset;
	}

	std::sort(m_entries.begin(), m_entries.end(), [](const Entry& a, const Entry& b) {
		return a.id < b.id;
	});

	return true;
}

std::optional<std::uint64_t> AddressLibrary::FindOffset(std::uint64_t a_id) const noexcept
{
	const auto it = std::lower_bound(
		m_entries.begin(),
		m_entries.end(),
		a_id,
		[](const Entry& a_entry, std::uint64_t a_val) {
			return a_entry.id < a_val;
		});

	if (it != m_entries.end() && it->id == a_id) {
		return it->offset;
	}
	return std::nullopt;
}

std::uintptr_t AddressLibrary::ResolveAddress(std::uintptr_t a_moduleBase, std::uint64_t a_id) const noexcept
{
	if (const auto off = FindOffset(a_id)) {
		return a_moduleBase + static_cast<std::uintptr_t>(*off);
	}
	return 0;
}
