// Writes the test video (tools/music.h) as H.264 + AAC with Media Foundation.
#define NOMINMAX
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "music.h"
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")

using namespace music;
static const int LOOPS = 4;

static void check(HRESULT hr, const char *what)
{
	if (FAILED(hr)) {
		printf("%s failed: 0x%08lX\n", what, (unsigned long)hr);
		exit(1);
	}
}
#define CHECK(x) check((x), #x)

static IMFMediaType *videoType(const GUID &sub)
{
	IMFMediaType *t = nullptr;
	CHECK(MFCreateMediaType(&t));
	CHECK(t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
	CHECK(t->SetGUID(MF_MT_SUBTYPE, sub));
	CHECK(t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
	CHECK(MFSetAttributeSize(t, MF_MT_FRAME_SIZE, W, H));
	CHECK(MFSetAttributeRatio(t, MF_MT_FRAME_RATE, FPS, 1));
	CHECK(MFSetAttributeRatio(t, MF_MT_PIXEL_ASPECT_RATIO, 1, 1));
	return t;
}

static IMFMediaType *audioType(const GUID &sub)
{
	IMFMediaType *t = nullptr;
	CHECK(MFCreateMediaType(&t));
	CHECK(t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio));
	CHECK(t->SetGUID(MF_MT_SUBTYPE, sub));
	CHECK(t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16));
	CHECK(t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, RATE));
	CHECK(t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2));
	return t;
}

static void writeSample(IMFSinkWriter *w, DWORD stream, const void *data, DWORD bytes, LONGLONG time, LONGLONG dur)
{
	IMFMediaBuffer *buf = nullptr;
	IMFSample *s = nullptr;
	BYTE *p = nullptr;
	CHECK(MFCreateMemoryBuffer(bytes, &buf));
	CHECK(buf->Lock(&p, nullptr, nullptr));
	memcpy(p, data, bytes);
	buf->Unlock();
	CHECK(buf->SetCurrentLength(bytes));
	CHECK(MFCreateSample(&s));
	CHECK(s->AddBuffer(buf));
	CHECK(s->SetSampleTime(time));
	CHECK(s->SetSampleDuration(dur));
	CHECK(w->WriteSample(stream, s));
	s->Release();
	buf->Release();
}

int wmain(int argc, wchar_t **argv)
{
	if (argc < 2)
		return 1;
	const std::vector<Note> all = notes();
	const std::vector<double> loop = synth(all);
	CHECK(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
	CHECK(MFStartup(MF_VERSION));
	IMFSinkWriter *w = nullptr;
	CHECK(MFCreateSinkWriterFromURL(argv[1], nullptr, nullptr, &w));
	DWORD vs, as;
	IMFMediaType *vout = videoType(MFVideoFormat_H264);
	CHECK(vout->SetUINT32(MF_MT_AVG_BITRATE, 2000000));
	CHECK(w->AddStream(vout, &vs));
	CHECK(w->SetInputMediaType(vs, videoType(MFVideoFormat_RGB32), nullptr));
	IMFMediaType *aout = audioType(MFAudioFormat_AAC);
	CHECK(aout->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 24000));
	CHECK(w->AddStream(aout, &as));
	IMFMediaType *ain = audioType(MFAudioFormat_PCM);
	CHECK(ain->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4));
	CHECK(ain->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, RATE * 4));
	CHECK(w->SetInputMediaType(as, ain, nullptr));
	CHECK(w->BeginWriting());

	const int perFrame = RATE / FPS;
	std::vector<short> pcm(perFrame * 2);
	std::vector<uint32_t> frame;
	for (int f = 0; f < FPS * LOOP_S * LOOPS; f++) {
		draw(frame, all, (double)(f % (FPS * LOOP_S)) / FPS);
		// RGB32 is bottom-up here.
		for (int y = 0; y < H / 2; y++)
			std::swap_ranges(&frame[(size_t)y * W], &frame[(size_t)y * W] + W, &frame[(size_t)(H - 1 - y) * W]);
		LONGLONG t = 10000000LL * f / FPS, next = 10000000LL * (f + 1) / FPS;
		writeSample(w, vs, frame.data(), (DWORD)(frame.size() * 4), t, next - t);
		for (int i = 0; i < perFrame; i++)
			pcm[i * 2] = pcm[i * 2 + 1] = (short)(loop[(size_t)(f * perFrame + i) % loop.size()] * 32767);
		writeSample(w, as, pcm.data(), (DWORD)(pcm.size() * 2), t, next - t);
	}
	CHECK(w->Finalize());
	w->Release();
	MFShutdown();
	CoUninitialize();
	return 0;
}
