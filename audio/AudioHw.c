// SPDX-License-Identifier: Apache-2.0
#define LOG_TAG "audio.primary.v500"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cutils/str_parms.h>
#include <hardware/audio.h>
#include <log/log.h>
#include <tinyalsa/asoundlib.h>

enum { SAMPLE_RATE = 48000, PERIOD_FRAMES = 480, PERIODS = 4, OUT_FRAMES = 240, OUT_PERIODS = 2, PCM_DEVICE = 0 };

struct v500_device {
    struct audio_hw_device hw;
    atomic_bool mic_muted;
};

struct v500_pcm {
    pthread_mutex_t lock;
    struct pcm *pcm;
    audio_devices_t devices;
    uint64_t frames;
    uint64_t frames_before_open;
};

struct v500_output {
    struct audio_stream_out stream;
    struct v500_pcm io;
};

struct v500_input {
    struct audio_stream_in stream;
    struct v500_pcm io;
    struct v500_device *device;
};

static int card_number(void)
{
    char path[32], suffix;
    int card;
    ssize_t length = readlink("/proc/asound/V500", path, sizeof(path) - 1);
    if (length < 0)
        return -errno;
    path[length] = '\0';
    if (sscanf(path, "card%d%c", &card, &suffix) != 1 || card < 0)
        return -ENODEV;
    return card;
}

static int apply_route(int card, audio_devices_t devices, bool input)
{
    bool wired = input ? devices == AUDIO_DEVICE_IN_WIRED_HEADSET :
        (devices & (AUDIO_DEVICE_OUT_WIRED_HEADSET | AUDIO_DEVICE_OUT_WIRED_HEADPHONE)) != 0;
    const char *control = input ? "Input Path" : "Output Path";
    const char *path = input ? (wired ? "Headset Mic" : "Built-in Mic") :
        (wired ? "Headphones" : "Speaker");

    struct mixer *mixer = mixer_open(card);
    if (!mixer)
        return -ENODEV;
    struct mixer_ctl *ctl = mixer_get_ctl_by_name(mixer, control);
    int ret = ctl ? mixer_ctl_set_enum_by_string(ctl, path) : (wired ? -ENODEV : 0);
    mixer_close(mixer);
    if (ret)
        ALOGE("Cannot select %s on %s: %d", path, control, ret);
    return ret;
}

static int open_pcm(struct v500_pcm *io, bool input)
{
    int card = card_number();
    if (card < 0)
        return card;
    int ret = apply_route(card, io->devices, input);
    if (ret)
        return ret;

    struct pcm_config config = {
        .channels = input ? 1 : 2,
        .rate = SAMPLE_RATE,
        .period_size = input ? PERIOD_FRAMES : OUT_FRAMES,
        .period_count = input ? PERIODS : OUT_PERIODS,
        .format = PCM_FORMAT_S16_LE,
        /* LG MM5. Kernel queues only complete, freshly committed periods. */
        .start_threshold = input ? 1 : OUT_FRAMES / 4,
        .stop_threshold = input ? 0 : 0x7fffffff,
        .avail_min = input ? 0 : 1,
    };
    struct pcm *pcm = pcm_open(card, PCM_DEVICE, PCM_MONOTONIC | (input ? PCM_IN : PCM_OUT),
                               &config);
    if (!pcm_is_ready(pcm)) {
        ALOGE("Cannot open V500 %s PCM: %s", input ? "capture" : "playback", pcm_get_error(pcm));
        pcm_close(pcm);
        return -ENODEV;
    }
    io->pcm = pcm;
    io->frames_before_open = io->frames;
    return 0;
}

static int pcm_standby(struct v500_pcm *io)
{
    pthread_mutex_lock(&io->lock);
    if (io->pcm) {
        pcm_close(io->pcm);
        io->pcm = NULL;
    }
    pthread_mutex_unlock(&io->lock);
    return 0;
}

static uint32_t get_rate(const struct audio_stream *stream) { return SAMPLE_RATE; }
static audio_format_t get_format(const struct audio_stream *stream) { return AUDIO_FORMAT_PCM_16_BIT; }
static int set_rate(struct audio_stream *stream, uint32_t rate) { return rate == SAMPLE_RATE ? 0 : -EINVAL; }
static int set_format(struct audio_stream *stream, audio_format_t format)
{
    return format == AUDIO_FORMAT_PCM_16_BIT ? 0 : -EINVAL;
}

