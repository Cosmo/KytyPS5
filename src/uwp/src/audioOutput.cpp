// The emulator's audio output in the UWP app (libs/audioOutput.h): XAudio2, which UWP apps have on Windows and on the Xbox (SDL's desktop audio backends are

#include "libs/audioOutput.h"

#include "common/logging/log.h"
#include "log.h"

#include <windows.h>

#include <mmreg.h>
#include <xaudio2.h>

#include <atomic>
#include <deque>
#include <mutex>
#include <vector>

namespace Libs::Audio::Output {

// The buffers stay alive until XAudio2 has played (or flushed) them: it ends them in order.
class Stream final: public IXAudio2VoiceCallback {
public:
	std::mutex                       mutex;
	std::deque<std::vector<uint8_t>> buffers;
	std::atomic_uint32_t             queued_size {0};
	uint64_t                         last_report = 0;

	void STDMETHODCALLTYPE OnBufferEnd(void* /*context*/) noexcept override {
		std::lock_guard lock(mutex);
		queued_size -= static_cast<uint32_t>(buffers.front().size());
		buffers.pop_front();
	}

	void STDMETHODCALLTYPE OnVoiceProcessingPassStart(UINT32 /*bytes_required*/) noexcept override {}
	void STDMETHODCALLTYPE OnVoiceProcessingPassEnd() noexcept override {}
	void STDMETHODCALLTYPE OnStreamEnd() noexcept override {}
	void STDMETHODCALLTYPE OnBufferStart(void* /*context*/) noexcept override {}
	void STDMETHODCALLTYPE OnLoopEnd(void* /*context*/) noexcept override {}
	void STDMETHODCALLTYPE OnVoiceError(void* /*context*/, HRESULT error) noexcept override {
		LOGF("AudioOut: XAudio2 voice error 0x%08x\n", static_cast<unsigned>(error));
	}
};

namespace {


	}
	if (SUCCEEDED(result)) {
	}
	if (FAILED(result)) {
		}
		g_engine_failed = true;
		return false;
	}
	return true;
}

DWORD ChannelMask(uint32_t channels) {
	switch (channels) {
		case 1: return SPEAKER_FRONT_CENTER;
		case 2: return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
		// Front, center, LFE, back, side: SDL's order is also WAVEFORMATEXTENSIBLE's.
		case 8:
			return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER | SPEAKER_LOW_FREQUENCY | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT |
			       SPEAKER_SIDE_LEFT | SPEAKER_SIDE_RIGHT;
		default: return 0;
	}
}

// KSDATAFORMAT_SUBTYPE_PCM and _IEEE_FLOAT (ksmedia.h): the format tag in the base GUID.
GUID SubFormat(WORD format_tag) {
	return {format_tag, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
}

} // namespace

	if (ChannelMask(channels) == 0 || !StartEngine()) {
		return nullptr;
	}

	format.Format.nChannels            = static_cast<WORD>(channels);
	format.Format.nSamplesPerSec       = freq;
	format.Format.wBitsPerSample       = static_cast<WORD>(bytes_per_sample * 8);
	format.Format.nBlockAlign          = static_cast<WORD>(bytes_per_sample * channels);
	format.Format.nAvgBytesPerSec      = freq * format.Format.nBlockAlign;
	format.Format.cbSize               = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
	format.Samples.wValidBitsPerSample = format.Format.wBitsPerSample;
	format.dwChannelMask               = ChannelMask(channels);
	format.SubFormat                   = SubFormat(is_float ? WAVE_FORMAT_IEEE_FLOAT : WAVE_FORMAT_PCM);

		delete stream;
		return nullptr;
	}
	LOGF("AudioOut: opened XAudio2 stream (%u Hz, %u ch, %s)\n", freq, channels, is_float ? "float" : "16-bit");
	Kyty::Uwp::Log("audio: opened an XAudio2 stream (%u Hz, %u ch, %s)\n", freq, channels, is_float ? "float" : "16-bit");
	return stream;
}

void Close(Stream* stream) {
	if (stream == nullptr) {
		return;
	}
	// No callbacks after this returns; the buffers go with the stream.
	stream->voice->DestroyVoice();
	delete stream;
}

bool Queue(Stream* stream, const void* data, uint32_t size) {
	if (stream == nullptr || data == nullptr || size == 0) {
		return false;
	}
	const uint8_t* bytes = nullptr;
	{
		std::lock_guard lock(stream->mutex);
		if (stream->buffers.size() >= XAUDIO2_MAX_QUEUED_BUFFERS) {
			return false;
		}
		const auto* begin = static_cast<const uint8_t*>(data);
		bytes             = stream->buffers.emplace_back(begin, begin + size).data();
		stream->queued_size += size;
	}
	XAUDIO2_BUFFER buffer {};
	buffer.AudioBytes    = size;
	buffer.pAudioData    = bytes;
	const HRESULT result = stream->voice->SubmitSourceBuffer(&buffer);
	if (FAILED(result)) {
		// Not submitted, so no callback will end it; it is still the newest buffer.
		std::lock_guard lock(stream->mutex);
		stream->queued_size -= size;
		stream->buffers.pop_back();
		LOGF("AudioOut: XAudio2 submit failed: 0x%08x\n", static_cast<unsigned>(result));
		return false;
	}
	// Every 5 seconds, per stream, the samples the device has played (in the app's own small log): proof that the sound arrives.
	const auto now = GetTickCount64();
	if (now - stream->last_report >= 5000) {
		stream->last_report = now;
		XAUDIO2_VOICE_STATE state {};
		stream->voice->GetState(&state);
		Kyty::Uwp::Log("audio: %llu samples played, %u buffers queued\n", static_cast<unsigned long long>(state.SamplesPlayed), state.BuffersQueued);
	}
	return true;
}

uint32_t QueuedSize(Stream* stream) {
	return stream != nullptr ? stream->queued_size.load() : 0;
}

void Clear(Stream* stream) {
	if (stream != nullptr) {
		// The removed buffers still end through OnBufferEnd.
		stream->voice->FlushSourceBuffers();
	}
}

} // namespace Libs::Audio::Output
