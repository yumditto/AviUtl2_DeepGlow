#include "gpu_timer.hpp"

#include <cwchar>

namespace deepglow::win {

void GpuTimer::reset(ID3D11Device* device) {
    *this = GpuTimer{};
    device_ = device;
    if (!device) return;
    for (auto& s : slots_) {
        D3D11_QUERY_DESC qd{};
        qd.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
        device->CreateQuery(&qd, &s.disjoint);
        qd.Query = D3D11_QUERY_TIMESTAMP;
        for (auto& q : s.stamps) device->CreateQuery(&qd, &q);
    }
}

void GpuTimer::harvest(ID3D11DeviceContext* ctx) {
    for (auto& s : slots_) {
        if (!s.pending) continue;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
        if (ctx->GetData(s.disjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
        s.pending = false;
        if (dj.Disjoint || dj.Frequency == 0) continue;
        UINT64 t[kMaxMarks + 1] = {};
        bool ok = true;
        for (int i = 0; i <= s.count && ok; ++i)
            ok = ctx->GetData(s.stamps[static_cast<size_t>(i)].Get(), &t[i], sizeof(UINT64), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
        if (!ok) continue;
        const double to_ms = 1000.0 / static_cast<double>(dj.Frequency);
        for (int i = 0; i < s.count; ++i) {
            const double ms = t[i + 1] >= t[i] ? static_cast<double>(t[i + 1] - t[i]) * to_ms : 0.0;
            const wchar_t* label = s.labels[static_cast<size_t>(i)];
            bool found = false;
            for (auto& [l, sum] : sums_) {
                if (l == label) {
                    sum += ms;
                    found = true;
                    break;
                }
            }
            if (!found) sums_.emplace_back(label, ms);
        }
        total_ += t[s.count] >= t[0] ? static_cast<double>(t[s.count] - t[0]) * to_ms : 0.0;
        ++frames_;
    }
}

void GpuTimer::begin_frame(ID3D11DeviceContext* ctx) {
    if (!device_ || !ctx) return;
    if (current_ >= 0) end_frame(ctx);
    harvest(ctx);
    Slot& s = slots_[static_cast<size_t>(next_)];
    if (s.pending || !s.disjoint || !s.stamps[0]) {
        current_ = -1;  // まだ結果が届いていない → このフレームは測らない
        return;
    }
    current_ = next_;
    s.count = 0;
    ctx->Begin(s.disjoint.Get());
    ctx->End(s.stamps[0].Get());
}

void GpuTimer::mark(ID3D11DeviceContext* ctx, const wchar_t* label) {
    if (current_ < 0) return;
    Slot& s = slots_[static_cast<size_t>(current_)];
    if (s.count >= kMaxMarks) return;
    ctx->End(s.stamps[static_cast<size_t>(s.count + 1)].Get());
    s.labels[static_cast<size_t>(s.count)] = label;
    ++s.count;
}

void GpuTimer::end_frame(ID3D11DeviceContext* ctx) {
    if (current_ < 0) return;
    Slot& s = slots_[static_cast<size_t>(current_)];
    ctx->End(s.disjoint.Get());
    s.pending = true;
    current_ = -1;
    next_ = (next_ + 1) % kSlots;
}

bool GpuTimer::report(int every, std::wstring& out) {
    if (frames_ < every || frames_ == 0) return false;
    wchar_t buf[96];
    std::swprintf(buf, 96, L"合計 %.3f ms", total_ / frames_);
    out = buf;
    for (const auto& [label, sum] : sums_) {
        std::swprintf(buf, 96, L" / %ls %.3f", label, sum / frames_);
        out += buf;
    }
    std::swprintf(buf, 96, L" (%d フレームの平均)", frames_);
    out += buf;
    sums_.clear();
    total_ = 0.0;
    frames_ = 0;
    return true;
}

}  // namespace deepglow::win
