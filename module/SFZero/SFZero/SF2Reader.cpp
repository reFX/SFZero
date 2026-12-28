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

	SF2::Hydra hydra;
	RIFFChunk bank;
	RIFFChunk pdta;
	if (!file->setPosition(0) || !bank.ReadFrom(file.get(), file->getTotalLength())
			|| bank.type != RIFFChunk::RIFF || !FourCCEquals(bank.id, "sfbk")
			|| !bank.findChild(file.get(), "pdta", RIFFChunk::LIST, pdta)
			|| !hydra.ReadFrom(file.get(), pdta.End())) {
		sound->addError("Invalid SF2 file (missing or incomplete preset data).");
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
				zoneRegion.sf2SampleId = static_cast<unsigned short>(whichSample);
				zoneRegion.sf2SampleLink = shdr->sampleLink;
				zoneRegion.sf2Channel = static_cast<SFZRegion::SF2Channel>(shdr->sampleType);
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


bool SF2SampleReader::open(std::unique_ptr<juce::InputStream> input)
{
	numSamples = 0;
	stream = std::move(input);

	RIFFChunk bank;
	RIFFChunk sdta;
	RIFFChunk smpl;
	if (!stream || !stream->setPosition(0) || !bank.ReadFrom(stream.get(), stream->getTotalLength())
			|| bank.type != RIFFChunk::RIFF || !FourCCEquals(bank.id, "sfbk")
			|| !bank.findChild(stream.get(), "sdta", RIFFChunk::LIST, sdta)
			|| !sdta.findChild(stream.get(), "smpl", RIFFChunk::Custom, smpl)
			|| smpl.size == 0 || smpl.size % sizeof(int16_t) != 0)
		return false;

	dataStart = smpl.start;
	numSamples = int(smpl.size / sizeof(int16_t));
	return true;
}


bool SF2SampleReader::readSamples(int start, std::span<int16_t> destination)
{
	if (start < 0 || start >= numSamples || destination.size() > size_t(numSamples - start) || destination.size_bytes() > INT_MAX)
		return false;

	const auto position = dataStart + int64_t(start) * 2;
	const int bytes = int(destination.size_bytes());
	if (!stream->setPosition(position) || stream->read(destination.data(), bytes) != bytes)
		return false;

	if constexpr (juce::ByteOrder::isBigEndian())
		for (auto& sample : destination)
			sample = juce::ByteOrder::swap(sample);

	return true;
}


juce::AudioSampleBuffer* SF2Reader::readSamples (double* progressVar, juce::Thread* thread)
{
	SF2SampleReader reader;
	if (!reader.open(std::move(file))) {
		sound->addError("Could not open SF2 sample data.");
		return nullptr;
	}

	const int length = reader.getNumSamples();
	auto sampleBuffer = std::make_unique<juce::AudioSampleBuffer>(1, length);
	std::vector<int16_t> block(32768);
	float* out = sampleBuffer->getWritePointer(0);
	for (int pos = 0; pos < length;) {
		if (thread && thread->threadShouldExit())
			return nullptr;

		const int count = std::min(int(block.size()), length - pos);
		if (!reader.readSamples(pos, std::span(block).first(size_t(count)))) {
			sound->addError("Could not read SF2 sample data.");
			return nullptr;
		}

		for (int i = 0; i < count; ++i)
			*out++ = block[size_t(i)] / 32767.0f;

		pos += count;
		if (progressVar)
			*progressVar = double(pos) / length;
	}

	return sampleBuffer.release();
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
			// SoundFont attenuation is in centibels, SFZ volume is in dB.
			region->volume += -amount->shortAmount / 10.0f;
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