static char *stream_get_parameters(const struct audio_stream *stream, const char *keys)
{
    return strdup("");
}

static int pcm_set_parameters(struct v500_pcm *io, const char *pairs, bool input)
{
    struct str_parms *params = str_parms_create_str(pairs);
    if (!params)
        return -ENOMEM;
    char route[24];
    int length = str_parms_get_str(params, AUDIO_PARAMETER_STREAM_ROUTING, route, sizeof(route));
    str_parms_destroy(params);
    if (length < 0)
        return 0;
    if (!length || (size_t)length >= sizeof(route))
        return -EINVAL;
    char *end;
    long long value = strtoll(route, &end, 10);
    if (*end || value < INT32_MIN || value > UINT32_MAX)
        return -EINVAL;
    if (!value)
        return 0;

    audio_devices_t devices = (audio_devices_t)value;
    if (((devices & AUDIO_DEVICE_BIT_IN) != 0) != input)
        return -EINVAL;
    pthread_mutex_lock(&io->lock);
    int ret = 0;
    if (io->pcm && io->devices != devices) {
        int card = card_number();
        ret = card < 0 ? card : apply_route(card, devices, input);
    }
    if (!ret)
        io->devices = devices;
    pthread_mutex_unlock(&io->lock);
    return ret;
}

static int stream_dump(const struct audio_stream *stream, int fd) { return 0; }
static int stream_effect(const struct audio_stream *stream, effect_handle_t effect) { return 0; }

static const struct audio_stream common_stream = {
    .get_sample_rate = get_rate,
    .set_sample_rate = set_rate,
    .get_format = get_format,
    .set_format = set_format,
    .get_parameters = stream_get_parameters,
    .dump = stream_dump,
    .add_audio_effect = stream_effect,
    .remove_audio_effect = stream_effect,
};

static audio_channel_mask_t out_channels(const struct audio_stream *stream) { return AUDIO_CHANNEL_OUT_STEREO; }
static size_t out_buffer_size(const struct audio_stream *stream) { return OUT_FRAMES * 2 * sizeof(int16_t); }
static int out_standby(struct audio_stream *stream) { return pcm_standby(&((struct v500_output *)stream)->io); }
static int out_set_parameters(struct audio_stream *stream, const char *pairs)
{
    return pcm_set_parameters(&((struct v500_output *)stream)->io, pairs, false);
}

static uint32_t out_latency(const struct audio_stream_out *stream)
{
    return OUT_FRAMES * OUT_PERIODS * 1000 / SAMPLE_RATE;
}

static ssize_t out_write(struct audio_stream_out *stream, const void *buffer, size_t bytes)
{
    struct v500_pcm *io = &((struct v500_output *)stream)->io;
    const unsigned int frame_bytes = 2 * sizeof(int16_t);
    if (bytes > UINT_MAX || bytes % frame_bytes)
        return -EINVAL;
    if (!bytes)
        return 0;

    pthread_mutex_lock(&io->lock);
    int ret = io->pcm ? 0 : open_pcm(io, false);
    if (!ret) {
        if (pcm_write(io->pcm, buffer, bytes)) {
            ALOGE("V500 PCM write: %s", pcm_get_error(io->pcm));
            pcm_close(io->pcm);
            io->pcm = NULL;
            ret = -EIO;
        } else {
            io->frames += bytes / frame_bytes;
        }
    }
    pthread_mutex_unlock(&io->lock);
    return ret ? (ssize_t)ret : (ssize_t)bytes;
}

static int playback_position(struct v500_pcm *io, uint64_t *rendered, uint64_t *total,
                             struct timespec *timestamp)
{
    unsigned int available;
    int ret = -ENODATA;

    pthread_mutex_lock(&io->lock);
    if (io->pcm && !pcm_get_htimestamp(io->pcm, &available, timestamp)) {
        unsigned int capacity = pcm_get_buffer_size(io->pcm);
        uint64_t pending = capacity - (available < capacity ? available : capacity);
        uint64_t submitted = io->frames - io->frames_before_open;
        *rendered = submitted > pending ? submitted - pending : 0;
        *total = io->frames_before_open + *rendered;
        ret = 0;
    }
    pthread_mutex_unlock(&io->lock);
    return ret;
}

static int out_position(const struct audio_stream_out *stream, uint64_t *frames,
                        struct timespec *timestamp)
{
    struct v500_pcm *io = &((struct v500_output *)stream)->io;
    uint64_t rendered;
    return playback_position(io, &rendered, frames, timestamp);
}

