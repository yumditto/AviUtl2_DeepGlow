#pragma once
// 入力マスク (S4): 他のレイヤーの画像を、このグローの「キャンバス」(余白付きの元画像) のどこに重ねるか。
//
// マスク画像の画素 p (マスク画像の中心からの位置) は、キャンバスの
//     キャンバス中心 + offset + R(rot) S(scale) p
// に置かれる。シェーダはその逆 (キャンバスの画素 → マスク画像の uv) を使う:
//     uv = ( M (x - (キャンバス中心 + offset)) + マスク画像の中心 ) / マスク画像の大きさ,   M = S^-1 R(-rot)
// 「レイヤーの位置」で合わせるときは、マスクのオブジェクトと自分のオブジェクトの位置・拡大率・回転の差を、
// 自分のオブジェクトの画像の向き・大きさで見た値にする (relative_placement)。
#include "deepglow/plan.hpp"

namespace deepglow {

// AviUtl2 のオブジェクトの位置・拡大率・回転 (OBJECT_IMAGE_PARAM の一部。画面中心が原点、y は下向き、回転は度で時計回り)
struct ObjectPose {
    double x = 0.0, y = 0.0;
    double sx = 1.0, sy = 1.0;
    double rz = 0.0;
};

struct MaskPlacement {
    double offset_x = 0.0, offset_y = 0.0;  // キャンバス中心からのずれ (キャンバスの px)
    double scale_x = 1.0, scale_y = 1.0;
    double rot_deg = 0.0;
};

// シェーダに渡す値 (glow.hlsl の layer_uv と同じ形: m = M, c = (置く中心 x, y, マスク画像の中心 x, y), s = (1/幅, 1/高さ, -, -))
struct MaskMap {
    float m[4] = {1, 0, 0, 1};
    float c[4] = {0, 0, 0, 0};
    float s[4] = {0, 0, 0, 0};
};

MaskMap make_mask_map(Size canvas, Size mask, const MaskPlacement& p);

// マスクのオブジェクト (mask) を、自分のオブジェクト (self) の画像の座標で見た置き方。
// フィルタオブジェクトのときは self を既定値 (画面中心・等倍・回転なし) にすれば画面の座標になる
MaskPlacement relative_placement(const ObjectPose& self, const ObjectPose& mask);

// 画像ファイルの置き方 (S7: レンズダート・画像ベースグロー)
enum class ImageFit {
    Center = 0,  // 中央に等倍 (× 拡大率)
    Cover = 1,   // 縦横比を保ってキャンバス全体を覆う (はみ出た所は切れる) (× 拡大率)
};
MaskPlacement fit_placement(Size canvas, Size image, ImageFit fit, double scale);

// キャンバスの点 (px) → マスク画像の uv (テスト用。シェーダと同じ式)
void mask_uv(const MaskMap& map, double x, double y, double& u, double& v);

}  // namespace deepglow
