// "One button A/V sync": an audio filter for the source that carries the game PC's sound.
// It listens at the filter's input (so the source may be muted), and when it hears the test video's
// music it watches the program output until the lights match, then sets the source's Sync Offset.
// The offset itself is measured on the mixed audio: filters see timestamps from before libobs
// smooths them, which can be up to 70 ms away from where the sound really lands.
#include <obs-module.h>
#include <util/platform.h>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include "detect.h"
#include "reference.h"

OBS_DECLARE_MODULE()

static const uint64_t SEC = 1000000000ULL;
static const uint64_t MIN_NS = 8 * SEC, MAX_NS = 24 * SEC;
static const int64_t NEAR_NS = 5000000;                         // smaller differences are left alone
static const int64_t LOWEST = -950000000, HIGHEST = 5000000000; // supported Sync Offset

static const sync::Reference refAudio(REF_AUDIO), refVideo(REF_VIDEO);

struct Filter {
	obs_source_t *self = nullptr;
	obs_hotkey_id hotkey = OBS_INVALID_HOTKEY_ID;

	std::mutex lock; // everything below; never held while calling into OBS
	std::condition_variable wake;
	bool quit = false, requested = false, measuring = false, autoMode = true;
	sync::AudioOnsets audioOnsets;
	sync::VideoOnsets videoOnsets;
	sync::Series audio{2600 * sync::PER_10MS}, video{2600 * sync::PER_10MS};
	sync::AudioOnsets mixOnsets; // the mixed track, while measuring
	sync::Series mix{2600 * sync::PER_10MS};
	int64_t adjust = 0; // source clock -> OBS clock, as libobs does it
	std::string status = "テスト動画を再生すると自動で直します。";
	std::thread worker;
};

// Only the worker thread touches this.
struct Worker {
	uint64_t startNs = 0, lastHeard = 0, retryAt = 0;
	int64_t lastEnd = 0;
	bool armed = true;
	int hits = 0;
	double lastLag = 0;
	bool agreed = false;
	int64_t lastOffset = 0;
	// What begin() changed, to be put back.
	obs_weak_source_t *target = nullptr;
	size_t track = 0;
	bool rerouted = false;
	uint32_t mixers = 0;
};

struct Result {
	obs_weak_source_t *filter = nullptr;
	bool measured = false;
	int64_t offset = 0;
	std::string message; // when not measured
};

static void setStatus(Filter *f, const std::string &text)
{
	std::lock_guard<std::mutex> guard(f->lock);
	f->status = text;
}

static void refreshTask(void *param)
{
	obs_weak_source_t *weak = (obs_weak_source_t *)param;
	obs_source_t *filter = obs_weak_source_get_source(weak);
	if (filter) {
		obs_source_update_properties(filter);
		obs_source_release(filter);
	}
	obs_weak_source_release(weak);
}

static void refreshLater(Filter *f)
{
	obs_queue_task(OBS_TASK_UI, refreshTask, obs_source_get_weak_source(f->self), false);
}

// libobs ignores a change away from 0 while audio keeps flowing, so write twice.
static void writeOffset(obs_source_t *target, int64_t value)
{
	obs_source_set_sync_offset(target, value + 1000000);
	os_sleep_ms(100);
	obs_source_set_sync_offset(target, value);
}

// Runs on the UI thread.
static void applyTask(void *param)
{
	Result *result = (Result *)param;
	obs_source_t *filter = obs_weak_source_get_source(result->filter);
	if (filter) {
		Filter *f = (Filter *)obs_obj_get_data(filter);
		obs_source_t *target = obs_filter_get_parent(filter);
		char text[256];
		snprintf(text, sizeof(text), "%s", result->message.c_str());
		if (result->measured && target) {
			// result->offset is what is still left over with the current setting.
			const int64_t old = obs_source_get_sync_offset(target), next = old + result->offset;
			const int oldMs = (int)(old / 1000000), nextMs = (int)(next / 1000000);
			if (next < LOWEST || next > HIGHEST) {
				snprintf(text, sizeof(text), "ズレが大きすぎて直せません(測定値 %d ms)。", nextMs);
			} else if (std::llabs(next - old) < NEAR_NS) {
				snprintf(text, sizeof(text), "ズレはありません(設定 %d ms、測定 %d ms)。", oldMs, nextMs);
			} else {
				writeOffset(target, next);
				snprintf(text, sizeof(text), "直しました。同期オフセット %d ms → %d ms", oldMs, nextMs);
			}
		}
		blog(LOG_INFO, "[one-button-sync] %s", text);
		if (f) {
			setStatus(f, text);
			obs_source_update_properties(filter);
		}
		obs_source_release(filter);
	}
	obs_weak_source_release(result->filter);
	delete result;
}

