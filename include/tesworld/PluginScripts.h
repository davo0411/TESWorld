#pragma once

#include "tesworld/PluginRecords.h"

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

// A record's scripts (VMAD) as values, in the form today's game has them: version 5, object format 2. Encode writes that,
// and Decode refuses another, as well as arrays and the fragments of a quest's stages.
//
// Text is the bytes the plugin holds. FormIDs are numbered as the record they're in is, so a RecordCopy's are the load
// order's or the output's own.
namespace tesworld::plugin
{
	struct ScriptObject
	{
		std::uint32_t formID{ 0 };
		std::int16_t alias{ -1 };      // of the quest `formID` is; -1 for the record itself

		friend bool operator==(const ScriptObject&, const ScriptObject&) = default;
	};

	struct ScriptProperty
	{
		static constexpr std::uint8_t kEdited = 1;

		std::string name;
		std::variant<ScriptObject, std::string, std::int32_t, float, bool> value;
		std::uint8_t flags{ kEdited };

		friend bool operator==(const ScriptProperty&, const ScriptProperty&) = default;
	};

	struct Script
	{
		std::string name;
		std::uint8_t flags{ 0 };       // 0: attached by this record itself
		std::vector<ScriptProperty> properties;

		friend bool operator==(const Script&, const Script&) = default;
	};

	// Any record's VMAD but a quest's, a topic's, a package's, a perk's or a scene's.
	struct RecordScripts
	{
		std::vector<Script> scripts;

		friend bool operator==(const RecordScripts&, const RecordScripts&) = default;
	};

	struct AliasScripts
	{
		std::int16_t alias{ 0 };       // its number (ALST)
		std::vector<Script> scripts;

		friend bool operator==(const AliasScripts&, const AliasScripts&) = default;
	};

	// A quest's VMAD.
	struct QuestScripts
	{
		std::uint32_t quest{ 0 };      // its own FormID, which each alias repeats
		std::vector<Script> scripts;
		std::vector<AliasScripts> aliases;

		friend bool operator==(const QuestScripts&, const QuestScripts&) = default;
	};

	extern template RecordScripts Decode<RecordScripts>(std::span<const std::uint8_t>);
	extern template QuestScripts Decode<QuestScripts>(std::span<const std::uint8_t>);
	extern template std::vector<std::uint8_t> Encode<RecordScripts>(const RecordScripts&);
	extern template std::vector<std::uint8_t> Encode<QuestScripts>(const QuestScripts&);
}
