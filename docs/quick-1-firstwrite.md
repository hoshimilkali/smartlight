# VB6816D の書き替え (簡略版) 第 1 部: Raspberry Pi で初回の書き込み

ダイソーの「ボイスコントロールライト」(以下、本製品。マイコンは WANSON VB6816D) に、Raspberry Pi で改造したファームウェア (fw2.jlp) を書く手順の要点です。
この改造で USB によるファームウェアの修正が可能になり、追加の音声に反応するようになります。

- 説明と表示の例、困ったときの表は [詳しい版の第 1 部](guide-1-firstwrite.md) にあります
- 書き込みのあと、PC の USB から読み書きする手順は [第 2 部](quick-2-jlmon.md) にあります
- 追加の音声は「フェードイン」「フェードアウト」「点滅して」「明るくして」「暗くして」「リセットして」「キーボード有効」「キーボード無効」です (日本語のみに対応)。**音声認識を始めるには、最初に「スマートライト」の発声が必要です**
- 「リセットして」は本製品を再起動します。PC の USB につなぎ、先に jlmon を起動しておくと、差し直さずに jlmon で接続できます ([第 2 部](quick-2-jlmon.md))
- 本製品が USB キーボードとして認識されるようになります。電源を入れたときは無効です。「キーボード有効」と発声すると (LED が 1 回点滅)、上記の音声を認識したときに文字列が入力されます。「キーボード無効」(LED が 2 回点滅) でやめます

## 0. 用意するもの

- 本製品
- Raspberry Pi 4 以前 (Raspberry Pi 5 は不可) と Raspberry Pi OS
- 1kΩ の抵抗を 2 本、スイッチ、USB-A メスの変換基板、短いジャンパ線 (30cm では読み出しに失敗した)
- ファイル: pi/ と User/jlisp.c、User/jlisp.h (vbisp のソース)、fw2.jlp。make できないときはビルド済みの vbisp-arm64 (64 ビットの OS 用) か vbisp-armhf (32 ビットの OS 用)。
  GitHub のこのリポジトリの「Code」ボタンの「Download ZIP」(または git clone) で取得し、Raspberry Pi に置きます (置き場所は 2.2 節)

注意:

