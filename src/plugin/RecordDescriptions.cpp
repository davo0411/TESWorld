#include "Layout.h"
#include "tesworld/PluginScripts.h"

#include <array>
#include <cstddef>
#include <iterator>

// The records Skyrim SE's LOD plugins copy or write: worldspaces, cells, what's placed in them, every kind of base object
// that can have distant LOD, and the quests that run dynamic LOD. Subrecord lists and sizes come from surveying real plugins, with the game's own loaders to settle doubts
// (addresses are SkyrimSE 1.6.1170's); the links are held to another reader's over a whole load order
// (tesworld-plugindump --links).
namespace tesworld::plugin
{
	using namespace layout;

	namespace
	{
		using FileStatsLayout = Payload<Field<&FileStats::version>, Field<&FileStats::records>, Field<&FileStats::nextObjectID>>;
		using CellGridLayout = Payload<Field<&CellGrid::x>, Field<&CellGrid::y>, Field<&CellGrid::hideLand>>;

		using PlacementLayout = Payload<Field<&Placement::x>, Field<&Placement::y>, Field<&Placement::z>,
			Field<&Placement::angleX>, Field<&Placement::angleY>, Field<&Placement::angleZ>>;
		using EnableParentLayout = Payload<LinkField<&EnableParent::reference>, Field<&EnableParent::flags>>;

		// RNAM: the cell and its references, with a count. Every pair is Y first: of 189,704 references in Skyrim.esm whose
		// X and Y differ, all are in the cell they're listed for that way round, and none the other.
		struct LargeReferencesLayout
		{
			static bool Read(std::span<const std::uint8_t> a_data, LargeReferences& a_value)
			{
				Cursor cursor{ a_data };
				std::uint32_t count{};
				if (!cursor.Read(a_value.y) || !cursor.Read(a_value.x) || !cursor.Read(count) || cursor.Left() != std::size_t{ count } * 8) return false;
				a_value.references.resize(count);
				return std::ranges::all_of(a_value.references, [&](LargeReference& a_one) { return cursor.Read(a_one.formID) && cursor.Read(a_one.y) && cursor.Read(a_one.x); });
			}
			static std::vector<std::uint8_t> Write(const LargeReferences& a_value)
			{
				std::vector<std::uint8_t> bytes;
				Append(bytes, a_value.y);
				Append(bytes, a_value.x);
				Append(bytes, static_cast<std::uint32_t>(a_value.references.size()));
				for (const auto& one : a_value.references) {
					Append(bytes, one.formID);
					Append(bytes, one.y);
					Append(bytes, one.x);
				}
				return bytes;
			}
		};

		// Scripts as values (PluginScripts.h): what ScriptsLayout walks, of version 5 and object format 2.
		struct ScriptValues
		{
			static constexpr std::int16_t kVersion = 5;
			static constexpr std::int16_t kFormat = 2;

			static bool ReadText(Cursor& a_cursor, std::string& a_text)
			{
				std::uint16_t length{};
				if (!a_cursor.Read(length)) return false;
				const auto at = a_cursor.at;
				if (!a_cursor.Skip(length)) return false;
				a_text.assign(reinterpret_cast<const char*>(a_cursor.data.data()) + at, length);
				return true;
			}
			static void WriteCount(std::vector<std::uint8_t>& a_bytes, std::size_t a_count, const char* a_what)
			{
				if (a_count > 0xFFFF) throw RecordError(std::string("too many ") + a_what + " in a script: " + std::to_string(a_count));
				Append(a_bytes, static_cast<std::uint16_t>(a_count));
			}
			static void WriteText(std::vector<std::uint8_t>& a_bytes, const std::string& a_text)
			{
				WriteCount(a_bytes, a_text.size(), "characters");
				a_bytes.insert(a_bytes.end(), a_text.begin(), a_text.end());
			}

			// Two bytes of nothing, the alias, the FormID.
			static bool ReadObject(Cursor& a_cursor, ScriptObject& a_object)
			{
				std::uint16_t unused{};
				return a_cursor.Read(unused) && unused == 0 && a_cursor.Read(a_object.alias) && a_cursor.Read(a_object.formID);
			}
			static void WriteObject(std::vector<std::uint8_t>& a_bytes, const ScriptObject& a_object)
			{
				Append(a_bytes, std::uint16_t{ 0 });
				Append(a_bytes, a_object.alias);
				Append(a_bytes, a_object.formID);
			}

