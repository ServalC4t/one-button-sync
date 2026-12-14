// Turns audio and video into "how strongly something started" per 5 ms, and finds where in the
// 32 s test loop such a series belongs. No OBS dependency, so it can be tested alone.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <vector>

namespace sync {

static const int BIN_MS = 5;
static const int64_t BIN_NS = BIN_MS * 1000000LL;
static const int LOOP_BINS = 32000 / BIN_MS; // 32 s
static const int PER_10MS = 10 / BIN_MS;

struct Series {
	size_t limit;
	int64_t first = 0; // absolute bin of data[0]
	std::deque<float> data;

	explicit Series(size_t limit_ = 2500) : limit(limit_) {}
	void clear() { data.clear(); }
	int64_t end() const { return first + (int64_t)data.size(); }
	void add(int64_t bin, float value)
	{
		// A jump in time (source restarted) starts a new series.
		if (!data.empty() && (bin - end() > 500 * PER_10MS || bin < first - 500 * PER_10MS))
			data.clear();
		if (data.empty())
			first = bin;
		while (end() <= bin)
			data.push_back(0);
		if (bin >= first)
			data[(size_t)(bin - first)] += value;
		while (data.size() > limit) {
			data.pop_front();
			first++;
		}
	}
};

// Rise of the loudness, in 20 ms windows every 5 ms.
struct AudioOnsets {
	int rate = 48000;
	std::vector<float> buf;
	float previous = -1;
	float loudest = 0; // highest window loudness since the caller last reset it

	void reset(int newRate)
	{
		rate = newRate;
		buf.clear();
		previous = -1;
		loudest = 0;
	}
	// ts is the time of samples[0].
	void push(const float *samples, size_t count, int64_t ts, Series &out)
	{
		const size_t window = (size_t)rate / 50, hop = (size_t)rate * BIN_MS / 1000;
		ts -= (int64_t)buf.size() * 1000000000LL / rate;
		buf.insert(buf.end(), samples, samples + count);
		size_t pos = 0;
		for (; pos + window <= buf.size(); pos += hop) {
			double energy = 0;
			for (size_t i = 0; i < window; i++)
				energy += (double)buf[pos + i] * buf[pos + i];
			float level = (float)std::sqrt(energy / window);
			loudest = std::max(loudest, level);
			int64_t time = ts + (int64_t)(pos + window) * 1000000000LL / rate;
			out.add(time / BIN_NS, previous < 0 ? 0 : std::max(0.0f, level - previous));
			previous = level;
		}
		buf.erase(buf.begin(), buf.begin() + pos);
	}
};

// How many pixels got brighter since the previous frame.
struct VideoOnsets {
	std::vector<uint8_t> last;

	void reset() { last.clear(); }
	void push(const uint8_t *bgra, int width, int height, int linesize, int64_t ts, Series &out)
	{
		const bool first = last.size() != (size_t)width * height;
		if (first)
			last.assign((size_t)width * height, 0);
		int brighter = 0;
		for (int y = 0; y < height; y++) {
			const uint8_t *p = bgra + (size_t)y * linesize;
			for (int x = 0; x < width; x++, p += 4) {
				int luma = (p[2] * 2 + p[1] * 5 + p[0]) / 8;
				uint8_t &was = last[(size_t)y * width + x];
				if (luma - was > 8)
					brighter++;
				was = (uint8_t)luma;
			}
		}
		out.add(ts / BIN_NS, first ? 0 : std::sqrt((float)brighter));
	}
};

inline std::vector<float> smoothed(const std::vector<float> &in, bool cyclic)
{
	// A Gaussian about 15 ms wide.
	const int reach = 3 * PER_10MS;
	std::vector<float> kernel;
	for (int k = -reach; k <= reach; k++)
		kernel.push_back((float)std::exp(-0.5 * k * k / (2.25 * PER_10MS * PER_10MS)));
	const int n = (int)in.size();
	std::vector<float> out(n, 0.0f);
	for (int i = 0; i < n; i++)
		for (int k = -reach; k <= reach; k++) {
			int j = i + k;
			if (cyclic)
				j = (j + n) % n;
			if (j >= 0 && j < n)
				out[i] += kernel[k + reach] * in[j];
		}
	return out;
}

struct Match {
	double lag = 0;  // bins: the reference's bin 0 happened at absolute bin == lag (mod 32 s)
	float score = 0; // correlation at the best lag, -1..1
	float ratio = 0; // best score / best score elsewhere
};

struct Reference {
	std::vector<float> value;
	std::vector<double> sum, square; // running sums over two loops

