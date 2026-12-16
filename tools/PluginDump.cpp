// tesworld-plugindump <plugin>           prints its groups, records and subrecords
// tesworld-plugindump --check <path>...  reads every plugin (a folder: those in it) strictly and rebuilds it; each must
//                                        come out byte for byte. Files are only read.

#include "tesworld/Platform.h"
#include "tesworld/PluginTree.h"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <string>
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
	for (int i = 1; i < a_argc; ++i) {
		if (std::string_view(a_argv[i]) == "--check") check = true;
		else paths.push_back(platform::PathFromUtf8(a_argv[i]));
	}
	if (paths.empty() || (!check && paths.size() != 1)) {
		std::fprintf(stderr, "tesworld-plugindump <plugin> | --check <plugin or folder>...\n");
		return 2;
	}
	try {
		if (!check) {
			Dump(paths[0]);
			return 0;
		}
		std::size_t exact = 0;
		std::size_t total = 0;
		const auto one = [&](const std::filesystem::path& a_path) {
			++total;
			exact += Check(a_path) ? 1u : 0u;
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
		std::printf("%zu of %zu plugins rebuilt byte for byte\n", exact, total);
		return exact == total && total != 0 ? 0 : 1;
	} catch (const std::exception& error) {
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
