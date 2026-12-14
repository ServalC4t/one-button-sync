// The test video: an original 32 s piece, each note lights a soft circle. Used to write the video and
// the reference data, and by the tests. No OBS dependency.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace music {

static const int W = 1280, H = 720, FPS = 30, RATE = 48000;
static const int BARS = 16, LOOP_S = BARS * 2;
static const double PI = 3.14159265358979;

struct Note {
	double time;
	int midi;
	bool melody;
};

// One bar is 8 eighths of 0.25 s. {eighth, midi}; the rhythm differs from bar to bar on purpose.
static const int MELODY[BARS][5][2] = {
	{{0, 76}, {3, 79}, {4, 81}, {6, 79}, {-1, 0}}, {{0, 74}, {2, 71}, {5, 74}, {-1, 0}},
	{{0, 72}, {1, 76}, {4, 81}, {7, 79}, {-1, 0}}, {{1, 76}, {4, 71}, {6, 74}, {-1, 0}},
	{{0, 72}, {3, 69}, {5, 72}, {6, 77}, {-1, 0}}, {{0, 76}, {4, 72}, {5, 74}, {-1, 0}},
	{{0, 77}, {2, 76}, {3, 74}, {6, 69}, {-1, 0}}, {{0, 74}, {5, 79}, {-1, 0}},
	{{0, 84}, {2, 79}, {3, 76}, {6, 79}, {-1, 0}}, {{1, 83}, {4, 79}, {7, 74}, {-1, 0}},
	{{0, 81}, {3, 84}, {5, 81}, {-1, 0}},          {{0, 79}, {1, 76}, {2, 71}, {6, 76}, {-1, 0}},
	{{0, 77}, {4, 81}, {7, 77}, {-1, 0}},          {{0, 79}, {3, 76}, {5, 72}, {-1, 0}},
	{{1, 74}, {2, 77}, {5, 81}, {6, 79}, {-1, 0}}, {{0, 74}, {4, 71}, {-1, 0}},
};
static const int CHORD[BARS][3] = {{48, 55, 64}, {47, 55, 62}, {45, 52, 60}, {43, 52, 59}, {41, 48, 57}, {40, 48, 55},
				   {38, 45, 53}, {43, 50, 59}, {48, 55, 64}, {47, 55, 62}, {45, 52, 60}, {43, 52, 59},
				   {41, 48, 57}, {40, 48, 55}, {38, 45, 53}, {43, 50, 59}};

inline std::vector<Note> notes()
{
	std::vector<Note> result;
	for (int bar = 0; bar < BARS; bar++) {
		for (int i = 0; i < 5 && MELODY[bar][i][0] >= 0; i++)
			result.push_back({bar * 2.0 + MELODY[bar][i][0] * 0.25, MELODY[bar][i][1], true});
		for (int i = 0; i < 3; i++)
			result.push_back({bar * 2.0 + i * 0.5, CHORD[bar][i], false});
	}
	return result;
}

// One seamless loop of audio: every tail wraps around to the start.
inline std::vector<double> synth(const std::vector<Note> &all)
{
	const int n = RATE * LOOP_S;
	std::vector<double> dry(n, 0.0);
	for (const Note &note : all) {
		double hz = 440.0 * pow(2.0, (note.midi - 69) / 12.0);
		double gain = note.melody ? 0.5 : 0.13, tau = note.melody ? 0.8 : 1.3;
		// Chords repeat every bar, so they swell in slowly: only the melody has clear starts.
		double attack = note.melody ? 0.008 : 0.45;
		int start = (int)(note.time * RATE), len = RATE * 4;
		for (int i = 0; i < len; i++) {
			double t = (double)i / RATE;
			double env = std::min(1.0, t / attack) * exp(-t / tau) * std::min(1.0, (len - i) / (0.2 * RATE));
			double v = sin(2 * PI * hz * t) + 0.28 * exp(-t / 0.35) * sin(4 * PI * hz * t) +
				   0.09 * exp(-t / 0.2) * sin(6 * PI * hz * t);
			dry[(start + i) % n] += gain * env * v;
		}
	}
	std::vector<double> out = dry;
	const double delay[3] = {0.097, 0.151, 0.233}, level[3] = {0.16, 0.12, 0.08};
	for (int k = 0; k < 3; k++)
		for (int i = 0; i < n; i++)
			out[(i + (int)(delay[k] * RATE)) % n] += level[k] * dry[i];
	double peak = 0;
	for (double v : out)
		peak = std::max(peak, fabs(v));
	for (double &v : out)
		v *= 0.32 / peak;
	return out;
}

