// Part of Kiwi FreeDV Feeder, GPL-2.0-or-later.
#include "dsp.h"
#include <algorithm>
#include <cmath>
#include <numbers>

static double bessel0(double x) {
    double sum = 1, term = 1;
    for (int k = 1; k < 60; ++k) {
        term *= (x / (2 * k)) * (x / (2 * k));
        sum += term;
        if (term < 1e-16 * sum) break;
    }
    return sum;
}

StreamResampler::StreamResampler(double fc) : tab_((P + 1) * 2 * N) {
    const double beta = 8.0;
    for (int p = 0; p <= P; ++p) {
        double* row = &tab_[p * 2 * N];
        double sum = 0;
        for (int j = 0; j < 2 * N; ++j) {
            double u = double(p) / P - (j - N + 1);
            double a = 2 * fc * u * std::numbers::pi;
            double s = std::abs(a) < 1e-12 ? 1.0 : std::sin(a) / a;
            double r = std::clamp(u / N, -1.0, 1.0);
            row[j] = 2 * fc * s * bessel0(beta * std::sqrt(1 - r * r)) / bessel0(beta);
            sum += row[j];
        }
        for (int j = 0; j < 2 * N; ++j) row[j] /= sum;  // unity DC gain at every phase
    }
    reset();
}

void StreamResampler::reset() {
    buf_.assign(N - 1, 0.0);
    t_ = N - 1;
}

void StreamResampler::process(const float* x, size_t n, double ratio, std::vector<float>& out) {
    out.clear();
    buf_.insert(buf_.end(), x, x + n);
    const double step = 1.0 / ratio;
    const long long last = (long long)buf_.size() - 1 - N;
    for (;; t_ += step) {
        long long i = (long long)std::floor(t_);
        if (i > last) break;
        double ph = (t_ - i) * P;
        int k = (int)ph;
        double a = ph - k, y = 0;
        const double *w0 = &tab_[size_t(k) * 2 * N], *w1 = w0 + 2 * N, *b = &buf_[size_t(i - N + 1)];
        for (int j = 0; j < 2 * N; ++j) y += b[j] * (w0[j] + a * (w1[j] - w0[j]));
        out.push_back((float)y);
    }
    long long drop = std::min((long long)std::floor(t_) - N + 1, (long long)buf_.size());
    if (drop > 0) {
        buf_.erase(buf_.begin(), buf_.begin() + drop);
        t_ -= (double)drop;
    }
}

void SlowLeveler::process(std::vector<float>& x, double rate) {
    if (x.empty()) return;
    double e = 0;
    for (float v : x) e += double(v) * v;
    e /= x.size();
    power_ = power_ <= 0 ? e : power_ + std::min(1.0, x.size() / rate / 2.0) * (e - power_);
    const float g = (float)std::clamp(target_ / std::sqrt(power_ + 1e-12), 0.1, 3000.0);
    for (float& v : x) v *= g;
}

void SpeechMeter::reset() {
    now_ = avg_ = loud_ = 0;
    peak_ = 0;
    nowDb = averageDb = peakDb = -120.f;
    talking = 0;
}

void SpeechMeter::frame(const float* x, size_t n) {
    double e = 0;
    float pk = 0;
    for (size_t i = 0; i < n; ++i) {
        e += double(x[i]) * x[i];
        pk = std::max(pk, std::abs(x[i]));
    }
    e /= n;
    now_ += (e > now_ ? 0.3 : 0.05) * (e - now_);     // quick up, slower down, like a VU meter
    loud_ = std::max(e, loud_ * 0.995);               // falls 2 dB a second, to follow a quieter talker
    if (e > 1e-7 && e > loud_ * 0.01) {               // above -70 dBFS and within 20 dB of the loudest: talking
        const unsigned k = ++talking;
        peak_ = std::max(pk, peak_ * 0.997f);  // falls 2.6 dB a second, but holds through pauses
        avg_ += std::max(1.0 / k, 1.0 / 300) * (e - avg_);  // over about 3 s of talking
        averageDb = float(10 * std::log10(avg_));
        peakDb = 20 * std::log10(std::max(peak_, 1e-6f));
    }
    nowDb = float(10 * std::log10(now_ + 1e-12));
}

