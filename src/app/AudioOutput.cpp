#include "AudioOutput.h"

#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace {
constexpr int kBuffers = 6;
constexpr int kFrames = 960;   // 20 ms each at 48 kHz
}

bool AudioOutput::start(int channels, int rate, Pull pull) {
    stop();
    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = WORD(channels);
    format.nSamplesPerSec = DWORD(rate);
    format.wBitsPerSample = 16;
    format.nBlockAlign = WORD(channels * 2);
    format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
    m_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HWAVEOUT device = nullptr;
    if (waveOutOpen(&device, WAVE_MAPPER, &format, DWORD_PTR(m_event), 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        CloseHandle(m_event);
        m_event = nullptr;
        return false;
    }
    m_device = device;
    m_channels = channels;
    m_rate = rate;
    m_pull = std::move(pull);
    m_stop = false;
    waveOutPause(device);
    m_thread = std::thread([this] { run(); });
    return true;
}

void AudioOutput::run() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    auto device = static_cast<HWAVEOUT>(m_device);
    std::vector<float> mix(size_t(kFrames) * m_channels);
    std::vector<std::vector<int16_t>> data(kBuffers, std::vector<int16_t>(mix.size()));
    std::vector<WAVEHDR> headers(kBuffers);
    for (int i = 0; i < kBuffers; ++i) {
        headers[i] = {};
        headers[i].lpData = reinterpret_cast<LPSTR>(data[i].data());
        headers[i].dwBufferLength = DWORD(data[i].size() * 2);
        waveOutPrepareHeader(device, &headers[i], sizeof(WAVEHDR));
        headers[i].dwFlags |= WHDR_DONE;
    }
    while (!m_stop) {
        for (int i = 0; i < kBuffers && !m_stop; ++i) {
            if (!(headers[i].dwFlags & WHDR_DONE)) continue;
            m_pull(mix.data(), kFrames);
            for (size_t k = 0; k < mix.size(); ++k) data[i][k] = int16_t(std::lround(std::clamp(mix[k], -1.f, 1.f) * 32767));
            headers[i].dwFlags &= ~DWORD(WHDR_DONE);
            waveOutWrite(device, &headers[i], sizeof(WAVEHDR));
        }
        WaitForSingleObject(m_event, 50);
    }
    waveOutReset(device);
    for (auto& h : headers) waveOutUnprepareHeader(device, &h, sizeof(WAVEHDR));
}

void AudioOutput::setPaused(bool paused) {
    if (!m_device) return;
    if (paused) waveOutPause(static_cast<HWAVEOUT>(m_device));
    else waveOutRestart(static_cast<HWAVEOUT>(m_device));
}

double AudioOutput::playedSeconds() const {
    if (!m_device) return 0;
    MMTIME t{};
    t.wType = TIME_SAMPLES;
    if (waveOutGetPosition(static_cast<HWAVEOUT>(m_device), &t, sizeof t) != MMSYSERR_NOERROR) return 0;
    if (t.wType == TIME_BYTES) return double(t.u.cb) / (m_channels * 2) / m_rate;
    return double(t.u.sample) / m_rate;
}

void AudioOutput::stop() {
    if (!m_device) return;
    m_stop = true;
    SetEvent(m_event);
    m_thread.join();
    waveOutClose(static_cast<HWAVEOUT>(m_device));
    CloseHandle(m_event);
    m_device = m_event = nullptr;
}
