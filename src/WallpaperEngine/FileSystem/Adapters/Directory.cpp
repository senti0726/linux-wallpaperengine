#include <filesystem>
#include <fstream>
#include <memory>
#include <strings.h>

#include "Directory.h"

#include "WallpaperEngine/Assets/AssetLoadException.h"

using namespace WallpaperEngine::FileSystem;
using namespace WallpaperEngine::FileSystem::Adapters;

// WE runs on Windows and finds files whatever their case: for a path that isn't there as written, take the entry that
// differs only in case at each step. Gives the path back unchanged when there is none
static std::filesystem::path anyCase (const std::filesystem::path& base, const std::filesystem::path& path) {
    const auto wanted = base / path;
    std::error_code error;

    if (std::filesystem::exists (wanted, error)) {
	return wanted;
    }

    auto found = base;

    for (const auto& part : path.relative_path ()) {
	if (std::filesystem::exists (found / part, error)) {
	    found /= part;
	    continue;
	}

	std::filesystem::path match;

	for (const auto& entry : std::filesystem::directory_iterator (found, error)) {
	    if (strcasecmp (entry.path ().filename ().c_str (), part.c_str ()) == 0) {
		match = entry.path ();
		break;
	    }
	}

	if (match.empty ()) {
	    return wanted;
	}

	found = match;
    }

    return found;
}

ReadStreamSharedPtr DirectoryAdapter::open (const std::filesystem::path& path) const {
    auto finalpath = std::filesystem::canonical (anyCase (this->basepath, path));

    if (finalpath.string ().find (this->basepath.string ()) != 0) {
	throw std::filesystem::filesystem_error ("Cannot find file", path, std::error_code ());
    }

    const auto status = std::filesystem::status (finalpath);

    if (!std::filesystem::exists (finalpath)) {
	throw std::filesystem::filesystem_error ("Cannot find file", path, std::error_code ());
    }

    if (!std::filesystem::is_regular_file (status)) {
	throw std::filesystem::filesystem_error ("Expected file but found a directory", path, std::error_code ());
    }

    return std::make_shared<std::ifstream> (finalpath);
}

bool DirectoryAdapter::exists (const std::filesystem::path& path) const {
    try {
	const auto finalpath = std::filesystem::canonical (anyCase (this->basepath, path));

	if (finalpath.string ().find (this->basepath.string ()) != 0) {
	    return false;
	}

	const auto status = std::filesystem::status (finalpath);

	if (!std::filesystem::exists (finalpath)) {
	    return false;
	}

	if (!std::filesystem::is_regular_file (status)) {
	    return false;
	}

	return true;
    } catch (std::filesystem::filesystem_error&) {
	return false;
    }
}

std::filesystem::path DirectoryAdapter::physicalPath (const std::filesystem::path& path) const {
    auto finalpath = std::filesystem::canonical (anyCase (this->basepath, path));

    if (finalpath.string ().find (this->basepath.string ()) != 0) {
	throw std::filesystem::filesystem_error ("Cannot find file", path, std::error_code ());
    }

    return finalpath;
}

bool DirectoryFactory::handlesMountpoint (const std::filesystem::path& path) const {
    try {
	const auto finalpath = std::filesystem::canonical (path);
	const auto status = std::filesystem::status (finalpath);

	return std::filesystem::exists (finalpath) && std::filesystem::is_directory (status);
    } catch (std::filesystem::filesystem_error&) {
	return false;
    }
}

AdapterSharedPtr DirectoryFactory::create (const std::filesystem::path& path) const {
    auto finalpath = std::filesystem::canonical (path);
    const auto status = std::filesystem::status (finalpath);

    if (!std::filesystem::exists (finalpath)) {
	throw std::filesystem::filesystem_error ("Cannot find directory", path, std::error_code ());
    }

    if (!std::filesystem::is_directory (status)) {
	throw std::filesystem::filesystem_error ("Expected directory but found a file", path, std::error_code ());
    }

    return std::make_unique<DirectoryAdapter> (finalpath);
}