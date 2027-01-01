# VB6816D の書き替えのチュートリアル 第 2 部: USB での読み出しと書き込み (vbpc)

[第 1 部](guide-1-firstwrite.md) で初回の書き込みを終えた本製品 (ダイソーの「ボイスコントロールライト」) を、PC の USB から読み書きする手順です。

手順の要点だけを見たいときは [簡略版の第 2 部](quick-2-vbpc.md) を読んでください。

## 0. はじめに

### 0.1 表記

入力する部分と、画面に表示される部分を分けて書きます。

**入力** (Windows の PowerShell。`PS C:\vb6816d>` は打たない):

```powershell
PS C:\vb6816d> .\vbpc.exe status
```

**表示** (画面に出る文字。数値は毎回、また個体ごとに違う):

```text
[INFO] connected to COM6, MON ok 45 ms after the port appeared
```

**操作** (本製品を手で扱う作業) は、太字の「操作」で示します。

### 0.2 先に知っておくこと

- **電源を 2 か所から同時に供給しないでください。** 第 2 部では PC の USB だけから供給します (本製品は Raspberry Pi の線から外す。2.7 節の手順 2 だけは、PC から外して Raspberry Pi から供給する)
- **第 1 部で作った backup.bin は、その個体の購入時のファームウェアの唯一の控えです。** 作り直せないので、PC などにもコピーして残してください。購入時の状態に戻す方法は [2.7 節](#27-購入時の状態に戻す-vbpc-の-flash-と-vbpi-の-restore) にあります
- 常駐のモニタ (PC から読み書きするための小さなプログラム) は、PC の USB につないだときに約 3 秒、PC からの接続を待ちます。そのあいだは音声を受け付けません
- vbpc は、書く前に中身を確かめ、想定と違えば何も書かずに止まります。`nothing written` や `[ERROR]` が出たら、2.8 節を読んでください
- 個体識別番号: Flash の 0x7EF00 からの 10 バイト。個体ごとに違うので、控えのファイルの名前に使います (表示の中では BTIF と書かれます)

---

## 2. USB でファームウェアの読み出しと書き込みを行う (vbpc)

### 2.1 しくみ

本製品を PC に差すと、常駐のモニタが**約 3 秒だけ** COM ポートになり、vbpc からの合図を待ちます。
そのため、**いつも先に vbpc を起動し、そのあと本製品を PC に差す (または差し直す)** 順にします。
差した直後に LED が 1 回 (約 0.2 秒) 点滅すれば、モニタが動いて USB がつながっています。その約 3 秒後に、普段の起動 (全点灯) になります。
電池などで USB につながずに電源を入れたときは、点滅しません。
vbpc が終わってポートを閉じると、10 秒後に本製品は普段どおり起動します。

### 2.2 PC の準備

Windows 11 の PC を使います。次のファイルを PC に置きます。

| ファイル | PC の置き場所 | 内容 |
|---|---|---|
| vbpc.exe | C:\vb6816d\ | USB で読み書きする道具 (ビルド済み) |
| fw4.jlp | C:\vb6816d\ | 差分のファイル (第 1 部で使ったものと同じ) |
| backup.bin | C:\vb6816d\unit1\ | 第 1 部の 1.5 節でコピーした、購入時のファームウェアの控え |

vbpc.exe と fw4.jlp は、GitHub のこのリポジトリから取ります。ブラウザで取るときは、リポジトリのページの「Code」ボタンから「Download ZIP」を選び、ZIP の中のフォルダの中身を C:\vb6816d に展開します。git で取るときは、次のようにします (`<リポジトリの URL>` は「Code」ボタンに表示される URL)。

```powershell
PS C:\> git clone <リポジトリの URL> C:\vb6816d
```

**操作**: 本製品は Raspberry Pi の線から外しておきます。

**入力**:

```powershell
PS C:\vb6816d> mkdir dump
PS C:\vb6816d> Unblock-File .\vbpc.exe
```

dump フォルダがあると、vbpc は控えをその中に作ります。このあとのコマンドは、すべて C:\vb6816d で実行します。

### 2.3 つないで状態を見る (status)

**入力**:

```powershell
PS C:\vb6816d> .\vbpc.exe status
```

**操作**: 何も表示されずに待つ (90 秒まで) ので、本製品を PC の USB に差します。

**表示** (成功。途中の行は省略):

```text
[INFO] connected to COM6, MON ok 45 ms after the port appeared
[INFO] monitor version 4, JEDEC 856013, SR1 00, SR2 00, 7 write windows
[INFO] write window 1: 0x03000-0x03FFF (1 sectors)
[INFO] protected 0x00000-0x00FFF header   flash header and uboot
[INFO] the monitor resets the target 10 s after the port is closed (or run: vbpc reset)
```

`connected to COMn` が出れば成功です。`protected` は、モニタが書き替えを拒む範囲です。

### 2.4 購入時のファームウェアを登録する (register)

[第 1 部](guide-1-firstwrite.md) の 1.5 節でコピーした backup.bin を登録します。**ここでは本製品とは通信しません。** 個体ごとに一度だけ行います。

**入力**:

```powershell
PS C:\vb6816d> .\vbpc.exe register unit1\backup.bin fw4.jlp
```

**表示** (成功):

```text
[INFO] patch fw4.jlp: 17 sectors
[INFO] original firmware registered as dump\orig\0123456789abcdef0123.bin
```

- ファイルの名前は個体識別番号です。もう一度実行すると `is already registered with the same content` と出ます (これも成功)
- `is not the original firmware of the patch (SHA-256 differs); not registered` が出たら、指定したファイルが購入時のファームウェアではありません。backup.bin を指定してください

登録しておくと、購入時のファームウェアに対する差分のファイル (例: fw4.jlp) を使って、`.\vbpc.exe patch fw4.jlp` で書き込みができるようになります。

### 2.5 ファイルに読み出す (read)

512KB をすべて読み出します (約 3 秒)。2 回読み、同じかを確かめます。

**入力**:

```powershell
PS C:\vb6816d> .\vbpc.exe read 0 0x80000 dump\unit1_a.bin
```

**操作**: 本製品を PC から抜いて、差し直します。

**表示** (成功。途中の行は省略):

```text
[INFO] read 0x80000 bytes in 2612 ms
[INFO] 0x00000-0x7FFFF saved to dump\unit1_a.bin
```

**操作**: 10 秒以上待ちます。

**入力** (2 回目。起動したら本製品を差し直す):

```powershell
PS C:\vb6816d> .\vbpc.exe read 0 0x80000 dump\unit1_b.bin
PS C:\vb6816d> Get-FileHash dump\unit1_a.bin, dump\unit1_b.bin
```

2 つの Hash が同じなら成功です。2 回の読み出しの間に本製品を音声で操作すると、設定を保存する領域が変わり、Hash が違うことがあります。

### 2.6 ファイルを書き戻す (flash)

vbpc は、ファイルといまの中身を 4KB ごとに比べ、違う所だけを書きます。まず、書かずに試します。

**入力** (起動したら本製品を差し直す):

```powershell
PS C:\vb6816d> .\vbpc.exe flash --dry-run dump\unit1_a.bin
```

**表示** (読み出したあと何も変えていない場合):

```text
[INFO] 0 sectors to write, 114 same, 14 protected and same, 0 protected and different
```

`0 protected and different` が目印です。0 でなければ、書かずに 2.8 節を見てください。

**操作**: 10 秒以上待ちます。

**入力** (起動したら本製品を差し直す):

```powershell
PS C:\vb6816d> .\vbpc.exe flash dump\unit1_a.bin
```

**表示** (違う所があった場合。無ければ `[INFO] nothing to write` と出て、これも成功):

```text
[INFO] 2 sectors to write, 112 same, 14 protected and same, 0 protected and different
[INFO] backup of 512KB saved to dump\vbpc_20270101_150102.bin
[INFO] 0x4F000 written and verified, crc 1234 (1/2)
[INFO] 0x50000 written and verified, crc 9ABC (2/2)
[INFO] flash done: 2 sectors in 1320 ms
```

- `flash done` が出れば成功です
- 書く前の中身は dump\vbpc_<時刻>.bin に自動で残ります。戻すときは、このファイルを同じように flash します
- 書いたファイルで本製品が正しく動かなくなっても、モニタは電源を入れるたびに約 3 秒現れるので、先に vbpc を起動しておけば書き戻せます

### 2.7 購入時の状態に戻す (vbpc の flash と vbpi の restore)

第 1 部の 1.4 節で作った backup.bin を使い、次の 2 段階で購入時の中身に戻します。第 2 部の flash や patch で書いた部分も戻ります。

| 手順 | 道具 | 戻す所 |
|---|---|---|
| 1 | PC の vbpc (flash --force) | 守るセクタ (モニタが起動に使うセクタ) の外のすべて |
| 2 | Raspberry Pi の vbpi (restore) | 第 1 部で書いた 17 セクタ。このうち守るセクタの 4 つ (0x04000、0x46000、0x60000、0x61000) は、手順 1 では戻らない |

- vbpc は守るセクタを書けないので、17 セクタのほかの守るセクタは、いつも購入時の中身のままです。そのため、2 つの手順で全部が戻ります
- 順序を逆にはできません。手順 2 のあとは常駐のモニタが無くなり、vbpc で読み書きできなくなるためです
- backup.bin は、その個体の check で作ったものを使います。別の個体の backup.bin では、手順 2 は何もせずに止まります
- **手順 1 で別の個体の backup.bin を書かないでください。** vbpc は守るセクタの外の中身を確かめずに書きます

#### 手順 1: 守るセクタの外を戻す (vbpc)

まず書かずに試します。

**入力** (起動したら本製品を差し直す):

```powershell
PS C:\vb6816d> .\vbpc.exe flash --force --dry-run unit1\backup.bin
```

**表示** (fw4.jlp を書いたままの個体の例。数は個体と使い方で違う):

```text
[WARN] 0x04000 main: protected, differs from the file (not written)
[WARN] 0x46000 hook: protected, differs from the file (not written)
[WARN] 0x60000 monitor: protected, differs from the file (not written)
[WARN] 0x61000 monitor: protected, differs from the file (not written)
[INFO] 13 sectors to write, 101 same, 10 protected and same, 4 protected and different
[INFO] dry run: would write 0x10000 (crc C9CC -> A3FD)
(書くセクタの数だけ続く)
```

- `[WARN] ... protected, differs from the file (not written)` は、守るセクタなので書かない、という意味です。手順 2 で戻します
- 設定の保存領域 (0x4F000、0x50000) は、音声で操作すると変わるので、書くセクタに入ることがあります

**操作**: 10 秒以上待ちます。

**入力** (起動したら本製品を差し直す):

```powershell
PS C:\vb6816d> .\vbpc.exe flash --force unit1\backup.bin
```

**表示** (途中の行は省略):

```text
[INFO] backup of 512KB saved to dump\vbpc_20270101_150102.bin
[INFO] 0x10000 written and verified, crc A3FD (1/13)
(書くセクタの数だけ続く)
[INFO] flash done: 13 sectors in 9000 ms
```

`flash done` が出れば成功です。このあと本製品は、モニタと購入時のアプリで起動します (追加の音声には反応しない)。

- 表示の例の数と時間は、説明のための値です (この手順は実機で未確認)
- vbpc で接続できないとき (モニタが動かないとき) は、手順 1 を飛ばして手順 2 だけを行います。第 2 部で書いた部分は戻りませんが、第 1 部で書いた 17 セクタは戻ります

#### 手順 2: 残りを戻す (vbpi)

**操作**: 本製品を PC から外し、[第 1 部の 1.1 節](guide-1-firstwrite.md#11-配線) のとおり Raspberry Pi につなぎ、スイッチを切っておきます。Raspberry Pi の unit1/backup.bin が無くなっていたら、PC の C:\vb6816d\unit1\backup.bin を Raspberry Pi の ~/vb6816d/unit1/ に戻します。

**入力** (Raspberry Pi の端末。まず書かずに試す):

```sh
$ cd ~/vb6816d
$ sudo ./vbpi --backup-dir unit1 --dry-run restore fw4.jlp unit1/backup.bin | tee unit1/restore_dry.log
```

**表示** (手順 1 のあとの例。途中の行は省略):

```text
0x04000: dry run, would write (crc B2DD -> 370B)
0x10000: same as the backup
(全部で 17 行)
dry run: 4 sectors would be restored
```

**入力** (戻す。途中でスイッチを切ったり、Ctrl+C で止めたりしないでください):

```sh
$ sudo ./vbpi --backup-dir unit1 restore fw4.jlp unit1/backup.bin | tee unit1/restore.log
```

**表示** (成功。途中の行は省略):

```text
0x04000: ................. written and verified (crc 370B)
(全部で 17 行)
4 sectors restored
verify: ................................ 512KB in 37800 ms
verify: 128 sectors match
reset sent; the app starts
```

どちらのコマンドでも、[第 1 部の 1.4 節](guide-1-firstwrite.md#14-読むだけで確かめる-check約-75-秒) と同じ 1.-5. の順でスイッチを操作します。`sectors restored` と `verify: 128 sectors match` が出れば成功です。
`sectors restored` のあと、書いた結果を確かめるために 512KB をもう一度読みます (`verify:` の行)。全部が購入時に空だったセクタ (0x60000、0x61000) は、消去だけなので `.` が 1 つです。

- 時間は、読み出し 2 回と verify の 1 回が大半で、第 1 部の write と同じくらいか、それより短い見込みです (未計測)。やり直しが多いと長くなるので、中断せずに待ってください
- 手順 1 を飛ばしたときは、17 セクタすべてを書くので `17 sectors restored` になります

戻したあとの本製品は、購入時と同じく追加の音声に反応せず、PC の USB につないでも COM ポートやキーボードになりません。

| 表示 | 意味 |
|---|---|
| `unit1/backup.bin is not an original image, nothing done` | backup.bin が購入時のファームウェアではない。何もしていない |
| `the VM or BTIF differs from unit1/backup.bin (another unit?), nothing done` | 別の個体の backup.bin。何もしていない |
| `0x.....: same as the backup` | そのセクタはもう購入時の中身 (書かない) |

### 2.8 困ったとき

| 表示、症状 | 原因 | 対処 |
|---|---|---|
| vbpc.exe を起動できない | ダウンロードしたファイルのブロック | `Unblock-File .\vbpc.exe` |
| `[ERROR] no COM port appeared in 90 s` | 本製品を差し直していない。第 1 部の 1.0 節の配線の誤り。USB ハブを通している | vbpc を起動したあとに差し直す。PC に直接差す |
| 「不明な USB デバイス (デバイス記述子要求の失敗)」 | Raspberry Pi の線が残っている。DP+ と DP- が逆 | Raspberry Pi の線を外す。[第 1 部](guide-1-firstwrite.md) の 1.0 節の配線を確かめる |
| 差しても LED が点滅しない | USB がつながっていない (第 1 部の 1.0 節の配線の誤り、USB ハブ)。fw2.jlp を書いた個体 (点滅しない版) | PC に直接差す。fw2.jlp の個体は README の手順で fw4.jlp にする |
| 点滅するが、デバイス マネージャーに何も出ず、vbpc もつながらない | USB 3 の青いポートに直接差した (本製品の差し込み部は基板の縁の形で、相性が悪いことがある) | 延長ケーブルを通して差す。または黒い (USB 2.0) ポートに差す |
| 点滅のあと消えたままで、音声に反応しない | fw3.jlp を書いた個体で、PC との接続が成り立たなかった | 差し直す (上の行の対処)。README の手順で fw4.jlp にする |
| `[ERROR] the monitor did not answer MON on COMn` | 接続が遅れた | vbpc を起動してから、もう一度差し直す |
| `[ERROR] cannot open COMn` | ほかのソフトがポートを開いている | ほかのソフトを閉じる |
| `protected, differs from the file (not written)` と `nothing written` | 別の個体のファイルを書こうとした | その個体から読み出したファイルを使う |
| `[ERROR] no original firmware for this unit` | 登録していない。または別のフォルダで実行した | 2.4 節の register を、同じフォルダで行う |
| `[ERROR] read timed out`、`read back differs` | USB の接続が不安定 | PC に直接差し、同じコマンドをもう一度実行する |
| 話しかけたら、ウィンドウに英字が入力された | キーボードの機能が有効になっている (「キーボード」と似た音声でも有効になることがある) | 「スマートライト」のあと「キーボード無効」と言う。または電源を入れ直す |


### 2.9 命令とオプションの一覧

`.\vbpc.exe --help` でも、命令とオプションの一覧 (英語) が表示されます。どの命令も、先に vbpc を起動してから本製品を差します (register だけは本製品につながない)。

**命令**

| 命令 | 動作 |
|---|---|
| `status` | モニタの版、Flash の ID、状態レジスタ、書いてよい範囲、守るセクタの名前を表示する (2.3 節) |
| `dump <番地> <長さ>` | Flash の中身を 16 進と文字で画面に表示する |
| `read <番地> <長さ> <ファイル>` | Flash の中身をファイルに保存する (2.5 節)。拡張子で形式を選ぶ: .bin、.hex (Intel HEX)、.srec (S-record)。512KB で約 3 秒 |
| `flash <ファイル>` | ファイルといまの中身を 4KB ごとに比べ、違う所だけを消去して書く (2.6 節)。.bin、.hex、.srec |
| `verify <ファイル>` | Flash とファイルを比べ、違う 4KB の番地を表示する (書かない) |
| `erase --address <番地> --length <長さ>` | 4KB 単位で消去する (中身は 0xFF になる) |
| `register <backup.bin> <差分.jlp>` | 購入時のファームウェアの控えを確かめて登録する (2.4 節)。本製品にはつながない |
| `patch <差分.jlp>` | 登録した購入時のファームウェアに差分を当てて書く (下の「patch の動き」) |
| `reset` | 本製品をリセットする (普段どおり起動する) |
| `term` | モニタと 1 行ずつ対話する (Enter で送る、Ctrl+] で終わる)。モニタの命令は公開していないので、普段は使わない |

番地と長さは 10 進か、0x で始まる 16 進で書きます (例: `read 0x7D000 0x1000 part.bin`)。

**オプション** (命令の前か後ろに付ける)

| オプション | 内容 | 既定 |
|---|---|---|
| `--port COMn` | COM ポートの名前を指定する | 自動で探す (VID 1209、PID 0002) |
| `--wait <秒>` | COM ポートが現れるのを待つ時間 | 90 |
| `--log <ファイル>` | モニタとのやりとりをファイルに記録する | |
| `--address <番地>` | .bin を置く番地 (flash、verify)、消去の始め (erase)。.hex と .srec は番地を持つので付けない | 0 |
| `--length <長さ>` | 消去の長さ (erase) | |
| `--format <形式>` | bin、hex、srec のどれか | ファイルの名前の拡張子から |
| `--backup <ファイル>` | 書く前の 512KB の控えの置き場所 (flash、erase、patch) | dump\vbpc_<時刻>.bin |
| `--dry-run` | 書くセクタを表示するだけで、書かない (flash、erase、patch) | |
| `--all` | 同じ中身のセクタも書く (flash)。消去済みのセクタも消去する (erase) | |
| `--force` | 守るセクタがファイルと違っても進む (flash)。守るセクタは書かない (2.7 節) | |
| `--reset` | 終わりに本製品をリセットする | |
| `--orig <ファイル>` | patch で、登録したものの代わりに使う購入時のファームウェア | dump\orig\<個体識別番号>.bin |

`--reset` を付けなくても、vbpc がポートを閉じて 10 秒たつと、本製品は普段どおり起動します。

**vbpc が守ること**

- 書く前 (flash、erase、patch) に 512KB を読み、dump\vbpc_<時刻>.bin に残す。戻すときは、そのファイルを flash する
- 守るセクタ (起動してモニタに入るまでに使うセクタ) は書かず、消去もしない。モニタの側でも拒否する
- flash で、守るセクタのいまの中身がファイルと違えば、何も書かずに止まる (`--force` なら知らせて、守るセクタを飛ばして進む)
- 書いたセクタは読み直して照合する
- Flash の状態レジスタに保護のビットが立っていれば知らせる (モニタは書かない)

| 守るセクタ | 名前 (status の表示) |
|---|---|
| 0x00000-0x02FFF | header、config、boot-cb |
| 0x04000-0x04FFF | main |
| 0x0F000-0x0FFFF | boot-fn |
| 0x16000-0x16FFF | wdt |
| 0x46000-0x46FFF | hook |
| 0x4B000-0x4EFFF | data |
| 0x60000-0x61FFF | monitor |
| 0x7F000-0x7FFFF | key_mac |

**patch の動き**

patch は、本製品のいまの中身ではなく、PC に登録したその個体の購入時のファームウェア (2.4 節の register) に差分を当てて書きます。
そのため、それまでに flash などで何度書き替えた個体でも、差分のファイルの版の中身になります。

1. 512KB を読み、個体識別番号から dump\orig\<個体識別番号>.bin を探す (無ければ `no original firmware for this unit` で止まる)
2. 登録したファイルが同じ個体のものか、差分のファイルの購入時のファームウェアと同じかを確かめる (違えば止まる)
3. 差分を当てた新しい中身を作る。設定の保存領域 (0x4F000-0x50FFF) と個体識別番号の領域は、本製品のいまの値を残す
4. flash と同じように、違うセクタだけを書く。守るセクタが新しい中身と違えば止まる (`--force` は使えない)
5. 512KB を読み直し、新しい中身になったかを確かめる

- もう新しい中身なら `already has the new firmware` と出て、何も書きません
- 途中で止まったら、同じ命令をもう一度実行します。残りのセクタだけを書きます
- 前の版に戻すには、前の版の差分のファイルで patch を実行します