static void onVideo(void *param, struct video_data *frame)
{
	Filter *f = (Filter *)param;
	std::lock_guard<std::mutex> guard(f->lock);
	if (f->measuring)
		f->videoOnsets.push(frame->data[0], 160, 90, (int)frame->linesize[0], (int64_t)frame->timestamp,
				    f->video);
}

// The sound as it really leaves OBS, on the same clock as the pictures.
static void onMix(void *param, size_t, struct audio_data *data)
{
	Filter *f = (Filter *)param;
	std::lock_guard<std::mutex> guard(f->lock);
	if (f->measuring)
		f->mixOnsets.push((const float *)data->data[0], data->frames, (int64_t)data->timestamp, f->mix);
}

static void startAudio(Filter *f, Worker &w)
{
	obs_source_t *target = obs_filter_get_parent(f->self);
	w.track = 0;
	w.rerouted = false;
	if (target) {
		w.target = obs_source_get_weak_source(target);
		w.mixers = obs_source_get_audio_mixers(target);
		if (obs_source_muted(target) || !(w.mixers & 0x3F)) {
			// Keep a muted source off the stream: listen to it alone on track 6.
			w.rerouted = obs_source_muted(target);
			w.track = MAX_AUDIO_MIXES - 1;
			obs_source_set_audio_mixers(target, 1u << w.track);
			if (w.rerouted)
				obs_source_set_muted(target, false);
		} else {
			while (!(w.mixers & (1u << w.track)))
				w.track++;
		}
		// Make sure the shown offset is the one in effect.
		const int64_t offset = obs_source_get_sync_offset(target);
		if (offset != 0)
			writeOffset(target, offset);
	}
	struct audio_convert_info mono = {};
	mono.samples_per_sec = audio_output_get_sample_rate(obs_get_audio());
	mono.format = AUDIO_FORMAT_FLOAT_PLANAR;
	mono.speakers = SPEAKERS_MONO;
	obs_add_raw_audio_callback(w.track, &mono, onMix, f);
}

static void stopAudio(Filter *f, Worker &w)
{
	obs_remove_raw_audio_callback(w.track, onMix, f);
	obs_source_t *target = w.target ? obs_weak_source_get_source(w.target) : nullptr;
	if (target) {
		if (w.rerouted)
			obs_source_set_muted(target, true);
		if (w.track == MAX_AUDIO_MIXES - 1)
			obs_source_set_audio_mixers(target, w.mixers);
		obs_source_release(target);
	}
	obs_weak_source_release(w.target);
	w.target = nullptr;
}

static void startVideo(Filter *f)
{
	struct video_scale_info video = {};
	video.format = VIDEO_FORMAT_BGRA;
	video.width = 160;
	video.height = 90;
	video.range = VIDEO_RANGE_FULL;
	video.colorspace = VIDEO_CS_709;
	obs_add_raw_video_callback2(&video, 1, onVideo, f);
}

static void begin(Filter *f, Worker &w, uint64_t now)
{
	startAudio(f, w);
	{
		std::lock_guard<std::mutex> guard(f->lock);
		f->measuring = true;
		f->mix.clear();
		f->mixOnsets.reset((int)audio_output_get_sample_rate(obs_get_audio()));
		f->video.clear();
		f->videoOnsets.reset();
		f->status = "測定中…(10〜20秒)";
	}
	w.startNs = now;
	w.agreed = false;
	w.armed = false;
	w.retryAt = 0;
	startVideo(f);
	refreshLater(f);
}

