// Reads a recording and reports how far its picture is behind its sound, using the plugin's matcher.
#define NOMINMAX
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <cstdio>
#include <cstdlib>
#include "../src/detect.h"
#include "../src/reference.h"
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")

static void check(HRESULT hr, const char *what)
{
	if (FAILED(hr)) {
		printf("%s failed: 0x%08lX\n", what, (unsigned long)hr);
		exit(1);
	}
}
#define CHECK(x) check((x), #x)

int wmain(int argc, wchar_t **argv)
{
	if (argc < 2)
		return 1;
	CHECK(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
	CHECK(MFStartup(MF_VERSION));
	IMFAttributes *attr = nullptr;
	CHECK(MFCreateAttributes(&attr, 1));
	CHECK(attr->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE));

	const int64_t base = 1000LL * sync::LOOP_BINS * sync::BIN_NS;
	sync::Series audio(200000), video(200000);
	for (int isAudio = 0; isAudio < 2; isAudio++) {
		IMFSourceReader *r = nullptr;
		CHECK(MFCreateSourceReaderFromURL(argv[1], attr, &r));
		DWORD stream = isAudio ? (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM
				       : (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM;
		IMFMediaType *want = nullptr, *got = nullptr;
		CHECK(MFCreateMediaType(&want));
		CHECK(want->SetGUID(MF_MT_MAJOR_TYPE, isAudio ? MFMediaType_Audio : MFMediaType_Video));
		CHECK(want->SetGUID(MF_MT_SUBTYPE, isAudio ? MFAudioFormat_PCM : MFVideoFormat_RGB32));
		if (isAudio)
			CHECK(want->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16));
		CHECK(r->SetCurrentMediaType(stream, nullptr, want));
		CHECK(r->GetCurrentMediaType(stream, &got));
		UINT32 rate = 0, channels = 0, width = 0, height = 0;
		if (isAudio) {
			CHECK(got->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate));
			CHECK(got->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels));
		} else {
			CHECK(MFGetAttributeSize(got, MF_MT_FRAME_SIZE, &width, &height));
		}
		sync::AudioOnsets ao;
		if (isAudio)
			ao.reset((int)rate);
		sync::VideoOnsets vo;
		std::vector<uint8_t> shrunk(160 * 90 * 4);
		for (;;) {
			DWORD flags = 0;
			LONGLONG time = 0;
			IMFSample *s = nullptr;
			CHECK(r->ReadSample(stream, 0, nullptr, &flags, &time, &s));
			if (flags & MF_SOURCE_READERF_ENDOFSTREAM)
				break;
			if (!s)
				continue;
			static int shown[2];
			if (shown[isAudio]++ < 4)
				printf("%s sample at %.1f ms\n", isAudio ? "audio" : "video", time / 10000.0);
			IMFMediaBuffer *buf = nullptr;
			BYTE *p = nullptr;
			DWORD len = 0;
			CHECK(s->ConvertToContiguousBuffer(&buf));
			CHECK(buf->Lock(&p, nullptr, &len));
			if (isAudio) {
				const short *a = (const short *)p;
				std::vector<float> mono(len / 2 / channels);
				for (size_t i = 0; i < mono.size(); i++)
					mono[i] = (a[i * channels] + a[i * channels + channels - 1]) / 65536.0f;
				ao.push(mono.data(), mono.size(), base + time * 100, audio);
			} else {
				const UINT32 stride = len / height; // rows may be padded
				for (UINT32 y = 0; y < 90; y++)
					for (UINT32 x = 0; x < 160; x++) {
						UINT32 x0 = x * width / 160, x1 = (x + 1) * width / 160;
						UINT32 y0 = y * height / 90, y1 = (y + 1) * height / 90;
						unsigned sum[3] = {0, 0, 0}, count = 0;
						for (UINT32 sy = y0; sy < y1; sy++)
							for (UINT32 sx = x0; sx < x1; sx++, count++)
								for (int c = 0; c < 3; c++)
									sum[c] += p[(size_t)sy * stride + sx * 4 + c];
						for (int c = 0; c < 3; c++)
							shrunk[(y * 160 + x) * 4 + c] = (uint8_t)(sum[c] / count);
					}
				static LONGLONG start = time;
				vo.push(shrunk.data(), 160, 90, 160 * 4, base + (time - start) * 100, video);
			}
			buf->Unlock();
			buf->Release();
			s->Release();
		}
		r->Release();
	}

	const sync::Reference refAudio(REF_AUDIO), refVideo(REF_VIDEO);
	// Windows of 16 s every 4 s.
	for (int64_t from = std::max(audio.first, video.first);
	     from + 1600 * sync::PER_10MS <= std::min(audio.end(), video.end()); from += 400 * sync::PER_10MS) {
		sync::Match a = refAudio.find(audio, from, from + 1600 * sync::PER_10MS), v = refVideo.find(video, from, from + 1600 * sync::PER_10MS);
		printf("at %5.1f s: sound %.2f/%.2f picture %.2f/%.2f picture behind sound %+6.1f ms%s\n",
		       (from * sync::BIN_NS - base) / 1e9, a.score, a.ratio, v.score, v.ratio,
		       sync::offsetNs(v, a) / 1e6, sync::confident(a) && sync::confident(v) ? "" : "  (unsure)");
	}
	MFShutdown();
	CoUninitialize();
	return 0;
}