			static bool ReadProperty(Cursor& a_cursor, ScriptProperty& a_property)
			{
				std::uint8_t type{};
				if (!ReadText(a_cursor, a_property.name) || !a_cursor.Read(type) || !a_cursor.Read(a_property.flags)) return false;
				switch (type) {
				case 1: return ReadObject(a_cursor, a_property.value.emplace<ScriptObject>());
				case 2: return ReadText(a_cursor, a_property.value.emplace<std::string>());
				case 3: return a_cursor.Read(a_property.value.emplace<std::int32_t>());
				case 4: return a_cursor.Read(a_property.value.emplace<float>());
				case 5: {
					std::uint8_t set{};
					if (!a_cursor.Read(set) || set > 1) return false;
					a_property.value = set == 1;
					return true;
				}
				default: return false;
				}
			}
			static void WriteProperty(std::vector<std::uint8_t>& a_bytes, const ScriptProperty& a_property)
			{
				WriteText(a_bytes, a_property.name);
				Append(a_bytes, static_cast<std::uint8_t>(a_property.value.index() + 1));   // the variant is in the types' order
				Append(a_bytes, a_property.flags);
				if (const auto* object = std::get_if<ScriptObject>(&a_property.value)) WriteObject(a_bytes, *object);
				else if (const auto* text = std::get_if<std::string>(&a_property.value)) WriteText(a_bytes, *text);
				else if (const auto* number = std::get_if<std::int32_t>(&a_property.value)) Append(a_bytes, *number);
				else if (const auto* real = std::get_if<float>(&a_property.value)) Append(a_bytes, *real);
				else Append(a_bytes, static_cast<std::uint8_t>(std::get<bool>(a_property.value) ? 1 : 0));
			}

			static bool ReadList(Cursor& a_cursor, std::vector<Script>& a_scripts)
			{
				std::int16_t version{};
				std::int16_t format{};
				std::uint16_t count{};
				if (!a_cursor.Read(version) || version != kVersion || !a_cursor.Read(format) || format != kFormat || !a_cursor.Read(count)) return false;
				for (std::uint16_t i = 0; i < count; ++i) {
					auto& script = a_scripts.emplace_back();
					std::uint16_t properties{};
					if (!ReadText(a_cursor, script.name) || !a_cursor.Read(script.flags) || !a_cursor.Read(properties)) return false;
					for (std::uint16_t p = 0; p < properties; ++p) {
						if (!ReadProperty(a_cursor, script.properties.emplace_back())) return false;
					}
				}
				return true;
			}
			static void WriteList(std::vector<std::uint8_t>& a_bytes, const std::vector<Script>& a_scripts)
			{
				Append(a_bytes, kVersion);
				Append(a_bytes, kFormat);
				WriteCount(a_bytes, a_scripts.size(), "scripts");
				for (const auto& script : a_scripts) {
					WriteText(a_bytes, script.name);
					Append(a_bytes, script.flags);
					WriteCount(a_bytes, script.properties.size(), "properties");
					for (const auto& property : script.properties) WriteProperty(a_bytes, property);
				}
			}
		};

		struct RecordScriptsLayout
		{
			static bool Read(std::span<const std::uint8_t> a_data, RecordScripts& a_value)
			{
				Cursor cursor{ a_data };
				return ScriptValues::ReadList(cursor, a_value.scripts) && cursor.Left() == 0;
			}
			static std::vector<std::uint8_t> Write(const RecordScripts& a_value)
			{
				std::vector<std::uint8_t> bytes;
				ScriptValues::WriteList(bytes, a_value.scripts);
				return bytes;
			}
		};

		// After the scripts: the fragments' version, how many, their script's name (here none), then the aliases.
		struct QuestScriptValuesLayout
		{
			static constexpr std::int8_t kFragmentVersion = 2;

			static bool Read(std::span<const std::uint8_t> a_data, QuestScripts& a_value)
			{
				Cursor cursor{ a_data };
				std::int8_t version{};
				std::uint16_t fragments{};
				std::uint16_t name{};
				std::uint16_t aliases{};
				if (!ScriptValues::ReadList(cursor, a_value.scripts) || !cursor.Read(version) || version != kFragmentVersion || !cursor.Read(fragments) || fragments != 0 ||
					!cursor.Read(name) || name != 0 || !cursor.Read(aliases)) return false;
				for (std::uint16_t i = 0; i < aliases; ++i) {
					ScriptObject owner;
					if (!ScriptValues::ReadObject(cursor, owner) || (i != 0 && owner.formID != a_value.quest)) return false;
					a_value.quest = owner.formID;
					auto& alias = a_value.aliases.emplace_back(AliasScripts{ .alias = owner.alias });
					if (!ScriptValues::ReadList(cursor, alias.scripts)) return false;
				}
				return cursor.Left() == 0;
			}
			static std::vector<std::uint8_t> Write(const QuestScripts& a_value)
			{
				std::vector<std::uint8_t> bytes;
				ScriptValues::WriteList(bytes, a_value.scripts);
				Append(bytes, kFragmentVersion);
				Append(bytes, std::uint16_t{ 0 });
				Append(bytes, std::uint16_t{ 0 });
				ScriptValues::WriteCount(bytes, a_value.aliases.size(), "aliases");
				for (const auto& alias : a_value.aliases) {
					if (a_value.quest == 0) throw RecordError("a quest's alias scripts need the quest's own FormID");
					ScriptValues::WriteObject(bytes, { a_value.quest, alias.alias });
					ScriptValues::WriteList(bytes, alias.scripts);
				}
				return bytes;
			}
		};

