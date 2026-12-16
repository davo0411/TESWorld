// tesworld-plugincopy <output> <Data folder> <order file>
// Copies the game's version of every record that's described (PluginRecords.h), the interiors left out, into one
// plugin. Comparing it with the sources in another reader checks the whole path: FormIDs, masters, text and groups.
// The order file names the plugins, one to a line. Nothing but the output is written.

#include "tesworld/Platform.h"
#include "tesworld/PluginWriter.h"
#include "tesworld/Vfs.h"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <fstream>
#include <set>
#include <string>

using namespace tesworld;
using namespace tesworld::plugin;

namespace
{
	constexpr auto CELL = MakeFourCC('C', 'E', 'L', 'L');

	int Run(const std::filesystem::path& a_output, const std::filesystem::path& a_data, const std::filesystem::path& a_orderFile)
	{
		std::vector<LoadOrderEntry> entries;
		std::ifstream lines(a_orderFile);
		for (std::string line; std::getline(lines, line);) {
			if (!line.empty() && line.back() == '\r') line.pop_back();
			if (!line.empty()) entries.push_back({ .path = a_data / platform::PathFromUtf8(line), .pluginName = line });
		}
		std::vector<std::filesystem::path> archives;
		for (const auto& entry : std::filesystem::directory_iterator(a_data)) {
			if (LowerAscii(platform::PathToUtf8(entry.path().extension())) == ".bsa") archives.push_back(entry.path());
		}
		std::ranges::sort(archives);
		const vfs::FileSystem files({ .looseRoots = { a_data }, .archives = archives });
		const LoadOrder order(PrepareLoadOrder(std::move(entries)), { .readStrings = [&](const std::string& a_path) { return files.Read(a_path); } });

		OutputPlugin output(order, { .author = "tesworld-plugincopy" });
		std::set<std::uint32_t> seen;
		for (std::uint32_t plugin = 0; plugin < order.Entries().size(); ++plugin) {
			const auto& tree = order.Tree(plugin);
			for (const auto& node : tree.Nodes().subspan(1)) {
				if (node.isGroup || !Describe(tree.Record(node).signature)) continue;
				const auto id = order.ToLoadOrder(plugin, tree.Record(node).formID);
				const auto versions = order.Versions(id);
				if (versions.empty() || !seen.insert(id.value).second) continue;
				const bool cell = order.TypeOf(id) == CELL;
				const auto world = cell ? order.WorldOf(versions.back()) : std::nullopt;
				if (cell && !world) continue;
				try {
					if (cell) output.AddCell(order.Copy(id), *world);
					else output.Add(order.Copy(id));
				} catch (const RecordError& error) {
					std::fprintf(stderr, "skipped: %s\n", error.what());
				}
			}
		}
		const auto bytes = output.Build();
		WritePlugin(a_output, bytes);
		std::printf("%zu records, %zu bytes\n", output.Size(), bytes.size());
		return 0;
	}
}

int main(int a_argc, char** a_argv)
{
	if (a_argc != 4) {
		std::fprintf(stderr, "tesworld-plugincopy <output> <Data folder> <order file>\n");
		return 2;
	}
	try {
		return Run(platform::PathFromUtf8(a_argv[1]), platform::PathFromUtf8(a_argv[2]), platform::PathFromUtf8(a_argv[3]));
	} catch (const std::exception& error) {
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
