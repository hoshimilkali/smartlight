# VB6816D の書き替え (ダイソー「ボイスコントロールライト」)

ダイソーの「ボイスコントロールライト」(マイコンは WANSON VB6816D) に、改造したファームウェアを書くためのツールとチュートリアルです。

- 初回は Raspberry Pi の GPIO から ISP (In-System Programming) で書きます (vbpi)
- 書いたあとは、PC の USB から読み書きできます (vbpc、Windows 11)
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
| pi/、User/jlisp.c、User/jlisp.h | Raspberry Pi | 初回の書き込みのツール vbpi のソース。Raspberry Pi の上で make する |
| vbpi-arm64、vbpi-armhf | Raspberry Pi | vbpi のビルド済みのもの (64 ビットの OS 用と 32 ビットの OS 用、静的リンク)。make できないときに使う |
| b1_fw7.jlp | Raspberry Pi と PC | 差分ファイル (購入時と改造後のファームウェアの差分) |
| vbpc.exe | Windows 11 の PC | USB で読み書きするツール (ビルド済み) |
| tools/vbpc/ | | vbpc のソース (pi/patch.c、pi/sha256.c、pi/backup.c、pi/lang.c も使う) |
| docs/ | | チュートリアルと画像 |

**このリポジトリには、購入時のファームウェアは含まれていません。** 含まれるのは、自作のコード (ソース、ビルド済みのツール)、
b1_fw7.jlp の中の自作のプログラム (常駐のモニタ、ローダなど)、新しい言葉のデータ、変えるバイトの値と、それらを当てる位置の情報だけです。
vbpi と vbpc は、利用者が自分のターゲットから読み出した購入時のファームウェアに、この差分を当てて書きます。
b1_fw7.jlp の中のプログラム (常駐のモニタ、言葉の処理、HID キーボードなど) のソースは公開していません。
pi/loader_all.h と pi/loader_ro.h は、vbpi に組み込むローダ (ISP で本製品の RAM に送るプログラム) のバイナリです。

## vbpi のビルド

Raspberry Pi 4 以前と Raspberry Pi OS で (Raspberry Pi 5 では動きません):

```sh
$ cd pi
$ make
```

GPIO の無い PC で差分の処理 (info、apply) だけを試すときは `make HAL=none` です。
ビルド済みのものは `make CFLAGS='-O2 -Wall -Wextra -static'` で作り、strip しました。

## vbpc のビルド

Windows の gcc (MinGW-w64。作者は Strawberry Perl に付属のもので確かめた) で:

```powershell
PS> cd tools\vbpc
PS> gcc -O2 -Wall -o vbpc.exe vbpc.c mon.c serial.c fileio.c jldec.c ..\..\pi\patch.c ..\..\pi\sha256.c ..\..\pi\backup.c ..\..\pi\lang.c -lsetupapi
```

## 注意

