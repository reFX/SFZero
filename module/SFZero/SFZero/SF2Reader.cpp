#include "SF2Reader.h"
#include "SF2Sound.h"
#include "SFZSample.h"
#include "RIFF.h"
#include "SF2.h"
#include "SF2Generator.h"
#include "SFZDebug.h"

using namespace SFZero;


SF2Reader::SF2Reader(SF2Sound* soundIn, const juce::File& fileIn)
	: sound(soundIn)
{
	file = fileIn.createInputStream();
}


SF2Reader::~SF2Reader()
{
}


void SF2Reader::read()
{
	if (file == NULL) {
		sound->addError("Couldn't open file.");
		return;
		}

	// Read the hydra.
	SF2::Hydra hydra;
	file->setPosition(0);
	RIFFChunk riffChunk;
	riffChunk.ReadFrom(file.get());
	while (file->getPosition() < riffChunk.End()) {
		RIFFChunk chunk;
		chunk.ReadFrom(file.get());
		if (FourCCEquals(chunk.id, "pdta")) {
			hydra.ReadFrom(file.get(), chunk.End());
			break;
			}
		chunk.SeekAfter(file.get());
		}
	if (!hydra.IsComplete()) {
		sound->addError("Invalid SF2 file (missing or incomplete hydra).");
		return;
		}

	// Read each preset.
	for (int whichPreset = 0; whichPreset < hydra.phdrNumItems - 1; ++whichPreset) {
		SF2::phdr* phdr = &hydra.phdrItems[whichPreset];
		SF2Sound::Preset* preset =
			new SF2Sound::Preset(phdr->presetName, phdr->bank, phdr->preset);
		sound->addPreset(preset);

		if (phdr[1].presetBagNdx >= hydra.pbagNumItems) {
			sound->addError("Preset zone out of range.");
			continue;
		}

		std::span<const SF2::pgen> globalPreset;
		for (int whichZone = phdr->presetBagNdx; whichZone < phdr[1].presetBagNdx; ++whichZone) {
			const auto* pbag = &hydra.pbagItems[whichZone];
			if (pbag->modNdx < pbag[1].modNdx)
				sound->addUnsupportedOpcode("any modulator");

			if (pbag->genNdx >= pbag[1].genNdx || pbag[1].genNdx > hydra.pgenNumItems)
				continue;

			const std::span<const SF2::pgen> localPreset(hydra.pgenItems + pbag->genNdx, hydra.pgenItems + pbag[1].genNdx);
			if (localPreset.back().genOper != SF2Generator::instrument) {
				if (whichZone == phdr->presetBagNdx)
					globalPreset = localPreset;
				continue;
			}

			const int whichInst = localPreset.back().genAmount.wordAmount;
			if (whichInst >= hydra.instNumItems - 1) {
				sound->addError("Instrument out of range.");
				continue;
			}

			SFZRegion presetRegion;
			presetRegion.clearForRelativeSF2();
			applyZoneGenerators(presetRegion, globalPreset, localPreset);

			const auto* inst = &hydra.instItems[whichInst];
			if (inst[1].instBagNdx >= hydra.ibagNumItems) {
				sound->addError("Instrument zone out of range.");
				continue;
			}

			std::span<const SF2::igen> globalInstrument;
			for (int whichBag = inst->instBagNdx; whichBag < inst[1].instBagNdx; ++whichBag) {
				const auto* ibag = &hydra.ibagItems[whichBag];
				if (ibag->instModNdx < ibag[1].instModNdx)
					sound->addUnsupportedOpcode("any modulator");

				if (ibag->instGenNdx >= ibag[1].instGenNdx || ibag[1].instGenNdx > hydra.igenNumItems)
					continue;

				const std::span<const SF2::igen> localInstrument(hydra.igenItems + ibag->instGenNdx, hydra.igenItems + ibag[1].instGenNdx);
				if (localInstrument.back().genOper != SF2Generator::sampleID) {
					if (whichBag == inst->instBagNdx)
						globalInstrument = localInstrument;
					continue;
				}

				SFZRegion zoneRegion;
				zoneRegion.clearForSF2();
				applyZoneGenerators(zoneRegion, globalInstrument, localInstrument);

				zoneRegion.lokey = std::max(zoneRegion.lokey, presetRegion.lokey);
				zoneRegion.hikey = std::min(zoneRegion.hikey, presetRegion.hikey);
				zoneRegion.lovel = std::max(zoneRegion.lovel, presetRegion.lovel);
				zoneRegion.hivel = std::min(zoneRegion.hivel, presetRegion.hivel);
				if (zoneRegion.lokey > zoneRegion.hikey || zoneRegion.lovel > zoneRegion.hivel)
					continue;

				const int whichSample = localInstrument.back().genAmount.wordAmount;
				if (whichSample >= hydra.shdrNumItems - 1) {
					sound->addError("Sample out of range.");
					continue;
				}

				const auto* shdr = &hydra.shdrItems[whichSample];
				zoneRegion.addForSF2(&presetRegion);
				zoneRegion.sf2ToSFZ();
				zoneRegion.offset += shdr->start;
				zoneRegion.end += shdr->end;
				zoneRegion.loop_start += shdr->startLoop;
				zoneRegion.loop_end += shdr->endLoop;
				if (shdr->endLoop > 0)
					zoneRegion.loop_end -= 1;
				if (zoneRegion.pitch_keycenter == -1)
					zoneRegion.pitch_keycenter = shdr->originalPitch <= 127 ? shdr->originalPitch : 60;
				zoneRegion.tune += shdr->pitchCorrection;

				// Pin initialAttenuation to max +6dB.
				if (zoneRegion.volume > 6.0) {
					zoneRegion.volume = 6.0;
					sound->addUnsupportedOpcode("extreme gain in initialAttenuation");
				}

				auto* newRegion = new SFZRegion(zoneRegion);
				newRegion->sample = sound->sampleFor(shdr->sampleRate);
				preset->addRegion(newRegion);
			}
		}
	}
}


