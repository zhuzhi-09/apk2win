// Sound: what Android's audio HAL plays through ALSA (/dev/snd/pcmC0D0p, by way of tinyalsa) goes into a ring in the
// shared memory, and the process with the window plays it on Windows (sound_thread). Without a sound card, or without
// that process, it passes at the speed at which it would be heard: players go by it. There is no microphone.
static const char SOUND_OUT[] = "/dev/snd/pcmC0D0p";
struct SoundFile { u32 rate = 48000, channels = 2, period = 1024, periods = 4; int state = 0; bool control = false; }; // SNDRV_PCM_STATE_

static std::shared_ptr<SoundFile> sound_open(const std::string& gp) {
    if (gp != SOUND_OUT && gp != "/dev/snd/controlC0") return nullptr;
    auto f = std::make_shared<SoundFile>();
    f->control = gp != SOUND_OUT;
    return f;
}
static i64 sound_clock(i64* last, u32 rate) { // frames since the last time
    i64 now = now_us(), n = *last ? (now - *last) * rate / 1000000 : 0;
    if (!*last || n) *last = *last ? *last + n * 1000000 / rate : now;
    return n;
}

static long long sound_ioctl(Ctx* c, SoundFile& f, bool nonblock, u32 op, u64 arg) {
    SoundRing& r = g_sh->sound;
    const u32 buffer = f.period * f.periods;
    auto times = [](u64 at) { // struct timespec, monotonic
        i64 us = now_us();
        ((i64*)at)[0] = us / 1000000; ((i64*)at)[1] = us % 1000000 * 1000;
    };
    if (f.control) switch (op) { // the card's mixer, with nothing to set: Android does the volume itself
    case 0x80045500: *(u32*)arg = 0x20008; return 0; // PVERSION: 2.0.8
    case 0x81785501: // CARD_INFO: card, id[16], driver[16], name[32], longname[80], reserved[16], mixername[80], components[128]
        memset((void*)arg, 0, 376);
        strcpy((char*)arg + 8, "x86dbt"); strcpy((char*)arg + 24, "x86dbt"); strcpy((char*)arg + 40, "Windows"); strcpy((char*)arg + 72, "the sound of Windows"); strcpy((char*)arg + 168, "Windows");
        return 0;
    case 0xC0505510: ((u32*)arg)[2] = ((u32*)arg)[3] = 0; return 0; // ELEM_LIST: none
    case 0xC0045516: return 0;                                      // SUBSCRIBE_EVENTS
    default: return -25;
    }
    switch (op) {
    case 0x80044100: *(u32*)arg = 0x2000D; return 0; // PVERSION: 2.0.13
    case 0x81204101: { // INFO: device, subdevice, stream, card; id[64], name[80], subname[32]
        memset((void*)arg, 0, 288);
        strcpy((char*)arg + 16, "x86dbt");
        strcpy((char*)arg + 80, "Windows");
        *(u32*)(arg + 200) = 1; *(u32*)(arg + 204) = 1; // subdevices, free ones
        return 0;
    }
    case 0x40044102: case 0x40044103: return 0; // TSTAMP, TTSTAMP
    case 0xC2604110: case 0xC2604111: { // HW_REFINE, HW_PARAMS: masks for access, format, subformat; then intervals from parameter 8 on
        u32* mask = (u32*)(arg + 4);
        struct Interval { u32 min, max, flags; }* i = (Interval*)(arg + 260);
        enum { SAMPLE_BITS, FRAME_BITS, CHANNELS, RATE, PERIOD_TIME, PERIOD_SIZE, PERIOD_BYTES, PERIODS, BUFFER_TIME, BUFFER_SIZE, BUFFER_BYTES };
        mask[0] &= 1u << 3;      // RW_INTERLEAVED
        mask[8] &= 1u << 2;      // S16_LE
        mask[16] &= 1;           // standard
        if (!mask[0] || !mask[8]) return -22;
        auto within = [&](int k, u32 lo, u32 hi) { i[k].min = std::max(i[k].min, lo); i[k].max = std::min(i[k].max, hi); return i[k].min <= i[k].max; };
        if (!within(SAMPLE_BITS, 16, 16) || !within(CHANNELS, 1, 2) || !within(RATE, 8000, 192000) || !within(PERIOD_SIZE, 32, 16384) || !within(PERIODS, 2, 64)) return -22;
        if (op == 0xC2604111) {
            f.channels = i[CHANNELS].min; f.rate = i[RATE].min; f.period = i[PERIOD_SIZE].min; f.periods = i[PERIODS].min;
            while (f.period * f.periods * f.channels * 2 > sizeof r.data / 2 && f.periods > 2) f.periods--;
            auto is = [&](int k, u32 v) { i[k] = {v, v, 4}; }; // a whole number
            u32 frame = f.channels * 2, all = f.period * f.periods;
            is(CHANNELS, f.channels); is(RATE, f.rate); is(PERIOD_SIZE, f.period); is(PERIODS, f.periods); is(SAMPLE_BITS, 16);
            is(FRAME_BITS, frame * 8); is(PERIOD_BYTES, f.period * frame); is(BUFFER_SIZE, all); is(BUFFER_BYTES, all * frame);
            is(PERIOD_TIME, (u32)((u64)f.period * 1000000 / f.rate)); is(BUFFER_TIME, (u32)((u64)all * 1000000 / f.rate));
            r.run = 0;
            r.rate = f.rate; r.channels = f.channels;
            r.written = r.played = 0;
            InterlockedIncrement(&r.format);
            f.state = 1;
            if (getenv("X86DBT_MISSING")) fprintf(stderr, "[dbt] sound: %u Hz, %u channels, %u periods of %u frames\n", f.rate, f.channels, f.periods, f.period);
        }
        *(u32*)(arg + 516) = 16; // msbits
        return 0;
    }
    case 0x4112: f.state = 0; r.run = 0; return 0; // HW_FREE
    case 0xC0884113: return 0;                     // SW_PARAMS
    case 0x4140: r.run = 0; r.played = r.written; f.state = 2; return 0; // PREPARE
    case 0x4142: r.run = 1; f.state = 3; return 0;                       // START
    case 0x4143: r.run = 0; r.played = r.written; f.state = 1; return 0; // DROP
    case 0x40044145: r.run = arg ? 0 : 1; f.state = arg ? 6 : 3; return 0; // PAUSE
    case 0x4144: // DRAIN
        while (r.run && r.played < r.written && !interrupted(c)) { HANDLE hs[2] = {c->wake_ev, nullptr}; wait_us(hs, 1, 3000); if (GetTickCount64() - r.alive > 500) break; }
        r.run = 0; f.state = 1;
        return 0;
    case 0x4122: return 0;                                                // HWSYNC
    case 0x80084121: *(i64*)arg = r.written - r.played; return 0;         // DELAY
    case 0x80984120: { // STATUS: state; trigger and current time; appl_ptr, hw_ptr, delay, avail, avail_max
        memset((void*)arg, 0, 152);
        *(i32*)arg = f.state;
        times(arg + 24);
        ((i64*)arg)[5] = r.written; ((i64*)arg)[6] = r.played; ((i64*)arg)[7] = r.written - r.played; ((i64*)arg)[8] = ((i64*)arg)[9] = buffer - (r.written - r.played);
        return 0;
    }
    case 0xC0884123: { // SYNC_PTR: flags; status {state, hw_ptr, time}; control {appl_ptr, avail_min}
        u32 flags = *(u32*)arg;
        *(i32*)(arg + 8) = f.state;
        *(i64*)(arg + 16) = r.played;
        times(arg + 24);
        if (flags & 2) *(i64*)(arg + 72) = r.written;
        if (flags & 4) *(i64*)(arg + 80) = 1;
        return 0;
    }
    case 0x40184150: { // WRITEI_FRAMES {result, buffer, frames}
        i64* x = (i64*)arg;
        const u8* from = (const u8*)x[1];
        i64 left = x[2], frame = f.channels * 2, size = sizeof r.data, clock = 0;
        x[0] = 0;
        if (f.state < 1) return -77; // EBADFD
        while (left > 0) {
            i64 room = buffer - (r.written - r.played);
            if (room <= 0) {
                if (nonblock) { if (!x[0]) return -11; break; }
                if (interrupted(c)) { if (!x[0]) return -4; break; }
                if (GetTickCount64() - r.alive > 500) r.played = std::min<i64>((i64)r.written, r.played + sound_clock(&clock, f.rate)); // nobody plays it
                HANDLE hs[2] = {c->wake_ev, nullptr};
                wait_us(hs, 1, 2000);
                continue;
            }
            i64 n = std::min<i64>(room, left), at = r.written * frame % size, first = std::min<i64>(n * frame, size - at);
            memcpy(r.data + at, from, (size_t)first);
            memcpy(r.data, from + first, (size_t)(n * frame - first));
            InterlockedExchangeAdd64(&r.written, n);
            from += n * frame; left -= n; x[0] += n;
            r.run = 1;
            f.state = 3;
        }
        return 0;
    }
    }
    return -25;
}