		template <class T>
		struct LayoutOf;
		template <>
		struct LayoutOf<FileStats> { using Type = FileStatsLayout; };
		template <>
		struct LayoutOf<CellGrid> { using Type = CellGridLayout; };
		template <>
		struct LayoutOf<Placement> { using Type = PlacementLayout; };
		template <>
		struct LayoutOf<EnableParent> { using Type = EnableParentLayout; };
		template <>
		struct LayoutOf<LargeReferences> { using Type = LargeReferencesLayout; };
		template <>
		struct LayoutOf<RecordScripts> { using Type = RecordScriptsLayout; };
		template <>
		struct LayoutOf<QuestScripts> { using Type = QuestScriptValuesLayout; };

		// ---- Payloads that branch

		// VMAD: the scripts attached to a record and their properties. Only the form without the fragments that topics,
		// packages, perks and scenes append: those would be bytes left over, so refused. A quest's is QuestScriptsLayout.
		struct ScriptsLayout
		{
			static bool Entry(Cursor& a_cursor, const SubrecordVisitor& a_visitor, std::int16_t a_version, std::int16_t a_format)
			{
				const std::size_t status = a_version >= 4 ? 1 : 0;
				std::uint16_t properties{};
				if (!Sized<std::uint16_t>::Walk(a_cursor, a_visitor) || !a_cursor.Skip(status) || !a_cursor.Read(properties)) return false;
				for (std::uint16_t p = 0; p < properties; ++p) {
					std::uint8_t type{};
					if (!Sized<std::uint16_t>::Walk(a_cursor, a_visitor) || !a_cursor.Read(type) || !a_cursor.Skip(status)) return false;
					if (!Value(a_cursor, a_visitor, a_format, type)) return false;
				}
				return true;
			}

			// The versions, how many scripts, and the scripts.
			static bool List(Cursor& a_cursor, const SubrecordVisitor& a_visitor, std::int16_t& a_format)
			{
				std::int16_t version{};
				std::uint16_t scripts{};
				if (!a_cursor.Read(version) || !a_cursor.Read(a_format) || !a_cursor.Read(scripts)) return false;
				if (version < 2 || version > 5 || a_format < 1 || a_format > 2) return false;
				for (std::uint16_t s = 0; s < scripts; ++s) {
					if (!Entry(a_cursor, a_visitor, version, a_format)) return false;
				}
				return true;
			}

			static bool Object(Cursor& a_cursor, const SubrecordVisitor& a_visitor, std::int16_t a_format)
			{
				// A FormID and an alias: the FormID last since format 2.
				return a_format == 1 ? WalkAll<Link, Bytes<4>>(a_cursor, a_visitor) : WalkAll<Bytes<4>, Link>(a_cursor, a_visitor);
			}

			static bool Value(Cursor& a_cursor, const SubrecordVisitor& a_visitor, std::int16_t a_format, std::uint8_t a_type)
			{
				if (a_type >= 11 && a_type <= 15) {
					std::uint32_t count{};
					if (!a_cursor.Read(count)) return false;
					for (std::uint32_t i = 0; i < count; ++i) {
						if (!Value(a_cursor, a_visitor, a_format, static_cast<std::uint8_t>(a_type - 10))) return false;
					}
					return true;
				}
				switch (a_type) {
				case 0: return true;
				case 1: return Object(a_cursor, a_visitor, a_format);
				case 2: return Sized<std::uint16_t>::Walk(a_cursor, a_visitor);
				case 3:
				case 4: return a_cursor.Skip(4);
				case 5: return a_cursor.Skip(1);
				default: return false;
				}
			}

			static bool Walk(Cursor& a_cursor, const SubrecordVisitor& a_visitor)
			{
				std::int16_t format{};
				return List(a_cursor, a_visitor, format);
			}
		};

		// A quest's VMAD: its scripts, then a version, how many stages run a fragment, the fragments' script, each
		// fragment (stage, index, its script and function), and the scripts of its aliases, each led by the alias.
		struct QuestScriptsLayout
		{
			static bool Walk(Cursor& a_cursor, const SubrecordVisitor& a_visitor)
			{
				std::int16_t format{};
				if (!ScriptsLayout::List(a_cursor, a_visitor, format)) return false;
				if (a_cursor.Left() == 0) return true;
				std::int8_t version{};
				std::uint16_t fragments{};
				if (!a_cursor.Read(version) || version != 2 || !a_cursor.Read(fragments) || !Sized<std::uint16_t>::Walk(a_cursor, a_visitor)) return false;
				for (std::uint16_t f = 0; f < fragments; ++f) {
					if (!WalkAll<Bytes<9>, Sized<std::uint16_t>, Sized<std::uint16_t>>(a_cursor, a_visitor)) return false;
				}
				std::uint16_t aliases{};
				if (!a_cursor.Read(aliases)) return false;
				for (std::uint16_t a = 0; a < aliases; ++a) {
					if (!ScriptsLayout::Object(a_cursor, a_visitor, format) || !ScriptsLayout::List(a_cursor, a_visitor, format)) return false;
				}
				return true;
			}
		};

