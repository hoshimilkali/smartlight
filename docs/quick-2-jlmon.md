# VB6816D の書き替え (簡略版) 第 2 部: PC の USB で読み書き (jlmon)

[第 1 部](quick-1-firstwrite.md) で初回の書き込みを終えた本製品 (ダイソーの「ボイスコントロールライト」) を、PC の USB から読み書きする手順の要点です。

- 説明と表示の例、困ったときの表は [詳しい版の第 2 部](guide-2-jlmon.md) にあります
- 電源は PC の USB だけから供給します。本製品は Raspberry Pi の線から外しておきます

## 3. PC の USB で読み書き (jlmon)

### 3.1 用意するもの

- Windows 11 の PC
- ファイル: GitHub のこのリポジトリの jlmon.exe と fw2.jlp を、PC の C:\vb6816d に置きます
- 第 1 部でコピーした backup.bin を、C:\vb6816d\unit1\backup.bin に置きます

### 3.2 読み書き

本製品を PC に差すと、モニタが**約 3 秒だけ** COM ポートになります。**先に jlmon を起動し、そのあと本製品を差す (差し直す)** 順にします。
jlmon がポートを閉じると、10 秒後に本製品は普段どおり起動します。

```powershell
PS C:\vb6816d> mkdir dump
PS C:\vb6816d> Unblock-File .\jlmon.exe
PS C:\vb6816d> .\jlmon.exe status
PS C:\vb6816d> .\jlmon.exe register unit1\backup.bin fw2.jlp
PS C:\vb6816d> .\jlmon.exe read 0 0x80000 dump\unit1_a.bin
PS C:\vb6816d> .\jlmon.exe flash --dry-run dump\unit1_a.bin
PS C:\vb6816d> .\jlmon.exe flash dump\unit1_a.bin
```

| コマンド | 本製品 | 成功の目印 |
|---|---|---|
| status | 起動後に差す | `connected to COMn` |
| register | つながない (個体ごとに一度) | `original firmware registered as dump\orig\<個体識別番号>.bin` |
| read | 起動後に差す | `saved to dump\unit1_a.bin`。2 回読んで `Get-FileHash` が同じなら確実 |
| flash --dry-run | 起動後に差す | `0 protected and different` |
| flash | 起動後に差す | `flash done` (違いが無ければ `nothing to write`) |

- 2 回目以降のコマンドは、前のコマンドの 10 秒あとに本製品が起動してから差し直してください
- flash は違うセクタだけを書き、書く前の中身を dump\jlmon_<時刻>.bin に残します。戻すときは、そのファイルを flash します
- register しておくと、新しい差分のファイルを `.\jlmon.exe patch [--dry-run] fw3.jlp` で書けます
- 書いたファイルで動かなくなっても、モニタは毎回約 3 秒現れるので、先に jlmon を起動しておけば書き戻せます

本製品は USB のキーボードにもなります。電源を入れたときは無効で、「スマートライト」のあと「キーボード有効」(LED が 1 回点滅) と言うと、言葉ごとに英字と Enter を打ちます。「キーボード無効」(2 回点滅) でやめます。
