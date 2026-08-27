# mknk USB Viewer Portable

Linux Mint向けの、インストール不要・単一実行ファイル型USB接続ビューアーです。

WindowsのUSB Device Tree Viewerに近い用途を想定し、USB接続階層、VID/PID、速度、電力、Linuxドライバー、インターフェース、エンドポイント、USB記述子、udev、sysfs情報を表示します。

## すぐに使う

`release/`にビルド済みのx86_64版があります。

```bash
chmod +x release/mknk-usb-viewer-portable-1.1.0-linux-x86_64
./release/mknk-usb-viewer-portable-1.1.0-linux-x86_64
```

実行すると既定ブラウザーにローカル画面が開きます。インストール、root権限、Python、GTK、usbutilsは不要です。

## 主な機能

- USBルートハブから各ポートまでの親子関係をツリー表示
- 製品名、メーカー、シリアル、VID:PID、USBバージョン、速度を表示
- デバイスクラス、Linuxドライバー、インターフェース、エンドポイントを表示
- バスパワー／セルフパワー、最大消費電流、リモートウェイクを表示
- 内蔵パーサーによるUSB記述子解析
- `lsusb`が存在する場合は、その詳細情報も追加表示
- udevプロパティとsysfs属性を表示
- 製品名・VID:PID・ドライバーによる絞り込み
- 2.5秒ごとのホットプラグ自動検出
- JSONレポート保存、表示内容のコピー
- 参照専用。USB機器を切断・リセット・変更する操作は行わない

## ローカル通信と終了

画面表示には、実行ファイル内蔵のHTTPサーバーを使用します。

- 待受先は `127.0.0.1` のランダムポートだけです。
- 外部サーバーへ通信しません。
- 起動ごとに128ビットのランダムトークンを生成し、画面APIを保護します。
- 画面右上の「終了」でプロセスも終了します。
- ブラウザータブを閉じた場合も、通信が90秒途絶えると自動終了します。

## コマンドライン

```bash
./release/mknk-usb-viewer-portable-1.1.0-linux-x86_64 --version
./release/mknk-usb-viewer-portable-1.1.0-linux-x86_64 --json
./release/mknk-usb-viewer-portable-1.1.0-linux-x86_64 --no-browser
```

`--no-browser`ではブラウザーを自動起動せず、ローカルURLを端末へ表示します。

## ソースからビルド

ビルド時だけ、GCCとGNU binutilsが必要です。実行時には不要です。

```bash
chmod +x portable/build_portable.sh
./portable/build_portable.sh
```

生成物：

```text
dist/mknk-usb-viewer-portable-x86_64
```

ビルドスクリプトは、`portable/ui.html`をバイナリへ埋め込み、Cコードとともに静的リンクします。

## 対応環境

- x86_64版Linux Mint
- Linuxカーネル 3.2以降
- `/sys/bus/usb/devices`を提供するLinux環境
- JavaScriptが有効な一般的なデスクトップブラウザー

実行ファイルは静的リンク済みELFで、追加の共有ライブラリを要求しません。仮想マシンでは、ゲストOSへ割り当てられたUSB機器だけが表示されます。

## ディレクトリ構成

```text
portable/portable.c          USBスキャン、記述子解析、ローカルサーバー
portable/ui.html             ブラウザー画面
portable/build_portable.sh   静的ビルドスクリプト
release/                     ビルド済み実行ファイルとSHA-256
docs/ARCHITECTURE.md         構成とセキュリティ設計
```

## ライセンス

MIT License。詳細は `LICENSE` を参照してください。

