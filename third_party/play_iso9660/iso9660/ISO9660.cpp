#include <string.h>
#include <limits.h>
#include "ISO9660.h"
#include <stdexcept>
#include "File.h"
#include "DirectoryRecord.h"
#include "stricmp.h"

using namespace ISO9660;

CISO9660::CISO9660(const BlockProviderPtr& blockProvider)
    : m_blockProvider(blockProvider)
    , m_volumeDescriptor(blockProvider.get())
    , m_pathTable(blockProvider.get(), m_volumeDescriptor.GetLPathTableAddress(), m_volumeDescriptor.GetPathTableSize())
{
	if(m_pathTable.GetDirectoryAddress(m_pathTable.FindRoot()) != m_volumeDescriptor.GetRootPosition())
		throw std::runtime_error("ISO root and path table disagree");
}

CISO9660::~CISO9660()
{
}

void CISO9660::ReadBlock(uint32 address, void* data)
{
	//The buffer is needed to make sure exception handlers
	//are properly called as some system calls (ie.: ReadFile)
	//won't generate an exception when trying to write to
	//a write protected area
	m_blockProvider->ReadBlock(address, m_blockBuffer);
	memcpy(data, m_blockBuffer, CBlockProvider::BLOCKSIZE);
}

bool CISO9660::GetFileRecord(CDirectoryRecord* record, const char* filename)
{
	//Remove the first '/'
	if(filename[0] == '/' || filename[0] == '\\') filename++;

	unsigned int recordIndex = m_pathTable.FindRoot();

	while(1)
	{
		//Find the next '/'
		const char* next = strchr(filename, '/');
		if(next == nullptr) break;

		std::string dir(filename, next);
		recordIndex = m_pathTable.FindDirectory(dir.c_str(), recordIndex);
		if(recordIndex == 0)
		{
			return false;
		}

		filename = next + 1;
	}

	unsigned int address = m_pathTable.GetDirectoryAddress(recordIndex);

	return GetFileRecordFromDirectory(record, address, filename);
}

std::vector<CDirectoryRecord> CISO9660::ReadDirectory(uint32 address, uint32 expected)
{
	CFile header(m_blockProvider.get(), static_cast<uint64>(address) * CBlockProvider::BLOCKSIZE, CBlockProvider::BLOCKSIZE);
	CDirectoryRecord self(&header);
	if(!self.IsDirectory() || self.GetPosition() != address || self.GetDataLength() > (16U << 20) || (expected && self.GetDataLength() != expected))
		throw std::runtime_error("Invalid or excessive ISO directory");
	CFile directory(m_blockProvider.get(), static_cast<uint64>(address) * CBlockProvider::BLOCKSIZE, self.GetDataLength());
	unsigned int entries = 0;

	std::vector<CDirectoryRecord> records;
	while(directory.Tell() < directory.GetLength())
	{
		if(++entries > 65536) throw std::runtime_error("Excessive ISO directory entries");
		CDirectoryRecord entry(&directory);
		if(!entry.GetLength())
		{
			auto next = ((directory.Tell() + CBlockProvider::BLOCKSIZE - 1) / CBlockProvider::BLOCKSIZE) * CBlockProvider::BLOCKSIZE;
			directory.Seek(next, Framework::STREAM_SEEK_SET);
			continue;
		}
		records.push_back(entry);
	}
	return records;
}

bool CISO9660::GetFileRecordFromDirectory(CDirectoryRecord* record, uint32 address, const char* filename)
{
	for(const auto& entry : ReadDirectory(address))
		if(!stricmp(entry.GetName(), filename)) { *record = entry; return true; }
	return false;
}

std::vector<CDirectoryRecord> CISO9660::GetDirectoryRecords(const char* path)
{
	if(!strcmp(path, "/")) return ReadDirectory(m_pathTable.GetDirectoryAddress(m_pathTable.FindRoot()), m_volumeDescriptor.GetRootSize());
	CDirectoryRecord record;
	if(!GetFileRecord(&record, path) || !record.IsDirectory()) throw std::runtime_error("ISO directory not found");
	return ReadDirectory(record.GetPosition(), record.GetDataLength());
}

Framework::CStream* CISO9660::Open(const char* filename)
{
	CDirectoryRecord record;

	if(GetFileRecord(&record, filename))
	{
		return new CFile(m_blockProvider.get(), static_cast<uint64>(record.GetPosition()) * CBlockProvider::BLOCKSIZE, record.GetDataLength());
	}

	return nullptr;
}

Framework::CStream* CISO9660::OpenDirectory(const char* path)
{
	CDirectoryRecord record;

	if(GetFileRecord(&record, path) && record.IsDirectory())
	{
		return new CFile(m_blockProvider.get(), static_cast<uint64>(record.GetPosition()) * CBlockProvider::BLOCKSIZE);
	}

	return nullptr;
}