template <typename Generator>
void SF2Reader::applyZoneGenerators(SFZRegion& region, std::span<const Generator> global, std::span<const Generator> local)
{
	// The final local generator links the instrument or sample.
	local = local.first(local.size() - 1);

	// A local generator replaces the same global operator, even for additive offsets.
	for (const auto& inherited : global) {
		if (std::none_of(local.begin(), local.end(), [&] (const auto& gen) { return gen.genOper == inherited.genOper; }))
			addGeneratorToRegion(inherited.genOper, &inherited.genAmount, &region);
	}

	for (const auto& gen : local)
		addGeneratorToRegion(gen.genOper, &gen.genAmount, &region);
}


juce::AudioSampleBuffer* SF2Reader::readSamples (double* progressVar, juce::Thread* thread)
{
	static const unsigned long bufferSize = 32768;

	if (file == NULL) {
		sound->addError("Couldn't open file.");
		return NULL;
		}

	// Find the "sdta" chunk.
	file->setPosition(0);
	RIFFChunk riffChunk;
	riffChunk.ReadFrom(file.get());
	bool found = false;
	RIFFChunk chunk;
	while (file->getPosition() < riffChunk.End()) {
		chunk.ReadFrom(file.get());
		if (FourCCEquals(chunk.id, "sdta")) {
			found = true;
			break;
			}
		chunk.SeekAfter(file.get());
		}
	int64_t sdtaEnd = chunk.End();
	found = false;
	while (file->getPosition() < sdtaEnd) {
		chunk.ReadFrom(file.get());
		if (FourCCEquals(chunk.id, "smpl")) {
			found = true;
			break;
			}
		chunk.SeekAfter(file.get());
		}
	if (!found) {
		sound->addError("SF2 is missing its \"smpl\" chunk.");
		return NULL;
		}

	// Allocate the AudioSampleBuffer.
	unsigned long numSamples = chunk.size / sizeof(short);
	juce::AudioSampleBuffer* sampleBuffer = new juce::AudioSampleBuffer(1, int (numSamples));

	// Read and convert.
	short* buffer = new short[bufferSize];
	unsigned long samplesLeft = numSamples;
	float* out = sampleBuffer->getWritePointer(0);
	while (samplesLeft > 0) {
		// Read the buffer.
		unsigned long samplesToRead = bufferSize;
		if (samplesToRead > samplesLeft)
			samplesToRead = samplesLeft;
		file->read(buffer, int (samplesToRead * sizeof(short)));

		// Convert from signed 16-bit to float.
		unsigned long samplesToConvert = samplesToRead;
		short* in = buffer;
		for (; samplesToConvert > 0; --samplesToConvert) {
			// If we ever need to compile for big-endian platforms, we'll need to
			// byte-swap here.
			*out++ = *in++ / 32767.0f;
			}

		samplesLeft -= samplesToRead;

		if (progressVar)
			*progressVar = (float) (numSamples - samplesLeft) / numSamples;
		if (thread && thread->threadShouldExit()) {
			delete[] buffer;
			delete sampleBuffer;
			return NULL;
			}
		}
	delete[] buffer;

	if (progressVar)
		*progressVar = 1.0;

	return sampleBuffer;
}


