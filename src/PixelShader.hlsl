// ピクセルシェーダー: ラスタライザで補間された頂点カラーを出力する

struct PSInput
{
    float4 position : SV_POSITION;
    float4 color    : COLOR;
};

float4 main(PSInput input) : SV_TARGET
{
    return input.color;
}
