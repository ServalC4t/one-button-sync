// Simulates the stream PC: the test video in a small window on a busy picture, the music with game-like
// noise, a known offset. Also checks that unrelated sound never starts a measurement.
#include <cstdio>
#include <cstdlib>
#include <random>
#include "music.h"
#include "../src/detect.h"
#include "../src/reference.h"

static std::mt19937 rng(12345);
static double uniform(double a, double b)
{
	return std::uniform_real_distribution<double>(a, b)(rng);
}

// Drum-like hits, random tones and hiss: what a game might sound like.
static void addNoise(std::vector<float> &pcm, double level)
{
	double hit = 0, tone = 0, hz = 300;
	for (size_t i = 0; i < pcm.size(); i++) {
		if (uniform(0, 1) < 3.0 / 48000)
			hit = uniform(0.3, 2.0);
		if (uniform(0, 1) < 1.0 / 48000) {
			tone = uniform(0, 1);
			hz = uniform(150, 1500);
		}
		hit *= 0.9995;
		tone *= 0.99995;
		pcm[i] += (float)(level * (uniform(-1, 1) * (0.2 + hit) + tone * sin(6.283185 * hz * i / 48000)));
	}
}

int main()
{
	const std::vector<music::Note> notes = music::notes();
	const std::vector<double> loop = music::synth(notes);
	const sync::Reference refAudio(REF_AUDIO), refVideo(REF_VIDEO);
	const int VW = 64, VH = 36; // the video window: 40% of the picture's width
	std::vector<std::vector<uint8_t>> frames(music::FPS * music::LOOP_S);
	std::vector<uint32_t> full;
	for (size_t f = 0; f < frames.size(); f++) {
		music::draw(full, notes, (double)f / music::FPS);
		frames[f] = music::shrink(full, VW, VH);
	}

	const double SECONDS[4] = {10, 16, 24, 32};
	const double NOISE[3] = {0.005, 0.03, 0.08};
	for (double seconds : SECONDS) {
		for (double noise : NOISE) {
			int trials = 60, confidentBoth = 0, wrong = 0;
			std::vector<double> errors;
			for (int t = 0; t < trials; t++) {
				double offset = uniform(-0.5, 2.0), phase = uniform(0, 32);
				int64_t base = (int64_t)(uniform(1000, 100000) * 1e9);
				// Sound.
				std::vector<float> pcm((size_t)(seconds * 48000));
				double gain = uniform(0.2, 1.5);
				for (size_t i = 0; i < pcm.size(); i++)
					pcm[i] = (float)(gain * loop[(size_t)((phase * 48000) + i) % loop.size()]);
				addNoise(pcm, noise);
				sync::Series audio, video;
				sync::AudioOnsets ao;
				for (size_t i = 0; i < pcm.size(); i += 480)
					ao.push(pcm.data() + i, std::min<size_t>(480, pcm.size() - i),
						base + (int64_t)i * 1000000000LL / 48000, audio);
				// Picture: 60 fps, showing what the sound played `offset` seconds ago.
				sync::VideoOnsets vo;
				std::vector<uint8_t> screen(160 * 90 * 4);
				for (auto &p : screen)
					p = (uint8_t)uniform(0, 255);
				int left = (int)uniform(0, 96), top = (int)uniform(0, 54);
				for (int f = 0; f < (int)(seconds * 60); f++) {
					// Activity elsewhere: a flickering 24x20 area and now and then a big change.
					for (int y = 0; y < 20; y++)
						for (int x = 0; x < 24; x++)
							screen[((size_t)y * 160 + x + 130) * 4 + (y + x) % 3] =
								(uint8_t)uniform(60, 90);
					if (uniform(0, 1) < 0.004)
						for (size_t i = 0; i < 160 * 40 * 4; i++)
							screen[i] = (uint8_t)uniform(0, 255);
					double shown = std::fmod(phase + f / 60.0 - offset + 64, 32.0);
					const auto &frame = frames[(size_t)(shown * music::FPS) % frames.size()];
					for (int y = 0; y < VH; y++)
						memcpy(&screen[((size_t)(top + y) * 160 + left) * 4], &frame[(size_t)y * VW * 4],
						       VW * 4);
					vo.push(screen.data(), 160, 90, 160 * 4,
						base + (int64_t)f * 1000000000LL / 60 + (int64_t)uniform(0, 1e6), video);
				}
				sync::Match a = refAudio.find(audio, audio.first, audio.end());
				sync::Match v = refVideo.find(video, video.first, video.end());
				if (!sync::confident(a) || !sync::confident(v))
					continue;
				confidentBoth++;
				double error = (sync::offsetNs(v, a) / 1e9 - (offset + std::ceil((offset - phase) * 60) / 60 - (offset - phase) + 0.0005)) * 1000;
				if (std::fabs(error) > 40)
					wrong++;
				else
					errors.push_back(error);
			}
			double bias = 0, sq = 0;
			for (double e : errors)
				bias += e / errors.size();
			std::vector<double> mag;
			for (double e : errors) {
				sq += (e - bias) * (e - bias) / errors.size();
				mag.push_back(std::fabs(e));
			}
			std::sort(mag.begin(), mag.end());
			printf("%2.0f s noise %.3f: measured %2d/%d wrong %d | bias %+5.1f sd %4.1f p95 %4.1f worst %4.1f ms\n", seconds, noise,
			       confidentBoth, trials, wrong, bias, std::sqrt(sq), mag.empty() ? 0 : mag[mag.size() * 95 / 100],
			       mag.empty() ? 0 : mag.back());
		}
	}

	// Auto start: 8 s windows of unrelated sound, two checks in a row must agree.
	int starts = 0, checks = 0;
	float highest = 0;
	sync::Series audio;
	sync::AudioOnsets ao;
	double previous = -1000;
	std::vector<float> pcm(48000);
	for (int second = 0; second < 1200; second++) {
		std::fill(pcm.begin(), pcm.end(), 0.0f);
		// A four-on-the-floor beat for a while, then free noise.
		if ((second / 60) % 2)
			for (size_t i = 0; i < pcm.size(); i++)
				pcm[i] = (i % 24000 < 2400) ? (float)(0.3 * sin(i * 0.05)) : 0;
		addNoise(pcm, 0.05);
		ao.push(pcm.data(), pcm.size(), 5000000000000LL + second * 1000000000LL, audio);
		sync::Match m = refAudio.find(audio, audio.end() - 800 * sync::PER_10MS, audio.end());
		checks++;
		highest = std::max(highest, m.score);
		if (sync::confident(m) && m.score >= 0.45f) { // the plugin's auto-start threshold
			if (std::fabs(m.lag - previous) < 5 * sync::PER_10MS)
				starts++;
			previous = m.lag;
		} else
			previous = -1000;
	}
	printf("unrelated sound: %d false starts in %d checks (highest score %.2f)\n", starts, checks, highest);
	return 0;
}
