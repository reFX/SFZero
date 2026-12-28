#ifndef RIFF_h
#define RIFF_h

#include "../JuceLibraryCode/JuceHeader.h"
#include "WinTypes.h"


namespace SFZero {

struct RIFFChunk {
	enum Type {
		RIFF,
		LIST,
		Custom
		};

	fourcc	id;
	dword 	size;
	Type  	type;
	int64_t	start;

	bool	ReadFrom(juce::InputStream* file, int64_t limit);
	bool	findChild(juce::InputStream* file, const char* name, Type expectedType, RIFFChunk& result) const;
	void	Seek(juce::InputStream* file);
	bool	SeekAfter(juce::InputStream* file);
	int64_t	End() const { return start + size; }

	juce::String	ReadString(juce::InputStream* file);
	};


}

#endif 	// !RIFF_h

