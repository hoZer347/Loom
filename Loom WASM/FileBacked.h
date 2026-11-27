#pragma once

#include "Loom API.h"

#include <filesystem>
#include <string>


namespace Loom
{
	/**
	* Loom::FileBacked
	* - The base of a value kept in a file of its own: a Serial of a type derived
	*   from it writes the file's path to the scene, as an Asset does, and Save
	*   and Load move the value to and from that file
	* - A derived type names the extensions of its files as an Asset does, first
	*   the one it is filed under:
	*   static constexpr std::array fileBackedExtensions{ ".nn" };
	* - The editor's inspector draws the path as an Asset field of those
	*   extensions, with a Save and a Load button under it
	* - Reading a scene Loads the file when it exists, and a Load that throws is
	*   logged and leaves the scene opening
	*/
	struct LOOM_API FileBacked
	{
		virtual ~FileBacked() = default;

		// Writes the value to file.
		virtual void Save(const std::filesystem::path& file) const = 0;

		// Replaces the value with the one in file, throwing when it cannot.
		virtual void Load(const std::filesystem::path& file) = 0;

		// The file's path from the project folder, with '/' between folders.
		std::string path;
	};
};
