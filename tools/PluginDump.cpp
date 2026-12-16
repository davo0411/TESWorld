// tesworld-plugindump <plugin>           prints its groups, records and subrecords
// tesworld-plugindump --check <path>...  reads every plugin (a folder: those in it) strictly and rebuilds it; each must
//                                        come out byte for byte. Files are only read.

#include "tesworld/Platform.h"
#include "tesworld/PluginRecords.h"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <cstring>
#include <filesystem>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

using namespace tesworld;
using namespace tesworld::plugin;

namespace
{
	[[nodiscard]] bool IsPlugin(const std::filesystem::path& a_path)
	{
		const auto extension = LowerAscii(platform::PathToUtf8(a_path.extension()));
		return extension == ".esm" || extension == ".esp" || extension == ".esl";
	}

	void Dump(const std::filesystem::path& a_path)
	{
		const auto view = platform::MapFileBytes(a_path);
		const PluginTree file(view.Span());
		std::vector<std::uint32_t> ends;
		const auto nodes = file.Nodes();
		for (std::size_t i = 0; i < nodes.size(); ++i) {
			while (!ends.empty() && ends.back() == i) ends.pop_back();
			const auto indent = static_cast<int>(ends.size() * 2);
			if (nodes[i].isGroup) {
				const auto group = file.Group(nodes[i]);
				const auto label = group.type == GroupType::Top ? FourCCString(group.label) : FormID{ group.label }.ToString();
				std::printf("%*sGRUP type %d %s, %u bytes\n", indent, "", static_cast<int>(group.type), label.c_str(), nodes[i].size);
				ends.push_back(nodes[i].end);
				continue;
			}
			const auto header = file.Record(nodes[i]);
			std::printf("%*s%s %08X flags %08X version %u, %u bytes\n", indent, "", FourCCString(header.signature).c_str(), header.formID, header.flags, header.formVersion, nodes[i].size);
			const auto contents = file.Open(nodes[i]);
			for (const auto& subrecord : contents.Subrecords()) {
				std::printf("%*s%s %zu%s ", indent + 2, "", FourCCString(subrecord.signature).c_str(), subrecord.data.size(), subrecord.longSize ? " (XXXX)" : "");
				const auto shown = subrecord.data.first(std::min<std::size_t>(subrecord.data.size(), 32));
				for (const auto byte : shown) std::printf("%02X", byte);
				std::printf(" ");
				for (const auto byte : shown) std::putchar(byte >= 0x20 && byte < 0x7F ? byte : '.');
				std::putchar('\n');
			}
		}
	}

	[[nodiscard]] bool Links(const std::filesystem::path& a_path)
	{
		const auto name = LowerAscii(platform::PathToUtf8(a_path.filename()));
		bool whole = true;
		try {
			const auto view = platform::MapFileBytes(a_path);
			const PluginTree file(view.Span());
			const auto nodes = file.Nodes();
			std::vector<std::string> masters;
			const auto header = file.Open(nodes[0]);
			for (const auto& subrecord : header.Subrecords()) {
				if (subrecord.signature == MakeFourCC('M', 'A', 'S', 'T')) masters.push_back(LowerAscii(std::string(subrecord.data.begin(), std::ranges::find(subrecord.data, std::uint8_t{ 0 }))));
			}
			const auto key = [&](std::uint32_t a_id) {
				char object[16];
				std::snprintf(object, sizeof(object), ":%06x", a_id & 0xFFFFFFu);
				return (a_id >> 24 < masters.size() ? masters[a_id >> 24] : name) + object;
			};
			std::unordered_map<std::uint32_t, FourCC> types;
			for (const auto& node : nodes) {
				if (!node.isGroup) types.emplace(file.Record(node).formID, file.Record(node).signature);
			}
			for (std::size_t i = 1; i < nodes.size(); ++i) {
				if (nodes[i].isGroup) continue;
				const auto record = file.Record(nodes[i]);
				const auto* description = Describe(record.signature);
				if (!description) continue;
				const auto type = FourCCString(record.signature);
				std::set<std::string> links;
				const auto contents = file.Open(nodes[i]);
				for (const auto& subrecord : contents.Subrecords()) {
					try {
						Walk(*description, subrecord.signature, subrecord.data, { .link = [&](std::size_t a_offset) {
							std::uint32_t id;
							std::memcpy(&id, subrecord.data.data() + a_offset, sizeof(id));
							if (id != 0 && id != 0xFFFFFFFFu) links.insert(key(id));
							return id;
						}, .typeOf = [&](std::uint32_t a_id) {
							const auto found = types.find(a_id);
							return found == types.end() ? std::nullopt : std::optional(found->second);
						} });
					} catch (const RecordError& error) {
						std::fprintf(stderr, "REFUSED %s %s: %s\n", key(record.formID).c_str(), type.c_str(), error.what());
						whole = false;
					}
				}
				std::printf("%s|%s|%s|", name.c_str(), key(record.formID).c_str(), type.c_str());
				for (const auto& link : links) std::printf(" %s", link.c_str());
				std::putchar('\n');
			}
			return whole;
		} catch (const std::exception& error) {
			std::fprintf(stderr, "REFUSED %s: %s\n", name.c_str(), error.what());
			return false;
		}
	}

	[[nodiscard]] bool Check(const std::filesystem::path& a_path)
	{
		const auto name = platform::PathToUtf8(a_path.filename());
		try {
			const auto view = platform::MapFileBytes(a_path);
			const PluginTree file(view.Span());
			const auto rebuilt = Rebuild(file);
			const auto bytes = view.Span();
			const auto [left, right] = std::ranges::mismatch(bytes, rebuilt);
			if (left == bytes.end() && right == rebuilt.end()) return true;
			std::printf("DIFFERS %s at %lld\n", name.c_str(), static_cast<long long>(left - bytes.begin()));
		} catch (const std::exception& error) {
			std::printf("REFUSED %s: %s\n", name.c_str(), error.what());
		}
		return false;
	}
}

int main(int a_argc, char** a_argv)
{
	std::vector<std::filesystem::path> paths;
	bool check = false;
	bool links = false;
	for (int i = 1; i < a_argc; ++i) {
		if (std::string_view(a_argv[i]) == "--check") check = true;
		else if (std::string_view(a_argv[i]) == "--links") links = true;
		else paths.push_back(platform::PathFromUtf8(a_argv[i]));
	}
	if (paths.empty() || (check && links) || (!check && !links && paths.size() != 1)) {
		std::fprintf(stderr, "tesworld-plugindump <plugin> | --check <plugin or folder>... | --links <plugin or folder>...\n");
		return 2;
	}
	try {
		if (!check && !links) {
			Dump(paths[0]);
			return 0;
		}
		std::size_t exact = 0;
		std::size_t total = 0;
		const auto one = [&](const std::filesystem::path& a_path) {
			++total;
			exact += (links ? Links(a_path) : Check(a_path)) ? 1u : 0u;
		};
		for (const auto& path : paths) {
			if (!std::filesystem::is_directory(path)) {
				one(path);
				continue;
			}
			for (const auto& entry : std::filesystem::directory_iterator(path)) {
				if (entry.is_regular_file() && IsPlugin(entry.path())) one(entry.path());
			}
		}
		std::fprintf(stderr, "%zu of %zu plugins %s\n", exact, total, links ? "read whole" : "rebuilt byte for byte");
		return exact == total && total != 0 ? 0 : 1;
	} catch (const std::exception& error) {
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
