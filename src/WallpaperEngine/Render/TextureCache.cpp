#include "TextureCache.h"

#include "AlbumTexture.h"
#include "WallpaperEngine/FileSystem/Container.h"

#include "CTexture.h"
#include "WallpaperEngine/Assets/AssetLoadException.h"
#include "WallpaperEngine/Render/Helpers/ContextAware.h"

#include "WallpaperEngine/Data/Model/Project.h"
#include "WallpaperEngine/Data/Model/Property.h"
#include "WallpaperEngine/Data/Parsers/TextureParser.h"

#include <stb_image.h>

extern "C" {
#include <libavformat/avformat.h>
}

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <cstring>
#include <fstream>
#include <limits>
#include <optional>
#include <set>

using namespace WallpaperEngine::Render;
using namespace WallpaperEngine::FileSystem;
using namespace WallpaperEngine::Data::Parsers;
using namespace WallpaperEngine::Data::Assets;

TextureCache::TextureCache (RenderContext& context) : Helpers::ContextAware (context) {
    // these textures are special cases, so make sure they're created only upon request
    this->m_currentThumbnail = std::make_shared<AlbumTexture> (this->getContext ());

#if !NDEBUG
    glObjectLabel (GL_TEXTURE, this->m_currentThumbnail->getTextureID (0), -1, "$mediaThumbnail");
#endif

    this->m_previousThumbnail = std::make_shared<AlbumTexture> (this->getContext ());

#if !NDEBUG
    glObjectLabel (GL_TEXTURE, this->m_previousThumbnail->getTextureID (0), -1, "$mediaPreviousThumbnail");
#endif

    // load the latest texture (if available)
    this->m_currentThumbnail->load ();

    // add these to the cache and return the right one
    this->store ("$mediaThumbnail", this->m_currentThumbnail);
    this->store ("$mediaPreviousThumbnail", this->m_previousThumbnail);

    this->m_mediaCallback = this->getContext ().getMediaSource ().addAlbumArtListener (
	[this] (const Media::MediaSource::MediaInfo& data) {
	    if (this->m_currentThumbnail->isReady ()) {
		// copy over pixel data and setup the new texture with the new data
		this->m_previousThumbnail->copyContents (*this->m_currentThumbnail);
	    }

	    // load the next image
	    this->m_currentThumbnail->load ();
	}
    );
}

TextureCache::~TextureCache () { this->m_mediaCallback (); }

std::shared_ptr<const TextureProvider> TextureCache::resolve (const std::string& filename) {
    if (const auto found = this->m_textureCache.find (filename); found != this->m_textureCache.end ()) {
	return found->second;
    }

    // search for the texture in all the different containers just in case
    for (const auto& project : this->getContext ().getApp ().getBackgrounds () | std::views::values) {
	try {
	    const auto contents = project->assetLocator->texture (filename);
	    auto stream = BinaryReader (contents);

	    // Create metadata loader lambda that captures the assetLocator
	    // so we need to construct the full path here
	    auto metadataLoader = [&project] (const std::string& metaFilename) -> std::string {
		std::filesystem::path fullPath = std::filesystem::path ("materials") / metaFilename;
		return project->assetLocator->readString (fullPath);
	    };

	    auto parsedTexture = TextureParser::parse (stream, filename, metadataLoader);
	    auto texture = std::make_shared<CTexture> (this->getContext (), std::move (parsedTexture));

#if !NDEBUG
	    glObjectLabel (GL_TEXTURE, texture->getTextureID (0), -1, filename.c_str ());
#endif

	    this->store (filename, texture);

	    return texture;
	} catch (AssetLoadException&) {
	    // ignored, this happens if we're looking at the wrong background
	}
    }

    // TODO: FILL IN WITH A CHECKERED PATTERN TEXTURE INSTEAD?
    throw AssetLoadException ("Cannot find file", filename, std::error_code ());
}

/** Width and height of a video's picture */
static std::optional<std::pair<int, int>> videoSize (const std::filesystem::path& file) {
    AVFormatContext* format = nullptr;

    if (avformat_open_input (&format, file.c_str (), nullptr, nullptr) < 0) {
	return std::nullopt;
    }

    std::optional<std::pair<int, int>> result;

    if (avformat_find_stream_info (format, nullptr) >= 0) {
	if (const int index = av_find_best_stream (format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0); index >= 0) {
	    const auto* parameters = format->streams[index]->codecpar;

	    if (parameters->width > 0 && parameters->height > 0) {
		result = std::pair { parameters->width, parameters->height };
	    }
	}
    }

    avformat_close_input (&format);
    return result;
}