- **USB の VID/PID はテスト用です。** 常駐のモニタ (USB の仮想 COM ポート) は 1209:0002、HID キーボードは 1209:0001 を使います。
  これは pid.codes の「Test PID」で、ほかの機器と同じ番号になることがあります。テストの環境の外では使わないでください
  (https://pid.codes/1209/0001/ 、https://pid.codes/1209/0002/)
- 電源を入れると、常駐のモニタが先に動き、PC の USB につないだときは約 3 秒、PC からの接続を待ちます。そのあいだは音声を受け付けません
- 差分ファイル (b1_fw7.jlp) は、作者が購入した本製品 (3 つ。どれも同じファームウェア) の購入時のファームウェアに合わせて作っています。製品のファームウェアのバージョンアップなどで、購入時のファームウェアがこれと違うときは、vbpi の check が `ターゲットは期待する購入時のファームウェアではありません` と `何も書き込んでいません` を出して止まります。そのときは、この差分ファイルは使えません
- 購入時のファームウェアのバックアップ (`backup/origin_<BTIF>.bin`) は、書き込みのあとでは作り直せません。必ず PC などにも残してください。購入時の状態に戻す方法は [簡略版の第 2 部の 3.3 節](docs/quick-2-vbpc.md#33-購入時の状態に戻す-clone) と [詳しい版の第 2 部の 2.7 節](docs/guide-2-vbpc.md#27-購入時の状態に戻す-clone) (PC の vbpc の clone で 1 回で戻す)
- vbpc の decrypt の出力 (デクリプトしたイメージ) をそのまま本製品に書くと起動しなくなります。書くときは `--plain` か encrypt でエンクリプトします (vbpc は `--plain` なしのデクリプト済みのイメージを断ります)
- ソースのコメントには、公開していない設計の文書 (docs/pi-firstwrite.md、docs/loader-protocol.md、docs/progress.md、CLAUDE.md など) の名前が出てきます

## 確認の状況

作者は Raspberry Pi 3 Model B と Raspberry Pi 3 Model A+ で、ソースから make した vbpi を試しました。
Raspberry Pi の 2 番ピン (+5V) からの給電と、USB-A メスの変換基板を通す配線も試しました。
2027/01/02 に、1 つのターゲットで、vbpc の clone で購入時の状態に戻し、第 1 部 (check、--dry-run write、write) と第 2 部 (status、id、read、flash、patch --dry-run) を通しました。
encrypt は、8 つのイメージで decrypt してから encrypt して元のイメージに戻ること、平文の 1 バイトの変更がエンクリプトしたデータの同じ 1 バイトだけを変えることを確かめました。
`flash --dry-run --plain` は実機で試しました (直していない平文で書き込むセクタ 0)。直した平文を実機に書いたことはありません

- **Raspberry Pi と本製品の間の線は短くしてください。** 変換基板を通すと線が長くなり、Raspberry Pi と本製品が通信できなくなったことがあります

次の点は未確認です。

- 変換基板を使わずに、本製品のピンへ直接つなぐ配線
- ビルド済みの vbpi-arm64 と vbpi-armhf での check と write (vbpi-armhf は 32 ビットの OS での動作も)
- 前のバージョンを書いたターゲットを b1_fw7.jlp にする手順の、apply から clone までの通し (作者は、別に作った同じ内容のイメージで vbpi の clone を試した)

## 更新の履歴

### 2027/01/02: 差分ファイルを b1_fw7.jlp にし、vbpi と vbpc を新しくした

- 差分ファイルを fw4.jlp から **b1_fw7.jlp** に替えました (fw4.jlp は消しました)。常駐のモニタをバージョン 7 にし、vbpc の clone (購入時の状態に 1 回で戻す) が使えるようになりました。本製品の音声と動作は fw4.jlp と同じです
- 名前の決まり: `b<B>_fw<M>.jlp` の B は購入時のファームウェアの種類 (いまは 1 だけ)、M は常駐のモニタのバージョンです。購入時のファームウェアのバージョンが違う製品が出たときは、B を変えた別の差分ファイルを用意します
- vbpi と vbpc の表示を、日本語の環境では日本語にしました (それ以外は英語)
- バックアップファイルの名前と置き場所を変えました。第 1 部の backup.bin は、`backup/origin_<BTIF>.bin` になりました (vbpi の check と write が作る)。書く前のバックアップは `backup/backup_<BTIF>_<連番>.bin` です。vbpi と vbpc で同じ決まりです。`--backup-dir` の既定は backup です
- vbpc: 読み出しを速くし (512KB で約 3 秒)、id、clone、decrypt、`--unlock`、`--yes` を足しました。register は不要になりました (`backup\origin_<BTIF>.bin` を置けば、id と patch が使う)
- vbpi: clone (全セクタを書く)、id、差分ファイル無しの read、`--yes` を足しました
- vbpc: encrypt と `--plain` を足しました。decrypt で平文にして直したファームウェアを、エンクリプトして書けます ([第 2 部の 2.10 節](docs/guide-2-vbpc.md#210-平文のファームウェアを直して書く-decryptencrypt--plain))。デクリプト済みのイメージを `--plain` なしで書こうとすると止まります
- vbpi と vbpc は、ターゲットが期待と違って止まるとき、その BTIF と、書かれている常駐のモニタのバージョンを表示します

**前のバージョン (fw2.jlp、fw3.jlp、fw4.jlp) を書いたターゲットを b1_fw7.jlp にする手順** (Raspberry Pi で行います。配線と電源の操作は [第 1 部](docs/guide-1-firstwrite.md) と同じ):

1. 新しい vbpi と b1_fw7.jlp を ~/vb6816d に置きます ([第 1 部の 1.2 節](docs/guide-1-firstwrite.md#12-raspberry-pi-にファイルを置く))
2. BTIF (Flash の 0x7EF00 からの 10 バイト。ターゲットごとに違う) を調べます。`sudo VB_LANG=ja ./vbpi id b1_fw7.jlp` の `BTIF (0x7EF00、10 バイト): ...` の 20 けたです (512KB は読まないので早く終わります)
3. 前のバージョンの初回の書き込みで作った backup.bin (購入時のファームウェア) の名前を変えます

   ```sh
   $ mkdir -p backup
   $ cp unit1/backup.bin backup/origin_0123456789abcdef0123.bin
   ```

   0123456789abcdef0123 は、手順 2 の BTIF に置き換えます
4. 購入時のファームウェアに b1_fw7.jlp を当てたイメージを作り、clone で全体に書きます

   ```sh
   $ sudo VB_LANG=ja ./vbpi apply b1_fw7.jlp backup/origin_0123456789abcdef0123.bin new_fw7.bin
   $ sudo VB_LANG=ja ./vbpi --dry-run clone new_fw7.bin
   $ sudo VB_LANG=ja ./vbpi clone new_fw7.bin
   ```

   apply で `17 セクタに差分を適用しました。新しい SHA-256 が一致` と出れば、backup.bin は購入時のファームウェアです。
   clone は `CLONE` の入力を求めます。 BTIF はターゲットの値を残します。設定の保存領域は購入時の値に戻ります
5. PC の C:\vb6816d\backup\ にも `origin_<BTIF>.bin` をコピーします ([第 2 部の 2.2 節](docs/guide-2-vbpc.md#22-pc-の準備))。前の vbpc のバックアップ (`dump\vbpc_<時刻>.bin`、dump\orig\) はそのまま残してかまいません

前のバージョンのモニタ (バージョン 6 以前) は、vbpc の clone と `--unlock` に対応していないので、この手順は Raspberry Pi で行います。

### 2027/01/01 以前

- ツールの名前を変えました (旧名: vbpi は vbisp、vbpc は jlmon)
- fw4.jlp (モニタのバージョン 6): PC に差したときに LED を 1 回点滅させ、USB 3 の青いポートに直接差して PC との接続が成り立たないときも約 5 秒でいつもの動作に戻るようにしました

## 参考にした資料

- https://kagaimiq.github.io/jielie/ (Jieli の ISP、Flash の形式)
- https://github.com/kagaimiq/jl-uboot-tool
- https://github.com/kagaimiq/jl-misctools (MIT)。tools/vbpc/jldec.c (vbpc の decrypt と encrypt) は、この手順を C に書き直したもの (元の著作権の表示と許諾の文をファイルの頭に残した)

## ライセンス

ソースは MIT ライセンスです ([LICENSE](LICENSE))。tools/vbpc/jldec.c の元になった kagaimiq/jl-misctools も MIT ライセンスです (Copyright (c) 2023 Andrey Grigoryev (kagaimiq))。
