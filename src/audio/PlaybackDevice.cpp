// SPDX-FileCopyrightText: 2026 Ivar Härnqvist
// SPDX-License-Identifier: MIT

#include <GREM/build_config.hpp>

#include <GREM/audio/Error.hpp>
#include <GREM/audio/PlaybackDevice.hpp>
#include <GREM/core/data/Array.hpp>
#include <GREM/core/data/Function.hpp>
#include <GREM/core/data/Span.hpp>
#include <GREM/core/data/String.hpp>
#include <GREM/core/data/UniquePointer.hpp>
#include <GREM/core/fundamentals.hpp>
#include <GREM/core/profiling.hpp>

#include <SDL3/SDL.h> // SDL_...
#include <cstdio>     // stderr, std::fprintf
#include <utility>    // std::move

namespace grem::audio {

namespace {

void mixAudioCallback(void* userdata, SDL_AudioStream* stream, int additional_amount, int total_amount) {
	(void)total_amount;

	constexpr int SAMPLE_SIZE = static_cast<int>(sizeof(float));

	const Function<void(Span<float>)>& mix = *static_cast<Function<void(Span<float>)>*>(userdata);

	int samplesRemaining = additional_amount / SAMPLE_SIZE;
	while (samplesRemaining > 0) {
		alignas(16) Array<float, 4096> sampleScratchBuffer{};
		const int sampleCount = min(samplesRemaining, static_cast<int>(sampleScratchBuffer.size()));
		mix(Span<float>{sampleScratchBuffer.data(), static_cast<size_t>(sampleCount)});
		SDL_PutAudioStreamData(stream, sampleScratchBuffer.data(), sampleCount * SAMPLE_SIZE);
		samplesRemaining -= sampleCount;
	}
}

} // namespace

DefaultPlaybackDevice::DefaultPlaybackDevice(const PlaybackDeviceOptions& options)
	: DefaultPlaybackDevice(nullptr, options) {
	GREM_PROFILE_BLOCK("Open default audio playback device");

	SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, toString(this->options.bufferedSampleCount).c_str());

	SDL_AudioSpec recommendedDeviceSpec{};
	if (SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &recommendedDeviceSpec, nullptr)) {
		this->options.sampleRate = static_cast<size_t>(recommendedDeviceSpec.freq);
	}

	const SDL_AudioSpec spec{
		.format = SDL_AUDIO_F32,
		.channels = static_cast<int>(this->options.channelCount),
		.freq = static_cast<int>(this->options.sampleRate),
	};
	implementation = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, mixAudioCallback, &this->mix);
	if (!implementation) {
		throw audio::Error{String{"Failed to open default audio playback device:\n"} + SDL_GetError()};
	}

	SDL_AudioSpec deviceSpec{};
	int deviceSampleCount{};
	if (!SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(static_cast<SDL_AudioStream*>(implementation)), &deviceSpec, &deviceSampleCount)) {
		throw audio::Error{String{"Failed to get default audio playback device format:\n"} + SDL_GetError()};
	}

	this->options.bufferedSampleCount = static_cast<unsigned>(max(deviceSampleCount, 512));
}

DefaultPlaybackDevice::~DefaultPlaybackDevice() {
	SDL_DestroyAudioStream(static_cast<SDL_AudioStream*>(implementation));
	SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

void DefaultPlaybackDevice::play(Function<void(Span<float>)> mix) {
	this->mix = std::move(mix);
	if (!SDL_ResumeAudioStreamDevice(static_cast<SDL_AudioStream*>(implementation))) {
		throw audio::Error{String{"Failed to start audio playback:\n"} + SDL_GetError()};
	}
}

void DefaultPlaybackDevice::pause() {
	if (!SDL_PauseAudioStreamDevice(static_cast<SDL_AudioStream*>(implementation))) {
		throw audio::Error{String{"Failed to pause audio playback:\n"} + SDL_GetError()};
	}
}

void DefaultPlaybackDevice::resume() {
	if (!SDL_ResumeAudioStreamDevice(static_cast<SDL_AudioStream*>(implementation))) {
		throw audio::Error{String{"Failed to resume audio playback:\n"} + SDL_GetError()};
	}
}

void DefaultPlaybackDevice::stop() noexcept {
	SDL_DestroyAudioStream(static_cast<SDL_AudioStream*>(implementation));
	implementation = nullptr;
	mix = nullptr;
}

DefaultPlaybackDevice::DefaultPlaybackDevice(void* implementation, const PlaybackDeviceOptions& options)
	: implementation(implementation)
	, options(options) {
	GREM_PROFILE_BLOCK("Initialize SDL (audio subsystem)");
	if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
		throw audio::Error{String{"Failed to initialize SDL audio subsystem:\n"} + SDL_GetError()};
	}
}

DynamicPlaybackDevice::DynamicPlaybackDevice(const PlaybackDeviceOptions& options) {
	try {
		implementation = UniquePointer<DefaultPlaybackDevice>::create(options);
	} catch (...) {
		std::fprintf(stderr, "Warning: %s\n", Error::formatCurrentExceptionMessage().c_str());
	}
}

} // namespace grem::audio