// Watches for the music while idle.
static void listen(Filter *f, Worker &w, uint64_t now)
{
	sync::Series audio;
	bool loud;
	{
		std::lock_guard<std::mutex> guard(f->lock);
		audio = f->audio;
		loud = f->audioOnsets.loudest > 0.002f;
		f->audioOnsets.loudest = 0;
	}
	sync::Match m;
	const bool fresh = audio.end() != w.lastEnd;
	w.lastEnd = audio.end();
	if (fresh && loud && audio.data.size() >= 800 * sync::PER_10MS)
		m = refAudio.find(audio, audio.end() - 800 * sync::PER_10MS, audio.end());
	if (sync::confident(m) && m.score >= 0.45f) {
		double distance = std::fabs(m.lag - w.lastLag);
		w.hits = std::min(distance, sync::LOOP_BINS - distance) < 5 * sync::PER_10MS ? w.hits + 1 : 1;
		w.lastLag = m.lag;
		w.lastHeard = now;
	} else {
		w.hits = 0;
	}
	// One measurement per playback; try again after a failure or once the music has stopped.
	if (!w.armed && ((w.retryAt && now >= w.retryAt) || now - w.lastHeard > 6 * SEC))
		w.armed = true;
	if (w.armed && w.hits >= 2) {
		blog(LOG_INFO, "[one-button-sync] test music heard (score %.2f, ratio %.2f)", m.score, m.ratio);
		begin(f, w, now);
	}
}

static void measure(Filter *f, Worker &w, uint64_t now)
{
	const uint64_t elapsed = now - w.startNs;
	if (elapsed < MIN_NS)
		return;
	sync::Series audio, video;
	{
		std::lock_guard<std::mutex> guard(f->lock);
		audio = f->mix;
		video = f->video;
	}
	const int64_t from = (int64_t)w.startNs / sync::BIN_NS;
	const sync::Match a = refAudio.find(audio, from, audio.end());
	const sync::Match v = refVideo.find(video, from, video.end());

	// Two checks in a row must give the same answer.
	bool done = false;
	int64_t offset = 0;
	if (sync::confident(a) && sync::confident(v)) {
		offset = sync::offsetNs(v, a);
		done = w.agreed && std::llabs(offset - w.lastOffset) < 10000000;
		w.agreed = true;
		w.lastOffset = offset;
	} else {
		w.agreed = false;
	}
	if (!done && elapsed < MAX_NS)
		return;

	// Outside the lock: removing waits for a callback that may be waiting for the lock.
	obs_remove_raw_video_callback(onVideo, f);
	{
		std::lock_guard<std::mutex> guard(f->lock);
		f->measuring = false;
	}
	stopAudio(f, w);
	w.lastHeard = now;
	w.hits = 0;
	Result *result = new Result;
	result->filter = obs_source_get_weak_source(f->self);
	result->measured = done;
	result->offset = offset;
	if (!done) {
		w.retryAt = now + 30 * SEC;
		if (!sync::confident(a))
			result->message = "テストの曲が聞き取れません。ゲーム音を下げて、もう一度再生してください。";
		else
			result->message = "映像の光が読めません。テスト動画が配信画面に映っているか確認してください。";
	}
	blog(LOG_INFO, "[one-button-sync] sound %.2f/%.2f, picture %.2f/%.2f, left over %lld us, mix track %d", a.score, a.ratio,
	     v.score, v.ratio, (long long)(offset / 1000), (int)w.track + 1);
	obs_queue_task(OBS_TASK_UI, applyTask, result, false);
}

static void run(Filter *f)
{
	Worker w;
	for (;;) {
		bool measuring, requested, autoMode;
		{
			std::unique_lock<std::mutex> guard(f->lock);
			f->wake.wait_for(guard, std::chrono::milliseconds(500),
					 [f] { return f->quit || f->requested; });
			if (f->quit)
				break;
			measuring = f->measuring;
			requested = f->requested;
			autoMode = f->autoMode;
			f->requested = false;
		}
		const uint64_t now = os_gettime_ns();
		if (measuring)
			measure(f, w, now);
		else if (requested)
			begin(f, w, now);
		else if (autoMode)
			listen(f, w, now);
	}
	bool measuring;
	{
		std::lock_guard<std::mutex> guard(f->lock);
		measuring = f->measuring;
		f->measuring = false;
	}
	if (measuring) {
		obs_remove_raw_video_callback(onVideo, f);
		stopAudio(f, w);
	}
}

static void requestMeasurement(Filter *f)
{
	{
		std::lock_guard<std::mutex> guard(f->lock);
		if (f->measuring)
			return;
		f->requested = true;
		f->status = "測定中…(10〜20秒)";
	}
	f->wake.notify_all();
}

