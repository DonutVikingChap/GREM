// SPDX-FileCopyrightText: 2026 Ivar Härnqvist
// SPDX-License-Identifier: MIT

#ifndef GREM_AUDIO_PLAYBACK_DEVICE_HPP
#define GREM_AUDIO_PLAYBACK_DEVICE_HPP

#include <GREM/build_config.hpp>

#include <GREM/core/assertions.hpp>
#include <GREM/core/data/Function.hpp>
#include <GREM/core/data/Span.hpp>
#include <GREM/core/data/UniquePointer.hpp>
#include <GREM/core/fundamentals.hpp>

#include <utility> // std::move

namespace grem::audio {

/**
 * Configuration options for a playback device.
 */
struct PlaybackDeviceOptions {
	/**
	 * Desired sample rate of the audio output, in Hertz.
	 *
	 * Must be positive.
	 */
	size_t sampleRate = 44100;

	/**
	 * The number of output channels to produce audio for.
	 *
	 * Must be 1 (mono), 2 (stereo), 4 (quad), 6 (5.1) or 8 (7.1).
	 */
	size_t channelCount = 2;

	/**
	 * Desired number of samples to allocate per output channel in the sample
	 * scratch buffer.
	 *
	 * Must be positive.
	 */
	size_t bufferedSampleCount = 2048;

	/**
	 * Compare these options to another set of options for equality.
	 *
	 * \param other the options to compare these to.
	 *
	 * \return true if the options are equal, false otherwise.
	 */
	[[nodiscard]] constexpr bool operator==(const PlaybackDeviceOptions& other) const = default;
};

/**
 * Interface to an output device for playing audio.
 */
class PlaybackDevice {
public:
	/** Virtual destructor. */
	virtual ~PlaybackDevice() = default;

	/**
	 * Get the configuration options of the playback device.
	 *
	 * \return the current playback device options.
	 */
	[[nodiscard]] virtual PlaybackDeviceOptions getOptions() const noexcept = 0;

	/**
	 * Start the audio playback.
	 *
	 * \param mix callback for producing sound samples. Must not be called after
	 *        stop() has been called. Must be passed a valid writable range of
	 *        samples whose count is divisible by getChannelCount().
	 *
	 * \throws any exception thrown by the concrete playback device
	 *         implementation.
	 */
	virtual void play(Function<void(Span<float>)> mix) = 0;

	/**
	 * Pause the audio playback.
	 *
	 * \throws any exception thrown by the concrete playback device
	 *         implementation.
	 */
	virtual void pause() = 0;

	/**
	 * Resume the audio playback.
	 *
	 * \throws any exception thrown by the concrete playback device
	 *         implementation.
	 */
	virtual void resume() = 0;

	/**
	 * Stop the audio playback.
	 */
	virtual void stop() noexcept = 0;
};

/**
 * Default PlaybackDevice implementation that outputs to the default playback
 * device.
 *
 * \sa DynamicPlaybackDevice
 */
class DefaultPlaybackDevice final : public PlaybackDevice {
public:
	/**
	 * Construct a default playback device.
	 *
	 * \param options playback device options, see PlaybackDeviceOptions.
	 *
	 * \throws audio::Error on failure to initialize the playback device.
	 * \throws std::length_error if an internal size limit was exceeded.
	 * \throws std::bad_array_new_length if an internal size limit was exceeded.
	 * \throws std::bad_alloc on allocation failure.
	 */
	GREM_API(audio) explicit DefaultPlaybackDevice(const PlaybackDeviceOptions& options = {});
	GREM_API(audio) ~DefaultPlaybackDevice() override;

	/** Copying the default playback device is not allowed, since it manages global state. */
	DefaultPlaybackDevice(const DefaultPlaybackDevice&) = delete;

	/** Moving the default playback device is not allowed, since it manages global state. */
	DefaultPlaybackDevice(DefaultPlaybackDevice&&) = delete;

	/** Copying the default playback device is not allowed, since it manages global state. */
	DefaultPlaybackDevice& operator=(const DefaultPlaybackDevice&) = delete;

	/** Moving the default playback device is not allowed, since it manages global state. */
	DefaultPlaybackDevice& operator=(DefaultPlaybackDevice&&) = delete;

	[[nodiscard]] PlaybackDeviceOptions getOptions() const noexcept override {
		return options;
	}

