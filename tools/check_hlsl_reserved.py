#!/usr/bin/env python3
"""HLSL の予約語を、シェーダの名前 (cbuffer・変数・関数など) に使っていないかを調べる。

glslang は fxc より甘く、予約語の名前を通してしまうことがある (S1 で cbuffer Pass が実機の
D3DCompile で失敗した)。fxc の無い Linux でも見つけられるよう、宣言された名前を予約語の一覧と比べる。
予約語は大文字小文字を区別しないものがあるので、小文字にして比べる。
使い方: python3 tools/check_hlsl_reserved.py plugin/deepglow2/shaders/*.hlsl
"""
import re
import sys

# https://learn.microsoft.com/windows/win32/direct3dhlsl/dx-graphics-hlsl-appendix-reserved-words
# と、エフェクト (fx) の予約語。型名として正しく使うもの (float4 など) は宣言名の検査には出てこない
RESERVED = {
    "appendstructuredbuffer", "asm", "asm_fragment", "blendstate", "bool", "break", "buffer",
    "byteaddressbuffer", "case", "cbuffer", "centroid", "class", "column_major", "compile",
    "compile_fragment", "compileshader", "const", "continue", "computeshader", "consumestructuredbuffer",
    "default", "depthstencilstate", "depthstencilview", "discard", "do", "double", "domainshader", "dword",
    "else", "export", "extern", "false", "float", "for", "fxgroup", "geometryshader", "groupshared", "half",
    "hullshader", "if", "in", "inline", "inout", "inputpatch", "int", "interface", "line", "lineadj",
    "linear", "linestream", "matrix", "min16float", "min10float", "min16int", "min12int", "min16uint",
    "namespace", "nointerpolation", "noperspective", "null", "out", "outputpatch", "packoffset", "pass",
    "pixelfragment", "pixelshader", "point", "pointstream", "precise", "rasterizerstate",
    "rendertargetview", "return", "register", "row_major", "rwbuffer", "rwbyteaddressbuffer",
    "rwstructuredbuffer", "rwtexture1d", "rwtexture1darray", "rwtexture2d", "rwtexture2darray",
    "rwtexture3d", "sample", "sampler", "samplerstate", "samplercomparisonstate", "shared", "snorm",
    "stateblock", "stateblock_state", "static", "string", "struct", "switch", "structuredbuffer", "tbuffer",
    "technique", "technique10", "technique11", "texture", "texture1d", "texture1darray", "texture2d",
    "texture2darray", "texture2dms", "texture2dmsarray", "texture3d", "texturecube", "texturecubearray",
    "true", "typedef", "triangle", "triangleadj", "trianglestream", "uint", "uniform", "unorm", "unsigned",
    "vector", "vertexfragment", "vertexshader", "void", "volatile", "while",
    # 予約されていて使えない語
    "auto", "catch", "char", "const_cast", "delete", "dynamic_cast", "enum", "explicit", "friend", "goto",
    "long", "mutable", "new", "operator", "private", "protected", "public", "reinterpret_cast", "short",
    "signed", "sizeof", "static_cast", "template", "this", "throw", "try", "typename", "union", "using",
    "virtual",
}

TYPE_WORDS = r"(?:float|int|uint|bool|half|double|min16float|min16int|min16uint)(?:[1-4](?:x[1-4])?)?"
DECL = [
    re.compile(r"\b(?:cbuffer|tbuffer|struct)\s+([A-Za-z_]\w*)"),
    re.compile(r"\b(?:Texture\w*|RWTexture\w*|SamplerState|SamplerComparisonState|\w*Buffer)(?:<[^>]*>)?\s+([A-Za-z_]\w*)"),
    re.compile(r"\b" + TYPE_WORDS + r"\s+([A-Za-z_]\w*)\s*[;,=\[\(:)]"),
    re.compile(r"\bvoid\s+([A-Za-z_]\w*)\s*\("),
]


def strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", " ", text)


def main(paths: list[str]) -> int:
    bad = 0
    for path in paths:
        with open(path, encoding="utf-8") as f:
            lines = strip_comments(f.read()).splitlines()
        for no, line in enumerate(lines, 1):
            for pat in DECL:
                for m in pat.finditer(line):
                    name = m.group(1)
                    if name.lower() in RESERVED:
                        print(f"{path}:{no}: 予約語 '{name}' を名前に使っている")
                        bad += 1
    if bad == 0:
        print(f"OK: {len(paths)} ファイル、予約語の名前なし")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
