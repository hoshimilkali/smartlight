# VB6816D の書き替え (ダイソー「ボイスコントロールライト」)

ダイソーの「ボイスコントロールライト」(マイコンは WANSON VB6816D) に、改造したファームウェアを書くための道具とチュートリアルです。

- 初回は Raspberry Pi の GPIO から ISP (In-System Programming) で書きます (vbisp)
- 書いたあとは、PC の USB から読み書きできます (jlmon、Windows 11)
- 追加の言葉 (「フェードイン」「フェードアウト」「点滅して」「明るくして」「暗くして」「リセットして」「キーボード有効」「キーボード無効」、日本語のみ) に反応し、USB の HID (Human Interface Device) キーボードとしても動きます

**この改造は自己責任で行ってください。** 本製品が動かなくなっても、作者は責任を負いません。
作者は株式会社大創産業、WANSON、Jieli とは関係がありません。

## チュートリアル

**まず [簡略版の第 1 部](docs/quick-1-firstwrite.md) を読んでください。** 各文書から、ほかの文書へリンクしています。

| 部 | 簡略版 | 詳しい版 (説明、表示の例、困ったときの表) |
|---|---|---|
| 第 1 部: Raspberry Pi で初回の書き込み | [docs/quick-1-firstwrite.md](docs/quick-1-firstwrite.md) | [docs/guide-1-firstwrite.md](docs/guide-1-firstwrite.md) |
| 第 2 部: PC の USB で読み書き (jlmon) | [docs/quick-2-jlmon.md](docs/quick-2-jlmon.md) | [docs/guide-2-jlmon.md](docs/guide-2-jlmon.md) |

## ファイル

| ファイル | 使う場所 | 内容 |
|---|---|---|
| pi/、User/jlisp.c、User/jlisp.h | Raspberry Pi | 初回の書き込みの道具 vbisp のソース。Raspberry Pi の上で make する |
| vbisp-arm64、vbisp-armhf | Raspberry Pi | vbisp のビルド済みのもの (64 ビットの OS 用と 32 ビットの OS 用、静的リンク)。make できないときに使う |
| fw2.jlp | Raspberry Pi と PC | 差分のファイル (購入時と改造後のファームウェアの差分) |
| jlmon.exe | Windows 11 の PC | USB で読み書きする道具 (ビルド済み) |
| tools/jlmon/ | | jlmon のソース (pi/patch.c、pi/sha256.c も使う) |
| docs/ | | チュートリアルと画像 |

**このリポジトリには、購入時のファームウェアは含まれていません。** 含まれるのは、自作のコード (ソース、ビルド済みの道具)、
fw2.jlp の中の自作のプログラム (常駐のモニタ、ローダなど)、新しい言葉のデータ、変えるバイトの値と、それらを当てる位置の情報だけです。
vbisp と jlmon は、利用者が自分の個体から読み出した購入時のファームウェアに、この差分を当てて書きます。
fw2.jlp の中のプログラム (常駐のモニタ、ローダ、言葉の処理、HID キーボードなど) のソースは公開していません。

## vbisp のビルド

Raspberry Pi 4 以前と Raspberry Pi OS で (Raspberry Pi 5 では動きません):

```sh
$ cd pi
$ make
```

GPIO の無い PC で差分の処理 (info、apply) だけを試すときは `make HAL=none` です。

## jlmon のビルド

Windows の gcc (MinGW-w64。作者は Strawberry Perl に付属のもので確かめた) で:

```powershell
PS> cd tools\jlmon
PS> gcc -O2 -Wall -o jlmon.exe jlmon.c mon.c serial.c fileio.c ..\..\pi\patch.c ..\..\pi\sha256.c -lsetupapi
```

## 注意

- **USB の VID/PID はテスト用です。** 常駐のモニタ (USB の仮想 COM ポート) は 1209:0002、HID キーボードは 1209:0001 を使います。
  これは pid.codes の「Test PID」で、ほかの機器と同じ番号になることがあります。テストの環境の外では使わないでください
  (https://pid.codes/1209/0001/ 、https://pid.codes/1209/0002/)
- 電源を入れると、常駐のモニタが先に動き、PC の USB につないだときは約 3 秒、PC からの接続を待ちます。そのあいだは音声を受け付けません
- 購入時のファームウェアの控え (backup.bin) は、書き込みのあとでは作り直せません。必ず PC などにも残してください。backup.bin で購入時の状態に戻す方法は [簡略版の第 2 部の 3.3 節](docs/quick-2-jlmon.md#33-購入時の状態に戻す-jlmon-の-flash-と-vbisp-の-restore) と [詳しい版の第 2 部の 2.7 節](docs/guide-2-jlmon.md#27-購入時の状態に戻す-jlmon-の-flash-と-vbisp-の-restore) (PC の jlmon と Raspberry Pi の vbisp の両方を使う)
- ソースのコメントには、公開していない設計の文書 (docs/pi-firstwrite.md、docs/loader-protocol.md、docs/progress.md、CLAUDE.md など) の名前が出てきます

## 確認の状況

作者は Raspberry Pi 3 Model B と Raspberry Pi 3 Model A+ で、ソースから make した vbisp を試しました。
Raspberry Pi の 2 番ピン (+5V) からの給電と、USB-A メスの変換基板を通す配線も試しました。

- **Raspberry Pi と本製品の間の線は短くしてください。** 変換基板を通すと線が長くなり、Raspberry Pi と本製品が通信できなくなったことがあります

次の点は未確認です。

- 変換基板を使わずに、本製品のピンへ直接つなぐ配線
- ビルド済みの vbisp-arm64 と vbisp-armhf での check と write (vbisp-armhf は 32 ビットの OS での動作も)

## 参考にした資料

- https://kagaimiq.github.io/jielie/ (Jieli の ISP、Flash の形式)
- https://github.com/kagaimiq/jl-uboot-tool
- https://github.com/kagaimiq/jl-misctools (MIT)

## ライセンス

ソースは MIT ライセンスです ([LICENSE](LICENSE))。
