#include "EditorLog.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string_view>
#include <vector>


namespace Loom
{
	namespace
	{
		#pragma region Paths

		bool IsSeparator(char c)
		{
			return c == '/' || c == '\\';
		};

		// Windows paths compare without case, and either separator.
		char Folded(char c)
		{
			return IsSeparator(c) ? '/' : (char)std::tolower((unsigned char)c);
		};

		// At a character no file name holds, so a name with spaces is kept whole.
		bool EndsPath(char c)
		{
			return std::string_view("<>:\"|?*").find(c) != std::string_view::npos;
		};

		// The size of the text when the folder is not in it.
		size_t Find(const std::string& text, size_t from, const std::string& folder)
		{
			const auto found = std::search(
				text.begin() + from,
				text.end(),
				folder.begin(),
				folder.end(),
				[](char a, char b) { return Folded(a) == Folded(b); });

			return (size_t)(found - text.begin());
		};

		// A root as the text names it, '/' separated and without a trailing one.
		std::string Folder(const std::string& folder)
		{
			std::string root = std::filesystem::path(folder).lexically_normal().generic_string();

			while (!root.empty() && IsSeparator(root.back()))
				root.pop_back();

			return root;
		};

		// Where a name may end inside a run; the longest that is a file wins.
		bool MayEndName(char c)
		{
			return std::string_view(" (),;'.").find(c) != std::string_view::npos;
		};

		std::optional<EditorLog::Link> FileLink(const std::string& project, const std::string& text, size_t start)
		{
			std::error_code code;

			for (size_t end = text.size(); end > start; end--)
			{
				if (end < text.size() && !MayEndName(text[end]))
					continue;

				std::filesystem::path path = std::filesystem::path(project) / text.substr(start, end - start);

				if (std::filesystem::is_regular_file(path, code))
					return EditorLog::Link{ start, end - start, path.make_preferred().string() };
			};

			return std::nullopt;
		};

		#pragma endregion

		#pragma region Links

		// A whole number at, moved past. Zero when there is none.
		int Number(const std::string& text, size_t& at)
		{
			int value = 0;

			const auto [end, error] = std::from_chars(text.data() + at, text.data() + text.size(), value);

			if (error != std::errc{ } || value < 1)
				return 0;

			at = (size_t)(end - text.data());

			return value;
		};

		// MSVC's "(line)" or "(line,column)" straight after a link, taken into it.
		void ReadLocation(const std::string& text, EditorLog::Link& link)
		{
			size_t at = link.start + link.length;

			if (at >= text.size() || text[at] != '(')
				return;

			at++;

			const int line = Number(text, at);

			if (!line)
				return;

			int column = 0;

			if (at < text.size() && text[at] == ',')
			{
				at++;
				column = Number(text, at);

				if (!column)
					return;
			};

			if (at >= text.size() || text[at] != ')')
				return;

			link.line = line;
			link.column = column;
			link.length = at + 1 - link.start;
		};

		bool Covered(const EditorLog::Line& line, size_t at)
		{
			return std::any_of(
				line.links.begin(),
				line.links.end(),
				[at](const EditorLog::Link& link) { return at >= link.start && at < link.start + link.length; });
		};

		// An absolute path starts the line, follows whitespace, or follows one of these.
		bool MayStartPath(const std::string& text, size_t at)
		{
			constexpr std::string_view opens_path = "\"'(<[=>";

			return at == 0
				|| std::isspace((unsigned char)text[at - 1])
				|| opens_path.find(text[at - 1]) != std::string_view::npos;
		};

		// A file outside every root, from the project, else from the engine, else by its name.
		std::string Shown(const std::string& path, const std::string& project, const std::string& engine)
		{
			const std::filesystem::path file(path);

			for (const std::string* root : { &project, &engine })
			{
				if (root->empty())
					continue;

				const std::filesystem::path relative = file.lexically_relative(*root);

				if (!relative.empty())
					return relative.generic_string();
			};

			return file.filename().generic_string();
		};

		// Links an absolute path to a file that is there, shown relative to a root.
		void AddAbsoluteLinks(EditorLog::Line& line, const std::string& project, const std::string& engine)
		{
			struct Replacement
			{
				size_t start;
				size_t length;
				size_t shown;
			};

			const std::string text = line.text;
			std::string result;
			std::vector<Replacement> replaced;
			std::vector<EditorLog::Link> added;
			size_t copied = 0;

			for (size_t at = 0; at < text.size(); at++)
			{
				if (!MayStartPath(text, at) || Covered(line, at))
					continue;

				const std::filesystem::path candidate(text.substr(at));

				if (!candidate.is_absolute())
					continue;

				size_t run = at + candidate.root_path().native().size();

				while (run < text.size() && !EndsPath(text[run]))
					run++;

				std::optional<EditorLog::Link> link = FileLink("", text.substr(0, run), at);

				if (!link)
					continue;

				const std::string shown = Shown(link->path, project, engine);

				result.append(text, copied, at - copied);
				replaced.push_back({ at, link->length, shown.size() });

				copied = at + link->length;
				at = copied - 1;

				link->start = result.size();
				link->length = shown.size();
				result += shown;
				added.push_back(std::move(*link));
			};

			if (replaced.empty())
				return;

			result.append(text, copied);

			for (EditorLog::Link& link : line.links)
			{
				const size_t original = link.start;

				for (const Replacement& replacement : replaced)
					if (replacement.start + replacement.length <= original)
						link.start = link.start + replacement.shown - replacement.length;
			};

			line.text = std::move(result);

			for (EditorLog::Link& link : added)
				line.links.push_back(std::move(link));

			std::sort(
				line.links.begin(),
				line.links.end(),
				[](const EditorLog::Link& a, const EditorLog::Link& b) { return a.start < b.start; });
		};