static bool onButton(obs_properties_t *, obs_property_t *, void *data)
{
	Filter *f = (Filter *)data;
	requestMeasurement(f);
	refreshLater(f);
	return false;
}

static void onHotkey(void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	if (pressed)
		requestMeasurement((Filter *)data);
}

static const char *filterName(void *)
{
	return "ワンボタン音ズレ修理";
}

static void filterDefaults(obs_data_t *settings)
{
	obs_data_set_default_bool(settings, "auto", true);
}

static void filterUpdate(void *data, obs_data_t *settings)
{
	Filter *f = (Filter *)data;
	std::lock_guard<std::mutex> guard(f->lock);
	f->autoMode = obs_data_get_bool(settings, "auto");
}

static void *filterCreate(obs_data_t *settings, obs_source_t *source)
{
	Filter *f = new Filter;
	f->self = source;
	f->audioOnsets.reset((int)audio_output_get_sample_rate(obs_get_audio()));
	filterUpdate(f, settings);
	f->worker = std::thread(run, f);
	return f;
}

static void dropHotkey(Filter *f)
{
	if (f->hotkey != OBS_INVALID_HOTKEY_ID)
		obs_hotkey_unregister(f->hotkey);
	f->hotkey = OBS_INVALID_HOTKEY_ID;
}

static void filterDestroy(void *data)
{
	Filter *f = (Filter *)data;
	dropHotkey(f);
	{
		std::lock_guard<std::mutex> guard(f->lock);
		f->quit = true;
	}
	f->wake.notify_all();
	f->worker.join();
	delete f;
}

// The hotkey belongs to the audio source, so OBS saves the key binding with it.
static void filterAdd(void *data, obs_source_t *parent)
{
	Filter *f = (Filter *)data;
	dropHotkey(f);
	f->hotkey = obs_hotkey_register_source(parent, "one_button_sync.measure", "音ズレを直す", onHotkey, f);
}

static void filterRemove(void *data, obs_source_t *)
{
	dropHotkey((Filter *)data);
}

static obs_properties_t *filterProperties(void *data)
{
	Filter *f = (Filter *)data;
	obs_properties_t *props = obs_properties_create();
	std::string status;
	{
		std::lock_guard<std::mutex> guard(f->lock);
		status = f->status;
	}
	obs_properties_add_text(props, "status", status.c_str(), OBS_TEXT_INFO);
	obs_properties_add_bool(props, "auto", "テスト動画が流れたら自動で直す");
	obs_properties_add_button2(props, "measure", "今すぐ測る", onButton, data);
	return props;
}

static struct obs_audio_data *filterAudio(void *data, struct obs_audio_data *audio)
{
	Filter *f = (Filter *)data;
	const float *left = (const float *)audio->data[0], *right = (const float *)audio->data[1];
	if (!left || !audio->frames)
		return audio;
	std::vector<float> mono(audio->frames);
	for (uint32_t i = 0; i < audio->frames; i++)
		mono[i] = right ? (left[i] + right[i]) / 2 : left[i];

	const int64_t now = (int64_t)os_gettime_ns();
	int64_t ts = (int64_t)audio->timestamp;
	std::lock_guard<std::mutex> guard(f->lock);
	if (std::llabs(ts - now) >= 2 * (int64_t)SEC) {
		if (std::llabs(ts + f->adjust - now) >= 2 * (int64_t)SEC)
			f->adjust = now - ts;
		ts += f->adjust;
	}
	f->audioOnsets.push(mono.data(), mono.size(), ts, f->audio);
	return audio;
}

bool obs_module_load(void)
{
	static struct obs_source_info info = {};
	info.id = "one_button_sync_filter";
	info.type = OBS_SOURCE_TYPE_FILTER;
	info.output_flags = OBS_SOURCE_AUDIO;
	info.get_name = filterName;
	info.create = filterCreate;
	info.destroy = filterDestroy;
	info.get_defaults = filterDefaults;
	info.update = filterUpdate;
	info.get_properties = filterProperties;
	info.filter_audio = filterAudio;
	info.filter_add = filterAdd;
	info.filter_remove = filterRemove;
	obs_register_source(&info);
	return true;
}
