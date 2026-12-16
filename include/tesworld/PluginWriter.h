#pragma once

#include "tesworld/PluginRecords.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// Writing a generated plugin over a load order: records copied out of the plugins that have them, changed, and written
// with the masters, FormIDs, text and groups a new file needs.
namespace tesworld::plugin
{
	// ---- Reading a load order

	// Reads a strings file by its path in Data (strings\skyrim_english.strings); none when there isn't one.
	using ReadStrings = std::function<std::optional<std::vector<std::uint8_t>>(const std::string& a_path)>;

	struct LoadOrderOptions
	{
		ReadStrings readStrings;                 // without it a localized plugin's text can't be copied
		std::string language{ "english" };       // the game's sLanguage
	};

	// One plugin's version of a record.
	struct RecordVersion
	{
		std::uint32_t plugin{ 0 };   // in the load order
		std::uint32_t node{ 0 };     // in its PluginTree

		friend bool operator==(const RecordVersion&, const RecordVersion&) = default;
	};

	// A record on its own: its links are in the load order's numbering (or the output's, OwnFormID) and its text is text,
	// so it can go into any plugin.
	struct RecordCopy
	{
		struct Field
		{
			FourCC signature{ 0 };
			std::vector<std::uint8_t> data;
		};

		RecordHeader header;          // formID is the load order's too
		std::vector<Field> fields;

		[[nodiscard]] const std::vector<std::uint8_t>* Find(FourCC a_signature) const noexcept;
		// Replaces the first such subrecord, or adds one where the record's description has it.
		void Set(FourCC a_signature, std::vector<std::uint8_t> a_data);
		void Remove(FourCC a_signature);   // every one
		// Raises the form version, dropping what today's layout would misread. Throws RecordError when that isn't safe.
		void RaiseFormVersion(std::uint16_t a_version = kCurrentFormVersion);
	};

	// The plugins the game loads, open together. Placed references, dialogue and navigation meshes aren't indexed.
	class LoadOrder
	{
	public:
		// Entries as PrepareLoadOrder gives them. Throws FormatError, naming the plugin, for one that's damaged.
		explicit LoadOrder(std::vector<LoadOrderEntry> a_entries, LoadOrderOptions a_options = {});
		~LoadOrder();

		[[nodiscard]] std::span<const LoadOrderEntry> Entries() const noexcept { return _entries; }
		[[nodiscard]] const PluginTree& Tree(std::uint32_t a_plugin) const;
		[[nodiscard]] std::string FileName(std::uint32_t a_plugin) const;   // as it's spelled on disk
		// The plugin a FormID belongs to; none when no plugin loaded there.
		[[nodiscard]] std::optional<std::uint32_t> PluginOf(FormID a_id) const noexcept;
		// A plugin's record by the name and object ID RuntimeIdentity and reports use; the name's case doesn't matter.
		[[nodiscard]] std::optional<FormID> Find(std::string_view a_plugin, std::uint32_t a_objectID) const;

		// Every version of a record, first to last.
		[[nodiscard]] std::span<const RecordVersion> Versions(FormID a_id) const noexcept;
		[[nodiscard]] std::optional<FourCC> TypeOf(FormID a_id) const noexcept;
		// The worldspace a version of an exterior cell is in; none for an interior.
		[[nodiscard]] std::optional<FormID> WorldOf(RecordVersion a_cell) const;

		// The record as the game has it: the last version, over an earlier one where it's a partial form. Throws
		// RecordError when it's missing, deleted, or can't be copied whole.
		[[nodiscard]] RecordCopy Copy(FormID a_id) const;
		[[nodiscard]] RecordCopy Copy(RecordVersion a_version) const;

		// A raw FormID of a plugin's in the load order's numbering. Throws RecordError for a master that isn't loaded.
		[[nodiscard]] FormID ToLoadOrder(std::uint32_t a_plugin, std::uint32_t a_raw) const;

	private:
		struct Plugin;
		[[nodiscard]] std::vector<std::uint8_t> Text(std::uint32_t a_plugin, std::span<const std::uint8_t> a_id) const;

		std::vector<LoadOrderEntry> _entries;
		LoadOrderOptions _options;
		std::vector<std::unique_ptr<Plugin>> _plugins;
		std::unordered_map<std::uint32_t, std::uint32_t> _bySlot;                          // a FileID's base FormID to its plugin
		std::unordered_map<FormID, std::vector<RecordVersion>, FormIDHash> _versions;
	};

	// ---- Writing

	// A record of the output's own, in the numbering RecordCopy uses.
	[[nodiscard]] constexpr FormID OwnFormID(std::uint32_t a_objectID) { return FormID{ 0xFF000000u | a_objectID }; }

	struct OutputOptions
	{
		bool light{ false };         // takes no full slot; its own records must be 0x800-0xFFF
		std::string author;
		std::string description;
	};

	// A plugin to be written, loading after everything in its load order.
	class OutputPlugin
	{
	public:
		// The load order must outlive it.
		explicit OutputPlugin(const LoadOrder& a_order, OutputOptions a_options = {});

		// A record of a type with a top-level group of its own, so not a cell.
		void Add(RecordCopy a_record);
		// An exterior cell, in a worldspace that must be added too. Its XCLC places it, or its persistent flag.
		void AddCell(RecordCopy a_cell, FormID a_world);

		[[nodiscard]] bool Contains(FormID a_id) const noexcept { return _ids.contains(a_id.value); }
		[[nodiscard]] std::size_t Size() const noexcept { return _ids.size(); }

		// The file. The same records give the same bytes, whatever order they came in. Throws RecordError.
		[[nodiscard]] std::vector<std::uint8_t> Build() const;

	private:
		struct Cell
		{
			RecordCopy record;
			std::optional<CellGrid> grid;   // none: the worldspace's persistent cell
		};

		void Take(const RecordCopy& a_record);

		const LoadOrder& _order;
		OutputOptions _options;
		std::map<FourCC, std::map<std::uint32_t, RecordCopy>> _records;
		std::map<std::uint32_t, std::map<std::uint32_t, Cell>> _cells;   // by world, then FormID
		std::unordered_map<std::uint32_t, FourCC> _ids;
	};

	// What's wrong with a plugin this library could have written: structure, counts, groups, cells in the wrong block,
	// FormIDs of no master, records twice. Empty when nothing is. Only the described types' contents are looked into.
	[[nodiscard]] std::vector<std::string> CheckPlugin(std::span<const std::uint8_t> a_bytes);

	// Checks the bytes, writes them beside the target, reads them back and puts them in its place, so the target is
	// always a whole file. Throws std::runtime_error, leaving the target as it was.
	void WritePlugin(const std::filesystem::path& a_path, std::span<const std::uint8_t> a_bytes);
}
