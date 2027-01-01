# VB6816D の書き替えのチュートリアル 第 1 部: Raspberry Pi で初回の書き込み

ダイソーの「ボイスコントロールライト」(以下、本製品。使用しているマイコンは WANSON VB6816D) に、改造したファームウェアを書くまでの手順です。この改造で USB によるファームウェアの修正が可能になり、追加の音声に反応するようになります。

| 部 | 内容 | 使う道具 | かかる時間 |
|---|---|---|---|
| 1 (この文書) | Raspberry Pi で初回の書き込みをする (購入時のファームウェアの控えも作る) | vbisp (Raspberry Pi) | 改造と配線のあと約 10 分 |
| 2 ([第 2 部](guide-2-jlmon.md)) | PC の USB から、ファームウェアの読み出しと書き込みを行う (控えの登録も行う) | jlmon (Windows 11) | 約 10 分 |

Raspberry Pi (端末、sudo、PC とのファイルのやり取り) と Windows 11 (PowerShell) の操作に慣れている人を想定しています。

追加の音声と機能は次のとおりです。

- 追加の音声: 「フェードイン」「フェードアウト」「点滅して」「明るくして」「暗くして」「リセットして」「キーボード有効」「キーボード無効」 (日本語のみに対応)。どれも「スマートライト」のあとに言います
- 「リセットして」は本製品を再起動します。PC の USB につなぎ、先に jlmon を起動しておくと、差し直さずに jlmon で接続できます ([第 2 部](guide-2-jlmon.md))
- 本製品が USB キーボードとして認識されるようになります。「キーボード有効」と言うと、音声を認識したときに文字列が入力されます ([第 2 部](guide-2-jlmon.md) の 2.1 節)

手順の要点だけを見たいときは [簡略版の第 1 部](quick-1-firstwrite.md) を読んでください。

## 0. はじめに

### 0.1 用意するもの

| 品物 | 説明 |
|---|---|
| 本製品 | 1.0 節の改造済みのもの |
| Raspberry Pi | Raspberry Pi 4 以前 (Raspberry Pi 3 Model B と Raspberry Pi 3 Model A+ で確認)。Raspberry Pi 5 では動かない。OS は Raspberry Pi OS |
| 抵抗 | 1kΩ を 2 本 |
| スイッチ | 本製品の電源 (+5V) の ON/OFF に使う |
| USB-A メスの変換基板 | 本製品の USB 端子を差し、VBUS、D-、D+、GND をピンで取り出せるもの。無ければ線を直接つないでもよい |
| ジャンパ線 | できるだけ短いもの (30cm の線では読み出しに失敗した) |
| Windows 11 の PC | [第 2 部](guide-2-jlmon.md) で使う |

| ファイル | 使用箇所 | 内容 |
|---|---|---|
| pi/、User/jlisp.c、User/jlisp.h | Raspberry Pi | 初回の書き込みの道具 vbisp のソース。Raspberry Pi の上で make して作る (1.2 節) |
| vbisp-arm64、vbisp-armhf | Raspberry Pi | vbisp のビルド済みのもの (64 ビットの OS 用と 32 ビットの OS 用)。make できないときに使う (1.2 節) |
| fw2.jlp | Raspberry Pi と PC | 差分のファイル (購入時と更新後のファームウェアの差分。購入時のファームウェアの中身は入っていない) |
| jlmon.exe | PC | USB で読み書きする道具 (ビルド済み) |

ファイルは GitHub のこのリポジトリからまとめて取れます。次のどちらかで、PC の C:\vb6816d の下に pi、User、fw2.jlp、jlmon.exe などが並ぶように置きます。

- ブラウザで取るとき: リポジトリのページの「Code」ボタンから「Download ZIP」を選び、ZIP の中のフォルダの中身を C:\vb6816d に展開します
- git で取るとき (PowerShell。`<リポジトリの URL>` は「Code」ボタンに表示される URL):

```powershell
PS C:\> git clone <リポジトリの URL> C:\vb6816d
```

### 0.2 表記

入力する部分と、画面に表示される部分を分けて書きます。

**入力** (Raspberry Pi の端末。`$` は打たない):

```sh
$ ./vbisp info fw2.jlp
```

**入力** (Windows の PowerShell。`PS C:\vb6816d>` は打たない):

