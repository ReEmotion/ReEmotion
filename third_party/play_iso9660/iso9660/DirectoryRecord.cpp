#include <string.h>
#include <stdexcept>
#include "DirectoryRecord.h"

using namespace ISO9660;

CDirectoryRecord::CDirectoryRecord()
{
	memset(&m_name, 0, sizeof(m_name));
}

CDirectoryRecord::CDirectoryRecord(Framework::CStream* stream)
{
	auto start = stream->Tell();
	m_length = stream->Read8();
	if(!m_length) return;
	if(m_length < 34 || (start % 2048) + m_length > 2048 || m_length > stream->GetLength() - start)
		throw std::runtime_error("Invalid ISO directory record length");
	m_exLength = stream->Read8();
	m_position = stream->Read32();
	if(stream->Read32_MSBF() != m_position || m_exLength) throw std::runtime_error("Invalid ISO extent");
	m_dataLength = stream->Read32();
	if(stream->Read32_MSBF() != m_dataLength) throw std::runtime_error("Invalid ISO size");
	stream->Seek(7, Framework::STREAM_SEEK_CUR);
	m_flags = stream->Read8();
	if((m_flags & 2) && !m_dataLength) throw std::runtime_error("Empty ISO directory extent");
	if((m_flags & 0x80) || stream->Read16() || stream->Read16() != 1 || stream->Read16_MSBF() != 1)
		throw std::runtime_error("Unsupported ISO interleave, multi-extent or volume");
	uint8 nameSize = stream->Read8();
	if(!nameSize || 33U + nameSize > m_length) throw std::runtime_error("Invalid ISO name length");
	stream->Read(m_name, nameSize);
	m_name[nameSize] = 0x00;
	if(nameSize != 1 || static_cast<unsigned char>(m_name[0]) > 1)
		for(unsigned i = 0; i < nameSize; ++i)
			if(static_cast<unsigned char>(m_name[i]) < 32 || static_cast<unsigned char>(m_name[i]) > 126 || m_name[i] == '/' || m_name[i] == '\\' || m_name[i] == ':')
				throw std::runtime_error("Invalid ISO identifier");

	int skipAmount = m_length - (0x21 + nameSize);
	if(skipAmount > 0)
	{
		stream->Seek(skipAmount, Framework::STREAM_SEEK_CUR);
	}
}

CDirectoryRecord::~CDirectoryRecord()
{
}

uint8 CDirectoryRecord::GetLength() const
{
	return m_length;
}

bool CDirectoryRecord::IsDirectory() const
{
	return (m_flags & 0x02) != 0;
}

const char* CDirectoryRecord::GetName() const
{
	return m_name;
}

uint32 CDirectoryRecord::GetPosition() const
{
	return m_position;
}

uint32 CDirectoryRecord::GetDataLength() const
{
	return m_dataLength;
}