		// XLKR: a keyword and the reference linked to by it; version 25 and before, only the reference.
		struct LinkedReference
		{
			static bool Walk(Cursor& a_cursor, const SubrecordVisitor& a_visitor)
			{
				return a_cursor.Left() == 4 ? Link::Walk(a_cursor, a_visitor) : WalkAll<Link, Link>(a_cursor, a_visitor);
			}
		};

		// A patrol point's PDTO: what's said there, a topic (type 0) or a topic's subtype as four letters (1).
		struct PatrolTopic
		{
			static bool Walk(Cursor& a_cursor, const SubrecordVisitor& a_visitor)
			{
				std::uint32_t type{};
				if (!a_cursor.Read(type) || type > 1) return false;
				return type == 0 ? Link::Walk(a_cursor, a_visitor) : a_cursor.Skip(4);
			}
		};

		// COED: an item's owner, then a global variable for an NPC or a rank for a faction, then the item's condition.
		struct ItemOwner
		{
			static bool Walk(Cursor& a_cursor, const SubrecordVisitor& a_visitor)
			{
				if (a_cursor.Left() != 12) return false;
				const auto owner = a_visitor.link(a_cursor.at);
				a_cursor.at += 4;
				const auto type = owner == 0 ? std::optional<FourCC>(MakeFourCC('F', 'A', 'C', 'T')) : a_visitor.typeOf ? a_visitor.typeOf(owner) : std::nullopt;
				if (type == MakeFourCC('N', 'P', 'C', '_')) a_visitor.link(a_cursor.at);
				else if (type != MakeFourCC('F', 'A', 'C', 'T')) return false;
				a_cursor.at += 8;
				return true;
			}
		};

		// ---- Subrecords many records share

		constexpr auto kEditorID = Sub<"EDID", Rest>();
		constexpr auto kScripts = Since(18, Older::Refuse, Sub<"VMAD", ScriptsLayout>());
		constexpr auto kBounds = Sub<"OBND", Bytes<12>>();
		constexpr auto kFullName = Localized<"FULL">();

		// A model, the hashes of its textures and the texture sets that replace its own. The hashes are only for loading
		// the textures early; before version 40 they're laid out another way (0x1401E6400), and reading them as today's
		// would take a hash for a count. An alternate texture has its index since version 15 (0x1401E7700).
		using AlternateTextures = Payload<Counted<std::uint32_t, Sized<std::uint32_t>, Link, Bytes<4>>>;
		constexpr auto kModel = Sub<"MODL", Rest>();
		constexpr auto kModelHashes = Since(40, Older::Drop, Sub<"MODT", Rest>());
		constexpr auto kModelTextures = Since(15, Older::Refuse, SubOf<"MODS", AlternateTextures>());

		// Destruction: health, then stages, each with an explosion, its debris and perhaps a model of its own.
		constexpr auto kDestruction = Sub<"DEST", Bytes<8>>();
		constexpr auto kStage = Sub<"DSTD", Bytes<8>, Link, Link, Bytes<4>>();
		constexpr auto kStageModel = Sub<"DMDL", Rest>();
		constexpr auto kStageHashes = Since(40, Older::Drop, Sub<"DMDT", Rest>());
		constexpr auto kStageTextures = Since(15, Older::Refuse, SubOf<"DMDS", AlternateTextures>());
		constexpr auto kStageEnd = Sub<"DSTF">();

		constexpr auto kKeywordCount = Sub<"KSIZ", Bytes<4>>();
		constexpr auto kKeywords = Sub<"KWDA", Each<Link>>();

		// ---- Records

		constexpr SubrecordDescription kTES4[]{
			SubOf<"HEDR", FileStatsLayout>(), Sub<"CNAM", Rest>(), Sub<"SNAM", Rest>(), Sub<"MAST", Rest>(), Sub<"DATA", Bytes<8>>(),
			Sub<"ONAM", Each<Link>>(), Sub<"SCRN", Rest>(), Sub<"INTV", Bytes<4>>(), Sub<"INCC", Bytes<4>>(),
		};

		constexpr SubrecordDescription kKYWD[]{ kEditorID, Sub<"CNAM", Bytes<4>>() };

		constexpr SubrecordDescription kSTAT[]{
			kEditorID, kScripts, kBounds, kModel, kModelHashes, kModelTextures,
			Sub<"DNAM", Bytes<4>, Link, Tail<Bytes<4>>>(),   // the steepest slope its material shows on, the material, flags
			Sub<"MNAM", Bytes<4 * 260>>(),                   // a model for each LOD level; the game never reads it (0x140281D60)
		};

