#ifndef SF2Sound_h
#define SF2Sound_h

#include "SFZSound.h"
#include <span>


namespace SFZero {

/*
	Read individual ranges of the 16-bit SoundFont sample pool without
	allocating a buffer for the entire bank.
*/
class SF2SampleReader
{
public:
	bool open(std::unique_ptr<juce::InputStream> input);
	int getNumSamples() const { return numSamples; }
	bool readSamples(int start, std::span<int16_t> destination);

private:
	std::unique_ptr<juce::InputStream> stream;
	int64_t dataStart = 0;
	int numSamples = 0;
};

class SF2Sound : public SFZSound
{
public:
	SF2Sound(const juce::File& file);
	~SF2Sound() override;

	void	loadRegions() override;
	void	loadSamples(juce::AudioFormatManager* formatManager, double* progressVar = NULL, juce::Thread* thread = NULL) override;

	struct Preset
	{
		juce::String	name;
		int    	bank;
		int   	preset;
		juce::OwnedArray<SFZRegion>	regions;

		Preset(juce::String nameIn, int bankIn, int presetIn)
			: name(nameIn), bank(bankIn), preset(presetIn) {}
		~Preset() {}

		void addRegion(SFZRegion* region) { regions.add(region); }
		};
	void	addPreset(Preset* preset);
	const Preset* getPreset(int index) const { return presets[index]; }

	int	numSubsounds() override;
	juce::String	subsoundName(int whichSubsound) override;
	void	useSubsound(int whichSubsound) override;
	int 	selectedSubsound() override;

	SFZSample* sampleFor (unsigned long sampleRate);
	void setSamplesBuffer (juce::AudioSampleBuffer* buffer);

protected:
	juce::OwnedArray<Preset>	presets;
	juce::HashMap<int64_t, SFZSample*>	samplesByRate;
	int selectedPreset = 0;
};

}

#endif 	// !SF2Sound_h