double DriftController::update(double fill, double dt) {
    const double lim = 150e-6,  // real clocks differ by less, and RADE V2 can only follow 250 ppm
                  kp = 400e-6 / target_, ki = 0.1e-6 / target_;  // slow enough not to hunt
    if (!started_) { avg_ = fill; started_ = true; }
    avg_ += std::min(1.0, dt / 2.0) * (fill - avg_);
    double err = target_ - avg_;
    integ_ = std::clamp(integ_ + ki * err * dt, -lim, lim);
    return 1.0 + std::clamp(kp * err + integ_, -lim, lim);
}

Pipeline::Pipeline(double outRate, int targetMs, double gainDb)
    : outRate_(outRate), target_(size_t(outRate * targetMs / 1000)), drift_(double(target_)), ring_(target_ * 4) {
    setGainDb(gainDb);
}

void Pipeline::setGainDb(double db) { gain_ = std::pow(10.0, db / 20.0); }

double Pipeline::bufferMs() {
    std::lock_guard l(m_);
    return 1000.0 * n_ / outRate_;
}

void Pipeline::feed(const float* x, size_t n, double inRate) {
    if (!n || inRate <= 0) return;
    if (std::abs(inRate - inRate_) > 1.0) {
        res_.reset();
        drift_.reset();
        inRate_ = inRate;
    }
    double corr = 1.0;
    size_t level;
    bool pre;
    { std::lock_guard l(m_); level = n_; pre = prebuffering_; }
    if (!pre) corr = drift_.update((double)level, n / inRate_);
    if (!pre && drift_.average() > 2.0 * target_ && level > target_) {
        // A burst (usually at the start) left a backlog: drop it once rather than play fast for minutes.
        std::lock_guard l(m_);
        if (n_ > target_) {
            size_t d = n_ - target_;
            r_ = (r_ + d) % ring_.size();
            n_ -= d;
        }
        drift_.reset();
        corr = 1.0;
        ++trims;
    }
    driftPpm = float((corr - 1) * 1e6);
    res_.process(x, n, outRate_ / inRate_ * corr, tmp_);
    const float g = (float)gain_.load();
    float pk = 0;
    for (float& v : tmp_) {
        v = std::clamp(v * g, -1.f, 1.f);
        pk = std::max(pk, std::abs(v));
    }
    peakDb = 20 * std::log10(std::max(pk, 1e-6f));

    std::lock_guard l(m_);
    size_t cap = ring_.size(), cnt = tmp_.size(), skip = cnt > cap ? cnt - cap : 0;
    cnt -= skip;
    if (cnt > cap - n_) {  // overflow: drop the oldest audio
        size_t d = cnt - (cap - n_);
        r_ = (r_ + d) % cap;
        n_ -= d;
        ++overflows;
    }
    for (size_t i = 0; i < cnt; ++i) ring_[(r_ + n_ + i) % cap] = tmp_[skip + i];
    n_ += cnt;
    if (n_ >= target_) prebuffering_ = false;
}

void Pipeline::pull(float* out, size_t n) {
    std::lock_guard l(m_);
    size_t take = prebuffering_ ? 0 : std::min(n, n_);
    for (size_t i = 0; i < take; ++i) out[i] = ring_[(r_ + i) % ring_.size()];
    r_ = (r_ + take) % ring_.size();
    n_ -= take;
    std::fill(out + take, out + n, 0.f);
    if (!prebuffering_ && take < n) {
        ++gaps;
        prebuffering_ = true;  // wait for the buffer to refill
    }
}
