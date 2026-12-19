# DX12_VertexColor

DirectX 12 で **頂点カラーだけ** を使って三角形を描画する、最小構成のサンプルプログラムです。
テクスチャ・ライティング・定数バッファ・深度バッファは使わず、各頂点に持たせた色をラスタライザが補間して表示します。

![赤・緑・青の頂点カラーを持つ三角形](docs/screenshot.png)

## 動作環境

- Windows 10 / 11 (64bit)
- DirectX 12 対応 GPU (無い場合は WARP ソフトウェアレンダラーに自動でフォールバック)
- Visual Studio 2026
  - ワークロード「C++ によるデスクトップ開発」
  - Windows 10/11 SDK

## ビルド方法

### Visual Studio から

1. `DX12_VertexColor.sln` を Visual Studio 2026 で開く
2. 構成 (`Debug` / `Release`) とプラットフォーム `x64` を選択
3. `F5` でビルド & 実行

### コマンドラインから

「Developer PowerShell for VS 2026」などから:

```powershell
msbuild DX12_VertexColor.sln /p:Configuration=Release /p:Platform=x64
```

実行ファイルは `bin\x64\<構成>\DX12_VertexColor.exe` に出力されます。

## 操作

| キー | 動作 |
| ---- | ---- |
| `Esc` | 終了 |

## ファイル構成

```
DX12_VertexColor.sln               ソリューションファイル
DX12_VertexColor.vcxproj           プロジェクトファイル (プラットフォームツールセット v145)
DX12_VertexColor.vcxproj.filters
src/
  main.cpp                         ウィンドウ作成・DirectX 12 初期化・描画ループ
  VertexShader.hlsl                頂点シェーダー (位置と色をそのまま出力)
  PixelShader.hlsl                 ピクセルシェーダー (補間された色を出力)
```

## 仕組み

### 頂点データ

頂点は「位置 (float3)」と「色 (float4)」だけを持ちます。

```cpp
struct Vertex
{
    float position[3];
    float color[4];
};
```

三角形の 3 頂点にそれぞれ赤・緑・青を設定しています。座標はクリップ空間 (-1〜1) で直接指定しているため、
ワールド・ビュー・プロジェクション行列は使いません。

### シェーダー

- **頂点シェーダー**: 入力の位置を `SV_POSITION` に、色を `COLOR` にそのまま渡すだけ
- **ピクセルシェーダー**: ラスタライザで補間された `COLOR` をそのまま出力

シェーダーはビルド時に FXC (Shader Model 5.0) でコンパイルされ、バイトコードがヘッダーファイル
(`obj\x64\<構成>\VertexShader.h` / `PixelShader.h`) として生成されます。`main.cpp` はそれを `#include` するため、
実行時に `.hlsl` や `.cso` ファイルを読み込む必要はありません。

### DirectX 12 の処理の流れ

1. DXGI ファクトリ作成・アダプタ選択・`ID3D12Device` 作成
2. コマンドキュー・スワップチェーン (ダブルバッファ, FLIP_DISCARD) 作成
3. RTV ディスクリプタヒープとレンダーターゲットビュー作成
4. パラメータ無しのルートシグネチャ作成
5. 入力レイアウト (`POSITION` + `COLOR`) を指定してパイプラインステートオブジェクト (PSO) 作成
6. 頂点バッファ作成 (UPLOAD ヒープに直接書き込み)
7. フェンスによるフレーム同期
8. 毎フレーム: リソースバリア → クリア → 三角形描画 → リソースバリア → Present

Debug ビルドでは D3D12 デバッグレイヤーを有効にします
(Windows の「オプション機能」で「グラフィックス ツール」をインストールしている場合)。
