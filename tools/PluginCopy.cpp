// tesworld-plugincopy [--placed] <output> <Data folder> <order file>
// Copies the game's version of every record that's described (PluginRecords.h), the interiors left out, into one
// plugin, and reads it back over the load order: each record must be as it was. --placed copies the interiors too and
// every reference, after reporting what indexing them costs. Comparing the output with the sources in another reader
// checks the whole path: FormIDs, masters, text and groups.
// The order file names the plugins, one to a line: a name in the Data folder or a full path. Nothing but the output is
// written.

#include "tesworld/Platform.h"
#include "tesworld/PluginScripts.h"
#include "tesworld/PluginWorld.h"
#include "tesworld/PluginWriter.h"
#include "tesworld/Vfs.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <exception>
#include <fstream>
#include <map>
#include <set>
#include <string>

using namespace tesworld;
using namespace tesworld::plugin;

namespace
{
	constexpr auto CELL = MakeFourCC('C', 'E', 'L', 'L');
	constexpr FormID kTamriel{ 0x3C };

	// How many records of a type went in, and why others didn't.
	struct Tally
	{
		std::size_t copied{ 0 };
		std::size_t skipped{ 0 };
	};

	[[nodiscard]] double SecondsSince(std::chrono::steady_clock::time_point a_start)
	{
		return std::chrono::duration<double>(std::chrono::steady_clock::now() - a_start).count();
	}

	[[nodiscard]] WorldReferences Index(const LoadOrder& a_order, const WorldReferencesOptions& a_options, const char* a_what)
	{
		const auto start = std::chrono::steady_clock::now();
		WorldReferences references(a_order, a_options);
		std::printf("index of %s: %zu records, %zu versions, %.1f MB, %.3f s\n", a_what, references.Size(), references.VersionCount(),
			static_cast<double>(references.MemoryBytes()) / 1e6, SecondsSince(start));
		return references;
	}

