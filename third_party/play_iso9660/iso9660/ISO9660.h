#pragma once

#include <memory>
#include <vector>
#include "BlockProvider.h"
#include "VolumeDescriptor.h"
#include "PathTable.h"
#include "DirectoryRecord.h"

class CISO9660
{
public:
	typedef std::shared_ptr<ISO9660::CBlockProvider> BlockProviderPtr;

	CISO9660(const BlockProviderPtr&);
	~CISO9660();

	void ReadBlock(uint32, void*);
	uint32 GetVolumeBlockCount() const { return m_volumeDescriptor.GetVolumeBlockCount(); }
	uint32 GetRootPosition() const { return m_volumeDescriptor.GetRootPosition(); }
	uint32 GetRootSize() const { return m_volumeDescriptor.GetRootSize(); }

	Framework::CStream* Open(const char*);
	Framework::CStream* OpenDirectory(const char*);
	bool GetFileRecord(ISO9660::CDirectoryRecord*, const char*);
	std::vector<ISO9660::CDirectoryRecord> GetDirectoryRecords(const char*);

private:
	std::vector<ISO9660::CDirectoryRecord> ReadDirectory(uint32, uint32 = 0);
	bool GetFileRecordFromDirectory(ISO9660::CDirectoryRecord*, uint32, const char*);

	BlockProviderPtr m_blockProvider;
	ISO9660::CVolumeDescriptor m_volumeDescriptor;
	ISO9660::CPathTable m_pathTable;

	uint8 m_blockBuffer[ISO9660::CBlockProvider::BLOCKSIZE];
};
