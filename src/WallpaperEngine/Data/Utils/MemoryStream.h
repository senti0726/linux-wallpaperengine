#pragma once

#include <iostream>
#include <memory>

namespace WallpaperEngine::Data::Utils {
struct MemoryStream : std::istream, private std::streambuf {
    MemoryStream (std::unique_ptr<char[]> buffer, const size_t size) :
	std::istream (this), m_buffer (std::move (buffer)), m_size (size) {
	this->setg (this->m_buffer.get (), this->m_buffer.get (), this->m_buffer.get () + size);
    }

    std::streambuf::pos_type
    seekoff (std::streambuf::off_type off, std::ios_base::seekdir dir, std::ios_base::openmode which) override {
	const std::streambuf::off_type size = egptr () - eback ();
	const std::streambuf::off_type base
	    = dir == std::ios_base::cur ? gptr () - eback () : (dir == std::ios_base::end ? size : 0);
	// outside the file the seek fails: a texture's own sizes come here, and the next read would leave the buffer
	if (off < -base || off > size - base) {
	    return std::streambuf::pos_type (std::streambuf::off_type (-1));
	}
	setg (eback (), eback () + base + off, egptr ());
	return std::streambuf::pos_type (base + off);
    }

    std::unique_ptr<char[]> m_buffer;
    size_t m_size;
};

using MemoryStreamSharedPtr = std::shared_ptr<MemoryStream>;
using MemoryStreamUniquePtr = std::unique_ptr<MemoryStream>;
}