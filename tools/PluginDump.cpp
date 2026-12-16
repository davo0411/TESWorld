// tesworld-plugindump <plugin>           prints its groups, records and subrecords
// tesworld-plugindump --check <path>...  reads every plugin (a folder: those in it) strictly and rebuilds it; each must
//                                        come out byte for byte. Files are only read.
// tesworld-plugindump --links <path>...  prints the records each described record names
// tesworld-plugindump --survey <type> <path>...
//                                        what a record type's subrecords hold over all the plugins together: how often,
//                                        which sizes, after which others, and for each four bytes how often they're the
//                                        FormID of a record that's there, and of which types. What descriptions rest on.

#include "tesworld/Platform.h"
#include "tesworld/PluginRecords.h"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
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

	// What a survey found in one place of a subrecord.
	struct SurveyedWord
	{
		std::uint64_t set{ 0 };                    // not 0 or -1
		std::uint64_t names{ 0 };                  // of those, a record's FormID
		std::uint64_t low{ 0 };                    // below 0x800, so a small number or one of the game's own forms
		std::map<FourCC, std::uint64_t> types;
	};
	struct Surveyed
	{
		std::uint64_t count{ 0 };
		std::uint16_t oldest{ 0xFFFF };
		std::uint16_t newest{ 0 };
		std::map<std::size_t, std::uint64_t> sizes;
		std::map<FourCC, std::uint64_t> after;
		std::map<std::pair<std::size_t, std::size_t>, SurveyedWord> words;   // by size and offset
		std::string example;
	};

	void Survey(FourCC a_type, const std::vector<std::filesystem::path>& a_paths)
	{
		struct Plugin
		{
			platform::FileByteView view;
			std::unique_ptr<PluginTree> tree;
			std::vector<std::size_t> masters;   // none of them: past the end
		};
		std::vector<Plugin> plugins;
		std::unordered_map<std::string, std::size_t> names;
		std::vector<std::filesystem::path> paths;
		for (const auto& path : a_paths) {
			if (names.emplace(LowerAscii(platform::PathToUtf8(path.filename())), paths.size()).second) paths.push_back(path);
		}
		const auto key = [&](std::size_t a_plugin, std::uint32_t a_id) -> std::uint64_t {
			const auto& plugin = plugins[a_plugin];
			const auto index = a_id >> 24;
			return (index < plugin.masters.size() ? plugin.masters[index] : a_plugin) << 24 | (a_id & 0xFFFFFFu);
		};
		std::unordered_map<std::uint64_t, FourCC> types;
		for (const auto& path : paths) {
			auto& plugin = plugins.emplace_back();
			plugin.view = platform::MapFileBytes(path);
			plugin.tree = std::make_unique<PluginTree>(plugin.view.Span());
			const auto header = plugin.tree->Open(plugin.tree->Nodes()[0]);
			for (const auto& subrecord : header.Subrecords()) {
				if (subrecord.signature != MakeFourCC('M', 'A', 'S', 'T')) continue;
				const auto found = names.find(LowerAscii(std::string(subrecord.data.begin(), std::ranges::find(subrecord.data, std::uint8_t{ 0 }))));
				plugin.masters.push_back(found == names.end() ? paths.size() : found->second);
			}
			for (const auto& node : plugin.tree->Nodes().subspan(1)) {
				if (!node.isGroup) types.emplace(key(plugins.size() - 1, plugin.tree->Record(node).formID), plugin.tree->Record(node).signature);
			}
		}

		std::map<FourCC, Surveyed> found;
		std::uint64_t records = 0;
		for (std::size_t p = 0; p < plugins.size(); ++p) {
			const auto& tree = *plugins[p].tree;
			for (const auto& node : tree.Nodes()) {
				if (node.isGroup || tree.Record(node).signature != a_type) continue;
				++records;
				const auto header = tree.Record(node);
				const auto contents = tree.Open(node);
				FourCC before = 0;
				for (const auto& subrecord : contents.Subrecords()) {
					auto& about = found[subrecord.signature];
					if (about.count++ == 0) about.example = platform::PathToUtf8(paths[p].filename()) + " " + FormID{ header.formID }.ToString();
					about.oldest = std::min(about.oldest, header.formVersion);
					about.newest = std::max(about.newest, header.formVersion);
					++about.sizes[subrecord.data.size()];
					++about.after[before];
					before = subrecord.signature;
					for (std::size_t at = 0; at + 4 <= std::min<std::size_t>(subrecord.data.size(), 128); at += 4) {
						std::uint32_t value;
						std::memcpy(&value, subrecord.data.data() + at, sizeof(value));
						auto& word = about.words[{ subrecord.data.size(), at }];
						if (value == 0 || value == 0xFFFFFFFFu) continue;
						++word.set;
						if (value < 0x800) ++word.low;
						if (const auto type = types.find(key(p, value)); type != types.end()) {
							++word.names;
							++word.types[type->second];
						}
					}
				}
			}
		}

		// The commonest first, and how many more there are.
		const auto list = [](const auto& a_counts, std::size_t a_most, const auto& a_name) {
			std::vector<std::pair<std::uint64_t, std::string>> sorted;
			for (const auto& [value, count] : a_counts) sorted.emplace_back(count, a_name(value));
			std::ranges::stable_sort(sorted, std::greater(), [](const auto& a_entry) { return a_entry.first; });
			for (std::size_t i = 0; i < std::min(sorted.size(), a_most); ++i) std::printf(" %s x%llu", sorted[i].second.c_str(), static_cast<unsigned long long>(sorted[i].first));
			if (sorted.size() > a_most) std::printf(" and %zu more", sorted.size() - a_most);
		};
		const auto signature = [](FourCC a_signature) { return a_signature == 0 ? std::string("first") : FourCCString(a_signature); };
		std::printf("%llu %s in %zu plugins\n", static_cast<unsigned long long>(records), FourCCString(a_type).c_str(), plugins.size());
		for (const auto& [name, about] : found) {
			std::printf("%s x%llu, versions %u-%u, e.g. %s; sizes", FourCCString(name).c_str(), static_cast<unsigned long long>(about.count), about.oldest, about.newest, about.example.c_str());
			list(about.sizes, 8, [](std::size_t a_size) { return std::to_string(a_size); });
			std::printf("; after");
			list(about.after, 5, signature);
			std::putchar('\n');
			for (const auto& [place, word] : about.words) {
				if (word.set == 0 || (about.sizes.size() > 8 && about.sizes.at(place.first) * 20 < about.count)) continue;
				std::printf("    %zu+%zu: %llu set, %llu name a record, %llu below 800;", place.first, place.second, static_cast<unsigned long long>(word.set),
					static_cast<unsigned long long>(word.names), static_cast<unsigned long long>(word.low));
				list(word.types, 6, signature);
				std::putchar('\n');
			}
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
	std::string survey;
	for (int i = 1; i < a_argc; ++i) {
		if (std::string_view(a_argv[i]) == "--check") check = true;
		else if (std::string_view(a_argv[i]) == "--links") links = true;
		else if (std::string_view(a_argv[i]) == "--survey" && i + 1 < a_argc) survey = a_argv[++i];
		else paths.push_back(platform::PathFromUtf8(a_argv[i]));
	}
	if (paths.empty() || (check && links) || (!check && !links && survey.empty() && paths.size() != 1) || (!survey.empty() && (check || links || survey.size() != 4))) {
		std::fprintf(stderr, "tesworld-plugindump <plugin> | --check <plugin or folder>... | --links <plugin or folder>... | --survey <type> <plugin or folder>...\n");
		return 2;
	}
	try {
		if (!survey.empty()) {
			std::vector<std::filesystem::path> plugins;
			for (const auto& path : paths) {
				if (!std::filesystem::is_directory(path)) {
					plugins.push_back(path);
					continue;
				}
				for (const auto& entry : std::filesystem::directory_iterator(path)) {
					if (entry.is_regular_file() && IsPlugin(entry.path())) plugins.push_back(entry.path());
				}
			}
			Survey(MakeFourCC(survey[0], survey[1], survey[2], survey[3]), plugins);
			return 0;
		}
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
