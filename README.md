# img2bc7_dds

各種画像から BC7 圧縮の `.dds` ファイルを生成するコマンドラインツールです。
BC7 のエンコードには、Binomial LLC の Basis Universal に含まれる
**bc7f**（解析的・予測ベースのリアルタイム BC7 エンコーダ）を使用します。

## 対応入力フォーマット

入力形式は拡張子ではなく **ファイルの中身**（マジックバイト）で自動判別されます。

PNG / JPEG / BMP / TGA / GIF / HDR / PIC / PNM (PPM・PGM)

## ディレクトリ構成

```
bc7f_dds/
├─ img2bc7_dds.sln           Visual Studio ソリューション
├─ img2bc7_dds.vcxproj       VS プロジェクト（x64 Debug/Release）
├─ img2bc7_dds.vcxproj.filters
├─ CMakeLists.txt            CMake を使う場合のビルド定義
├─ src/
│  └─ img2bc7_dds.cpp        本体（PNG 読み込み + bc7f 呼び出し + DDS 出力）
├─ third_party/
│  ├─ basis_universal/       Basis Universal トランスコーダ（bc7f を含む。配布物には同梱しません）
│  └─ stb/stb_image.h        画像読み込み（public domain）
├─ LICENSE                   本プロジェクトのライセンス（MIT）
├─ LICENSE-APACHE-2.0.txt    Basis Universal のライセンス本文（Apache-2.0）
├─ NOTICE                    Basis Universal / stb_image の帰属告知
└─ README.md
```

## ビルド方法

### Visual Studio 2026（推奨）

実行ファイルは `build\x64\Release\img2bc7_dds.exe` に出力されます。

### CMake（任意）

```bat
cmake -S . -B build
cmake --build build --config Release
```

## 使い方

```
img2bc7_dds <input> [output.dds] [options]
```

入力にはPNG/JPEG/BMP/TGAなど対応形式の画像ファイルを指定します。
出力ファイル名を省略すると、入力名の拡張子を `.dds` に置き換えたものになります。

### オプション

| オプション      | 説明                                                             |
|-----------------|------------------------------------------------------------------|
| `-srgb`         | DDS を `BC7_UNORM_SRGB` としてタグ付け（既定は `BC7_UNORM`）。    |
| `-quality N`    | `0`=最速 `1`=高速 `2`=既定 `3`=部分解析（高品質・低速）。既定は `2`。 |
| `-mips`         | ミップマップ全段（ボックスフィルタ）を生成。                     |
| `-noalpha`      | RGB のみのパスを強制（アルファは 255 に固定）。                  |
| `-keepalpha`    | 全ピクセルが不透明でも RGBA パスを強制。                         |

`-noalpha` と `-keepalpha` は同時に指定できません。

### アルファチャンネルの自動判別（既定）

オプションを指定しない場合、入力画像のアルファの扱いは自動で決まります。

1. **ソース画像のチャンネル数を確認** — 元画像が4チャンネル未満なら
   アルファチャンネルそのものが無いので、高画質な **RGB パス** を使用
   （JPEG、24bit BMP、グレースケールなどがここに該当）。
2. **4チャンネルなら実ピクセルを走査** — 全テクセルのアルファが 255
   （完全不透明）なら、アルファに記録すべき情報が無いため **RGB パス**。
3. **4チャンネルかつ透明ピクセルあり** — このときだけ **RGBA パス**。

判定根拠は実行時に `Alpha :` 行へ表示されます。例:

```
Alpha : RGB path (source has no alpha channel)
Alpha : RGB path (alpha channel is fully opaque)
Alpha : RGBA path (non-opaque pixels present)
```

RGB パスの方が同じビット予算を色情報に集中できるため、不要なアルファを
持つ画像を自動的に RGB パスへ振り分けることで画質が向上します。
自動判別を上書きしたい場合は `-noalpha` / `-keepalpha` を使います。

### 例

```bat
:: 基本（BC7_UNORM、ミップなし、品質=既定）
img2bc7_dds texture.png

:: sRGB カラーマップ + ミップマップ
img2bc7_dds albedo.png albedo.dds -srgb -mips

:: 画質検証用に最高品質で出力
img2bc7_dds source.png source_bc7.dds -quality 3
```

## quality レベルと bc7f フラグの対応

`src/img2bc7_dds.cpp` の `quality` は、以下の bc7f フラグセットに対応します
（詳細は `third_party/basisu_transcoder_internal.h` の `namespace basist::bc7f`）。

| quality | bc7f フラグ                              | 概要                                   |
|---------|------------------------------------------|----------------------------------------|
| 0       | `cPackBC7FlagDefaultFastest`             | mode 6 中心。最速だがアルファに弱い。   |
| 1       | `cPackBC7FlagDefaultFast`                | 2サブセット + dual-plane。高速。        |
| 2       | `cPackBC7FlagDefault`                    | 全モード活用の純解析モード（既定）。    |
| 3       | `cPackBC7FlagDefaultPartiallyAnalytical` | 複雑ブロックで実 SSE も計算。高品質。   |

## 注意点

- **対応形式**: 出力は 2D テクスチャ、BC7、配列サイズ 1 の DDS（DX10 ヘッダ）
  のみです。キューブマップや 3D テクスチャには対応していません。
- **4の倍数でないサイズ**: 端のブロックはエッジ texel を複製して 4x4 に
  パディングします（DDS 仕様どおり、幅・高さはそのまま記録）。
- **bc7f は内部 API**: Basis Universal 側で `bc7f` は現状「内部 API」扱いで、
  将来シグネチャが変わる可能性があります。`third_party/` のソースを
  更新した際はビルドを確認してください。
- **KTX2/Zstd**: bc7f エンコードには不要なため、`BASISD_SUPPORT_KTX2=0` /
  `BASISD_SUPPORT_KTX2_ZSTD=0` を定義して外部 zstd 依存を切っています
  （`.vcxproj` と `CMakeLists.txt` の両方で設定済み）。
