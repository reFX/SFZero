#include "RIFF.h"

using namespace SFZero;


bool RIFFChunk::ReadFrom(juce::InputStream* file, int64_t limit)
{
	uint32_t bytes;
	if (limit - file->getPosition() < 8 || file->read(id, 4) != 4 || file->read(&bytes, 4) != 4)
		return false;

	size = juce::ByteOrder::swapIfBigEndian(bytes);
	start = file->getPosition();
	if (End() > limit)
		return false;

	type = FourCCEquals(id, "RIFF") ? RIFF : FourCCEquals(id, "LIST") ? LIST : Custom;
	if (type != Custom) {
		if (size < sizeof(fourcc) || file->read(id, 4) != 4)
			return false;

		start += sizeof(fourcc);
		size -= sizeof(fourcc);
	}
	return true;
}


bool RIFFChunk::findChild(juce::InputStream* file, const char* name, Type expectedType, RIFFChunk& result) const
{
	if (!file->setPosition(start))
		return false;

	while (file->getPosition() < End()) {
		if (!result.ReadFrom(file, End()))
			return false;
		if (result.type == expectedType && FourCCEquals(result.id, name))
			return true;
		if (!result.SeekAfter(file))
			return false;
	}
	return false;
}


void RIFFChunk::Seek(juce::InputStream* file)
{
	file->setPosition(start);
}


bool RIFFChunk::SeekAfter(juce::InputStream* file)
{
	int64_t next = start + size;
	if (next % 2 != 0)
		next += 1;
	return file->setPosition(next);
}


juce::String RIFFChunk::ReadString(juce::InputStream* file)
{
	std::vector<char> str;
	str.resize (size);

	file->read(str.data(), int (size));
	return juce::String (str.data());
}