	explicit Reference(const float *raw)
	{
		value = smoothed(std::vector<float>(raw, raw + LOOP_BINS), true);
		sum.assign(2 * LOOP_BINS + 1, 0);
		square.assign(2 * LOOP_BINS + 1, 0);
		for (int i = 0; i < 2 * LOOP_BINS; i++) {
			double v = value[i % LOOP_BINS];
			sum[i + 1] = sum[i] + v;
			square[i + 1] = square[i] + v * v;
		}
	}

	// Looks at the bins [from, to) of the series.
	Match find(const Series &series, int64_t from, int64_t to) const
	{
		Match match;
		from = std::max(from, series.first);
		to = std::min(to, series.end());
		int n = (int)std::min<int64_t>(to - from, LOOP_BINS);
		if (n < 300 * PER_10MS)
			return match;
		from = to - n;
		std::vector<float> m(series.data.begin() + (from - series.first), series.data.begin() + (to - series.first));

		// Something else on screen (a window switch, a bang in the game) must not outweigh the notes.
		std::vector<float> active;
		for (float v : m)
			if (v > 0)
				active.push_back(v);
		if (active.size() < 10)
			return match;
		std::nth_element(active.begin(), active.begin() + active.size() * 3 / 4, active.end());
		float cap = active[active.size() * 3 / 4] * 2;
		for (float &v : m)
			v = std::min(v, cap);
		m = smoothed(m, false);

		double mean = 0, energy = 0;
		for (float v : m)
			mean += v;
		mean /= n;
		for (float &v : m) {
			v -= (float)mean;
			energy += (double)v * v;
		}
		if (energy <= 0)
			return match;

		std::vector<float> score(LOOP_BINS, 0);
		int best = 0;
		const int base = (int)(from % LOOP_BINS);
		for (int lag = 0; lag < LOOP_BINS; lag++) {
			const int start = (base - lag + LOOP_BINS) % LOOP_BINS;
			const int head = std::min(n, LOOP_BINS - start);
			double dot = 0;
			for (int i = 0; i < head; i++)
				dot += m[i] * value[start + i];
			for (int i = head; i < n; i++)
				dot += m[i] * value[i - head];
			double s = sum[start + n] - sum[start];
			double variance = square[start + n] - square[start] - s * s / n;
			score[lag] = variance > 0 ? (float)(dot / std::sqrt(energy * variance)) : 0;
			if (score[lag] > score[best])
				best = lag;
		}
		float second = 0;
		for (int lag = 0; lag < LOOP_BINS; lag++) {
			int distance = std::abs(lag - best);
			if (std::min(distance, LOOP_BINS - distance) > 30 * PER_10MS)
				second = std::max(second, score[lag]);
		}
		double a = score[(best + LOOP_BINS - 1) % LOOP_BINS], b = score[best], c = score[(best + 1) % LOOP_BINS];
		double bend = a - 2 * b + c;
		match.lag = best + (bend < 0 ? 0.5 * (a - c) / bend : 0);
		match.score = score[best];
		match.ratio = second > 0 ? score[best] / second : 100.0f;
		return match;
	}
};

inline bool confident(const Match &m)
{
	return m.score >= 0.30f && m.ratio >= 1.25f;
}

// Difference of two lags in ns, in (-16 s, 16 s]. Positive: the picture is behind the sound.
inline int64_t offsetNs(const Match &picture, const Match &sound)
{
	double bins = std::fmod(picture.lag - sound.lag, (double)LOOP_BINS);
	if (bins > LOOP_BINS / 2)
		bins -= LOOP_BINS;
	if (bins <= -LOOP_BINS / 2)
		bins += LOOP_BINS;
	return (int64_t)(bins * BIN_NS);
}

} // namespace sync