		struct RootMatch
		{
			size_t at = 0;
			const std::string* root = nullptr;
		};

		// The first root the text names from a separator on, the deepest at a tie, or at the text's size for none.
		RootMatch NextRoot(const std::string& text, size_t from, const std::vector<std::string>& roots)
		{
			RootMatch best{ text.size(), nullptr };

			for (const std::string& root : roots)
			{
				size_t at = Find(text, from, root);

				// The folder itself, or another whose name starts with it, is not under it.
				while (at < text.size() && (at + root.size() >= text.size() || !IsSeparator(text[at + root.size()])))
					at = Find(text, at + root.size(), root);

				if (at < best.at || (at == best.at && at < text.size() && root.size() > best.root->size()))
					best = { at, &root };
			};

			return best;
		};

		EditorLog::Line Local(const std::string& text, const std::string& project, const std::string& engine, bool is_error)
		{
			EditorLog::Line local{ "", is_error, { } };

			std::vector<std::string> roots;

			for (const std::string* root : { &project, &engine })
				if (!root->empty())
					roots.push_back(*root);

			size_t from = 0;
			RootMatch match = NextRoot(text, from, roots);

			while (match.at < text.size())
			{
				local.text.append(text, from, match.at - from);
				from = match.at + match.root->size() + 1;

				const RootMatch next = NextRoot(text, from, roots);
				const size_t start = local.text.size();

				for (; from < next.at && !EndsPath(text[from]); from++)
					local.text += IsSeparator(text[from]) ? '/' : text[from];

				if (std::optional<EditorLog::Link> link = FileLink(*match.root, local.text, start))
					local.links.push_back(std::move(*link));

				match = next;
			};

			local.text.append(text, from);

			AddAbsoluteLinks(local, project, engine);

			for (EditorLog::Link& link : local.links)
				ReadLocation(local.text, link);

			return local;
		};

		#pragma endregion
	};

	#pragma region Installing

	EditorLog& EditorLog::Get()
	{
		static EditorLog log;
		return log;
	};

	EditorLog::~EditorLog()
	{
		Uninstall();
	};

	void EditorLog::Install()
	{
		std::scoped_lock lock(mutex);

		if (installed)
			return;

		previous_out = std::cout.rdbuf();
		previous_err = std::cerr.rdbuf();

		out_sink.log = this;
		out_sink.passthrough = previous_out;
		out_sink.is_error = false;

		err_sink.log = this;
		err_sink.passthrough = previous_err;
		err_sink.is_error = true;

		std::cout.rdbuf(&out_sink);
		std::cerr.rdbuf(&err_sink);

		installed = true;
	};

	void EditorLog::Uninstall()
	{
		std::scoped_lock lock(mutex);

		if (!installed)
			return;

		std::cout.rdbuf(previous_out);
		std::cerr.rdbuf(previous_err);

		installed = false;
	};

	#pragma endregion

	#pragma region Lines

	void EditorLog::Clear()
	{
		std::scoped_lock lock(mutex);

		dropped += lines.size();
		lines.clear();
	};

	void EditorLog::SetProject(const std::string& folder)
	{
		std::scoped_lock lock(mutex);

		project = Folder(folder);
	};

	void EditorLog::SetEngine(const std::string& folder)
	{
		std::scoped_lock lock(mutex);

		engine = Folder(folder);
	};

	void EditorLog::ForEach(const std::function<void(size_t, const Line&)>& visit) const
	{
		std::scoped_lock lock(mutex);

		for (size_t i = 0; i < lines.size(); i++)
			visit(dropped + i, lines[i]);
	};

	#pragma endregion

	#pragma region Sink

	void EditorLog::Sink::Put(char c)
	{
		if (c == '\r')
			return;

		if (c == '\n')
		{
			log->lines.push_back(Local(pending, log->project, log->engine, is_error));

			if (log->lines.size() > max_lines)
			{
				const size_t excess = log->lines.size() - max_lines;

				log->lines.erase(log->lines.begin(), log->lines.begin() + excess);
				log->dropped += excess;
			};

			pending.clear();
		}
		else pending += c;
	};

	int EditorLog::Sink::overflow(int c)
	{
		if (c == EOF)
			return !EOF;

		// The build's worker thread writes to the same stream.
		std::scoped_lock lock(log->mutex);

		Put((char)c);

		// A pipe whose reader went away would otherwise stop the log hearing it.
		if (passthrough)
			passthrough->sputc((char)c);

		return c;
	};

	int EditorLog::Sink::sync()
	{
		std::scoped_lock lock(log->mutex);

		// Without passing the flush on, redirected stdout never reaches the file.
		if (passthrough)
			passthrough->pubsync();

		return 0;
	};

	std::streamsize EditorLog::Sink::xsputn(const char* s, std::streamsize n)
	{
		std::scoped_lock lock(log->mutex);

		for (std::streamsize i = 0; i < n; i++)
			Put(s[i]);

		if (passthrough)
			passthrough->sputn(s, n);

		return n;
	};

	#pragma endregion
};
