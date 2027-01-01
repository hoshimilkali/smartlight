# VB6816D の書き替えのチュートリアル 第 2 部: USB での読み出しと書き込み (jlmon)

[第 1 部](guide-1-firstwrite.md) で初回の書き込みを終えた本製品 (ダイソーの「ボイスコントロールライト」) を、PC の USB から読み書きする手順です。

手順の要点だけを見たいときは [簡略版の第 2 部](quick-2-jlmon.md) を読んでください。

## 0. はじめに

### 0.1 表記

入力する部分と、画面に表示される部分を分けて書きます。

**入力** (Windows の PowerShell。`PS C:\vb6816d>` は打たない):

```powershell
PS C:\vb6816d> .\jlmon.exe status
```

**表示** (画面に出る文字。数値は毎回、また個体ごとに違う):

```text
[INFO] connected to COM6, MON ok 45 ms after the port appeared
```

**操作** (本製品を手で扱う作業) は、太字の「操作」で示します。

### 0.2 先に知っておくこと

- **電源を 2 か所から同時に供給しないでください。** 第 2 部では PC の USB だけから供給します (本製品は Raspberry Pi の線から外す)
- **第 1 部で作った backup.bin は、その個体の購入時のファームウェアの唯一の控えです。** 作り直せないので、PC などにもコピーして残してください。購入時の状態に戻す方法は [第 1 部の 1.9 節](guide-1-firstwrite.md#19-購入時の状態に戻す-restore) にあります
- 常駐のモニタ (PC から読み書きするための小さなプログラム) は、PC の USB につないだときに約 3 秒、PC からの接続を待ちます。そのあいだは音声を受け付けません
- jlmon は、書く前に中身を確かめ、想定と違えば何も書かずに止まります。`nothing written` や `[ERROR]` が出たら、2.7 節を読んでください
- 個体識別番号: Flash の 0x7EF00 からの 10 バイト。個体ごとに違うので、控えのファイルの名前に使います (表示の中では BTIF と書かれます)

---

## 2. USB でファームウェアの読み出しと書き込みを行う (jlmon)

### 2.1 しくみ

本製品を PC に差すと、常駐のモニタが**約 3 秒だけ** COM ポートになり、jlmon からの合図を待ちます。
そのため、**いつも先に jlmon を起動し、そのあと本製品を PC に差す (または差し直す)** 順にします。
jlmon が終わってポートを閉じると、10 秒後に本製品は普段どおり起動します。

普段の動作中の本製品は USB のキーボードとしても認識されます。キーボードの機能は、電源を入れたときは無効で、音声で切り替えます
(どちらも「スマートライト」のあとに言う)。

| 音声 | 動作 | LED の知らせ |
|---|---|---|
| 「キーボード有効」 | 音声を認識するごとに、英字と Enter を入力する (例: 「ライトを点けて」で `on`) | 1 回点滅 |
| 「キーボード無効」 | 入力をやめる | 2 回点滅 |

### 2.2 PC の準備

Windows 11 の PC を使います。次のファイルを PC に置きます。

| ファイル | PC の置き場所 | 内容 |
|---|---|---|
| jlmon.exe | C:\vb6816d\ | USB で読み書きする道具 (ビルド済み) |
| fw2.jlp | C:\vb6816d\ | 差分のファイル (第 1 部で使ったものと同じ) |
| backup.bin | C:\vb6816d\unit1\ | 第 1 部の 1.5 節でコピーした、購入時のファームウェアの控え |

jlmon.exe と fw2.jlp は、GitHub のこのリポジトリから取ります。ブラウザで取るときは、リポジトリのページの「Code」ボタンから「Download ZIP」を選び、ZIP の中のフォルダの中身を C:\vb6816d に展開します。git で取るときは、次のようにします (`<リポジトリの URL>` は「Code」ボタンに表示される URL)。

```powershell
PS C:\> git clone <リポジトリの URL> C:\vb6816d
```

**操作**: 本製品は Raspberry Pi の線から外しておきます。

**入力**:

```powershell
PS C:\vb6816d> mkdir dump
PS C:\vb6816d> Unblock-File .\jlmon.exe
```

dump フォルダがあると、jlmon は控えをその中に作ります。このあとのコマンドは、すべて C:\vb6816d で実行します。

### 2.3 つないで状態を見る (status)

**入力**:

```powershell
PS C:\vb6816d> .\jlmon.exe status
```

**操作**: 何も表示されずに待つ (90 秒まで) ので、本製品を PC の USB に差します。

**表示** (成功。途中の行は省略):

```text
[INFO] connected to COM6, MON ok 45 ms after the port appeared
[INFO] monitor version 4, JEDEC 856013, SR1 00, SR2 00, 7 write windows
[INFO] write window 1: 0x03000-0x03FFF (1 sectors)
[INFO] protected 0x00000-0x00FFF header   flash header and uboot
[INFO] the monitor resets the target 10 s after the port is closed (or run: jlmon reset)
```

`connected to COMn` が出れば成功です。`protected` は、モニタが書き替えを拒む範囲です。

### 2.4 購入時のファームウェアを登録する (register)

[第 1 部](guide-1-firstwrite.md) の 1.5 節でコピーした backup.bin を登録します。**ここでは本製品とは通信しません。** 個体ごとに一度だけ行います。

**入力**:

```powershell
PS C:\vb6816d> .\jlmon.exe register unit1\backup.bin fw2.jlp
```

**表示** (成功):

```text
[INFO] patch fw2.jlp: 17 sectors
[INFO] original firmware registered as dump\orig\0123456789abcdef0123.bin
```

- ファイルの名前は個体識別番号です。もう一度実行すると `is already registered with the same content` と出ます (これも成功)
- `is not the original firmware of the patch (SHA-256 differs); not registered` が出たら、指定したファイルが購入時のファームウェアではありません。backup.bin を指定してください

登録しておくと、購入時のファームウェアに対する差分のファイル (例: fw3.jlp) を使って、`.\jlmon.exe patch fw3.jlp` で書き込みができるようになります。

### 2.5 ファイルに読み出す (read)

512KB をすべて読み出します (約 3 秒)。2 回読み、同じかを確かめます。

**入力**:

```powershell
PS C:\vb6816d> .\jlmon.exe read 0 0x80000 dump\unit1_a.bin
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
PS C:\vb6816d> .\jlmon.exe read 0 0x80000 dump\unit1_b.bin
PS C:\vb6816d> Get-FileHash dump\unit1_a.bin, dump\unit1_b.bin
```

2 つの Hash が同じなら成功です。2 回の読み出しの間に本製品を音声で操作すると、設定を保存する領域が変わり、Hash が違うことがあります。

### 2.6 ファイルを書き戻す (flash)

jlmon は、ファイルといまの中身を 4KB ごとに比べ、違う所だけを書きます。まず、書かずに試します。

**入力** (起動したら本製品を差し直す):

```powershell
PS C:\vb6816d> .\jlmon.exe flash --dry-run dump\unit1_a.bin
```

**表示** (読み出したあと何も変えていない場合):

```text
[INFO] 0 sectors to write, 114 same, 14 protected and same, 0 protected and different
```

`0 protected and different` が目印です。0 でなければ、書かずに 2.7 節を見てください。

**操作**: 10 秒以上待ちます。

**入力** (起動したら本製品を差し直す):

```powershell
PS C:\vb6816d> .\jlmon.exe flash dump\unit1_a.bin
```

**表示** (違う所があった場合。無ければ `[INFO] nothing to write` と出て、これも成功):

```text
[INFO] 2 sectors to write, 112 same, 14 protected and same, 0 protected and different
[INFO] backup of 512KB saved to dump\jlmon_20270101_150102.bin
[INFO] 0x4F000 written and verified, crc 1234 (1/2)
[INFO] 0x50000 written and verified, crc 9ABC (2/2)
[INFO] flash done: 2 sectors in 1320 ms
```

- `flash done` が出れば成功です
- 書く前の中身は dump\jlmon_<時刻>.bin に自動で残ります。戻すときは、このファイルを同じように flash します
- 書いたファイルで本製品が正しく動かなくなっても、モニタは電源を入れるたびに約 3 秒現れるので、先に jlmon を起動しておけば書き戻せます

### 2.7 困ったとき

| 表示、症状 | 原因 | 対処 |
|---|---|---|
| jlmon.exe を起動できない | ダウンロードしたファイルのブロック | `Unblock-File .\jlmon.exe` |
| `[ERROR] no COM port appeared in 90 s` | 本製品を差し直していない。第 1 部の 1.0 節の配線の誤り。USB ハブを通している | jlmon を起動したあとに差し直す。PC に直接差す |
| 「不明な USB デバイス (デバイス記述子要求の失敗)」 | Raspberry Pi の線が残っている。DP+ と DP- が逆 | Raspberry Pi の線を外す。[第 1 部](guide-1-firstwrite.md) の 1.0 節の配線を確かめる |
| `[ERROR] the monitor did not answer MON on COMn` | 接続が遅れた | jlmon を起動してから、もう一度差し直す |
| `[ERROR] cannot open COMn` | ほかのソフトがポートを開いている | ほかのソフトを閉じる |
| `protected, differs from the file (not written)` と `nothing written` | 別の個体のファイルを書こうとした | その個体から読み出したファイルを使う |
| `[ERROR] no original firmware for this unit` | 登録していない。または別のフォルダで実行した | 2.4 節の register を、同じフォルダで行う |
| `[ERROR] read timed out`、`read back differs` | USB の接続が不安定 | PC に直接差し、同じコマンドをもう一度実行する |
| 話しかけたら、ウィンドウに英字が入力された | キーボードの機能が有効になっている (「キーボード」と似た音声でも有効になることがある) | 「スマートライト」のあと「キーボード無効」と言う。または電源を入れ直す |

