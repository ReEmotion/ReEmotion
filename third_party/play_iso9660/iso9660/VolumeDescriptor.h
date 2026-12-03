#pragma once

#include "BlockProvider.h"
#include "DirectoryRecord.h"

namespace ISO9660
{

	class CVolumeDescriptor
	{
	public:
		CVolumeDescriptor(CBlockProvider*);
		~CVolumeDescriptor();

		uint32 GetLPathTableAddress() const;
		uint32 GetPathTableSize() const;
		uint32 GetVolumeBlockCount() const { return m_volumeBlocks; }
		uint32 GetRootPosition() const { return m_root.GetPosition(); }
		uint32 GetRootSize() const { return m_root.GetDataLength(); }
		uint32 GetMPathTableAddress() const;

	private:
		CDirectoryRecord m_root;
		uint8 m_type = 0;
		char m_stdId[6];
		char m_volumeId[33];
		uint32 m_volumeBlocks = 0;
		uint32 m_pathTableSize = 0;
		uint32 m_LPathTableAddress = 0;
		uint32 m_MPathTableAddress = 0;
	};
}
