# VB6816D の書き替え (ダイソー「ボイスコントロールライト」)

ダイソーの「ボイスコントロールライト」(マイコンは WANSON VB6816D) に、改造したファームウェアを書くための道具とチュートリアルです。

- 初回は Raspberry Pi の GPIO から ISP (In-System Programming) で書きます (vbpi)
- 書いたあとは、PC の USB から読み書きできます (vbpc、Windows 11)
- 道具の名前は 2027/01/01 に変えました (旧名: vbpi は vbisp、vbpc は jlmon)。命令とオプションは同じです。vbpc が書く前に残す控えの名前は dump\vbpc_<時刻>.bin になりました (旧名 dump\jlmon_<時刻>.bin)
- 差分のファイルは 2027/01/01 に fw2.jlp から fw4.jlp に替えました (途中の fw3.jlp は消しました)。ほかは fw2.jlp と同じです。
  - PC に差したとき、常駐のモニタが LED を 1 回点滅させて、USB がつながったことを知らせます
  - PC との接続が成り立たないとき (USB 3 の青いポートに直接差したときなど) も、約 5 秒でいつもの動作に戻ります (fw3.jlp では戻らず、消えたままになることがありました)
  - fw2.jlp か fw3.jlp を書いた個体は、Raspberry Pi で `sudo ./vbpi --backup-dir unit1 restore fw4.jlp unit1/backup.bin` で購入時の状態に戻してから、第 1 部の write を fw4.jlp で行います (backup.bin は初回の書き込みで残したもの)
- 2027/01/01 夜に fw4.jlp を作り直しました。Raspberry Pi で書くときに使うローダ (fw4.jlp の中に入っている小さなプログラム) を新しい版にしただけで、本製品に書く中身は同じです。
  Raspberry Pi での読み書きが 2-3 倍速くなり、やり直しが減ります。前の fw4.jlp で書いた個体は、書き直す必要はありません。
  `./vbpi info fw4.jlp` の最初の行が `loader 2244 bytes` なら新しいファイルです (前のファイルは `loader 2252 bytes`)
- 追加の言葉 (「フェードイン」「フェードアウト」「点滅して」「明るくして」「暗くして」「リセットして」「キーボード有効」「キーボード無効」、日本語のみ) に反応し、USB の HID (Human Interface Device) キーボードとしても動きます

**この改造は自己責任で行ってください。** 本製品が動かなくなっても、作者は責任を負いません。
作者は株式会社大創産業、WANSON、Jieli とは関係がありません。

## チュートリアル

**まず [簡略版の第 1 部](docs/quick-1-firstwrite.md) を読んでください。** 各文書から、ほかの文書へリンクしています。

| 部 | 簡略版 | 詳しい版 (説明、表示の例、困ったときの表) |
|---|---|---|
| 第 1 部: Raspberry Pi で初回の書き込み | [docs/quick-1-firstwrite.md](docs/quick-1-firstwrite.md) | [docs/guide-1-firstwrite.md](docs/guide-1-firstwrite.md) |
| 第 2 部: PC の USB で読み書き (vbpc) | [docs/quick-2-vbpc.md](docs/quick-2-vbpc.md) | [docs/guide-2-vbpc.md](docs/guide-2-vbpc.md) |

## ファイル

| ファイル | 使う場所 | 内容 |
|---|---|---|
| pi/、User/jlisp.c、User/jlisp.h | Raspberry Pi | 初回の書き込みの道具 vbpi のソース。Raspberry Pi の上で make する |
| vbpi-arm64、vbpi-armhf | Raspberry Pi | vbpi のビルド済みのもの (64 ビットの OS 用と 32 ビットの OS 用、静的リンク)。make できないときに使う |
| fw4.jlp | Raspberry Pi と PC | 差分のファイル (購入時と改造後のファームウェアの差分) |
| vbpc.exe | Windows 11 の PC | USB で読み書きする道具 (ビルド済み) |
| tools/vbpc/ | | vbpc のソース (pi/patch.c、pi/sha256.c も使う) |
| docs/ | | チュートリアルと画像 |

**このリポジトリには、購入時のファームウェアは含まれていません。** 含まれるのは、自作のコード (ソース、ビルド済みの道具)、
fw4.jlp の中の自作のプログラム (常駐のモニタ、ローダなど)、新しい言葉のデータ、変えるバイトの値と、それらを当てる位置の情報だけです。
vbpi と vbpc は、利用者が自分の個体から読み出した購入時のファームウェアに、この差分を当てて書きます。
fw4.jlp の中のプログラム (常駐のモニタ、ローダ、言葉の処理、HID キーボードなど) のソースは公開していません。

## vbpi のビルド

Raspberry Pi 4 以前と Raspberry Pi OS で (Raspberry Pi 5 では動きません):

```sh
$ cd pi
$ make
```

GPIO の無い PC で差分の処理 (info、apply) だけを試すときは `make HAL=none` です。

## vbpc のビルド

Windows の gcc (MinGW-w64。作者は Strawberry Perl に付属のもので確かめた) で:

```powershell
PS> cd tools\vbpc
PS> gcc -O2 -Wall -o vbpc.exe vbpc.c mon.c serial.c fileio.c ..\..\pi\patch.c ..\..\pi\sha256.c -lsetupapi
```

## 注意

- **USB の VID/PID はテスト用です。** 常駐のモニタ (USB の仮想 COM ポート) は 1209:0002、HID キーボードは 1209:0001 を使います。
  これは pid.codes の「Test PID」で、ほかの機器と同じ番号になることがあります。テストの環境の外では使わないでください
  (https://pid.codes/1209/0001/ 、https://pid.codes/1209/0002/)
- 電源を入れると、常駐のモニタが先に動き、PC の USB につないだときは約 3 秒、PC からの接続を待ちます。そのあいだは音声を受け付けません
- 購入時のファームウェアの控え (backup.bin) は、書き込みのあとでは作り直せません。必ず PC などにも残してください。backup.bin で購入時の状態に戻す方法は [簡略版の第 2 部の 3.3 節](docs/quick-2-vbpc.md#33-購入時の状態に戻す-vbpc-の-flash-と-vbpi-の-restore) と [詳しい版の第 2 部の 2.7 節](docs/guide-2-vbpc.md#27-購入時の状態に戻す-vbpc-の-flash-と-vbpi-の-restore) (PC の vbpc と Raspberry Pi の vbpi の両方を使う)
- ソースのコメントには、公開していない設計の文書 (docs/pi-firstwrite.md、docs/loader-protocol.md、docs/progress.md、CLAUDE.md など) の名前が出てきます

## 確認の状況

作者は Raspberry Pi 3 Model B と Raspberry Pi 3 Model A+ で、ソースから make した vbpi を試しました。
Raspberry Pi の 2 番ピン (+5V) からの給電と、USB-A メスの変換基板を通す配線も試しました。

- **Raspberry Pi と本製品の間の線は短くしてください。** 変換基板を通すと線が長くなり、Raspberry Pi と本製品が通信できなくなったことがあります

次の点は未確認です。

- 変換基板を使わずに、本製品のピンへ直接つなぐ配線
- ビルド済みの vbpi-arm64 と vbpi-armhf での check と write (vbpi-armhf は 32 ビットの OS での動作も)

## 参考にした資料

- https://kagaimiq.github.io/jielie/ (Jieli の ISP、Flash の形式)
- https://github.com/kagaimiq/jl-uboot-tool
- https://github.com/kagaimiq/jl-misctools (MIT)

## ライセンス

ソースは MIT ライセンスです ([LICENSE](LICENSE))。