		constexpr SubrecordDescription kMSTT[]{
			kEditorID, kScripts, kBounds, kFullName, kModel, kModelHashes, kModelTextures,
			kDestruction, kStage, kStageModel, kStageHashes, kStageTextures, kStageEnd, kKeywordCount, kKeywords,
			Sub<"DATA", Bytes<1>>(), Sub<"SNAM", Link>(),
		};

		constexpr SubrecordDescription kTREE[]{
			kEditorID, kScripts, kBounds, kModel, kModelHashes, kModelTextures,
			Sub<"PFIG", Link>(), Sub<"SNAM", Link>(), Sub<"PFPC", Bytes<4>>(), kFullName, Sub<"CNAM", Bytes<48>>(),
		};

		constexpr SubrecordDescription kACTI[]{
			kEditorID, kScripts, kBounds, kFullName, kModel, kModelHashes, kModelTextures,
			kDestruction, kStage, kStageModel, kStageHashes, kStageTextures, kStageEnd, kKeywordCount, kKeywords,
			Sub<"PNAM", Bytes<4>>(), Sub<"SNAM", Link>(), Sub<"VNAM", Link>(), Sub<"WNAM", Link>(), Localized<"RNAM">(),
			Sub<"FNAM", Bytes<2>>(), Sub<"KNAM", Link>(),
		};

		constexpr SubrecordDescription kTACT[]{
			kEditorID, kScripts, kBounds, kFullName, kModel, kModelHashes, kModelTextures,
			kDestruction, kStage, kStageModel, kStageHashes, kStageTextures, kStageEnd, kKeywordCount, kKeywords,
			Sub<"PNAM", Bytes<4>>(), Sub<"SNAM", Link>(), Sub<"FNAM", Bytes<2>>(), Sub<"VNAM", Link>(),
		};

		constexpr SubrecordDescription kDOOR[]{
			kEditorID, kScripts, kBounds, kFullName, kModel, kModelHashes, kModelTextures,
			kDestruction, kStage, kStageModel, kStageHashes, kStageTextures, kStageEnd,
			Sub<"SNAM", Link>(), Sub<"ANAM", Link>(), Sub<"BNAM", Link>(), Sub<"FNAM", Bytes<1>>(),
		};

		constexpr SubrecordDescription kCONT[]{
			kEditorID, kScripts, kBounds, kFullName, kModel, kModelHashes, kModelTextures,
			Sub<"COCT", Bytes<4>>(), Sub<"CNTO", Link, Bytes<4>>(), Sub<"COED", ItemOwner>(),
			kDestruction, kStage, kStageModel, kStageHashes, kStageTextures, kStageEnd,
			Sub<"DATA", Bytes<5>>(), Sub<"SNAM", Link>(), Sub<"QNAM", Link>(),
		};

		constexpr SubrecordDescription kFURN[]{
			kEditorID, kScripts, kBounds, kFullName, kModel, kModelHashes, kModelTextures,
			kDestruction, kStage, kStageModel, kStageHashes, kStageTextures, kStageEnd, kKeywordCount, kKeywords,
			Sub<"PNAM", Bytes<4>>(), Sub<"FNAM", Bytes<2>>(),
			Since(37, Older::Refuse, Sub<"KNAM", Link>()),   // a marker's keyword before that (0x140268A30)
			Sub<"MNAM", Bytes<4>>(), Sub<"WBDT", Bytes<2>>(), Sub<"NAM1", Link>(),
			Sub<"ENAM", Bytes<4>>(), Sub<"NAM0", Bytes<4>>(), Sub<"FNMK", Link>(), Sub<"FNPR", Bytes<4>>(), Sub<"XMRK", Rest>(),
		};

		constexpr SubrecordDescription kFLOR[]{
			kEditorID, kScripts, kBounds, kFullName, kModel, kModelHashes, kModelTextures,
			kDestruction, kStage, kStageModel, kStageHashes, kStageTextures, kStageEnd, kKeywordCount, kKeywords,
			Sub<"PNAM", Bytes<4>>(), Localized<"RNAM">(), Sub<"FNAM", Bytes<2>>(), Sub<"PFIG", Link>(), Sub<"SNAM", Link>(), Sub<"PFPC", Bytes<4>>(),
		};

		constexpr SubrecordDescription kLIGH[]{
			kEditorID, kScripts, kBounds, kModel, kModelHashes, kModelTextures,
			kDestruction, kStage, kStageModel, kStageHashes, kStageTextures, kStageEnd, kFullName, Sub<"ICON", Rest>(), Sub<"MICO", Rest>(),
			Sub<"DATA", Bytes<48>>(), Sub<"FNAM", Bytes<4>>(), Sub<"SNAM", Link>(),
		};