// ---- The other end, in the process with the window ----
static DWORD WINAPI sound_thread(LPVOID silent) { // `silent`: for tests, only the time passes
    SoundRing& r = g_sh->sound;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator* devices = nullptr;
    if (!silent) CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&devices);
    IAudioClient* client = nullptr;
    IAudioRenderClient* render = nullptr;
    UINT32 room = 0;
    LONG format = 0;
    i64 clock = 0;
    ULONGLONG again = 0;
    bool playing = false;
    const bool tell = getenv("X86DBT_MISSING") != nullptr;
    UINT32 gaps = 0, least = ~0u, lowest = ~0u; // queued frames, in the last second
    ULONGLONG began = 0, looked = 0;
    bool late = false; // too much is queued
    ULONGLONG told = 0;
    i64 came = 0, since = now_us(), queued0 = 0, slow = 0, before = now_us(); // of the last second
    auto close = [&] { if (client && playing) client->Stop(); if (render) render->Release(); if (client) client->Release(); render = nullptr; client = nullptr; playing = false; };
    HANDLE never = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    for (;; ) {
        r.alive = GetTickCount64();
        slow = std::max<i64>(slow, now_us() - before);
        before = now_us();
        if (r.format != format || (r.run && !client && GetTickCount64() > again)) { // another format; or another try, there may be a device now
            format = r.format;
            again = GetTickCount64() + 3000;
            close();
            IMMDevice* d = nullptr;
            WAVEFORMATEX w{WAVE_FORMAT_PCM, (WORD)r.channels, r.rate, r.rate * r.channels * 2, (WORD)(r.channels * 2), 16, 0};
            if (r.rate && devices && SUCCEEDED(devices->GetDefaultAudioEndpoint(eRender, eConsole, &d)) && SUCCEEDED(d->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&client)) &&
                SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0x80000000 /* AUTOCONVERTPCM */ | 0x08000000 /* SRC_DEFAULT_QUALITY */, 4000000 /* 400 ms */, 0, &w, nullptr)) &&
                SUCCEEDED(client->GetBufferSize(&room)) && SUCCEEDED(client->GetService(__uuidof(IAudioRenderClient), (void**)&render))) {}
            else close();
            if (d) d->Release();
        }
        i64 ready = r.run ? r.written - r.played : 0;
        if (ready < 0) { r.played = r.written; ready = 0; } // it was started anew this moment
        if (client) {
            clock = 0;
            UINT32 queued = 0;
            if (FAILED(client->GetCurrentPadding(&queued))) { close(); continue; } // the device is gone
            u32 frame = r.channels * 2;
            BYTE* to;
            if (ready > 0 && !queued) { // at the start, or it ran dry: silence first, or each delay on the other side would be heard
                // A device may take up to 200 ms more than it plays when it begins; what turns out to be too much goes again, below.
                u32 pad = std::min(room * 3 / 4, r.rate * (playing ? 8 : 25) / 100);
                if (SUCCEEDED(render->GetBuffer(pad, &to))) { render->ReleaseBuffer(pad, AUDCLNT_BUFFERFLAGS_SILENT); queued = pad; came += pad; if (playing) gaps++; }
            }
            u32 n = (u32)std::min<i64>(ready, room - queued);
            if (n && SUCCEEDED(render->GetBuffer(n, &to))) {
                u64 size = sizeof r.data, at = (u64)r.played * frame % size, first = std::min<u64>((u64)n * frame, size - at);
                memcpy(to, r.data + at, (size_t)first);
                memcpy(to + first, r.data, (size_t)((u64)n * frame - first));
                render->ReleaseBuffer(n, 0);
                bool skip = late && n >= 200 && ready > n; // one frame in 200 or more is not heard to be missing
                InterlockedExchangeAdd64(&r.played, n + skip);
                came += n;
            }
            if (playing && r.run) {
                least = std::min(least, queued);
                if (GetTickCount64() - looked > 1000) { late = GetTickCount64() - began > 3000 && lowest > r.rate / 10; lowest = ~0u; looked = GetTickCount64(); } // the sound must not come after the picture
                lowest = std::min(lowest, queued);
                if (tell && GetTickCount64() - told > 1000) { { i64 t = now_us(); fprintf(stderr, "[dbt] sound: %u gaps, at least %u of %u frames queued, %lld in the ring; came %.0f, went %.0f frames/s, loops of up to %lld us\n", gaps, least, room, (long long)ready, came * 1e6 / (t - since), (came + queued0 - queued) * 1e6 / (t - since), slow); since = t; came = 0; queued0 = queued; slow = 0; } told = GetTickCount64(); gaps = 0; least = ~0u; }
            }
            if (!playing && (n || queued)) { playing = SUCCEEDED(client->Start()); began = GetTickCount64(); }
        } else if (ready > 0) InterlockedExchangeAdd64(&r.played, std::min<i64>(ready, sound_clock(&clock, r.rate)));
        else clock = 0;
        HANDLE hs[2] = {never, nullptr};
        wait_us(hs, 1, r.run ? 5000 : 20000);
    }
}