- 作業中に作られる backup.bin (購入時のファームウェアの控え) は、購入時の状態に戻すために必要です ([2.5 節](#25-購入時の状態に戻す-restore))。書き込みのあとでは作り直せないので、PC にもコピーして残してください
- 書き込みのあと、本製品は電源を入れるたびに約 3 秒、常駐のモニタが PC からの接続を待ってから起動するようになります

## 1. 本製品の改造

購入時は、本製品の USB 端子は給電専用で、マイコンと USB のデータ端子 (DP+、DP-) の間が配線されていません。

- ケースを開けて白い基板を取り出します。土星型のケースは、上部の半球形の樹脂がはめ込まれているだけです
- VB6816D の 11 ピン (DP-、写真の白の線) を USB 端子の DP- に、12 ピン (DP+、写真の緑の線) を USB 端子の DP+ につなぎます。+5V と GND は配線済みです
- はんだの盛り上がりのぶん、ケースを削ってケースに収めます

![オモテ](pcb_omote.png)
![ウラ](pcb_ura.png)

## 2. Raspberry Pi で初回の書き込み (vbisp)

### 2.1 配線

![配線図](img/pi-wiring-quick.svg)

| Raspberry Pi (40 ピン) | USB-A メスを使うとき | 直接つなぐとき (本製品の基板) | 備考 |
|---|---|---|---|
| 2 番 (+5V) | VBUS (1 番) | VB6816D の 3 番ピン (VDD、+5V) か USB 端子の +5V (VBUS) | スイッチを通す |
| 11 番 (GPIO17) | D+ (3 番) | VB6816D の 12 番ピン (DP+) | 1kΩ で GPIO22 へ |
| 13 番 (GPIO27) | D- (2 番) | VB6816D の 11 番ピン (DP-) | 1kΩ で GPIO22 へ |
| 14 番 (GND) | GND (4 番) | VB6816D の 15 番ピン (GND) か USB 端子の GND | |
| 15 番 (GPIO22) | | | 2 本の 1kΩ のもう一方の端 |

スイッチを切った状態で、本製品を USB-A メスに差します (直接つなぐときは、スイッチを切った状態で配線します)。

**Raspberry Pi と本製品の間の線は短くしてください。** USB-A メスの変換基板を通すと線が長くなり、Raspberry Pi と本製品が通信できなくなったことがあります。

### 2.2 ビルド

GitHub のこのリポジトリから、次のファイルを Raspberry Pi に置きます。pi と User は同じ並びにしてください。

| ファイル | Raspberry Pi の置き場所 |
|---|---|
| pi/ (中のファイルすべて) | ~/vb6816d/pi/ |
| User/jlisp.c、User/jlisp.h | ~/vb6816d/User/ |
| fw2.jlp | ~/vb6816d/ |
| vbisp-arm64 か vbisp-armhf (make できないときだけ) | ~/vb6816d/ |

Raspberry Pi の端末で、次のように入力します。

```sh
$ cd ~/vb6816d/pi && make && cp vbisp .. && cd ..
$ ./vbisp info fw2.jlp
$ mkdir unit1
```

- info の最初の行が `loader 2252 bytes, chipkey 7DF1, ... 17 sectors` なら正しく動いています
- make が無ければ `sudo apt install make gcc` で入れます。make できなければ、`uname -m` に合うビルド済みのもの (aarch64 は vbisp-arm64、armv7l は vbisp-armhf) を vbisp の名前にして、`chmod +x vbisp` を実行します
- unit1 は控えを置くディレクトリです。個体ごとに分けてください (2 個目は unit2)

### 2.3 本製品の電源を入れるタイミング (vbisp の全コマンドで共通)

以下の操作で vbisp のコマンド (check、write など) を実行すると、次の表示が出ます。表示に合わせて電源スイッチを操作してください。

| 表示 | 操作 |
|---|---|
| `Turn the target power OFF, then press Enter:` | スイッチが切れていることを確かめて Enter を押す |
| `waiting 5 s` | 何もしない (5 秒待つ) |
| `Turn the target power ON now` | **すぐ (1 秒ほどのうちに)** スイッチを入れる |
| `chip ID 0x5F (BR25) after ... tries, another ID (0x1E) 0xA6` | 接続できた。終わるまで待つ |

### 2.4 確かめて書く

```sh
$ sudo ./vbisp --backup-dir unit1 check fw2.jlp | tee unit1/check.log
$ sudo ./vbisp --backup-dir unit1 --dry-run write fw2.jlp | tee unit1/dry.log
$ sudo ./vbisp --backup-dir unit1 write fw2.jlp | tee unit1/write.log
```

| コマンド | 時間 | 成功の目印 |
|---|---|---|
| check | 約 75 秒 | `original firmware saved to unit1/backup.bin` |
| --dry-run write | 約 80 秒 | `dry run: 17 sectors would be written` |
| write | 約 140 秒 | `17 sectors written` と `verify: 128 sectors match` |

- 読み書きの間は `.` が増えていきます。`..., retry` の行は、通信の誤りをやり直しただけです。Raspberry Pi の状態によってはやり直しが多くなり、上の表の時間より大幅に長くかかることがあります。`.` が増えていれば止まっていないので、中断せずに待ってください
- `nothing written` が出たら、何も書いていません。[詳しい版の 1.10 節](guide-1-firstwrite.md#110-困ったとき) を見てください
- write の途中でスイッチを切ったり、Ctrl+C で止めたりしないでください。`STOPPED at` が出たら、`sudo ./vbisp --backup-dir unit1 restore fw2.jlp unit1/backup.bin` で戻します ([2.5 節](#25-購入時の状態に戻す-restore))
- check のあと、Raspberry Pi の ~/vb6816d/unit1/backup.bin を PC にもコピーしてください (第 2 部で使う)

write のあと本製品は起動して全点灯します。「スマートライト」のあと「フェードアウト」「フェードイン」を認識すれば成功です。スイッチを切り、Raspberry Pi の線から外します。

### 2.5 購入時の状態に戻す (restore)

backup.bin を使い、fw2.jlp で書き替えた 17 セクタを購入時の中身に戻します。2.1 節のとおり Raspberry Pi につなぎ、2.3 節のとおりスイッチを操作します。

```sh
$ sudo ./vbisp --backup-dir unit1 --dry-run restore fw2.jlp unit1/backup.bin | tee unit1/restore_dry.log
$ sudo ./vbisp --backup-dir unit1 restore fw2.jlp unit1/backup.bin | tee unit1/restore.log
```

| コマンド | 時間 | 成功の目印 |
|---|---|---|
| --dry-run restore | 約 80 秒 (やり直しが多いと 4-5 分) | `dry run: 17 sectors would be restored` |
| restore | 約 130 秒 (やり直しが多いと 7 分ほど) | `17 sectors restored` と `verify: 128 sectors match` |

- 戻したあとは、追加の音声、COM ポート、キーボードの機能が無くなります (jlmon も使えなくなる)
- 第 2 部の jlmon の flash や patch で、この 17 セクタの外を書いた個体は、その部分が戻りません
- 別の個体の backup.bin では、何もせずに止まります。Raspberry Pi の backup.bin が無くなっていたら、PC にコピーしたものを ~/vb6816d/unit1/ に戻してください
- 表示の例は [詳しい版の 1.9 節](guide-1-firstwrite.md#19-購入時の状態に戻す-restore) にあります

---

次は [第 2 部: PC の USB で読み書き (jlmon)](quick-2-jlmon.md) です。
