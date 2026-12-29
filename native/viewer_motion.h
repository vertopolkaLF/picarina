// A strip position is measured in thumbnail pitches relative to the latest
// selection. Window size and monitor DPI can change during a glide.
typedef struct {
    double offset, velocity;
    double from, slope, start, duration;
} StripMotion;

static double viewer_time(void) {
    LARGE_INTEGER now, hz;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&hz);
    return (double)now.QuadPart / hz.QuadPart;
}

static void strip_sample(StripMotion *m, double now) {
    if (m->duration <= 0) return;
    double t = fmax(0, (now - m->start) / m->duration);
    if (t >= 1) {
        *m = (StripMotion){0};
        return;
    }
    // Monotone cubic Hermite, with zero velocity at the destination.
    double u = 1 - t, b = 2 - m->slope;
    m->offset = m->from * u * u * (1 + b * t);
    m->velocity = -m->from * u * (m->slope + 3 * b * t) / m->duration;
}

static void strip_retarget(StripMotion *m, int steps, double now) {
    // Evaluate the old trajectory at the input timestamp, even between
    // timer ticks. Burst input replaces the destination, never queues tweens.
    strip_sample(m, now);
    double distance = steps - m->offset;
    if (fabs(distance) < .001) {
        *m = (StripMotion){0};
        return;
    }
    // About 160 ms for one step, 270 ms for ten. Bound long traversals
    // and start at cruising speed instead of easing in on every wheel event.
    double seconds = fmin(.34, .115 + .045 * log2(1 + fabs(distance)));
    double slope = m->velocity * seconds / distance;
    slope = slope <= 0 ? 1.4 : fmin(2.5, fmax(1.0, slope));
    *m = (StripMotion){.from = -distance, .offset = -distance, .slope = slope,
                       .velocity = distance * slope / seconds, .start = now, .duration = seconds};
}
