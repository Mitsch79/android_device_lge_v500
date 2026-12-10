// SPDX-License-Identifier: Apache-2.0
#include <android/looper.h>
#include <android/sensor.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define NS_PER_S INT64_C(1000000000)
enum { SENSOR_TYPE_ORIENTATION = 3 };  // Deprecated public Android sensor type.

static const int supported[] = {
    ASENSOR_TYPE_ACCELEROMETER, ASENSOR_TYPE_MAGNETIC_FIELD, ASENSOR_TYPE_GYROSCOPE,
    ASENSOR_TYPE_LIGHT, SENSOR_TYPE_ORIENTATION, ASENSOR_TYPE_GRAVITY,
    ASENSOR_TYPE_LINEAR_ACCELERATION, ASENSOR_TYPE_ROTATION_VECTOR,
    ASENSOR_TYPE_GAME_ROTATION_VECTOR, ASENSOR_TYPE_GEOMAGNETIC_ROTATION_VECTOR,
    ASENSOR_TYPE_MAGNETIC_FIELD_UNCALIBRATED, ASENSOR_TYPE_GYROSCOPE_UNCALIBRATED,
    ASENSOR_TYPE_SIGNIFICANT_MOTION,
};

struct sensor_run {
    const ASensor* sensor;
    int type;
    unsigned int count;
    int64_t first;
    int64_t last;
    int64_t last_output;
    unsigned int invalid;
};

static int64_t boot_time_ns(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_BOOTTIME, &now)) return -1;
    return (int64_t)now.tv_sec * NS_PER_S + now.tv_nsec;
}

static int convert(const char* argument, int min, int max) {
    errno = 0;
    char* end;
    const long value = strtol(argument, &end, 10);
    return errno == 0 && end != argument && *end == '\0' && min <= value && value <= max
            ? (int)value : -1;
}

static unsigned int dimensions(int type) {
    switch (type) {
    case ASENSOR_TYPE_LIGHT:
    case ASENSOR_TYPE_SIGNIFICANT_MOTION:
        return 1;
    case ASENSOR_TYPE_GAME_ROTATION_VECTOR:
        return 4;
    case ASENSOR_TYPE_ROTATION_VECTOR:
    case ASENSOR_TYPE_GEOMAGNETIC_ROTATION_VECTOR:
        return 5;
    case ASENSOR_TYPE_MAGNETIC_FIELD_UNCALIBRATED:
    case ASENSOR_TYPE_GYROSCOPE_UNCALIBRATED:
        return 6;
    default:
        return 3;
    }
}

static void record(struct sensor_run* run, const ASensorEvent* event, int64_t now) {
    const unsigned int fields = dimensions(event->type);
    if (event->timestamp <= 0 || event->timestamp <= run->last || now - event->timestamp < -20000000) {
        ++run->invalid;
        return;
    }
    for (unsigned int i = 0; i < fields; ++i) {
        if (!isfinite(event->data[i])) {
            ++run->invalid;
            return;
        }
    }
    if (run->count++ == 0) run->first = event->timestamp;
    run->last = event->timestamp;
    if (run->last_output && event->timestamp - run->last_output < NS_PER_S / 8) return;
    run->last_output = event->timestamp;
    printf("event type=%d ns=%" PRId64 " age_ns=%" PRId64, event->type, event->timestamp,
           now - event->timestamp);
    for (unsigned int i = 0; i < fields; ++i) printf(" %.6f", event->data[i]);
    puts("");
}

int main(int argc, char** argv) {
    // Type 0 subscribes to all continuous and on-change entries. Type 17 is
    // exercised separately since enabling it may wake the tablet.
    if (argc < 3 || argc > 4) return 2;
    const int type = convert(argv[1], 0, INT_MAX);
    const int seconds = convert(argv[2], 1, 1800);
    const int period_us = argc == 4 ? convert(argv[3], 5000, 1000000) : 20000;
    if (seconds < 0 || type < 0 || period_us < 0) return 2;
    setvbuf(stdout, NULL, _IOLBF, 0);

    ASensorManager* manager = ASensorManager_getInstanceForPackage("com.android.shell");
    ALooper* looper = ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS);
    if (!manager || !looper) return 1;
    ASensorEventQueue* queue = ASensorManager_createEventQueue(manager, looper, 1, NULL, NULL);
    if (!queue) return 1;
    struct sensor_run runs[sizeof(supported) / sizeof(supported[0])] = {0};
    unsigned int enabled = 0;
    unsigned int failed = 0;
    for (unsigned int i = 0; i < sizeof(supported) / sizeof(supported[0]); ++i) {
        const int sensor_type = supported[i];
        if (type ? type != sensor_type : sensor_type == ASENSOR_TYPE_SIGNIFICANT_MOTION) continue;
        const ASensor* sensor = ASensorManager_getDefaultSensor(manager, sensor_type);
        if (!sensor) {
            printf("missing type=%d\n", sensor_type);
            ++failed;
            continue;
        }
        const int min_period = ASensor_getMinDelay(sensor);
        const int requested = period_us > min_period ? period_us : min_period;
        const int status = ASensorEventQueue_registerSensor(queue, sensor, requested, 0);
        printf("subscribe type=%d name=%s period_us=%d result=%d\n",
               sensor_type, ASensor_getName(sensor), requested, status);
        if (status < 0) {
            ++failed;
            continue;
        }
        runs[enabled++] = (struct sensor_run){.sensor = sensor, .type = sensor_type};
    }
    if (enabled == 0) {
        ASensorManager_destroyEventQueue(manager, queue);
        return 1;
    }
    const int64_t deadline = boot_time_ns() + seconds * NS_PER_S;
    puts("ready");
    while (boot_time_ns() < deadline) {
        if (ALooper_pollOnce(500, NULL, NULL, NULL) == ALOOPER_POLL_ERROR) {
            ++failed;
            break;
        }
        ASensorEvent buffer[32];
        ssize_t count;
        while ((count = ASensorEventQueue_getEvents(queue, buffer, 32)) > 0) {
            const int64_t now = boot_time_ns();
            for (ssize_t i = 0; i < count; ++i) {
                for (unsigned int j = 0; j < enabled; ++j) {
                    if (runs[j].type == buffer[i].type) record(&runs[j], &buffer[i], now);
                }
            }
        }
    }
    for (unsigned int i = 0; i < enabled; ++i) {
        const struct sensor_run* run = &runs[i];
        const int64_t duration = run->last - run->first;
        const double rate = duration > 0 ? (run->count - 1.0) * NS_PER_S / duration : 0;
        printf("summary type=%d events=%u invalid=%u hz=%.3f\n",
               run->type, run->count, run->invalid, rate);
        if (!run->count || run->invalid ||
            (run->type == ASENSOR_TYPE_SIGNIFICANT_MOTION && run->count != 1)) ++failed;
        ASensorEventQueue_disableSensor(queue, run->sensor);
    }
    ASensorManager_destroyEventQueue(manager, queue);
    return failed ? 1 : 0;
}