		// A collection's parts: a base, then where it stands (position, rotation, scale), as often as it does.
		constexpr SubrecordDescription kSCOL[]{
			kEditorID, kScripts, kBounds, kModel, kModelHashes, kModelTextures, Sub<"ONAM", Link>(), Sub<"DATA", Each<Bytes<28>>>(),
		};

		constexpr SubrecordDescription kCELL[]{
			kEditorID, kFullName,
			Sub<"DATA", Bytes<1>, Tail<Bytes<1>>>(), SubOf<"XCLC", CellGridLayout>(), Sub<"XCLL", Rest>(),
			Sub<"TVDT", Bytes<684>>(),                       // what can be seen from the cell (0x1402B2640)
			Sub<"MHDT", Rest>(), Sub<"LTMP", Link>(), Sub<"LNAM", Bytes<4>>(), Sub<"XCLW", Bytes<4>>(), Sub<"XNAM", Rest>(),
			Sub<"XCLR", Each<Link>>(), Sub<"XLCN", Link>(), Sub<"XWCN", Bytes<4>>(), Sub<"XWCS", Bytes<4>>(), Sub<"XWCU", Each<Bytes<16>>>(),
			Sub<"XCWT", Link>(), Sub<"XOWN", Link>(), Sub<"XRNK", Bytes<4>>(), Sub<"XILL", Link>(), Sub<"XWEM", Rest>(), Sub<"XCCM", Link>(),
			Sub<"XCAS", Link>(), Sub<"XEZN", Link>(), Sub<"XCMO", Link>(), Sub<"XCIM", Link>(),
		};

		constexpr SubrecordDescription kWRLD[]{
			kEditorID,
			Sub<"RNAM", Bytes<4>, Counted<std::uint32_t, Link, Bytes<4>>>(),   // a cell's large references
			Sub<"MHDT", Rest>(), kFullName, Sub<"WCTR", Bytes<4>>(), Sub<"LTMP", Link>(), Sub<"XEZN", Link>(), Sub<"XLCN", Link>(),
			Sub<"WNAM", Link>(), Sub<"PNAM", Bytes<2>>(), Sub<"CNAM", Link>(), Sub<"NAM2", Link>(), Sub<"NAM3", Link>(), Sub<"NAM4", Bytes<4>>(),
			Sub<"DNAM", Bytes<8>>(), Sub<"ICON", Rest>(), kModel, kModelHashes, kModelTextures, Sub<"MNAM", Rest>(), Sub<"ONAM", Bytes<16>>(),
			Sub<"NAMA", Bytes<4>>(), Sub<"DATA", Bytes<1>>(), Sub<"NAM0", Bytes<8>>(), Sub<"NAM9", Bytes<8>>(), Sub<"ZNAM", Link>(),
			Sub<"NNAM", Rest>(), Sub<"XNAM", Rest>(), Sub<"TNAM", Rest>(), Sub<"UNAM", Rest>(), Sub<"XWEM", Rest>(),
			Sub<"OFST", Rest>(),                              // where the cells are in its own file: worthless in another
		};

		// What's placed in a cell. From a survey of 1.1 million references in 171 plugins, versions 17 to 44
		// (tesworld-plugindump --survey): in each place called a link here, every value but 0 is the FormID of a record,
		// nearly always of one type; in the others they're numbers, or name records of every type by chance. The
		// order of the subrecords differs from plugin to plugin, so this one is only the commonest.
		constexpr auto kBase = Sub<"NAME", Link>();
		constexpr auto kOwner = Sub<"XOWN", Link>();
		constexpr auto kEnableParent = SubOf<"XESP", EnableParentLayout>();
		constexpr auto kPersistentLocation = Sub<"XLRL", Link>();
		constexpr auto kScale = Sub<"XSCL", Bytes<4>>();
		constexpr auto kPlacement = SubOf<"DATA", PlacementLayout>();