```powershell
PS C:\vb6816d> .\jlmon.exe status
```

**表示** (画面に出る文字。数値は毎回、また個体ごとに違う):

```text
[INFO] connected to COM6, MON ok 45 ms after the port appeared
```

**操作** (本製品やスイッチを手で扱う作業) は、太字の「操作」で示します。

### 0.3 先に知っておくこと

- **電源を 2 か所から同時に供給しないでください。** 第 1 部では Raspberry Pi の 2 番ピン (+5V) だけ、第 2 部では PC の USB だけから供給します
- **第 1 部で作る backup.bin は、その個体の購入時のファームウェアの唯一の控えです。** 書き込みのあとでは作り直せないので、PC などにもコピーして残してください。購入時の状態に戻す方法は [1.9 節](#19-購入時の状態に戻す-restore) にあります
- **書き込みのあと、本製品は起動に時間がかかるようになります。** 電源を入れると、常駐のモニタ (PC から読み書きするための小さなプログラム) が先に動き、
  PC の USB につないだときは約 3 秒、PC からの接続を待ちます。そのあいだは音声を受け付けません
- vbisp と jlmon は、書く前に中身を確かめ、想定と違えば何も書かずに止まります。`nothing written` や `[ERROR]` が出たら、1.10 節 (vbisp) か [第 2 部](guide-2-jlmon.md) の 2.7 節 (jlmon) を読んでください
- 個体識別番号: Flash の 0x7EF00 からの 10 バイト。個体ごとに違うので、控えのファイルの名前に使います (表示の中では BTIF と書かれます)

---

## 1. Raspberry Pi で初回の書き込みをする

### 1.0 本製品の改造

本製品の USB 端子は給電専用のため、購入時はマイコンのピンと USB のデータ端子 (DP+、DP-) の間が配線されていません。
初回の書き込みと USB での通信にはこの配線が必要なので、まず配線します。

- ケースを開けて、下の写真の白い基板を取り出します。ケースが土星型の場合は、上部の半球形の樹脂がはめ込まれているだけなので、力を加えれば壊さずに開けられます
- VB6816D の 11 ピン (DP-、写真では白の線) を USB 端子の DP- に、12 ピン (DP+、写真では緑の線) を USB 端子の DP+ につなぎます
- USB 端子の +5V と GND は購入時から配線済みです
- はんだの盛り上がりのために元のようにケースに差し込めなくなるので、ケースを削ってください

![オモテ](pcb_omote.png)
![ウラ](pcb_ura.png)

### 1.1 配線

![配線図](img/pi-wiring.svg)

| Raspberry Pi (40 ピン) | USB-A メスを使うとき (USB の端子の番号) | 直接つなぐとき (VB6816D のピン) | 備考 |
|---|---|---|---|
| 2 番 (+5V) | VBUS (1 番の端子) | 3 番 (+5V) | スイッチを通す |
| 11 番 (GPIO17) | D+ (3 番の端子) | 12 番 (DP+) | 1kΩ で GPIO22 へ |
| 13 番 (GPIO27) | D- (2 番の端子) | 11 番 (DP-) | 1kΩ で GPIO22 へ |
| 14 番 (GND) | GND (4 番の端子) | 15 番 (GND) | |
| 15 番 (GPIO22) | | | 2 本の 1kΩ の、もう一方の端 |

USB-A メスを使わずに、基板の上の VB6816D のピンに直接つなぐときは、表の「直接つなぐとき」の列のピンにつなぎます (VB6816D のピン番号は、配線図の「本製品」の囲みと同じ)。

**操作**: 配線が終わったら、スイッチを切った状態で、本製品を USB-A メスに差します (直接つなぐときは、スイッチを切った状態で配線します)。

### 1.2 Raspberry Pi にファイルを置く

GitHub のこのリポジトリから、次のファイルを Raspberry Pi の ~/vb6816d (ホームディレクトリの下の vb6816d) に置きます。

| ファイル | Raspberry Pi の置き場所 |
|---|---|
| pi/ (フォルダの中のファイルすべて) | ~/vb6816d/pi/ |
| User/jlisp.c、User/jlisp.h | ~/vb6816d/User/ |
| fw2.jlp | ~/vb6816d/ |
| vbisp-arm64 か vbisp-armhf (make できないときだけ。下を参照) | ~/vb6816d/ |

pi と User は、~/vb6816d の下に同じ並びで置きます (pi の Makefile が ../User/jlisp.c を使うため)。

**入力** (Raspberry Pi の端末。本製品にはつながない):

```sh
$ cd ~/vb6816d/pi
$ make
$ cp vbisp ..
$ cd ..
$ ./vbisp info fw2.jlp
$ mkdir unit1
```

**表示** (make の結果。警告や error の行が出なければ成功):

```text
cc -O2 -Wall -Wextra -o vbisp main.c isp.c patch.c sha256.c hal_bcm.c ../User/jlisp.c
```

`make: command not found` や `cc: not found` と出たら、`sudo apt install make gcc` で入れてから make をやり直します。

make できないときは、ビルド済みのものを使います。`uname -m` の表示が `aarch64` なら vbisp-arm64、`armv7l` なら vbisp-armhf を ~/vb6816d にコピーし、次のようにします。

```sh
$ cd ~/vb6816d
$ mv vbisp-arm64 vbisp
$ chmod +x vbisp
```

vbisp-armhf のときは、mv の行の vbisp-arm64 を vbisp-armhf にします。そのあと、上の `./vbisp info fw2.jlp` と `mkdir unit1` を実行します。

**表示** (info の結果。最初の行が出れば成功):

```text
loader 2252 bytes, chipkey 7DF1, encrypted 0x1220+0x4CF30, 2 masks, 17 sectors
(続けてセクタの行が表示される)
```

unit1 は 1 個目の控えを置くディレクトリです。**個体ごとに別のディレクトリにしてください** (2 個目は unit2)。

### 1.3 本製品の電源を入れるタイミング (vbisp の全コマンドで共通)
vbisp のコマンド (check、write など) を実行すると、次の表示が出ます。表示に合わせて操作してください。

| 表示 | 操作 |
|---|---|
| `Turn the target power OFF, then press Enter:` | スイッチが切れていることを確かめて Enter を押す |
| `waiting 5 s` | 何もしない (5 秒待つ) |
| `Turn the target power ON now` | **すぐ (1 秒ほどのうちに)** スイッチを入れる |
| `chip ID 0x5F (BR25) after ... tries, another ID (0x1E) 0xA6` | 接続できた。終わるまで待つ |

### 1.4 読むだけで確かめる (check、約 75 秒)

何も書かずに、接続と読み出しを確かめます。購入時のファームウェアなら、ここで backup.bin が作られます。

**入力**:

```sh
$ sudo ./vbisp --backup-dir unit1 check fw2.jlp | tee unit1/check.log
```

実行したあとは、表示に合わせて次の順に操作します (1.3 節の表と同じ)。

1. **表示**: `Turn the target power OFF, then press Enter:` が出て止まります。
   **操作**: スイッチが切れていることを確かめて、Enter を押します
2. **表示**: `waiting 5 s` が出ます。
   **操作**: 何もせずに 5 秒待ちます (スイッチは切ったまま)
3. **表示**: `Turn the target power ON now` が出ます。
   **操作**: **すぐ (1 秒ほどのうちに)** スイッチを入れます
4. **表示**: `chip ID 0x5F (BR25) after ... tries, another ID (0x1E) 0xA6` が出ます。
   **操作**: 接続できたので、何もせずに終わるまで待ちます (約 75 秒。下の表示が出て、`$` に戻る)
5. **操作**: 終わったら、スイッチは入れたままでかまいません。次のコマンドの 1. で切ります

`no chip ID after N tries` が出たら、スイッチを入れるのが遅れています。スイッチを切り、もう一度コマンドを実行してください。

**表示** (成功。途中の行は省略):

```text
chip ID 0x5F (BR25) after 725 tries, another ID (0x1E) 0xA6
loader ver 6, JEDEC 856013, SR1 00, SR2 00
read 1: ................................ 512KB in 37724 ms
read 2: ................................ 512KB in 37718 ms
read 1 and 2 match
the target has the expected original firmware
original firmware saved to unit1/backup.bin (written, synced and read back)
reset sent; the app starts
```

| 表示 | 意味 |
|---|---|
| `original firmware saved to unit1/backup.bin` | 成功。購入時のファームウェアの控えを作った |
| `the target already has the new firmware, nothing to write` | もう書き込み済み。[第 2 部](guide-2-jlmon.md) へ進む |
| `the target is NOT the expected original firmware` と `nothing written` | 想定と違う中身。何も書いていない |

読み出しの間は、16KB ごと (約 1.2 秒ごと) に `.` が 1 つ増えます (512KB で 32 個)。`.` が増えていれば止まっていません。

途中に `..., retry` の行が出るのは、通信の誤りをやり直したことを表しています。そのあとは、次の行で `read 1:` のあとに `.` が続きます。
Raspberry Pi の状態によってはやり直しが多くなり、書いてある時間より大幅に長くかかることがあります。`.` が増えていれば止まっていないので、中断せずに待ってください。

```text
read 1: ..........
READ 0x2A300: E_RESP_CRC, retry
read 1: ...................... 512KB in 38102 ms
```

**このあとの 1.6 節、1.7 節 (と、1.9 節の restore) でも、コマンドを実行したら、ここと同じ 1.-5. の順でスイッチを操作してください。**

### 1.5 backup.bin を PC へコピーする

Raspberry Pi の ~/vb6816d/unit1/backup.bin を、PC の C:\vb6816d\unit1\backup.bin にコピーします (unit1 のフォルダは PC に作る)。
第 2 部の jlmon は、このファイルを C:\vb6816d\unit1\backup.bin として使います。

### 1.6 書かずに試す (--dry-run、約 80 秒)

**入力**:

```sh
$ sudo ./vbisp --backup-dir unit1 --dry-run write fw2.jlp | tee unit1/dry.log
```

**表示** (成功。途中の行は省略):

```text
unit1/backup.bin exists and is the same as this unit's original firmware; kept
patch applied in memory: 17 sectors, new SHA-256 matches
0x04000: dry run, would write (crc 370B -> B2DD)
(全部で 17 行)
dry run: 17 sectors would be written
```

### 1.7 書く (write、約 140 秒)

**途中でスイッチを切ったり、Ctrl+C で止めたりしないでください。**

**入力**:

```sh
$ sudo ./vbisp --backup-dir unit1 write fw2.jlp | tee unit1/write.log
```

**表示** (成功。途中の行は省略):

```text
0x04000: ................. written and verified (crc B2DD)
(全部で 17 行)
17 sectors written
verify: 128 sectors match
reset sent; the app starts
```

`17 sectors written` と `verify: 128 sectors match` が出れば成功です。セクタの行の `.` は、消去で 1 つ、256 バイト書くごとに 1 つ増えます (数はセクタごとに違う)。

### 1.8 動作を確かめる

`reset sent; the app starts` のあと、本製品が起動し、購入時と同じく全点灯します。
「スマートライト」のあと「フェードアウト」で消灯、「フェードイン」で点灯すれば成功です。

**操作**: スイッチを切り、本製品を USB-A メスから抜きます。Raspberry Pi での作業はここまでで終わりです。購入時の状態に戻すときは、[1.9 節](#19-購入時の状態に戻す-restore) の手順で Raspberry Pi を使います。

### 1.9 購入時の状態に戻す (restore)

1.4 節で作った backup.bin を使い、fw2.jlp で書き替えた 17 セクタを購入時の中身に戻します。
fw2.jlp で書いたままの個体なら、これで購入時の状態に戻ります (設定の保存領域と個体識別番号は、もともとその個体の値です)。

- **jlmon (第 2 部) の flash や patch で、この 17 セクタの外を書いた個体は、その部分が戻りません。** restore のあとは常駐のモニタも無くなるので、jlmon では読み書きできなくなります
- backup.bin は、その個体の check で作ったものを使います。別の個体の backup.bin では何もせずに止まります
- Raspberry Pi の unit1/backup.bin が無くなっていたら、1.5 節で PC にコピーしたもの (C:\vb6816d\unit1\backup.bin) を、Raspberry Pi の ~/vb6816d/unit1/ に戻します

**操作**: 本製品を 1.1 節のとおり Raspberry Pi につなぎ、スイッチを切っておきます。

**入力** (まず書かずに試す。約 80 秒。やり直しが多いと 4-5 分):

```sh
$ cd ~/vb6816d
$ sudo ./vbisp --backup-dir unit1 --dry-run restore fw2.jlp unit1/backup.bin | tee unit1/restore_dry.log
```

**表示** (成功。途中の行は省略):

```text
0x04000: dry run, would write (crc B2DD -> 370B)
(全部で 17 行)
dry run: 17 sectors would be restored
```

**入力** (戻す。約 130 秒。やり直しが多いと 7 分ほど。途中でスイッチを切ったり、Ctrl+C で止めたりしないでください):

```sh
$ sudo ./vbisp --backup-dir unit1 restore fw2.jlp unit1/backup.bin | tee unit1/restore.log
```

**表示** (成功。途中の行は省略):

```text
0x04000: ................. written and verified (crc 370B)
(全部で 17 行)
17 sectors restored
verify: ................................ 512KB in 37800 ms
verify: 128 sectors match
reset sent; the app starts
```

どちらのコマンドでも、1.4 節と同じ 1.-5. の順でスイッチを操作します。`17 sectors restored` と `verify: 128 sectors match` が出れば成功です。
`17 sectors restored` のあと、書いた結果を確かめるために 512KB をもう一度読みます (`verify:` の行)。全部が購入時に空だったセクタ (0x60000-0x6A000) は、消去だけなので `.` が 1 つです。
戻したあとの本製品は、購入時と同じく追加の音声に反応せず、PC の USB につないでも COM ポートやキーボードになりません。

| 表示 | 意味 |
|---|---|
| `unit1/backup.bin is not an original image, nothing done` | backup.bin が購入時のファームウェアではない。何もしていない |
| `the VM or BTIF differs from unit1/backup.bin (another unit?), nothing done` | 別の個体の backup.bin。何もしていない |
| `0x.....: same as the backup` | そのセクタはもう購入時の中身 (書かない) |

### 1.10 困ったとき

| 表示、症状 | 原因 | 対処 |
|---|---|---|
| `Permission denied` | 実行の許可が無い (ビルド済みのものをコピーしたとき) | `chmod +x vbisp` |
| make で `fatal error: ../User/jlisp.h: No such file or directory` | User が pi と同じ並びに無い | ~/vb6816d の下に pi と User を並べてコピーする |
| `cannot execute binary file: Exec format error` | ビルド済みの vbisp が OS (32 ビットか 64 ビットか) に合わない | 1.2 節のとおり make で作る。または `uname -m` に合うビルド済みのものを使う |
| `cannot open /dev/gpiomem: Permission denied` | sudo を付けていない | `sudo ./vbisp ...` |
| `cannot create unit1/backup_....bin` | unit1 が無い (何も書いていない) | `mkdir unit1` のあと、もう一度実行する |
| `D+ or D- stays low (check the pull-ups and wiring)` | 抵抗が GPIO22 につながっていない | 1.1 節の配線を確かめる |
| `no chip ID after N tries` | 電源を入れるのが遅い。D+ と D- が逆。線が長い | スイッチを切り、もう一度実行する。`Turn the target power ON now` のあと 1 秒ほどで入れる |
| `0x1E is not 0xA6: the target is probably half powered ...` | スイッチを切る前から、本製品が半分動いていた | スイッチを切ったまま 5 秒以上待ち、もう一度実行する |
| `try again (2 of 5): power the target off and on again` | スイッチのチャタリングで本製品がリセットされた | 表示に従ってスイッチを切り、Enter のあと入れ直す |
| `could not get two matching reads` | 読み出しの誤りが続いた | 線を短くし、もう一度実行する |
| `protect bits set in SR1, stop` | Flash の保護が立っている | 何もしない。相談する |
| `WARNING: unit1/backup.bin exists but is of another unit` | 別の個体と同じディレクトリを使った | 個体ごとに `--backup-dir` を分け、check からやり直す |
| `STOPPED at 0x...` または `verify: N sectors differ` | 書き込みの途中で誤りが続いた | `sudo ./vbisp --backup-dir unit1 restore fw2.jlp unit1/backup.bin` で戻してから ([1.9 節](#19-購入時の状態に戻す-restore))、1.7 節をもう一度 |
| Ctrl+C で止めたあと、本製品が起動しない | Raspberry Pi のピンが出力のまま | `pinctrl set 17 ip`、`pinctrl set 27 ip`、`pinctrl set 22 ip` のあと、電源を入れ直す |

---

次は [第 2 部: USB でファームウェアの読み出しと書き込みを行う (jlmon)](guide-2-jlmon.md) です。