// Top-down 0x00RRGGBB pixels at W x H.
inline void draw(std::vector<uint32_t> &frame, const std::vector<Note> &all, double now)
{
	std::vector<float> rgb((size_t)W * H * 3);
	for (int y = 0; y < H; y++) {
		float k = (float)y / H;
		for (int x = 0; x < W; x++) {
			float *p = &rgb[((size_t)y * W + x) * 3];
			p[0] = 14 + 12 * k;
			p[1] = 18 + 10 * k;
			p[2] = 38 + 22 * k;
		}
	}
	static const float PALETTE[5][3] = {
		{255, 205, 150}, {170, 215, 255}, {210, 185, 255}, {175, 240, 205}, {255, 180, 190}};
	for (size_t i = 0; i < all.size(); i++) {
		const Note &n = all[i];
		double age = now - n.time;
		if (age < 0)
			age += LOOP_S;
		if (age > 2.5)
			continue;
		float amp = (float)(exp(-age / 0.7) * std::min(1.0, (2.5 - age) / 0.5));
		float cx, cy, radius;
		if (n.melody) {
			cx = 160 + (n.midi - 69) * (W - 320) / 15.0f;
			cy = H * 0.45f + 120.0f * (float)sin(i * 2.4);
			radius = 120 + 25 * (float)age;
		} else {
			cx = 200 + (n.midi - 38) * 34.0f;
			cy = H * 0.92f;
			radius = 190;
			amp *= 0.3f * (float)std::min(1.0, age / 0.9);
		}
		const float *color = PALETTE[n.midi % 5];
		for (int y = std::max(0, (int)(cy - radius)); y < std::min(H, (int)(cy + radius)); y++) {
			for (int x = std::max(0, (int)(cx - radius)); x < std::min(W, (int)(cx + radius)); x++) {
				float d = sqrtf((x - cx) * (x - cx) + (y - cy) * (y - cy)) / radius;
				if (d >= 1)
					continue;
				float a = amp * (1 - d * d) * (1 - d * d) * 0.95f;
				float *p = &rgb[((size_t)y * W + x) * 3];
				for (int c = 0; c < 3; c++)
					p[c] += (color[c] - p[c]) * a;
			}
		}
	}
	frame.resize((size_t)W * H);
	for (size_t i = 0; i < (size_t)W * H; i++)
		frame[i] = ((uint32_t)rgb[i * 3] << 16) | ((uint32_t)rgb[i * 3 + 1] << 8) | (uint32_t)rgb[i * 3 + 2];
}

// Box-filtered copy of a frame, as BGRA.
inline std::vector<uint8_t> shrink(const std::vector<uint32_t> &frame, int w, int h)
{
	std::vector<uint8_t> out((size_t)w * h * 4, 0);
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			int x0 = x * W / w, x1 = (x + 1) * W / w, y0 = y * H / h, y1 = (y + 1) * H / h;
			int sum[3] = {0, 0, 0}, count = 0;
			for (int sy = y0; sy < y1; sy++)
				for (int sx = x0; sx < x1; sx++, count++) {
					uint32_t p = frame[(size_t)sy * W + sx];
					sum[0] += p & 255;
					sum[1] += (p >> 8) & 255;
					sum[2] += (p >> 16) & 255;
				}
			for (int c = 0; c < 3; c++)
				out[((size_t)y * w + x) * 4 + c] = (uint8_t)(sum[c] / count);
		}
	}
	return out;
}

} // namespace music
