#include "ExtensionLibrary.h"

#include "ExtensionRegistry.h"

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <ranges>
#include <string>
#include <system_error>

#ifdef _WIN32
	#define WIN32_LEAN_AND_MEAN
	#define NOMINMAX
	#include <Windows.h>
#else
	#include <dlfcn.h>
	#include <unistd.h>
#endif


namespace Loom
{
	namespace
	{
#ifdef _WIN32
		constexpr const char* library_extension = ".dll";
#else
		constexpr const char* library_extension = ".so";
#endif

		constexpr const char* copies_folder = "Loom Extensions";
		constexpr const char* other_editor = "it was built against another version of the editor";

		void* OpenModule(const std::filesystem::path& path)
		{
#ifdef _WIN32
			return LoadLibraryW(path.c_str());
#else
			return dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
		};

		std::string LastError()
		{
#ifdef _WIN32
			const DWORD error = GetLastError();

			return error == ERROR_PROC_NOT_FOUND ? other_editor : "error " + std::to_string(error);
#else
			return dlerror();
#endif
		};

		void* Symbol(void* module, const char* name)
		{
#ifdef _WIN32
			return (void*)GetProcAddress((HMODULE)module, name);
#else
			return dlsym(module, name);
#endif
		};

		void CloseModule(void* module)
		{
#ifdef _WIN32
			FreeLibrary((HMODULE)module);
#else
			dlclose(module);
#endif
		};

		void RemoveOwnedBy(const void* const owner)
		{
			if (owner == nullptr)
				return;

			std::erase_if(ExtensionRegistry::Panels(), [owner](const ExtensionRegistry::Panel& panel) { return panel.owner == owner; });
			std::erase_if(ExtensionRegistry::MenuItems(), [owner](const ExtensionRegistry::MenuItem& item) { return item.owner == owner; });
		};

		unsigned long ProcessId()
		{
#ifdef _WIN32
			return GetCurrentProcessId();
#else
			return (unsigned long)getpid();
#endif
		};
	};

	std::filesystem::path ExtensionLibrary::UserFolder()
	{
#ifdef _WIN32
		wchar_t* base = nullptr;
		size_t length = 0;
		std::filesystem::path folder;

		if (_wdupenv_s(&base, &length, L"LOCALAPPDATA") == 0 && base != nullptr)
			folder = std::filesystem::path(base) / "Loom" / "Extensions";

		free(base);

		return folder;
#else
		const char* base = std::getenv("HOME");

		return base != nullptr
			? std::filesystem::path(base) / ".local" / "share" / "Loom" / "Extensions"
			: std::filesystem::path();
#endif
	};

	void ExtensionLibrary::Load(const std::filesystem::path& folder)
	{
		std::error_code code;
		const std::filesystem::path copies = std::filesystem::temp_directory_path(code) / copies_folder;

		// What a crashed editor left; a running editor's copies are locked and stay.
		for (const std::filesystem::directory_entry& copy : std::filesystem::directory_iterator(copies, code))
			std::filesystem::remove(copy.path(), code);

		for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(folder, code))
			if (entry.path().extension() == library_extension)
				Open(entry.path());
	};

	void ExtensionLibrary::Open(const std::filesystem::path& library)
	{
		const std::string name = library.filename().string();
		std::error_code code;

		if (!std::filesystem::exists(library, code))
		{
			std::cerr << "Could not find the extension " << library.string() << "." << std::endl;
			return;
		};

		const std::filesystem::path copies = std::filesystem::temp_directory_path(code) / copies_folder;
		std::filesystem::create_directories(copies, code);

		const std::filesystem::path copy = copies / (std::to_string(ProcessId()) + " " + name);
		std::filesystem::copy_file(library, copy, std::filesystem::copy_options::overwrite_existing, code);

		if (code)
		{
			std::cerr << "Could not copy the extension " << name << " (" << code.message() << ")." << std::endl;
			return;
		};

		void* module = OpenModule(copy);

		if (module == nullptr)
		{
			std::cerr << "Could not load the extension " << name << " (" << LastError() << ")." << std::endl;
			std::filesystem::remove(copy, code);
			return;
		};

		const auto abi = (int(*)())Symbol(module, "LoomExtensionAbi");
		const auto start = (void(*)())Symbol(module, "LoomExtensionStart");
		const auto stop = (void(*)())Symbol(module, "LoomExtensionStop");

		const std::optional<std::string> refused = Admit({ abi, start, stop }, module, copy);

		if (!refused)
		{
			m_loaded.back().source = library;
			return;
		};

		std::cerr << "Skipped the extension " << name << ": " << *refused << std::endl;
		CloseModule(module);
		std::filesystem::remove(copy, code);
	};

	std::optional<std::string> ExtensionLibrary::Admit(const Entry& entry, void* module, const std::filesystem::path& copy)
	{
		if (entry.abi == nullptr || entry.start == nullptr || entry.stop == nullptr)
			return "it does not export LoomExtensionAbi, LoomExtensionStart and LoomExtensionStop.";

		if (entry.abi() != ExtensionAbi)
			return std::string(other_editor) + ".";

		try
		{
			entry.start();
		}
		catch (const std::exception& error)
		{
			RemoveOwnedBy(module);
			return error.what();
		};

		m_loaded.push_back({ module, entry.stop, copy });

		return std::nullopt;
	};

	void ExtensionLibrary::Stop(const Loaded& loaded)
	{
		try
		{
			loaded.stop();
		}
		catch (const std::exception& error)
		{
			std::cerr << "An extension failed to stop: " << error.what() << std::endl;
		};
	};

	void ExtensionLibrary::Free(const Loaded& loaded)
	{
		std::error_code code;

		RemoveOwnedBy(loaded.module);

		if (loaded.module != nullptr)
			CloseModule(loaded.module);

		std::filesystem::remove(loaded.copy, code);
	};

	void ExtensionLibrary::Unload()
	{
		for (const Loaded& loaded : m_loaded | std::views::reverse)
			Stop(loaded);

		for (const Loaded& loaded : m_loaded)
			Free(loaded);

		m_loaded.clear();
	};

	bool ExtensionLibrary::Close(const std::filesystem::path& library)
	{
		const std::filesystem::path wanted = library.lexically_normal();

		const auto found = std::find_if(m_loaded.begin(), m_loaded.end(), [&wanted](const Loaded& loaded)
		{
			return !loaded.source.empty() && loaded.source.lexically_normal() == wanted;
		});

		if (found == m_loaded.end())
			return false;

		Stop(*found);
		Free(*found);
		m_loaded.erase(found);

		return true;
	};
};