	int Run(bool a_placed, const std::filesystem::path& a_output, const std::filesystem::path& a_data, const std::filesystem::path& a_orderFile)
	{
		std::vector<LoadOrderEntry> entries;
		std::set<std::filesystem::path> folders{ a_data };
		std::ifstream lines(a_orderFile);
		for (std::string line; std::getline(lines, line);) {
			if (!line.empty() && line.back() == '\r') line.pop_back();
			if (line.empty()) continue;
			const auto path = a_data / platform::PathFromUtf8(line);   // a full path stays what it is
			entries.push_back({ .path = path, .pluginName = platform::PathToUtf8(path.filename()) });
			folders.insert(path.parent_path());
		}
		std::vector<std::filesystem::path> archives;
		for (const auto& folder : folders) {
			for (const auto& entry : std::filesystem::directory_iterator(folder)) {
				if (LowerAscii(platform::PathToUtf8(entry.path().extension())) == ".bsa") archives.push_back(entry.path());
			}
		}
		std::ranges::sort(archives);
		const vfs::FileSystem files({ .looseRoots = { folders.begin(), folders.end() }, .archives = archives });
		const LoadOrderOptions options{ .readStrings = [&](const std::string& a_path) { return files.Read(a_path); } };
		auto start = std::chrono::steady_clock::now();
		const LoadOrder order(PrepareLoadOrder(entries), options);
		std::printf("load order: %zu plugins, %.3f s\n", order.Entries().size(), SecondsSince(start));

		std::map<FourCC, Tally> tallies;
		OutputPlugin output(order, { .author = "tesworld-plugincopy" });
		const auto copy = [&](FourCC a_type, const auto& a_add) {
			try {
				a_add();
				++tallies[a_type].copied;
			} catch (const RecordError& error) {
				++tallies[a_type].skipped;
				std::fprintf(stderr, "skipped: %s\n", error.what());
			}
		};

		start = std::chrono::steady_clock::now();
		std::set<std::uint32_t> seen;
		for (std::uint32_t plugin = 0; plugin < order.Entries().size(); ++plugin) {
			const auto& tree = order.Tree(plugin);
			for (const auto& node : tree.Nodes().subspan(1)) {
				if (node.isGroup || !Describe(tree.Record(node).signature)) continue;
				const auto id = order.ToLoadOrder(plugin, tree.Record(node).formID);
				const auto versions = order.Versions(id);
				if (versions.empty() || !seen.insert(id.value).second) continue;
				const auto type = *order.TypeOf(id);
				const auto world = type == CELL ? order.WorldOf(versions.back()) : std::nullopt;
				if (type == CELL && !world && !a_placed) continue;
				copy(type, [&] {
					if (world) output.AddCell(order.Copy(id), *world);
					else if (type == CELL) output.AddInteriorCell(order.Copy(id));
					else output.Add(order.Copy(id));
				});
			}
		}
		if (a_placed) {
			(void)Index(order, { .worlds = { kTamriel } }, "Tamriel");
			const auto references = Index(order, { .everything = true }, "every cell");
			std::size_t versions = 0;
			for (std::uint32_t plugin = 0; plugin < order.Entries().size(); ++plugin) {
				const auto& tree = order.Tree(plugin);
				for (const auto& node : tree.Nodes().subspan(1)) {
					if (node.isGroup) continue;
					const auto header = tree.Record(node);
					const auto id = order.ToLoadOrder(plugin, header.formID);
					const auto* winner = references.Winner(id);
					if (!winner || !Describe(header.signature) || Describe(header.signature)->raisable || !seen.insert(id.value).second) continue;
					// Every version must be one that copies, though only the last goes in.
					for (const auto& version : references.Versions(id)) {
						(void)order.Copy(version.record);
						++versions;
					}
					copy(winner->signature, [&] {
						if (!output.Contains(winner->cell)) throw RecordError("its cell " + winner->cell.ToString() + " was skipped");
						output.AddPlaced(order.Copy(winner->record), winner->cell, winner->persistent);
					});
				}
			}
			std::printf("%zu versions of references copied\n", versions);
		}
		std::printf("copied in %.3f s\n", SecondsSince(start));

		start = std::chrono::steady_clock::now();
		const auto bytes = output.Build();
		std::printf("built in %.3f s\n", SecondsSince(start));
		start = std::chrono::steady_clock::now();
		WritePlugin(a_output, bytes);
		std::printf("%zu records, %zu bytes, checked and written in %.3f s\n", output.Size(), bytes.size(), SecondsSince(start));

		// Over the load order the output is one more plugin, so FormIDs in both are numbered alike.
		entries.push_back({ .path = a_output, .pluginName = platform::PathToUtf8(a_output.filename()) });
		const LoadOrder after(PrepareLoadOrder(entries), options);
		const auto last = static_cast<std::uint32_t>(entries.size() - 1);
		std::size_t same = 0;
		std::size_t different = 0;
		std::map<std::string, Tally> values;   // what the typed descriptions read, and write the same again
		const auto value = [&]<class T>(const char* a_name, const std::vector<std::uint8_t>& a_data) {
			try {
				const auto decoded = Decode<T>(a_data);
				if (Encode(decoded) != a_data) throw std::runtime_error(std::string("a ") + a_name + " isn't written as it was read");
				++values[a_name].copied;
			} catch (const RecordError&) {
				++values[a_name].skipped;
			}
		};
		const auto& tree = after.Tree(last);
		for (std::uint32_t node = 1; node < tree.Nodes().size(); ++node) {
			if (tree.Nodes()[node].isGroup) continue;
			const auto read = after.Copy(RecordVersion{ last, node });
			for (const auto& field : read.fields) {
				const bool quest = read.header.signature == MakeFourCC('Q', 'U', 'S', 'T');
				if (field.signature == MakeFourCC('V', 'M', 'A', 'D') && quest) value.template operator()<QuestScripts>("quest's scripts", field.data);
				else if (field.signature == MakeFourCC('V', 'M', 'A', 'D')) value.template operator()<RecordScripts>("scripts", field.data);
				else if (field.signature == MakeFourCC('X', 'E', 'S', 'P')) value.template operator()<EnableParent>("enable parent", field.data);
				else if (field.signature == MakeFourCC('R', 'N', 'A', 'M') && read.header.signature == MakeFourCC('W', 'R', 'L', 'D')) value.template operator()<LargeReferences>("large references", field.data);
			}
			const auto* written = output.Find(FormID{ read.header.formID });
			const bool equal = written && read.header == written->header && std::ranges::equal(read.fields, written->fields,
				[](const RecordCopy::Field& a_left, const RecordCopy::Field& a_right) { return a_left.signature == a_right.signature && a_left.data == a_right.data; });
			++(equal ? same : different);
			if (!equal) std::fprintf(stderr, "differs: %s\n", FormID{ read.header.formID }.ToString().c_str());
		}
		for (const auto& [type, tally] : tallies) std::printf("%s: %zu copied, %zu skipped\n", FourCCString(type).c_str(), tally.copied, tally.skipped);
		for (const auto& [name, tally] : values) std::printf("%s: %zu read and written the same, %zu refused\n", name.c_str(), tally.copied, tally.skipped);
		std::printf("read back: %zu the same, %zu different, %zu missing\n", same, different, output.Size() - same - different);
		return different == 0 && same == output.Size() ? 0 : 1;
	}
}

int main(int a_argc, char** a_argv)
{
	const bool placed = a_argc > 1 && std::string_view(a_argv[1]) == "--placed";
	if (a_argc != (placed ? 5 : 4)) {
		std::fprintf(stderr, "tesworld-plugincopy [--placed] <output> <Data folder> <order file>\n");
		return 2;
	}
	const auto* const* paths = a_argv + (placed ? 2 : 1);
	try {
		return Run(placed, platform::PathFromUtf8(paths[0]), platform::PathFromUtf8(paths[1]), platform::PathFromUtf8(paths[2]));
	} catch (const std::exception& error) {
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