void SF2Reader::addGeneratorToRegion(
	word genOper, const SF2::genAmountType* amount, SFZRegion* region)
{
	switch (genOper) {
		case SF2Generator::startAddrsOffset:
			region->offset += amount->shortAmount;
			break;
		case SF2Generator::endAddrsOffset:
			region->end += amount->shortAmount;
			break;
		case SF2Generator::startloopAddrsOffset:
			region->loop_start += amount->shortAmount;
			break;
		case SF2Generator::endloopAddrsOffset:
			region->loop_end += amount->shortAmount;
			break;
		case SF2Generator::startAddrsCoarseOffset:
			region->offset += amount->shortAmount * 32768;
			break;
		case SF2Generator::endAddrsCoarseOffset:
			region->end += amount->shortAmount * 32768;
			break;
		case SF2Generator::pan:
			region->pan = amount->shortAmount * (2.0f / 10.0f);
			break;
		case SF2Generator::delayVolEnv:
			region->ampeg.delay = amount->shortAmount;
			break;
		case SF2Generator::attackVolEnv:
			region->ampeg.attack = amount->shortAmount;
			break;
		case SF2Generator::holdVolEnv:
			region->ampeg.hold = amount->shortAmount;
			break;
		case SF2Generator::decayVolEnv:
			region->ampeg.decay = amount->shortAmount;
			break;
		case SF2Generator::sustainVolEnv:
			region->ampeg.sustain = amount->shortAmount;
			break;
		case SF2Generator::releaseVolEnv:
			region->ampeg.release = amount->shortAmount;
			break;
		case SF2Generator::keyRange:
			region->lokey = amount->range.lo;
			region->hikey = amount->range.hi;
			break;
		case SF2Generator::velRange:
			region->lovel = amount->range.lo;
			region->hivel = amount->range.hi;
			break;
		case SF2Generator::startloopAddrsCoarseOffset:
			region->loop_start += amount->shortAmount * 32768;
			break;
		case SF2Generator::initialAttenuation:
			// The spec says "initialAttenuation" is in centibels.  But everyone
			// seems to treat it as millibels.
			region->volume += -amount->shortAmount / 100.0f;
			break;
		case SF2Generator::endloopAddrsCoarseOffset:
			region->loop_end += amount->shortAmount * 32768;
			break;
		case SF2Generator::coarseTune:
			region->transpose += amount->shortAmount;
			break;
		case SF2Generator::fineTune:
			region->tune += amount->shortAmount;
			break;
		case SF2Generator::sampleModes:
			{
				SFZRegion::LoopMode loopModes[] = {
					SFZRegion::no_loop, SFZRegion::loop_continuous,
					SFZRegion::no_loop, SFZRegion::loop_sustain };
				region->loop_mode = loopModes[amount->wordAmount & 0x03];
			}
			break;
		case SF2Generator::scaleTuning:
			region->pitch_keytrack = amount->shortAmount;
			break;
		case SF2Generator::exclusiveClass:
			region->group = region->off_by = amount->wordAmount;
			break;
		case SF2Generator::overridingRootKey:
			region->pitch_keycenter = amount->shortAmount;
			break;
		case SF2Generator::endOper:
			// Ignore.
			break;

		case SF2Generator::modLfoToPitch:
		case SF2Generator::vibLfoToPitch:
		case SF2Generator::modEnvToPitch:
		case SF2Generator::initialFilterFc:
		case SF2Generator::initialFilterQ:
		case SF2Generator::modLfoToFilterFc:
		case SF2Generator::modEnvToFilterFc:
		case SF2Generator::modLfoToVolume:
		case SF2Generator::unused1:
		case SF2Generator::chorusEffectsSend:
		case SF2Generator::reverbEffectsSend:
		case SF2Generator::unused2:
		case SF2Generator::unused3:
		case SF2Generator::unused4:
		case SF2Generator::delayModLFO:
		case SF2Generator::freqModLFO:
		case SF2Generator::delayVibLFO:
		case SF2Generator::freqVibLFO:
		case SF2Generator::delayModEnv:
		case SF2Generator::attackModEnv:
		case SF2Generator::holdModEnv:
		case SF2Generator::decayModEnv:
		case SF2Generator::sustainModEnv:
		case SF2Generator::releaseModEnv:
		case SF2Generator::keynumToModEnvHold:
		case SF2Generator::keynumToModEnvDecay:
		case SF2Generator::keynumToVolEnvHold:
		case SF2Generator::keynumToVolEnvDecay:
		case SF2Generator::instrument:
			// Only allowed in certain places, where we already special-case it.
		case SF2Generator::reserved1:
		case SF2Generator::keynum:
		case SF2Generator::velocity:
		case SF2Generator::reserved2:
		case SF2Generator::sampleID:
			// Only allowed in certain places, where we already special-case it.
		case SF2Generator::reserved3:
		case SF2Generator::unused5:
			{
				const SF2Generator* generator = GeneratorFor(genOper);
				sound->addUnsupportedOpcode(generator->name);
			}
			break;
		}
}



