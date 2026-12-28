#ifndef SF2Reader_h
#define SF2Reader_h

#include "SF2.h"
#include <span>

namespace SFZero {

class SF2Sound;
class SFZRegion;
class SFZSample;


class SF2Reader
{
public:
	SF2Reader (SF2Sound* sound, const juce::File& file);
	~SF2Reader ();

	void	read();
	juce::AudioSampleBuffer* readSamples (double* progressVar = NULL, juce::Thread* thread = NULL);

protected:
	SF2Sound*	sound;
	std::unique_ptr<juce::FileInputStream>	file;

	void	addGeneratorToRegion (word genOper, const SF2::genAmountType* amount, SFZRegion* region);

private:
	template <typename Generator>
	void applyZoneGenerators(SFZRegion& region, std::span<const Generator> global, std::span<const Generator> local);
};

}

#endif 	// !SF2Reader_h

