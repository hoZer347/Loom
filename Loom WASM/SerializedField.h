#pragma once

#include "Loom API.h"

#include "Guid.h"

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>


namespace Loom
{
	struct LoomObject;

	enum struct FieldType
	{
		Bool,
		Int,
		UInt,
		Int64,
		UInt64,
		Float,
		Double,
		String,
		Vec2,
		Vec3,
		Vec4,
		FloatArray,

		// A pointer to another LoomObject. Written as that object's guid, which
		// is the whole reason objects carry one.
		Reference,

		// Values for a shader's variables. The inspector leaves them to the
		// component, which knows the shader that declares them.
		Uniforms,

		// A state machine's state, written as the name it is registered under.
		State,

		// Raw words, such as a mesh's UV layers, written as integers so every
		// bit comes back.
		UIntArray,

		// A file in the project, written as its path as a String is. The
		// editor offers the project's files of its extensions to pick from, or
		// its folders where it has none.
		Asset,

		// Text that may run over several lines, written as a String is. The
		// editor draws it in a box tall enough to show them.
		MultilineText,

		// Files in the project, each written as an Asset is, in brackets. The
		// editor draws each as an Asset field.
		AssetList,

		// The base of an Attribute<float> or Attribute<int>, written as a Float
		// or Int is. Reading sets the base, so its listeners and triggers hear
		// of it, and the modifiers over it are runtime only.
		AttributeFloat,
		AttributeInt,

		// A value kept in a file of its own, derived from FileBacked and written
		// as that file's path as an Asset is. Reading loads the file when it
		// exists. The editor draws the path as an Asset field of its extensions,
		// with a Save and a Load button.
		FileBacked,
	};

	#pragma region Names

	// In front of a Serial's or Button's name, the category of the one
	// declared before it.
	inline constexpr std::string_view previous_category = ".../";

	// The part of a Serial's or Button's name after its categories, which the
	// editor labels it with, and the categories before it, which it groups it
	// under. Either is empty when the name has none.
	LOOM_API std::string_view NameDisplay(std::string_view name);
	LOOM_API std::string_view NameCategory(std::string_view name);

	// A member's identifier as a label: "m_fieldOfView" reads "Field Of View".
	LOOM_API std::string NameFromIdentifier(const char* identifier);

	#pragma endregion

	/**
	* Loom::SerializedField
	* - One member of a LoomObject that the scene format knows about
	* - Holds what type it is and where it lives; the pointer is into the object
	*   that registered the field, so a field never outlives its owner
	* - A field is identified by where it sits in the list, which is the order
	*   the Serial members were declared in. Its name, when its Serial was given
	*   one, is only what the editor labels and groups it by; otherwise the
	*   editor labels it after the member that holds it
	*/
	struct LOOM_API SerializedField final
	{
		#pragma region Fields

		FieldType type = FieldType::Int;
		void* data = nullptr;

		// Reference fields only. A member declared as some derived type cannot
		// be assigned through a LoomObject** - its LoomObject subobject is not
		// necessarily at offset zero - so the casts are generated where the real
		// type is still known.
		LoomObject* (*get_reference)(void*) = nullptr;
		void (*set_reference)(void*, LoomObject*) = nullptr;
		bool (*accepts_reference)(LoomObject*) = nullptr;

		// The Serial's count of changes, which Read and SetReference add to.
		// Whatever else writes through data calls Changed after.
		unsigned long long* version = nullptr;

		// The object that declared the field.
		LoomObject* owner = nullptr;

		// The name the Serial was given, if any: "Display", or "Category/Display"
		// with '/' between nested categories, a ".../" in front already put
		// back to the category it stood for. Copied, so it outlives the module
		// that declared it.
		std::string name;

		#pragma endregion

		#pragma region Names

		// Asset, AssetList and FileBacked fields only: what the files it names may end in, such as
		// ".shader", the one it is filed under first, or none for a folder.
		// Copied for the same reason.
		std::vector<std::string> extensions;

		// Whether file ends in one of extensions, in any case.
		bool AcceptsFile(std::string_view file) const;

		// The part of the name after its categories, which the editor labels
		// the field with, and the categories before it, which it groups the
		// field under. Either is empty when the name has none.
		std::string_view Display() const;
		std::string_view Category() const;

		#pragma endregion

		#pragma region Text

		// The scene-file text for the current value, and the reverse. Reading a
		// reference resolves the guid against the objects that exist right now
		// and answers false when the target has not been built yet, which is the
		// loader's cue to come back to it.
		std::string Write() const;
		bool Read(const std::string& text) const;
		void Changed() const;

		#pragma endregion

	private:
		#pragma region Text

		bool ReadValue(const std::string& text) const;

		template <typename T>
		std::string WriteArray(const std::vector<T>& values) const;

		template <typename T>
		bool ReadArray(const std::string& text, std::vector<T>& values) const;

		// A long array's last Write, kept with the bytes it was written from:
		// writing a mesh's vertices out again each time the editor compares a
		// scene is most of what that costs. The copies of a field share it, as
		// they share the values.
		struct WrittenArray
		{
			std::vector<std::byte> bytes;
			std::string text;
		};

		mutable std::shared_ptr<WrittenArray> m_written{ };

		#pragma endregion

	public:
		#pragma region References

		LoomObject* GetReference() const;
		void SetReference(LoomObject* object) const;

		// What handing this field an object would put in it: the object itself
		// when the field holds its type, otherwise the first of a GameObject's
		// components that fits, so a GameObject fills a field declared as one of
		// its components. A scene stands in for its root GameObject, which the
		// hierarchy draws as the scene. Null when nothing fits.
		LoomObject* ReferenceFor(LoomObject* object) const;

		// Everything at or under top, a scene or a GameObject, that this field
		// could hold, in the order the hierarchy draws them: the scene, then
		// each GameObject before its components and its children.
		std::vector<LoomObject*> ReferencesUnder(LoomObject& top) const;

		#pragma endregion
	};

};
