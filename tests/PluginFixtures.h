#pragma once

// Plugins made in memory for the tests of tesworld::plugin.

#include "tesworld/Platform.h"
#include "tesworld/PluginWriter.h"

#include <cassert>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace fixtures
{
	using namespace tesworld;
	using namespace tesworld::plugin;

	using Bytes = std::vector<std::uint8_t>;
	namespace fs = std::filesystem;

	consteval FourCC Sig(const char (&a_text)[5]) { return MakeFourCC(a_text[0], a_text[1], a_text[2], a_text[3]); }

	// A payload put together from values, little-endian as they are in memory.
	template <class... Values>
	Bytes Data(const Values&... a_values)
	{
		Bytes bytes;
		const auto add = [&](const auto& a_value) {
			if constexpr (std::is_convertible_v<decltype(a_value), std::string_view>) {
				const std::string_view text = a_value;
				bytes.insert(bytes.end(), text.begin(), text.end());
			} else {
				const auto* at = reinterpret_cast<const std::uint8_t*>(&a_value);
				bytes.insert(bytes.end(), at, at + sizeof(a_value));
			}
		};
		(add(a_values), ...);
		return bytes;
	}

	inline Bytes Text(std::string_view a_text)
	{
		Bytes bytes(a_text.begin(), a_text.end());
		bytes.push_back(0);
		return bytes;
	}

	inline std::uint32_t U32(const Bytes& a_bytes, std::size_t a_offset = 0)
	{
		std::uint32_t value;
		assert(a_bytes.size() >= a_offset + 4);
		std::memcpy(&value, a_bytes.data() + a_offset, 4);
		return value;
	}

	template <class Call>
	std::string Refused(Call a_call)
	{
		try {
			a_call();
		} catch (const std::runtime_error& error) {
			return error.what();
		}
		assert(false && "should have been refused");
		return {};
	}

	inline bool Says(const std::string& a_text, const char* a_part) { return a_text.find(a_part) != std::string::npos; }

	struct Folder
	{
		fs::path path;
		std::map<std::string, Bytes> strings;

		explicit Folder(const char* a_name)
		{
			path = fs::temp_directory_path() / a_name;
			fs::remove_all(path);
			fs::create_directories(path);
		}
		~Folder()
		{
			std::error_code ignored;
			fs::remove_all(path, ignored);
		}

		void Write(const std::string& a_name, PluginBuilder& a_builder) const { platform::WriteFileBytes(path / a_name, a_builder.Take()); }

		LoadOrder Open(const std::vector<std::string>& a_names) const
		{
			std::vector<LoadOrderEntry> entries;
			for (const auto& name : a_names) entries.push_back({ .path = path / name, .pluginName = name });
			return LoadOrder(PrepareLoadOrder(std::move(entries)), { .readStrings = [this](const std::string& a_path) {
				const auto found = strings.find(a_path);
				return found == strings.end() ? std::nullopt : std::optional(found->second);
			} });
		}
	};

	inline void Header(PluginBuilder& a_builder, std::uint32_t a_flags, const std::vector<std::string>& a_masters)
	{
		a_builder.BeginRecord({ .signature = kFileHeader, .flags = a_flags });
		a_builder.Add(Sig("HEDR"), Encode(FileStats{}));
		for (const auto& master : a_masters) {
			a_builder.Add(Sig("MAST"), Text(master));
			a_builder.Add(Sig("DATA"), Bytes(8));
		}
		a_builder.EndRecord();
	}

	inline void Record(PluginBuilder& a_builder, RecordHeader a_header, const std::vector<RecordCopy::Field>& a_fields)
	{
		a_builder.BeginRecord(a_header);
		for (const auto& field : a_fields) a_builder.Add(field.signature, field.data);
		a_builder.EndRecord();
	}

	inline std::string Sound(const Bytes& a_bytes)
	{
		const auto problems = CheckPlugin(a_bytes);
		return problems.empty() ? std::string() : problems.front();
	}
}
