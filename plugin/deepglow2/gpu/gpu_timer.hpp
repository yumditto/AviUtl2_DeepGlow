#pragma once
// GPU の時間計測 (待たない方式)。
// 計測結果は数フレーム後に GPU から届くので、クエリを 4 フレーム分ぐるぐる使い、届いたものだけを集計する。
// 1 フレームの中で mark() を打った区間ごとの時間を、report() で平均にして返す
#include <array>
#include <string>
#include <vector>

#include "d3d_common.hpp"

namespace deepglow::win {

class GpuTimer {
public:
    static constexpr int kMaxMarks = 12;
    static constexpr int kSlots = 4;

    void reset(ID3D11Device* device);
    void begin_frame(ID3D11DeviceContext* ctx);
    void mark(ID3D11DeviceContext* ctx, const wchar_t* label);  // label は文字列リテラル (保持するため)
    void end_frame(ID3D11DeviceContext* ctx);
    // 集計したフレーム数が every 以上なら、区間ごとの平均を文字にして集計をやり直す
    bool report(int every, std::wstring& out);

private:
    struct Slot {
        ComPtr<ID3D11Query> disjoint;
        std::array<ComPtr<ID3D11Query>, kMaxMarks + 1> stamps;
        std::array<const wchar_t*, kMaxMarks> labels{};
        int count = 0;
        bool pending = false;
    };
    void harvest(ID3D11DeviceContext* ctx);

    ComPtr<ID3D11Device> device_;
    std::array<Slot, kSlots> slots_;
    int current_ = -1;  // 計測中のスロット (-1 = このフレームは測らない)
    int next_ = 0;
    std::vector<std::pair<const wchar_t*, double>> sums_;
    double total_ = 0.0;
    int frames_ = 0;
};

}  // namespace deepglow::win