		constexpr SubrecordDescription kREFR[]{
			kEditorID, kScripts, kBase,
			Sub<"XMBO", Bytes<12>>(),                        // half a multibound's size
			Sub<"XPRM", Bytes<32>>(),                        // a primitive: size, color, opacity, shape
			Sub<"XTRI", Bytes<4>>(),                         // its collision layer, a number (all below 0x800)
			Sub<"XOCP", Bytes<36>>(), Sub<"XPOD", Link, Link>(), Sub<"XPTL", Bytes<36>>(),   // occlusion planes, portals and their rooms
			Sub<"XRMR", Bytes<4>>(), Sub<"LNAM", Link>(),    // a room: how many it links to and flags; its lighting template
			Sub<"XPRD", Bytes<4>>(), Sub<"XPPA">(),          // a patrol point: how long to idle; the marker before its script
			Sub<"INAM", Link>(),                             // a room's image space, or a patrol point's idle (always 0)
			Sub<"SCHR", Bytes<20>>(), Sub<"SCTX", Rest>(),   // what's left of an embedded script; all 64 alike, without a FormID
			SubOf<"PDTO", Payload<PatrolTopic>>(),
			Sub<"XLRM", Link>(), Sub<"XMBP">(), Sub<"XRGD", Each<Bytes<28>>>(), Sub<"XRGB", Bytes<12>>(),
			Sub<"XMRK">(), Sub<"FNAM", Bytes<1>>(), kFullName, Sub<"TNAM", Bytes<2>>(),      // a map marker
			Sub<"XRDS", Bytes<4>>(), Sub<"XLIG", Bytes<16>, Tail<Bytes<4>>>(), Sub<"XEMI", Link>(),
			Sub<"XWCN", Bytes<4>>(), Sub<"XWCU", Each<Bytes<16>>>(), Sub<"XCVL", Bytes<12>>(), Sub<"XCZC", Link>(), Sub<"XCZA", Zeros<4>>(),
			Sub<"XPWR", Link>(), Sub<"XLTW", Link>(), Sub<"XMBR", Link>(), Sub<"XSPC", Link>(), Sub<"XATR", Link>(),
			Sub<"XTEL", Link, Bytes<28>>(), Sub<"XTNM", Link>(), Sub<"XNDP", Link, Bytes<4>>(),   // a door's other side; its navmesh triangle
			Sub<"XLOC", Bytes<4>, Link, Bytes<12>>(),        // a lock: level, key, flags
			Sub<"XLIB", Link>(), kOwner, Sub<"XRNK", Bytes<4>>(), Sub<"XCNT", Bytes<4>>(), Sub<"XEZN", Link>(),
			Sub<"XLCM", Bytes<4>>(), Sub<"XACT", Bytes<4>>(), Sub<"XALP", Bytes<2>>(), Sub<"XFVC", Bytes<4>>(), Sub<"XHTW", Bytes<4>>(),
			Sub<"XAPD", Bytes<1>>(), Sub<"XAPR", Link, Bytes<4>>(), Sub<"XLRT", Link>(), SubOf<"XLKR", Payload<LinkedReference>>(),
			Sub<"XLCN", Link>(), Sub<"XIS2">(), kEnableParent, kPersistentLocation, kScale, Sub<"ONAM">(), kPlacement,
		};

		// An actor: 16,940 of them, with nothing a reference doesn't have but the horse.
		constexpr SubrecordDescription kACHR[]{
			kEditorID, kScripts, kBase, Sub<"XRGD", Each<Bytes<28>>>(), Sub<"XRGB", Bytes<12>>(),
			Sub<"XPRD", Bytes<4>>(), Sub<"XPPA">(), Sub<"INAM", Link>(), SubOf<"PDTO", Payload<PatrolTopic>>(),
			Sub<"XLCM", Bytes<4>>(), kOwner, Sub<"XEZN", Link>(), Sub<"XAPD", Bytes<1>>(), Sub<"XAPR", Link, Bytes<4>>(), Sub<"XHOR", Link>(),
			Sub<"XLRT", Link>(), SubOf<"XLKR", Payload<LinkedReference>>(), Sub<"XLCN", Link>(), Sub<"XIS2">(),
			kEnableParent, kPersistentLocation, kScale, kPlacement,
		};

		// A placed hazard (586) and a placed projectile (44), with what they've been seen to have.
		constexpr SubrecordDescription kPHZD[]{ kScripts, kBase, kEnableParent, kPersistentLocation, kScale, kPlacement };
		constexpr SubrecordDescription kPGRE[]{ kBase, kOwner, kEnableParent, kScale, kPlacement };

		// A cell's terrain, all of 56,127 in 171 plugins, versions 16 to 44: quadrant textures, and layers with where they show.
		// Every value but 0 called a link here is the FormID of a landscape texture, or of none there is.
		constexpr SubrecordDescription kLAND[]{
			Sub<"DATA", Bytes<4>>(),                         // which of the rest it has
			Sub<"VNML", Bytes<33 * 33 * 3>>(), Sub<"VHGT", Bytes<4 + 33 * 33 + 3>>(), Sub<"VCLR", Bytes<33 * 33 * 3>>(),
			Sub<"BTXT", Link, Bytes<4>>(), Sub<"ATXT", Link, Bytes<4>>(), Sub<"VTXT", Each<Bytes<8>>>(),
		};

		// A quest with nothing but scripts and aliases that are a given reference, as DynDOLOD's two are. Conditions,
		// stages, objectives and the other ways to fill an alias aren't described.
		constexpr SubrecordDescription kQUST[]{
			kEditorID, Since(18, Older::Refuse, SubOf<"VMAD", Payload<QuestScriptsLayout>>()), kFullName,
			Sub<"DNAM", Bytes<12>>(),                        // flags, priority, 255, 0, the quest's type
			Sub<"NEXT">(), Sub<"ANAM", Bytes<4>>(),          // the next alias' number
			Sub<"ALST", Bytes<4>>(), Sub<"ALID", Rest>(), Sub<"FNAM", Bytes<4>>(), Sub<"ALFR", Link>(), Sub<"ALED">(),
		};