std::shared_ptr<const TextureProvider>
TextureCache::resolveUser (const Data::Model::Project& project, const std::string& property, const TextureProvider& own) {
    const auto found = project.properties.find (property);

    if (found == project.properties.end () || own.getRealWidth () == 0 || own.getRealHeight () == 0) {
	return nullptr;
    }

    const std::string value = found->second->toString ();

    if (value.empty ()) {
	return nullptr;
    }

    // WE 2.9.23 (FUN_1401f8130 and what it calls): the picture is never stretched, it is cut to the shape of the
    // slot's own texture, centred
    const double aspect = static_cast<double> (own.getRealWidth ()) / static_cast<double> (own.getRealHeight ());
    const std::string key = "user:" + project.workshopId + ":" + value + ":" + std::to_string (aspect);

    // a file that failed is stored as nullptr, so it is reported once
    if (const auto cached = this->m_textureCache.find (key); cached != this->m_textureCache.end ()) {
	return cached->second;
    }

    this->store (key, nullptr);

    try {
	// WE takes no absolute paths; here --set-property can point at any picture on the disk
	const std::filesystem::path file = value.starts_with ("/") && std::filesystem::is_regular_file (value)
	    ? std::filesystem::path (value)
	    : project.assetLocator->physicalPath (value);

	std::string extension = file.extension ().string ();
	std::ranges::transform (extension, extension.begin (), [] (const unsigned char c) { return std::tolower (c); });

	static const std::set<std::string> videos
	    = { ".mp4", ".wmv", ".avi", ".m4v", ".mov", ".webm", ".mkv", ".gif" };
	const bool video = videos.contains (extension);

	int width = 0;
	int height = 0;
	std::unique_ptr<stbi_uc, decltype (&stbi_image_free)> pixels (nullptr, stbi_image_free);

	if (video) {
	    const auto size = videoSize (file);

	    if (!size.has_value ()) {
		sLog.error ("Cannot read the user video ", file.string ());
		return nullptr;
	    }

	    width = size->first;
	    height = size->second;
	} else {
	    int channels = 0;
	    pixels.reset (stbi_load (file.c_str (), &width, &height, &channels, 4));

	    if (pixels == nullptr) {
		sLog.error ("Cannot read the user picture ", file.string (), ": ", stbi_failure_reason ());
		return nullptr;
	    }
	}

	int cutWidth = width;
	int cutHeight = height;

	if (static_cast<double> (width) / static_cast<double> (height) <= aspect) {
	    cutHeight = std::clamp (static_cast<int> (width / aspect), 1, height);
	} else {
	    cutWidth = std::clamp (static_cast<int> (height * aspect), 1, width);
	}

	auto mipmap = std::make_shared<Mipmap> ();
	mipmap->width = cutWidth;
	mipmap->height = cutHeight;

	if (video) {
	    std::ifstream stream (file, std::ios::binary);
	    const auto size = std::filesystem::file_size (file);
	    if (size > static_cast<uintmax_t> (std::numeric_limits<int>::max ())) {
		sLog.error ("The user video is too large (2 GiB at most) ", file.string ());
		return nullptr;
	    }
	    mipmap->uncompressedSize = static_cast<int> (size);
	    mipmap->uncompressedData = std::make_unique<char[]> (mipmap->uncompressedSize);

	    if (!stream.read (mipmap->uncompressedData.get (), mipmap->uncompressedSize)) {
		sLog.error ("Cannot read the user video ", file.string ());
		return nullptr;
	    }
	} else {
	    const size_t row = static_cast<size_t> (cutWidth) * 4;
	    mipmap->uncompressedSize = static_cast<int> (row * cutHeight);
	    mipmap->uncompressedData = std::make_unique<char[]> (mipmap->uncompressedSize);

	    for (int y = 0; y < cutHeight; y++) {
		const size_t from = static_cast<size_t> (y + (height - cutHeight) / 2) * width + (width - cutWidth) / 2;
		std::memcpy (mipmap->uncompressedData.get () + row * y, pixels.get () + from * 4, row);
	    }
	}

	auto header = std::make_unique<Texture> ();
	header->flags = TextureFlags_ClampUVs | (own.getFlags () & TextureFlags_NoInterpolation);
	header->width = header->textureWidth = cutWidth;
	header->height = header->textureHeight = cutHeight;
	header->format = TextureFormat_ARGB8888;
	header->imageCount = 1;
	header->images[0].push_back (mipmap);

	if (video) {
	    header->flags |= TextureFlags_Video;
	    header->videoAspect = aspect;
	}

	auto texture = std::make_shared<CTexture> (this->getContext (), std::move (header));
	this->store (key, texture);

	sLog.out ("Using ", file.string (), " for ", property);

	return texture;
    } catch (std::exception& ex) {
	sLog.error ("Cannot use the user texture ", value, " for ", property, ": ", ex.what ());
	return nullptr;
    }
}

void TextureCache::store (const std::string& name, std::shared_ptr<const TextureProvider> texture) {
    this->m_textureCache.insert_or_assign (name, texture);
}
