#include <stdlib.h>
#include <stdexcept>
#include "PathTableRecord.h"

using namespace ISO9660;

CPathTableRecord::CPathTableRecord(Framework::CStream& stream)
{
	if(stream.GetRemainingLength() < 8) throw std::runtime_error("Short ISO path record");
	m_nameLength = stream.Read8();
	m_exLength = stream.Read8();
	m_location = stream.Read32();
	m_parentDir = stream.Read16();
	if(m_exLength || m_nameLength + (m_nameLength & 1U) > stream.GetRemainingLength())
		throw std::runtime_error("Invalid ISO path record");
	m_directory = stream.ReadString(m_nameLength);
	if(m_nameLength != 1 || m_directory[0] != 0)
		for(unsigned char c : m_directory)
			if(c < 32 || c > 126 || c == '/' || c == '\\' || c == ':')
				throw std::runtime_error("Invalid ISO path identifier");

	if(m_nameLength & 1)
	{
		stream.Seek(1, Framework::STREAM_SEEK_CUR);
	}
}

CPathTableRecord::~CPathTableRecord()
{
}

uint8 CPathTableRecord::GetNameLength() const
{
	return m_nameLength;
}

uint32 CPathTableRecord::GetAddress() const
{
	return m_location;
}

uint32 CPathTableRecord::GetParentRecord() const
{
	return m_parentDir;
}

const char* CPathTableRecord::GetName() const
{
	return m_directory.c_str();
}