		constexpr RecordDescription kRecords[]{
			{ MakeFourCC('T', 'E', 'S', '4'), kTES4 },
			{ MakeFourCC('K', 'Y', 'W', 'D'), kKYWD },
			{ MakeFourCC('A', 'C', 'T', 'I'), kACTI },
			{ MakeFourCC('T', 'A', 'C', 'T'), kTACT },
			{ MakeFourCC('C', 'O', 'N', 'T'), kCONT },
			{ MakeFourCC('D', 'O', 'O', 'R'), kDOOR },
			{ MakeFourCC('L', 'I', 'G', 'H'), kLIGH },
			{ MakeFourCC('S', 'T', 'A', 'T'), kSTAT },
			{ MakeFourCC('S', 'C', 'O', 'L'), kSCOL },
			{ MakeFourCC('M', 'S', 'T', 'T'), kMSTT },
			{ MakeFourCC('T', 'R', 'E', 'E'), kTREE },
			{ MakeFourCC('F', 'L', 'O', 'R'), kFLOR },
			{ MakeFourCC('F', 'U', 'R', 'N'), kFURN },
			{ MakeFourCC('C', 'E', 'L', 'L'), kCELL },
			{ MakeFourCC('W', 'R', 'L', 'D'), kWRLD },
			{ MakeFourCC('Q', 'U', 'S', 'T'), kQUST },
			// These have no group of their own. Nor is it known what else changed with their layouts over the versions.
			{ MakeFourCC('R', 'E', 'F', 'R'), kREFR, false },
			{ MakeFourCC('A', 'C', 'H', 'R'), kACHR, false },
			{ MakeFourCC('P', 'H', 'Z', 'D'), kPHZD, false },
			{ MakeFourCC('P', 'G', 'R', 'E'), kPGRE, false },
			{ MakeFourCC('L', 'A', 'N', 'D'), kLAND, false },
		};
	}

	template <class T>
	T Decode(std::span<const std::uint8_t> a_data)
	{
		T value{};
		if (!LayoutOf<T>::Type::Read(a_data, value)) throw RecordError("subrecord doesn't have the layout described (" + std::to_string(a_data.size()) + " bytes)");
		return value;
	}

	template <class T>
	std::vector<std::uint8_t> Encode(const T& a_value)
	{
		return LayoutOf<T>::Type::Write(a_value);
	}

	template FileStats Decode<FileStats>(std::span<const std::uint8_t>);
	template CellGrid Decode<CellGrid>(std::span<const std::uint8_t>);
	template Placement Decode<Placement>(std::span<const std::uint8_t>);
	template EnableParent Decode<EnableParent>(std::span<const std::uint8_t>);
	template LargeReferences Decode<LargeReferences>(std::span<const std::uint8_t>);
	template RecordScripts Decode<RecordScripts>(std::span<const std::uint8_t>);
	template QuestScripts Decode<QuestScripts>(std::span<const std::uint8_t>);
	template std::vector<std::uint8_t> Encode<FileStats>(const FileStats&);
	template std::vector<std::uint8_t> Encode<CellGrid>(const CellGrid&);
	template std::vector<std::uint8_t> Encode<Placement>(const Placement&);
	template std::vector<std::uint8_t> Encode<EnableParent>(const EnableParent&);
	template std::vector<std::uint8_t> Encode<LargeReferences>(const LargeReferences&);
	template std::vector<std::uint8_t> Encode<RecordScripts>(const RecordScripts&);
	template std::vector<std::uint8_t> Encode<QuestScripts>(const QuestScripts&);

	const SubrecordDescription* RecordDescription::Find(FourCC a_signature) const noexcept
	{
		const auto found = std::ranges::find(subrecords, a_signature, &SubrecordDescription::signature);
		return found == subrecords.end() ? nullptr : &*found;
	}

	const RecordDescription* Describe(FourCC a_signature) noexcept
	{
		const auto found = std::ranges::find(kRecords, a_signature, &RecordDescription::signature);
		return found == std::end(kRecords) ? nullptr : found;
	}

	std::span<const RecordDescription> Descriptions() noexcept { return kRecords; }

	void Walk(const RecordDescription& a_record, FourCC a_signature, std::span<const std::uint8_t> a_data, const SubrecordVisitor& a_visitor)
	{
		const auto* description = a_record.Find(a_signature);
		if (!description) throw RecordError("no description of " + FourCCString(a_record.signature) + "'s " + FourCCString(a_signature));
		if (!description->walk(a_data, a_visitor)) {
			throw RecordError(FourCCString(a_record.signature) + "'s " + FourCCString(a_signature) + " doesn't have the layout described (" + std::to_string(a_data.size()) + " bytes)");
		}
	}
}