static int out_render_position(const struct audio_stream_out *stream, uint32_t *frames)
{
    struct v500_pcm *io = &((struct v500_output *)stream)->io;
    uint64_t rendered, total;
    struct timespec timestamp;
    int ret = playback_position(io, &rendered, &total, &timestamp);
    if (!ret)
        *frames = (uint32_t)rendered;
    return ret;
}

static audio_channel_mask_t in_channels(const struct audio_stream *stream) { return AUDIO_CHANNEL_IN_MONO; }
static size_t in_buffer_size(const struct audio_stream *stream) { return PERIOD_FRAMES * sizeof(int16_t); }
static int in_standby(struct audio_stream *stream) { return pcm_standby(&((struct v500_input *)stream)->io); }
static int in_set_parameters(struct audio_stream *stream, const char *pairs)
{
    return pcm_set_parameters(&((struct v500_input *)stream)->io, pairs, true);
}
static uint32_t in_lost(struct audio_stream_in *stream) { return 0; }
static int in_gain(struct audio_stream_in *stream, float gain) { return -ENOSYS; }

static ssize_t in_read(struct audio_stream_in *stream, void *buffer, size_t bytes)
{
    struct v500_input *input = (struct v500_input *)stream;
    struct v500_pcm *io = &input->io;
    if (bytes > UINT_MAX || bytes % sizeof(int16_t))
        return -EINVAL;
    if (!bytes)
        return 0;

    pthread_mutex_lock(&io->lock);
    int ret = io->pcm ? 0 : open_pcm(io, true);
    if (!ret) {
        if (pcm_read(io->pcm, buffer, bytes)) {
            ALOGE("V500 PCM read: %s", pcm_get_error(io->pcm));
            pcm_close(io->pcm);
            io->pcm = NULL;
            ret = -EIO;
        } else {
            io->frames += bytes / sizeof(int16_t);
            if (atomic_load(&input->device->mic_muted))
                memset(buffer, 0, bytes);
        }
    }
    pthread_mutex_unlock(&io->lock);
    return ret ? (ssize_t)ret : (ssize_t)bytes;
}

static int in_position(const struct audio_stream_in *stream, int64_t *frames, int64_t *time)
{
    struct v500_pcm *io = &((struct v500_input *)stream)->io;
    unsigned int available;
    struct timespec timestamp;
    int ret = -ENODATA;

    pthread_mutex_lock(&io->lock);
    if (io->pcm && !pcm_get_htimestamp(io->pcm, &available, &timestamp)) {
        *frames = io->frames + available;
        *time = (int64_t)timestamp.tv_sec * 1000000000 + timestamp.tv_nsec;
        ret = 0;
    }
    pthread_mutex_unlock(&io->lock);
    return ret;
}

static bool fill_config(struct audio_config *config, audio_channel_mask_t mask)
{
    bool supported = (!config->sample_rate || config->sample_rate == SAMPLE_RATE) &&
        (config->format == AUDIO_FORMAT_DEFAULT || config->format == AUDIO_FORMAT_PCM_16_BIT) &&
        (config->channel_mask == AUDIO_CHANNEL_NONE || config->channel_mask == mask);
    config->sample_rate = SAMPLE_RATE;
    config->format = AUDIO_FORMAT_PCM_16_BIT;
    config->channel_mask = mask;
    return supported;
}

static int open_output(struct audio_hw_device *device, audio_io_handle_t handle,
                       audio_devices_t devices, audio_output_flags_t flags,
                       struct audio_config *config, struct audio_stream_out **stream,
                       const char *address)
{
    *stream = NULL;
    if (!fill_config(config, AUDIO_CHANNEL_OUT_STEREO))
        return -EINVAL;
    struct v500_output *output = calloc(1, sizeof(*output));
    if (!output)
        return -ENOMEM;
    int ret = pthread_mutex_init(&output->io.lock, NULL);
    if (ret) {
        free(output);
        return -ret;
    }
    output->io.devices = devices;
    output->stream.common = common_stream;
    output->stream.common.set_parameters = out_set_parameters;
    output->stream.common.get_buffer_size = out_buffer_size;
    output->stream.common.get_channels = out_channels;
    output->stream.common.standby = out_standby;
    output->stream.get_latency = out_latency;
    output->stream.write = out_write;
    output->stream.get_render_position = out_render_position;
    output->stream.get_presentation_position = out_position;
    *stream = &output->stream;
    return 0;
}