	GREM_API(audio) void play(Function<void(Span<float>)> mix) override;
	GREM_API(audio) void pause() override;
	GREM_API(audio) void resume() override;
	GREM_API(audio) void stop() noexcept override;

	/**
	 * Get an opaque pointer to the internal representation of the playback
	 * device.
	 *
	 * \return an untyped non-owning pointer to the internal representation of
	 *         the default playback device.
	 *
	 * \note This function is used internally by the implementations of various
	 *       abstractions and is not intended to be used outside of the audio
	 *       module. The returned pointer has no meaning to application code.
	 */
	[[nodiscard]] void* get() noexcept { // NOLINT(readability-make-member-function-const)
		return implementation;
	}

	/**
	 * Get an opaque pointer to the internal representation of the playback
	 * device.
	 *
	 * \return an untyped non-owning read-only pointer to the internal
	 *         representation of the default playback device.
	 *
	 * \note This function is used internally by the implementations of various
	 *       abstractions and is not intended to be used outside of the audio
	 *       module. The returned pointer has no meaning to application code.
	 */
	[[nodiscard]] const void* get() const noexcept {
		return implementation;
	}

private:
	GREM_API(audio) DefaultPlaybackDevice(void* implementation, const PlaybackDeviceOptions& options);

	void* implementation;
	PlaybackDeviceOptions options;
	Function<void(Span<float>)> mix{};
};

/**
 * Dynamic PlaybackDevice whose implementation is chosen at runtime, defaulting
 * to the default playback device on supported platforms.
 *
 * \sa DefaultPlaybackDevice
 */
class DynamicPlaybackDevice final : public PlaybackDevice {
public:
	/**
	 * Construct a dynamic playback device with an implementation chosen based
	 * on a set of requirements.
	 *
	 * \param options playback device options, see PlaybackDeviceOptions.
	 *
	 * \throws std::length_error if an internal size limit was exceeded.
	 * \throws std::bad_array_new_length if an internal size limit was exceeded.
	 * \throws std::bad_alloc on allocation failure.
	 *
	 * \note If initialization fails, the implementation will fall back to a
	 *       null playback device that doesn't produce any audio output. In this
	 *       case, a warning message is printed to stderr, and operator bool()
	 *       will return false.
	 */
	GREM_API(audio) explicit DynamicPlaybackDevice(const PlaybackDeviceOptions& options = {});

	/**
	 * Construct a dynamic playback device with a specific implementation.
	 *
	 * \param implementation owning pointer to the concrete PlaybackDevice
	 *        implementation to use, such as DefaultPlaybackDevice or a custom
	 *        user-defined class that derives from PlaybackDevice and implements
	 *        its virtual interface, or nullptr to create a null playback
	 *        device.
	 */
	explicit DynamicPlaybackDevice(UniquePointer<PlaybackDevice> implementation)
		: implementation(std::move(implementation)) {}

	[[nodiscard]] PlaybackDeviceOptions getOptions() const noexcept override {
		return (implementation) ? implementation->getOptions() : PlaybackDeviceOptions{};
	}

	void play(Function<void(Span<float>)> mix) override {
		if (implementation) {
			implementation->play(std::move(mix));
		}
	}

	GREM_API(audio) void pause() override {
		if (implementation) {
			implementation->pause();
		}
	}

	GREM_API(audio) void resume() override {
		if (implementation) {
			implementation->resume();
		}
	}

	GREM_API(audio) void stop() noexcept override {
		if (implementation) {
			implementation->stop();
		}
	}

	/**
	 * Check whether a non-null playback device was successfully initialized or
	 * not.
	 *
	 * \return true if a non-null playback device was successfully initialized,
	 *         false if the fallback null playback device was chosen instead.
	 */
	[[nodiscard]] explicit operator bool() const noexcept {
		return static_cast<bool>(implementation);
	}

	/**
	 * Get a pointer to the underlying PlaybackDevice implementation.
	 *
	 * \return a non-owning pointer to the underlying playback device.
	 */
	[[nodiscard]] PlaybackDevice* get() noexcept {
		return implementation.get();
	}

	/**
	 * Get a pointer to the underlying PlaybackDevice implementation.
	 *
	 * \return a non-owning read-only pointer to the underlying playback device.
	 */
	[[nodiscard]] const PlaybackDevice* get() const noexcept {
		return implementation.get();
	}

private:
	UniquePointer<PlaybackDevice> implementation{};
};

} // namespace grem::audio

#endif
