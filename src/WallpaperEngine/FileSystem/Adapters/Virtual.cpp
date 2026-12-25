#include "Virtual.h"

#include "WallpaperEngine/Assets/AssetLoadException.h"

#include <cstring>

using namespace WallpaperEngine::FileSystem;
using namespace WallpaperEngine::FileSystem::Adapters;

ReadStreamSharedPtr VirtualAdapter::open (const std::filesystem::path& path) const {
    const auto file = this->files.find (path);

    if (file == this->files.end ()) {
	throw std::filesystem::filesystem_error ("Cannot find file", path, std::error_code ());
    }

    // a fresh stream on every open: handing out the stored one meant the second reader of a file started at
    // its end and got "" (the second commands/copy pass in workshop 1444077782, 3510729512, 3650020234)
    const auto& stored = file->second;
    auto buffer = std::make_unique<char[]> (stored->m_size);
    std::memcpy (buffer.get (), stored->m_buffer.get (), stored->m_size);
    return std::make_shared<MemoryStream> (std::move (buffer), stored->m_size);
}

bool VirtualAdapter::exists (const std::filesystem::path& path) const { return this->files.contains (path); }

std::filesystem::path VirtualAdapter::physicalPath (const std::filesystem::path& path) const {
    throw std::filesystem::filesystem_error ("Virtual adapter does not support realpath", path, std::error_code ());
}

void VirtualAdapter::add (const std::filesystem::path& path, const char* data) {
    size_t length = strlen (data);
    auto buffer = std::make_unique<char[]> (length);
    std::memcpy (buffer.get (), data, length);

    this->add (path, std::make_shared<MemoryStream> (std::move (buffer), length));
}

void VirtualAdapter::add (const std::filesystem::path& path, const JSON& data) { this->add (path, data.dump ()); }

void VirtualAdapter::add (const std::filesystem::path& path, const std::string& data) {
    auto buffer = std::make_unique<char[]> (data.size ());
    std::memcpy (buffer.get (), data.data (), data.size ());

    this->add (path, std::make_shared<MemoryStream> (std::move (buffer), data.size ()));
}

void VirtualAdapter::add (const std::filesystem::path& path, MemoryStreamSharedPtr stream) {
    this->files.insert_or_assign (path, stream);
}

bool VirtualFactory::handlesMountpoint (const std::filesystem::path& path) const { return path.string () == "virtual"; }

AdapterSharedPtr VirtualFactory::create (const std::filesystem::path& path) const {
    return std::make_unique<VirtualAdapter> ();
}
