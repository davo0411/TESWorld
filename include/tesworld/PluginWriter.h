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
#include <set>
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

	// A worldspace's large references, and those it's to have instead: one RNAM for each cell, by X and then Y. Throws
	// RecordError for a cell given twice.
	[[nodiscard]] std::vector<LargeReferences> GetLargeReferences(const RecordCopy& a_world);
	void SetLargeReferences(RecordCopy& a_world, std::vector<LargeReferences> a_cells);

	// The plugins the game loads, open together. Dialogue isn't indexed, nor what's placed in cells: PluginWorld.h does that.
	// A plugin's master may be missing: the plugin's versions of that master's records are left out.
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
		// One plugin's version: all of it, or only the subrecords of some types, when nothing else in it can matter.
		[[nodiscard]] RecordCopy Copy(RecordVersion a_version, std::span<const FourCC> a_only = {}) const;

		// A raw FormID of a plugin's in the load order's numbering. One of a master that isn't loaded is in a slot no
		// plugin has: it finds no record, and a plugin that names it can't be written.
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

	// Records that are new, in the numbering RecordCopy uses. A run may make two plugins, a master and a plugin over it;
	// a record of either has the same FormID here whichever it's written or named in.
	[[nodiscard]] constexpr FormID OwnFormID(std::uint32_t a_objectID) { return FormID{ 0xFF000000u | a_objectID }; }
	// The generated master's. It takes the last place a full plugin can have, so a load order that fills it is refused.
	[[nodiscard]] constexpr FormID MasterFormID(std::uint32_t a_objectID) { return FormID{ 0xFD000000u | a_objectID }; }

	class OutputPlugin;

	struct OutputOptions
	{
		bool light{ false };         // takes no full slot; its own records must be 0x800-0xFFF
		std::string author;
		std::string description;
		float headerVersion{ 1.7f }; // HEDR's

		// This is the run's master: flagged one, its own records are MasterFormID's, and its header lists the temporary
		// references it overrides (ONAM), which the game needs of a master.
		bool master{ false };
		// The run's master under this plugin, with the file name it'll have. It must outlive this, and have every record
		// this one names or overrides before this is built. It comes last among the masters.
		const OutputPlugin* generatedMaster{ nullptr };
		std::string generatedMasterName{};
	};

	// A plugin to be written, loading after everything in its load order.
	class OutputPlugin
	{
	public:
		// The load order must outlive it. Throws RecordError for options that contradict each other.
		explicit OutputPlugin(const LoadOrder& a_order, OutputOptions a_options = {});

		// A record of a type with a top-level group of its own, so neither a cell nor what's placed in one.
		void Add(RecordCopy a_record);
		// An exterior cell, in a worldspace that must be added too. Its XCLC places it, or its persistent flag makes it the
		// worldspace's persistent cell; a_persistentCell says one is that isn't flagged, which is told by where it stands.
		void AddCell(RecordCopy a_cell, FormID a_world, bool a_persistentCell = false);
		void AddInteriorCell(RecordCopy a_cell);
		// A reference placed in a cell that must be added too. It goes into the persistent group if it's flagged
		// persistent; a_persistentGroup puts one there that isn't, which the game then treats the same.
		// A cell's terrain (LAND) is added so too, and is always temporary.
		void AddPlaced(RecordCopy a_reference, FormID a_cell, bool a_persistentGroup = false);

		// Lists a plugin of the load order as a master though no record needs it.
		void RequireMaster(std::uint32_t a_plugin);
		void RequireGeneratedMaster();
		// The header's next object ID is at least this; it's always past the plugin's own records.
		void RaiseNextObjectID(std::uint32_t a_objectID);

		[[nodiscard]] bool Contains(FormID a_id) const noexcept { return _ids.contains(a_id.value); }
		[[nodiscard]] const RecordCopy* Find(FormID a_id) const noexcept;   // as it was added; null when it wasn't
		[[nodiscard]] std::size_t Size() const noexcept { return _ids.size(); }

		// The file. The same records give the same bytes, whatever order they came in. Throws RecordError.
		[[nodiscard]] std::vector<std::uint8_t> Build() const;

	private:
		struct Cell
		{
			RecordCopy record;
			std::optional<CellGrid> grid;   // none: the worldspace's persistent cell, or an interior
		};
		struct Children
		{
			std::map<std::uint32_t, RecordCopy> persistent;
			std::map<std::uint32_t, RecordCopy> temporary;
		};
		struct Held
		{
			FourCC signature{ 0 };
			std::uint32_t parent{ 0 };      // a cell's worldspace, a reference's cell
		};

		void Take(const RecordCopy& a_record, std::uint32_t a_parent);
		[[nodiscard]] std::uint32_t OwnSlot() const noexcept;

		const LoadOrder& _order;
		OutputOptions _options;
		std::map<FourCC, std::map<std::uint32_t, RecordCopy>> _records;
		std::map<std::uint32_t, std::map<std::uint32_t, Cell>> _cells;   // by world (0: the interiors), then FormID
		std::map<std::uint32_t, Children> _placed;                       // by cell, then FormID
		std::unordered_map<std::uint32_t, Held> _ids;
		std::set<std::uint32_t> _requiredMasters;
		bool _generatedMasterRequired{ false };
		std::uint32_t _nextObjectID{ 0x800 };
	};

	// What's wrong with a plugin this library could have written: structure, counts, groups, cells in the wrong block,
	// references outside their cell's groups, FormIDs of no master, a master's ONAM, records twice. Empty when nothing is. Only the described types' contents are looked into.
	[[nodiscard]] std::vector<std::string> CheckPlugin(std::span<const std::uint8_t> a_bytes);

	// Checks the bytes, writes them beside the target, reads them back and puts them in its place, so the target is
	// always a whole file. Throws std::runtime_error, leaving the target as it was.
	void WritePlugin(const std::filesystem::path& a_path, std::span<const std::uint8_t> a_bytes);
}
