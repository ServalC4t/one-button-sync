# ワンボタン音ズレ修理 (one-button-sync)

[![PayPal](https://img.shields.io/badge/Donate-PayPal-00457C?style=for-the-badge&logo=paypal&logoColor=white)](https://paypal.me/ServalC4t)

2PC配信(ゲームPC → キャプチャーボード → 配信PC)の音ズレを直す、OBS Studio 用の音声フィルタです。
ゲームPCでテスト動画を流すと、映像の光と曲のずれを測り、ゲーム音の音源の「同期オフセット」を書き換えます。

## 動作確認の範囲

- OBS Studio 31.0.3 (64bit) / Windows 10 の1台だけで確認しています。
- 画面の表示は日本語のみです。
- ホットキー「音ズレを直す」は未確認です。

## 入れ方

1. [Releases](../../releases) から zip をダウンロードします。
2. OBS を終了して、`one-button-sync.dll` を次の場所に置きます(フォルダがなければ作ります)。
   `C:\ProgramData\obs-studio\plugins\one-button-sync\bin\64bit\`

## 使い方

1. ゲームPCの音が入っている音源の「フィルタ」に「ワンボタン音ズレ修理」を追加します。
2. ゲームPCで `sync_music.mp4` を大きめの画面で再生します(ループ再生がおすすめ)。
   同じ動画は [YouTube](https://youtu.be/5R_VHMgBAqU) にもあります。ただし YouTube での再生は未確認です。
3. 曲が聞こえると自動で測定し、同期オフセットを書き換えます。10〜25秒かかります。
   ズレが5ms未満なら値は変えません。「今すぐ測る」ボタンでも測れます。

## 精度の目安

上記のPCでの結果です。環境によって変わります。

- 続けて測った値は 32〜42 ms の範囲でした。録画の解析との差は 20 ms 以内です(解析側の誤差は約±20 ms)。
- 再生中にも、必要な値が 10〜20 ms ほど動くことがあります。

## 注意

- 必要な値は OBS を起動し直すと変わることがあります。配信前に一度流してください。
- 音源がミュート中の場合、測定中だけトラック6に切り替えてミュートを外し、終わったら戻します。
  トラック6を録画や配信に使っている場合は、曲が入ります。
- 測定中に OBS が異常終了すると、その切り替えが残ることがあります。
- まれに、別の音で測定が始まることがあります(雑音を使ったシミュレーションで 1200 回の判定中 2 回)。曲と光の両方が合わなければ、値は変えません。
- 任意の音楽やMVでは測れません。専用のテスト動画だけに対応しています。

## ビルド

Visual Studio 2022 (C++)、インストール済みの OBS Studio、同じバージョンの OBS のソースが必要です。

```powershell
.\build.ps1 -ObsSource <obs-studio のソース> -VcVars <vcvars64.bat>
```

## 構成

| 場所 | 内容 |
|---|---|
| `src/plugin.cpp` | OBS とのやり取り |
| `src/detect.h` | 音と映像の立ち上がりの検出と照合 |
| `src/reference.h` | テスト動画の参照データ(自動生成) |
| `tools/music.h` | テスト動画の曲と絵の定義 |
| `tools/make_video.cpp` | `sync_music.mp4` を作る |
| `tools/make_reference.cpp` | `src/reference.h` を作る |
| `tools/test_match.cpp` | 照合のシミュレーションテスト |
| `tools/analyze.cpp` | 録画ファイルのずれを解析する |

## 支援 / Support

役に立ったら、開発の支援をご検討ください。 / If you find this useful, please consider supporting the development!

[![PayPal](https://img.shields.io/badge/Donate-PayPal-00457C?style=for-the-badge&logo=paypal&logoColor=white)](https://paypal.me/ServalC4t)

## ライセンス

GPL-2.0-or-later。全文は [LICENSE](LICENSE) にあります。
テスト動画 `sync_music.mp4` の曲と映像は、このプロジェクト用に AI で作ったオリジナルです。