static void close_output(struct audio_hw_device *device, struct audio_stream_out *stream)
{
    struct v500_output *output = (struct v500_output *)stream;
    pcm_standby(&output->io);
    pthread_mutex_destroy(&output->io.lock);
    free(output);
}

static int open_input(struct audio_hw_device *device, audio_io_handle_t handle,
                      audio_devices_t devices, struct audio_config *config,
                      struct audio_stream_in **stream, audio_input_flags_t flags,
                      const char *address, audio_source_t source)
{
    *stream = NULL;
    if (!fill_config(config, AUDIO_CHANNEL_IN_MONO))
        return -EINVAL;
    struct v500_input *input = calloc(1, sizeof(*input));
    if (!input)
        return -ENOMEM;
    int ret = pthread_mutex_init(&input->io.lock, NULL);
    if (ret) {
        free(input);
        return -ret;
    }
    input->device = (struct v500_device *)device;
    input->io.devices = devices;
    input->stream.common = common_stream;
    input->stream.common.set_parameters = in_set_parameters;
    input->stream.common.get_buffer_size = in_buffer_size;
    input->stream.common.get_channels = in_channels;
    input->stream.common.standby = in_standby;
    input->stream.read = in_read;
    input->stream.set_gain = in_gain;
    input->stream.get_input_frames_lost = in_lost;
    input->stream.get_capture_position = in_position;
    *stream = &input->stream;
    return 0;
}

static void close_input(struct audio_hw_device *device, struct audio_stream_in *stream)
{
    struct v500_input *input = (struct v500_input *)stream;
    pcm_standby(&input->io);
    pthread_mutex_destroy(&input->io.lock);
    free(input);
}

static int init_check(const struct audio_hw_device *device)
{
    int card = card_number();
    return card < 0 ? card : 0;
}

static int set_mute(struct audio_hw_device *device, bool mute)
{
    atomic_store(&((struct v500_device *)device)->mic_muted, mute);
    return 0;
}

static int get_mute(const struct audio_hw_device *device, bool *mute)
{
    *mute = atomic_load(&((const struct v500_device *)device)->mic_muted);
    return 0;
}

static int set_mode(struct audio_hw_device *device, audio_mode_t mode) { return 0; }
static int set_voice_volume(struct audio_hw_device *device, float volume) { return -ENOSYS; }
static int set_parameters(struct audio_hw_device *device, const char *pairs) { return 0; }
static char *get_parameters(const struct audio_hw_device *device, const char *keys) { return strdup(""); }
static int dump(const struct audio_hw_device *device, int fd) { return 0; }

static size_t input_buffer_size(const struct audio_hw_device *device, const struct audio_config *config)
{
    struct audio_config request = *config;
    return fill_config(&request, AUDIO_CHANNEL_IN_MONO) ? in_buffer_size(NULL) : 0;
}

static int close_device(struct hw_device_t *device)
{
    free(device);
    return 0;
}

static int open_device(const struct hw_module_t *module, const char *name, struct hw_device_t **device)
{
    if (strcmp(name, AUDIO_HARDWARE_INTERFACE))
        return -EINVAL;
    struct v500_device *v500 = calloc(1, sizeof(*v500));
    if (!v500)
        return -ENOMEM;
    atomic_init(&v500->mic_muted, false);
    v500->hw = (struct audio_hw_device) {
        .common = {
            .tag = HARDWARE_DEVICE_TAG,
            .version = AUDIO_DEVICE_API_VERSION_2_0,
            .module = (struct hw_module_t *)module,
            .close = close_device,
        },
        .init_check = init_check,
        .set_mode = set_mode,
        .set_voice_volume = set_voice_volume,
        .set_mic_mute = set_mute,
        .get_mic_mute = get_mute,
        .set_parameters = set_parameters,
        .get_parameters = get_parameters,
        .get_input_buffer_size = input_buffer_size,
        .open_output_stream = open_output,
        .close_output_stream = close_output,
        .open_input_stream = open_input,
        .close_input_stream = close_input,
        .dump = dump,
    };
    *device = &v500->hw.common;
    return 0;
}

static struct hw_module_methods_t methods = { .open = open_device };

struct audio_module HAL_MODULE_INFO_SYM = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = AUDIO_MODULE_API_VERSION_0_1,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = AUDIO_HARDWARE_MODULE_ID,
        .name = "LG V500 Audio HAL",
        .methods = &methods,
    },
};
