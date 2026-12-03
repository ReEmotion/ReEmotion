#include <string.h>
#include <stdexcept>
#include "VolumeDescriptor.h"
#include "File.h"

#define VOLUME_DESCRIPTOR_LBA 16ULL

using namespace ISO9660;

CVolumeDescriptor::CVolumeDescriptor(CBlockProvider* blockProvider)
{
	std::unique_ptr<CFile> descriptor;
	uint32 primaryLba = 0;
	for(uint32 lba = VOLUME_DESCRIPTOR_LBA; lba < 256 && lba < blockProvider->GetBlockCount(); ++lba)
	{
		auto candidate = std::make_unique<CFile>(blockProvider, static_cast<uint64>(lba) * CBlockProvider::BLOCKSIZE, CBlockProvider::BLOCKSIZE);
		m_type = candidate->Read8();
		candidate->Read(m_stdId, 5);
		m_stdId[5] = 0;
		if(strcmp(m_stdId, "CD001") || candidate->Read8() != 1)
			throw std::runtime_error("Invalid ISO volume descriptor");
		if(m_type == 1) { primaryLba = lba; descriptor = std::move(candidate); break; }
		if(m_type == 255) break;
	}
	if(!descriptor) throw std::runtime_error("No ISO primary volume descriptor");
	auto& stream = *descriptor;
	stream.Seek(33, Framework::STREAM_SEEK_CUR);

	stream.Read(m_volumeId, 32);
	m_volumeId[32] = 0x00;

	stream.Seek(8, Framework::STREAM_SEEK_CUR);
	m_volumeBlocks = stream.Read32();
	if(stream.Read32_MSBF() != m_volumeBlocks || m_volumeBlocks <= primaryLba || m_volumeBlocks > blockProvider->GetBlockCount())
		throw std::runtime_error("Invalid ISO volume size");
	stream.Seek(40, Framework::STREAM_SEEK_CUR);
	if(stream.Read16() != CBlockProvider::BLOCKSIZE || stream.Read16_MSBF() != CBlockProvider::BLOCKSIZE)
		throw std::runtime_error("Requires ISO 2048-byte logical blocks");
	m_pathTableSize = stream.Read32();
	if(stream.Read32_MSBF() != m_pathTableSize || !m_pathTableSize || m_pathTableSize > (16U << 20))
		throw std::runtime_error("Invalid ISO path table size");

	stream.Read(&m_LPathTableAddress, 4);
	stream.Seek(4, Framework::STREAM_SEEK_CUR);
	m_MPathTableAddress = stream.Read32_MSBF();
	stream.Seek(4, Framework::STREAM_SEEK_CUR);
	m_root = CDirectoryRecord(&stream);
	if(!m_root.IsDirectory() || m_root.GetDataLength() > (16U << 20) ||
	   static_cast<uint64>(m_root.GetPosition()) * CBlockProvider::BLOCKSIZE + m_root.GetDataLength() > static_cast<uint64>(m_volumeBlocks) * CBlockProvider::BLOCKSIZE ||
	   !m_LPathTableAddress || static_cast<uint64>(m_LPathTableAddress) * CBlockProvider::BLOCKSIZE + m_pathTableSize > static_cast<uint64>(m_volumeBlocks) * CBlockProvider::BLOCKSIZE)
		throw std::runtime_error("Invalid ISO root or path-table extent");
}

CVolumeDescriptor::~CVolumeDescriptor()
{
}

uint32 CVolumeDescriptor::GetLPathTableAddress() const
{
	return m_LPathTableAddress;
}

uint32 CVolumeDescriptor::GetMPathTableAddress() const
{
	return m_MPathTableAddress;
}

uint32 CVolumeDescriptor::GetPathTableSize() const { return m_pathTableSize; }
